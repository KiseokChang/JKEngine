#ifndef CLIENTJANGOAPP_H
#define CLIENTJANGOAPP_H

#include <client/JKClientApplication.h>
#include <JKEvent.h>

#include <memory>

struct SDL_Renderer;

namespace jk {

// Server-mode client module wrapper for the JANGO launcher.
// [2026-12-23 docs/120] 레거시 JKDC 메뉴/대화상자를 디자인 시스템 ImGui 화면으로
// 재작성. 데이터 매니저(Equip24/Bomb/Person)와 .DAT 형식은 원형 그대로.
class ClientJangoApp : public JKClientApplication {
public:
    ClientJangoApp();
    ~ClientJangoApp() override;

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

#endif  // CLIENTJANGOAPP_H
