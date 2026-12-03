# SDL 기반 UI 플랫폼을 Android(APK) 위에 얹는 접근 — 가능성·선례·Tizen 관계 리서치

일시: 2026-11-02 / 대면 질문: 삼성전자 Tizen 플랫폼 개발자 (Tizen류 자체 UI/App 플랫폼을 SDL 한 앱 안에 (자체 WM/앱 프레임워크/위젯) 담아 APK로 올리는 것 — JKEngine 방식 — 이 얼마나 가능하고 유용한가)

## ① 질문 요약

- JKEngine이 하고 있는 방식(SDL 하나의 앱 안에 데스크톱 셸·창관리·앱 프레임워크·위젯·앱 스크립트 패키지를 통째로 담아 APK로 배포, DeX 풀스크린, WebView/GeckoView 내장 브라우저, Termux:API+whisper-cli 구두 조작)은 **Android 생태계에서 잘 닦인 정식 경로가 하나도 없는 "신규"는 아니다** — SDL 앱으로 Android APK를 만드는 것은 공식 1급 지원 경로고, 자체 UI 플랫폼을 앱 안에 가두는 것(셸인셉션)도 Termux:X11+XFCE 등으로 오래 실증됐다. 다만 **"SDL 위에 자체 데스크톱 플랫폼+자체 앱 생태계"를 만든 상용 사례는 찾지 못했다** — 이 부분은 실질 신규 영역.
- 반대 방향(Tizen이 Android 앱을 구동)은 **Tizen ACL(OpenMobile)이 실제 제품(Galaxy Z1/Z2/Z3, 2015-2017)으로 존재했던 검증된 선례**. 같은 방향(자체 플랫폼 코드베이스 하나로 Tizen+Android 양쪽)에선 **SDL2가 한때 공식 Tizen 포트를 가졌으나 Tizen 10.0에서 deprecated로 공식 폐곡** — SDL 코드베이스 단일 유지는 가능하되 Tizen 측은 공식 지원이 끝난 상태.
- 종합 판정: **기술적 가능성 높음(공식 경로 위에 서고, 선행 실증 다수), 유용성은 Samsung 내부 도구/키오스크/사이니지에서 실질적, 리스크는 ①DeX 정책·호환 계약 변동 ②음성 자동화 정책(Play 정책은 사이드로드엔 무관) ③Android 17부터의 강제 리사이즈/적응형 앱 조마다.** (§⑧)

## ② SDL-Android 공식 상태

### SDL3 공식 지원 (1급 경로)

- SDL 공식 문서(README-android)가 Android를 정식 빌드 타깃으로 취급: 요구사항 **Android SDK 36+, NDK r28c+, 지원 최소 API 21(Android 5.0)**. Java 셔임이 JNI로 SDL 라이브러리와 통신하고, Activity Java 클래스는 SDL 저장소 `android-project/app/src/main/java/org/libsdl/app/SDLActivity.java`, 네이티브 dispatch는 SDL 소스 `src/core/android/SDL_android.c`에 둔다. — https://github.com/libsdl-org/SDL/blob/main/docs/README-android.md
- 공식 문서 명시: `"Be very careful changing this, as the SDL library relies on this implementation. You should instead subclass this for your application."` — 즉 **SDLActivity 직접 수정 금지·서브클래싱 권장**이 정식 계약. JKEngine의 "커스텀 Activity" 접근은 공식 권장 경로 그 자체.
- 배포 형태도 표준: `build-scripts/create-android-project.py`, **SDL3 Android Archive(.aar)+prefab** 경로(`find_package(SDL3 REQUIRED CONFIG)`), `assets://` 전용 경로 접두(SDL 3.6.0+부터 `SDL_GetBasePath()`가 `assets://` 반환). — 같은 문서
- 액티비티 라이프사이클은 이벤트로 통합: `SDL_EVENT_WILL_ENTER_BACKGROUND`(렌더 콜 금지)/`DID_ENTER_FOREGROUND`(루프 재시작+`SDL_EVENT_RENDER_DEVICE_RESET` 주의) 등을 이벤트 필터에서 처리해야 하며 "OS may not give you any processing time after the events are delivered" 주의. `SDL_HINT_ANDROID_BLOCK_ON_PAUSE`(기본 on, pause 시 루프 블록), `SDL_HINT_ANDROID_ALLOW_RECREATE_ACTIVITY`(Activity 재생성 시 정적 데이터 보존) 힌트 존재. 백 버튼은 `SDLK_AC_BACK` 키 이벤트. — 같은 문서
- Android 15부터 `"SDL windows cover the entire screen, extending under notches and system bars"` + `SDL_GetWindowSafeArea()` 제공 — 풀스크린(DeX 풀스크린 포함) 쪽을 SDL이 직접 다룬다는 의미. — 같은 문서

### 알려진 한계 (input/keyboard/오디오)

- 오디오 지연이 SDL-Android에서 **반복 결함 영역**: AAudio 드라이버가 `AAUDIO_PERFORMANCE_MODE_LOW_LATENCY` 미설정으로 심한 지연 → SDL 2.30/3.2.0에서 fix되되 일부 기기 "flat audio" 문제로 `SDL_HINT_ANDROID_LOW_LATENCY_AUDIO` 힌트로 게이트(기본 off인듯 — 사용자가 켜야 함) (issue #8888, #8904). SDL3에서도 Android 15에서 최대 ~500ms 지연 보고(#12012, open — 유지보수가 Android 8/14/16에서는 재현 불가). — https://github.com/libsdl-org/SDL/issues/8888 , https://github.com/libsdl-org/SDL/issues/12012
- Android 오디오 본체: Google은 **OpenSL ES를 신규 설계에서 폐기 예정(deprecated)**, AAudio 권고; 저지연 체크리스트(저지연 performance mode+MMAP exclusive+48kHz native rate — 44.1kHz 강제 리샘플 시 ~23ms→~160ms 급증)+CDD round-trip ≤20ms 요구. SDL 위 앱(특히 구두 파이프라인)은 이 힌트 세트를 반드시 실측해야. — https://developer.android.com/ndk/guides/audio/audio-latency , https://developer.android.com/games/sdk/oboe/low-latency-audio
- 그 외 SDL 공식 문서의 한계 기재: 조이스틱 버튼 수 36개 하드코딩, `eglSwapBuffers` 후 ancillary buffer 내용 미정의(더티렉트 렌더 글리치 발판), 압축 애셔트 Input Stream 폴백 느림, 네이티브 스레드에서 `FindClass` 실패(클래스로더 달라짐 — JNI 스레드는 SDL 스레드로 또는 `Android_JNI_SetupThread()`). — https://github.com/libsdl-org/SDL/blob/main/docs/README-android.md
- **평가(SDL3 vs SDL2 성숙도)**: SDL3 Android는 1급 지원(문서·.aar·API 36 대응·safe area)으로 SDL2 대비 명확히 정돈됨. SDL2는 여전히 방대한 실전 기판(수많은 게임 포트)이 있으나 신규 정식 경로는 SDL3. JKEngine 현재 SDL 버전 기준(원장 별도) — SDL3 마이그레이션이 장기적으로 DeX/adaptive 대응에 유리. (추론 포함)

## ③ DeX 적합성·제약

### 앱이 DeX에서 잘 돌기 위한 공식 계약 (삼성 1차 문서)

- DeX는 **"an extension of Android N's Multi-Window mode"** — 소유 API 요구 없음, Android 모범사례를 따르면 기본 동작. — https://developer.samsung.com/samsung-dex/how-it-works.html
- 개봉 화면 크기/밀도 변화(앱이 받는 configChange): Phone Mode WQHD·640dpi(typo 주의 — 원문 표기 xxhdpi)·Portrait → DeX Mode **160dpi(mdpi)·Landscape·xLarge**, 해상도 FHD(1920x1080)/HD+(1600x900)/WQHD(2560x1440) 모두 16:9. — 같은 문서 (SEP 표 원문)
- DeX 창 유형 3종: ①Resizable(멀티윈도 준수 → Free-Form Multi-Window) ②**Fixed-size(멀티윈도 불준수 → 모바일 고정 크기·리사이즈 불가)** ③미지원(위젯 전용·Car Mode 류·**"touch required and blocking mouse input" 앱**). SDL 풀스크린 앱이 자체 WM을 내부에 가진 구조는 ①/② 사이에서 DeX가 리사이즈 이벤트를 때리고 SDL 측이 받아서 내부 레이아웃에 반영하는 식 — 내부 창관리는 DeX가 몰라도 됨(DeX 입장에선 창 1개). — 같은 문서
- **Resizable Window 요건(공식 FAQ)**: targetSdk 24+, `android:resizeableActivity="true"`, 멀티밀도(xxxhdpi 640dpi+mdpi 160dpi) 대응, 마우스/트랙패드 지원(touchscreen required 선언 금지). 요건 미달이면 Fixed-size Window로 떨어짐. — https://developer.samsung.com/samsung-dex/faq.html
- 리사이즈 때 **액티비티가 destroy/recreate 되는 기본 동작** → `configChanges="orientation|screenSize|smallestScreenSize|keyboardHidden"`+`onConfigurationChanged()`로 방어. — https://developer.samsung.com/sdp/blog/en/2017/04/27/samsung-dex-resizable-window
- 최적화 가이드: configChanges 항목(density·screenSize·uiMode 등) 8종, DeX 진입 감지(`SEM_DESKTOP_MODE_ENABLED` reflection), 모바↔DeX 전환 프로세스 kill 회피 메타데이터(`com.samsung.android.keepalive.density` / DeX 3.0+ `com.samsung.android.multidisplay.keep_process_alive`). — https://developer.samsung.com/samsung-dex/modify-optimizing.html
- Android 본체 측 멀티윈도 계약: multi-resume(포그라운드 다중 재개, `onTopResumedActivityChanged()`), launch attributes(minWidth/Height 등). — https://developer.android.com/guide/topics/large-screens/multi-window-mode-and-multi-resume

### DeX 운용 형태 현황 (2026-11 기준)

- **DeX for PC 공식 종료**: "DeX for PC is no longer supported on Galaxy devices running One UI 7 or later"(One UI 6은 동작하나 지원 종료). 대체 권고=Link to Windows(기능 일부 축소). macOS용 DeX는 2022-01 종료. **Wireless DeX(TV/모니터 Miracast)는 영향 없이 계속 지원**. — https://www.samsung.com/us/support/answer/ANS10001955/ , https://www.samsung.com/in/support/apps-services/changes-to-the-way-you-connect-samsung-galaxy-mobile-devices-to-pcs/
- HDMI/DeX Station·Pad·무선 DeX·(신규) **Android 16 QPR1+ "connected displays"** 까지 포함해 외부 디스플레이 경로는 늘어나는 추세(Google-Samsung 협력 명시: "Google and Samsung collaborated on enhancements for DeX"). — https://android-developers.googleblog.com/2025/06/developer-preview-enhanced-android-desktop-experiences-connected-displays.html

### "DeX 안에서 자체 데스크톱 경험을 만드는 것" 지원 여부

- **금지 문서 없음(추론)**: DeX 문서상 제약은 "앱 창 하나가 창유형 중 무엇을 얻는가"에 관한 것뿐이고, 앱이 자기 창 안에 자체 WM/태스크바/앱 그리드를 그리는 것에 대한 삼성 정책 문서를 찾지 못했다. 오히려 Linux-on-DeX(§④)와 Termux:X11(§④)이 시스템 차원의 자체 데스크톱을 DeX 위에 올린 공식·반공식 선례. 리스크는 기술이 아니라 **삼성이 언제든 DeX 구현(SEP)을 바꿀 수 있다는 점**(실제로 DeX for PC 제품 라인을 통째로 종료한 이력 있음 — §③ 위).

## ④ 선행 사례 ("Android 위에서 다른 OS 데스크톱")

### Linux on DeX (삼성 공식 — 2019 종료)

- 삼성이 Note9/Tab S5e 등에서 **Ubuntu 16.04 이미지 전체를 DeX 모드로 구동**하는 공식 기능을 제공했다. 공식 종료 공지: "End of Service for Linux on DeX (September 16, 2019)" (developer.samsung.com 게시) + 커뮤니티 공지(Samsung customer care: "final update in its September firmware update … There will not be an additional OS update or continued service."). **의미: 삼성은 "DeX 위에서 Linux 데스크톱을 공식으로 돌린" 전례를 직접 가지고 있다는 것 — 아키텍처 타당성 자체는 삼성 스스로 검증했으나 기능 수명이 짧았다는 이중 교훈.** 종료 사유로 공개된 것은 "maximum quality" 뿐(실측 저채택 추정 — 주석). — developer.samsung.com 게시(링크 이동 확인 어려움 — lead 표기)+ https://www.reddit.com/r/Samsung_deX 사이트 공지 인용으로 2차로 확인; 삼성 공지 원문 PDF 확보 시 정식 인용 권장
- **이것이 JKEngine 방식과의 핵심 차이**: Linux on DeX는 별도 앱이 시스템 전체(별도 OS)를 띄웠고, JKEngine 방식은 **평범한 SDL APK 창 안에서** 플랫폼을 구현하므로 삼성 기능 제거에 훨씬 튼튼(앱 자체는 계속 살아있음). (추론)

### Android 본체 데스크톱 모드 계보

- **Android 10**: "Force desktop mode" 개발자 옵션(외부 디스플레이+시스템 데코레이션+IME 지원 — 테스트 목적 공식 문서) — https://source.android.com/docs/core/display/multi_display/testing-dev-environment , https://source.android.com/docs/core/display/multi_display/faq
- **Android 16**: 데스크톱 windowing 공식 출하(태스크바+자유폼 창+캡션 바, 최소 창 크기 **386x352dp**, 태블릿/폴더블 다중 창 안정화). — https://developer.android.com/develop/adaptive-apps/guides/support-desktop-windowing
- **Android 16 QPR1 Beta 2→QPR3 GA(2026-03)**: **connected displays**(폰→DisplayPort 외부 모니터에 독립 데스크톱 세션; 태블릿은 양면 확장 세션+공유 커서) — Pixel 8/9/10+Samsung(S26·Fold7·Tab S11) 지원 대상 보고. — https://android-developers.googleblog.com/2025/06/developer-preview-enhanced-android-desktop-experiences-connected-displays.html , https://developer.android.com/blog/posts/android-devices-extend-seamlessly-to-connected-displays (lead — 미세 인용 검증만 하지 않음)
- **Android 17 (2026-06 GA)**: **targetSdk 37 앱은 대형화면(sw≥600dp)에서 orientation/resize 제약 옵트아웃 불가**(게임 예외 — 사실상 데스크톱 모드 강제 준비) + desktop interactive PiP(`USE_PINNED_WINDOWING_LAYER`) + **"Googlebook" — ChromeOS 다음세대를 Android 스택으로** 발표. — https://developer.android.com/about/versions/17/release-notes , https://developer.android.com/blog/posts/android-17-is-here
  - **JKEngine 함의(추론)**: 플랫폼 방향이 "Android=데스크톱 창 모델"로 수렴 중 → SDL 자체 플랫폼이 이 위에 서면 DeX와 AOSP 데스크톱 양쪽에 동일 아키텍처로 대응 가능; 단 targetSdk 37+에서 고정 가로세로 잠금 자체가 불가해짐(내부 WM이 이를 "기능"으로 흡수하는 데 유리).

### Termux:X11 — DeX 위 자체 데스크톱의 반공식 표준

- Termux:X11(공식 README): Android 8+, X 서버 앱+Termux 패키지(`pkg i x11-repo && pkg i termux-x11-nightly`); `-xstartup "dbus-launch … xfce4-session"`로 XFCE 구동, **`-tag` 옵션으로 다중 X 디스플레이를 별도 Android 창으로**(`termux-x11 :1 -tag main …`,`:2 -tag second …`), sharedUid APK 변형으로 배경 앱 스로틀 회피. — https://github.com/termux/termux-x11/blob/master/README.md
- DeX+proot 계열 실사례: **dextop.app**(Turnkey Linux workstation, Termux:X11+proot+VirGL, "specifically optimized for Samsung DeX"), proot Debian XFCE on DeX 커뮤니티 튜토리얼(phantom process killer 끄기: `settings put global settings_enable_monitor_phantom_procs false`). — https://dextop.app/ , https://github.com/termux/termux-packages/issues/14039 , https://blog.ctms.me/posts/2024-07-07-android-desktop-mode-with-linux/
- **의미**: "Android 안에 자체 데스크톱을 담은 앱"은 이미 활발한 사용자 생태계가 존재 — JKEngine이 다르게 가는 점은 **X11 프로토콜 계층 없이 SDL(=네이티브 2D/3D)에서 직접 WM·위젯·앱을 구현**하는 것(부팅 오버헤드·의존성 크게 절약 가능, 브라우저만 WebView/GeckoView로 위탁). (추론)

## ⑤ 음성 제어 경로

### Android SpeechRecognizer (공식 온디바이스 STT)

- `SpeechRecognizer.createOnDeviceSpeechRecognizer()`(온디바이스 인식기)+`isOnDeviceRecognitionAvailable()`; API 33+ `checkRecognitionSupport()`로 언어(ko-KR) installed/pending/online 판정, `RecognitionSupport.getInstalledOnDeviceLanguages()` 등; 미설치 시 `triggerModelDownload()`로 모델 다운로드(오프라인 사용 선행). 오류코드 `ERROR_LANGUAGE_NOT_SUPPORTED(12)`/`ERROR_LANGUAGE_UNAVAILABLE(13)`. — https://developer.android.com/reference/android/speech/SpeechRecognizer , https://developer.android.com/reference/android/speech/RecognitionSupport
- `RecognizerIntent.EXTRA_PREFER_OFFLINE`+`EXTRA_LANGUAGE="ko-KR"`로 오프라인 선호 요청. **한국어 오프라인 가용성은 기기의 RecognitionService 구현(Google 온디바이스 인식기 vs Samsung/SKT 제공)에 달려 있어 기기별 실측 필수** (API 계약은 위와 같음 — 개별 기기 지원 목록은 별도 공개 문서에서 확인 못함 — lead). — https://developer.android.com/reference/kotlin/android/speech/RecognizerIntent
- **자체 RecognitionService 구현도 공식 경로**: `android.speech.RecognitionService` 서비스 인터페이스(`onStartListening` 등) — whisper-cli 등 로컬 엔진을 시스템 인식기로 위임할 수 있는 계약이 존재(구현 난이도 별도). — https://developer.android.com/reference/android/speech/RecognitionService
- **JKEngine 현재 방식(Termux:API+whisper-cli)과 비교**: 공식 STT 경로는 무입력 앱 권한(`RECORD_AUDIO`)만으로 시스템 인식기 위임이 가능해 가볍지만, 모델·후처리·오프라인 한글 보장은 기기 의존. whisper-cli 직결은 모델(tiny-ko)이 내장되어 한글을 제어 가능 — 내부 도구용으로는 명시적 장점. (추론 — 근거는 양쪽 API 문서)

### 마이크 FGS 제약 (Android 14+, API 34)

- FGS 타입 필수화: `foregroundServiceType="microphone"`+`FOREGROUND_SERVICE_MICROPHONE` 권한+`startForeground` 상수 3종 세트, `RECORD_AUDIO` 사전 승인 요구. — https://developer.android.com/about/versions/14/changes/fgs-types-required , https://developer.android.com/develop/background-work/services/fgs/service-types
- **핵심 제약: `RECORD_AUDIO`는 while-in-use 권한 → 백그라운드에서 mic FGS start 불가**(`ForegroundServiceStartNotAllowedException`). 면제 경로: 위젯/알림 상호작용, 다른 보이는 앱의 PendingIntent, device owner, **VoiceInteractionService 제공자** 등. 즉 **"홀드 릴레이가 앱이 죽어 있는 동안 마이크 FGS를 백그라운드에서 끄는" 설계는 기본 불가 — 항상 사용자 접촉(위젯·알림·보이는 앱) 계기를 거쳐야 함.** — https://developer.android.com/develop/background-work/services/fgs/restrictions-bg-start (JKEngine 현재 "마이크 FGS+창 홀드 릴레이" 구조와 정합 — 계약 준수 관점 원장행으로 기록 권장)

### Bixby SDK

- 표면적 공개(`developer.samsung.com/bixby`·Bixby Developer Studio 무료)지만 **Marketplace 제출은 mobile/watch/fridge·US/Korea 한정**이며 캡슐 심사는 Samsung 팀 통과 필수. 내부 도구용으로는 제시스템 제약이 남음(기기 타깃·심사 지리 제한). — https://developer.samsung.com/bixby , https://bixbydevelopers.com/dev/docs/dev-guide/developers/deploying.can-submission

### AccessibilityService 입력 주입 vs Play 정책

- Play 정책(2025-10-30 개정 포함): Accessibility API로 다른 앱 UI를 조작하는 것은 **"autonomously initiates, plans, and executes actions" 사용 명시적 금지**+변칙 UI조작·보안 우회 불가; 접근성 도구(`isAccessibilityTool`) 외에는 심사·규정 준수 필수. **그러나 사이드로드(Play 심사 밖) 분포에는 이 정책이 적용 안 됨 — Samsung 내부 배포(자체스토어·adb)에서는 AccessibilityService 기반 자동화가 정책 게이트 없이 가능**(다만 Android 플랫폼 자체의 제약은 그대로). — https://support.google.com/googleplay/android-developer/answer/16550159 , https://support.google.com/googleplay/android-developer/answer/16324062 (주석: "가능하다=정책 리스크 없다"가 아님 — 사내 앱이 Play에 출시될 계획이 있는지 여부로 판단 달라짐 — 추론)

### Termux:API (현재 JKEngine 구두 파이프라인 계기)

- `termux-microphone-record`(aac/amr/opus/에 인코더·bitrate·한계시간 옵션)+`RECORD_AUDIO` 런타임 검사(Termux:API 소스에서 "MicRecorder"가 `checkAndRequestPermissions(RECORD_AUDIO)` 명시) — 현재 JKEngine이 쓰는 그 경로의 1차 소스. — https://github.com/termux/termux-api-package/blob/master/scripts/termux-microphone-record.in , https://github.com/termux/termux-api/blob/master/app/src/main/java/com/termux/api/TermuxApiReceiver.java

## ⑥ Tizen 상호(양방향) 관계

### Tizen → SDL (같은 코드베이스가 Tizen 네이티브로도 돌 수 있는가)

- **Tizen 자체에 SDL 프레임워크 API가 존재했었다**: Tizen 공식 API 문서에 "Platform SDL(Open Source SDL FRAMEWORK)" 항목 존재 — **SDL2-2.0.14 기반**, `SDL_render.h`·`SDL_joystick.h`·`SDL_filesystem.h` 등 다수 헤더 제외(플랫폼별 부분집합), **Tizen 10.0에서 `Deprecated`** 명시. — https://docs.tizen.org/application/native/api/common/10.0/group__OPENSRC__SDL__FRAMEWORK.html (링크 현재 samsungtizenos.com으로 301 리다이렉트 — 2026-11 기준 삼성 Tizen 문서 이동 중; 원문 인용은 리다이렉트 전 스냅샷)
- SDL 저장소 측에서도 Tizen 자취 소거 진행 중: **SDL3에서 Tizen 전용 Vulkan 호환 typedef 제거**(Ryan C. Gordon 커밋 `46b69af`, 이슈 #9678 — "existed for compatibility with Tizen, who had built their own Vulkan interface into SDL2"). — https://github.com/RetroGamer02/SDL/commit/46b69af5a3459705853ae078393117928b7ac748 , https://discourse.libsdl.org/t/sdl-sdl-vulkan-h-remove-tizen-compatibility-typedefs/50878
- **판정**: SDL 코드베이스로 Tizen+Android 양쪽 타깃은 **역사적으로 실재했으나 현재는 양쪽 모두 "공식 활성"이 아님**(Tizen 측 deprecated·SDL3 측 자취 소거). 같은 UI 플랫폼 코드를 Tizen TV/wearable에 네이티브로 두려면 SDL 포트를 자체 유지하거나 EFL 쪽 재고가 필요. (추론+원문 혼합)

### EFL (Tizen 표준 UI 툴킷) → Android 복수 방향

- EFL의 Android NDK 컴파일 시도의 1차 증거: Enlightenment 저장소 커밋 **"ecore: Let's compile ecore with android ndk"**(Nicolas Aguirre, 2012-08-27, r75743 — `configure.ac`+`Ecore.h`+`ecore_con_local.c`의 `__ANDROID__` 지원). — https://git.enlightenment.org/enlightenment/efl/commit/c20db5be17a66f28c5c91b482ce6eccc131515f2
- 그러나 **EFL 공식 README의 지원 플랫폼 목록(Linux·MSYS2/Windows·macOS·FreeBSD·NetBSD)에 Android는 없음** — 2012 시도 이후 공식 지원 상태에 도달하지 못함. — https://github.com/enlightenment/efl (README)
- 배경: EFL은 임베디드/모바일 지향(SSE·NEON 최적화·X11/GLES/SDL/DirectFB 백엔드)이고 2011 시점 Samsung 채택+Canonical 등 실측 기사 존재 — 이론상 Android 이식이 자연스러운 툴킷이었으나 Android의 Java 런타임 결합 GUI 스택이 장벽(2016 Swift 메일링 참조 — 툴킷 대안으로 EFL 언급). — https://lwn.net/Articles/453699/
- **판정**: "EFL을 Android에 이식해 Tizen 공유"는 **공식 좌표(존재하지 않음)** — SDL 노선이 이 방향에서 더 현실적 선택. (추론)

### Tizen ACL (역방향 선례 — Android 앱을 Tizen에서 구동)

- **1차 소스(TDX/SDC 발표, tizen.org 호재)**: "How to Run Your Existing Android APK on the Tizen Platform"(OpenMobile Chandra Bajpai·Matt O'Keefe, TDC 2015) — ACL은 "Android run-time layer"로 비-Android OS 위에서 무수정 Android 앱 구동, **"Supporting Samsung Z1 in India since launch in January 2015"+60만 사용자**, TPK+~45MB,<64MB RAM, Tizen 2.3/2.4·Android Gingerbread/KitKat, OpenGL ES·telephony·sensor 정식 지원, CTS 호환 ~98-100% 근접 보고. — https://www.tizen.org/sites/default/files/event/z2_tdc15_how_to_run_your_existing_android_apk_on_the_tizen_platform.pdf
- 초창 1차 소스: "Bringing Android Apps to Tizen"(Mike Paquette, OpenMobile, TDC 2013 슬라이드 — Dalvik VM을 Tizen 네이티브 프레임워크에 링크하는 아키텍처). — https://cdn.download.tizen.org/misc/media/conference2013/slides/TDC2013-Bringing_Android_Apps_to_Tizen.pdf
- 뉴스로 알려진 출시 맥락: Samsung Z1(Tizen, 2015-01 인도)에 OpenMobile ACL 탑재 보도(공식 Samsung 지지 여부는 명시 안 됨 — 2차). — https://www.androidauthority.com/tizen-android-apps-acl-580069/
- **의미(중요)**: **"자체 플랫폼 안에 타 플랫폼 앱 호환 계층을 담는다"는 발상은 삼성/이 업계에서 이미 실행된 적 있다**(역방향 — Android 앱을 Tizen에). JKEngine의 "Tizen류 플랫폼을 Android에"는 그 거울상. ACL이 실증한 교훈: 호환 계층은 **앱 생태계 크기가 없으면 의미가 희석** — SDL 플랫폼 쪽 앱은 스크립트 패키지(가벼움)+WebView로 웹 생태계를 흡수하는 식이 실용적 대응. (추론)

## ⑦ 활용 방안·시나리오 (Samsung 내부 관점 — 명시적 추상 제안)

**아래는 추천 시나리오이며 사실 주장이 아님.**

1. **단일 UI 코드베이스 → Tizen 사이니지/TV/키오스크 + Android 폰/DeX 양쪽**: SDL(zlib)로 작성한 UI 플랫폼이 사양상 크로스플랫폼이라 Tizen(deprecated 포트라도 자체 빌드 가능)+Android가 동시 타깃이 되는 구조. 사이니지·키오스크·필디드 도구는 "앱 단독+내장 UI 프레임워크" 모델과 잘 맞음(스토어 심사 면역 — 사이드로드). SDL zlib: 사용 목적·상용 포함 자유·변경 고지 의무는 출처 왜곡 금지+저작권 고지 유지 뿐(zlib 공식 라이선스 원문). — https://raw.githubusercontent.com/libsdl-org/SDL/main/LICENSE.txt
2. **구두 조작 DeX 워크플로**: Android API 33+ 온디바이스 STT(`checkRecognitionSupport`/`triggerModelDownload`)를 공식 계약으로 쓰는 방향이 Samsung 내부 제품화 시 가장 방어적 — whisper-cli(Termux)가 시스템 RecognitionService로 위임되는 하이브리드도 가능(§⑤). 마이크 FGS는 위젯/알림 기점 start가 계약상 유지되는 형태. (추론 — 근거는 API 문서)
3. **Android connected displays/desktop windowing 승차**: Android 16/17에서 Google이 데스크톱 모델을 본체로 끌어올리는 중(targetSdk 37 강제 리사이즈 포함) — SDL 자체 플랫폼은 그 위에서 "앱이 자체 창을 여러 개 그리는" 어댑티브 앱 요건과 자연히 정합. — https://developer.android.com/develop/adaptive-apps/guides/support-desktop-windowing , https://developer.android.com/blog/posts/android-17-is-here
4. **사내 Play 심사 밖 자동화**: Samsung 내부 배포는 Play의 AccessibilityService 자동화 금지(2025-10 정책)를 면제하되, **"언젠가 Play 출시 가능성"이 아예 없는 자산으로 정책 분리 필요**. — https://support.google.com/googleplay/android-developer/answer/16550159

### 법적·라이선스 각주

- **SDL=zlib 라이선스(공식 LICENSE.txt)**: `"Permission is granted to anyone to use this software for any purpose, including commercial applications"` — 저작권 고지 유지·소스 수정 명시·출처 왜곡 금지 조건뿐, 독점 코드 링크에 영향 없음. 삼성 내부·외부 배포 모두 실질 무마찰. — https://raw.githubusercontent.com/libsdl-org/SDL/main/LICENSE.txt

## ⑧ 종합 판정

### 가능성 (높음 — 다만 "정답 경로"가 아니어도 됨)

- SDL-Android는 **공식 1급 지원 경로**(문서·SDK 요구 명시·.aar·API 36). JKEngine 방식(커스텀 Activity+SDLActivity 서브클래스)이 그 경로 자체. — https://github.com/libsdl-org/SDL/blob/main/docs/README-android.md
- **DeX는 앱을 쉽게 받아줌**(소유 API 불요, "extension of Multi-Window") — SDL 앱이 DeX 풀스크린으로 가는 것은 공식 지원 범위 내. — https://developer.samsung.com/samsung-dex/how-it-works.html
- **"Android 위에 자체 데스크톱 플랫폼"이라는 발상 자체는 검증된 실전 영역**(Linux on DeX 공식 + Termux:X11 생태계 + dextop.app). SDL 계층은 X11 계층보다 얇고 경량. — https://dextop.app/ , https://github.com/termux/termux-x11/blob/master/README.md
- **"SDL 위에 자체 WM+앱 프레임워크+스크립트 앱 생태계"의 상용 선례는 발견 못함** — JKEngine 방식은 실질 신규(=차별화 요인이자 트로우패스 없음 — 주석).

### 리스크 (4건)

1. **DeX 제품 생명주기 리스크**: DeX for PC 통째 종료(One UI 7+)·Linux on DeX 2019 종료 — 삼성이 데스크톱 기능을 언젠가 끊을 수 있음. **완화: JKEngine 방식은 앱 안에 플랫폼을 담으므로 DeX가 그냥 "큰 화면"이어도 동작**(이미 실증 — docs/102 원장) — Android 16+ connected displays(DeX와 무관한 AOSP 데스크톱)도 또 하나의 착지점.
2. **오디오 지연(구두 파이프라인)**: SDL-Android AAudio 지연 버그(일부 기기) + Android 15에서 최대 ~500ms 미해결 보고 — 구두 조작 체감에 직격탄. **완화: `SDL_HINT_ANDROID_LOW_LATENCY_AUDIO` 켜기+48kHz native rate 실측.** — https://github.com/libsdl-org/SDL/issues/8888 , https://github.com/libsdl-org/SDL/issues/12012
3. **마이크 FGS 백그라운드 게이트**: 백그라운드 mic FGS start 불가(예외 경로: 위젯·알림·다른 보이는 앱의 PendingIntent) — JKEngine 현재 릴레이 설계가 이 계약을 명시적으로 준수하고 있는지 원장 검증 필요. — https://developer.android.com/develop/background-work/services/fgs/restrictions-bg-start
4. **Tizen 측 공식 SDL 포트는 deprecated(Tizen 10.0)** + SDL3에서 Tizen 자취 소거 진행 — **Tizen 네이티브 타깃 공유는 결코 "공식 무료"가 아니라 자체 포트 유지보수를 의미**; EFL↔Android는 공식 좌표 없음. (§⑥)

### 다음 검증 실험 (제안)

1. **온디바이스 STT 1차 실측(폰)**: `checkRecognitionSupport(ko-KR)` → installed/pending/online 어디에 위치하는지 + `triggerModelDownload` 후 오프라인 인식 실제 구동 여부 — whisper-cli 병행 경로 대비 체감·지연·배터리 비교. (API 계약은 https://developer.android.com/reference/android/speech/SpeechRecognizer)
2. **SDL 오디오 저지연 힌트 실측**: `SDL_HINT_ANDROID_LOW_LATENCY_AUDIO` 켜고/끄고 런 차이 캡처+48kHz native rate 강제 비교(구두+beep 톤 원문). (https://github.com/libsdl-org/SDL/issues/8888)
3. **Android 16/17 시뮬레이터(connected displays)**: targetSdk 상향 시 SDL 앱이 강제 리사이즈 요구를 받아들이는지 — 자체 WM이 리사이즈 이벤트를 내부 창 모델에 반영하는지 검증. (https://developer.android.com/develop/adaptive-apps/guides/support-desktop-windowing)
4. **Tizen 방향 재판정**: Tizen 10.0 SDL deprecated 상태에서 자체 포트 유지 비용이 과연 "한 코드베이스 Tizen+Android 승차" 상판 스펙을 만족하는지 — 필요하면 SDL 위젯 계층과 네이티브 플랫폼 계층을 분리해 Tizen 쪽은 다른 백엔드로 승차하는 설계 검토. (추론 — 삼성 내부 로드맵에 의존)

---
### 출차 목록 (주석: 1차 소스는 개봉 확인되었음 표기·그냥 주석은 재검증 보류)

- https://github.com/libsdl-org/SDL/blob/main/docs/README-android.md (1차 — SDL 공식 문서)
- https://github.com/RetroGamer02/SDL/commit/46b69af5a3459705853ae078393117928b7ac748 , https://discourse.libsdl.org/t/sdl-sdl-vulkan-h-remove-tizen-compatibility-typedefs/50878 (1차 — SDL 커밋)
- https://raw.githubusercontent.com/libsdl-org/SDL/main/LICENSE.txt (1차 — zlib 원문)
- https://developer.samsung.com/samsung-dex/faq.html , https://developer.samsung.com/samsung-dex/modify-optimizing.html , https://developer.samsung.com/samsung-dex/how-it-works.html , https://developer.samsung.com/sdp/blog/en/2017/04/27/samsung-dex-resizable-window (1차 — 삼성 DeX 문서)
- https://www.samsung.com/us/support/answer/ANS10001955/ (1차 — DeX for PC 종료 공지 samsung.com)
- https://developer.android.com/guide/topics/large-screens/multi-window-mode-and-multi-resume (1차)
- https://developer.android.com/develop/adaptive-apps/guides/support-desktop-windowing , https://android-developers.googleblog.com/2025/06/developer-preview-enhanced-android-desktop-experiences-connected-displays.html (1차)
- https://developer.android.com/blog/posts/android-17-is-here , https://developer.android.com/about/versions/17/release-notes (1차 — Android 17)
- https://source.android.com/docs/core/display/multi_display/testing-dev-environment , https://source.android.com/docs/core/display/multi_display/faq (1차 — Android 10 데스크톱 모드)
- https://github.com/termux/termux-x11/blob/master/README.md , https://dextop.app/ , https://github.com/termux/termux-packages/issues/14039 , https://blog.ctms.me/posts/2024-07-07-android-desktop-mode-with-linux/ (1차/커뮤니티)
- https://developer.android.com/reference/android/speech/SpeechRecognizer , https://developer.android.com/reference/android/speech/RecognitionService , https://developer.android.com/reference/android/speech/RecognitionSupport , https://developer.android.com/reference/kotlin/android/speech/RecognizerIntent (1차 — STT API)
- https://developer.android.com/develop/background-work/services/fgs/service-types , https://developer.android.com/about/versions/14/changes/fgs-types-required , https://developer.android.com/develop/background-work/services/fgs/restrictions-bg-start (1차 — FGS)
- https://bixbydevelopers.com/dev/docs/dev-guide/developers/deploying.can-submission , https://developer.samsung.com/bixby (1차 — Bixby)
- https://support.google.com/googleplay/android-developer/answer/16550159 (1차 — Play accessibility 정책 2025-10-30), https://support.google.com/googleplay/android-developer/answer/16324062 (1차)
- https://www.tizen.org/sites/default/files/event/z2_tdc15_how_to_run_your_existing_android_apk_on_the_tizen_platform.pdf , https://cdn.download.tizen.org/misc/media/conference2013/slides/TDC2013-Bringing_Android_Apps_to_Tizen.pdf , https://www.tizen.org/events/tizen-developer-conference/2014/bringing-android-apps-tizen (1차 — Tizen ACL)
- https://docs.tizen.org/application/native/api/common/10.0/group__OPENSRC__SDL__FRAMEWORK.html (1차 — Tizen SDL deprecated; 현재 samsungtizenos.com 301 리다이렉트)
- https://git.enlightenment.org/enlightenment/efl/commit/c20db5be17a66f28c5c91b482ce6eccc131515f2 (1차 — EFL Android NDK 커밋), https://github.com/enlightenment/efl (1차 — README 플랫폼 목록), https://lwn.net/Articles/453699/ (2차 — 배경)
- https://developer.android.com/ndk/guides/audio/audio-latency , https://developer.android.com/games/sdk/oboe/low-latency-audio (1차 — Android 오디오)
- https://github.com/libsdl-org/SDL/issues/8888 , https://github.com/libsdl-org/SDL/issues/12012 (1차 — SDL 오디오 지연 이슈)
- https://github.com/termux/termux-api-package/blob/master/scripts/termux-microphone-record.in , https://github.com/termux/termux-api/blob/master/app/src/main/java/com/termux/api/TermuxApiReceiver.java , https://wiki.termux.dev/wiki/Termux:API (1차 — Termux:API)
- https://firefox-source-docs.mozilla.org/mobile/android/geckoview/ , https://developer.android.com/develop/ui/views/layout/webapps/jetpack-webkit-overview (1차 — 브라우저 엔진)
- https://www.androidauthority.com/tizen-android-apps-acl-580069/ (2차 — Z1 ACL 보도; 1차는 tizen.org PDF)