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

#endif  // JK_IMGUI_REBIND_H
