#ifndef APPS_CLIENTVECTORAPP_H
#define APPS_CLIENTVECTORAPP_H

#include <client/JKClientApplication.h>
#include <JKEvent.h>

#include <memory>

struct SDL_Renderer;

namespace jk {

// Separate-process Vector (Bezier editor) client.
// [2026-12-23 docs/120] 레거시 JKDC 캔버스/버튼을 디자인 시스템 ImGui로 재작성.
// BezierPlane 기저 변환·평가 엔진은 원형 그대로.
class ClientVectorApp : public JKClientApplication {
public:
    ClientVectorApp();
    ~ClientVectorApp() override;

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

#endif  // APPS_CLIENTVECTORAPP_H
