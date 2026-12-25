// include/ui/JKUIKit.h — 공용 UI 부품의 단일 계약 (2026-11-29)
//
// 왜: 앱마다 버튼/칩/행/빈 상태를 조금씩 다르게 그리면 "같은 시스템"으로 보이지
// 않는다. 색은 JKTheme 토큰만 쓰고, 기하·상태·대비 검사는 이 헤더 하나를
// 공유한다. 새 앱은 이 부품을 소비하고, 부품이 부족하면 여기에 추가한 뒤
// 모든 앱이 같은 변경을 얻는다(앱별 복제 금지).
//
// 규칙:
//  - 리터럴 색 금지 — theme::current() 토큰만.
//  - 히트 영역 44px 이상(10-foot), 칩 32px 시각 높이.
//  - 대비는 KitContrast로 검사(본문 4.5:1, UI/큰글자 3:1).
//  - 포커스/호버/선택 3상태를 컴포넌트가 스스로 표현한다.
#ifndef JK_UI_KIT_H
#define JK_UI_KIT_H

#include <imgui.h>
#include <theme/JKTheme.h>
#include <theme/JKThemeImGui.h>  // theme::Lighten — 상태 변주도 토큰의 파생만

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstdio>

namespace jk {
namespace ui {

// 상태 배너의 4종 — ui::Banner(자동 페이드)와 BannerStrip(정적 견본)이 같은
// 어휘를 쓴다. 색은 테마의 banner*Bg/bannerText 토큰이 유일한 출처다.
enum class BannerKind { Info, Ok, Warn, Err };

inline ImU32 KitColor(SDL_Color c, int alpha = -1) {
    return IM_COL32(c.r, c.g, c.b, alpha < 0 ? c.a : alpha);
}

inline float KitLinear(float channel) {
    const float c = channel / 255.0f;
    return c <= 0.03928f ? c / 12.92f
                         : std::pow((c + 0.055f) / 1.055f, 2.4f);
}

inline float KitLuminance(SDL_Color c) {
    return 0.2126f * KitLinear(static_cast<float>(c.r)) +
           0.7152f * KitLinear(static_cast<float>(c.g)) +
           0.0722f * KitLinear(static_cast<float>(c.b));
}

// WCAG 대비비. 본문 4.5:1, 큰 글자/UI 경계 3:1.
inline float KitContrast(SDL_Color a, SDL_Color b) {
    const float la = KitLuminance(a);
    const float lb = KitLuminance(b);
    const float hi = std::max(la, lb);
    const float lo = std::min(la, lb);
    return (hi + 0.05f) / (lo + 0.05f);
}

inline void SectionHeader(const char* text) {
    ImGui::Spacing();
    ImGui::SeparatorText(text);
    ImGui::Spacing();
}

// 보조 텍스트 — 본문(widgetText)의 알파 150 한 가지. 경로·개수·힌트처럼
// 읽되 주인공이 아닌 줄. 앱마다 ImGuiCol_TextDisabled(알파 128)와 자체
// 회색을 섞어 쓰던 것을 한 값으로 고정한다(docs/120 §4 보조 11sp).
inline void SecondaryText(const char* text) {
    const auto& t = theme::current();
    ImGui::PushStyleColor(ImGuiCol_Text, KitColor(t.widgetText, 150));
    ImGui::TextUnformatted(text);
    ImGui::PopStyleColor();
}

inline void SecondaryTextF(const char* fmt, ...) {
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    SecondaryText(buf);
}

// 칩 — 32px 시각 높이, 44px 히트. 활성 = selectionBg + selectionText.
inline bool Chip(const char* label, bool active) {
    ImGui::PushID(label);
    ImFont* font = ImGui::GetFont();
    const ImVec2 ts = font->CalcTextSizeA(14.0f, FLT_MAX, 0.0f, label);
    const float w = ts.x + 28.0f;
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const bool clicked = ImGui::InvisibleButton("##chip", ImVec2(w, 44.0f));
    const bool hovered = ImGui::IsItemHovered();
    const auto& t = theme::current();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 a{ p.x, p.y + 6.0f };
    const ImVec2 q{ p.x + w, p.y + 38.0f };
    if (active) dl->AddRectFilled(a, q, KitColor(t.selectionBg), 16.0f);
    dl->AddRect(a, q,
                active ? KitColor(t.selectionBg)
                       : KitColor(hovered
                                      ? theme::Lighten(t.launcherCellOutline, 0.10f)
                                      : t.launcherCellOutline),
                16.0f, 0, 1.0f);
    // 라벨은 가로 중앙 — 좌측 정렬은 폭이 다른 한국어 라벨에서 비대칭으로
    // 보인다(갤러리 선례와 동일한 중심 정렬).
    dl->AddText(font, 14.0f,
                ImVec2(a.x + (w - ts.x) * 0.5f,
                       a.y + (32.0f - ts.y) * 0.5f),
                active ? KitColor(t.selectionText) : KitColor(t.widgetText),
                label);
    ImGui::PopID();
    return clicked;
}

// 색 견본 — 라벨과 함께 한 토큰을 보여 준다.
inline void Swatch(SDL_Color c, const char* label) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const ImVec2 q{ p.x + 28.0f, p.y + 28.0f };
    dl->AddRectFilled(p, q, KitColor(c), 6.0f);
    dl->AddRect(p, q, KitColor(theme::current().launcherCellOutline), 6.0f);
    ImGui::Dummy(ImVec2(34.0f, 28.0f));
    ImGui::SameLine();
    ImGui::TextUnformatted(label);
}

// 리스트 행 — 52px, 좌 아이콘 32 + 제목/보조. 선택 = selectionBg.
inline bool ListRow(const char* title, const char* sub, bool selected) {
    ImGui::PushID(title);
    const float w = ImGui::GetContentRegionAvail().x;
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const bool clicked = ImGui::InvisibleButton("##row", ImVec2(w, 52.0f));
    const bool hovered = ImGui::IsItemHovered();
    const auto& t = theme::current();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    if (selected || hovered) {
        dl->AddRectFilled(
            p, ImVec2(p.x + w, p.y + 52.0f),
            KitColor(selected ? t.selectionBg : t.launcherCellFace,
                     selected ? 255 : 120),
            8.0f);
    }
    dl->AddRectFilled(ImVec2(p.x + 10.0f, p.y + 10.0f),
                       ImVec2(p.x + 42.0f, p.y + 42.0f),
                       KitColor(t.launcherCellFace), 6.0f);
    dl->AddText(ImVec2(p.x + 52.0f, p.y + 9.0f),
                KitColor(selected ? t.selectionText : t.widgetText), title);
    dl->AddText(ImVec2(p.x + 52.0f, p.y + 27.0f),
                selected ? KitColor(t.selectionText, 220)
                         : KitColor(t.widgetText, 150),
                sub);
    ImGui::PopID();
    return clicked;
}

// 빈 상태 — 아이콘 48 + 제목 16 + 힌트 12 + 선택 행동 버튼(120x44).
// 가용 높이 안에서 세로 중앙 정렬한다(갤러리 선례를 그대로 승격). 버튼 클릭 =
// true — 호출자는 이유(폴더 추가/재시도)만 매핑한다.
inline bool EmptyState(const char* title, const char* hint,
                       const char* button = nullptr) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const auto& t = theme::current();
    ImFont* font = ImGui::GetFont();
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const ImVec2 avail = ImGui::GetContentRegionAvail();
    const float contentH = 48.0f + 12.0f + 24.0f + 6.0f + 18.0f + 16.0f +
                           (button != nullptr ? 44.0f : 0.0f);
    const float cx = p.x + avail.x * 0.5f;
    float y = p.y + (avail.y > contentH ? (avail.y - contentH) * 0.5f : 0.0f);

    dl->AddRectFilled(ImVec2(cx - 24.0f, y), ImVec2(cx + 24.0f, y + 48.0f),
                       KitColor(t.launcherCellFace), 8.0f);
    dl->AddRect(ImVec2(cx - 24.0f, y), ImVec2(cx + 24.0f, y + 48.0f),
                KitColor(t.launcherCellOutline), 8.0f);
    y += 48.0f + 12.0f;

    auto centered = [&](float size, const char* text, ImU32 col, float yy) {
        const ImVec2 sz = font->CalcTextSizeA(size, FLT_MAX, 0.0f, text);
        dl->AddText(font, size, ImVec2(cx - sz.x * 0.5f, yy), col, text);
    };
    centered(16.0f, title, KitColor(t.widgetText), y);
    y += 24.0f + 6.0f;
    centered(12.0f, hint, KitColor(t.widgetText, 160), y);
    y += 18.0f + 16.0f;

    bool clicked = false;
    if (button != nullptr) {
        ImGui::SetCursorScreenPos(ImVec2(cx - 60.0f, y));
        clicked = ImGui::Button(button, ImVec2(120.0f, 44.0f));
        y += 44.0f;
    }
    ImGui::SetCursorScreenPos(ImVec2(p.x, y + 12.0f));
    ImGui::Dummy(ImVec2(1.0f, 1.0f));
    return clicked;
}

// 결과 배너 — 4종 1줄. 실제 앱은 ui::Banner(자동 페이드)를 쓰고, 이 부품은
// 디자인 검토용 정적 견본이다. 두 부품이 같은 토큰과 BannerKind를 공유한다.
inline void BannerStrip(const char* text, BannerKind kind) {
    const auto& t = theme::current();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const float w = ImGui::GetContentRegionAvail().x;
    SDL_Color bg = t.bannerInfoBg;
    switch (kind) {
        case BannerKind::Ok:   bg = t.bannerOkBg; break;
        case BannerKind::Warn: bg = t.bannerWarnBg; break;
        case BannerKind::Err:  bg = t.bannerErrBg; break;
        case BannerKind::Info: break;
    }
    dl->AddRectFilled(p, ImVec2(p.x + w, p.y + 36.0f), KitColor(bg), 8.0f);
    dl->AddText(ImVec2(p.x + 12.0f, p.y + 10.0f), KitColor(t.bannerText),
                text);
    ImGui::Dummy(ImVec2(w, 36.0f));
}

// 앱 내부 확인 모달 — 별도 창이 아니라 앱 표면 안에 그려지고 앱 영역에
// 클립된다(공용 서버 대화상자는 시스템 수준 확인 전용). open=true 인 동안
// 표시하며, 결과: 0=대기, 1=확인, 2=취소/Esc.
inline int ConfirmModal(const char* id, bool& open, const char* title,
                        const char* message, const char* okLabel,
                        const char* cancelLabel, bool danger = false) {
    if (!open) return 0;
    if (!ImGui::IsPopupOpen(id)) ImGui::OpenPopup(id);
    const ImVec2 disp = ImGui::GetIO().DisplaySize;
    const float w = std::max(240.0f, std::min(disp.x - 24.0f, 380.0f));
    ImGui::SetNextWindowPos(ImVec2(disp.x * 0.5f, disp.y * 0.5f),
                            ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(w, 0.0f));
    if (!ImGui::BeginPopupModal(
            id, nullptr,
            ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                ImGuiWindowFlags_NoSavedSettings |
                ImGuiWindowFlags_AlwaysAutoResize)) {
        open = false;
        return 0;
    }
    const auto& t = theme::current();
    ImGui::TextUnformatted(title);
    ImGui::Separator();
    ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + w - 24.0f);
    ImGui::TextUnformatted(message);
    ImGui::PopTextWrapPos();
    ImGui::Spacing();
    const float bw =
        (ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ItemSpacing.x) *
        0.5f;
    int result = 0;
    {
        const SDL_Color base = danger ? t.chromeCloseHover : t.selectionBg;
        ImGui::PushStyleColor(ImGuiCol_Button, KitColor(base));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered,
                              KitColor(theme::Lighten(base, 0.10f)));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive,
                              KitColor(theme::Lighten(base, -0.10f)));
        ImGui::PushStyleColor(ImGuiCol_Text, KitColor(t.selectionText));
        if (ImGui::Button(okLabel, ImVec2(bw, 0.0f))) {
            result = 1;
            open = false;
            ImGui::CloseCurrentPopup();
        }
        ImGui::PopStyleColor(4);
    }
    ImGui::SameLine();
    if (ImGui::Button(cancelLabel, ImVec2(bw, 0.0f))) {
        result = 2;
        open = false;
        ImGui::CloseCurrentPopup();
    }
    if (result == 0 && ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
        result = 2;
        open = false;
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
    return result;
}

}  // namespace ui
}  // namespace jk

#endif  // JK_UI_KIT_H
