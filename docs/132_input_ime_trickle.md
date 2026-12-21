# 132. 한글 입력 지연 — ImGui trickle 입력 큐 잔여 및 클라 렌더 게이트 (2026-12-22)

> 사용자 보고: "한글입력시에 바로 글자 안나오고 한~참뒤에나 문장이 보이는 문제 있어요."
> (직전 세션에서 메모 최대화·시스템 대화상자 모달 수형을 배포한 폰 release_18 환경.)

## 1. 진원

- Android `SDLActivity.SDLInputConnection.updateText()`는 IME가 `setComposingText`를
  호출해 **조합 문자열이 바뀔 때마다** 이전 문자 제거용 `'\b'` 스캔코드 생성
  (`nativeGenerateScancodeForUnichar`, SDL_KEYDOWN+KEYUP)과 새 문자열 커밋
  (`nativeCommitText` → SDL_TEXTINPUT → Char)을 보낸다. 한글은 `ㅎ→하→한`처럼
  같은 자리의 조합 글자가 매 키마다 치환되므로 이 **키+문자 분리 배치**가 매번 발생한다.
- ImGui 1.92 `UpdateInputEvents(trickle=true)`는 키와 문자를 프레임 사이로
  분리 소비한다: 1프레임차 Backspace KeyDown만 처리하고 KeyUp+Text를 큐에 남김
  (trickle 규칙: 같은 키 중복 action break, non-char key 뒤 Text break).
- 클라 렌더 게이트(`JKClientApplication::Run`)는 이번 이터레이션에 새로 소비한
  이벤트·앱 dirty·폴백만으로 렌더를 결정한다. 입력 배치를 받은 프레임 1회 뒤
  **ImGui 입력 큐에 남은 후속 이벤트를 처리할 프레임이 없어** 마지막 조합
  문자(때로는 문장)가 다음 입력 이벤트나 앱의 5초 폴링 응답(메모의
  `list_windows` 등)이 올 때까지 화면에 나타나지 않았다.

## 2. 수형

- `JKImguiRebind.h` / `JKImguiHooks.cpp`: `RegisterPendingInput(PendingInputFn)` ·
  `HasPendingInput()` 레지스트리(qt 미등록 프로세스 = false).
- `imgui_impl_jkwindow.cpp`: `ImguiHasPendingInputImpl()`이 현재 ImGui 컨텍스트의
  `InputEventsQueue.Size > 0`을 반환(정적 registrar + `ImGui_ImplJKWindow_Init`
  이중 등록). trickle 자체는 유지한다 — 끄면 KeyDown/KeyUp이 같은 프레임에
  합쳐져 `IsKeyPressed(Backspace)`가 false가 되고 조합 치환용 백스페이스가
  소실된다.
- `JKClientApplication::Run`: `wantRender`가 false여도
  `jk::imgui_hooks::HasPendingInput()`이면 다음 프레임을 이어 렌더한다.
  큐가 빌 때까지 자동으로 프레임이 이어지므로 한글 조합 치환이 수 프레임
  (~수십 ms) 안에 화면에 반영된다.

## 3. 검증

- 셀프테스트 `rebind-3/4`(pending input 훅 등록·해제) 포함 **1,207 PASS 0 failure**.
- PC 격리 서버 + 메모 앱: 입력칸 포커스 후 동시 배치
  `Backspace KeyDown + KeyUp + Char("안")` → 기존 "A"가 지워지고 "안"이
  250ms 내 캡처에 표시(백스페이스 소실·중복 없음).
- 폰 release_19(아래 docs/127 §15) 설치 후 실기기 한글 입력 체감 확인 대상.
