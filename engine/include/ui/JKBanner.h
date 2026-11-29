// include/ui/JKBanner.h — 공통 결과 배너(D1, docs/116 §3)
//
// 왜: 감사(docs/115 X1)에서 "실패가 침묵"하는 앱이 반복됐다(저장·캡처·도구 응답).
// 앱마다 다른 방식으로 상태를 찍는 대신, 한 부품을 소비하게 한다.
//
// 계약:
//  - Post(kind, msg): Info/Ok = 3초, Warn = 5초, Err = 6초 표시(겹치면 최신 우선)
//  - Draw(): 앱 BuildUi 끝에서 1회 — 창 상단 우측에 색 배지 + 문구(ImGui)
//  - 문구는 호출자 소유(한국어 정본) — 부품은 시간·색·배치만 책임
#ifndef JK_UI_BANNER_H
#define JK_UI_BANNER_H

#include <imgui.h>
#include <ui/JKUIKit.h>  // BannerKind + banner*Bg/bannerText 토큰 계약

#include <string>

namespace jk {
namespace ui {

class Banner {
public:
    void Post(BannerKind k, const std::string& msg) {
        kind_ = k;
        msg_ = msg;
        const float secs = k == BannerKind::Err ? 6.0f
                         : k == BannerKind::Warn ? 5.0f : 3.0f;
        until_ = ImGui::GetTime() + secs;
    }

    bool Active() const { return !msg_.empty(); }

    // BuildUi 끝에서 호출 — 활성일 때만 그린다.
    void Draw() {
        if (msg_.empty()) return;
        if (ImGui::GetTime() > until_) {
            msg_.clear();
            return;
        }
        // 색은 테마 토큰만 (docs/120) — 종전 리터럴 4색을 banner*Bg로 승격.
        const theme::JKTheme& t = theme::current();
        SDL_Color bgc = t.bannerInfoBg;
        if (kind_ == BannerKind::Ok) bgc = t.bannerOkBg;
        else if (kind_ == BannerKind::Warn) bgc = t.bannerWarnBg;
        else if (kind_ == BannerKind::Err) bgc = t.bannerErrBg;
        const ImVec4 bg = theme::ToImVec4(bgc, 0.95f);

        const ImGuiViewport* vp = ImGui::GetMainViewport();
        const float w = vp->WorkSize.x * 0.36f;
        ImGui::SetNextWindowPos(ImVec2(vp->WorkPos.x + vp->WorkSize.x - w - 12,
                                       vp->WorkPos.y + 12));
        ImGui::SetNextWindowSize(ImVec2(w, 0));
        ImGui::PushStyleColor(ImGuiCol_WindowBg, bg);
        ImGui::PushStyleColor(ImGuiCol_Text, theme::ToImVec4(t.bannerText));
        ImGui::Begin("##jkbanner", nullptr,
                     ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoInputs |
                         ImGuiWindowFlags_NoSavedSettings |
                         ImGuiWindowFlags_AlwaysAutoResize);
        ImGui::TextWrapped("%s", msg_.c_str());
        ImGui::End();
        ImGui::PopStyleColor(2);
    }

private:
    BannerKind kind_ = BannerKind::Info;
    std::string msg_;
    float until_ = 0.0f;
};

}  // namespace ui
}  // namespace jk

#endif  // JK_UI_BANNER_H
