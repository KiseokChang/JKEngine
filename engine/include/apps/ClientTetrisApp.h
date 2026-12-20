#ifndef APPS_CLIENTTETRISAPP_H
#define APPS_CLIENTTETRISAPP_H

#include <client/JKClientApplication.h>
#include <JKEvent.h>
#include <memory>

namespace jk {

// Separate-process Tetris client. Renders into a server-managed surface via
// JKClientApplication instead of owning a visible SDL window.
//
// [2026-12-20 사용자 "디자인이 너무 구림"] UI를 ImGui + 디자인 시스템(테마 토큰·
// ImGui 한글 폰트·10-foot 치수)으로 재작성 — 게임 모델(TetrisGame)은 그대로,
// 터치/마우스 버튼 조작 + 키보드 + 다음 조각 패널 + 일시정지/게임오버 오버레이.
class ClientTetrisApp : public JKClientApplication {
public:
    ClientTetrisApp();
    ~ClientTetrisApp() override;

protected:
    void OnInit() override;
    void OnClose() override;
    void OnThemeChanged() override;
    void OnDisplayScaleChanged() override;
    bool PreProcessMessage(const JKEvent& ev) override;
    bool IsFrameDirty() const override;
    void OnFrameCommitted() override;
    void RenderOverlay(SDL_Renderer* renderer, int w, int h) override;

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace jk

#endif  // APPS_CLIENTTETRISAPP_H
