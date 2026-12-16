# 129. 폰 "설정 최대화 = 회색" 수형 — ImGui 렌더러 리바인드 (2026-12-11)

> 사용자 실측: "설정 띄우고 최대화하면 화면이 회색이 돼요." PC(1280x664 최대화)는
> 정상 재현 안 됨 → 폰(APK, DeX)에서 재현.

## 1. 재현 (폰, 실측)

- `adb shell input mouse -d 2 tap <설정 최대화 버튼>` → 즉시 전면 회색.
- `/shot` 캡처: 작업영역(1920x1024) 전체가 **단색 회색(#C8C8C8 계열)**,
  타이틀바 버튼만 남고 제목·본문 위젯 전부 사라짐.
- `srv.err`: `[jkdesk] client resize: renderer re-bound (1920x1024)` —
  클라이언트는 살아 있고 리사이즈도 받았다(크래시 아님, `libjkc.so` 3개 생존).

## 2. 진원

Android SW 표면 경로는 리사이즈 때 **SDL 렌더러를 파괴하고 새로 만든다**
(`JKClientApplication::ProcessOneEvent` SizeChanged — `SDL_SetWindowSize` 후
`SDL_DestroyRenderer` + `SDL_CreateSoftwareRenderer`). 그런데 ImGui 백엔드
(`imgui_impl_jkwindow`)는 `Init` 시점의 렌더러 포인터(`bd->Renderer`)와 그
렌더러가 만든 **폰트 아틀라스 SDL_Texture**를 그대로 들고 있다.

- 렌더러 파괴 = 그 렌더러로 만든 모든 SDL_Texture 파괴.
- ImGui의 **모든 지오메트리(배경 사각형 포함)가 폰트 아틀라스 텍스처를 샘플**한다
  → 죽은 텍스처로 `SDL_RenderGeometry` 실패 → 아무것도 안 그려짐.
- 프레임은 앱 클리어 색(`theme.appClearBg`)만 남는다 = 정확히 균일 회색.
- 장면(scene)으로 그리는 앱(지뢰찾기 등)은 대상 텍스처를 재생성하므로 정상 —
  **ImGui 오버레이 앱(설정·갤러리 등)만** 이 수형을 맞는다.

## 3. 수형

- 새 헤더 `include/JKImguiRebind.h` — **약한 심볼** 훅:
  `extern "C" void JKImguiRebindRenderer(SDL_Renderer*) __attribute__((weak));`
  jkclient는 ImGui를 링크하지 않으므로(비 ImGui 모듈 다수) 약한 심볼이 필요하다.
- `imgui_impl_jkwindow.cpp`가 강한 정의: 새 렌더러로 `bd->Renderer`를 갈고,
  `ImGui::GetPlatformIO().Textures`의 모든 `ImTextureData`를
  `TexID=Invalid` + `Status=WantCreate`로 되돌린다. 픽셀 원본은 ImGui(1.92)가
  소유하므로 다음 `RenderDrawData`의 `UpdateTexture`가 새 렌더러에 다시 만든다.
- `JKClientApplication`의 Android 리사이즈가 새 렌더러 생성 **직후**
  `if (JKImguiRebindRenderer) JKImguiRebindRenderer(hiddenRenderer_);` 호출.
  비 ImGui 모듈에서는 심볼 null = 무동작(링크 오류 0).

## 4. 검증

- 데스크톱: `jkdesktop` + `jkapp_settings` 빌드 성공(약한 심볼 해소 확인),
  셀프테스트 **1,179 PASS** RC=0.
- 폰: **APK 재빌드 필요**(이 세션은 메모리 압박으로 APK 빌드 보류 — docs/127 §5
  와 같은 게이트). 재빌드 후 재현 절차로 회색이 사라지는지 확인한다.

## 5. 재현 명령 (기록)

```bash
# 폰 DeX(디스플레이 2) 최대화 버튼: 창 우상단 (x+w-34, y+12)
adb shell "input mouse -d 2 tap 1436 286"
# 캡처: Termux curl로 APK in-process /shot → run-as로 pull
ssh -p 8022 termux 'curl -s -X POST http://127.0.0.1:8091/shot'
```

## 6. 폰 재검증에서 드러난 2차 원인 — 약한 심볼 GOT=0 (2026-12-16)

수형(§3)을 넣고 폰에서 재현하니 **여전히 회색**이었다. APK 라이브러리 심볼
검사(`llvm-nm -D`)로 원인 확인:

- `libimgui.so`의 `JKImguiRebindRenderer` 정의가 **W(weak)** — 헤더의
  `__attribute__((weak))` 선언이 정의에도 전염됐다.
- Android APK는 `jkclient`와 `imgui`가 **SHARED**다. 클라 프로세스(libjkc.so)는
  `libjkclient.so`를 먼저 적재하고, `libimgui.so`는 앱 모듈 dlopen 때 함께
  적재된다 — 그 시점에 libjkclient의 약한 참조 GOT는 이미 0으로 굳어
  훅이 `if (JKImguiRebindRenderer)`에서 스킵됐다.

**수형 = 레지스트리**: `jkcore`가 `jk::imgui_hooks::{Register,RebindRenderer,
ApplyDisplayScale}` 저장소(원자 함수 포인터)를 소유한다(`src/JKImguiHooks.cpp`).
ImGui 백엔드는 정적 초기화로 자기 구현을 등록하고, `JKClientApplication`은
레지스트리 함수만 부른다. `imgui` 타깃이 `jkcore`를 링크한다(데스크톱·APK
CMake 모두). 셀프테스트 `rebind-1/2`(등록 전달·해제 후 무동작).

**폰 실측(2026-12-16, 디버그 APK)**:
- 설정 창 최대화 → 본문(테마~권한 표) 정상 표시, 회색 해소 확인(`/shot` 캡처).
- 화면 배율 라이브: settings.json의 `text.font_scale` 1.5→1.0을 외부에서
  변경 → 재시작 없이 폰에서 UI 축소 반영(500ms mtime 폴링+레지스트리 훅).
- 데스크톱 셀프테스트 1,190 PASS.
