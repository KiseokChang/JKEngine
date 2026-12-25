// Notification center client (agent platform, docs/33). Structure mirrors
// ClientPaletteApp (docs/23 §11.2 taskmgr clock): 16 ms timer re-arms the
// frame gate, every event feeds the ImGui backend before NewFrame, the root
// paints the dark clear color.
#include <apps/ClientNotifyApp.h>
#include <text/JKImGuiFont.h>  // ImGui 한글 폰트 정본
#include <json/JKJson.h>

#include <apps/ClientIdlePolicy.h>
#include <agent/JKAgentJson.h>
#include <imgui_impl_jkwindow.h>
#include "theme/JKThemeImGui.h"
#include <JKTextAtlas.h>
#include <JKWindow.h>
#include <fs/JKFs.h>
#include <SDL.h>

#include <chrono>
#include <cstdio>
// windows.h는 소각됐다(stage-3 task 7) — directory 생성은 std::filesystem(ec
// 중립형), localtime_s는 jk::crt::LocaltimeS 셈(T2)이 소유한다.
#include <filesystem>
#include <port/JKCrtShim.h>

namespace jk {
namespace {
// Root window paints the dark clear color so the surface never flashes white
// behind ImGui's rounded windows (same idiom as the palette).
class NotifyRoot : public JKWindow {
public:
    explicit NotifyRoot(const std::string& title) : JKWindow(title) {}
    void OnPaintClient(JKDC& dc) override {
        const JKRect client = GetClientRect();
        const auto& t = jk::theme::current();
        dc.SetColor(t.appClearBg.r, t.appClearBg.g, t.appClearBg.b, 255);
        dc.FillRect(client);
    }
};
} // namespace

ClientNotifyApp::~ClientNotifyApp() = default;

void ClientNotifyApp::OnInit() {
    auto main = std::make_unique<NotifyRoot>("Notifications");
    main->SetWindowRect(JKRect{ 0, 0, jk::text::ScaleUiPx(420),
                                   jk::text::ScaleUiPx(560) });
    main->SetAttrFlags(WA_CHROMELESS);
    SetMainWindow(std::move(main));

    SetTimerInterval(16); // 틱 = 배송 채널(#89 T1/T2 — 활동·더티 아님)

    LoadConfig();
    LoadHistory();
    UpdateBadge();   // restored unread count survives restart (docs/33)

    ImGui::CreateContext();
    jk::theme::ApplyImGuiTheme(); // JKTheme 팔레트 봉합 (P2 단계 3)
    ImGui::GetIO().IniFilename = nullptr;
    // Notifications carry Korean (trigger titles, [알림] bodies) — the ImGui
    // default font is ASCII-only, so load Malgun Gothic with the Korean
    // ranges. Failure degrades to the default font (English-only UI).
    ImGuiIO& io = ImGui::GetIO();
    // 한국어 폰트 리졸러 계약(docs/63 §4.1) 승계 — 빈 해석은 커스텀 폰트
    // 스킵(내장 기본 글리프; 하드코딩 malgun은 리눅스 AddFont assert 사망).
    koreanFont_ = jk::text::AddImGuiKoreanFont(io.Fonts);
    // Opt into desktop events on the window connection (M2a relaxed push —
    // the palette set the precedent for a regular client subscriber).
    if (jk::client::JKClientSurface* surface = Surface()) {
        surface->SendAgentEventSubscribe(true);
    }
}

void ClientNotifyApp::OnClose() {
    if (imguiReady_) {
        ImGui_ImplJKWindow_Shutdown();
        ImGui::DestroyContext();
        imguiReady_ = false;
    }
}

bool ClientNotifyApp::PreProcessMessage(const JKEvent& ev) {
    ImGui_ImplJKWindow_ProcessJKEvent(ev);
    // [2026-12-25] 입력 이벤트 = 게이트 활동(다른 ImGui 앱 공통 규약). 누락 시
    // 버튼 클릭이 ImGui 큐에만 들어가고 다음 프레임이 그려지지 않는다.
    frameDirty_ = true;
    if (ev.type == JKEventType::Timer) {
        // #89 T2 — Timer 무조건 더티 관용구(스파이크 원장 §1a)의 조건화.
        // 토스트는 도착 프레임에서 그려진다(OnAgentEvent의 frameDirty_ —
        // 에이전트 이벤트는 게이트 활동). 이후 풀알파 3s 구간은 정적 —
        // 무더티. 진행 중(말미 페이드 2s — jk::idle::ToastFading)만 프레임,
        // 소멸 경계 1프레임은 래치로 소각한다.
        const uint64_t now = NowMs();
        if (toastUntilMs_ != 0) {
            if (now < toastUntilMs_) {
                if (jk::idle::ToastFading(toastUntilMs_ - now))
                    frameDirty_ = true;   // 페이드 애니메이션 진행 중
            } else if (toastLatched_) {
                frameDirty_ = true;       // 소멸 경계 — 1프레임(사라짐)
                toastLatched_ = false;
                toastUntilMs_ = 0;
            }
        }
    }
    return true;
}

void ClientNotifyApp::OnFrameCommitted() {
    frameDirty_ = false;
}

void ClientNotifyApp::OnIdle() {
    PollDialogReply();
}

void ClientNotifyApp::RenderOverlay(SDL_Renderer* renderer, int w, int h) {
    if (!imguiReady_) {
        if (!ImGui_ImplJKWindow_Init(renderer))
            return;
        imguiReady_ = true;
    }

    ImGui_ImplJKWindow_NewFrame(1.0f / 60.0f, w, h);
    ImGui::NewFrame();

    BuildUi(w, h);

    ImGui::Render();
    ImGui_ImplJKWindow_RenderDrawData(ImGui::GetDrawData(), renderer);
}

namespace {
// "[HH:MM] 제목 — 본문"; non-agent.notify entries carry their topic prefix so
// mixed subscriptions stay readable. localtime from the stored epoch ms.
std::string FormatEntry(const NotifyEntry& e) {
    time_t t = static_cast<time_t>(e.ts / 1000);
    struct tm lt;
    jk::crt::LocaltimeS(&lt, &t);  // errno_t 규약 — 이 호출부는 반환을 무시한다(원문 동형)
    char hhmm[8];
    std::snprintf(hhmm, sizeof(hhmm), "%02d:%02d", lt.tm_hour, lt.tm_min);
    std::string line = std::string("[") + hhmm + "] ";
    if (e.topic != "agent.notify") line += e.topic + " · ";
    line += e.title.empty() ? std::string("(무제)") : e.title;
    if (!e.body.empty()) line += " — " + e.body;
    return line;
}
} // namespace

void ClientNotifyApp::BuildUi(int w, int h) {
    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(ImVec2((float)w, (float)h));
    if (ImGui::Begin("notify", nullptr,
                     ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove)) {
        // 서버 크롬 타이틀 밴드가 상단을 덮는다 — 다른 앱과 같은 밴드 산식으로
        // 본문을 밴드 아래에서 시작(헤더 버튼이 타이틀바에 가리던 문제 수형).
        ImGui::SetCursorPosY(static_cast<float>(jk::text::AppContentTopOffset()));
        // Header: unread count + actions
        ImGui::Text(koreanFont_ ? "안읽음 %d" : "Unread %d", unread_);
        ImGui::SameLine(ImGui::GetWindowWidth() - 160);
        if (ImGui::Button(koreanFont_ ? "모두 읽음" : "Mark read") && unread_ > 0)
            MarkAllRead();
        ImGui::SameLine();
        // [2026-12-23 docs/131 R1] 파괴 조작 확인 — 서버 소유 공용 대화상자.
        if (ImGui::Button(koreanFont_ ? "지우기" : "Clear") &&
            !history_.empty()) {
            RequestClearConfirm();
        }
        ImGui::Separator();
        // History, newest first; unread entries highlighted amber
        if (ImGui::BeginChild("history", ImVec2(0, -32),
                              ImGuiChildFlags_Borders)) {
            for (int i = static_cast<int>(history_.size()) - 1; i >= 0; --i) {
                const NotifyEntry& e = history_[i];
                if (!e.read)
                    // 의도적 잔존 — 의미색 (P2 테마 스왑 제외)
                    ImGui::PushStyleColor(ImGuiCol_Text,
                                          ImVec4(1.0f, 0.85f, 0.5f, 1.0f));
                // [2026-11-24 감사] 개별 읽음 — 행 클릭으로 그 항목만 읽음 처리
                // (종전엔 '모두 읽음'뿐이었다). 클릭 시 배지·영속 갱신.
                ImGui::PushID(i);
                ImGui::TextWrapped("%s", FormatEntry(e).c_str());
                if (ImGui::IsItemHovered() && ImGui::IsMouseClicked(0) &&
                    !history_[i].read) {
                    history_[i].read = true;
                    unread_ = 0;
                    for (const NotifyEntry& n : history_)
                        if (!n.read) ++unread_;
                    SaveHistory();
                    UpdateBadge();
                    frameDirty_ = true;
                }
                ImGui::PopID();
                if (!e.read) ImGui::PopStyleColor();
            }
        }
        ImGui::EndChild();
        // Toast strip (MVP, docs/33 §제한): newest entry, 5 s on, 2 s fade
        const uint64_t now = NowMs();
        if (now < toastUntilMs_) {
            const uint64_t remain = toastUntilMs_ - now;
            const float alpha =
                remain >= 2000 ? 1.0f : static_cast<float>(remain) / 2000.0f;
            ImGui::PushStyleVar(ImGuiStyleVar_Alpha, alpha);
            ImGui::Separator();
            ImGui::TextWrapped("%s", FormatEntry(toastEntry_).c_str());
            ImGui::PopStyleVar();
        }
    }
    ImGui::End();
}

// 코어 펌프 이관 (docs/54 §4, opus 리뷰 M1): 코어가 유일 드레이너이므로
// 자체 DrainAgentEvents는 영원히 빈 큐를 본다 — 훅으로 건별 수령.
void ClientNotifyApp::OnAgentEvent(const std::string& eventJson) {
    agent::AgentJson json(eventJson);
    std::string topic;
    json.GetStr("topic", topic);
    if (topic.empty()) return;
    // Subscription filter (docs/33): only the configured topics enter
    // the history. Default install is agent.notify only.
    bool wanted = false;
    for (const std::string& t : topics_) wanted |= (t == topic);
    if (!wanted) return;

    NotifyEntry entry;
    entry.topic = topic;
    // Envelope shapes differ by publisher (docs/32 §1): publish_event
    // puts fields under data.*; server-internal pushes (app.crashed,
    // window.*) put title/pid at the top level.
    json.GetObjStr("data", "title", entry.title);
    if (entry.title.empty()) json.GetStr("title", entry.title);
    json.GetObjStr("data", "body", entry.body);
    entry.ts = static_cast<long long>(NowMs());
    entry.read = false;
    history_.push_back(entry);
    ++unread_;
    while (history_.size() > 200) history_.erase(history_.begin());
    SaveHistory();

    toastEntry_ = entry;
    toastUntilMs_ = NowMs() + 5000;
    toastLatched_ = true;   // #89 T2 — 소멸 경계 래치(만료 틱에 1프레임)
    UpdateBadge();
    frameDirty_ = true;
}

void ClientNotifyApp::UpdateBadge() {
    JKWindow* main = GetMainWindow();
    if (!main) return;
    const std::string title = unread_ > 0
        ? "Notifications (" + std::to_string(unread_) + ")"
        : std::string("Notifications");
    if (title == badge_) return;   // no-op guard — SetTitle spams the pipe
    badge_ = title;
    main->SetTitle(title);
    if (jk::client::JKClientSurface* surface = Surface()) {
        surface->SendWindowTitle(title);
    }
}

void ClientNotifyApp::MarkAllRead() {
    for (NotifyEntry& e : history_) e.read = true;
    unread_ = 0;
    SaveHistory();
    UpdateBadge();
    frameDirty_ = true;
}

void ClientNotifyApp::RequestClearConfirm() {
    if (history_.empty() || dialogPending_) return;
    jk::client::JKClientSurface* surface = Surface();
    if (!surface || !surface->IsConnected()) return;
    const uint32_t qid = nextQueryId_++;
    const std::string title =
        koreanFont_ ? "알림 기록 삭제" : "Clear notifications";
    const std::string message =
        koreanFont_
            ? ("알림 기록 " + std::to_string(history_.size()) +
               "개를 모두 지울까요? 되돌릴 수 없습니다.")
            : "Clear all notification history? This cannot be undone.";
    const char* buttons = koreanFont_ ? "[\"지우기\",\"취소\"]"
                                      : "[\"Clear\",\"Cancel\"]";
    if (!surface->SendSystemDialogAsync(qid, title, message, buttons)) return;
    dialogPending_ = true;
    dialogId_ = qid;
    frameDirty_ = true;
}

void ClientNotifyApp::PollDialogReply() {
    if (!dialogPending_) return;
    jk::client::JKClientSurface* surface = Surface();
    if (!surface) return;
    jk::client::AgentReply reply;
    while (surface->PollAgentReply(reply)) {
        if (reply.queryId != dialogId_) continue;
        dialogPending_ = false;
        dialogId_ = 0;
        agent::AgentJson r(reply.json);
        if (r.ok()) {
            int choice = -1;
            r.GetInt("choice", choice);
            if (choice == 0) ClearHistory();
        }
        frameDirty_ = true;
    }
}

void ClientNotifyApp::ClearHistory() {
    history_.clear();
    unread_ = 0;
    toastUntilMs_ = 0;
    toastLatched_ = false;
    SaveHistory();
    UpdateBadge();
    frameDirty_ = true;
}

// ---------------------------------------------------------------------------
// Config + persistence (docs/33)
// ---------------------------------------------------------------------------

std::string ClientNotifyApp::StatePath(const char* name) {
    // jk::fs::GetExecutablePath 흡수 (docs/68 W5). 원문 규약: 추출 실패 시 빈
    // 접두(→ "\state\<name>"), 성공 시 후행 '\' 유지. stage-3 task 7:
    // CreateDirectoryA → std::filesystem::create_directory — 이미 있으면
    // no-op(false), 폴더는 마지막 성분만 만든다(성공 무시, 원문 관측 동형).
    // ec 중립형 필수 — throwing 오버로드 금지(TU 무 try/catch). 뒤이은 조립은
    // fs::path 합성으로 구분자를 플랫폼 몫에 둔다(윈 '\'·리눅스 '/').
    std::string path = jk::fs::GetExecutablePath();
    const size_t slash = path.find_last_of("\\/");
    if (slash != std::string::npos) path.resize(slash + 1);
    std::error_code dirEc;
    std::filesystem::create_directory(
        std::filesystem::path(path) / "state", dirEc);
    dirEc.clear();
    return (std::filesystem::path(path) / "state" / name).string();
}

void ClientNotifyApp::LoadConfig() {
    // {"topics":[{"topic":"agent.notify"}, ...]} — array of objects so the
    // existing AgentJson array accessors work unchanged.
    topics_.clear();
    FILE* f = std::fopen(StatePath("notify.json").c_str(), "rb");
    if (!f) {
        topics_.push_back("agent.notify");   // default subscription
        return;
    }
    std::string buf;
    char chunk[4096];
    size_t got;
    while ((got = std::fread(chunk, 1, sizeof(chunk), f)) > 0)
        buf.append(chunk, got);
    std::fclose(f);
    // JS_ParseJSON requires a NUL-terminated buffer — std::string::c_str()
    // guarantees it (docs/27 lesson 3).
    agent::AgentJson json(buf);
    int count = 0;
    if (json.ok() && json.GetArraySize("topics", count) && count > 0) {
        for (int i = 0; i < count && i < 16; ++i) {
            std::string topic;
            if (json.GetArrStr("topics", i, "topic", topic) && !topic.empty())
                topics_.push_back(topic);
        }
    }
    if (topics_.empty()) topics_.push_back("agent.notify");
}

void ClientNotifyApp::LoadHistory() {
    history_.clear();
    unread_ = 0;
    FILE* f = std::fopen(StatePath("notify_history.json").c_str(), "rb");
    if (!f) return;
    std::string buf;
    char chunk[4096];
    size_t got;
    while ((got = std::fread(chunk, 1, sizeof(chunk), f)) > 0)
        buf.append(chunk, got);
    std::fclose(f);
    agent::AgentJson json(buf);
    int count = 0;
    if (!json.ok() || !json.GetArraySize("entries", count)) return;
    for (int i = 0; i < count; ++i) {
        NotifyEntry entry;
        int read = 0;
        if (!json.GetArrStr("entries", i, "topic", entry.topic)) continue;
        json.GetArrStr("entries", i, "title", entry.title);
        json.GetArrStr("entries", i, "body", entry.body);
        int ts = 0;
        json.GetArrInt("entries", i, "ts", ts);
        entry.ts = static_cast<long long>(ts) * 1000;   // stored epoch sec
        json.GetArrInt("entries", i, "read", read);
        entry.read = (read != 0);
        if (!entry.read) ++unread_;
        history_.push_back(std::move(entry));
    }
}

void ClientNotifyApp::SaveHistory() {
    std::string out = "{\"entries\":[";
    for (size_t i = 0; i < history_.size(); ++i) {
        const NotifyEntry& e = history_[i];
        if (i) out += ",";
        out += "{\"topic\":\"" + EscapeJson(e.topic) + "\"";
        out += ",\"title\":\"" + EscapeJson(e.title) + "\"";
        out += ",\"body\":\"" + EscapeJson(e.body) + "\"";
        // ts is epoch seconds (fits int for the next ~60 years); AgentJson
        // array accessors are int-based.
        out += ",\"ts\":" + std::to_string(e.ts / 1000);
        out += ",\"read\":" + std::string(e.read ? "1" : "0");
        out += "}";
    }
    out += "]}";
    FILE* f = std::fopen(StatePath("notify_history.json").c_str(), "wb");
    if (!f) return;
    std::fwrite(out.data(), 1, out.size(), f);
    std::fclose(f);
}

std::string ClientNotifyApp::EscapeJson(const std::string& in) {
    // [docs/106 §2-5 통합] 구현 = json/JKJson.cpp (EscapeStrict)
    return jk::json::EscapeStrict(in);
}

uint64_t ClientNotifyApp::NowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}


// P3 theme hot-swap (docs/52): the palette was snapshotted into ImGuiStyle
// at OnInit - re-apply it after a preset swap.
void ClientNotifyApp::OnThemeChanged() { jk::theme::ApplyImGuiTheme(); }

} // namespace jk