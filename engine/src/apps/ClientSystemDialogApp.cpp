// ClientSystemDialogApp.cpp — 서버 소유 시스템 대화상자 (docs/131 R1).
#include <apps/ClientSystemDialogApp.h>

#include <agent/JKAgentJson.h>
#include <client/JKClientSurface.h>
#include <json/JKJson.h>
#include <JKTextAtlas.h>
#include <text/JKImGuiFont.h>
#include <JKWindow.h>
#include <imgui.h>
#include <imgui_impl_jkwindow.h>
#include "theme/JKThemeImGui.h"
#include <SDL.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

namespace jk {
namespace {

SDL_Color MixC(const SDL_Color& a, const SDL_Color& b, float t) {
    t = std::max(0.0f, std::min(1.0f, t));
    auto mix = [t](int x, int y) {
        return static_cast<uint8_t>(std::lround(x * (1.0 - t) + y * t));
    };
    return SDL_Color{ mix(a.r, b.r), mix(a.g, b.g), mix(a.b, b.b), 255 };
}
bool IsDarkC(const SDL_Color& c) {
    auto lin = [](int v) {
        const double s = static_cast<double>(v) / 255.0;
        return s <= 0.03928 ? s / 12.92 : std::pow((s + 0.055) / 1.055, 2.4);
    };
    return 0.2126 * lin(c.r) + 0.7152 * lin(c.g) + 0.0722 * lin(c.b) < 0.35;
}
int CountCodepoints(const std::string& s) {
    int n = 0;
    for (size_t i = 0; i < s.size();) {
        const unsigned char c = static_cast<unsigned char>(s[i]);
        const int len = c < 0x80 ? 1 : (c >= 0xF0 ? 4 : (c >= 0xE0 ? 3 : 2));
        i += static_cast<size_t>(len);
        ++n;
    }
    return n;
}

}  // namespace

class ClientSystemDialogApp::Impl {
public:
    ClientSystemDialogApp* app = nullptr;
    bool imguiReady_ = false;
    bool frameDirty_ = true;
    bool paramsRequested_ = false;
    bool gotParams_ = false;
    bool sent_ = false;
    int request_ = 0;
    std::string title_;
    std::string message_;
    std::vector<std::string> buttons_;
    uint32_t nextQueryId_ = 0x5D000000u;
    uint32_t waitTicks_ = 0;

    void RequestParams() {
        jk::client::JKClientSurface* surface = app ? app->Surface() : nullptr;
        if (!surface || !surface->IsConnected()) return;
        if (paramsRequested_) return;
        if (surface->SendAgentQuery(
                nextQueryId_++,
                "{\"tool\":\"system_dialog_params\",\"args\":{}}")) {
            paramsRequested_ = true;
        }
    }

    void RequestSelfResize(int w, int h) {
        jk::client::JKClientSurface* surface = app ? app->Surface() : nullptr;
        if (!surface || !surface->IsConnected()) return;
        surface->SendAgentQuery(
            nextQueryId_++,
            "{\"tool\":\"window_resize\",\"args\":{\"w\":" +
                std::to_string(w) + ",\"h\":" + std::to_string(h) + "}}");
    }

    void Choose(int idx) {
        jk::client::JKClientSurface* surface = app ? app->Surface() : nullptr;
        if (!surface || sent_ || idx < 0 ||
            idx >= static_cast<int>(buttons_.size()))
            return;
        sent_ = true;
        surface->SendAgentQuery(
            nextQueryId_++,
            "{\"tool\":\"system_dialog_result\",\"args\":{\"request\":" +
                std::to_string(request_) + ",\"choice\":" +
                std::to_string(idx) + "}}");
        frameDirty_ = false;
        app->RequestQuit();
    }

    void PollReplies() {
        jk::client::JKClientSurface* surface = app ? app->Surface() : nullptr;
        if (!surface) return;
        jk::client::AgentReply reply;
        while (surface->PollAgentReply(reply)) {
            if (gotParams_) continue;
            jk::agent::AgentJson j(reply.json);
            if (!j.ok() || !reply.ok) {
                // 슬롯 미준비 — 다음 틱 재요청.
                paramsRequested_ = false;
                continue;
            }
            int reqId = 0;
            std::string title, message;
            if (!j.GetInt("request", reqId) || !j.GetStr("message", message))
                continue;
            j.GetStr("title", title);
            std::vector<std::string> buttons;
            int n = 0;
            if (j.GetArraySize("buttons", n) && n >= 1) {
                for (int i = 0; i < n; ++i) {
                    std::string b;
                    if (j.GetArrValStr("buttons", i, b) && !b.empty())
                        buttons.push_back(b);
                }
            }
            if (buttons.empty()) buttons.push_back("확인");
            request_ = reqId;
            title_ = title.empty() ? std::string("확인") : title;
            message_ = message;
            buttons_ = buttons;
            gotParams_ = true;
            frameDirty_ = true;
            // 메시지 길이에 따라 높이 자동 조정(상한 클램프).
            const float s = jk::text::LiveImGuiScale();
            const float w = jk::text::ScaleUiPxF(480.0f);
            const float top = std::max(jk::text::ScaleUiPxF(12.0f),
                                       static_cast<float>(jk::text::AppContentTopOffset()));
            const float fs = 16.0f * s;
            const float pad = jk::text::ScaleUiPxF(20.0f);
            const int cps = CountCodepoints(message_);
            const int cap = std::max(8, static_cast<int>((w - pad * 2) / fs));
            const int lines = std::max(1, (cps + cap - 1) / cap);
            const float h = top + fs * 1.4f + pad + lines * fs * 1.45f + pad +
                            jk::text::ScaleUiPxF(44.0f) + pad;
            const float clamped = std::max(
                jk::text::ScaleUiPxF(180.0f),
                std::min(jk::text::ScaleUiPxF(720.0f), h));
            RequestSelfResize(static_cast<int>(w), static_cast<int>(clamped));
        }
    }

    void BuildUi(float w, float h);
};

void ClientSystemDialogApp::Impl::BuildUi(float w, float h) {
    const auto& t = jk::theme::current();
    const float s = jk::text::LiveImGuiScale();
    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(ImVec2(w, h));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    const bool open = ImGui::Begin(
        "##sysdlg", nullptr,
        ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
            ImGuiWindowFlags_NoSavedSettings |
            ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse |
            ImGuiWindowFlags_NoBringToFrontOnFocus);
    if (!open) {
        ImGui::End();
        ImGui::PopStyleVar(2);
        return;
    }
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImFont* font = ImGui::GetFont();
    const float fs = ImGui::GetFontSize();
    const float top = std::max(jk::text::ScaleUiPxF(12.0f),
                               static_cast<float>(jk::text::AppContentTopOffset()));
    const float pad = jk::text::ScaleUiPxF(20.0f);
    const float gap = jk::text::ScaleUiPxF(10.0f);
    const float rowH = jk::text::ScaleUiPxF(44.0f);
    const SDL_Color bg = t.appClearBg;
    const bool dark = IsDarkC(bg);
    const SDL_Color cardFill = dark ? MixC(bg, SDL_Color{255,255,255,255}, 0.10f)
                                    : t.windowClientBg;
    const SDL_Color cardBorder =
        MixC(cardFill, t.widgetText, 0.22f);

    dl->AddRectFilled(ImVec2(0, 0), ImVec2(w, h),
                      IM_COL32(bg.r, bg.g, bg.b, 255));
    // 대화상자 본문 카드(서버 크롬 밴드 아래부터 하단 여백까지).
    const float cardY0 = top;
    const float cardY1 = h - gap;
    const float rad = jk::text::ScaleUiPxF(12.0f);
    dl->AddRectFilled(ImVec2(pad * 0.5f, cardY0),
                      ImVec2(w - pad * 0.5f, cardY1),
                      IM_COL32(cardFill.r, cardFill.g, cardFill.b, 255), rad);
    dl->AddRect(ImVec2(pad * 0.5f, cardY0),
                ImVec2(w - pad * 0.5f, cardY1),
                IM_COL32(cardBorder.r, cardBorder.g, cardBorder.b, 255), rad,
                0, std::max(1.0f, s));

    float y = cardY0 + pad;
    const float titleFs = fs * 1.25f;
    const ImVec2 tsz = font->CalcTextSizeA(titleFs, FLT_MAX, 0.0f,
                                           title_.c_str());
    dl->AddText(font, titleFs, ImVec2(pad, y),
                IM_COL32(t.widgetText.r, t.widgetText.g, t.widgetText.b, 255),
                title_.c_str());
    y += tsz.y + gap;

    const float btnY = cardY1 - pad - rowH;
    // 메시지(줄바꿈 자동) — 버튼 행 위 영역에 맞춰 클립.
    if (!message_.empty()) {
        ImGui::PushStyleColor(ImGuiCol_Text,
                              IM_COL32(t.widgetText.r, t.widgetText.g,
                                       t.widgetText.b, 255));
        ImGui::SetCursorScreenPos(ImVec2(pad, y));
        ImGui::PushTextWrapPos(w - pad);
        ImGui::TextUnformatted(message_.c_str());
        ImGui::PopTextWrapPos();
        ImGui::PopStyleColor();
    }

    // 버튼 행 — 우측 정렬, index 0 = 주(액센트) 버튼(Enter).
    const float btnGap = jk::text::ScaleUiPxF(8.0f);
    float bx = w - pad;
    for (int i = static_cast<int>(buttons_.size()) - 1; i >= 0; --i) {
        const char* lbl = buttons_[static_cast<size_t>(i)].c_str();
        const ImVec2 lsz = ImGui::CalcTextSize(lbl);
        const float bw =
            std::max(jk::text::ScaleUiPxF(88.0f), lsz.x + jk::text::ScaleUiPxF(32.0f));
        bx -= bw;
        const bool primary = (i == 0);
        const SDL_Color fill = primary ? t.selectionBg : t.widgetFace;
        const SDL_Color fg = primary ? t.selectionText : t.widgetText;
        ImGui::SetCursorScreenPos(ImVec2(bx, btnY));
        ImGui::PushID(i);
        ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.0f);
        ImGui::PushStyleColor(ImGuiCol_Border, theme::ToImVec4(cardBorder));
        ImGui::PushStyleColor(ImGuiCol_Button, IM_COL32(fill.r, fill.g, fill.b, 255));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered,
                              theme::ToImVec4(theme::Lighten(fill, 0.10f)));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive,
                              theme::ToImVec4(theme::Lighten(fill, -0.12f)));
        ImGui::PushStyleColor(ImGuiCol_Text, IM_COL32(fg.r, fg.g, fg.b, 255));
        if (ImGui::Button(lbl, ImVec2(bw, rowH))) Choose(i);
        ImGui::PopStyleColor(5);
        ImGui::PopStyleVar(1);
        ImGui::PopID();
        bx -= btnGap;
    }

    // 키보드: Enter = 첫 버튼, Esc = 마지막(취소) 버튼.
    if (!sent_ && gotParams_) {
        if (ImGui::IsKeyPressed(ImGuiKey_Enter, false) ||
            ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false)) {
            Choose(0);
        } else if (ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
            Choose(static_cast<int>(buttons_.size()) - 1);
        }
    }

    ImGui::End();
    ImGui::PopStyleVar(2);
}

ClientSystemDialogApp::ClientSystemDialogApp()
    : impl_(std::make_unique<Impl>()) {}
ClientSystemDialogApp::~ClientSystemDialogApp() = default;

void ClientSystemDialogApp::OnInit() {
    impl_->app = this;
    auto main = std::make_unique<JKWindow>("시스템 대화상자");
    main->SetWindowRect(JKRect{ 0, 0, jk::text::ScaleUiPx(480),
                                   jk::text::ScaleUiPx(220) });
    main->SetAttrFlags(WA_CHROMELESS);
    SetMainWindow(std::move(main));
    SetTimerInterval(100);

    ImGui::CreateContext();
    jk::theme::ApplyImGuiTheme();
    ImGui::GetIO().IniFilename = nullptr;
    (void)jk::text::AddImGuiKoreanFont(ImGui::GetIO().Fonts);
    impl_->RequestParams();
}

void ClientSystemDialogApp::OnClose() {
    if (impl_->imguiReady_) {
        ImGui_ImplJKWindow_Shutdown();
        ImGui::DestroyContext();
        impl_->imguiReady_ = false;
    }
}

void ClientSystemDialogApp::OnThemeChanged() {
    jk::theme::ApplyImGuiTheme();
    impl_->frameDirty_ = true;
}

void ClientSystemDialogApp::OnDisplayScaleChanged() {
    impl_->frameDirty_ = true;
}

bool ClientSystemDialogApp::PreProcessMessage(const JKEvent& ev) {
    if (ev.type == JKEventType::Timer) {
        ++impl_->waitTicks_;
        if (!impl_->gotParams_) {
            impl_->RequestParams();
            if (impl_->waitTicks_ > 100) RequestQuit();  // 10s 무응답 자진 종료
        }
    } else {
        impl_->frameDirty_ = true;
    }
    ImGui_ImplJKWindow_ProcessJKEvent(ev);
    return true;
}

bool ClientSystemDialogApp::IsFrameDirty() const { return impl_->frameDirty_; }

void ClientSystemDialogApp::OnFrameCommitted() { impl_->frameDirty_ = false; }

void ClientSystemDialogApp::OnIdle() { impl_->PollReplies(); }

void ClientSystemDialogApp::RenderOverlay(SDL_Renderer* renderer, int w, int h) {
    if (!impl_->imguiReady_) {
        if (!ImGui_ImplJKWindow_Init(renderer)) return;
        impl_->imguiReady_ = true;
    }
    ImGui_ImplJKWindow_NewFrame(1.0f / 60.0f, w, h);
    ImGui::NewFrame();
    impl_->BuildUi(static_cast<float>(w), static_cast<float>(h));
    ImGui::Render();
    ImGui_ImplJKWindow_RenderDrawData(ImGui::GetDrawData(), renderer);
}

}  // namespace jk
