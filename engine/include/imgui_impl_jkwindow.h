#ifndef IMGUI_IMPL_JKWINDOW_H
#define IMGUI_IMPL_JKWINDOW_H

// Dear ImGui backend for the jkwindow client pipeline (docs/23 §4).
// Fuses imgui_impl_sdl2 (events, ported to JKEvent) and imgui_impl_sdlrenderer2
// (SDL_RenderGeometry raster): a jkwindow client does not own a visible SDL
// window — the server does — so there is no SDL event pump to hook. Instead the
// app forwards every JKEvent it receives, and the draw output is rendered into
// the client's offscreen target texture before the shm readback.

#include <imgui.h>

struct SDL_Renderer;
namespace jk { struct JKEvent; }

// Call after ImGui::CreateContext(). The renderer must be the client's hidden
// accelerated renderer; draw output lands on whatever render target is bound
// when RenderDrawData runs (the client's offscreen target texture, scale 1:1).
bool ImGui_ImplJKWindow_Init(SDL_Renderer* renderer);
void ImGui_ImplJKWindow_Shutdown();

// Feed one JKEvent (any type; unhandled kinds are ignored). Call for EVERY
// event the app receives, before the next NewFrame consumes the input queue.
// Modifiers come from the event's `option` field (the server-relayed
// keysym.mod) — SDL_GetModState() in a client process is always empty because
// the visible window belongs to the server (docs/23 §4.1).
void ImGui_ImplJKWindow_ProcessJKEvent(const jk::JKEvent& ev);

// display size is the client surface design size, not the server desktop —
// the server applies the fit scale when compositing (docs/23 §5.2-5).
void ImGui_ImplJKWindow_NewFrame(float dt, int display_w, int display_h);

// Renders the current draw data onto the render target bound to `renderer`.
// Call between the scene replay and SDL_RenderReadPixels in the client commit
// path — i.e. from the JKClientApplication::RenderOverlay hook (docs/23 §5.2-4).
void ImGui_ImplJKWindow_RenderDrawData(ImDrawData* draw_data, SDL_Renderer* renderer);

// [2026-12-11, docs/128 부록] Android SW-renderer 리바인드 훅 — 창 서버가
// 서피스를 리사이즈하면 클라가 SDL_DestroyRenderer + 새 SW 렌더러 생성으로
// 재결합한다(JKClientApplication::ProcessOneEvent SizeChanged). ImGui 백엔드는
// **초기 렌더러와 그 렌더러가 만든 폰트 아틀라스 텍스처**를 들고 있으므로,
// 재결합 뒤에도 옛 텍스처로 그리려다 전 지오메트리가 실패 → 화면은 앱 클리어
// 색(회색)만 남는다("설정 최대화 = 회색" 사용자 실측). 이 훅은 백엔드
// 렌더러를 새 것으로 바꾸고 모든 ImTextureData를 재생성 예약으로 되돌린다.
//
// **레지스트리**: 약한 심볼은 Android SHARED+dlopen 순서에서 GOT=0으로
// 굳는 실측(2026-12-16)이 있어, imgui_impl_jkwindow.cpp가 정적 초기화로
// jk::imgui_hooks::Register에 자기 함수를 등록하고 jkclient는 레지스트리
// 함수만 부른다(JKImguiRebind.h 계약 — ImGui 무의존).
#include <JKImguiRebind.h>

#endif // IMGUI_IMPL_JKWINDOW_H