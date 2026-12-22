#ifndef APPS_CLIENTICONEDITAPP_H
#define APPS_CLIENTICONEDITAPP_H

#include <client/JKClientApplication.h>
#include <JKEvent.h>

#include <memory>

struct SDL_Renderer;

namespace jk {

// Separate-process Icon Editor client.
//
// [2026-12-23 docs/120] 레거시 JKDC 위젯(Win95 3D 보드·JKDialog 색 대화상자)을
// 제거하고 갤러리·설정과 같은 디자인 시스템(theme 토큰 + ImGui 한글 폰트 +
// 10-foot 치수)으로 재작성했다. 스프라이트(.spr) 형식과 팔레트는 기능 계약
// 그대로 보존한다.
class ClientIconEditApp : public JKClientApplication {
public:
    ClientIconEditApp();
    ~ClientIconEditApp() override;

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

#endif  // APPS_CLIENTICONEDITAPP_H
