#ifndef APPS_CLIENTSYSTEMDIALOGAPP_H
#define APPS_CLIENTSYSTEMDIALOGAPP_H

#include <client/JKClientApplication.h>
#include <JKEvent.h>
#include <memory>

namespace jk {

// [2026-12-21 docs/131 R1] 서버 소유 시스템 대화상자 클라(모듈 jkapp_sysdlg).
// 서버 도구 `system_dialog`가 요청자를 파킹하고 SpawnClient("sysdlg:...")로
// 이 창을 띄운다. 파라미터는 system_dialog_params, 결과는
// system_dialog_result 쿼리 — filedlg 배관의 동형. UI는 디자인 시스템 토큰 +
// ImGui 한글 폰트(별도 창 · 크롬리스 · 서버 X로 닫으면 dialog_closed 회수).
class ClientSystemDialogApp : public JKClientApplication {
public:
    ClientSystemDialogApp();
    ~ClientSystemDialogApp() override;

protected:
    void OnInit() override;
    void OnClose() override;
    void OnThemeChanged() override;
    void OnDisplayScaleChanged() override;
    bool PreProcessMessage(const JKEvent& ev) override;
    bool IsFrameDirty() const override;
    void OnFrameCommitted() override;
    void OnIdle() override;
    void RenderOverlay(SDL_Renderer* renderer, int w, int h) override;

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace jk

#endif  // APPS_CLIENTSYSTEMDIALOGAPP_H
