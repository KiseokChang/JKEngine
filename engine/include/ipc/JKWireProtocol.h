#ifndef JKWIREPROTOCOL_H
#define JKWIREPROTOCOL_H

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>
#include <string>

namespace jk {
namespace ipc {

// Wire format magic: "JK" version 1 (0x4A = 'J', 0x4B = 'K').
constexpr uint32_t kWireMagic = 0x4A4B0001;

// docs/68 W1b — a corrupt/hostile length in the wire header must not become a
// huge allocation. The largest legitimate payload observed is a capture reply
// (≤ a few MiB); 64 MiB leaves headroom without enabling alloc bombs. A header
// length above this cap fails ReadMessage closed before any assign.
constexpr uint32_t kMaxWirePayload = 64u * 1024 * 1024;

enum class MsgType : uint32_t {
    Hello         = 1,
    HelloAck      = 2,
    CreateSurface = 3,
    SurfaceCreated= 4,
    CommitSurface = 5,
    InputEvent    = 6,
    TimerEvent    = 7,
    AudioCommand  = 8,
    Close         = 9,
    // Server -> client: the surface was resized. The client must remap the
    // shared memory named in the payload (a new mapping per generation —
    // Windows file mappings cannot grow in place) and re-layout at w x h.
    ResizeSurface = 10,
    // Shell protocol (docs/28): a client registers as the desktop shell
    // (taskbar) and receives window-list snapshots; shell commands flow
    // back client -> server. This is the seed of the privileged shell API.
    ShellRegister  = 11,  // C -> S: register as the (single) shell client
    WindowList     = 12,  // S -> C: full window-list snapshot (shell + subscribers)
    WindowActivate = 13,  // C -> S: focus (+restore) a window
    ShellRegisterAck = 14, // S -> C: shell role granted (1) or denied (0)
    // C -> S: show/hide the window (taskbar active-button re-click). Same
    // {surfaceId} payload as WindowActivate.
    WindowMinimizeToggle = 15,
    // C -> S: opt in/out of WindowList snapshot pushes without claiming the
    // single shell slot — utility windows (taskmgr, docs/23 §11.2) use this.
    WindowListSubscribe = 16,
    // Desktop Agent API (docs/superpowers/specs/2026-09-09-desktop-agent-platform-design.md §3).
    // Control-only connections (no surface / shared memory) talk to the
    // server through these.
    AgentQuery          = 17, // C -> S: query (queryId + JSON)
    AgentReply          = 18, // S -> C: query result (queryId + ok + JSON)
    AgentEventSubscribe = 19, // C -> S: subscribe to AgentEvent pushes
    AgentEvent          = 20, // S -> C: desktop event push (JSON)
    // C -> S: the client updates its own window title (UTF-8 payload, capped
    // at 96 bytes server-side). The unread-count badge of the notification
    // center (docs/33) rides on this — the taskbar button text follows the
    // WindowList push. docs/28 예고 "SetTitle C->S" 확장.
    WindowTitle         = 21,
    // 앱 도구 허브 (스펙 2026-09-19-app-tool-hub §3): 앱이 런치 시 자기
    // 도구를 선언하고, 서버가 에이전트의 도구 호출을 중계한다.
    AgentToolRegister = 22, // C -> S: {jsonLen + JSON {app, tools:[{name, description, inputSchema}]}}
    AgentToolCall     = 23, // S -> C: {reqId + jsonLen + JSON {app, tool, args}}
    AgentToolResult   = 24, // C -> S: AgentReplyHeader와 동일 레이아웃 {reqId, ok, jsonLen}
    // C -> S: 타이틀 바 패스스루 선언 (docs/67 단 2). surface 로컬 px 사각형 —
    // 이 안의 MouseDown은 크롬 그랩(이동/더블클릭 최대화)을 시작하지 않고 클라로
    // 전달된다. 서버가 수신 시 리사이즈 링·닫기/최대화 박스를 잘라낸다(fail-closed).
    // 레거시 enum 호환(docs/65 교훈) — 끝에만 추가.
    TitlePassthrough  = 25,
    // 미디어 인덱스 (스펙 2026-11-28-media-index-gallery-design §4.4) — 역시
    // 레거시 enum 호환을 위해 끝에 추가. 본문 JSON 계약은
    // include/media/JKMediaJson.h, 페이로드 레이아웃은 아래 Media*Header.
    MediaQuery          = 26, // C -> S: {queryId, jsonLen} + 쿼리 JSON
    MediaReply          = 27, // S -> C: {queryId, ok, jsonLen} + 응답 JSON
    MediaEventSubscribe = 28, // C -> S: {subscribe}
    MediaEvent          = 29, // S -> C: {jsonLen} + 이벤트 JSON
    MediaMutate         = 30, // C -> S: {reqId, jsonLen} + op JSON
    MediaThumbWanted    = 31, // C -> S: {jsonLen} + 배치 JSON(ids/class/gen)
    MediaThumbReady     = 32  // S -> C: {id, ok, w, h, clsLen, pathLen} + cls + path
};

#pragma pack(push, 1)
struct WireHeader {
    uint32_t magic = kWireMagic;
    uint32_t type  = 0;
    uint32_t length = 0;
};

// Protocol payload structures shared by server and client.
// All payloads are trivially-copyable and sent raw over the wire.

// Client -> server with MsgType::Hello. Protocol v2 adds the client's OS
// process id: window-list entries carry it so utility windows can query
// per-process stats (GetProcessTimes/GetProcessMemoryInfo) directly, keeping
// the server a dumb compositor (docs/23 §11.2). v1 Hellos (4 bytes) are
// accepted; pid then reads as 0.
struct HelloPayload {
    uint32_t protocolVersion = 2;
    uint32_t pid = 0;
};

struct SurfaceCreatePayload {
    int32_t  width = 0;
    int32_t  height = 0;
    char     title[128] = {};
};

struct SurfaceCreatedPayload {
    uint32_t surfaceId = 0;
    char     shmName[256] = {};
};

struct DirtyRect {
    int32_t x = 0;
    int32_t y = 0;
    int32_t w = 0;
    int32_t h = 0;
};

struct CommitSurfaceHeader {
    uint32_t surfaceId = 0;
    uint32_t dirtyCount = 0;
    // Followed by dirtyCount DirtyRect entries.
};

struct SurfaceMovePayload {
    uint32_t surfaceId = 0;
    int32_t  x = 0;
    int32_t  y = 0;
    int32_t  width = 0;
    int32_t  height = 0;
};

// Server -> client with MsgType::ResizeSurface. shmName is a fresh mapping
// (Local\JKSurfaceShm_<id>_<gen>) sized w*h*4.
struct SurfaceResizePayload {
    uint32_t surfaceId = 0;
    int32_t  width = 0;
    int32_t  height = 0;
    char     shmName[256] = {};
};

// Client -> server with MsgType::ShellRegister: the sender wants to act as
// the desktop shell (taskbar). One shell at a time — the server denies later
// registrations with a ShellRegisterAck. dockEdge: 0 = bottom edge (v1);
// barHeight: requested bar thickness in logical points (0 = surface decides).
struct ShellRegisterPayload {
    uint32_t protocolVersion = 1;
    uint32_t dockEdge = 0;
    uint32_t barHeight = 0;
};

// Server -> client with MsgType::ShellRegisterAck: shell role granted
// (accepted = 1) or denied (0, e.g. another shell is already active).
struct ShellRegisterAckPayload {
    uint32_t accepted = 0;
};

// Window-list entry (docs/28). flags: bit0 = active (keyboard focus),
// bit1 = minimized (layer hidden server-side). pid: the client's OS process
// id, self-reported in Hello v2 (0 for legacy clients).
struct ShellWindowEntry {
    uint32_t surfaceId = 0;
    uint32_t flags = 0;
    uint32_t pid = 0;
    char     title[128] = {};
    // [2026-12-20 docs/116 X6] 스폰 앱 키("gallery" 등) — 작업표시줄 창
    // 버튼의 아이콘/표시명 해석 근거. 빈 문자열 = 미상(제목 역조회/해시 칩
    // 폴백). 기존 필드 뒤에 붙어 앞 오프셋은 불변.
    char     app[40] = {};
};

// Server -> shell client with MsgType::WindowList: a FULL snapshot. The
// receiver replaces its entire view with this list (idempotent, so a
// restarted shell heals itself from the next snapshot).
struct WindowListPayload {
    uint32_t         count = 0;
    ShellWindowEntry windows[32] = {};
};

// ShellWindowEntry::flags bits.
constexpr uint32_t kShellWindowActive = 1u << 0;     // has keyboard focus
constexpr uint32_t kShellWindowMinimized = 1u << 1;  // layer hidden server-side

// Client -> server with MsgType::WindowActivate: focus the window (and
// restore it first when it is minimized).
struct WindowActivatePayload {
    uint32_t surfaceId = 0;
};

// Client -> server with MsgType::WindowListSubscribe: opt in to (subscribe=1)
// or out of (0) WindowList snapshot pushes. Unlike the shell (excluded from
// its own list, chrome-exempt) a subscriber is a regular window and appears
// in the snapshot it receives.
struct WindowListSubscribePayload {
    uint32_t subscribe = 0;
};

// --- Desktop Agent API ----------------------------------------------------
// AgentQuery / AgentReply / AgentEvent payloads are "fixed header followed by
// jsonLen bytes of UTF-8 JSON" — the same "Followed by N entries" convention
// as CommitSurfaceHeader. The JSON is the tool name/args on the way in and a
// result object on the way out (docs/superpowers/specs/2026-09-09 §3, §4).

#pragma pack(push, 1)
struct AgentQueryHeader {
    uint32_t queryId = 0;   // request/response correlation id
    uint32_t jsonLen = 0;
};
struct AgentReplyHeader {
    uint32_t queryId = 0;
    uint32_t ok = 0;        // 1 = success, 0 = tool-level failure (JSON carries error)
    uint32_t jsonLen = 0;
};
struct AgentEventHeader {
    uint32_t jsonLen = 0;
};
#pragma pack(pop)

#pragma pack(push, 1)
// 앱 도구 허브 (스펙 §3): 등록은 AgentEvent와 같은 {jsonLen} 헤더, 중계는
// {reqId, jsonLen}. 결과는 AgentReplyHeader({queryId, ok, jsonLen})를
// 그대로 재사용 — queryId 자리가 reqId다.
struct AgentToolRegisterHeader {
    uint32_t jsonLen = 0;
};
struct AgentToolCallHeader {
    uint32_t reqId = 0;  // 서버 채번 — AgentToolResult가 에코 (0 = 등록 ack)
    uint32_t jsonLen = 0;
};
#pragma pack(pop)

struct AgentEventSubscribePayload {
    uint32_t subscribe = 0;
};

// Client -> server with MsgType::TitlePassthrough (docs/67 단 2). Surface-
// local px. w==0 || h==0 이면 해제. 사각형 1개만 유지(재선언 = 교체). 서버가
// 리사이즈 링·닫기/최대화 박스를 잘라내므로 클라가 크롬을 침벑해 선언해도
// fail-closed로 보호된다.
struct TitlePassthroughPayload {
    int32_t x = 0;
    int32_t y = 0;
    int32_t w = 0;
    int32_t h = 0;
};

// --- 미디어 인덱스 (스펙 2026-11-28-media-index-gallery-design §4.4) --------
// 모든 페이로드 = 고정 헤더 + 본문 바이트. 본문 JSON 계약은
// include/media/JKMediaJson.h. MediaThumbReady만 JSON이 아니라 cls/path
// 두 문자열을 길이로 이어 붙인다(캐시 경로는 UTF-8, cls는 ASCII).
#pragma pack(push, 1)
struct MediaQueryHeader {
    uint32_t queryId = 0;
    uint32_t jsonLen = 0;
};
struct MediaReplyHeader {
    uint32_t queryId = 0;
    uint32_t ok = 0;  // 1 = 성공, 0 = 실패(본문 JSON이 사유를 들 수 있음)
    uint32_t jsonLen = 0;
};
struct MediaEventSubscribeHeader {
    uint32_t subscribe = 0;
};
struct MediaEvent {
    uint32_t jsonLen = 0;
};
struct MediaMutateHeader {
    uint32_t reqId = 0;  // 서버 채번 아님 — 클라 채번, MediaReply가 에코
    uint32_t jsonLen = 0;
};
struct MediaThumbWantedHeader {
    uint32_t jsonLen = 0;
};
struct MediaThumbReadyHeader {
    uint64_t id = 0;
    uint32_t ok = 0;
    uint32_t w = 0;
    uint32_t h = 0;
    uint32_t clsLen = 0;
    uint32_t pathLen = 0;
};
#pragma pack(pop)

enum class InputEventType : uint32_t {
    None       = 0,
    MouseMove  = 1,
    MouseDown  = 2,
    MouseUp    = 3,
    MouseWheel = 4,
    KeyDown    = 5,
    KeyUp      = 6,
    Char       = 7,
    TextEditing= 8,
    // S -> C: the server polled a change in the OS IME conversion mode
    // (option = JKPlatform::ImeMode). The 한/영 toggle key is swallowed by
    // the OS IME and never reaches SDL (docs/61 §16 measured — VK_HANGUL
    // produces no KEYDOWN/KEYUP), so the state is the only observable.
    ImeChanged = 9,
    // S -> C: the server's low-level keyboard hook observed a physical
    // 한/영 toggle key press (docs/61 §16.1 — the OS IME swallows the key so
    // it never reaches SDL, and the modern Korean IME never updates the
    // legacy IMM conversion flags, leaving no readable absolute state).
    // option unused.
    ImeToggle  = 10,
    // S -> C: the server's low-level keyboard hook observed a physical 한자
    // key (LANG2 / VK_HANJA 0x19, docs/66 — O1 한자 변환 진입). Swallowed by
    // the OS IME like VK_HANGUL (docs/61:313), so this hook is the only
    // observable. option unused. Appended at END to keep stale .o files with
    // the old enumeration compatible (docs/65 lesson).
    ImeHanja   = 11
};

struct InputEventPayload {
    uint32_t         surfaceId = 0;
    InputEventType   type = InputEventType::None;
    int32_t          x = 0;       // Surface-local coordinate or wheel delta.
    int32_t          y = 0;
    int32_t          dx = 0;      // Relative motion / wheel delta.
    int32_t          dy = 0;
    uint32_t         keyCode = 0; // SDL keycode or mouse button.
    uint32_t         detail = 0;  // Click count / repeat / modifiers.
    uint32_t         option = 0;
    char             text[64] = {};
};
#pragma pack(pop)

struct Message {
    MsgType type = MsgType::Close;
    std::vector<uint8_t> payload;
};

// Abstract byte transport used by the wire protocol.
// Named-pipe and socket transports implement this interface.
class IWireTransport {
public:
    virtual ~IWireTransport() = default;

    // Write exactly len bytes. Returns false on failure.
    virtual bool Write(const void* data, size_t len) = 0;

    // Read exactly len bytes. Returns false on failure or EOF.
    virtual bool Read(void* data, size_t len) = 0;

    // Close the transport. Safe to call multiple times.
    virtual void Close() = 0;

    // True if the transport is still connected.
    virtual bool IsConnected() const = 0;

    // Abort any in-flight blocking I/O so a thread parked in Read() wakes up
    // and reports failure (docs/68 W1a — was a concrete JKPipeTransport
    // method; a socket transport has no overlapped I/O, hence the no-op
    // default, matching the posix-socket close path).
    virtual void CancelPendingIo() {}
};

// Send a single message. The payload may be empty.
bool WriteMessage(IWireTransport& transport, MsgType type,
                  const std::vector<uint8_t>& payload);

// Receive a single message. Blocks until a complete message arrives or the
// transport is closed.
bool ReadMessage(IWireTransport& transport, Message& out);

// Convenience helpers for fixed-size payloads.
bool WriteMessage(IWireTransport& transport, MsgType type,
                  const void* data, size_t len);

template <typename T>
bool WriteMessage(IWireTransport& transport, MsgType type, const T& payload) {
    static_assert(std::is_trivially_copyable<T>::value, "wire payload must be POD");
    return WriteMessage(transport, type, &payload, sizeof(T));
}

// Writer for AgentQuery / AgentReply / AgentEvent. Returns false for other
// message types. An empty json still sends the bare header.
bool WriteAgentJson(IWireTransport& transport, MsgType type,
                    uint32_t queryId, uint32_t ok, const std::string& json);

// Extract header + JSON from an AgentQuery / AgentReply / AgentEvent Message.
// Returns false for other types or a truncated payload.
bool ReadAgentJson(const Message& msg, uint32_t& queryId, uint32_t& ok,
                   std::string& json);

// --- 앱 도구 허브 (스펙 2026-09-19-app-tool-hub §3) -------------------------
// 앱 -> 서버: 자기 도구 목록을 JSON으로 선언 (런치 시 1회).
bool WriteAgentToolRegister(IWireTransport& transport, const std::string& json);
bool ReadAgentToolRegister(const Message& msg, std::string& json);
// 서버 -> 앱: 에이전트의 도구 호출 중계 (reqId는 서버 채번).
bool WriteAgentToolCall(IWireTransport& transport, uint32_t reqId,
                        const std::string& json);
bool ReadAgentToolCall(const Message& msg, uint32_t& reqId, std::string& json);

// --- 미디어 인덱스 와이어 헬퍼 (스펙 §4.4) ----------------------------------
// 헤더 인라인인 이유: JKWireProtocol.cpp는 jkcore 소속이고 Task 6은 클라
// 표면까지만 소유한다. Task 7의 서버 수신 분기가 같은 헬퍼를 그대로 쓴다.
namespace media_wire_detail {
// 본문 길이 상한과 "정확히 헤더 + 본문" 불변식(ReadAgentJson과 같은 엄격도).
inline bool PayloadShapeOk(const std::vector<uint8_t>& payload,
                           std::size_t headerLen, uint32_t bodyLen) {
    return bodyLen <= kMaxWirePayload &&
           payload.size() == headerLen + static_cast<std::size_t>(bodyLen);
}
}  // namespace media_wire_detail

// C -> S: MediaQuery(queryId) / MediaMutate(reqId). 반환 = false면 미전송.
inline bool WriteMediaJson(IWireTransport& transport, MsgType type, uint32_t id,
                           const std::string& json) {
    if (type != MsgType::MediaQuery && type != MsgType::MediaMutate) return false;
    const std::size_t headerLen = (type == MsgType::MediaQuery)
                                      ? sizeof(MediaQueryHeader)
                                      : sizeof(MediaMutateHeader);
    if (json.size() > kMaxWirePayload - headerLen) return false;
    const uint32_t jsonLen = static_cast<uint32_t>(json.size());
    std::vector<uint8_t> payload(headerLen + jsonLen);
    if (type == MsgType::MediaQuery) {
        MediaQueryHeader h{id, jsonLen};
        std::memcpy(payload.data(), &h, sizeof(h));
    } else {
        MediaMutateHeader h{id, jsonLen};
        std::memcpy(payload.data(), &h, sizeof(h));
    }
    if (jsonLen)
        std::memcpy(payload.data() + headerLen, json.data(), jsonLen);
    return WriteMessage(transport, type, payload);
}

// S -> C: MediaReply.
inline bool WriteMediaReply(IWireTransport& transport, uint32_t queryId,
                            bool ok, const std::string& json) {
    const std::size_t headerLen = sizeof(MediaReplyHeader);
    if (json.size() > kMaxWirePayload - headerLen) return false;
    const uint32_t jsonLen = static_cast<uint32_t>(json.size());
    std::vector<uint8_t> payload(headerLen + jsonLen);
    MediaReplyHeader h{queryId, ok ? 1u : 0u, jsonLen};
    std::memcpy(payload.data(), &h, sizeof(h));
    if (jsonLen) std::memcpy(payload.data() + headerLen, json.data(), jsonLen);
    return WriteMessage(transport, MsgType::MediaReply, payload);
}

inline bool WriteMediaEventSubscribe(IWireTransport& transport, bool subscribe) {
    MediaEventSubscribeHeader h{subscribe ? 1u : 0u};
    return WriteMessage(transport, MsgType::MediaEventSubscribe, &h, sizeof(h));
}

// S -> C: MediaEvent.
inline bool WriteMediaEvent(IWireTransport& transport, const std::string& json) {
    const std::size_t headerLen = sizeof(MediaEvent);
    if (json.size() > kMaxWirePayload - headerLen) return false;
    const uint32_t jsonLen = static_cast<uint32_t>(json.size());
    std::vector<uint8_t> payload(headerLen + jsonLen);
    MediaEvent h{jsonLen};
    std::memcpy(payload.data(), &h, sizeof(h));
    if (jsonLen) std::memcpy(payload.data() + headerLen, json.data(), jsonLen);
    return WriteMessage(transport, MsgType::MediaEvent, payload);
}

// C -> S: MediaThumbWanted (배치 JSON).
inline bool WriteMediaThumbWanted(IWireTransport& transport,
                                  const std::string& json) {
    const std::size_t headerLen = sizeof(MediaThumbWantedHeader);
    if (json.size() > kMaxWirePayload - headerLen) return false;
    const uint32_t jsonLen = static_cast<uint32_t>(json.size());
    std::vector<uint8_t> payload(headerLen + jsonLen);
    MediaThumbWantedHeader h{jsonLen};
    std::memcpy(payload.data(), &h, sizeof(h));
    if (jsonLen) std::memcpy(payload.data() + headerLen, json.data(), jsonLen);
    return WriteMessage(transport, MsgType::MediaThumbWanted, payload);
}

// S -> C: MediaThumbReady. w/h < 0는 0으로 보낸다(성공 응답만 실수).
inline bool WriteMediaThumbReady(IWireTransport& transport, uint64_t id, bool ok,
                                 int w, int h, const std::string& cls,
                                 const std::string& path) {
    const std::size_t headerLen = sizeof(MediaThumbReadyHeader);
    if (cls.size() + path.size() > kMaxWirePayload - headerLen) return false;
    MediaThumbReadyHeader hdr{};
    hdr.id = id;
    hdr.ok = ok ? 1u : 0u;
    hdr.w = w > 0 ? static_cast<uint32_t>(w) : 0u;
    hdr.h = h > 0 ? static_cast<uint32_t>(h) : 0u;
    hdr.clsLen = static_cast<uint32_t>(cls.size());
    hdr.pathLen = static_cast<uint32_t>(path.size());
    std::vector<uint8_t> payload(headerLen + cls.size() + path.size());
    std::memcpy(payload.data(), &hdr, sizeof(hdr));
    if (!cls.empty())
        std::memcpy(payload.data() + headerLen, cls.data(), cls.size());
    if (!path.empty())
        std::memcpy(payload.data() + headerLen + cls.size(), path.data(),
                    path.size());
    return WriteMessage(transport, MsgType::MediaThumbReady, payload);
}

// 판독기 — 실패 시 출력은 "없음"으로 초기화한다(부분 판독 없음).
inline bool ReadMediaJson(const Message& msg, uint32_t& id, bool& ok,
                          std::string& json) {
    id = 0; ok = false; json.clear();
    std::size_t headerLen = 0;
    uint32_t jsonLen = 0;
    if (msg.type == MsgType::MediaQuery) {
        if (msg.payload.size() < sizeof(MediaQueryHeader)) return false;
        MediaQueryHeader h; std::memcpy(&h, msg.payload.data(), sizeof(h));
        id = h.queryId; jsonLen = h.jsonLen;
        headerLen = sizeof(h);
    } else if (msg.type == MsgType::MediaMutate) {
        if (msg.payload.size() < sizeof(MediaMutateHeader)) return false;
        MediaMutateHeader h; std::memcpy(&h, msg.payload.data(), sizeof(h));
        id = h.reqId; jsonLen = h.jsonLen;
        headerLen = sizeof(h);
    } else if (msg.type == MsgType::MediaReply) {
        if (msg.payload.size() < sizeof(MediaReplyHeader)) return false;
        MediaReplyHeader h; std::memcpy(&h, msg.payload.data(), sizeof(h));
        id = h.queryId; ok = (h.ok != 0); jsonLen = h.jsonLen;
        headerLen = sizeof(h);
    } else if (msg.type == MsgType::MediaEvent) {
        if (msg.payload.size() < sizeof(MediaEvent)) return false;
        MediaEvent h; std::memcpy(&h, msg.payload.data(), sizeof(h));
        jsonLen = h.jsonLen;
        headerLen = sizeof(h);
    } else if (msg.type == MsgType::MediaThumbWanted) {
        if (msg.payload.size() < sizeof(MediaThumbWantedHeader)) return false;
        MediaThumbWantedHeader h; std::memcpy(&h, msg.payload.data(), sizeof(h));
        jsonLen = h.jsonLen;
        headerLen = sizeof(h);
    } else {
        return false;
    }
    if (!media_wire_detail::PayloadShapeOk(msg.payload, headerLen, jsonLen))
        return false;
    json.assign(reinterpret_cast<const char*>(msg.payload.data()) + headerLen,
                jsonLen);
    return true;
}

// convenience: MediaEventSubscribe.
inline bool ReadMediaEventSubscribe(const Message& msg, bool& subscribe) {
    subscribe = false;
    if (msg.type != MsgType::MediaEventSubscribe ||
        msg.payload.size() != sizeof(MediaEventSubscribeHeader))
        return false;
    MediaEventSubscribeHeader h; std::memcpy(&h, msg.payload.data(), sizeof(h));
    subscribe = (h.subscribe != 0);
    return true;
}

// MediaThumbReady 판독.
inline bool ReadMediaThumbReady(const Message& msg, uint64_t& id, bool& ok,
                                int& w, int& h, std::string& cls,
                                std::string& path) {
    id = 0; ok = false; w = 0; h = 0; cls.clear(); path.clear();
    if (msg.type != MsgType::MediaThumbReady) return false;
    if (msg.payload.size() < sizeof(MediaThumbReadyHeader)) return false;
    MediaThumbReadyHeader hh; std::memcpy(&hh, msg.payload.data(), sizeof(hh));
    const std::size_t headerLen = sizeof(hh);
    if (msg.payload.size() != headerLen + static_cast<std::size_t>(hh.clsLen) +
                                   static_cast<std::size_t>(hh.pathLen))
        return false;
    id = hh.id;
    ok = (hh.ok != 0);
    w = static_cast<int>(hh.w);
    h = static_cast<int>(hh.h);
    const char* body =
        reinterpret_cast<const char*>(msg.payload.data()) + headerLen;
    cls.assign(body, hh.clsLen);
    path.assign(body + hh.clsLen, hh.pathLen);
    return true;
}

} // namespace ipc
} // namespace jk

#endif // JKWIREPROTOCOL_H
