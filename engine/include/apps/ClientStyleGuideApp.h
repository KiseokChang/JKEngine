#ifndef APPS_CLIENTSTYLEGUIDEAPP_H
#define APPS_CLIENTSTYLEGUIDEAPP_H

// UI Kit — 디자인 시스템의 살아 있는 견본 (2026-11-29, docs/120).
//
// 새 앱은 이 화면의 부품(include/ui/JKUIKit.h)을 소비한다. 부품이 부족하면
// 여기에 추가하고, 이 화면에서 3개 테마로 즉시 검증한다. 출하 앱이 아니라
// 개발자 토글로만 노출되는 참조 표면이다.

#include <client/JKClientApplication.h>

#include <chrono>
#include <cstdint>

struct SDL_Renderer;

namespace jk {

class ClientStyleGuideApp : public JKClientApplication {
public:
    ~ClientStyleGuideApp() override;

protected:
    void OnInit() override;
    void OnClose() override;
    void OnThemeChanged() override;
    bool PreProcessMessage(const JKEvent& ev) override;
    bool IsFrameDirty() const override { return frameDirty_; }
    void OnFrameCommitted() override;
    void RenderOverlay(SDL_Renderer* renderer, int w, int h) override;

private:
    void BuildUi(int w, int h);
    void BuildChromeMock(float width);
    void BuildTaskbarMock(float width);
    void BuildGalleryCellMock();

    bool frameDirty_ = true;
    bool imguiReady_ = false;
    std::chrono::steady_clock::time_point lastFrame_{};
};

}  // namespace jk

#endif  // APPS_CLIENTSTYLEGUIDEAPP_H
