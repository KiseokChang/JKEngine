// include/text/JKImGuiFont.h — 앱 ImGui 한글 폰트 등록 정본 (docs/106 §2-5)
//
// 왜: "ResolveDesktopFontPath → AddFontFromFileTTF(16px, Korean ranges) →
// 성공 시 koreanFont_=true" 5줄이 앱 TU 14곳에 복사돼 있었다. 한 곳만
// GlyphRanges/크기를 빠뜨리면 그 앱에서만 한글이 네모로 나오는 식의
// 조용한 드리프트가 생긴다. 계약(폰트 부재 = 커스텀 폰트 스킵, 하드코딩
// malgun 금지 — 리눅스 AddFont assert 원존)을 한 곳에 둔다.
#ifndef JK_IMGUI_FONT_H
#define JK_IMGUI_FONT_H

#include <imgui.h>

#include <JKTextAtlas.h>   // jk::text::ResolveDesktopFontPath
#include <JKImguiRebind.h>  // ImGuiFontSpecs — 라이브 배율 폰트 재등록

#include <cstdio>
#include <string>

namespace jk {
namespace text {

// [2026-12-11 화면 배율, 2026-12-12 라이브 적용] 폰트 등록 px = 원 px × 배율.
// 미설정 = 1.0(기존 16px 그대로). 최소 8px 방어.
// **로드 시 배율 기록**: 이미 24px로 구운 아틀라스에 대해 라이브 훅은
// FontGlobalScale = 새배율/로드배율 비율을 쓴다(아틀라스 재굽기 없이 즉시 반영).
inline float& ImGuiFontScaleAtLoadRef() {
    static float s = 1.0f;
    return s;
}
inline float ImGuiFontScaleAtLoad() { return ImGuiFontScaleAtLoadRef(); }

inline float ScaledImGuiFontSize(float sizePx) {
    const float s = LiveImGuiScale();
    ImGuiFontScaleAtLoadRef() = (s > 0.0f ? s : 1.0f);
    const float v = sizePx * (s > 0.0f ? s : 1.0f);
    return v < 8.0f ? 8.0f : v;
}

// ImGui 기본 폰트로 데스크톱 한글 폰트를 등록한다.
// 반환 = 등록 성공(폰트 부재/로드 실패 = false — 호출자는 기본 글리프로 계속).
inline bool AddImGuiKoreanFont(ImFontAtlas* atlas, float sizePx = 16.0f) {
    if (!atlas) return false;
    const float basePx = sizePx;
    sizePx = ScaledImGuiFontSize(sizePx);  // 2026-12-11 화면 배율
    jk::imgui_hooks::RegisterImGuiFont(basePx, nullptr, false);
#if defined(__ANDROID__)
    // Android stb 실측(2026-11-29): SECCJK-Regular-Extra는 cmap 글리프가 전부 0
    // (.notdef — 단독 사용 시 전면 두부), OneUISansKR-VF는 ASCII가 0이고 한글만
    // 있다. DroidSans는 ASCII만 있다. 따라서 **DroidSans 베이스 + OneUI 한글
    // 병합**이 유일하게 둘 다 렌더한다. 병합 범위에서 Basic Latin을 제외해야
    // OneUI의 .notdef가 라틴 글리프를 덮지 않는다.
    static const ImWchar kHangulOnly[] = {
        0x1100, 0x11FF,  // Hangul Jamo
        0x3131, 0x318E,  // Compatibility Jamo
        0xAC00, 0xD7A3,  // Hangul Syllables
        0,
    };
    // Basic Latin + Latin Supplement + …(U+2026). 말줄임 글리프는 기본 범위에
    // 없어 갤러리 라벨 끝이 두부가 된다 — DroidSans에 글리프가 있으므로 범위만
    // 넓힌다.
    static const ImWchar kBaseRanges[] = {
        0x0020, 0x00FF,
        0x2026, 0x2026,
        0,
    };
    ImFont* base = atlas->AddFontFromFileTTF(
        "/system/fonts/DroidSans.ttf", sizePx, nullptr, kBaseRanges);
    if (!base) {
        std::fprintf(stderr, "[imgui-font] android base FAILED\n");
        return false;
    }
    ImFontConfig merge;
    merge.MergeMode = true;
    ImFont* kor = atlas->AddFontFromFileTTF(
        "/system/fonts/OneUISansKR-VF.ttf", sizePx, &merge, kHangulOnly);
    std::fprintf(stderr, "[imgui-font] android base=1 merge=%d\n",
                 kor != nullptr ? 1 : 0);
    return kor != nullptr;
#else
    const std::string fontPath = ResolveDesktopFontPath();
    if (fontPath.empty()) {
        // [2026-11-25 진단] 폰에서 앱 내부 한글이 깨질 때 원인 판별용 1줄.
        std::fprintf(stderr, "[imgui-font] resolve empty -> 기본 글리프\n");
        return false;
    }
    const bool ok =
        atlas->AddFontFromFileTTF(fontPath.c_str(), sizePx, nullptr,
                                  atlas->GetGlyphRangesKorean()) != nullptr;
    std::fprintf(stderr, "[imgui-font] %s -> %s (%.0fpx)\n",
                 ok ? "loaded" : "FAILED", fontPath.c_str(), sizePx);
    return ok;
#endif
}

// 커스텀 글리프 범위(예: 브라우저의 ★☆ 북마크 토글) — 범위 계약은 호출자 소관,
// 폰트 해석/실패 처리만 공유한다.
inline bool AddImGuiKoreanFont(ImFontAtlas* atlas, float sizePx,
                               const ImWchar* ranges) {
    if (!atlas || !ranges) return false;
    const float basePx = sizePx;
#if defined(__ANDROID__)
    // Android에서는 커스텀 범위(★☆ 등)보다 ASCII+한글 기본 병합이 우선이다.
    // 단독 한글 폰트/빈 폰트 선택은 전면 두부를 만든다(위 실측).
    // 기본 오버로드가 스케일·레지스트리 등록을 담당한다(이중 스케일 방지 —
    // 2026-12-16 수리: 이전 코드는 여기서 스케일 후 위임해 2배로 커졌다).
    (void)ranges;
    return AddImGuiKoreanFont(atlas, basePx);
#else
    sizePx = ScaledImGuiFontSize(sizePx);  // 2026-12-11 화면 배율
    jk::imgui_hooks::RegisterImGuiFont(basePx, ranges, true);
    const std::string fontPath = ResolveDesktopFontPath();
    if (fontPath.empty()) return false;
    return atlas->AddFontFromFileTTF(fontPath.c_str(), sizePx, nullptr, ranges) !=
           nullptr;
#endif
}

}  // namespace text
}  // namespace jk

#endif  // JK_IMGUI_FONT_H
