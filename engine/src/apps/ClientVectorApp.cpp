// ClientVectorApp.cpp — 벡터(베지어 편집기) 클라 UI (ImGui 재작성, 2026-12-23).
#include <apps/ClientVectorApp.h>

#include <apps/VectorViews.h>  // BezierPlane (순수 기하 인라인)

#include <JKTextAtlas.h>
#include <text/JKImGuiFont.h>
#include <client/JKClientSurface.h>
#include <imgui.h>
#include <imgui_impl_jkwindow.h>
#include "theme/JKThemeImGui.h"
#include <ui/JKUIKit.h>
#include <JKWindow.h>
#include <SDL.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>

namespace jk {
namespace {

constexpr float kCtrlRadius = 8.0f;
constexpr float kHitRadius = 16.0f;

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

class ClientVectorApp::Impl {
public:
    BezierPlane engine;
    JKPoint ctrl[4][4]{};
    bool isKBez = false;
    int dragIdx = -1;
    bool initialized = false;
    float lastCanvasX = -1.0f, lastCanvasY = -1.0f;
    float lastCanvasW = -1.0f, lastCanvasH = -1.0f;

    bool imguiReady_ = false;
    bool frameDirty_ = true;
    std::string status_ = "점을 드래그하거나 방향키로 이동하세요";

    void Reset(const JKRect& canvas) {
        const int m = jk::text::ScaleUiPx(40);
        JKRect grid = canvas;
        grid.x += m;
        grid.w = std::max(64, grid.w - m * 2);
        grid.y += m;
        grid.h = std::max(64, grid.h - m * 2);
        engine.NormalizeControlPoint(grid, ctrl);
        isKBez = false;
        dragIdx = -1;
        initialized = true;
        frameDirty_ = true;
    }

    void ShiftPoints(int dx, int dy) {
        for (int i = 0; i < 4; ++i)
            for (int j = 0; j < 4; ++j) {
                ctrl[i][j].x += dx;
                ctrl[i][j].y += dy;
            }
        frameDirty_ = true;
    }

    void Convert() {
        JKPoint tmp[4][4];
        const bool target = !isKBez;
        engine.ChangeBezMode(target, ctrl, tmp);
        std::memcpy(ctrl, tmp, sizeof(ctrl));
        isKBez = target;
        status_ = isKBez ? "K-Bez 모드로 변환했습니다"
                         : "Bezier 모드로 변환했습니다";
        frameDirty_ = true;
    }

    int HitTest(float x, float y) const {
        const float r = jk::text::ScaleUiPxF(kHitRadius);
        for (int i = 3; i >= 0; --i) {
            for (int j = 3; j >= 0; --j) {
                const JKPoint& p = ctrl[i][j];
                if (std::fabs(x - static_cast<float>(p.x)) <= r &&
                    std::fabs(y - static_cast<float>(p.y)) <= r) {
                    return i * 4 + j;
                }
            }
        }
        return -1;
    }

    void BuildUi(float w, float h);
};

void ClientVectorApp::Impl::BuildUi(float w, float h) {
    const auto& t = jk::theme::current();
    const float s = jk::text::LiveImGuiScale();
    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(ImVec2(w, h));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    const bool open = ImGui::Begin(
        "##vector", nullptr,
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
    const float rowH = jk::text::ScaleUiPxF(44.0f);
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

    // ---- 좌측 사이드바 ----
    const float sideW = jk::text::ScaleUiPxF(116.0f);
    const float sideX = margin;
    const float sideY = top;
    const float sideH = std::max(jk::text::ScaleUiPxF(220.0f),
                                 h - top - margin);
    dl->AddRectFilled(ImVec2(sideX, sideY),
                      ImVec2(sideX + sideW, sideY + sideH),
                      ui::KitColor(cardFill), jk::text::ScaleUiPxF(10.0f));
    dl->AddRect(ImVec2(sideX, sideY),
                ImVec2(sideX + sideW, sideY + sideH),
                ui::KitColor(cardBorder), jk::text::ScaleUiPxF(10.0f), 0,
                std::max(1.0f, s));

    const float btnPad = jk::text::ScaleUiPxF(10.0f);
    const float btnW = sideW - btnPad * 2.0f;
    const float btnX = sideX + btnPad;

    auto plainButton = [&](const char* lbl, float bx, float by, float bw,
                           bool active) -> bool {
        ImGui::SetCursorScreenPos(ImVec2(bx, by));
        const SDL_Color fill = active ? t.selectionBg : cardFill;
        const SDL_Color fg = active ? t.selectionText : t.widgetText;
        ImGui::PushStyleColor(ImGuiCol_Button, ui::KitColor(fill));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered,
                              ui::KitColor(theme::Lighten(fill, 0.10f)));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive,
                              ui::KitColor(theme::Lighten(fill, -0.10f)));
        ImGui::PushStyleColor(ImGuiCol_Text, ui::KitColor(fg));
        const bool c = ImGui::Button(lbl, ImVec2(bw, rowH));
        ImGui::PopStyleColor(4);
        return c;
    };

    // ---- 캔버스 영역 ----
    const float canvasX = sideX + sideW + gap;
    const float canvasY = top;
    const float canvasW = std::max(1.0f, w - canvasX - margin);
    const float canvasH = std::max(1.0f, h - top - margin);
    const JKRect canvasRect{ static_cast<int>(canvasX),
                             static_cast<int>(canvasY),
                             static_cast<int>(canvasW),
                             static_cast<int>(canvasH) };
    if (!initialized) {
        lastCanvasX = canvasX;
        lastCanvasY = canvasY;
        lastCanvasW = canvasW;
        lastCanvasH = canvasH;
        Reset(canvasRect);
    } else if (lastCanvasX != canvasX || lastCanvasY != canvasY ||
               lastCanvasW != canvasW || lastCanvasH != canvasH) {
        // 리사이즈 중 제어점의 상대 위치를 보존한다(편집 내용 소실 방지).
        const float oldW = std::max(1.0f, lastCanvasW);
        const float oldH = std::max(1.0f, lastCanvasH);
        for (int i = 0; i < 4; ++i) {
            for (int j = 0; j < 4; ++j) {
                const float fx = (ctrl[i][j].x - lastCanvasX) / oldW;
                const float fy = (ctrl[i][j].y - lastCanvasY) / oldH;
                ctrl[i][j].x = static_cast<int>(canvasX + fx * canvasW);
                ctrl[i][j].y = static_cast<int>(canvasY + fy * canvasH);
            }
        }
        lastCanvasX = canvasX;
        lastCanvasY = canvasY;
        lastCanvasW = canvasW;
        lastCanvasH = canvasH;
        frameDirty_ = true;
    }

    dl->AddRectFilled(ImVec2(canvasX, canvasY),
                      ImVec2(canvasX + canvasW, canvasY + canvasH),
                      ui::KitColor(cardFill), jk::text::ScaleUiPxF(10.0f));
    dl->AddRect(ImVec2(canvasX, canvasY),
                ImVec2(canvasX + canvasW, canvasY + canvasH),
                ui::KitColor(cardBorder), jk::text::ScaleUiPxF(10.0f), 0,
                std::max(1.0f, s));
    const SDL_Color gridCol = MixC(cardFill, t.widgetText, 0.10f);
    const float gstep = jk::text::ScaleUiPxF(48.0f);
    for (float gx = canvasX + gstep; gx < canvasX + canvasW; gx += gstep) {
        dl->AddLine(ImVec2(gx, canvasY), ImVec2(gx, canvasY + canvasH),
                    ui::KitColor(gridCol), 1.0f);
    }
    for (float gy = canvasY + gstep; gy < canvasY + canvasH; gy += gstep) {
        dl->AddLine(ImVec2(canvasX, gy), ImVec2(canvasX + canvasW, gy),
                    ui::KitColor(gridCol), 1.0f);
    }

    // 곡면 메쉬 — 원본의 u/v 0.03 간격 등고선(34×2)을 같은 점 평가로 그린다.
    const ImU32 curveCol = ui::KitColor(t.selectionBg, 170);
    auto sampleLine = [&](bool alongU, double fixed) {
        bool hasPrev = false;
        ImVec2 prev;
        for (int k = 0; k <= 33; ++k) {
            const double v = fixed;
            const double u = k / 33.0;
            const JKPoint p =
                engine.CalcBezPoint(alongU ? u : v, alongU ? v : u, ctrl,
                                    isKBez);
            const ImVec2 cur(static_cast<float>(p.x), static_cast<float>(p.y));
            if (hasPrev) dl->AddLine(prev, cur, curveCol, std::max(1.0f, 1.2f * s));
            prev = cur;
            hasPrev = true;
        }
    };
    for (int k = 0; k <= 33; ++k) {
        const double v = k / 33.0;
        sampleLine(true, v);
        sampleLine(false, v);
    }

    // 컨트롤 포인트 + 라벨.
    for (int i = 0; i < 4; ++i) {
        for (int j = 0; j < 4; ++j) {
            const JKPoint& p = ctrl[i][j];
            const bool active = (i * 4 + j) == dragIdx;
            const float r = jk::text::ScaleUiPxF(active ? kCtrlRadius + 3.0f
                                                        : kCtrlRadius);
            const ImVec2 c(static_cast<float>(p.x), static_cast<float>(p.y));
            const SDL_Color face = active ? t.selectionBg : cardFill;
            dl->AddCircleFilled(c, r, ui::KitColor(face));
            dl->AddCircle(c, r,
                          ui::KitColor(active ? t.selectionText : cardBorder),
                          0, std::max(1.0f, (active ? 2.0f : 1.0f) * s));
            char lbl[3] = { static_cast<char>('0' + i),
                            static_cast<char>('0' + j), 0 };
            const ImVec2 ts = font->CalcTextSizeA(fs * 0.8f, FLT_MAX, 0.0f, lbl);
            dl->AddText(font, fs * 0.8f,
                        ImVec2(c.x - ts.x * 0.5f, c.y - ts.y * 0.5f),
                        ui::KitColor(active ? t.selectionText : t.widgetText),
                        lbl);
        }
    }

    // 캔버스 입력 — InvisibleButton으로 드래그를 소유.
    ImGui::SetCursorScreenPos(ImVec2(canvasX, canvasY));
    ImGui::InvisibleButton("##canvas", ImVec2(canvasW, canvasH),
                           ImGuiButtonFlags_MouseButtonLeft);
    if (ImGui::IsItemActivated()) {
        const ImVec2 mp = ImGui::GetIO().MousePos;
        dragIdx = HitTest(mp.x, mp.y);
    }
    if (ImGui::IsItemActive() && dragIdx >= 0) {
        const ImVec2 mp = ImGui::GetIO().MousePos;
        const float minX = canvasX + jk::text::ScaleUiPxF(8.0f);
        const float maxX = canvasX + canvasW - jk::text::ScaleUiPxF(8.0f);
        const float minY = canvasY + jk::text::ScaleUiPxF(8.0f);
        const float maxY = canvasY + canvasH - jk::text::ScaleUiPxF(8.0f);
        ctrl[dragIdx / 4][dragIdx % 4].Set(
            static_cast<int>(std::clamp(mp.x, minX, maxX)),
            static_cast<int>(std::clamp(mp.y, minY, maxY)));
        frameDirty_ = true;
    }
    if (ImGui::IsItemDeactivated()) {
        dragIdx = -1;
        frameDirty_ = true;
    }

    // ---- 사이드바 버튼 + 상태 ----
    float by = sideY + btnPad;
    if (plainButton("초기화", btnX, by, btnW, false)) {
        Reset(canvasRect);
        status_ = "제어점을 초기 배치로 되돌렸습니다";
    }
    by += rowH + gap;
    if (plainButton("K-Bez", btnX, by, btnW, isKBez)) {
        isKBez = !isKBez;
        status_ = isKBez ? "K-Bez 모드" : "Bezier 모드";
        frameDirty_ = true;
    }
    by += rowH + gap;
    if (plainButton("변환", btnX, by, btnW, false)) Convert();
    by += rowH + gap * 1.5f;
    dl->AddText(font, fs * 0.85f, ImVec2(btnX, by),
                ui::KitColor(muted), "방향키: 전체 이동");
    by += fs + gap * 0.5f;
    dl->AddText(font, fs * 0.85f, ImVec2(btnX, by), ui::KitColor(muted),
                "드래그: 점 이동");
    by += fs + gap * 1.2f;

    const float statusY = sideY + sideH - btnPad - jk::text::ScaleUiPxF(64.0f);
    if (statusY > by) {
        dl->AddRectFilled(ImVec2(btnX, statusY),
                          ImVec2(sideX + sideW - btnPad, statusY +
                                                               jk::text::ScaleUiPxF(64.0f)),
                          ui::KitColor(t.bannerInfoBg),
                          jk::text::ScaleUiPxF(8.0f));
        dl->AddText(font, fs * 0.85f,
                    ImVec2(btnX + jk::text::ScaleUiPxF(8.0f),
                           statusY + jk::text::ScaleUiPxF(8.0f)),
                    ui::KitColor(t.bannerText), status_.c_str(), nullptr,
                    btnW - jk::text::ScaleUiPxF(16.0f));
    }

    // 키보드: 방향키 전체 이동(레거시 동작 유지).
    if (!ImGui::GetIO().WantTextInput) {
        int dx = 0, dy = 0;
        if (ImGui::IsKeyPressed(ImGuiKey_LeftArrow, true)) dx = -20;
        if (ImGui::IsKeyPressed(ImGuiKey_RightArrow, true)) dx = 20;
        if (ImGui::IsKeyPressed(ImGuiKey_UpArrow, true)) dy = -20;
        if (ImGui::IsKeyPressed(ImGuiKey_DownArrow, true)) dy = 20;
        if (dx != 0 || dy != 0) ShiftPoints(dx, dy);
    }

    ImGui::PopStyleColor(1);
    ImGui::PopStyleVar(1);
    ImGui::End();
    ImGui::PopStyleVar(2);
}

ClientVectorApp::ClientVectorApp() : impl_(std::make_unique<Impl>()) {}
ClientVectorApp::~ClientVectorApp() = default;

void ClientVectorApp::OnInit() {
    auto main = std::make_unique<JKWindow>("벡터");
    main->SetWindowRect(JKRect{ 0, 0, jk::text::ScaleUiPx(960),
                                   jk::text::ScaleUiPx(640) });
    main->SetAttrFlags(WA_CHROMELESS);
    SetMainWindow(std::move(main));

    ImGui::CreateContext();
    jk::theme::ApplyImGuiTheme();
    ImGui::GetIO().IniFilename = nullptr;
    (void)jk::text::AddImGuiKoreanFont(ImGui::GetIO().Fonts);
}

void ClientVectorApp::OnClose() {
    if (impl_->imguiReady_) {
        ImGui_ImplJKWindow_Shutdown();
        ImGui::DestroyContext();
        impl_->imguiReady_ = false;
    }
}

void ClientVectorApp::OnThemeChanged() {
    jk::theme::ApplyImGuiTheme();
    impl_->frameDirty_ = true;
}

void ClientVectorApp::OnDisplayScaleChanged() { impl_->frameDirty_ = true; }

bool ClientVectorApp::PreProcessMessage(const JKEvent& ev) {
    ImGui_ImplJKWindow_ProcessJKEvent(ev);
    impl_->frameDirty_ = true;
    return true;
}

bool ClientVectorApp::IsFrameDirty() const { return impl_->frameDirty_; }

void ClientVectorApp::OnFrameCommitted() { impl_->frameDirty_ = false; }

void ClientVectorApp::RenderOverlay(SDL_Renderer* renderer, int w, int h) {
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
