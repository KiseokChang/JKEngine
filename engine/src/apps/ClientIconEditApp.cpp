// ClientIconEditApp.cpp — 아이콘 편집기 클라 UI (ImGui 재작성, 2026-12-23).
//
// 진원: 레거시 JKDC 위젯 + Win95 3D 회색 보드/대화상자 — 디자인 시스템 밖.
// 수형: theme::current() 토큰 + ImGui 한글 폰트 + 10-foot 치수. .spr 파일
// 형식(4바이트 헤더 + image/mask)과 16색 EGA 팔레트는 기능 계약 그대로다.
#include <apps/ClientIconEditApp.h>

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
#include <cstring>
#include <string>
#include <vector>

namespace jk {
namespace {

constexpr int kDefaultW = 24;
constexpr int kDefaultH = 24;

struct Sprite {
    int width = kDefaultW;
    int height = kDefaultH;
    std::vector<uint8_t> image; // 4-byte header (w-1,h-1) + pixels
    std::vector<uint8_t> mask;  // same layout
};

struct ColorEntry {
    const char* name;
    uint8_t index;
};

constexpr ColorEntry kColors[] = {
    { "검정", 0 },  { "흰색", 1 },  { "파랑", 2 },    { "초록", 3 },
    { "청록", 4 },  { "빨강", 5 },  { "자홍", 6 },    { "갈색", 7 },
    { "연파랑", 8 }, { "연초록", 9 }, { "연청록", 10 }, { "연빨강", 11 },
    { "연자홍", 12 }, { "노랑", 13 }, { "연회색", 14 }, { "회색", 15 },
    { "지우개", 0xFF },
};
constexpr size_t kColorCount = sizeof(kColors) / sizeof(kColors[0]);

// 스프라이트 팔레트(기능색) — EGA/VGA 16색. UI 장식 색이 아니다.
constexpr uint32_t kPalette[16] = {
    0x000000, 0xFFFFFF, 0x0000AA, 0x00AA00, 0x00AAAA, 0xAA0000,
    0xAA00AA, 0xAA5500, 0x5555FF, 0x55FF55, 0x55FFFF, 0xFF5555,
    0xFF55FF, 0xFFFF00, 0xC0C0C0, 0x808080,
};

SDL_Color PaletteColor(uint8_t idx) {
    const uint32_t c = idx < 16 ? kPalette[idx] : 0xC0C0C0;
    return SDL_Color{ static_cast<uint8_t>((c >> 16) & 0xFF),
                      static_cast<uint8_t>((c >> 8) & 0xFF),
                      static_cast<uint8_t>(c & 0xFF), 255 };
}

const ColorEntry& FindColor(uint8_t idx) {
    for (const auto& c : kColors) {
        if (c.index == idx) return c;
    }
    return kColors[0];
}

void MakeSprite(Sprite& s, int w, int h, uint8_t bgColor) {
    s.width = w;
    s.height = h;
    const size_t size = 4 + static_cast<size_t>(w) * h;
    s.image.assign(size, 0);
    s.mask.assign(size, 0xFF);
    s.image[0] = static_cast<uint8_t>(w - 1);
    s.image[1] = static_cast<uint8_t>((w - 1) >> 8);
    s.image[2] = static_cast<uint8_t>(h - 1);
    s.image[3] = static_cast<uint8_t>((h - 1) >> 8);
    s.mask[0] = s.image[0];
    s.mask[1] = s.image[1];
    s.mask[2] = s.image[2];
    s.mask[3] = s.image[3];
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            s.image[4 + y * w + x] = bgColor;
        }
    }
}

bool LoadSprite(const std::string& path, Sprite& out) {
    FILE* fp = std::fopen(path.c_str(), "rb");
    if (!fp) return false;
    uint32_t totalsize = 0;
    if (std::fread(&totalsize, sizeof(totalsize), 1, fp) != 1) {
        std::fclose(fp);
        return false;
    }
    const uint32_t size = totalsize / 2;
    if (size < 4) {
        std::fclose(fp);
        return false;
    }
    uint16_t w1 = 0, h1 = 0;
    if (std::fread(&w1, sizeof(w1), 1, fp) != 1 ||
        std::fread(&h1, sizeof(h1), 1, fp) != 1) {
        std::fclose(fp);
        return false;
    }
    const int w = w1 + 1;
    const int h = h1 + 1;
    if (size != 4 + static_cast<uint32_t>(w) * h || w <= 0 || h <= 0 ||
        w > 512 || h > 512) {
        std::fclose(fp);
        return false;
    }
    Sprite tmp;
    tmp.width = w;
    tmp.height = h;
    tmp.image.resize(size);
    tmp.mask.resize(size);
    tmp.image[0] = static_cast<uint8_t>(w1);
    tmp.image[1] = static_cast<uint8_t>(w1 >> 8);
    tmp.image[2] = static_cast<uint8_t>(h1);
    tmp.image[3] = static_cast<uint8_t>(h1 >> 8);
    tmp.mask[0] = tmp.image[0];
    tmp.mask[1] = tmp.image[1];
    tmp.mask[2] = tmp.image[2];
    tmp.mask[3] = tmp.image[3];
    const size_t pixels = static_cast<size_t>(w) * h;
    if (std::fread(tmp.image.data() + 4, 1, pixels, fp) != pixels ||
        std::fread(tmp.mask.data(), 1, size, fp) != size) {
        std::fclose(fp);
        return false;
    }
    std::fclose(fp);
    out = std::move(tmp);
    return true;
}

bool SaveSprite(const std::string& path, const Sprite& s) {
    FILE* fp = std::fopen(path.c_str(), "wb");
    if (!fp) return false;
    const uint32_t size = 4 + static_cast<uint32_t>(s.width) * s.height;
    const uint32_t totalsize = size * 2;
    const uint16_t w1 = static_cast<uint16_t>(s.width - 1);
    const uint16_t h1 = static_cast<uint16_t>(s.height - 1);
    bool ok = true;
    ok &= std::fwrite(&totalsize, sizeof(totalsize), 1, fp) == 1;
    ok &= std::fwrite(&w1, sizeof(w1), 1, fp) == 1;
    ok &= std::fwrite(&h1, sizeof(h1), 1, fp) == 1;
    ok &= std::fwrite(s.image.data() + 4, 1,
                      static_cast<size_t>(s.width) * s.height, fp) ==
          static_cast<size_t>(s.width) * s.height;
    ok &= std::fwrite(s.mask.data(), 1, size, fp) == size;
    std::fclose(fp);
    return ok;
}

std::string EnsureSprExtension(const std::string& name) {
    if (name.size() > 4 && name.substr(name.size() - 4) == ".spr") return name;
    return name + ".spr";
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

class ClientIconEditApp::Impl {
public:
    Sprite sprite;
    uint8_t currentColor = 1;
    char fileName[64] = "NONAME";
    char imageName[64] = "Image_Noname";
    std::string status_;
    ui::BannerKind statusKind_ = ui::BannerKind::Info;

    bool imguiReady_ = false;
    bool frameDirty_ = true;
    bool openPalette_ = false;

    float boardX_ = 0, boardY_ = 0, boardW_ = 0, boardH_ = 0;
    float zoom_ = 20;
    float originX_ = 0, originY_ = 0;

    void SetStatus(const std::string& text, ui::BannerKind kind) {
        status_ = text;
        statusKind_ = kind;
        frameDirty_ = true;
    }

    void PaintAt(float sx, float sy) {
        if (zoom_ <= 0.0f) return;
        const int px = static_cast<int>((sx - originX_) / zoom_);
        const int py = static_cast<int>((sy - originY_) / zoom_);
        if (px < 0 || py < 0 || px >= sprite.width || py >= sprite.height) return;
        const size_t off = 4 + static_cast<size_t>(py) * sprite.width + px;
        if (currentColor == 0xFF) {
            sprite.image[off] = 0;
            sprite.mask[off] = 0xFF;
        } else {
            sprite.image[off] = currentColor;
            sprite.mask[off] = 0;
        }
        frameDirty_ = true;
    }

    void BuildUi(float w, float h);
};

void ClientIconEditApp::Impl::BuildUi(float w, float h) {
    const auto& t = jk::theme::current();
    const float s = jk::text::LiveImGuiScale();
    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(ImVec2(w, h));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    const bool open = ImGui::Begin(
        "##iconedit", nullptr,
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
    const SDL_Color gridLine = MixC(bg, t.widgetText, 0.14f);
    const SDL_Color muted = MixC(t.widgetText, bg, 0.35f);
    ImU32 colBg = ui::KitColor(bg);
    ImU32 colText = ui::KitColor(t.widgetText);

    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.0f);
    ImGui::PushStyleColor(ImGuiCol_Border, ui::KitColor(cardBorder));

    dl->AddRectFilled(ImVec2(0, 0), ImVec2(w, h), colBg);

    // ---- 헤더 1행: 파일/이름 입력 + 동작 버튼 ----
    const float y1 = top;
    float x = margin;
    auto labelAt = [&](const char* text, float ly) -> float {
        const ImVec2 ts = ImGui::CalcTextSize(text);
        dl->AddText(font, fs, ImVec2(x, ly + (rowH - ts.y) * 0.5f), colText,
                    text);
        return ts.x;
    };
    x += labelAt("파일", y1) + gap;
    ImGui::SetCursorScreenPos(ImVec2(x, y1 + jk::text::ScaleUiPxF(4.0f)));
    ImGui::SetNextItemWidth(jk::text::ScaleUiPxF(160.0f));
    if (ImGui::InputText("##file", fileName, sizeof(fileName))) {
        frameDirty_ = true;
    }
    x += jk::text::ScaleUiPxF(160.0f) + gap * 1.5f;
    x += labelAt("이름", y1) + gap;
    ImGui::SetCursorScreenPos(ImVec2(x, y1 + jk::text::ScaleUiPxF(4.0f)));
    ImGui::SetNextItemWidth(jk::text::ScaleUiPxF(180.0f));
    if (ImGui::InputText("##name", imageName, sizeof(imageName))) {
        frameDirty_ = true;
    }
    x += jk::text::ScaleUiPxF(180.0f) + gap * 1.5f;

    auto accentButton = [&](const char* lbl, float bx, float bw,
                            bool danger) -> bool {
        ImGui::SetCursorScreenPos(ImVec2(bx, y1));
        const SDL_Color base = danger ? t.chromeCloseHover : t.selectionBg;
        ImGui::PushStyleColor(ImGuiCol_Button, ui::KitColor(base));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered,
                              ui::KitColor(theme::Lighten(base, 0.10f)));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive,
                              ui::KitColor(theme::Lighten(base, -0.10f)));
        ImGui::PushStyleColor(ImGuiCol_Text, ui::KitColor(t.selectionText));
        const bool clicked = ImGui::Button(lbl, ImVec2(bw, rowH));
        ImGui::PopStyleColor(4);
        return clicked;
    };
    auto plainButton = [&](const char* lbl, float bx, float bw) -> bool {
        ImGui::SetCursorScreenPos(ImVec2(bx, y1));
        ImGui::PushStyleColor(ImGuiCol_Button, ui::KitColor(cardFill));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered,
                              ui::KitColor(theme::Lighten(cardFill, 0.10f)));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive,
                              ui::KitColor(theme::Lighten(cardFill, -0.10f)));
        ImGui::PushStyleColor(ImGuiCol_Text, ui::KitColor(t.widgetText));
        const bool clicked = ImGui::Button(lbl, ImVec2(bw, rowH));
        ImGui::PopStyleColor(4);
        return clicked;
    };
    const float btnW = jk::text::ScaleUiPxF(84.0f);
    const float remain = w - margin - x;
    const float btnStart =
        x + std::max(0.0f, remain - (btnW * 4.0f + gap * 3.0f));
    if (plainButton("불러오기", btnStart, btnW)) {
        std::string name = fileName[0] ? fileName : "NONAME";
        Sprite loaded;
        if (LoadSprite(EnsureSprExtension(name), loaded)) {
            sprite = std::move(loaded);
            SetStatus("불러왔습니다: " + EnsureSprExtension(name),
                      ui::BannerKind::Ok);
        } else {
            SetStatus("파일을 열 수 없습니다: " + EnsureSprExtension(name),
                      ui::BannerKind::Err);
        }
    }
    if (plainButton("저장", btnStart + btnW + gap, btnW)) {
        std::string name = fileName[0] ? fileName : "NONAME";
        if (SaveSprite(EnsureSprExtension(name), sprite)) {
            SetStatus("저장했습니다: " + EnsureSprExtension(name),
                      ui::BannerKind::Ok);
        } else {
            SetStatus("저장에 실패했습니다: " + EnsureSprExtension(name),
                      ui::BannerKind::Err);
        }
    }
    if (plainButton("지우기", btnStart + (btnW + gap) * 2.0f, btnW)) {
        MakeSprite(sprite, sprite.width, sprite.height, 14);
        SetStatus("캔버스를 비웠습니다", ui::BannerKind::Info);
    }
    if (accentButton("색 선택", btnStart + (btnW + gap) * 3.0f, btnW, false)) {
        openPalette_ = true;
    }

    // ---- 캔버스 + 사이드 패널 ----
    const float headerBottom = y1 + rowH + gap;
    const float sideW = jk::text::ScaleUiPxF(190.0f);
    const float boardAreaW = std::max(1.0f, w - margin * 2.0f - sideW - gap);
    const float boardAreaH = std::max(1.0f, h - headerBottom - margin);
    const float boardCardX = margin;
    const float boardCardY = headerBottom;
    dl->AddRectFilled(ImVec2(boardCardX, boardCardY),
                      ImVec2(boardCardX + boardAreaW, boardCardY + boardAreaH),
                      ui::KitColor(cardFill), jk::text::ScaleUiPxF(10.0f));
    dl->AddRect(ImVec2(boardCardX, boardCardY),
                ImVec2(boardCardX + boardAreaW, boardCardY + boardAreaH),
                ui::KitColor(cardBorder), jk::text::ScaleUiPxF(10.0f), 0,
                std::max(1.0f, s));

    const float pad = jk::text::ScaleUiPxF(18.0f);
    const float fitW = std::max(1.0f, boardAreaW - pad * 2.0f);
    const float fitH = std::max(1.0f, boardAreaH - pad * 2.0f);
    zoom_ = std::min(fitW / static_cast<float>(sprite.width),
                     fitH / static_cast<float>(sprite.height));
    zoom_ = std::floor(zoom_);
    if (zoom_ < 2.0f) zoom_ = 2.0f;
    boardW_ = static_cast<float>(sprite.width) * zoom_;
    boardH_ = static_cast<float>(sprite.height) * zoom_;
    boardX_ = boardCardX + (boardAreaW - boardW_) * 0.5f;
    boardY_ = boardCardY + (boardAreaH - boardH_) * 0.5f;
    originX_ = boardX_;
    originY_ = boardY_;

    // 캔버스 배경/투명 체커 + 격자.
    dl->AddRectFilled(ImVec2(boardX_, boardY_),
                      ImVec2(boardX_ + boardW_, boardY_ + boardH_),
                      ui::KitColor(dark ? MixC(bg, SDL_Color{0, 0, 0, 255}, 0.25f)
                                        : MixC(bg, SDL_Color{255, 255, 255, 255}, 0.5f)));
    for (int py = 0; py < sprite.height; ++py) {
        for (int px = 0; px < sprite.width; ++px) {
            const size_t off = 4 + static_cast<size_t>(py) * sprite.width + px;
            const uint8_t mask = sprite.mask[off];
            const ImVec2 a(boardX_ + px * zoom_, boardY_ + py * zoom_);
            const ImVec2 b(a.x + zoom_, a.y + zoom_);
            if (mask == 0xFF) {
                if ((px + py) % 2 == 0) {
                    dl->AddRectFilled(a, b,
                                      ui::KitColor(gridLine, 90));
                }
            } else {
                const SDL_Color pc = PaletteColor(sprite.image[off]);
                dl->AddRectFilled(a, b,
                                  IM_COL32(pc.r, pc.g, pc.b, 255));
            }
        }
    }
    const float gridStep = zoom_ >= 8.0f ? 1.0f : 2.0f;
    for (int px = 0; px <= sprite.width; ++px) {
        if (px < sprite.width && std::fmod(px, gridStep) != 0.0f) continue;
        const float gx = boardX_ + px * zoom_;
        dl->AddLine(ImVec2(gx, boardY_), ImVec2(gx, boardY_ + boardH_),
                    ui::KitColor(gridLine), 1.0f);
    }
    for (int py = 0; py <= sprite.height; ++py) {
        if (py < sprite.height && std::fmod(py, gridStep) != 0.0f) continue;
        const float gy = boardY_ + py * zoom_;
        dl->AddLine(ImVec2(boardX_, gy), ImVec2(boardX_ + boardW_, gy),
                    ui::KitColor(gridLine), 1.0f);
    }
    dl->AddRect(ImVec2(boardX_ - 1, boardY_ - 1),
                ImVec2(boardX_ + boardW_ + 1, boardY_ + boardH_ + 1),
                ui::KitColor(cardBorder), 0.0f, 0, std::max(1.0f, s));

    ImGui::SetCursorScreenPos(ImVec2(boardX_, boardY_));
    ImGui::InvisibleButton("##pixelboard",
                           ImVec2(std::max(1.0f, boardW_),
                                  std::max(1.0f, boardH_)),
                           ImGuiButtonFlags_MouseButtonLeft |
                               ImGuiButtonFlags_MouseButtonRight);
    const bool hovered = ImGui::IsItemHovered();
    if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) {
        openPalette_ = true;
    }
    if ((ImGui::IsItemActive() || hovered) &&
        ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
        const ImVec2 mp = ImGui::GetIO().MousePos;
        PaintAt(mp.x, mp.y);
    }

    // ---- 사이드 패널: 미리보기 + 현재 색 + 안내 ----
    const float sideX = w - margin - sideW;
    const float previewSize = sideW;
    dl->AddRectFilled(ImVec2(sideX, headerBottom),
                      ImVec2(sideX + previewSize, headerBottom + previewSize),
                      ui::KitColor(cardFill), jk::text::ScaleUiPxF(10.0f));
    dl->AddRect(ImVec2(sideX, headerBottom),
                ImVec2(sideX + previewSize, headerBottom + previewSize),
                ui::KitColor(cardBorder), jk::text::ScaleUiPxF(10.0f), 0,
                std::max(1.0f, s));
    {
        const int ps = static_cast<int>(
            std::floor(std::min(previewSize / sprite.width,
                                previewSize / sprite.height)));
        const float psz = static_cast<float>(std::max(1, ps));
        const float pw = sprite.width * psz;
        const float ph = sprite.height * psz;
        const float ox = sideX + (previewSize - pw) * 0.5f;
        const float oy = headerBottom + (previewSize - ph) * 0.5f;
        for (int py = 0; py < sprite.height; ++py) {
            for (int px = 0; px < sprite.width; ++px) {
                const size_t off =
                    4 + static_cast<size_t>(py) * sprite.width + px;
                if (sprite.mask[off] == 0xFF) continue;
                const SDL_Color pc = PaletteColor(sprite.image[off]);
                dl->AddRectFilled(
                    ImVec2(ox + px * psz, oy + py * psz),
                    ImVec2(ox + (px + 1) * psz, oy + (py + 1) * psz),
                    IM_COL32(pc.r, pc.g, pc.b, 255));
            }
        }
    }

    float sy = headerBottom + previewSize + gap;
    const float swatchH = jk::text::ScaleUiPxF(36.0f);
    const SDL_Color cur = PaletteColor(currentColor);
    dl->AddRectFilled(ImVec2(sideX, sy),
                      ImVec2(sideX + sideW, sy + swatchH),
                      ui::KitColor(cardFill), jk::text::ScaleUiPxF(8.0f));
    dl->AddRect(ImVec2(sideX + jk::text::ScaleUiPxF(8.0f),
                        sy + jk::text::ScaleUiPxF(6.0f)),
                ImVec2(sideX + jk::text::ScaleUiPxF(32.0f),
                       sy + jk::text::ScaleUiPxF(30.0f)),
                ui::KitColor(cardBorder), jk::text::ScaleUiPxF(4.0f));
    dl->AddRectFilled(ImVec2(sideX + jk::text::ScaleUiPxF(10.0f),
                             sy + jk::text::ScaleUiPxF(8.0f)),
                      ImVec2(sideX + jk::text::ScaleUiPxF(30.0f),
                             sy + jk::text::ScaleUiPxF(28.0f)),
                      IM_COL32(cur.r, cur.g, cur.b, 255), jk::text::ScaleUiPxF(3.0f));
    dl->AddText(font, fs,
                ImVec2(sideX + jk::text::ScaleUiPxF(42.0f),
                       sy + (swatchH - fs) * 0.5f),
                colText, FindColor(currentColor).name);
    sy += swatchH + gap;

    char info[96];
    std::snprintf(info, sizeof(info), "%d×%d · 배율 %d×", sprite.width,
                  sprite.height, static_cast<int>(zoom_));
    dl->AddText(font, fs, ImVec2(sideX, sy), ui::KitColor(muted), info);
    sy += fs + gap;
    dl->AddText(font, fs * 0.9f, ImVec2(sideX, sy),
                ui::KitColor(muted), "드래그: 그리기");
    sy += fs * 0.9f + gap * 0.5f;
    dl->AddText(font, fs * 0.9f, ImVec2(sideX, sy),
                ui::KitColor(muted), "우클릭: 팔레트");
    sy += fs * 0.9f + gap;

    if (!status_.empty()) {
        SDL_Color sbg = t.bannerInfoBg;
        switch (statusKind_) {
            case ui::BannerKind::Ok: sbg = t.bannerOkBg; break;
            case ui::BannerKind::Warn: sbg = t.bannerWarnBg; break;
            case ui::BannerKind::Err: sbg = t.bannerErrBg; break;
            default: break;
        }
        const float bh = jk::text::ScaleUiPxF(44.0f);
        dl->AddRectFilled(ImVec2(sideX, sy), ImVec2(sideX + sideW, sy + bh),
                          ui::KitColor(sbg), jk::text::ScaleUiPxF(8.0f));
        const float wrapW = sideW - jk::text::ScaleUiPxF(16.0f);
        dl->AddText(font, fs * 0.9f,
                    ImVec2(sideX + jk::text::ScaleUiPxF(8.0f),
                           sy + jk::text::ScaleUiPxF(6.0f)),
                    ui::KitColor(t.bannerText), status_.c_str(), nullptr, wrapW);
    }

    // ---- 색 팔레트 팝업 (JKDialog 색 대화상자 대체) ----
    if (openPalette_) {
        ImGui::OpenPopup("##palette");
        openPalette_ = false;
    }
    const float popW = jk::text::ScaleUiPxF(280.0f);
    ImGui::SetNextWindowSize(ImVec2(popW, 0.0f));
    if (ImGui::BeginPopupModal("##palette", nullptr,
                               ImGuiWindowFlags_NoResize |
                                   ImGuiWindowFlags_NoSavedSettings |
                                   ImGuiWindowFlags_NoTitleBar)) {
        dl = ImGui::GetWindowDrawList();
        ImGui::TextUnformatted("그리기 색");
        ImGui::Separator();
        const float cell = jk::text::ScaleUiPxF(44.0f);
        const float sw = jk::text::ScaleUiPxF(26.0f);
        const float cellW = (popW - jk::text::ScaleUiPxF(48.0f) -
                             jk::text::ScaleUiPxF(8.0f) * 3.0f) /
                            4.0f;
        for (int i = 0; i < static_cast<int>(kColorCount); ++i) {
            if (i % 4 != 0) ImGui::SameLine();
            ImGui::PushID(i);
            const bool selected = kColors[i].index == currentColor;
            const ImVec2 p = ImGui::GetCursorScreenPos();
            if (ImGui::InvisibleButton("##sw", ImVec2(cellW, cell))) {
                currentColor = kColors[i].index;
                SetStatus(std::string("색: ") + kColors[i].name,
                          ui::BannerKind::Info);
                ImGui::CloseCurrentPopup();
            }
            const bool hov = ImGui::IsItemHovered();
            const SDL_Color cc = kColors[i].index == 0xFF
                                     ? MixC(t.widgetText, bg, 0.5f)
                                     : PaletteColor(kColors[i].index);
            const float box = std::min(sw, cellW - 4.0f);
            const ImVec2 a(p.x + (cellW - box) * 0.5f,
                           p.y + (cell - box) * 0.5f);
            const ImVec2 b(a.x + box, a.y + box);
            dl->AddRectFilled(a, b, IM_COL32(cc.r, cc.g, cc.b, 255),
                              jk::text::ScaleUiPxF(5.0f));
            dl->AddRect(a, b,
                        ui::KitColor(selected              ? t.selectionBg
                                     : hov                 ? t.widgetText
                                                           : cardBorder),
                        jk::text::ScaleUiPxF(5.0f), 0,
                        selected ? 2.0f * s : std::max(1.0f, s));
            ImGui::PopID();
        }
        ImGui::Spacing();
        if (ImGui::Button("닫기", ImVec2(popW - jk::text::ScaleUiPxF(32.0f),
                                        rowH))) {
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }

    ImGui::PopStyleColor(1);
    ImGui::PopStyleVar(1);
    ImGui::End();
    ImGui::PopStyleVar(2);
}

ClientIconEditApp::ClientIconEditApp() : impl_(std::make_unique<Impl>()) {}
ClientIconEditApp::~ClientIconEditApp() = default;

void ClientIconEditApp::OnInit() {
    MakeSprite(impl_->sprite, kDefaultW, kDefaultH, 14);
    impl_->currentColor = 1;
    auto main = std::make_unique<JKWindow>("아이콘 편집기");
    main->SetWindowRect(JKRect{ 0, 0, jk::text::ScaleUiPx(1280),
                                   jk::text::ScaleUiPx(680) });
    main->SetAttrFlags(WA_CHROMELESS);
    SetMainWindow(std::move(main));

    ImGui::CreateContext();
    jk::theme::ApplyImGuiTheme();
    ImGui::GetIO().IniFilename = nullptr;
    (void)jk::text::AddImGuiKoreanFont(ImGui::GetIO().Fonts);
}

void ClientIconEditApp::OnClose() {
    if (impl_->imguiReady_) {
        ImGui_ImplJKWindow_Shutdown();
        ImGui::DestroyContext();
        impl_->imguiReady_ = false;
    }
}

void ClientIconEditApp::OnThemeChanged() {
    jk::theme::ApplyImGuiTheme();
    impl_->frameDirty_ = true;
}

void ClientIconEditApp::OnDisplayScaleChanged() { impl_->frameDirty_ = true; }

bool ClientIconEditApp::PreProcessMessage(const JKEvent& ev) {
    ImGui_ImplJKWindow_ProcessJKEvent(ev);
    impl_->frameDirty_ = true;
    return true;
}

bool ClientIconEditApp::IsFrameDirty() const { return impl_->frameDirty_; }

void ClientIconEditApp::OnFrameCommitted() { impl_->frameDirty_ = false; }

void ClientIconEditApp::RenderOverlay(SDL_Renderer* renderer, int w, int h) {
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
