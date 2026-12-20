#include <client/JKClientSurface.h>
#include <json/JKJson.h>  // JSON 이스케이프 정본(docs/106 §2-5)

#include <agent/JKAgentJson.h>
#include <SDL.h>
#include <cstdio>
#include <cstring>
#ifdef _WIN32
#include <windows.h>
#else
#include <unistd.h>  // getpid — Hello pid posix parity (Task 5 receipt)
#endif

namespace jk {
namespace client {

namespace {

// Minimal JSON string escape for agent JSON (quotes, backslash, control
// chars) — same contract as the server's JsonEsc (JKWindowServer.cpp), minus
// the brace escaping that only the server's row-scan needs. UTF-8 bytes pass
// through untouched.
std::string JsonEsc(const std::string& s) {
    // [docs/106 §2-5 통합] 구현 = json/JKJson.cpp (EscapeStrict)
    return jk::json::EscapeStrict(s);
}

} // namespace

JKClientSurface::JKClientSurface(const std::string& pipeName,
                                 int width, int height,
                                 const std::string& title)
    : pipeName_(pipeName), title_(title), width_(width), height_(height) {
}

JKClientSurface::~JKClientSurface() {
    Close();
}

bool JKClientSurface::Connect() {
    if (transport_) return false;

    transport_ = ipc::JKPipeTransport::ConnectClient(pipeName_);
    if (!transport_ || !transport_->IsConnected()) {
        std::fprintf(stderr, "JKClientSurface: failed to connect to '%s'\n",
                     pipeName_.c_str());
        transport_.reset();
        return false;
    }

    // Send Hello. Protocol v2 self-reports this process's OS pid so window
    // lists can attribute per-process stats without server involvement.
    {
        ipc::HelloPayload hello{};
        hello.protocolVersion = 2;
#ifdef _WIN32
        hello.pid = ::GetCurrentProcessId();
#else
        // posix leg (app-coverage Task 5, 2026-10-07): Hello pid는 win32에서만
        // 채워져 posix 창 목록이 pid=0을 보냈다(WSL list_windows 실측) —
        // taskmgr /proc 샘플링과 서버 좀비 판정(spawnedClients_.find(Pid())
        // both dead on arrival. JKAgentClient.cpp Hello와 같은 한 쌍.
        hello.pid = static_cast<uint32_t>(::getpid());
#endif
        if (!ipc::WriteMessage(*transport_, ipc::MsgType::Hello, hello)) {
            std::fprintf(stderr, "JKClientSurface: Hello write failed\n");
            Close();
            return false;
        }
    }

    // Send CreateSurface.
    {
        ipc::SurfaceCreatePayload create{};
        create.width = width_;
        create.height = height_;
        std::strncpy(create.title, title_.c_str(), sizeof(create.title) - 1);
        if (!ipc::WriteMessage(*transport_, ipc::MsgType::CreateSurface, create)) {
            std::fprintf(stderr, "JKClientSurface: CreateSurface write failed\n");
            Close();
            return false;
        }
    }

    // Wait for SurfaceCreated.
    ipc::Message msg;
    if (!ipc::ReadMessage(*transport_, msg)) {
        std::fprintf(stderr, "JKClientSurface: SurfaceCreated read failed\n");
        Close();
        return false;
    }
    if (msg.type != ipc::MsgType::SurfaceCreated ||
        msg.payload.size() < sizeof(ipc::SurfaceCreatedPayload)) {
        std::fprintf(stderr, "JKClientSurface: unexpected message type=%u size=%zu\n",
                     static_cast<uint32_t>(msg.type), msg.payload.size());
        Close();
        return false;
    }

    ipc::SurfaceCreatedPayload created{};
    std::memcpy(&created, msg.payload.data(), sizeof(created));
    surfaceId_ = created.surfaceId;

    // Open shared memory.
    const size_t bytes = static_cast<size_t>(width_) * height_ * 4;
    sharedMemory_ = std::make_unique<ipc::JKSharedMemory>();
    if (!sharedMemory_->Open(created.shmName, bytes)) {
        std::fprintf(stderr, "JKClientSurface: failed to open shared memory '%s'\n",
                     created.shmName);
        Close();
        return false;
    }

    std::fprintf(stderr, "JKClientSurface: connected surfaceId=%u size=%dx%d\n",
                 surfaceId_, width_, height_);

    StartReadThread();
    return true;
}

void JKClientSurface::Close() {
    StopReadThread();
    if (transport_ && transport_->IsConnected()) {
        ipc::WriteMessage(*transport_, ipc::MsgType::Close,
                          nullptr, 0);
    }
    sharedMemory_.reset();
    transport_.reset();
    surfaceId_ = 0;
}

bool JKClientSurface::IsConnected() const {
    return transport_ && transport_->IsConnected();
}

bool JKClientSurface::IsValid() const {
    return IsConnected() && sharedMemory_ && sharedMemory_->IsValid();
}

uint8_t* JKClientSurface::Pixels() const {
    return sharedMemory_ ? sharedMemory_->Data() : nullptr;
}

size_t JKClientSurface::PixelBytes() const {
    return static_cast<size_t>(width_) * height_ * 4;
}

bool JKClientSurface::CommitFull() {
    ipc::DirtyRect full{};
    full.x = 0;
    full.y = 0;
    full.w = width_;
    full.h = height_;
    return Commit({full});
}

bool JKClientSurface::Commit(const std::vector<ipc::DirtyRect>& dirty) {
    if (!IsConnected()) return false;

    const size_t headerBytes = sizeof(ipc::CommitSurfaceHeader);
    const size_t rectBytes = dirty.size() * sizeof(ipc::DirtyRect);
    std::vector<uint8_t> payload(headerBytes + rectBytes);

    auto* header = reinterpret_cast<ipc::CommitSurfaceHeader*>(payload.data());
    header->surfaceId = surfaceId_;
    header->dirtyCount = static_cast<uint32_t>(dirty.size());

    if (!dirty.empty()) {
        std::memcpy(payload.data() + headerBytes, dirty.data(), rectBytes);
    }

    return ipc::WriteMessage(*transport_, ipc::MsgType::CommitSurface, payload);
}

bool JKClientSurface::PostAudioCommand(const AudioCommand& cmd) {
    if (!IsConnected()) return false;
    return ipc::WriteMessage(*transport_, ipc::MsgType::AudioCommand, &cmd, sizeof(cmd));
}

bool JKClientSurface::PollInputEvent(JKEvent& out) {
    std::lock_guard<std::mutex> lock(inputMutex_);
    if (inputEvents_.empty()) return false;
    out = std::move(inputEvents_.front());
    inputEvents_.pop_front();
    return true;
}

void JKClientSurface::StartReadThread() {
    if (readThread_.joinable()) return;
    running_ = true;
    readThread_ = std::thread([this] { ReadLoop(); });
}

void JKClientSurface::StopReadThread() {
    running_ = false;
    // Same discipline as the server's JKClientConnection::StopReadThread:
    // unblock the parked reader, join it, and only then close the handle.
    if (transport_) transport_->CancelPendingIo();
    if (readThread_.joinable()) readThread_.join();
    if (transport_) transport_->Close();
}

void JKClientSurface::ReadLoop() {
    if (!transport_) return;

    while (running_ && transport_->IsConnected()) {
        ipc::Message msg;
        if (!ipc::ReadMessage(*transport_, msg)) {
            // Read() only fails when the transport is dead (broken pipe) or
            // cancelled. Cancel path sets running_ = false before unblocking
            // the reader, so a failure here while running_ means the server
            // died without sending Close (crash / taskkill). The client has
            // nothing to render to once the server is gone — queue Quit so
            // the app loop exits instead of lingering as an invisible
            // orphan process.
            if (running_) {
                JKEvent quit{};
                quit.type = JKEventType::Quit;
                QueueInputEvent(quit);
            }
            break;
        }
        if (msg.type == ipc::MsgType::Close) {
            // Notify the client application so its main loop exits cleanly.
            JKEvent quit{};
            quit.type = JKEventType::Quit;
            QueueInputEvent(quit);
            break;
        }
        if (msg.type == ipc::MsgType::InputEvent &&
            msg.payload.size() >= sizeof(ipc::InputEventPayload)) {
            ipc::InputEventPayload payload{};
            std::memcpy(&payload, msg.payload.data(), sizeof(payload));

            JKEvent ev{};
            ev.winId = payload.surfaceId;
            ev.x = payload.x;
            ev.y = payload.y;
            ev.dx = payload.dx;
            ev.dy = payload.dy;
            ev.keyCode = payload.keyCode;
            ev.detail = payload.detail;
            ev.option = payload.option;
            std::strncpy(ev.text, payload.text, sizeof(ev.text) - 1);

            switch (payload.type) {
                case ipc::InputEventType::MouseMove:  ev.type = JKEventType::MouseMove; break;
                case ipc::InputEventType::MouseDown:
                case ipc::InputEventType::MouseUp: {
                    // 서버가 실어 온 모디파이어를 SDL 전역 상태에 미러링한다
                    // (docs/61 §14). 컨트롤 라이브러리(JKEdit 등)는
                    // SDL_GetModState()를 직접 읽는데, 클라 모드에서는 키/마우스
                    // 이벤트가 이 프로세스의 SDL 펌프를 통과하지 않아 상태가
                    // 갱신되지 않는다 — 싱글 프로세스와 동일하게 보이게 한다.
                    // TEXTINPUT/TEXTEDITING은 option이 모디파이어가 아니므로
                    // 미러링하지 않는다(shift 유지 중 0 덮어쓰기 방지).
                    SDL_SetModState(static_cast<SDL_Keymod>(payload.option));
                    ev.type = (payload.type == ipc::InputEventType::MouseDown)
                                  ? JKEventType::MouseDown
                                  : JKEventType::MouseUp;
                    // Wire puts the SDL button in keyCode and the click count in
                    // detail. The JKEvent convention (TranslateSDLEvent, the
                    // single-process path and the whole control library) carries
                    // the BUTTON in detail — map here so client apps behave
                    // identically in both paths. Without this, left clicks only
                    // worked by coincidence (1 click == SDL_BUTTON_LEFT) and a
                    // right click was read as left (e.g. minesweeper opened
                    // instead of flagging).
                    ev.detail = payload.keyCode;   // SDL button
                    ev.keyCode = payload.detail;   // click count
                    break;
                }
                case ipc::InputEventType::MouseWheel:
                    SDL_SetModState(static_cast<SDL_Keymod>(payload.option));
                    ev.type = JKEventType::MouseWheel;
                    break;
                case ipc::InputEventType::KeyDown:
                    SDL_SetModState(static_cast<SDL_Keymod>(payload.option));
                    ev.type = JKEventType::KeyDown;
                    break;
                case ipc::InputEventType::KeyUp:
                    SDL_SetModState(static_cast<SDL_Keymod>(payload.option));
                    ev.type = JKEventType::KeyUp;
                    break;
                case ipc::InputEventType::Char:       ev.type = JKEventType::Char; break;
                case ipc::InputEventType::TextEditing:
                    ev.type = JKEventType::TextEditing;
                    ev.editStart = static_cast<int32_t>(payload.detail);
                    ev.editLength = static_cast<int32_t>(payload.option);
                    break;
                case ipc::InputEventType::ImeChanged:
                    ev.type = JKEventType::ImeChanged;
                    ev.option = payload.option;
                    break;
                case ipc::InputEventType::ImeToggle:
                    ev.type = JKEventType::ImeToggle;
                    break;
                case ipc::InputEventType::ImeHanja:
                    ev.type = JKEventType::ImeHanja;
                    break;
                default:                              ev.type = JKEventType::None; break;
            }

            QueueInputEvent(ev);
        } else if (msg.type == ipc::MsgType::ResizeSurface &&
                   msg.payload.size() >= sizeof(ipc::SurfaceResizePayload)) {
            // Server-initiated resize. Coalesce: keep only the latest request;
            // the main thread applies it when it drains the SizeChanged event.
            ipc::SurfaceResizePayload payload{};
            std::memcpy(&payload, msg.payload.data(), sizeof(payload));

            JKEvent resize{};
            resize.type = JKEventType::SizeChanged;
            resize.x = payload.width;
            resize.y = payload.height;
            QueueInputEvent(resize);

            std::lock_guard<std::mutex> lock(pendingResizeMutex_);
            pendingResize_.valid = true;
            pendingResize_.width = payload.width;
            pendingResize_.height = payload.height;
            pendingResize_.shmName = payload.shmName;
        } else if (msg.type == ipc::MsgType::WindowList &&
                   msg.payload.size() >= sizeof(ipc::WindowListPayload)) {
            // Shell protocol: full snapshot. Coalesce (keep only the latest —
            // snapshots supersede each other) and wake the app with a light
            // event; it pulls the list with GetWindowList().
            ipc::WindowListPayload payload{};
            std::memcpy(&payload, msg.payload.data(), sizeof(payload));

            PendingWindowList snapshot;
            snapshot.valid = true;
            snapshot.windows.reserve(payload.count);
            for (uint32_t i = 0; i < payload.count && i < 32; ++i) {
                ShellWindowInfo info;
                info.surfaceId = payload.windows[i].surfaceId;
                info.flags = payload.windows[i].flags;
                info.pid = payload.windows[i].pid;
                info.title = payload.windows[i].title;
                info.app = payload.windows[i].app;
                snapshot.windows.push_back(std::move(info));
            }

            JKEvent ev{};
            ev.type = JKEventType::WindowListChanged;
            QueueInputEvent(ev);

            std::lock_guard<std::mutex> lock(pendingWindowListMutex_);
            pendingWindowList_ = std::move(snapshot);
        } else if (msg.type == ipc::MsgType::ShellRegisterAck &&
                   msg.payload.size() >= sizeof(ipc::ShellRegisterAckPayload)) {
            // One-shot handshake result. Denied means another shell is
            // active; the app sees no WindowList and stays inert (log-only
            // for now — v1 runs a single auto-spawned shell).
            ipc::ShellRegisterAckPayload payload{};
            std::memcpy(&payload, msg.payload.data(), sizeof(payload));
            std::fprintf(stderr, "[surface] shell register %s\n",
                         payload.accepted ? "accepted" : "DENIED");
            std::fflush(stderr);
        } else if (msg.type == ipc::MsgType::AgentReply ||
                   msg.type == ipc::MsgType::AgentEvent) {
            // Desktop Agent API (M2a): coalesce into per-kind queues and wake
            // the app; it polls PollAgentReply/DrainAgentEvents on the frame
            // loop (same queue + light-event pattern as WindowList).
            uint32_t queryId = 0, ok = 0;
            std::string json;
            if (ipc::ReadAgentJson(msg, queryId, ok, json)) {
                JKEvent ev{};
                ev.type = JKEventType::AgentReply;
                if (msg.type == ipc::MsgType::AgentReply) {
                    AgentReply reply{ queryId, ok != 0, std::move(json) };
                    std::lock_guard<std::mutex> lock(agentReplyMutex_);
                    if (pendingAgentReplies_.size() >= 64) {
                        pendingAgentReplies_.pop_front();
                    }
                    pendingAgentReplies_.push_back(std::move(reply));
                    ev.keyCode = queryId;   // reply wake carries its query id
                } else {
                    std::lock_guard<std::mutex> lock(agentEventMutex_);
                    if (pendingAgentEvents_.size() >= 256) {
                        pendingAgentEvents_.pop_front();
                    }
                    pendingAgentEvents_.push_back(std::move(json));
                }
                QueueInputEvent(ev);
            }
        } else if (msg.type == ipc::MsgType::MediaReply ||
                   msg.type == ipc::MsgType::MediaEvent ||
                   msg.type == ipc::MsgType::MediaThumbReady) {
            // 미디어 인덱스 (스펙 §4.4): Agent 채널과 같은 큐 + light-event.
            // MediaReply만 응답 대기용이고 MediaEvent/MediaThumbReady는 푸시다.
            if (msg.type == ipc::MsgType::MediaThumbReady) {
                uint64_t id = 0; bool ok = false; int w = 0, h = 0;
                std::string cls, path;
                if (ipc::ReadMediaThumbReady(msg, id, ok, w, h, cls, path)) {
                    MediaThumbReadyMsg ready;
                    ready.id = id;
                    ready.cls = std::move(cls);
                    ready.cachePath = std::move(path);
                    ready.w = w;
                    ready.h = h;
                    ready.ok = ok;
                    std::lock_guard<std::mutex> lock(mediaThumbMutex_);
                    if (pendingMediaThumbs_.size() >= 256) {
                        pendingMediaThumbs_.pop_front();
                    }
                    pendingMediaThumbs_.push_back(std::move(ready));
                    JKEvent ev{};
                    ev.type = JKEventType::MediaThumbReady;
                    // keyCode = id의 하위 32비트 — 기상 힌트일 뿐, 진짜 id는
                    // PollMediaThumbReady가 돌려준다.
                    ev.keyCode = static_cast<uint32_t>(id);
                    QueueInputEvent(ev);
                }
            } else {
                uint32_t queryId = 0; bool ok = false; std::string json;
                if (ipc::ReadMediaJson(msg, queryId, ok, json)) {
                    JKEvent ev{};
                    ev.type = JKEventType::MediaReply;
                    if (msg.type == ipc::MsgType::MediaReply) {
                        MediaReplyMsg reply{ queryId, ok, std::move(json) };
                        std::lock_guard<std::mutex> lock(mediaReplyMutex_);
                        if (pendingMediaReplies_.size() >= 64) {
                            pendingMediaReplies_.pop_front();
                        }
                        pendingMediaReplies_.push_back(std::move(reply));
                        ev.keyCode = queryId;  // 기상 이벤트가 쿼리 id를 나른다
                    } else {
                        std::lock_guard<std::mutex> lock(mediaEventMutex_);
                        if (pendingMediaEvents_.size() >= 256) {
                            pendingMediaEvents_.pop_front();
                        }
                        pendingMediaEvents_.push_back(std::move(json));
                    }
                    QueueInputEvent(ev);
                }
            }
        } else if (msg.type == ipc::MsgType::AgentToolCall) {
            // 앱 도구 허브 (스펙 2026-09-19-app-tool-hub §8.2): 서버 중계 호출.
            // ReadLoop는 큐에 적재만 하고(짧은 lock_guard — 메인 스레드 폴링과
            // 경합 최소), 프레임 루프가 PollToolCall로 소비한다. args는 원문
            // JSON 유지(스키마 재해석은 앱 계약). bounded 64 — 넘치는 것은
            // 폐기(앱이 등록한 도구만 오므로 과부하는 비정상 상태).
            uint32_t reqId = 0; std::string json;
            if (ipc::ReadAgentToolCall(msg, reqId, json)) {
                jk::agent::AgentJson body(json);
                JKClientSurface::AgentToolCallMsg tc;
                tc.reqId = reqId;
                body.GetStr("app", tc.app);
                body.GetStr("tool", tc.tool);
                body.GetRaw("args", tc.args);   // 원문 유지
                std::lock_guard<std::mutex> lk(agentToolMutex_);
                if (pendingToolCalls_.size() < 64)   // bounded (inputEvents_ 관용구)
                    pendingToolCalls_.push_back(std::move(tc));
            }
        }
    }

    running_ = false;
    // Do NOT close the transport here: the main thread may be inside an
    // overlapped WriteFile on the same handle (CommitSurface), and
    // CloseHandle under in-flight I/O is undefined behavior. The writer
    // self-closes on failure.
}

void JKClientSurface::QueueInputEvent(const JKEvent& ev) {
    std::lock_guard<std::mutex> lock(inputMutex_);
    // Bound queue size to avoid unbounded growth under heavy input.
    if (inputEvents_.size() >= 256) {
        inputEvents_.pop_front();
    }
    inputEvents_.push_back(ev);
}

bool JKClientSurface::ApplyPendingResize() {
    PendingResize pending;
    {
        std::lock_guard<std::mutex> lock(pendingResizeMutex_);
        if (!pendingResize_.valid) {
            return false;
        }
        pending = pendingResize_;
        pendingResize_.valid = false;
    }
    if (pending.width <= 0 || pending.height <= 0) {
        return false;
    }

    // Open the new mapping in a temporary object first: reusing sharedMemory_
    // with Close-then-Open would leave it unusable if the Open failed (Open
    // refuses while a handle exists). On success, adopt the new mapping.
    auto fresh = std::make_unique<ipc::JKSharedMemory>();
    const size_t bytes = static_cast<size_t>(pending.width) * pending.height * 4;
    if (!fresh->Open(pending.shmName, bytes)) {
        std::fprintf(stderr, "JKClientSurface::ApplyPendingResize: failed to open %s (%dx%d)\n",
                     pending.shmName.c_str(), pending.width, pending.height);
        return false;
    }
    sharedMemory_ = std::move(fresh);
    width_ = pending.width;
    height_ = pending.height;
    return true;
}

std::string JKClientSurface::ShmNameFromSurfaceId(uint32_t id) {
    return std::string("JKSurfaceShm_") + std::to_string(id);
}

bool JKClientSurface::SendShellRegister(uint32_t dockEdge, uint32_t barHeight) {
    if (!IsConnected()) return false;
    ipc::ShellRegisterPayload payload{};
    payload.protocolVersion = 1;
    payload.dockEdge = dockEdge;
    payload.barHeight = barHeight;
    return ipc::WriteMessage(*transport_, ipc::MsgType::ShellRegister, payload);
}

bool JKClientSurface::SendWindowActivate(uint32_t surfaceId) {
    if (!IsConnected()) return false;
    ipc::WindowActivatePayload payload{};
    payload.surfaceId = surfaceId;
    return ipc::WriteMessage(*transport_, ipc::MsgType::WindowActivate, payload);
}

bool JKClientSurface::SendWindowMinimizeToggle(uint32_t surfaceId) {
    if (!IsConnected()) return false;
    ipc::WindowActivatePayload payload{};
    payload.surfaceId = surfaceId;
    return ipc::WriteMessage(*transport_, ipc::MsgType::WindowMinimizeToggle, payload);
}

bool JKClientSurface::SendWindowListSubscribe(bool subscribe) {
    if (!IsConnected()) return false;
    ipc::WindowListSubscribePayload payload{};
    payload.subscribe = subscribe ? 1 : 0;
    return ipc::WriteMessage(*transport_, ipc::MsgType::WindowListSubscribe, payload);
}

bool JKClientSurface::GetWindowList(std::vector<ShellWindowInfo>& out) const {
    std::lock_guard<std::mutex> lock(pendingWindowListMutex_);
    if (!pendingWindowList_.valid) {
        return false;
    }
    out = pendingWindowList_.windows;
    return true;
}

bool JKClientSurface::SendAgentQuery(uint32_t queryId, const std::string& json) {
    if (!IsConnected()) return false;
    return ipc::WriteAgentJson(*transport_, ipc::MsgType::AgentQuery,
                               queryId, 0, json);
}

bool JKClientSurface::SendAgentEventSubscribe(bool subscribe) {
    if (!IsConnected()) return false;
    ipc::AgentEventSubscribePayload payload{};
    payload.subscribe = subscribe ? 1 : 0;
    return ipc::WriteMessage(*transport_, ipc::MsgType::AgentEventSubscribe,
                             &payload, sizeof(payload));
}

bool JKClientSurface::SendWindowTitle(const std::string& utf8) {
    if (!IsConnected()) return false;
    if (utf8.size() > 96) return false;   // server cap — don't send garbage
    return ipc::WriteMessage(
        *transport_, ipc::MsgType::WindowTitle,
        std::vector<uint8_t>(utf8.begin(), utf8.end()));
}

bool JKClientSurface::SendTitlePassthrough(const JKRect& surfaceRect) {
    if (!IsConnected()) return false;
    ipc::TitlePassthroughPayload payload{};
    payload.x = surfaceRect.x;
    payload.y = surfaceRect.y;
    payload.w = surfaceRect.w;
    payload.h = surfaceRect.h;
    return ipc::WriteMessage(*transport_, ipc::MsgType::TitlePassthrough,
                             &payload, sizeof(payload));
}

bool JKClientSurface::PollAgentReply(AgentReply& out) {
    std::lock_guard<std::mutex> lock(agentReplyMutex_);
    if (pendingAgentReplies_.empty()) return false;
    out = std::move(pendingAgentReplies_.front());
    pendingAgentReplies_.pop_front();
    return true;
}

size_t JKClientSurface::DrainAgentEvents(std::vector<std::string>& out) {
    std::lock_guard<std::mutex> lock(agentEventMutex_);
    out.clear();
    while (!pendingAgentEvents_.empty()) {
        out.push_back(std::move(pendingAgentEvents_.front()));
        pendingAgentEvents_.pop_front();
    }
    return out.size();
}

// --- 미디어 인덱스 (스펙 §4.4) ----------------------------------------------
bool JKClientSurface::SendMediaQuery(uint32_t queryId, const std::string& json) {
    if (!IsConnected()) return false;
    return ipc::WriteMediaJson(*transport_, ipc::MsgType::MediaQuery, queryId,
                               json);
}

bool JKClientSurface::SendMediaEventSubscribe(bool subscribe) {
    if (!IsConnected()) return false;
    return ipc::WriteMediaEventSubscribe(*transport_, subscribe);
}

bool JKClientSurface::SendMediaMutate(uint32_t reqId, const std::string& json) {
    if (!IsConnected()) return false;
    return ipc::WriteMediaJson(*transport_, ipc::MsgType::MediaMutate, reqId,
                               json);
}

bool JKClientSurface::SendMediaThumbWanted(const std::string& json) {
    if (!IsConnected()) return false;
    return ipc::WriteMediaThumbWanted(*transport_, json);
}

bool JKClientSurface::PollMediaReply(MediaReplyMsg& out) {
    std::lock_guard<std::mutex> lock(mediaReplyMutex_);
    if (pendingMediaReplies_.empty()) return false;
    out = std::move(pendingMediaReplies_.front());
    pendingMediaReplies_.pop_front();
    return true;
}

bool JKClientSurface::PollMediaThumbReady(MediaThumbReadyMsg& out) {
    std::lock_guard<std::mutex> lock(mediaThumbMutex_);
    if (pendingMediaThumbs_.empty()) return false;
    out = std::move(pendingMediaThumbs_.front());
    pendingMediaThumbs_.pop_front();
    return true;
}

size_t JKClientSurface::DrainMediaEvents(std::vector<std::string>& out) {
    std::lock_guard<std::mutex> lock(mediaEventMutex_);
    out.clear();
    while (!pendingMediaEvents_.empty()) {
        out.push_back(std::move(pendingMediaEvents_.front()));
        pendingMediaEvents_.pop_front();
    }
    return out.size();
}

// 앱 도구 허브 (스펙 2026-09-19-app-tool-hub §8.2) — 등록/폴링/결과 3종.
bool JKClientSurface::SendAgentToolRegister(
        const std::string& app, const std::vector<AgentToolDecl>& tools,
        bool modal, const std::string& cursorJson,
        const std::string& intentsJson) {
    if (!IsConnected()) return false;
    std::string json = "{\"app\":\"" + JsonEsc(app) + "\"";
    // 스펙 2026-09-19-filedlg-voice-nav §4: 모달 플래그 — top-level 필드
    // (서버 HandleToolRegister가 req.GetInt("modal")로 판독). 부재=false라
    // true일 때만 실어 보낸다 — 기존 발신자(vplayer)의 와이어 바이트 무변경.
    if (modal) json += ",\"modal\":true";
    // 스펙 2026-09-22-semantic-cursor §2: 선택 cursor 블록 — 원문 그대로
    // (서버 HandleToolRegister가 GetRaw("cursor")로 판독). 부재 = 미선언.
    if (!cursorJson.empty()) json += ",\"cursor\":" + cursorJson;
    // [2026-12-21 docs/131 R3] intents 필터 원문(서버가 GetRaw 판독).
    if (!intentsJson.empty()) json += ",\"intents\":" + intentsJson;
    json += ",\"tools\":[";
    bool first = true;
    for (const auto& t : tools) {
        json += first ? "{" : ",{";
        first = false;
        json += "\"name\":\"" + JsonEsc(t.name) + "\",\"description\":\"" +
                JsonEsc(t.description) + "\",\"inputSchema\":" +
                (t.inputSchema.empty() ? "{}" : t.inputSchema) + "}";
    }
    json += "]}";
    return ipc::WriteAgentToolRegister(*transport_, json);
}

bool JKClientSurface::PollToolCall(AgentToolCallMsg& out) {
    std::lock_guard<std::mutex> lk(agentToolMutex_);
    if (pendingToolCalls_.empty()) return false;
    out = pendingToolCalls_.front();
    pendingToolCalls_.pop_front();
    return true;
}

bool JKClientSurface::SendAppCallAsync(uint32_t queryId,
                                       const std::string& app,
                                       const std::string& tool,
                                       const std::string& argsJson) {
    if (!IsConnected()) return false;
    const std::string req =
        "{\"tool\":\"app_call\",\"args\":{\"app\":\"" + JsonEsc(app) +
        "\",\"tool\":\"" + JsonEsc(tool) + "\",\"args\":" +
        (argsJson.empty() ? std::string("{}") : argsJson) + "}}";
    return SendAgentQuery(queryId, req);
}

bool JKClientSurface::SendAppOpenAsync(uint32_t queryId,
                                       const std::string& uri,
                                       const std::string& mime,
                                       const std::string& operation,
                                       const std::string& dataJson) {
    if (!IsConnected()) return false;
    std::string req = "{\"tool\":\"app_open\",\"args\":{\"uri\":\"" +
                      JsonEsc(uri) + "\",\"mime\":\"" + JsonEsc(mime) +
                      "\",\"operation\":\"" + JsonEsc(operation) + "\"";
    if (!dataJson.empty()) req += ",\"data\":" + dataJson;
    req += "}}";
    return SendAgentQuery(queryId, req);
}

bool JKClientSurface::SendSystemDialogAsync(uint32_t queryId,
                                            const std::string& title,
                                            const std::string& message,
                                            const std::string& buttonsJson) {
    if (!IsConnected()) return false;
    std::string req = "{\"tool\":\"system_dialog\",\"args\":{\"title\":\"" +
                      JsonEsc(title) + "\",\"message\":\"" +
                      JsonEsc(message) + "\"";
    if (!buttonsJson.empty()) req += ",\"buttons\":" + buttonsJson;
    req += "}}";
    return SendAgentQuery(queryId, req);
}

bool JKClientSurface::SendAgentToolResult(uint32_t reqId, bool ok,
                                          const std::string& resultJson) {
    if (!IsConnected()) return false;
    return ipc::WriteAgentJson(*transport_, ipc::MsgType::AgentToolResult,
                               reqId, ok ? 1u : 0u, resultJson);
}

} // namespace client
} // namespace jk
