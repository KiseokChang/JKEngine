#ifndef CLIENTOCCAPP_H
#define CLIENTOCCAPP_H

#include <client/JKClientApplication.h>
#include <JKEvent.h>

#include <memory>

struct SDL_Renderer;

namespace jk {

// Server-mode client module wrapper for the OCC (2CAOCC C2) app.
// [2026-12-23 docs/120] 레거시 JKDC 메뉴/리스트/지도/대화상자를 디자인 시스템
// ImGui 화면으로 재작성. 데이터 매니저(OCCDATA/OCCUNIT/OCCFIRE)와 30초 주기
// 상태 점검 계약은 원형 그대로다.
class ClientOccApp : public JKClientApplication {
public:
    ClientOccApp();
    ~ClientOccApp() override;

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

#endif  // CLIENTOCCAPP_H
