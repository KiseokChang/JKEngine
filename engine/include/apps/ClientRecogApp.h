#ifndef APPS_CLIENTRECOGAPP_H
#define APPS_CLIENTRECOGAPP_H

#include <client/JKClientApplication.h>
#include <JKEvent.h>

#include <memory>

struct SDL_Renderer;

namespace jk {

// Separate-process Stroke Recognition client.
//
// [2026-12-23 docs/120] 레거시 JKDC 입력 보드/리스트를 디자인 시스템
// ImGui 화면으로 재작성. 획 필터·정규화·인식 규칙(유지 점 수)은 원형 그대로.
class ClientRecogApp : public JKClientApplication {
public:
    ClientRecogApp();
    ~ClientRecogApp() override;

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

#endif  // APPS_CLIENTRECOGAPP_H
