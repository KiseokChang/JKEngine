// ClientRecogApp.cpp — 필기 인식 클라 UI (ImGui 재작성, 2026-12-23).
#include <apps/ClientRecogApp.h>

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
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace jk {
namespace {

struct Stroke {
    int32_t minX = 0, minY = 0, maxX = 0, maxY = 0;
    std::vector<JKPoint> points;
    int32_t code = -1;

    void Clear() {
        points.clear();
        code = -1;
        minX = minY = maxX = maxY = 0;
    }
    void Add(int32_t x, int32_t y) {
        if (points.empty()) {
            minX = maxX = x;
            minY = maxY = y;
        } else {
            minX = std::min(minX, x);
            maxX = std::max(maxX, x);
            minY = std::min(minY, y);
            maxY = std::max(maxY, y);
        }
        points.push_back(JKPoint{ x, y });
    }
    bool Empty() const { return points.empty(); }
    void Normalize(int32_t left, int32_t top, int32_t size) {
        if (points.empty()) return;
        int32_t w = maxX - minX;
        int32_t h = maxY - minY;
        int32_t extent = std::max(w, h);
        if (extent == 0) extent = 1;
        for (auto& p : points) {
            p.x = left + (p.x - minX) * size / extent;
            p.y = top + (p.y - minY) * size / extent;
        }
        minX = left;
        minY = top;
        maxX = left + size;
        maxY = top + size;
    }
    void Filter(int32_t threshold) {
        if (points.empty()) return;
        std::vector<JKPoint> filtered;
        filtered.push_back(points.front());
        for (size_t i = 1; i < points.size(); ++i) {
            const int32_t dx = points[i].x - filtered.back().x;
            const int32_t dy = points[i].y - filtered.back().y;
            if (std::abs(dx) >= threshold || std::abs(dy) >= threshold) {
                filtered.push_back(points[i]);
            }
        }
        points = std::move(filtered);
    }
    int32_t Recognize() {
        if (points.empty()) return -1;
        return static_cast<int32_t>(points.size());
    }
};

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

class ClientRecogApp::Impl {
public:
    std::vector<Stroke> strokes;
    Stroke current;
    bool drawing = false;
    std::vector<std::string> strokeLog;
    std::vector<std::string> charLog;
    std::string status_ = "보드에 손글씨를 그려 보세요";
    ui::BannerKind statusKind_ = ui::BannerKind::Info;

    bool imguiReady_ = false;
    bool frameDirty_ = true;

    float boardX_ = 0, boardY_ = 0, boardW_ = 0, boardH_ = 0;

    void SetStatus(const std::string& s, ui::BannerKind k) {
        status_ = s;
        statusKind_ = k;
        frameDirty_ = true;
    }

    void FinishStroke() {
        if (strokes.empty()) return;
        Stroke filtered = strokes.back();
        filtered.Filter(4);
        const int32_t code = filtered.Recognize();
        strokes.back().code = code;
        char buf[64];
        std::snprintf(buf, sizeof(buf), "획 #%zu · 점 %zu · 코드 %d",
                      strokes.size(), strokes.back().points.size(), code);
        strokeLog.push_back(buf);
        SetStatus(buf, ui::BannerKind::Info);
    }

    void FinishCharacter() {
        if (strokes.empty()) {
            SetStatus("그린 획이 없습니다", ui::BannerKind::Warn);
            return;
        }
        char buf[64];
        std::snprintf(buf, sizeof(buf), "%zu획", strokes.size());
        charLog.push_back(buf);
        strokes.clear();
        strokeLog.clear();
        current.Clear();
        drawing = false;
        SetStatus(std::string("문자로 기록했습니다: ") + buf,
                  ui::BannerKind::Ok);
    }

    void ClearAll() {
        strokes.clear();
        strokeLog.clear();
        charLog.clear();
        current.Clear();
        drawing = false;
        SetStatus("모두 지웠습니다", ui::BannerKind::Info);
    }

    void BuildUi(float w, float h);
};

void ClientRecogApp::Impl::BuildUi(float w, float h) {
    const auto& t = jk::theme::current();
    const float s = jk::text::LiveImGuiScale();
    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(ImVec2(w, h));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    const bool open = ImGui::Begin(
        "##recog", nullptr,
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

    // ---- 헤더 ----
    const float y1 = top;
    const auto pills = [&](float px) -> float {
        char sb[64], cb[64];
        std::snprintf(sb, sizeof(sb), "획 %zu", strokes.size());
        std::snprintf(cb, sizeof(cb), "문자 %zu", charLog.size());
        auto pill = [&](const std::string& text) -> float {
            const ImVec2 ts = ImGui::CalcTextSize(text.c_str());
            const float pw = ts.x + jk::text::ScaleUiPxF(28.0f);
            const float rad = rowH * 0.5f;
            dl->AddRectFilled(ImVec2(px, y1),
                              ImVec2(px + pw, y1 + rowH),
                              ui::KitColor(cardFill), rad);
            dl->AddRect(ImVec2(px, y1),
                        ImVec2(px + pw, y1 + rowH),
                        ui::KitColor(cardBorder), rad, 0,
                        std::max(1.0f, 1.2f * s));
            dl->AddText(ImVec2(px + jk::text::ScaleUiPxF(14.0f),
                               y1 + (rowH - ts.y) * 0.5f),
                        colText, text.c_str());
            return px + pw;
        };
        px = pill(sb) + gap;
        return pill(cb);
    };
    float px = pills(margin);

    auto plainButton = [&](const char* lbl, float bx, float bw) -> bool {
        ImGui::SetCursorScreenPos(ImVec2(bx, y1));
        ImGui::PushStyleColor(ImGuiCol_Button, ui::KitColor(cardFill));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered,
                              ui::KitColor(theme::Lighten(cardFill, 0.10f)));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive,
                              ui::KitColor(theme::Lighten(cardFill, -0.10f)));
        ImGui::PushStyleColor(ImGuiCol_Text, colText);
        const bool c = ImGui::Button(lbl, ImVec2(bw, rowH));
        ImGui::PopStyleColor(4);
        return c;
    };
    auto accentButton = [&](const char* lbl, float bx, float bw) -> bool {
        ImGui::SetCursorScreenPos(ImVec2(bx, y1));
        ImGui::PushStyleColor(ImGuiCol_Button, ui::KitColor(t.selectionBg));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered,
                              ui::KitColor(theme::Lighten(t.selectionBg, 0.10f)));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive,
                              ui::KitColor(theme::Lighten(t.selectionBg, -0.10f)));
        ImGui::PushStyleColor(ImGuiCol_Text, ui::KitColor(t.selectionText));
        const bool c = ImGui::Button(lbl, ImVec2(bw, rowH));
        ImGui::PopStyleColor(4);
        return c;
    };
    const float btnW = jk::text::ScaleUiPxF(96.0f);
    const float recW = jk::text::ScaleUiPxF(112.0f);
    const float recX = w - margin - recW;
    const float clearX = recX - gap - btnW;
    (void)px;
    if (plainButton("지우기", clearX, btnW)) ClearAll();
    if (accentButton("인식", recX, recW)) FinishCharacter();

    // ---- 본문: 보드(좌) + 기록(우) ----
    const float headerBottom = y1 + rowH + gap;
    const float sideW = std::min(jk::text::ScaleUiPxF(330.0f),
                                 std::max(jk::text::ScaleUiPxF(220.0f),
                                          w * 0.28f));
    const float boardCardX = margin;
    const float boardCardY = headerBottom;
    const float boardCardW = std::max(
        jk::text::ScaleUiPxF(120.0f),
        w - margin * 2.0f - sideW - gap);
    const float contentH = std::max(jk::text::ScaleUiPxF(100.0f),
                                    h - headerBottom - margin);
    dl->AddRectFilled(ImVec2(boardCardX, boardCardY),
                      ImVec2(boardCardX + boardCardW, boardCardY + contentH),
                      ui::KitColor(cardFill), jk::text::ScaleUiPxF(10.0f));
    dl->AddRect(ImVec2(boardCardX, boardCardY),
                ImVec2(boardCardX + boardCardW, boardCardY + contentH),
                ui::KitColor(cardBorder), jk::text::ScaleUiPxF(10.0f), 0,
                std::max(1.0f, s));
    const float pad = jk::text::ScaleUiPxF(12.0f);
    boardX_ = boardCardX + pad;
    boardY_ = boardCardY + pad;
    boardW_ = std::max(1.0f, boardCardW - pad * 2.0f);
    boardH_ = std::max(1.0f, contentH - pad * 2.0f);

    const SDL_Color paper = dark ? MixC(bg, SDL_Color{255, 255, 255, 255}, 0.16f)
                                 : MixC(bg, SDL_Color{255, 255, 255, 255}, 0.80f);
    dl->AddRectFilled(ImVec2(boardX_, boardY_),
                      ImVec2(boardX_ + boardW_, boardY_ + boardH_),
                      ui::KitColor(paper), jk::text::ScaleUiPxF(8.0f));
    const SDL_Color grid = MixC(paper, t.widgetText, 0.10f);
    const float gstep = jk::text::ScaleUiPxF(36.0f);
    for (float gx = gstep; gx < boardW_; gx += gstep) {
        dl->AddLine(ImVec2(boardX_ + gx, boardY_),
                    ImVec2(boardX_ + gx, boardY_ + boardH_),
                    ui::KitColor(grid), 1.0f);
    }
    for (float gy = gstep; gy < boardH_; gy += gstep) {
        dl->AddLine(ImVec2(boardX_, boardY_ + gy),
                    ImVec2(boardX_ + boardW_, boardY_ + gy),
                    ui::KitColor(grid), 1.0f);
    }
    if (strokes.empty() && current.Empty()) {
        const char* hint = "여기에 글자를 그리세요";
        const ImVec2 hs = ImGui::CalcTextSize(hint);
        dl->AddText(ImVec2(boardX_ + (boardW_ - hs.x) * 0.5f,
                           boardY_ + (boardH_ - hs.y) * 0.5f),
                    ui::KitColor(muted), hint);
    }

    auto drawStroke = [&](const Stroke& st, ImU32 col, float thick) {
        if (st.points.size() < 2) return;
        for (size_t i = 1; i < st.points.size(); ++i) {
            const ImVec2 a(boardX_ + st.points[i - 1].x,
                           boardY_ + st.points[i - 1].y);
            const ImVec2 b(boardX_ + st.points[i].x,
                           boardY_ + st.points[i].y);
            dl->AddLine(a, b, col, thick);
        }
    };
    const ImU32 ink = dark ? ui::KitColor(t.widgetText)
                           : ui::KitColor(MixC(t.widgetText, bg, 0.0f));
    for (const auto& st : strokes) drawStroke(st, ink, std::max(2.0f, 2.5f * s));
    drawStroke(current, ink, std::max(2.0f, 2.5f * s));

    ImGui::SetCursorScreenPos(ImVec2(boardX_, boardY_));
    ImGui::InvisibleButton("##board", ImVec2(boardW_, boardH_),
                           ImGuiButtonFlags_MouseButtonLeft |
                               ImGuiButtonFlags_MouseButtonRight);
    const bool hovered = ImGui::IsItemHovered();
    const ImVec2 mp = ImGui::GetIO().MousePos;
    const bool inBoard = hovered && mp.x >= boardX_ && mp.y >= boardY_ &&
                         mp.x < boardX_ + boardW_ && mp.y < boardY_ + boardH_;
    if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) {
        if (!current.Empty()) {
            current.Clear();
            drawing = false;
            SetStatus("진행 중인 획을 취소했습니다", ui::BannerKind::Info);
        } else if (!strokes.empty()) {
            FinishCharacter();
        }
    }
    if (inBoard && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
        drawing = true;
        current.Clear();
        current.Add(static_cast<int32_t>(mp.x - boardX_),
                    static_cast<int32_t>(mp.y - boardY_));
        frameDirty_ = true;
    }
    if (drawing && ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
        if (inBoard) {
            const int32_t nx = static_cast<int32_t>(mp.x - boardX_);
            const int32_t ny = static_cast<int32_t>(mp.y - boardY_);
            if (current.points.empty() || current.points.back().x != nx ||
                current.points.back().y != ny) {
                current.Add(nx, ny);
                frameDirty_ = true;
            }
        }
    }
    if (drawing && ImGui::IsMouseReleased(ImGuiMouseButton_Left)) {
        drawing = false;
        if (!current.Empty()) {
            strokes.push_back(std::move(current));
            current.Clear();
            FinishStroke();
        }
    }

    // ---- 우측 기록 패널 ----
    const float sideX = w - margin - sideW;
    const float panelY = headerBottom;
    const float panelH = contentH;
    dl->AddRectFilled(ImVec2(sideX, panelY),
                      ImVec2(sideX + sideW, panelY + panelH),
                      ui::KitColor(cardFill), jk::text::ScaleUiPxF(10.0f));
    dl->AddRect(ImVec2(sideX, panelY),
                ImVec2(sideX + sideW, panelY + panelH),
                ui::KitColor(cardBorder), jk::text::ScaleUiPxF(10.0f), 0,
                std::max(1.0f, s));

    const float innerX = sideX + jk::text::ScaleUiPxF(12.0f);
    const float innerW = sideW - jk::text::ScaleUiPxF(24.0f);
    float sy = panelY + jk::text::ScaleUiPxF(12.0f);
    auto section = [&](const char* title) {
        dl->AddText(ImVec2(innerX, sy), ui::KitColor(muted), title);
        sy += fs + gap * 0.5f;
    };
    const float listH = std::max(jk::text::ScaleUiPxF(70.0f),
                                 (panelH - jk::text::ScaleUiPxF(160.0f)) * 0.5f);
    const float rowItemH = jk::text::ScaleUiPxF(32.0f);

    section("획");
    dl->AddRectFilled(ImVec2(innerX, sy), ImVec2(innerX + innerW, sy + listH),
                      ui::KitColor(dark ? MixC(bg, SDL_Color{0, 0, 0, 255}, 0.18f)
                                        : MixC(bg, SDL_Color{255, 255, 255, 255}, 0.45f)),
                      jk::text::ScaleUiPxF(6.0f));
    {
        const int maxRows = std::max(1, static_cast<int>(listH / rowItemH));
        const int start = std::max(0, static_cast<int>(strokeLog.size()) - maxRows);
        float ry = sy + jk::text::ScaleUiPxF(4.0f);
        for (int i = start; i < static_cast<int>(strokeLog.size()); ++i) {
            dl->AddText(ImVec2(innerX + jk::text::ScaleUiPxF(8.0f), ry + 6.0f),
                        colText, strokeLog[static_cast<size_t>(i)].c_str());
            ry += rowItemH;
        }
    }
    sy += listH + gap;
    section("문자");
    const float charListH = std::max(jk::text::ScaleUiPxF(50.0f),
                                     listH * 0.55f);
    dl->AddRectFilled(ImVec2(innerX, sy), ImVec2(innerX + innerW, sy + charListH),
                      ui::KitColor(dark ? MixC(bg, SDL_Color{0, 0, 0, 255}, 0.18f)
                                        : MixC(bg, SDL_Color{255, 255, 255, 255}, 0.45f)),
                      jk::text::ScaleUiPxF(6.0f));
    {
        const int maxRows = std::max(1, static_cast<int>(charListH / rowItemH));
        const int start = std::max(0, static_cast<int>(charLog.size()) - maxRows);
        float ry = sy + jk::text::ScaleUiPxF(4.0f);
        for (int i = start; i < static_cast<int>(charLog.size()); ++i) {
            dl->AddText(ImVec2(innerX + jk::text::ScaleUiPxF(8.0f), ry + 6.0f),
                        colText, charLog[static_cast<size_t>(i)].c_str());
            ry += rowItemH;
        }
    }
    sy += charListH + gap;

    if (!status_.empty()) {
        SDL_Color sbg = t.bannerInfoBg;
        switch (statusKind_) {
            case ui::BannerKind::Ok: sbg = t.bannerOkBg; break;
            case ui::BannerKind::Warn: sbg = t.bannerWarnBg; break;
            case ui::BannerKind::Err: sbg = t.bannerErrBg; break;
            default: break;
        }
        const float bh = std::min(jk::text::ScaleUiPxF(52.0f),
                                  std::max(0.0f, panelY + panelH -
                                                     jk::text::ScaleUiPxF(12.0f) -
                                                     sy));
        if (bh > 16.0f) {
            dl->AddRectFilled(ImVec2(innerX, sy),
                              ImVec2(sideX + sideW - jk::text::ScaleUiPxF(12.0f),
                                     sy + bh),
                              ui::KitColor(sbg), jk::text::ScaleUiPxF(8.0f));
            dl->AddText(ImGui::GetFont(), fs * 0.9f,
                        ImVec2(innerX + jk::text::ScaleUiPxF(8.0f),
                               sy + jk::text::ScaleUiPxF(6.0f)),
                        ui::KitColor(t.bannerText), status_.c_str(), nullptr,
                        innerW - jk::text::ScaleUiPxF(16.0f));
        }
    }

    ImGui::PopStyleColor(1);
    ImGui::PopStyleVar(1);
    ImGui::End();
    ImGui::PopStyleVar(2);
}

ClientRecogApp::ClientRecogApp() : impl_(std::make_unique<Impl>()) {}
ClientRecogApp::~ClientRecogApp() = default;

void ClientRecogApp::OnInit() {
    auto main = std::make_unique<JKWindow>("인식");
    main->SetWindowRect(JKRect{ 0, 0, jk::text::ScaleUiPx(1280),
                                   jk::text::ScaleUiPx(680) });
    main->SetAttrFlags(WA_CHROMELESS);
    SetMainWindow(std::move(main));

    ImGui::CreateContext();
    jk::theme::ApplyImGuiTheme();
    ImGui::GetIO().IniFilename = nullptr;
    (void)jk::text::AddImGuiKoreanFont(ImGui::GetIO().Fonts);
}

void ClientRecogApp::OnClose() {
    if (impl_->imguiReady_) {
        ImGui_ImplJKWindow_Shutdown();
        ImGui::DestroyContext();
        impl_->imguiReady_ = false;
    }
}

void ClientRecogApp::OnThemeChanged() {
    jk::theme::ApplyImGuiTheme();
    impl_->frameDirty_ = true;
}

void ClientRecogApp::OnDisplayScaleChanged() { impl_->frameDirty_ = true; }

bool ClientRecogApp::PreProcessMessage(const JKEvent& ev) {
    ImGui_ImplJKWindow_ProcessJKEvent(ev);
    impl_->frameDirty_ = true;
    return true;
}

bool ClientRecogApp::IsFrameDirty() const { return impl_->frameDirty_; }

void ClientRecogApp::OnFrameCommitted() { impl_->frameDirty_ = false; }

void ClientRecogApp::RenderOverlay(SDL_Renderer* renderer, int w, int h) {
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
