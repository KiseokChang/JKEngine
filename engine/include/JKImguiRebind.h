// include/JKImguiRebind.h — ImGui 렌더러 리바인드/화면 배율 훅 레지스트리
// (2026-12-16).
//
// 왜 약한 심볼이 아니라 레지스트리인가: Android APK는 jkclient가 SHARED
// 라이브러리(libjkclient.so)이고 ImGui는 앱 모듈 dlopen 시점에야 libimgui.so로
// 적재된다. jkclient의 약한 심볼 참조는 libimgui가 없을 때 GOT=0으로 굳어
// libimgui가 나중에 적재돼도 훅이 불리지 않았다(실측: 설정 최대화 회색이
// 수정 후에도 지속, nm에서 libimgui의 정의가 W).
//
// 수형: jkcore가 단일 저장소(함수 로컬 static)를 소유하고, ImGui 백엔드
// (imgui_impl_jkwindow.cpp)가 정적 초기화로 자기 함수를 등록한다. jkclient는
// 레지스트리 함수만 부른다 — 적재 순서·링크 모델(Win 정적/DLL, Android SHARED,
// Linux) 무관. ImGui 앱이 아닌 프로세스는 미등록 = 무동작.
//
// 계약:
//   RebindRenderer(r): SDL 렌더러가 파괴·재생성된 직후 호출(이전 렌더러가 만든
//     ImGui 텍스처 전부 무효). 백엔드 렌더러를 갈고 아틀라스 재생성 예약.
//   ApplyDisplayScale(s): 화면 배율 라이브 변경 — FontGlobalScale 비율+스타일
//     지오메트리 델타.
#ifndef JK_IMGUI_REBIND_H
#define JK_IMGUI_REBIND_H

#include <vector>

struct SDL_Renderer;

namespace jk {
namespace imgui_hooks {

using RebindFn = void (*)(SDL_Renderer* renderer);
using ScaleFn = void (*)(float scale);
// [2026-12-22] ImGui 입력 이벤트 큐 잔여 조회 — IME 조합 갱신이 백스페이스+
// 문자로 분리돼 trickle 처리될 때 클라 렌더 게이트가 후속 프레임을 이어
// 그리도록 판정에 쓴다(미등록 프로세스 = false).
using PendingInputFn = bool (*)();

// ImGui 백엔드가 적재 시 1회 등록(등록 없음 = 무동작). nullptr 허용(해제).
void Register(RebindFn rebind, ScaleFn scale);

void RebindRenderer(SDL_Renderer* renderer);
void ApplyDisplayScale(float scale);

void RegisterPendingInput(PendingInputFn fn);
bool HasPendingInput();

// [2026-12-16 3순위] 폰트 재등록 레지스트리 — 라이브 배율 변경 시 ImGui 1.92
// ClearFonts() 후 앱이 등록한 폰트를 새 px로 다시 굽기 위해 원래(스케일 전)
// px와 커스텀 범위 포인터를 기록한다. JKImGuiFont의 등록 함수가 자동 호출.
struct ImGuiFontSpec {
    float basePx = 16.0f;
    const void* ranges = nullptr;  // 커스텀 범위(정적 배열 포인터) 또는 nullptr
    bool custom = false;
};
void RegisterImGuiFont(float basePx, const void* ranges, bool custom);
const std::vector<ImGuiFontSpec>& ImGuiFontSpecs();
void ClearImGuiFontSpecs();  // 테스트 전용

}  // namespace imgui_hooks
}  // namespace jk

#endif  // JK_IMGUI_REBIND_H
