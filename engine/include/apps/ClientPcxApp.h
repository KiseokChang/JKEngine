#ifndef APPS_CLIENTPCXAPP_H
#define APPS_CLIENTPCXAPP_H

#include <client/JKClientApplication.h>
#include <JKEvent.h>

#include <memory>

struct SDL_Renderer;

namespace jk {

// Separate-process image viewer client (pcx module).
// [2026-12-23 docs/120] 레거시 JKDC 뷰어/파일 대화상자를 디자인 시스템 ImGui로
// 재작성. PCX(8비트 RLE+팔레트)와 PNG/JPEG/BMP 디코딩은 원형 그대로.
class ClientPcxApp : public JKClientApplication {
public:
    ClientPcxApp();
    ~ClientPcxApp() override;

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

#endif  // APPS_CLIENTPCXAPP_H
