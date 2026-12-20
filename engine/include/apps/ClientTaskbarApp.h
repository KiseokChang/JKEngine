#ifndef CLIENTTASKBARAPP_H
#define CLIENTTASKBARAPP_H

// Desktop shell client (docs/28): registers as the server's shell via
// ShellRegister and renders the taskbar — one button per app window,
// click to focus (and later, minimize-toggle). The server owns NO taskbar
// UI: it only pushes WindowList snapshots; everything below is jkwindow.

#include <client/JKClientApplication.h>
#include <JKButton.h>
#include <JKWindow.h>
#include <functional>
#include <string>
#include <vector>

namespace jk {

// One taskbar button bound to a server window (surfaceId). [2026-12-20
// docs/116 X6] Paints the app icon + Korean display name when the spawn app
// key (or title reverse lookup) resolves; otherwise falls back to the legacy
// title hash-color chip + title. Active / minimized / normal variants shared.
class TaskbarButton : public JKButton {
public:
    TaskbarButton() = default;
    // 네비 셀 모드(스펙 §4): 칩 없이 라벨 중앙 정렬 — 좁은 44px 셀에서
    // 창 버튼 레이아웃(칩+텍스트)의 클립으로 라벨이 안 보이는 실측 수형.
    void SetNavMode(bool v) { navMode_ = v; }

    // [docs/106 §3] 네비 글리프 역할 — 종전에는 표시 문자열("뒤"/"홈"/
    // "최근"/"정리", 시계는 "HH:MM" 5글자)로 분기했다. 문구를 바꾸면 그림이
    // 조용히 퇴화하고, 5바이트+콜론이면 무엇이든 시계로 그려졌다. 역할을
    // enum으로 고정(그림 계약 = 역할, 라벨 = 별도 표시 문자열).
    enum class NavGlyph { None, Back, Home, Recents, Cleanup, Clock };
    void SetNavGlyph(NavGlyph g) { navGlyph_ = g; }
    NavGlyph GetNavGlyph() const { return navGlyph_; }
    bool IsClockCell() const { return navGlyph_ == NavGlyph::Clock; }

    // [2026-11-28] 네비 라벨 = dc 픽셀 blit(자식 표면은 텍스처 스프라이트 불성립).
    void SetLabelPixels(const std::vector<uint8_t>* rgba, int w, int h) {
        labelPixels_ = rgba; labelPixW_ = w; labelPixH_ = h;
    }

    // Rebind in place from a WindowList snapshot (pool reuse — no control
    // teardown, so no flicker and no remove-control API needed).
    void Bind(uint32_t surfaceId, const std::string& title,
              bool active, bool minimized, const std::string& appKey);

    // Click behavior: focus the window; re-clicking the ACTIVE button asks
    // for a minimize toggle instead (docs/28 단계 4).
    void SetOnClickWindow(std::function<void(uint32_t, bool wasActive)> cb) {
        onClickWindow_ = std::move(cb);
    }

    void OnClick() override;
    void OnPaintClient(JKDC& dc) override;

private:
    const std::vector<uint8_t>* labelPixels_ = nullptr;
    int labelPixW_ = 0;
    int labelPixH_ = 0;

public:

private:
    uint32_t surfaceId_ = 0;
    std::string appKey_;   // [2026-12-20 X6] 스폰 앱 키 — 아이콘 해석 근거

public:
    // [2026-11-24] 배치 계산이 '창이 있는 버튼'을 기준으로 삼기 위한 접근자.
    bool HasWindow() const { return surfaceId_ != 0; }

private:
    bool active_ = false;
    bool minimized_ = false;
    bool navMode_ = false;
    NavGlyph navGlyph_ = NavGlyph::None;
    std::function<void(uint32_t, bool)> onClickWindow_;
};

class ClientTaskbarApp : public JKClientApplication {
public:
    ClientTaskbarApp() = default;
    ~ClientTaskbarApp() override;

protected:
    void OnInit() override;
    void OnClose() override;
    bool PreProcessMessage(const JKEvent& ev) override;

private:
    // Frame-less main window with the dark bar background (JKWindow paints a
    // hardcoded light-grey client background otherwise).
    class TaskbarWindow : public JKWindow {
    public:
        explicit TaskbarWindow(const std::string& title) : JKWindow(title) {}
    protected:
        void OnPaintClient(JKDC& dc) override;
    };

    void RefreshWindowList();
    void Relayout();

    // Latest snapshot from GetWindowList (copy of the surface's pending list).
    std::vector<jk::client::ShellWindowInfo> windows_;
    // Fixed pool: WindowListPayload holds at most 32 entries, so buttons are
    // pre-created once and rebound in place (hidden past the window count).
    std::vector<TaskbarButton*> buttons_;
    // 네비 셀(스펙 2026-11-08-jkdesktop-navigation-design §4 — DeX 하단바
    // 관례 좌측: 뒤·홈·최근). 창 버튼 pool과 별개 고정 셀 — Relayout이
    // 창 버튼을 네비 스트립 우측으로 미끼친다.
    TaskbarButton* navBack_ = nullptr;
    TaskbarButton* navHome_ = nullptr;
    TaskbarButton* navRecents_ = nullptr;
    // [셸 2.0 S5 정리 셀 + 트레이 시계(2026-11-09 사용자 결정 — 우측 고정)].
    TaskbarButton* cleanupCell_ = nullptr;
    TaskbarButton* clockCell_ = nullptr;
};

} // namespace jk

#endif // CLIENTTASKBARAPP_H