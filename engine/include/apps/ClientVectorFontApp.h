#ifndef APPS_CLIENTVECTORFONTAPP_H
#define APPS_CLIENTVECTORFONTAPP_H

#include <client/JKClientApplication.h>
#include <JKEvent.h>

#include <memory>

struct SDL_Renderer;

namespace jk {

// Separate-process Vector Font (KSSM glyph viewer) client.
// [2026-12-23] 디자인 시스템 ImGui 전환 — JKVectorFont 래스터는
// ui::ImGuiDrawBackend로 ImDrawList에 직접 그린다(원형 데모 문자열/크기 규칙 유지).
class ClientVectorFontApp : public JKClientApplication {
public:
    ClientVectorFontApp();
    ~ClientVectorFontApp() override;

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

#endif  // APPS_CLIENTVECTORFONTAPP_H
