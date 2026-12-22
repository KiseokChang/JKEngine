// ClientPcxApp.cpp — 이미지 뷰어 클라 UI (ImGui 재작성, 2026-12-23).
#include <apps/ClientPcxApp.h>

#include <JKImageLoader.h>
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
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace jk {
namespace {

struct ViewerImage {
    int w = 0;
    int h = 0;
    std::vector<uint8_t> rgba;
};

#pragma pack(push, 1)
struct PcxHeader {
    uint8_t manufacturer;
    uint8_t version;
    uint8_t encoding;
    uint8_t bitsPerPixel;
    uint16_t x1;
    uint16_t y1;
    uint16_t x2;
    uint16_t y2;
    uint16_t horizDPI;
    uint16_t vertDPI;
    uint8_t egaPalette[48];
    uint8_t reserved1;
    uint8_t numPlanes;
    uint16_t bytesPerLine;
    uint16_t paletteInfo;
    uint16_t hScreenSize;
    uint16_t vScreenSize;
    uint8_t filler[54];
};
#pragma pack(pop)
static_assert(sizeof(PcxHeader) == 128, "PCX header size mismatch");

bool ReadPcxRleLine(FILE* fp, uint8_t* out, int bytes) {
    int n = 0;
    while (n < bytes) {
        int c = fgetc(fp);
        if (c == EOF) return false;
        const uint8_t b = static_cast<uint8_t>(c);
        if ((b & 0xC0) == 0xC0) {
            int count = b & 0x3F;
            c = fgetc(fp);
            if (c == EOF) return false;
            const uint8_t value = static_cast<uint8_t>(c);
            while (count-- > 0 && n < bytes) out[n++] = value;
        } else {
            out[n++] = b;
        }
    }
    return true;
}

bool LoadPcxRgba(const std::string& path, ViewerImage& out) {
    FILE* fp = std::fopen(path.c_str(), "rb");
    if (!fp) return false;
    PcxHeader header{};
    if (std::fread(&header, sizeof(header), 1, fp) != 1) {
        std::fclose(fp);
        return false;
    }
    if (header.manufacturer != 0x0A || header.encoding != 1 ||
        header.bitsPerPixel != 8 || header.numPlanes != 1) {
        std::fclose(fp);
        return false;
    }
    const int width = header.x2 - header.x1 + 1;
    const int height = header.y2 - header.y1 + 1;
    const int bytesPerLine = header.bytesPerLine;
    if (width <= 0 || height <= 0 || bytesPerLine <= 0 || width > 16384 ||
        height > 16384) {
        std::fclose(fp);
        return false;
    }
    if (std::fseek(fp, -769, SEEK_END) != 0) {
        std::fclose(fp);
        return false;
    }
    if (fgetc(fp) != 0x0C) {
        std::fclose(fp);
        return false;
    }
    uint8_t palette[256][3];
    for (int i = 0; i < 256; ++i) {
        const int r = fgetc(fp);
        const int g = fgetc(fp);
        const int b = fgetc(fp);
        if (r == EOF || g == EOF || b == EOF) {
            std::fclose(fp);
            return false;
        }
        palette[i][0] = static_cast<uint8_t>(r);
        palette[i][1] = static_cast<uint8_t>(g);
        palette[i][2] = static_cast<uint8_t>(b);
    }
    ViewerImage tmp;
    tmp.w = width;
    tmp.h = height;
    tmp.rgba.resize(static_cast<size_t>(width) * height * 4);
    std::fseek(fp, sizeof(header), SEEK_SET);
    std::vector<uint8_t> line(static_cast<size_t>(bytesPerLine));
    for (int y = 0; y < height; ++y) {
        if (!ReadPcxRleLine(fp, line.data(), bytesPerLine)) {
            std::fclose(fp);
            return false;
        }
        for (int x = 0; x < width; ++x) {
            const uint8_t idx = line[static_cast<size_t>(x)];
            uint8_t* px = &tmp.rgba[(static_cast<size_t>(y) * width + x) * 4];
            px[0] = palette[idx][0];
            px[1] = palette[idx][1];
            px[2] = palette[idx][2];
            px[3] = 255;
        }
    }
    std::fclose(fp);
    out = std::move(tmp);
    return true;
}

std::string LowerExt(const std::string& path) {
    const size_t slash = path.find_last_of("/\\");
    const size_t dot = path.find_last_of('.');
    if (dot == std::string::npos || (slash != std::string::npos && dot < slash))
        return std::string();
    std::string ext = path.substr(dot);
    for (char& c : ext)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return ext;
}

bool LoadViewerImageRgba(const std::string& path, ViewerImage& out) {
    if (LowerExt(path) == ".pcx") return LoadPcxRgba(path, out);
    LoadedImage img;
    if (!LoadImageFile(path, img) || img.w <= 0 || img.h <= 0 ||
        img.rgba.size() != static_cast<size_t>(img.w) * img.h * 4) {
        return false;
    }
    out.w = img.w;
    out.h = img.h;
    out.rgba = std::move(img.rgba);
    return true;
}

constexpr int kZoomSteps[] = { 25, 33, 50, 66, 75, 100,
                               125, 150, 200, 250, 300, 400, 500, 600, 800 };
constexpr int kZoomCount = static_cast<int>(sizeof(kZoomSteps) / sizeof(int));
constexpr int kIndex100 = 5;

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
std::string BaseName(const std::string& p) {
    const size_t slash = p.find_last_of("/\\");
    return slash == std::string::npos ? p : p.substr(slash + 1);
}

}  // namespace

class ClientPcxApp::Impl {
public:
    ViewerImage image;
    std::string path_;
    std::string status_;
    ui::BannerKind statusKind_ = ui::BannerKind::Info;

    bool fit = true;
    int zoomIndex = kIndex100;
    float panX = 0.0f, panY = 0.0f;
    bool dragging = false;
    float dragStartX = 0.0f, dragStartY = 0.0f;
    float panStartX = 0.0f, panStartY = 0.0f;

    bool openDialogRequested = false;
    char pathInput[512] = "";
    bool startupDialogShown = false;

    SDL_Texture* tex = nullptr;
    SDL_Renderer* texRenderer = nullptr;
    bool texDirty = false;

    bool imguiReady_ = false;
    bool frameDirty_ = true;

    void DestroyTexture() {
        if (tex) {
            SDL_DestroyTexture(tex);
            tex = nullptr;
        }
        texRenderer = nullptr;
        texDirty = false;
    }

    void SetStatus(const std::string& s, ui::BannerKind k) {
        status_ = s;
        statusKind_ = k;
        frameDirty_ = true;
    }

    bool HasImage() const { return image.w > 0 && image.h > 0; }

    void OpenPath(const std::string& path) {
        ViewerImage img;
        if (path.empty() || !LoadViewerImageRgba(path, img)) {
            SetStatus(path.empty() ? "경로를 입력하세요"
                                   : ("불러오지 못했습니다: " + path),
                      ui::BannerKind::Err);
            return;
        }
        image = std::move(img);
        path_ = path;
        texDirty = true;
        fit = true;
        zoomIndex = kIndex100;
        panX = panY = 0.0f;
        char info[640];
        std::snprintf(info, sizeof(info), "%s · %d×%d", BaseName(path).c_str(),
                      image.w, image.h);
        SetStatus(info, ui::BannerKind::Ok);
    }

    void ZoomStep(int dir) {
        if (!HasImage()) return;
        fit = false;
        const int next = zoomIndex + dir;
        if (next < 0 || next >= kZoomCount) return;
        zoomIndex = next;
        ClampPanForCanvas();
        frameDirty_ = true;
    }

    void SetFit() {
        fit = true;
        panX = panY = 0.0f;
        frameDirty_ = true;
    }
    void SetActual() {
        fit = false;
        zoomIndex = kIndex100;
        panX = panY = 0.0f;
        frameDirty_ = true;
    }

    void ClampPanForCanvas() {
        // 캔버스 치수는 BuildUi가 갱신한다.
        if (fit) {
            panX = panY = 0.0f;
            return;
        }
        const float scale = kZoomSteps[zoomIndex] / 100.0f;
        const float drawW = std::max(1.0f, image.w * scale);
        const float drawH = std::max(1.0f, image.h * scale);
        const float maxX = canvasW * 0.5f + drawW * 0.5f;
        const float maxY = canvasH * 0.5f + drawH * 0.5f;
        panX = std::clamp(panX, -maxX, maxX);
        panY = std::clamp(panY, -maxY, maxY);
    }

    float canvasW = 1.0f, canvasH = 1.0f;

    void BuildUi(float w, float h, SDL_Renderer* renderer);
};

void ClientPcxApp::Impl::BuildUi(float w, float h, SDL_Renderer* renderer) {
    const auto& t = jk::theme::current();
    const float s = jk::text::LiveImGuiScale();
    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(ImVec2(w, h));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    const bool open = ImGui::Begin(
        "##pcx", nullptr,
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
    const float margin = jk::text::ScaleUiPxF(12.0f);
    const float gap = jk::text::ScaleUiPxF(8.0f);
    const float rowH = jk::text::ScaleUiPxF(40.0f);
    const float top = std::max(jk::text::ScaleUiPxF(8.0f),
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

    // ---- 툴바 ----
    const float y1 = top;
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

    const float openW = jk::text::ScaleUiPxF(88.0f);
    float bx = margin;
    if (accentButton("열기", bx, openW)) {
        if (!path_.empty()) {
            std::snprintf(pathInput, sizeof(pathInput), "%s", path_.c_str());
        }
        openDialogRequested = true;
    }
    bx += openW + gap;

    // 파일명/정보 칩.
    const std::string title = HasImage() ? BaseName(path_) : "이미지 없음";
    {
        const ImVec2 ts = ImGui::CalcTextSize(title.c_str());
        const float maxW = std::max(jk::text::ScaleUiPxF(80.0f),
                                    w - bx - margin -
                                        jk::text::ScaleUiPxF(390.0f));
        const float pw = std::min(maxW, ts.x + jk::text::ScaleUiPxF(28.0f));
        const float rad = rowH * 0.5f;
        dl->AddRectFilled(ImVec2(bx, y1), ImVec2(bx + pw, y1 + rowH),
                          ui::KitColor(cardFill), rad);
        dl->AddRect(ImVec2(bx, y1), ImVec2(bx + pw, y1 + rowH),
                    ui::KitColor(cardBorder), rad, 0, std::max(1.0f, s));
        dl->AddText(font, fs,
                    ImVec2(bx + jk::text::ScaleUiPxF(14.0f),
                           y1 + (rowH - ts.y) * 0.5f),
                    colText, title.c_str(), nullptr,
                    pw - jk::text::ScaleUiPxF(28.0f));
    }

    // 우측 줌 버튼.
    const float zBtnW = jk::text::ScaleUiPxF(56.0f);
    const float zoomLblW = jk::text::ScaleUiPxF(68.0f);
    const float rightStart =
        w - margin - zoomLblW - gap - (zBtnW + gap) * 4.0f;
    if (plainButton("맞춤", rightStart, zBtnW)) SetFit();
    if (plainButton("1:1", rightStart + (zBtnW + gap), zBtnW)) SetActual();
    if (plainButton("-", rightStart + (zBtnW + gap) * 2.0f, zBtnW))
        ZoomStep(-1);
    if (plainButton("+", rightStart + (zBtnW + gap) * 3.0f, zBtnW))
        ZoomStep(1);
    char zlbl[32];
    if (!HasImage()) {
        std::snprintf(zlbl, sizeof(zlbl), "-");
    } else if (fit) {
        std::snprintf(zlbl, sizeof(zlbl), "맞춤");
    } else {
        std::snprintf(zlbl, sizeof(zlbl), "%d%%", kZoomSteps[zoomIndex]);
    }
    {
        const ImVec2 zs = ImGui::CalcTextSize(zlbl);
        dl->AddText(font, fs,
                    ImVec2(w - margin - zs.x, y1 + (rowH - zs.y) * 0.5f),
                    colText, zlbl);
    }

    // ---- 캔버스 ----
    const float canvasX = 0.0f;
    const float canvasY = y1 + rowH + gap;
    const float canvasWv = w;
    const float canvasHv = std::max(1.0f, h - canvasY);
    canvasW = canvasWv;
    canvasH = canvasHv;
    const SDL_Color viewBg = dark ? MixC(bg, SDL_Color{0, 0, 0, 255}, 0.25f)
                                  : MixC(bg, SDL_Color{255, 255, 255, 255}, 0.45f);
    dl->AddRectFilled(ImVec2(canvasX, canvasY),
                      ImVec2(canvasX + canvasWv, canvasY + canvasHv),
                      ui::KitColor(viewBg));
    dl->AddRect(ImVec2(canvasX, canvasY),
                ImVec2(canvasX + canvasWv, canvasY + canvasHv),
                ui::KitColor(cardBorder));

    // texture 업로드/재생성.
    if (HasImage() && renderer) {
        if (tex && texRenderer != renderer) {
            SDL_DestroyTexture(tex);
            tex = nullptr;
            texRenderer = nullptr;
            texDirty = true;
        }
        if (!tex && texDirty) {
            tex = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGBA32,
                                    SDL_TEXTUREACCESS_STATIC, image.w, image.h);
            if (tex) {
                SDL_UpdateTexture(tex, nullptr, image.rgba.data(),
                                  image.w * 4);
                SDL_SetTextureBlendMode(tex, SDL_BLENDMODE_BLEND);
                texRenderer = renderer;
            }
            texDirty = false;
        }
    }

    if (!HasImage()) {
        // ui::EmptyState를 캔버스 안에 그린다.
        const ImVec2 saveCursor = ImGui::GetCursorScreenPos();
        ImGui::SetCursorScreenPos(ImVec2(canvasX, canvasY));
        ImGui::SetCursorScreenPos(ImVec2(canvasX + jk::text::ScaleUiPxF(20.0f),
                                        canvasY + jk::text::ScaleUiPxF(20.0f)));
        ImGui::BeginChild("##empty", ImVec2(std::max(1.0f, canvasWv -
                                                              jk::text::ScaleUiPxF(40.0f)),
                                            std::max(1.0f, canvasHv -
                                                               jk::text::ScaleUiPxF(40.0f))),
                          false,
                          ImGuiWindowFlags_NoDecoration |
                              ImGuiWindowFlags_NoBackground);
        if (ui::EmptyState("열린 이미지가 없습니다",
                           "PCX · PNG · JPG · BMP 파일을 열 수 있습니다",
                           "이미지 열기")) {
            openDialogRequested = true;
        }
        ImGui::EndChild();
        (void)saveCursor;
    } else {
        float scale = 1.0f;
        if (fit) {
            scale = std::min(canvasWv / image.w, canvasHv / image.h);
        } else {
            scale = kZoomSteps[zoomIndex] / 100.0f;
        }
        const float drawW = std::max(1.0f, image.w * scale);
        const float drawH = std::max(1.0f, image.h * scale);
        ClampPanForCanvas();
        const float ix = canvasX + (canvasWv - drawW) * 0.5f + panX;
        const float iy = canvasY + (canvasHv - drawH) * 0.5f + panY;
        dl->PushClipRect(ImVec2(canvasX, canvasY),
                         ImVec2(canvasX + canvasWv, canvasY + canvasHv), true);
        if (tex) {
            dl->AddImage((ImTextureID)tex, ImVec2(ix, iy),
                         ImVec2(ix + drawW, iy + drawH));
        } else {
            dl->AddRectFilled(ImVec2(ix, iy), ImVec2(ix + drawW, iy + drawH),
                              ui::KitColor(t.launcherCellFace), 8.0f);
        }
        dl->PopClipRect();

        // 팬 드래그/휠.
        ImGui::SetCursorScreenPos(ImVec2(canvasX, canvasY));
        ImGui::InvisibleButton("##view", ImVec2(canvasWv, canvasHv),
                               ImGuiButtonFlags_MouseButtonLeft);
        if (ImGui::IsItemActivated()) {
            dragging = true;
            const ImVec2 mp = ImGui::GetIO().MousePos;
            dragStartX = mp.x;
            dragStartY = mp.y;
            panStartX = panX;
            panStartY = panY;
        }
        if (ImGui::IsItemActive() && dragging) {
            const ImVec2 mp = ImGui::GetIO().MousePos;
            panX = panStartX + (mp.x - dragStartX);
            panY = panStartY + (mp.y - dragStartY);
            fit = false;
            frameDirty_ = true;
        }
        if (ImGui::IsItemDeactivated()) {
            dragging = false;
            ClampPanForCanvas();
            frameDirty_ = true;
        }
        if (ImGui::IsItemHovered() && ImGui::GetIO().MouseWheel != 0.0f) {
            ZoomStep(ImGui::GetIO().MouseWheel > 0.0f ? 1 : -1);
        }
    }

    // ---- 상태 배너(하단 좌측, 캔버스 위) ----
    if (!status_.empty()) {
        SDL_Color sbg = t.bannerInfoBg;
        switch (statusKind_) {
            case ui::BannerKind::Ok: sbg = t.bannerOkBg; break;
            case ui::BannerKind::Warn: sbg = t.bannerWarnBg; break;
            case ui::BannerKind::Err: sbg = t.bannerErrBg; break;
            default: break;
        }
        const float bh = jk::text::ScaleUiPxF(40.0f);
        const float bw = std::min(canvasWv - margin * 2.0f,
                                  ImGui::CalcTextSize(status_.c_str()).x +
                                      jk::text::ScaleUiPxF(28.0f));
        const ImVec2 p(margin, h - margin - bh);
        dl->AddRectFilled(p, ImVec2(p.x + bw, p.y + bh), ui::KitColor(sbg),
                          jk::text::ScaleUiPxF(8.0f));
        dl->AddText(font, fs, ImVec2(p.x + jk::text::ScaleUiPxF(14.0f),
                                     p.y + (bh - fs) * 0.5f),
                    ui::KitColor(t.bannerText), status_.c_str(), nullptr,
                    bw - jk::text::ScaleUiPxF(28.0f));
    }

    // ---- 열기 대화상자 ----
    if (openDialogRequested) {
        ImGui::OpenPopup("##openimg");
        openDialogRequested = false;
    }
    const float popW = std::min(w - margin * 2.0f,
                                jk::text::ScaleUiPxF(560.0f));
    ImGui::SetNextWindowSize(ImVec2(popW, 0.0f));
    if (ImGui::BeginPopupModal("##openimg", nullptr,
                               ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoTitleBar |
                                   ImGuiWindowFlags_NoSavedSettings)) {
        ImGui::TextUnformatted("이미지 열기");
        ImGui::Separator();
        ImGui::TextUnformatted("파일 경로");
        if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
        ImGui::SetNextItemWidth(popW - jk::text::ScaleUiPxF(32.0f));
        const bool enterOpen = ImGui::InputText(
            "##path", pathInput, sizeof(pathInput),
            ImGuiInputTextFlags_EnterReturnsTrue);
        ui::SecondaryText("PCX · PNG · JPG · BMP");
        if (statusKind_ == ui::BannerKind::Err && !status_.empty()) {
            ImGui::Spacing();
            ui::BannerStrip(status_.c_str(), ui::BannerKind::Err);
        }
        ImGui::Spacing();
        const float bw2 = jk::text::ScaleUiPxF(120.0f);
        auto tryOpen = [&]() {
            OpenPath(std::string(pathInput));
            if (!status_.empty() && statusKind_ != ui::BannerKind::Err) {
                ImGui::CloseCurrentPopup();
            }
        };
        if (ImGui::Button("열기", ImVec2(bw2, rowH)) || enterOpen) tryOpen();
        ImGui::SameLine();
        if (ImGui::Button("취소", ImVec2(bw2, rowH))) {
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }

    ImGui::PopStyleColor(1);
    ImGui::PopStyleVar(1);
    ImGui::End();
    ImGui::PopStyleVar(2);
}

ClientPcxApp::ClientPcxApp() : impl_(std::make_unique<Impl>()) {}
ClientPcxApp::~ClientPcxApp() = default;

void ClientPcxApp::OnInit() {
    auto main = std::make_unique<JKWindow>("PCX 뷰어");
    main->SetWindowRect(JKRect{ 0, 0, jk::text::ScaleUiPx(1280),
                                   jk::text::ScaleUiPx(680) });
    main->SetAttrFlags(WA_CHROMELESS);
    SetMainWindow(std::move(main));

    ImGui::CreateContext();
    jk::theme::ApplyImGuiTheme();
    ImGui::GetIO().IniFilename = nullptr;
    (void)jk::text::AddImGuiKoreanFont(ImGui::GetIO().Fonts);
}

void ClientPcxApp::OnClose() {
    impl_->DestroyTexture();
    if (impl_->imguiReady_) {
        ImGui_ImplJKWindow_Shutdown();
        ImGui::DestroyContext();
        impl_->imguiReady_ = false;
    }
}

void ClientPcxApp::OnThemeChanged() {
    jk::theme::ApplyImGuiTheme();
    impl_->frameDirty_ = true;
}

void ClientPcxApp::OnDisplayScaleChanged() { impl_->frameDirty_ = true; }

bool ClientPcxApp::PreProcessMessage(const JKEvent& ev) {
    ImGui_ImplJKWindow_ProcessJKEvent(ev);
    impl_->frameDirty_ = true;
    return true;
}

bool ClientPcxApp::IsFrameDirty() const { return impl_->frameDirty_; }

void ClientPcxApp::OnFrameCommitted() { impl_->frameDirty_ = false; }

void ClientPcxApp::RenderOverlay(SDL_Renderer* renderer, int w, int h) {
    if (!impl_->imguiReady_) {
        if (!ImGui_ImplJKWindow_Init(renderer)) return;
        impl_->imguiReady_ = true;
    }
    if (!impl_->startupDialogShown) {
        impl_->startupDialogShown = true;
        if (impl_->path_.empty() && impl_->pathInput[0] == '\0') {
            impl_->openDialogRequested = true;
        }
    }
    ImGui_ImplJKWindow_NewFrame(1.0f / 60.0f, w, h);
    ImGui::NewFrame();
    impl_->BuildUi(static_cast<float>(w), static_cast<float>(h), renderer);
    ImGui::Render();
    ImGui_ImplJKWindow_RenderDrawData(ImGui::GetDrawData(), renderer);
}

}  // namespace jk
