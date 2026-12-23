#ifndef APPS_CLIENTVECTORPRESAPP_H
#define APPS_CLIENTVECTORPRESAPP_H

#include <client/JKClientApplication.h>
#include <JKEvent.h>

#include <memory>

struct SDL_Renderer;

namespace jk {

// Separate-process Vector Presentation client.
// [2026-12-23] 디자인 시스템 ImGui 전환 — 500ms 타이머 회전/색 순환 데모와
// JKVectorFont 래스터를 ui::ImGuiDrawBackend로 유지한다.
class ClientVectorPresApp : public JKClientApplication {
public:
    ClientVectorPresApp();
    ~ClientVectorPresApp() override;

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

#endif  // APPS_CLIENTVECTORPRESAPP_H
