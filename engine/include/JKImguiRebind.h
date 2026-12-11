// include/JKImguiRebind.h — ImGui 렌더러 리바인드 약한 훅 (2026-12-11).
//
// jkclient는 ImGui를 링크하지 않는다(비 ImGui 앱 모듈이 다수) — 그래서 훅은
// **약한 심볼**이다. 호출부(JKClientApplication의 Android 리사이즈)는
// `if (JKImguiRebindRenderer) …`로 부르고, ImGui를 링크한 앱 모듈만
// imgui_impl_jkwindow.cpp의 강한 정의로 해소한다. 그 밖에서는 null = 무동작.
//
// 계약: SDL 렌더러가 파괴/재생성된 직후 호출한다(이전 렌더러가 만든 ImGui
// 텍스처 전부 무효). ImGui 컨텍스트가 없으면 함수 본체가 그냥 돌아온다.
#ifndef JK_IMGUI_REBIND_H
#define JK_IMGUI_REBIND_H

struct SDL_Renderer;

extern "C" void JKImguiRebindRenderer(SDL_Renderer* renderer)
    __attribute__((weak));

// [2026-12-12 라이브 배율] 설정 text.font_scale 변경(500ms settings.json 폴링)
// 시 클라 루프가 부른다. ImGui 앱만 강한 정의(imgui_impl_jkwindow.cpp):
// 아틀라스는 등록 시 배율(16×s)로 구웠으므로 FontGlobalScale = s/등록배율,
// 스타일 지오메트리는 SyncImGuiScale 델타. ImGui 컨텍스트/백엔드가 없으면
// 무동작(null 또는 본체 early-return) — 재시작 없이 즉시 반영.
extern "C" void JKImguiApplyDisplayScale(float scale)
    __attribute__((weak));

#endif  // JK_IMGUI_REBIND_H
