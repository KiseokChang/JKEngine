// include/text/JKTextPng.h — 임의 문자열 → SDL 텍스처 (stb_truetype 직결)
//
// [2026-11-28] 왜 새 부품인가: 폰에서 **셸 텍스트 스택이 한글을 그리지 못한다**
// (docs/118 — 비트맵=두부, 벡터 아틀라스=무표시, 텍스처 베이크=빈 글리프).
// 라벨은 PNG로 굽는 우회로 살렸지만, 창 제목·작업표시줄 라벨처럼 **런타임 문자열**은
// 굽을 수 없다. 이 부품은 stb_truetype(이미 third_party에 있음)으로 문자열을
// 직접 래스터해 SDL 텍스처를 만든다 — ImGui 앱들이 정상인 것과 같은 폰트 경로.
//
// 계약:
//  - Make(renderer, utf8, px, fill, outlinePx, outline) → SDL_Texture*(RGBA, BLEND)
//  - 캐시: (utf8, px, fill, outline) 키 LRU 256 — 셸은 세대 무효화 시 Clear()
//  - 폰트: ResolveDesktopFontPath() (Android=SECCJK 정적 glyf → 한글 정상)
//  - 실패 = nullptr (호출자는 종전 경로로 폴백 — 조용한 성공 금지)
#ifndef JK_TEXT_PNG_H
#define JK_TEXT_PNG_H

#include <SDL.h>

#include <cstdio>
#include <cstring>
#include <string>
#include <unordered_map>
#include <vector>

#include <JKTextAtlas.h>   // ResolveDesktopFontPath
#include <stb_truetype.h>  // 구현은 JKTextAtlas.cpp 1곳(STB_TRUETYPE_IMPLEMENTATION)

namespace jk {
namespace text {

class TextPng {
public:
    ~TextPng() { Clear(); }

    // 색은 RGB(알파 255) — 외곽선은 outlinePx>0일 때만.
    SDL_Texture* Make(SDL_Renderer* r, const std::string& utf8, float px,
                      SDL_Color fill, float outlinePx = 2.0f,
                      SDL_Color outline = SDL_Color{10, 10, 12, 255}) {
        if (!r || utf8.empty() || px <= 0) return nullptr;
        if (!EnsureFont()) return nullptr;
        char key[64];
        std::snprintf(key, sizeof(key), "%.0f|%02x%02x%02x|%.0f", px, fill.r,
                      fill.g, fill.b, outlinePx);
        const std::string ck = std::string(key) + "|" + utf8;
        auto it = cache_.find(ck);
        if (it != cache_.end()) return it->second.tex;

        // 1) 코드포인트 분해
        struct Cp { unsigned int cp; };
        std::vector<unsigned int> cps;
        for (size_t i = 0; i < utf8.size();) {
            const unsigned char c = static_cast<unsigned char>(utf8[i]);
            unsigned int cp = c;
            int len = 1;
            if (c >= 0xF0) { cp = c & 0x07; len = 4; }
            else if (c >= 0xE0) { cp = c & 0x0F; len = 3; }
            else if (c >= 0xC0) { cp = c & 0x1F; len = 2; }
            for (int k = 1; k < len && i + static_cast<size_t>(k) < utf8.size(); ++k) {
                cp = (cp << 6) | (utf8[i + static_cast<size_t>(k)] & 0x3F);
            }
            cps.push_back(cp);
            i += static_cast<size_t>(len);
        }

        // 2) 비트맵 크기 산정(모든 글리프 수용)
        const float scale = stbtt_ScaleForPixelHeight(&font_, px);
        int ascent = 0, descent = 0, lineGap = 0;
        stbtt_GetFontVMetrics(&font_, &ascent, &descent, &lineGap);
        const int baseY = static_cast<int>(ascent * scale + 0.5f);
        const int lineH = static_cast<int>((ascent - descent + lineGap) * scale + 0.5f);
        const int pad = static_cast<int>(outlinePx) + 2;

        int penX = 0;
        std::vector<int> advance(cps.size(), 0);
        for (size_t i = 0; i < cps.size(); ++i) {
            int adv = 0, lsb = 0;
            stbtt_GetCodepointHMetrics(&font_, cps[i], &adv, &lsb);
            advance[i] = static_cast<int>(adv * scale + 0.5f);
            penX += advance[i];
        }
        const int w = penX + pad * 2;
        const int h = lineH + pad * 2;

        // 3) 래스터(알파만)
        std::vector<unsigned char> alpha(static_cast<size_t>(w) * h, 0);
        penX = pad;
        for (size_t i = 0; i < cps.size(); ++i) {
            int gx0 = 0, gy0 = 0, gx1 = 0, gy1 = 0;
            stbtt_GetCodepointBitmapBox(&font_, cps[i], scale, scale, &gx0, &gy0,
                                        &gx1, &gy1);
            const int gw = gx1 - gx0;
            const int gh = gy1 - gy0;
            if (gw > 0 && gh > 0) {
                std::vector<unsigned char> gbmp(static_cast<size_t>(gw) * gh, 0);
                stbtt_MakeCodepointBitmap(&font_, gbmp.data(), gw, gh, gw, scale,
                                          scale, cps[i]);
                const int ox = penX + gx0;
                const int oy = pad + baseY + gy0;
                for (int y = 0; y < gh; ++y) {
                    for (int x = 0; x < gw; ++x) {
                        const int px2 = ox + x;
                        const int py2 = oy + y;
                        if (px2 < 0 || py2 < 0 || px2 >= w || py2 >= h) continue;
                        const unsigned char v = gbmp[static_cast<size_t>(y) * gw + x];
                        unsigned char& dst = alpha[static_cast<size_t>(py2) * w + px2];
                        if (v > dst) dst = v;
                    }
                }
            }
            penX += advance[i];
        }

        // 4) RGBA 합성(외곽선 = 알파 확장 근사: 주변 픽셀 max)
        std::vector<unsigned char> rgba(static_cast<size_t>(w) * h * 4, 0);
        const int o = static_cast<int>(outlinePx);
        for (int y = 0; y < h; ++y) {
            for (int x = 0; x < w; ++x) {
                const unsigned char a = alpha[static_cast<size_t>(y) * w + x];
                unsigned char oa = 0;
                if (o > 0) {
                    for (int dy = -o; dy <= o && oa == 0; ++dy) {
                        for (int dx = -o; dx <= o; ++dx) {
                            const int nx = x + dx, ny = y + dy;
                            if (nx < 0 || ny < 0 || nx >= w || ny >= h) continue;
                            if (alpha[static_cast<size_t>(ny) * w + nx] > 0) { oa = 255; break; }
                        }
                    }
                } else {
                    oa = a;
                }
                unsigned char* p4 = rgba.data() + (static_cast<size_t>(y) * w + x) * 4;
                if (a > 0) { p4[0] = fill.r; p4[1] = fill.g; p4[2] = fill.b; p4[3] = a; }
                else if (oa > 0) { p4[0] = outline.r; p4[1] = outline.g; p4[2] = outline.b; p4[3] = oa; }
            }
        }

        SDL_Texture* tex = SDL_CreateTexture(r, SDL_PIXELFORMAT_RGBA32,
                                             SDL_TEXTUREACCESS_STATIC, w, h);
        if (!tex) return nullptr;
        SDL_UpdateTexture(tex, nullptr, rgba.data(), w * 4);
        SDL_SetTextureBlendMode(tex, SDL_BLENDMODE_BLEND);
        if (cache_.size() > 256) Clear();
        cache_[ck] = Entry{tex, w, h};
        return tex;
    }

    void Clear() {
        for (auto& kv : cache_)
            if (kv.second.tex) SDL_DestroyTexture(kv.second.tex);
        cache_.clear();
    }

    bool Ready() const { return loaded_; }

private:
    struct Entry { SDL_Texture* tex = nullptr; int w = 0; int h = 0; };

    bool EnsureFont() {
        if (loaded_) return true;
        const std::string path = ResolveDesktopFontPath();
        if (path.empty()) {
            std::fprintf(stderr, "[textpng] no font path\n");
            return false;
        }
        FILE* f = std::fopen(path.c_str(), "rb");
        if (!f) {
            std::fprintf(stderr, "[textpng] open failed: %s\n", path.c_str());
            return false;
        }
        std::fseek(f, 0, SEEK_END);
        const long n = std::ftell(f);
        std::fseek(f, 0, SEEK_SET);
        if (n <= 0) { std::fclose(f); return false; }
        fontData_.resize(static_cast<size_t>(n));
        const size_t got = std::fread(fontData_.data(), 1, fontData_.size(), f);
        std::fclose(f);
        if (got != fontData_.size()) return false;
        const int off = stbtt_GetFontOffsetForIndex(fontData_.data(), 0);
        if (off < 0 || !stbtt_InitFont(&font_, fontData_.data(), off)) {
            std::fprintf(stderr, "[textpng] InitFont failed (%s)\n", path.c_str());
            return false;
        }
        std::fprintf(stderr, "[textpng] font loaded (%s)\n", path.c_str());
        loaded_ = true;
        return true;
    }

    stbtt_fontinfo font_{};
    std::vector<unsigned char> fontData_;
    bool loaded_ = false;
    std::unordered_map<std::string, Entry> cache_;
};

}  // namespace text
}  // namespace jk

#endif  // JK_TEXT_PNG_H
