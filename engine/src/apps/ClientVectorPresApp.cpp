// ClientVectorPresApp.cpp — 벡터 폰트 프레젠테이션 클라 UI (ImGui 전환, 2026-12-23).
#include <apps/ClientVectorPresApp.h>

#include <apps/VectorViews.h>
#include <JKDC.h>
#include <JKVectorFont.h>
#include <JKTextAtlas.h>
#include <text/JKImGuiFont.h>
#include <client/JKClientSurface.h>
#include <imgui.h>
#include <imgui_impl_jkwindow.h>
#include "theme/JKThemeImGui.h"
#include <ui/JKUIKit.h>
#include <ui/JKImGuiDrawBackend.h>
#include <JKWindow.h>
#include <SDL.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>

namespace jk {
namespace {

const char kPresString[] = "I92Run\xb8\x77\x8b\xa1\xac\xe2";
constexpr double kPi = 3.14159265358979323846;

void ColorFromIndex(uint8_t idx, uint8_t& r, uint8_t& g, uint8_t& b) {
    static const uint8_t pal[16][3] = {
        {0, 0, 0},     {0, 0, 128},   {0, 128, 0},   {0, 128, 128},
        {128, 0, 0},   {128, 0, 128}, {128, 128, 0}, {192, 192, 192},
        {128, 128, 128}, {0, 0, 255}, {0, 255, 0},   {0, 255, 255},
        {255, 0, 0},   {255, 0, 255}, {255, 255, 0}, {255, 255, 255},
    };
    const uint8_t* c = pal[idx & 15];
    r = c[0];
    g = c[1];
    b = c[2];
}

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
    const double l = 0.2126 * lin(c.r) + 0.7152 * lin(c.g) + 0.0722 * lin(c.b);
    return l < 0.35;
}

}  // namespace

class ClientVectorPresApp::Impl {
public:
    std::unique_ptr<JKVectorFont> vfont;
    int txtCount = 0;
    int txtColor = 14;
    bool paused = false;
    bool imguiReady_ = false;
    bool frameDirty_ = true;

    void Step() {
        if (paused) return;
        txtCount += 10;
        if (txtCount >= 720) txtCount = 0;
        txtColor = (txtColor + 1) % 16;
        if (txtColor == 15) txtColor = 0;
        frameDirty_ = true;
    }

    void BuildUi(float w, float h);
};

void ClientVectorPresApp::Impl::BuildUi(float w, float h) {
    const auto& t = jk::theme::current();
    const float s = jk::text::LiveImGuiScale();
    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(ImVec2(w, h));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    const bool open = ImGui::Begin(
        "##vpres", nullptr,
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
    const float margin = jk::text::ScaleUiPxF(14.0f);
    const float gap = jk::text::ScaleUiPxF(8.0f);
    const float rowH = jk::text::ScaleUiPxF(40.0f);
    const float top = std::max(jk::text::ScaleUiPxF(10.0f),
                               static_cast<float>(jk::text::AppContentTopOffset()));
    const auto& bg = t.appClearBg;
    const bool dark = IsDarkC(bg);
    const SDL_Color cardFill = dark ? MixC(bg, SDL_Color{255, 255, 255, 255}, 0.10f)
                                    : MixC(bg, SDL_Color{0, 0, 0, 255}, 0.06f);
    const SDL_Color cardBorder = MixC(cardFill, t.widgetText, 0.22f);
    const SDL_Color muted = MixC(t.widgetText, bg, 0.35f);
    const ImU32 colText = ui::KitColor(t.widgetText);

    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.0f);
    ImGui::PushStyleColor(ImGuiCol_Border, ui::KitColor(cardBorder));
    dl->AddRectFilled(ImVec2(0, 0), ImVec2(w, h), ui::KitColor(bg));

    const float y1 = top;
    {
        const char* brand = "프레젠테이션";
        const float bFs = fs * 1.25f;
        const ImVec2 bs = font->CalcTextSizeA(bFs, FLT_MAX, 0.0f, brand);
        dl->AddText(font, bFs, ImVec2(margin, y1 + (rowH - bs.y) * 0.5f),
                    colText, brand);
        char info[64];
        std::snprintf(info, sizeof(info), "회전 %d° · 색 %d", txtCount,
                      txtColor);
        const float px = margin + bs.x + gap * 1.5f;
        const ImVec2 is = ImGui::CalcTextSize(info);
        const float pw = is.x + jk::text::ScaleUiPxF(28.0f);
        dl->AddRectFilled(ImVec2(px, y1), ImVec2(px + pw, y1 + rowH),
                          ui::KitColor(cardFill), rowH * 0.5f);
        dl->AddRect(ImVec2(px, y1), ImVec2(px + pw, y1 + rowH),
                    ui::KitColor(cardBorder), rowH * 0.5f, 0,
                    std::max(1.0f, s));
        dl->AddText(font, fs, ImVec2(px + jk::text::ScaleUiPxF(14.0f),
                                     y1 + (rowH - is.y) * 0.5f),
                    colText, info);

        const float bw = jk::text::ScaleUiPxF(96.0f);
        const float bx = w - margin - bw;
        ImGui::SetCursorScreenPos(ImVec2(bx, y1));
        ImGui::PushStyleColor(ImGuiCol_Button, ui::KitColor(cardFill));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered,
                              ui::KitColor(theme::Lighten(cardFill, 0.10f)));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive,
                              ui::KitColor(theme::Lighten(cardFill, -0.10f)));
        ImGui::PushStyleColor(ImGuiCol_Text, colText);
        if (ImGui::Button(paused ? "계속" : "일시정지",
                          ImVec2(bw, rowH))) {
            paused = !paused;
            frameDirty_ = true;
        }
        ImGui::PopStyleColor(4);
        ImGui::SetCursorScreenPos(
            ImVec2(bx - gap - jk::text::ScaleUiPxF(70.0f), y1));
        ImGui::PushStyleColor(ImGuiCol_Button, ui::KitColor(cardFill));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered,
                              ui::KitColor(theme::Lighten(cardFill, 0.10f)));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive,
                              ui::KitColor(theme::Lighten(cardFill, -0.10f)));
        ImGui::PushStyleColor(ImGuiCol_Text, colText);
        if (ImGui::Button("초기화",
                          ImVec2(jk::text::ScaleUiPxF(70.0f), rowH))) {
            txtCount = 0;
            txtColor = 14;
            frameDirty_ = true;
        }
        ImGui::PopStyleColor(4);
    }

    const float canvasY = y1 + rowH + gap;
    const float canvasW = std::max(1.0f, w - margin * 2.0f);
    const float canvasH = std::max(jk::text::ScaleUiPxF(120.0f),
                                   h - canvasY - margin);
    const float canvasX = margin;
    dl->AddRectFilled(ImVec2(canvasX, canvasY),
                      ImVec2(canvasX + canvasW, canvasY + canvasH),
                      ui::KitColor(cardFill), jk::text::ScaleUiPxF(10.0f));
    dl->AddRect(ImVec2(canvasX, canvasY),
                ImVec2(canvasX + canvasW, canvasY + canvasH),
                ui::KitColor(cardBorder), jk::text::ScaleUiPxF(10.0f), 0,
                std::max(1.0f, s));
    dl->AddText(font, fs * 0.9f,
                ImVec2(canvasX + jk::text::ScaleUiPxF(14.0f),
                       canvasY + jk::text::ScaleUiPxF(10.0f)),
                ui::KitColor(muted),
                "500ms마다 공전·색 순환 (원형 PresentWindow 데모)");

    if (vfont) {
        ui::ImGuiDrawBackend backend(dl);
        backend.SetOutputSize(static_cast<int>(canvasW),
                              static_cast<int>(canvasH));
        JKDC dc(&backend);
        const int size = 4 + txtCount / 12;
        const int radius = 4 + txtCount / 4;
        vfont->ResetCTM();
        vfont->SetFont(JKVectorFont::Hangul, 0);
        vfont->SetSize(size, size);
        vfont->Rotate(txtCount);
        uint8_t r = 0, g = 0, b = 0;
        ColorFromIndex(static_cast<uint8_t>(txtColor), r, g, b);
        dc.SetTextColor(r, g, b);
        const double rad = txtCount * kPi / 180.0;
        const int cx = static_cast<int>(canvasX + canvasW * 0.5f +
                                         radius * std::cos(rad));
        const int cy = static_cast<int>(canvasY + canvasH * 0.5f +
                                         radius * std::sin(rad));
        vfont->DrawString(dc, JKPoint{ cx, cy }, kPresString);
    }

    ImGui::PopStyleColor(1);
    ImGui::PopStyleVar(1);
    ImGui::End();
    ImGui::PopStyleVar(2);
}

ClientVectorPresApp::ClientVectorPresApp() : impl_(std::make_unique<Impl>()) {}
ClientVectorPresApp::~ClientVectorPresApp() = default;

void ClientVectorPresApp::OnInit() {
    impl_->vfont = LoadVectorAppFonts("ClientVectorPresApp");
    auto main = std::make_unique<JKWindow>("프레젠테이션");
    main->SetWindowRect(JKRect{ 0, 0, jk::text::ScaleUiPx(1280),
                                   jk::text::ScaleUiPx(680) });
    main->SetAttrFlags(WA_CHROMELESS);
    SetMainWindow(std::move(main));
    SetTimerInterval(500);

    ImGui::CreateContext();
    jk::theme::ApplyImGuiTheme();
    ImGui::GetIO().IniFilename = nullptr;
    (void)jk::text::AddImGuiKoreanFont(ImGui::GetIO().Fonts);
}

void ClientVectorPresApp::OnClose() {
    if (impl_->imguiReady_) {
        ImGui_ImplJKWindow_Shutdown();
        ImGui::DestroyContext();
        impl_->imguiReady_ = false;
    }
}

void ClientVectorPresApp::OnThemeChanged() {
    jk::theme::ApplyImGuiTheme();
    impl_->frameDirty_ = true;
}

void ClientVectorPresApp::OnDisplayScaleChanged() { impl_->frameDirty_ = true; }

bool ClientVectorPresApp::PreProcessMessage(const JKEvent& ev) {
    if (ev.type == JKEventType::Timer) impl_->Step();
    ImGui_ImplJKWindow_ProcessJKEvent(ev);
    impl_->frameDirty_ = true;
    return true;
}

bool ClientVectorPresApp::IsFrameDirty() const { return impl_->frameDirty_; }

void ClientVectorPresApp::OnFrameCommitted() { impl_->frameDirty_ = false; }

void ClientVectorPresApp::RenderOverlay(SDL_Renderer* renderer, int w, int h) {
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
