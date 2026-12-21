// include/JKChromeMetrics.h — 창 크롬 기하 단일 진실원 (docs/106 §2-6, docs/109)
//
// [2026-12-22 타이틀 바 재설계] 사용자 피드백 "버튼이 마우스로 찍기 불편할
// 정도로 작다" — 타이틀 밴드/버튼 기하를 한 곳에서 소유하고 클라(표면 페인트
// + 단일 프로세스 히트테스트)와 서버(크롬 페인트·히트테스트·호버·패스스루
// 클램프)가 같은 함수만 소비한다. 상수 포킹 금지.
//
// 규약:
//  - kBorder = 창 가장자리 두께(논리 px, 불변).
//  - TitleHeight() = 셀 메트릭 연동(jk::text::ChromeTitleBarHeight: 데스크톱
//    최소 40, 터치 표면 최소 48 — 32/40px 버튼 + 4px 여백·간격).
//  - ButtonSize/Margin/Gap/Boxes = 표면 px 기하. 우측부터 [최소화][최대화]
//    [닫기] 순, 각 Box 는 표면 좌표(창 원점 기준).
//  - ClientRect(win) = JKWindow::GetClientRect 계약과 등호(셀프테스트 단정).
#ifndef JK_CHROME_METRICS_H
#define JK_CHROME_METRICS_H

#include <JKTypes.h>
#include <JKTextAtlas.h>  // jk::text::ChromeTitleBarHeight (셀 메트릭 연동)

namespace jk {
namespace chrome {

inline constexpr int kBorder = 2;
// 히트스트립(리사이즈 가장자리) 두께 — 서버 TryChromeGrab 과 같은 값.
inline constexpr int kResizeHotspot = 6;
// 버튼 여백·간격(표면 px). 40px 밴드에서 32px 버튼 → 4px 상하 여백.
inline constexpr int kButtonMargin = 4;
inline constexpr int kButtonGap = 4;

// 타이틀 바 높이 — 셀 메트릭 연동(JKWindow.cpp와 같은 산식).
inline int TitleHeight() { return jk::text::ChromeTitleBarHeight(); }

// 버튼 한 변: 밴드 높이 - 8, [32, 48] 클램프(밴드 40→32, 48→40).
inline int ButtonSize(int titleBarH) {
    int s = titleBarH - 8;
    if (s < 32) s = 32;
    if (s > 48) s = 48;
    return s;
}

// 버튼 세로 원점 — 밴드 안 세로 중앙.
inline int ButtonY(int titleBarH) {
    const int y = (titleBarH - ButtonSize(titleBarH)) / 2;
    return y > 0 ? y : 0;
}

inline JKRect CloseButtonBox(int surfaceW, int titleBarH) {
    const int s = ButtonSize(titleBarH);
    return JKRect{ surfaceW - kButtonMargin - s, ButtonY(titleBarH), s, s };
}

inline JKRect MaximizeButtonBox(int surfaceW, int titleBarH) {
    const JKRect c = CloseButtonBox(surfaceW, titleBarH);
    const int s = ButtonSize(titleBarH);
    return JKRect{ c.x - kButtonGap - s, c.y, s, s };
}

inline JKRect MinimizeButtonBox(int surfaceW, int titleBarH) {
    const JKRect m = MaximizeButtonBox(surfaceW, titleBarH);
    const int s = ButtonSize(titleBarH);
    return JKRect{ m.x - kButtonGap - s, m.y, s, s };
}

inline bool BoxContains(const JKRect& r, int x, int y) {
    return x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h;
}

// 창 rect(로컬) → 클라 rect 계약: {kBorder, TitleHeight(), w-2*kBorder,
// h-kBorder-TitleHeight()}.
inline JKRect ClientRect(const JKRect& win) {
    JKRect c{ win.x + kBorder, win.y + TitleHeight(),
              win.w - kBorder * 2, win.h - kBorder - TitleHeight() };
    // JKWindow::OnRectChanged와 같은 하한 클램프(작은 창에서 음수 크기 금지).
    if (c.w < 0) c.w = 0;
    if (c.h < 0) c.h = 0;
    return c;
}

}  // namespace chrome
}  // namespace jk

#endif  // JK_CHROME_METRICS_H
