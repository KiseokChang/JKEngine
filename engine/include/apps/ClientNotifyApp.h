#ifndef CLIENTNOTIFYAPP_H
#define CLIENTNOTIFYAPP_H

// Notification center client (agent platform, docs/33): an ImGui window
// client (palette/taskmgr template) that subscribes to desktop agent events
// on its own window connection and keeps the single notification history
// (spec §7). MVP surface: in-window toast strip + unread-count title badge
// (MsgType::WindowTitle); a screen-corner toast needs the shell track later.

#include <client/JKClientApplication.h>
#include <cstdint>
#include <string>
#include <vector>

namespace jk {

// One notification in the center's history (docs/33). ts is epoch ms.
struct NotifyEntry {
    std::string topic;
    std::string title;
    std::string body;
    long long ts = 0;
    bool read = false;
};

class ClientNotifyApp : public JKClientApplication {
public:
    ClientNotifyApp() = default;
    ~ClientNotifyApp() override;

protected:
    void OnInit() override;
    void OnClose() override;
    void OnIdle() override;
    void OnThemeChanged() override;  // ImGui palette re-apply (docs/52)
    bool PreProcessMessage(const JKEvent& ev) override;
    bool IsFrameDirty() const override { return frameDirty_; }
    void OnFrameCommitted() override;
    void RenderOverlay(SDL_Renderer* renderer, int w, int h) override;

private:
    void BuildUi(int w, int h);
    // 코어 펌프 이관 (docs/54 §4): 코어가 유일 드레이너 — 훅으로 건별 수령.
    void OnAgentEvent(const std::string& eventJson) override;
    // Title badge (docs/33): "Notifications (N)" while N unread entries —
    // rides MsgType::WindowTitle so the taskbar button text follows.
    void UpdateBadge();
    void MarkAllRead();
    void ClearHistory();
    void RequestClearConfirm();
    void PollDialogReply();
    // Config + persistence (docs/33 §state): <exeDir>\state\notify.json
    // {"topics":[{"topic":"agent.notify"},...]} and notify_history.json
    // {"entries":[...]}. Missing files fall back to the default topic and
    // an empty history; a corrupt history starts empty.
    static std::string StatePath(const char* name);
    void LoadConfig();
    void LoadHistory();
    void SaveHistory();
    static std::string EscapeJson(const std::string& in);
    static uint64_t NowMs();

    bool frameDirty_ = true;
    bool dialogPending_ = false;         // 공용 대화상자 질의 대기
    uint32_t dialogId_ = 0;
    uint32_t nextQueryId_ = 1;
    bool imguiReady_ = false;
    bool koreanFont_ = false;   // Malgun Gothic loaded (hangul-capable)

    std::vector<std::string> topics_;    // subscription filter (Task 3)
    std::vector<NotifyEntry> history_;   // newest last, capped at 200
    int unread_ = 0;

    // In-window toast strip (MVP — a screen-corner toast needs the shell
    // track, docs/33 §제한): the newest entry shows for 5 s, 2 s fade-out.
    NotifyEntry toastEntry_;
    uint64_t toastUntilMs_ = 0;
    // #89 T2 — 소멸 경계 래치: 토스트가 살아 있는 사이(래치=참) 만료 틱에
    // 1프레임만 더티(사라짐) — 풀알파 3s 구간과 소멸 후는 무더티. 산치 원문
    // = jk::idle::ToastFading(include/apps/ClientIdlePolicy.h).
    bool toastLatched_ = false;
    std::string badge_;   // last title sent — UpdateBadge skips no-ops
};

} // namespace jk

#endif // CLIENTNOTIFYAPP_H