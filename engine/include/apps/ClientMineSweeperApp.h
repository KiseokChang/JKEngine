#ifndef APPS_CLIENTMINESWEEPERAPP_H
#define APPS_CLIENTMINESWEEPERAPP_H

#include <client/JKClientApplication.h>
#include <JKEvent.h>
#include <memory>

namespace jk {

// Separate-process Minesweeper client. Renders into a server-managed surface via
// JKClientApplication instead of owning a visible SDL window.
//
// [2026-12-20 사용자 "Mines:Time: 정보 안 찍힘"·"디자인이 너무 구림"] UI를
// ImGui + 디자인 시스템(JKUIKit/theme 토큰)으로 재작성 — 갤러리·설정 등 다른
// ImGui 앱과 같은 일관된 팔레트·타이포·10-foot 크기를 쓴다. 게임 로직은
// MineSweeperGame(순수 모델) 그대로, 의미 커서 act/snapshot 계약도 유지한다.
class ClientMineSweeperApp : public JKClientApplication {
public:
    ClientMineSweeperApp();
    ~ClientMineSweeperApp() override;

protected:
    void OnInit() override;
    void OnClose() override;
    void OnThemeChanged() override;
    void OnDisplayScaleChanged() override;
    bool PreProcessMessage(const JKEvent& ev) override;
    bool IsFrameDirty() const override;
    void OnFrameCommitted() override;
    void RenderOverlay(SDL_Renderer* renderer, int w, int h) override;
    // 앱 도구 허브 (스펙 2026-09-19-app-tool-hub §8.2): 코어 펌프가 이 훅으로
    // 중계한다. 의미 커서 act/snapshot (스펙 2026-09-22-semantic-cursor §3).
    bool OnAgentToolCall(const std::string& tool, const std::string& argsJson,
                         std::string& resultJson) override;

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace jk

#endif  // APPS_CLIENTMINESWEEPERAPP_H
