cmake_minimum_required(VERSION 3.16)
project(jkdesktop LANGUAGES C CXX)
# RC (exe icon/metadata, jkdesktop.rc) is a Windows-only language — native
# Linux has no RC compiler. Enabled below only where the OS has one.
if(WIN32)
    enable_language(RC)
endif()

set(CMAKE_CXX_STANDARD 20)  # GNU 16.2 지원 + JKTheme 지정 초기자(designated initializers) 요구
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# stage-3 task 7 (Linux 링크 게이트 봉합): jkapp_* SHARED 모듈은 정적 아카이브
# (jkcore/jkclient/imgui/implot/quickjs)를 정적으로 흡수한다 — non-PIC 아카이브
# 는 R_X86_64_TPOFF32 재배치를 그대로 나르고, 공유 객체 안에서 결합 불가
# ("recompile with -fPIC" 실측 레슨). add_library 전에 변수를 세워 생산자
# 전반이 -fPIC로 나온다. Windows 컴파일 라인은 그대로(WIN32는 변수 미설정 —
# PE 정적 링크는 PIC를 요구하지 않는다).
if(NOT WIN32)
    set(CMAKE_POSITION_INDEPENDENT_CODE ON)
endif()

# SDL2: CMake config가 있으면 사용, 없으면 pkg-config fallback
find_package(SDL2 QUIET)
if(NOT TARGET SDL2::SDL2)
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(SDL2 REQUIRED sdl2)

    add_library(SDL2::SDL2 INTERFACE IMPORTED)
    set_target_properties(SDL2::SDL2 PROPERTIES
        INTERFACE_INCLUDE_DIRECTORIES "${SDL2_INCLUDE_DIRS}"
        INTERFACE_LINK_LIBRARIES "${SDL2_LIBRARIES}"
    )
endif()

# SDL2_mixer: CMake config가 있으면 사용, 없으면 pkg-config fallback.
find_package(SDL2_mixer QUIET)
if(NOT TARGET SDL2_mixer::SDL2_mixer)
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(SDL2_MIXER REQUIRED SDL2_mixer)

    add_library(SDL2_mixer::SDL2_mixer INTERFACE IMPORTED)
    set_target_properties(SDL2_mixer::SDL2_mixer PROPERTIES
        INTERFACE_INCLUDE_DIRECTORIES "${SDL2_MIXER_INCLUDE_DIRS}"
        INTERFACE_LINK_LIBRARIES "${SDL2_MIXER_LIBRARIES}"
    )
endif()

# FFmpeg (docs/23 §11.8 vplayer): msys2 ucrt64 pacman 패키지. jkcore에 걸지
# 않고 jkapp_vplayer 타깃만 링크 — FFmpeg는 오디오/비디오 앱 전용 의존성.
find_package(PkgConfig REQUIRED)
pkg_check_modules(FFMPEG REQUIRED IMPORTED_TARGET
    libavformat libavcodec libswscale libswresample libavutil)

# The prototype is self-contained: the legacy WANCODE conversion table and the
# runtime fonts are vendored under legacy/ and assets/fonts/ (copied verbatim
# from JKENGINE/JKWINDOW and JKENGINE/WINDBASE/2CAOCC), so the build no longer
# references paths outside this directory.

# ---------------------------------------------------------------------------
# quickjs (vendored quickjs-ng, docs/27 단계 1): the C11 core interpreter
# behind JKScriptHost. Vendored at master 02368b6b (2026-09-05), trimmed to
# the four library sources + headers (no CLI/libc/test262). Mirrors the
# upstream CMake's compile definitions for the library.
# ---------------------------------------------------------------------------
set(QJS_DIR third_party/quickjs-ng)
add_library(quickjs STATIC
    ${QJS_DIR}/quickjs.c
    ${QJS_DIR}/dtoa.c
    ${QJS_DIR}/libregexp.c
    ${QJS_DIR}/libunicode.c
)
target_include_directories(quickjs PUBLIC ${QJS_DIR})
target_compile_definitions(quickjs PRIVATE
    _GNU_SOURCE QUICKJS_NG_BUILD
    $<$<PLATFORM_ID:Windows>:WIN32_LEAN_AND_MEAN _WIN32_WINNT=0x0601>
)
set_target_properties(quickjs PROPERTIES
    C_STANDARD 11
    C_STANDARD_REQUIRED ON
    C_EXTENSIONS ON
)

# ---------------------------------------------------------------------------
# imgui (vendored Dear ImGui v1.92.9b, docs/23 §3): immediate-mode GUI core
# for the utility-app track. Tag commit f1cc2ae15e53a861a874c3034aae6798fde194ab
# (2026-07-31 hotfix release; also upstream latest as of 2026-09-06).
# Deliberately NOT inside jkcore — jkcore is statically embedded into every
# app module DLL, and ImGui would tax all the modules that never use it.
# Only ImGui apps link this target. The custom backend
# imgui_impl_jkwindow.cpp joins this target (docs/23 §3.2/§4) and needs the
# JKEvent.h header path from jkcore's include tree.
# ---------------------------------------------------------------------------
set(IMGUI_DIR third_party/imgui)
add_library(imgui STATIC
    ${IMGUI_DIR}/imgui.cpp
    ${IMGUI_DIR}/imgui_draw.cpp
    ${IMGUI_DIR}/imgui_tables.cpp
    ${IMGUI_DIR}/imgui_widgets.cpp
    ${IMGUI_DIR}/imgui_demo.cpp
    # Custom fused backend (docs/23 §4): JKEvent feeding + SDL_RenderGeometry
    # raster onto the client's offscreen target texture. Needs SDL headers and
    # the JKEvent.h path from jkcore's include tree (already in include/).
    src/imgui_impl_jkwindow.cpp
)
target_include_directories(imgui PUBLIC
    ${IMGUI_DIR}
    ${CMAKE_SOURCE_DIR}/include
    # imgui_club extras (imgui_memory_editor.h, docs/23 §11.2 Phase 3) —
    # header-only, so only the include path is needed.
    third_party/imgui_club
)
target_link_libraries(imgui PUBLIC SDL2::SDL2)

# ---------------------------------------------------------------------------
# implot (vendored master 7eeb916, 2026-08-06 — first line with Dear ImGui
# 1.92 texture-API support, docs/23 §11.2 Phase 3): plotting extension on
# top of the imgui target. Same rule as imgui itself: NOT inside jkcore,
# only apps that plot link this.
# ---------------------------------------------------------------------------
set(IMPLOT_DIR third_party/implot)
add_library(implot STATIC
    ${IMPLOT_DIR}/implot.cpp
    ${IMPLOT_DIR}/implot_items.cpp
    ${IMPLOT_DIR}/implot_demo.cpp
)
target_include_directories(implot PUBLIC ${IMPLOT_DIR})
target_link_libraries(implot PUBLIC imgui)

# ---------------------------------------------------------------------------
# jkcore: everything except main(), the RC file, and the apps. The exe and
# each app module DLL link this statically — every module carries its own
# copy of the core, and all cross-module calls go through the C ABI in
# include/apps/JKAppModule.h (no C++ objects cross a module boundary).
# ---------------------------------------------------------------------------
# [P0 횡 — docs/106 §1-8] 빌드 지문 주입(실행본 추적관계): --version 응답 원천.
execute_process(COMMAND git rev-parse --short HEAD
                WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
                OUTPUT_VARIABLE JK_BUILD_SHA
                OUTPUT_STRIP_TRAILING_WHITESPACE
                ERROR_QUIET)
if(NOT JK_BUILD_SHA)
    set(JK_BUILD_SHA "unknown")
endif()
add_compile_definitions(JK_BUILD_SHA="${JK_BUILD_SHA}")

add_library(jkcore STATIC
    src/JKEvent.cpp
    src/JKMessageQue.cpp
    src/JKDC.cpp
    src/JKSDLRenderBackend.cpp
    src/JKOffscreenSurface.cpp
    src/JKControl.cpp
    src/JKStatic.cpp
    src/JKButton.cpp
    src/JKCheckBox.cpp
    src/JOClock.cpp
    src/JKEdit.cpp
    src/JKHangulAutomata.cpp
    src/JKHangulUtil.cpp
    src/JKHanjaDict.cpp
    # PAL TUs (stage-3 task 7 링크 봉합 — 진행장 룰링 "실패 시 그 태스크에서
    # 봉합"): T1은 Linux에서 빌드 목록 수준 배제(genex)로 게이트했고 그때 각
    # 소비 TU 컴파일이 windows.h-free임을 증명했다. 첫 jkdesktop Linux 링크
    # (본 태스크)가 이 3 TU의 심벌(InitializeProcessDpiAwareness, ImeHook,
    # CrashHandler/MirrorLog…)을 만나므로 무조건 목록에 넣는다 — 각 파일이
    # 자기 본체를 _WIN32로 가드하는 어댑터 동일 관습(JKFs/JKProcess와 동일
    # 패턴)으로 전환. JKPlatform/JKCrashHandler는 원문 #else posix leg를
    # 원래 소유, JKImeHook는 본 태스크가 leg를 신설했다.
    src/JKPlatform_win32.cpp
    src/JKImeHook_win32.cpp
    src/JKCrashHandler_win32.cpp
    src/JKScrollBar.cpp
    src/JKListBox.cpp
    src/JKComboBox.cpp
    src/JKFileDialog.cpp
    src/JKMenu.cpp
    src/JKMessageBox.cpp
    src/JKDialog.cpp
    src/JKWindow.cpp
    src/JKWindowManager.cpp
    src/JKMessageBus.cpp
    src/JKTimerThread.cpp
    src/JKAudioThread.cpp
    src/JKAudioCommand.cpp
    src/JKSDLAudioBackend.cpp
    src/JKRenderThread.cpp
    src/JKRenderCommandList.cpp
    src/JKApplication.cpp
    src/crypto/JKSha256.cpp
    src/ipc/JKWireProtocol.cpp
    src/ipc/JKPipeTransport_win32.cpp
    src/ipc/JKPipeTransport_posix.cpp
    src/ipc/JKSharedMemory_win32.cpp
    src/ipc/JKSharedMemory_posix.cpp
    # jk::fs exe-dir adapter (docs/68 W5): the Win32 TU carries the dynamic-
    # retry GetExecutablePath, the posix TU is an empty stub until stage 2.
    # Both are listed unconditionally; each file guards its own body.
    src/fs/JKFs_win32.cpp
    src/fs/JKFs_posix.cpp
    # jk::fs single-instance guard adapter (docs/62 §8 flock 봉쇄, docs/68 W6):
    # the Win32 TU carries the CreateMutexA named-mutex acquisition absorbed
    # from JKWindowServer.cpp:414, the posix TU is flock on /tmp/<name>.lock.
    # Both are listed unconditionally; each file guards its own body.
    src/fs/JKInstanceLock_win32.cpp
    src/fs/JKInstanceLock_posix.cpp
    # jk::text charset adapter (docs stage-3 task 4): Utf8<->Utf16 (win32
    # MBTW/WCTM delegation) + Utf8<->CP949. The Win32 TU owns windows.h
    # (windows.h-first rule), the posix TU owns iconv.h (glibc CP949 verified
    # — 테 round-trip spike). Both are listed unconditionally; each file guards
    # its own body with _WIN32.
    src/text/JKTextConv_win32.cpp
    src/text/JKTextConv_posix.cpp
    # jk::process spawn adapter (docs/68 W4): the Win32 TU carries the
    # inherited-stdio spawn + KILL_ON_CLOSE job contracts (absorbed from
    # JKLlmEngine), the posix TU is an empty stub until stage 2.
    # Both are listed unconditionally; each file guards its own body.
    src/process/JKProcess_win32.cpp
    src/process/JKProcess_posix.cpp
    # jk::net winsock adapter (docs/68 W8b): the Win32 TU owns winsock2.h
    # (it must precede any windows.h include in its TU — MSDN rule), the posix
    # TU is a full-symbol stub until stage 2 (unix sockets).
    # Both are listed unconditionally; each file guards its own body.
    src/net/JKNet_win32.cpp
    src/net/JKNet_posix.cpp
    src/agent/JKAgentClient.cpp
    src/agent/JKAgentJson.cpp
    src/agent/JKLlmEngine.cpp
    # T7 LLM HTTP 어댑터 (플랜 2026-11-04-jkapk-t7-llm-http): 로컬 = 평문
    # HTTP 클라(ConnectTcp/Recv 신설 — jk::net T2) · cloud = transport 주입
    # (폰 JNI TLS 브리지). 순수 부품+셀프테스트 등호 원존.
    src/agent/JKLlmTurnHttp.cpp
    # STT 구두 전사 사슬 (#112 T2 — 스펙 2026-10-25-stt-voice-design §3 ②):
    # 창·imgui 무접촉 pure TU(스폰 leg — 순수 파서는 include/voice/SttVoice.h
    # 인라인). jk::process 어댑터만 접점 — 축 분기 없음(Win/폰 공통).
    src/voice/SttVoice.cpp
    # STT 구두 발화 수집 본체 (#112 T3 — 스펙 §3 ① Win 축 SDL2 캡처):
    # SDL 형 수용 TU(캡처 장치 = 재생 장치 별개 — WASAPI 공유). SDL2는 jkcore
    # PUBLIC 링크라 신규 조달 0. 캡처 본체는 selftest 밖(§3 ⑦ — probe/T6 몫)·
    # 폰 축(T5)은 Termux:API 녹음이 진실원이라 SDL 캡처 폰 개방 실패 = 정직
    # 거부(fail-closed)로 무해.
    src/voice/VoiceCaptureSDL.cpp
    # STT 구두 발화 수집 본체 — 폰(Termux/DeX) 축 (#112 T5 — 스펙 §3 ① 폰
    # 축·⑥ 사슬): capture 계약의 폰 수형(Termux:API 녹음+ffmpeg 16 kHz
    # 정규화). VoiceCaptureSDL.cpp와 쌍방 가드(SDL = !__ANDROID__·폰 =
    # __ANDROID__) — 한 바이너리에 캡처 수형 1개만 링크. 그 밖의 축은 빈 TU
    # (무영향 — Win/WSL 캡처 동형 유지·2v 등호 보존).
    src/voice/VoiceCaptureTermux.cpp
    src/JKHangulManager.cpp
    src/JKTextAtlas.cpp
    src/JKResourceCache.cpp
    src/JKSoundManager.cpp
    # JKConPtyBridge stays in jkcore (deviation from the task-3 brief): jkagentd's
    # terminal_exec MCP tool drives it directly, and jkagentd must link jkcore
    # only (spec §2 — the daemon never links the client stack). The client
    # terminal stack still reaches it through jkclient's PUBLIC jkcore link.
    # Platform split (docs/68 W3): the _win32 TU carries the ConPTY
    # implementation, the _posix TU is an inert stub until stage 2. Both are
    # listed unconditionally; each file guards its own body with _WIN32.
    src/terminal/JKConPtyBridge_win32.cpp
    src/terminal/JKConPtyBridge_posix.cpp
    src/theme/JKThemeConfig.cpp
    src/JKDataFile.cpp
    src/JKImageLoader.cpp
    src/JKJkxFile.cpp
    # 라이브러리 카탈로그 3원 스캔 (스펙 2026-10-06-app-library §2) — 창·
    # imgui 무접촉 pure TU. CLI(library-list)·클라 앱(jkapp_library)·셀프테스트
    # (케이스 1m)이 같은 진실원을 먹는다.
    src/JKLibraryCatalog.cpp
    # 채팅 명령 라우터 (스펙 2026-10-07-desktop-chat-app §1.3) — 창·imgui
    # 무접촉 pure TU. jkapp_chat stub 백엔드·셀프테스트(케이스 1n)가 같은
    # 어휘 표를 먹는다.
    src/apps/ChatRouter.cpp
    # 대화 세션 기록 (스펙 2026-11-01-chat-session-log-design D1-D4) — pure
    # TU. jkweb(/talk)·jkdesktop(Chat 창)·셀프테스트(케이스 3c) 공용.
    src/apps/ChatSessionLog.cpp
    # JSON 이스케이프 정본(docs/106 §2-5 통합) — pure TU.
    src/json/JKJson.cpp
    # [2026-12-16] ImGui 리바인드/배율 훅 레지스트리(약한 심볼 dlopen 함정 소각).
    src/JKImguiHooks.cpp
    src/json/JKJsonQuick.cpp
    # 벡터 텍스트 지연 부품 번들(docs/106 §3) — 셸·태스크바·배너 공용
    src/text/JKTextParts.cpp
    # 하루 정리 친구 v1 회고 프롬프트(스펙 2026-11-07-day-summary) — pure TU.
    # jkweb(/talk DaySummary leg)·셀프테스트 공용(읽기 전용)
    src/apps/DaySummaryPrompt.cpp
    # 결정적 오케스트레이션 최소 코어(docs/107 §6 MVP, docs/125) — 순수 TU.
    src/orch/JKOrchCore.cpp
    src/orch/JKOrchShell.cpp
    src/JKVectorFont.cpp
    src/script/JKScriptHost.cpp
    src/script/JKScriptCanvas.cpp
    src/script/JKWorkshopStore.cpp
    legacy/wancode/WANCODE.CPP
)

target_include_directories(jkcore PUBLIC
    include
    third_party/stb
    legacy/wancode
)

# Default font directory for the vector font demos (vendored in-repo).
# JK_SCRIPTS_DIR: the script apps' source tree (jkx-pack script branch).
target_compile_definitions(jkcore PUBLIC
    JKENGINE_FONT_DIR="${CMAKE_SOURCE_DIR}/assets/fonts"
    JK_SCRIPTS_DIR="${CMAKE_SOURCE_DIR}/scripts"
)

target_link_libraries(jkcore PUBLIC quickjs SDL2::SDL2 SDL2_mixer::SDL2_mixer)
# [2026-12-16] imgui 백엔드가 jkcore 훅 레지스트리에 등록(JKImguiRebind.h).
target_link_libraries(imgui PUBLIC jkcore)

# docs/78 TX2: bionic libc has NO iconv — the Termux libiconv package is a
# separate library, and its iconv.h renames the symbols (iconv_open ->
# libiconv_open) so jk::text (JKTextConv_posix.cpp CP949 leg) drags them to
# the final jkdesktop link. WSL/glibc keeps iconv in libc itself — the Termux
# cache carries no CMAKE_SYSTEM_NAME entry, so detect at configure time on
# the unix branch: link -liconv only when a plain iconv_open link fails.
if(NOT WIN32)
    include(CheckCXXSourceCompiles)
    check_cxx_source_compiles([=[
#include <iconv.h>
int main() {
    iconv_t cd = iconv_open("UTF-8", "CP949");
    iconv_close(cd);
    return 0;
}
]=]
        JK_HAVE_ICONV_IN_LIBC)
    if(NOT JK_HAVE_ICONV_IN_LIBC)
        target_link_libraries(jkcore PUBLIC iconv)
    endif()
endif()

if(WIN32)
    target_link_libraries(jkcore PUBLIC imm32)
    # Minidump on unhandled exceptions (JKCrashHandler_win32.cpp, docs/57 §13)
    target_link_libraries(jkcore PUBLIC dbghelp)
    # BCrypt carry (docs/68 W2 plan-A carry, re-affirmed at W5): jkcore owns the
    # jk::crypto::Sha256Hex dependency so jkcore-only targets link; the
    # jkdesktop_shell/jkbridge/jktriggers/jkctl `-lbcrypt` lines are now
    # redundant-but-harmless.
    target_link_libraries(jkcore PUBLIC bcrypt)
    # ws2_32 (docs/68 W8b): jkcore owns the jk::net adapter TU, so jkcore-only
    # consumers (jkdesktop selftest case 15 raw client, future stage-1 net
    # callers) link through this PUBLIC carry; the jkbridge `-lws2_32` line
    # below is now redundant-but-harmless.
    target_link_libraries(jkcore PUBLIC ws2_32)
endif()

# ---------------------------------------------------------------------------
# jkserver (P1 split ①, spec §3①): the compositor/window-server side. Clients
# reach the server only over wire IPC, so it never links the client stack.
# jkdesktop links it next to jkcore — main.cpp hosts server + client modes
# in one exe until the jkwinserver split (stage ③).
# ---------------------------------------------------------------------------
add_library(jkserver STATIC
    src/server/JKClientConnection.cpp
    src/server/JKWindowServer.cpp
    src/server/JKServerState.cpp
    src/server/JKAgentHub.cpp   # [P1 docs/108 3단계] 에이전트 허브   # [P1 — docs/108 1단계] 상태 경로·지문 모듈
    src/server/JKSemanticCursor.cpp
    src/server/JKCompositor.cpp
    src/server/JKCompositorOutput.cpp
    src/server/JKFrameDirty.cpp
    # [스펙 2026-11-28-media-index-gallery-design §4.4] 미디어 인덱스 저장소
    src/media/JKMediaStore.cpp
    # [스펙 §4.5] 스냅샷 영속성 — 원자적 저장 + 손상/스키마 복구
    src/media/JKMediaSnapshot.cpp
    # [스펙 §4.3] 촬영시각 파서 — EXIF DateTimeOriginal / MP4 mvhd (순수)
    src/media/JKMediaMeta.cpp
    # [스펙 §4.3] 스캐너 — 재귀 열거·제외·깊이·정체성·pending
    src/media/JKMediaScanner.cpp
    # [스펙 §4.6] 썸네일 키·핏·방향·워커 서비스
    src/media/JKMediaThumb.cpp
    # [스펙 §4.4] 쿼리/응답 JSON 계약 — 와이어 본문·앱 API 공용
    src/media/JKMediaJson.cpp
    # [스펙 §4.5] 감시 — ReadDirectoryChangesW(overlapped)/posix 폴링 + 디바운스
    # (Task 9). windows.h는 이 TU 안에서만 전개한다.
    src/media/JKMediaWatcher.cpp
    # [docs/128] 벡터 sidecar 영속화 + 야간 배치 정책(순수) — 폰 안 갤러리 축.
    src/media/JKVectorStore.cpp
    src/media/JKVectorBatch.cpp
    # [docs/128] llama-server /v1/embeddings 클라이언트(야간 배치 런타임).
    src/media/JKEmbedClient.cpp
    # [스펙 §4.3/§4.7] 서버 미디어 서비스 — 소스 발견 + 스캔 워커/쿼리/변경/
    # 썸네일/이벤트 배선 (Task 7/9)
    src/server/JKMediaSources.cpp
    src/server/JKMediaService.cpp
)
target_link_libraries(jkserver PUBLIC jkcore)

# ---------------------------------------------------------------------------
# jkdesktop_shell (P1 ③, spec D7): the in-process privileged shell — launcher
# grid, desktop background, .jkx scan. Compiles against jkcore+SDL only; the
# server links it and wires services via ShellHost. jkserver PUBLIC-links it
# so the exe targets get the shell transitively.
# ---------------------------------------------------------------------------
add_library(jkdesktop_shell STATIC
    src/desktop/JKDesktopShell.cpp
)
target_include_directories(jkdesktop_shell PUBLIC
    include
    third_party/stb
)
# bcrypt: now owned by jkcore PUBLIC (docs/68 W2 carry) — kept for explicitness,
# redundant-but-harmless. Windows 전용 시스템 lib — Win32에서만 걸어야 한다
# (stage-3 task 7 실측: 무조건 PUBLIC이면 리눅스 jkdesktop 링크 라인이 -lbcrypt
# 를 력어 "cannot find -lbcrypt"로 죽는다).
if(WIN32)
    target_link_libraries(jkdesktop_shell PUBLIC jkcore bcrypt)
else()
    target_link_libraries(jkdesktop_shell PUBLIC jkcore)
endif()
target_link_libraries(jkserver PUBLIC jkdesktop_shell)

# ---------------------------------------------------------------------------
# jkclient (P1 split ②, spec §3②): the client-application stack every app
# module links — surfaces, the client app loop, the terminal stack and the
# terminal config. Statically embedded into every module DLL like jkcore
# (the C ABI in JKAppModule.h still isolates module boundaries).
# ---------------------------------------------------------------------------
add_library(jkclient STATIC
    src/client/JKClientSurface.cpp
    src/client/JKClientApplication.cpp
    src/terminal/JKVtParser.cpp
    src/terminal/JKTerminalGrid.cpp
    src/terminal/JKGlyphAtlas.cpp
    # (JKConPtyBridge remains in jkcore — see the note in the jkcore list.)
    src/apps/JKTerminalConfig.cpp
    # 출하 시딩 원천 판정 (스펙 2026-10-05-slot-ship-tool §4) — 워크숍
    # 모듈(jkapp_script)과 셀프테스트(jkdesktop) 양쪽이 링크하는 jkclient 소속.
    src/apps/JKWorkshopSeed.cpp
)
target_link_libraries(jkclient PUBLIC jkcore)

# ---------------------------------------------------------------------------
# jkdesktop.exe: demo host + single-process apps + window server.
# Client game apps are NOT linked here — they load jkapp_<name>.dll at runtime.
# ---------------------------------------------------------------------------
add_executable(jkdesktop
    src/main.cpp
    src/tests/JKSelfTest.cpp   # [P1 — docs/106 §1-2] 셀프테스트 분리 TU
    $<$<PLATFORM_ID:Windows>:src/jkdesktop.rc>
    src/apps/JangoApp.cpp
    src/apps/JangoUI.cpp
    src/apps/Equip24App.cpp
    src/apps/EquipApp.cpp
    src/apps/InsaApp.cpp
    src/apps/OccApp.cpp
    src/apps/OccUI.cpp
    src/apps/PcxApp.cpp
    src/apps/VectorApp.cpp
    src/apps/IconEditApp.cpp
    src/apps/RecogApp.cpp
    src/apps/VectorFontApp.cpp
    src/apps/VectorPresApp.cpp
    src/apps/MineSweeperApp.cpp
    src/apps/AppLauncherItem.cpp
    src/apps/TetrisApp.cpp
    # terminal: single-process ConPTY mode. TerminalView is otherwise only in
    # jkapp_terminal; jkcore does not carry it, so the exe needs its own copy.
    src/apps/TerminalApp.cpp
    src/apps/TerminalView.cpp
    src/apps/TerminalHangulInput.cpp
    # 갤러리 타임라인 순수 부품(스펙 2026-11-28-media-index-gallery-design §13.2,
    # Task 8) — 셀프테스트(media-8a/8b)가 직접 링크한다.
    src/apps/GalleryTimeline.cpp
)

target_link_libraries(jkdesktop PRIVATE jkcore jkserver jkclient)
# wmain entry (docs/48 후속 CP949 레저): UTF-8 argv conversion shim in
# main.cpp. Link-only so UNICODE/_UNICODE stay undefined for the TUs.
# MinGW-only link flag — ld doesn't know -municode on Linux (stage-3 Task 1).
if(WIN32)
set_property(TARGET jkdesktop APPEND_STRING PROPERTY LINK_FLAGS " -municode")
endif()

# ---------------------------------------------------------------------------
# App module DLLs (Phase B). Each exports the C ABI from include/apps/JKAppModule.h
# and statically contains its game + client scaffolding on top of jkcore.
# ---------------------------------------------------------------------------
add_library(jkapp_minesweeper SHARED
    src/apps/JKAppModule_minesweeper.cpp
    src/apps/ClientMineSweeperApp.cpp
    src/apps/MineSweeperApp.cpp
    # MineSweeperApp (single-process launcher) opens Tetris windows and uses
    # launcher items, so the module needs their sources too.
    src/apps/AppLauncherItem.cpp
    src/apps/TetrisApp.cpp
)
target_compile_definitions(jkapp_minesweeper PRIVATE JKAPP_MODULE_BUILD)
target_link_libraries(jkapp_minesweeper PRIVATE jkclient imgui)
# Windows DLL naming without the MinGW "lib" prefix — the host loads
# "jkapp_<name>.dll" and the .jkx container (Phase C) will use the same name.
set_target_properties(jkapp_minesweeper PROPERTIES PREFIX "")

add_library(jkapp_tetris SHARED
    src/apps/JKAppModule_tetris.cpp
    src/apps/ClientTetrisApp.cpp
    src/apps/TetrisApp.cpp
)
target_compile_definitions(jkapp_tetris PRIVATE JKAPP_MODULE_BUILD)
target_link_libraries(jkapp_tetris PRIVATE jkclient imgui)
set_target_properties(jkapp_tetris PROPERTIES PREFIX "")

add_library(jkapp_testwin SHARED
    src/apps/JKAppModule_testwin.cpp
    src/apps/ClientTestWindowApp.cpp
)
target_compile_definitions(jkapp_testwin PRIVATE JKAPP_MODULE_BUILD)
target_link_libraries(jkapp_testwin PRIVATE jkclient)
set_target_properties(jkapp_testwin PROPERTIES PREFIX "")

# JANGO launcher module: reuses the shared JangoUI plus the ported WINDBASE
# dialogs (Equip24/Equip/Insa) that JangoUI opens.
add_library(jkapp_jango SHARED
    src/apps/JKAppModule_jango.cpp
    src/apps/ClientJangoApp.cpp
    src/apps/JangoUI.cpp
    src/apps/Equip24App.cpp
    src/apps/EquipApp.cpp
    src/apps/InsaApp.cpp
)
target_compile_definitions(jkapp_jango PRIVATE JKAPP_MODULE_BUILD)
target_link_libraries(jkapp_jango PRIVATE jkclient)
set_target_properties(jkapp_jango PROPERTIES PREFIX "")

# OCC (2CAOCC C2) module: data model + UI live in OccUI.cpp.
add_library(jkapp_occ SHARED
    src/apps/JKAppModule_occ.cpp
    src/apps/ClientOccApp.cpp
    src/apps/OccUI.cpp
)
target_compile_definitions(jkapp_occ PRIVATE JKAPP_MODULE_BUILD)
target_link_libraries(jkapp_occ PRIVATE jkclient)
set_target_properties(jkapp_occ PROPERTIES PREFIX "")

add_library(jkapp_pcx SHARED
    src/apps/JKAppModule_pcx.cpp
    src/apps/ClientPcxApp.cpp
    src/apps/PcxApp.cpp
)
target_compile_definitions(jkapp_pcx PRIVATE JKAPP_MODULE_BUILD)
target_link_libraries(jkapp_pcx PRIVATE jkclient)
set_target_properties(jkapp_pcx PROPERTIES PREFIX "")

add_library(jkapp_vector SHARED
    src/apps/JKAppModule_vector.cpp
    src/apps/ClientVectorApp.cpp
    src/apps/VectorApp.cpp
)
target_compile_definitions(jkapp_vector PRIVATE JKAPP_MODULE_BUILD)
target_link_libraries(jkapp_vector PRIVATE jkclient)
set_target_properties(jkapp_vector PROPERTIES PREFIX "")

add_library(jkapp_iconedit SHARED
    src/apps/JKAppModule_iconedit.cpp
    src/apps/ClientIconEditApp.cpp
    src/apps/IconEditApp.cpp
)
target_compile_definitions(jkapp_iconedit PRIVATE JKAPP_MODULE_BUILD)
target_link_libraries(jkapp_iconedit PRIVATE jkclient)
set_target_properties(jkapp_iconedit PROPERTIES PREFIX "")

add_library(jkapp_recog SHARED
    src/apps/JKAppModule_recog.cpp
    src/apps/ClientRecogApp.cpp
    src/apps/RecogApp.cpp
)
target_compile_definitions(jkapp_recog PRIVATE JKAPP_MODULE_BUILD)
target_link_libraries(jkapp_recog PRIVATE jkclient)
set_target_properties(jkapp_recog PROPERTIES PREFIX "")

add_library(jkapp_vfont SHARED
    src/apps/JKAppModule_vfont.cpp
    src/apps/ClientVectorFontApp.cpp
    src/apps/VectorFontApp.cpp
)
target_compile_definitions(jkapp_vfont PRIVATE JKAPP_MODULE_BUILD)
target_link_libraries(jkapp_vfont PRIVATE jkclient)
set_target_properties(jkapp_vfont PROPERTIES PREFIX "")

add_library(jkapp_vpres SHARED
    src/apps/JKAppModule_vpres.cpp
    src/apps/ClientVectorPresApp.cpp
    src/apps/VectorPresApp.cpp
)
target_compile_definitions(jkapp_vpres PRIVATE JKAPP_MODULE_BUILD)
target_link_libraries(jkapp_vpres PRIVATE jkclient)
set_target_properties(jkapp_vpres PROPERTIES PREFIX "")

# Terminal (ConPTY) module — docs/22. View + client app live in the module;
# parser/grid/atlas/bridge are in jkcore so the self-test can exercise them.
add_library(jkapp_terminal SHARED
    src/apps/JKAppModule_terminal.cpp
    src/apps/ClientTerminalApp.cpp
    src/apps/TerminalView.cpp
    src/apps/TerminalHangulInput.cpp
)
target_compile_definitions(jkapp_terminal PRIVATE JKAPP_MODULE_BUILD)
target_link_libraries(jkapp_terminal PRIVATE jkclient)
set_target_properties(jkapp_terminal PROPERTIES PREFIX "")

# Common script module (docs/27 단계 1) — every script .jkx shares this DLL;
# app.js is data extracted next to it by the client host (SCRPT TOC entry).
add_library(jkapp_script SHARED
    src/apps/JKAppModule_script.cpp
)
target_compile_definitions(jkapp_script PRIVATE JKAPP_MODULE_BUILD)
target_link_libraries(jkapp_script PRIVATE jkclient)
set_target_properties(jkapp_script PROPERTIES PREFIX "")

# Taskbar shell module (docs/28) — a privileged client, NOT a launcher app:
# never packaged as .jkx; the server auto-spawns it from jkapp_taskbar.dll.
add_library(jkapp_taskbar SHARED
    src/apps/JKAppModule_taskbar.cpp
    src/apps/ClientTaskbarApp.cpp
)
target_compile_definitions(jkapp_taskbar PRIVATE JKAPP_MODULE_BUILD)
target_link_libraries(jkapp_taskbar PRIVATE jkclient)
set_target_properties(jkapp_taskbar PROPERTIES PREFIX "")

# Dear ImGui demo module (docs/23 §9 Phase 1): the first ImGui app — links the
# vendored imgui target (kept out of jkcore on purpose, see the imgui block).
add_library(jkapp_imguidemo SHARED
    src/apps/JKAppModule_imguidemo.cpp
    src/apps/ClientImGuiDemoApp.cpp
)
target_compile_definitions(jkapp_imguidemo PRIVATE JKAPP_MODULE_BUILD)
target_link_libraries(jkapp_imguidemo PRIVATE jkclient imgui)
set_target_properties(jkapp_imguidemo PROPERTIES PREFIX "")

# Task manager module (docs/23 §11.2, ImGui Phase 2 showcase): shell protocol
# consumer — subscribes to WindowList, samples per-process stats itself.
add_library(jkapp_taskmgr SHARED
    src/apps/JKAppModule_taskmgr.cpp
    src/apps/ClientTaskmgrApp.cpp
)
target_compile_definitions(jkapp_taskmgr PRIVATE JKAPP_MODULE_BUILD)
target_link_libraries(jkapp_taskmgr PRIVATE jkclient imgui implot)
set_target_properties(jkapp_taskmgr PROPERTIES PREFIX "")

# Command palette module (agent platform M2a, spec §6.2): an ImGui window
# client that speaks the Desktop Agent API over its own window connection.
# Shell-adjacent utility, spawned by Alt+Space / --client — not a launcher
# .jkx (taskbar precedent: shell parts stay out of the launcher grid).
add_library(jkapp_palette SHARED
    src/apps/JKAppModule_palette.cpp
    src/apps/ClientPaletteApp.cpp
)
target_compile_definitions(jkapp_palette PRIVATE JKAPP_MODULE_BUILD)
target_link_libraries(jkapp_palette PRIVATE jkclient imgui)
set_target_properties(jkapp_palette PROPERTIES PREFIX "")

# Notification center module (agent platform, docs/33): subscribes to desktop
# agent events over its own window connection and keeps the single
# notification history (spec §7). Unlike the palette it IS a launcher .jkx
# (users open it like any app; /notify toggles it).
add_library(jkapp_notify SHARED
    src/apps/JKAppModule_notify.cpp
    src/apps/ClientNotifyApp.cpp
)
target_compile_definitions(jkapp_notify PRIVATE JKAPP_MODULE_BUILD)
target_link_libraries(jkapp_notify PRIVATE jkclient imgui)
set_target_properties(jkapp_notify PROPERTIES PREFIX "")

# Agent manager module (specs/2026-09-16-agent-manager): 4-tab GUI over the
# permission matrix, triggers, trust store, installed apps + receipts. A
# launcher .jkx (palette /agentmgr + launch_app open it).
add_library(jkapp_agentmgr SHARED
    src/apps/JKAppModule_agentmgr.cpp
    src/apps/ClientAgentMgrApp.cpp
)
target_compile_definitions(jkapp_agentmgr PRIVATE JKAPP_MODULE_BUILD)
target_link_libraries(jkapp_agentmgr PRIVATE jkclient imgui)
set_target_properties(jkapp_agentmgr PROPERTIES PREFIX "")

# Settings hub module (specs/2026-09-18-settings-hub): single-scroll 5-section
# GUI over theme/triggers/data/permissions/devices. A launcher .jkx (no icon —
# the packer treats icons as optional; launcher falls back to flat drawing).
add_library(jkapp_settings SHARED
    src/apps/JKAppModule_settings.cpp
    src/apps/ClientSettingsApp.cpp
)
target_compile_definitions(jkapp_settings PRIVATE JKAPP_MODULE_BUILD)
target_link_libraries(jkapp_settings PRIVATE jkclient imgui)
set_target_properties(jkapp_settings PROPERTIES PREFIX "")

# Notes hub module (specs/2026-09-18-notes-hub): 2-tab GUI (코멘트 + 백로그
# 보드) over state/notes.json. A launcher .jkx (no icon — same fallback as
# settings).
add_library(jkapp_notes SHARED
    src/apps/JKAppModule_notes.cpp
    src/apps/ClientNotesApp.cpp
)
target_compile_definitions(jkapp_notes PRIVATE JKAPP_MODULE_BUILD)
target_link_libraries(jkapp_notes PRIVATE jkclient imgui)
set_target_properties(jkapp_notes PROPERTIES PREFIX "")

# File hub module (specs/2026-09-18-file-hub): 3-panel GUI (browser +
# preview + agent access log) — the user face of the files permission tier.
# A launcher .jkx (no icon — same fallback as settings/notes).
add_library(jkapp_files SHARED
    src/apps/JKAppModule_files.cpp
    src/apps/ClientFilesApp.cpp
)
target_compile_definitions(jkapp_files PRIVATE JKAPP_MODULE_BUILD)
target_link_libraries(jkapp_files PRIVATE jkclient imgui)
set_target_properties(jkapp_files PROPERTIES PREFIX "")

# Library hub module (스펙 2026-10-06-app-library): 로컬 라이브러리만(Q1 A —
# settings/notes/files 4호 멤버). A launcher .jkx(아이콘 없음 — 동일 폴백).
add_library(jkapp_library SHARED
    src/apps/JKAppModule_library.cpp
    src/apps/ClientLibraryApp.cpp
)
target_compile_definitions(jkapp_library PRIVATE JKAPP_MODULE_BUILD)
target_link_libraries(jkapp_library PRIVATE jkclient imgui)
set_target_properties(jkapp_library PROPERTIES PREFIX "")

# Chat app module (스펙 2026-10-07-desktop-chat-app): T1 stub 라우터 위의
# 채팅 앱 — 서버 대면은 agent tool 지시(launch_app 등)뿐. A launcher .jkx 도
# 가능하나 카탈로그 내장 chat이 같은 스폰 키를 보장한다.
add_library(jkapp_chat SHARED
    src/apps/JKAppModule_chat.cpp
    src/apps/ClientChatApp.cpp
)
target_compile_definitions(jkapp_chat PRIVATE JKAPP_MODULE_BUILD)
target_link_libraries(jkapp_chat PRIVATE jkclient imgui)
set_target_properties(jkapp_chat PROPERTIES PREFIX "")

# Region-capture overlay module (agent platform, docs/35 Task 3): the
# rubber-band fullscreen layer behind /shot and the viewer's 영역 캡처
# button. A launcher .jkx too (no icon — the packer treats icons as
# optional and the launcher falls back to flat drawing).
# 시계 앱 (2026-11-16 — 트레이 시계 클릭 leg): 순수 클라이언트, 서버 접촉 0.
add_library(jkapp_clock SHARED
    src/apps/JKAppModule_clock.cpp
    src/apps/ClientClockApp.cpp
)
target_compile_definitions(jkapp_clock PRIVATE JKAPP_MODULE_BUILD)
target_link_libraries(jkapp_clock PRIVATE jkclient imgui)
set_target_properties(jkapp_clock PROPERTIES PREFIX "")

add_library(jkapp_snap SHARED
    src/apps/JKAppModule_snap.cpp
    src/apps/ClientSnapApp.cpp
)
target_compile_definitions(jkapp_snap PRIVATE JKAPP_MODULE_BUILD)
target_link_libraries(jkapp_snap PRIVATE jkclient imgui)
set_target_properties(jkapp_snap PROPERTIES PREFIX "")

# Gallery module (spec 2026-10-09-gallery-design Task 1): photo 모아보기 허브
# 격자 뷰 골격 — resolves source dirs (state/screenshots default + settings
# gallery.dirs) into a fixed-cell thumbnail grid. A launcher .jkx with the
# program-generated 3x3 grid icon. Windows AND posix legs (no WIN32 gate —
# the browser-class libcef link is the only gated one).
add_library(jkapp_gallery SHARED
    src/apps/JKAppModule_gallery.cpp
    src/apps/ClientGalleryApp.cpp
    src/apps/GalleryTimeline.cpp  # 날짜 행 그룹/페이지 병합 순수 부품(Task 8)
    # 앱이 쿼리 JSON을 쓰고 응답을 파싱한다 — 서버(jkserver)와 같은 계약 TU를
    # 앱 DLL에도 넣는다(클라 앱이 jkserver를 링크하지 않는 경계 유지). 심볼은
    # DLL 내부 사본이라 서버와 충돌하지 않는다.
    src/media/JKMediaJson.cpp
)
target_compile_definitions(jkapp_gallery PRIVATE JKAPP_MODULE_BUILD)
target_link_libraries(jkapp_gallery PRIVATE jkclient imgui)
set_target_properties(jkapp_gallery PROPERTIES PREFIX "")

# Music module (spec 2026-10-09-music-library-design Task 2): 음악 모아보기
# 허브 — resolves source dirs (state/music default + settings music.dirs) on
# an async scan worker and lists the tracks (rel/size/mtime) with the name
# filter. A launcher .jkx with no icon (the packer treats icons as optional
# and the launcher falls back to flat drawing — snap 선례; launcher_music
# assets는 아직 트리에 없다). Windows AND posix legs (no WIN32 gate —
# the browser-class libcef link is the only gated one).
add_library(jkapp_music SHARED
    src/apps/JKAppModule_music.cpp
    src/apps/ClientMusicApp.cpp
)
target_compile_definitions(jkapp_music PRIVATE JKAPP_MODULE_BUILD)
target_link_libraries(jkapp_music PRIVATE jkclient imgui)
set_target_properties(jkapp_music PROPERTIES PREFIX "")

# UI Kit module (docs/120): 디자인 시스템의 살아 있는 견본 — 테마 3프리셋,
# 공용 부품(include/ui/JKUIKit.h), 대비 감사. 출하 앱이 아니라 개발자 전용
# 참조 표면(런처 kDevOnlyApps). Windows AND posix legs(gate 없음).
add_library(jkapp_styleguide SHARED
    src/apps/JKAppModule_styleguide.cpp
    src/apps/ClientStyleGuideApp.cpp
)
target_compile_definitions(jkapp_styleguide PRIVATE JKAPP_MODULE_BUILD)
target_link_libraries(jkapp_styleguide PRIVATE jkclient imgui)
set_target_properties(jkapp_styleguide PROPERTIES PREFIX "")

# Spatial playback leg (spec 2026-10-10-music-spatial-leg-design, T1 —
# fail-closed wiring, D2): the spatial-player repository (its audio_core
# static lib — mp3/flac/ogg/wav streaming + POSITIONAL OpenAL Soft, which it
# FetchContent's from source itself) is consumed **only when the
# SPATIAL_PLAYER_ROOT environment variable is set**. Unset = the leg is not
# built at all and the macro is not defined — the music app stays exactly the
# vplayer-delegation app (v1 동작 무손상), and the selftest 2n pure parts
# (apps/MusicSpatialLeg.h — 이 헤더는 audio_core includes가 없다) still
# compile in every build. The T2 module gates its audio_core includes/sources
# behind the JK_MUSIC_SPATIAL_LEG macro defined here. **SPATIAL_PLAYER_ROOT is
# an environment-variable-only contract — the repository path is never
# written to any committed source or manifest** (레포 규약 — IP 레포).
if(DEFINED ENV{SPATIAL_PLAYER_ROOT})
    # T1 compat (GNU 16.2 × openal-soft 1.23.1 — engine CMakeLists:10 "GNU
    # 16.2 지원" 선례, env 분기에서만 — 미설정 빌드 무접촉):
    # ①CMake 4(msys64)는 openal-soft의 cmake_minimum_required(3.0.2)를
    #   거절한다 — add_subdirectory 전에 정책 바닥을 내려놓는다.
    # ②openal-soft 1.23.1 alu.h:18 `enum CompatFlags : uint8_t`는 <bitset>이
    #   <cstdint>를 전이 include하는 데 의존하는데 GNU 16.2는 <bitset>의
    #   전이 include를 잘랐다 — 강제 -include cstdint로 봉합(원천 C++14 고정은
    #   openal 쪽 손대지 않는다 — spatial-player 무변경 계약). C++20 상향은
    #   오히려 alspan.h의 custom to_address가 std::to_address(C++20)와 ADL
    #   충돌한다 — 상향 금지(실측 원장 — engine/tmp 풀 로그).
    set(CMAKE_POLICY_VERSION_MINIMUM 3.5)
    if(DEFINED ENV{SPATIAL_OPENAL_LIB})
        # T2 폰 leg (spike 2026-10-19, docs/phone-leg-spike-report.md §5 —
        # report.md §5 — #110): 폰(Termux aarch64·clang·cmake 4.4.4·네트워크
        # 0)은 FetchContent(GIT_REPOSITORY — 네트워크 청구)를 쓸 수 없어 T1
        # 스파이크 킷이 만든 aarch64 libopenal.a(폰 $TMPDIR 전개·저장소 조달/
        # 커밋 없음)를 재용한다 — SPATIAL_OPENAL_LIB(정적 libopenal.a 경로)+
        # SPATIAL_OPENAL_INCLUDE(AL/alext.h 등 헤더 dir) env로만. audio_core는
        # 4소스(wav/spatial/decoder/stream_player)를 폰 배치된 spatial-player
        # 소스 트리에서 컴파일해 jkapp_music에 정적 합류한다(소스 목록 조건부 =
        # SPATIAL_PLAYER_ROOT — T1 WSL/Win의 add_subdirectory와 동일 4소스
        # 구성·C++17 고정(spatial-player 계약 — 상향금지 원장 승계)). WSL/Win은
        # 이 env를 둘 다 정의하지 않는다(아래 else — T1 계약 무변조).
        # PIC: jk_audio_core는 SHARED 모듈(jkapp_music)에 흡수되므로
        # CMAKE_POSITION_INDEPENDENT_CODE ON(engine 전역 — non-WIN32)이 먹어
        # 들어가고, IMPORTED libopenal.a는 생산자(킷 CMake)가
        # -DCMAKE_POSITION_INDEPENDENT_CODE=ON으로 만든 것이라는 계약
        # (stage-3 task 7 "recompile with -fPIC" 원장 승계).
        add_library(jk_music_openala STATIC IMPORTED GLOBAL)
        set_target_properties(jk_music_openala PROPERTIES
            IMPORTED_LOCATION "$ENV{SPATIAL_OPENAL_LIB}")
        # 전이 시스템 라이브러리 — IMPORTED 정적 아카이브가 openal의
        # INTERFACE_LINK_LIBRARIES(백엔드 시스템 lib)를 전복시킨다: add_subdirectory
        # 수형(Win/WSL)은 OpenAL::OpenAL의 INTERFACE가 libpulse/libsndio… 를
        # 그대로 달아주지만 IMPORTED 재용은 그 정보가 없다 — 빠지면 jkapp_music.so
        # 링크가 "undefined symbol"(WSL V2 실측 sio_setpar)으로 dlopen 사망.
        # SPATIAL_OPENAL_LINK = 생산자(build 킷)의 백엔드 링크 세트(env-only —
        # 스페이스 구분 list 변환; 폰: "-lOpenSLES" 계획 — 백엔드 제한 빌드와 짝).
        if(DEFINED ENV{SPATIAL_OPENAL_LINK})
            string(REPLACE " " ";" _jk_openal_link "$ENV{SPATIAL_OPENAL_LINK}")
            set_target_properties(jk_music_openala PROPERTIES
                INTERFACE_LINK_LIBRARIES "${_jk_openal_link}")
        endif()
        add_library(jk_audio_core STATIC
            "$ENV{SPATIAL_PLAYER_ROOT}/src/wav.cpp"
            "$ENV{SPATIAL_PLAYER_ROOT}/src/spatial.cpp"
            "$ENV{SPATIAL_PLAYER_ROOT}/src/decoder.cpp"
            "$ENV{SPATIAL_PLAYER_ROOT}/src/stream_player.cpp"
        )
        target_include_directories(jk_audio_core PUBLIC
            "$ENV{SPATIAL_PLAYER_ROOT}/src"          # spatial.h/stream_player.h…
            "$ENV{SPATIAL_PLAYER_ROOT}/third_party"  # dr_*/stb_vorbis (decoder.cpp)
            "$ENV{SPATIAL_OPENAL_INCLUDE}")          # AL/alext.h (spatial.cpp)
        set_target_properties(jk_audio_core PROPERTIES CXX_STANDARD 17)
        target_compile_features(jk_audio_core PUBLIC cxx_std_17)
        target_link_libraries(jk_audio_core PUBLIC jk_music_openala)
        target_link_libraries(jkapp_music PRIVATE jk_audio_core)
    else()
        add_subdirectory("$ENV{SPATIAL_PLAYER_ROOT}"
                         "${CMAKE_BINARY_DIR}/spatial-player-build"
                         EXCLUDE_FROM_ALL)
        target_link_libraries(jkapp_music PRIVATE audio_core)
        set_target_properties(OpenAL PROPERTIES COMPILE_OPTIONS "-include;cstdint")
    endif()
    target_compile_definitions(jkapp_music PRIVATE JK_MUSIC_SPATIAL_LEG)
endif()

# ---------------------------------------------------------------------------
# STT voice leg (spec 2026-10-25-stt-voice-design §3 ②, T1 — fail-closed, R1):
# whisper.cpp is VENDORED AS SOURCE (third_party/whisper.cpp — imgui 선형, R1)
# and the vendored tree builds exactly ONE executable target, `whisper-cli` —
# the engine never links the whisper/ggml static libs. 별도 프로세스 스폰
# 계약 = 크래시 격리(폰 #3117 segfault 원존)·모델 교체 무재링크·Win/폰 빌드
# 계열 분리(spatial-player audio_core/ollama-direct 선형).
# Gated on the WHISPER_ROOT environment variable = the vendored whisper.cpp
# source tree; **unset = this block is dead — no third-party dir is added and
# nothing else in the build changes** (SPATIAL_PLAYER_ROOT fail-closed 선형).
# The ggml subdir keeps upstream's CMake, so the CPU backend arch selection
# (x86_64 here / aarch64 = ggml's GGML_SYSTEM_ARCH pick) is upstream's — the
# phone (Termux aarch64) rebuild reuses the same branch in Task 5(빌드 실행은
# T5 소속 — 이 태스크는 Win/WSL 2축만 접촉). The runtime voice leg reads the
# same WHISPER_ROOT contract fail-closed at run time — env unset/binary or
# model missing = 구두 끔+정직 표기(selftest 2v-a — 판정부 logic).
# ---------------------------------------------------------------------------
if(DEFINED ENV{WHISPER_ROOT})
    add_subdirectory("$ENV{WHISPER_ROOT}"
                     "${CMAKE_BINARY_DIR}/whisper-build")
    # whisper-cli 스폰 환경 spool (#112 T3 — T2 함정 원장행 "libgomp-1.dll"의
    # 런타임 수형): the ucrt64 MinGW runtime DLLs (libgomp-1.dll 등) are only
    # reachable through the ucrt64 PATH, which a double-clicked jkdesktop does
    # NOT carry — the child spawn dies rc=127 (T2 원문 + T3 실측 rerun: stripped
    # PATH rc=127 → spool rc=0 · 전사 등호). The loader's first search entry is
    # the APPLICATION DIRECTORY (= $<TARGET_FILE_DIR:whisper-cli>), so spooling
    # the 4 non-system runtime DLLs next to whisper-cli.exe removes the PATH
    # dependency entirely. Custom TARGET (POST_BUILD는 add_subdirectory 산
    # 하위 디렉터리 스코프 타깃에 부착할 수 없다 — configure 실측 1회:
    # "TARGET 'whisper-cli' was not created in this directory") — DEPENDS로
    # whisper-cli 뒤에 달린다. Win/MinGW axis only — WSL/폰는 시스템 리소스
    # 링크(static)라 이 계열이 없다. 산출물은 무추적(build/) — "기계만 커밋"
    # 원칙(docs/44·81·84) 유지.
    if(MINGW)
        get_filename_component(_jk_mingwrt_dir "${CMAKE_CXX_COMPILER}" DIRECTORY)
        set(_jk_rt_src)
        foreach(_jk_rt_dll IN ITEMS libgomp-1.dll libgcc_s_seh-1.dll
                                   libstdc++-6.dll libwinpthread-1.dll)
            if(EXISTS "${_jk_mingwrt_dir}/${_jk_rt_dll}")
                list(APPEND _jk_rt_src "${_jk_mingwrt_dir}/${_jk_rt_dll}")
            endif()
        endforeach()
        unset(_jk_mingwrt_dir)
        if(_jk_rt_src)
            add_custom_target(whisper_cli_runtime_spool ALL
                COMMAND "${CMAKE_COMMAND}" -E copy_if_different
                        ${_jk_rt_src}
                        "$<TARGET_FILE_DIR:whisper-cli>"
                DEPENDS whisper-cli
                COMMENT "Spooling whisper-cli runtime DLLs (spawn env — T3)")
            unset(_jk_rt_src)
        endif()
    endif()
endif()

# Screenshot viewer module (agent platform, docs/35 Task 4): lists
# <exeDir>\state\screenshots newest-first, shows the selection, spawns the
# snap overlay. A launcher .jkx with the amber camera icon.
add_library(jkapp_shot SHARED
    src/apps/JKAppModule_shot.cpp
    src/apps/ClientShotApp.cpp
)
target_compile_definitions(jkapp_shot PRIVATE JKAPP_MODULE_BUILD)
target_link_libraries(jkapp_shot PRIVATE jkclient imgui)
set_target_properties(jkapp_shot PROPERTIES PREFIX "")

# Video player module (docs/23 §11.8, ImGui Phase 4 long-term track): FFmpeg
# demux/decode on a worker thread, decoded frames -> ImGui::Image via the
# fused backend's GetTexID SDL texture path, audio -> client-side SDL device.
add_library(jkapp_vplayer SHARED
    src/apps/JKAppModule_vplayer.cpp
    src/apps/ClientVPlayerApp.cpp
)
target_compile_definitions(jkapp_vplayer PRIVATE JKAPP_MODULE_BUILD)
target_link_libraries(jkapp_vplayer PRIVATE jkclient imgui PkgConfig::FFMPEG)
set_target_properties(jkapp_vplayer PROPERTIES PREFIX "")

# File open dialog module (file dialog design §1b, Task 2): resolves the
# server's parked file_open query over its own window connection
# (file_dialog_params on entry, file_open_result on exit). Spawned by the
# server as "filedlg:<json>" — shell-adjacent, not a launcher .jkx.
add_library(jkapp_filedlg SHARED
    src/apps/JKAppModule_filedlg.cpp
    src/apps/ClientFileDialogApp.cpp
)
target_compile_definitions(jkapp_filedlg PRIVATE JKAPP_MODULE_BUILD)
target_link_libraries(jkapp_filedlg PRIVATE jkclient imgui)
set_target_properties(jkapp_filedlg PROPERTIES PREFIX "")

# [2026-12-21 docs/131 R1] 서버 소유 시스템 대화상자 모듈(런처 셀 제외).
add_library(jkapp_sysdlg SHARED
    src/apps/JKAppModule_sysdlg.cpp
    src/apps/ClientSystemDialogApp.cpp
)
target_compile_definitions(jkapp_sysdlg PRIVATE JKAPP_MODULE_BUILD)
target_link_libraries(jkapp_sysdlg PRIVATE jkclient imgui)
set_target_properties(jkapp_sysdlg PROPERTIES PREFIX "")

# ---------------------------------------------------------------------------
# CEF OSR browser (docs/23 §11.9): jkapp_browser links libcef.dll directly
# (GNU ld -l:libcef.dll, no import lib / no libcef_dll_wrapper — proven by the
# tools/cefosr standalone demo), and cefosr.exe doubles as the CEF subprocess
# worker (browser_subprocess_path). The whole block is gated on the vendored
# binary distribution being fetched (third_party/cef/README.md). Stage-3
# (docs/69): the CEF binary dist is a Windows build — Linux ANDs WIN32 into
# the existing guard, keeping libcef.dll link assumptions (-l:libcef.dll)
# Windows-only.
# ---------------------------------------------------------------------------
if(WIN32 AND EXISTS "${CMAKE_SOURCE_DIR}/third_party/cef/Release/libcef.dll")
    set(CEF_DIR "${CMAKE_SOURCE_DIR}/third_party/cef")

    # Standalone OSR demo + subprocess worker for jkapp_browser. Kept as a C
    # target so it stays a minimal, dependency-free re-entry point.
    add_executable(cefosr tools/cefosr/osr_main.c)
    target_compile_definitions(cefosr PRIVATE SDL_MAIN_HANDLED)
    target_include_directories(cefosr PRIVATE ${CEF_DIR})
    target_link_libraries(cefosr PRIVATE SDL2::SDL2
        "-L${CEF_DIR}/Release" "-l:libcef.dll")

    add_library(jkapp_browser SHARED
        src/apps/JKAppModule_browser.cpp
        src/apps/ClientBrowserApp.cpp
    )
    target_compile_definitions(jkapp_browser PRIVATE JKAPP_MODULE_BUILD)
    target_include_directories(jkapp_browser PRIVATE ${CEF_DIR})
    target_link_libraries(jkapp_browser PRIVATE jkclient imgui
        "-L${CEF_DIR}/Release" "-l:libcef.dll")
    set_target_properties(jkapp_browser PROPERTIES PREFIX "")
    target_link_options(jkapp_browser PRIVATE -static-libstdc++ -static-libgcc)

    # Ship the CEF runtime set (libcef.dll + chromium resources, ~563 MB) next
    # to jkdesktop.exe — clients spawn from that directory, and the browser
    # process resolves resources/locales relative to the main exe. Runs on
    # every build but is a no-op scan once copied.
    add_custom_target(cef_deploy ALL
        COMMAND ${CMAKE_COMMAND} -E copy_directory_if_different
            "${CEF_DIR}/Release" "$<TARGET_FILE_DIR:jkdesktop>"
        COMMAND ${CMAKE_COMMAND} -E copy_directory_if_different
            "${CEF_DIR}/Resources" "$<TARGET_FILE_DIR:jkdesktop>"
        COMMENT "Deploying CEF runtime next to jkdesktop.exe"
        VERBATIM)

    # Demo page for the cefosr.exe default URL.
    add_custom_command(TARGET cefosr POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/cefosr/demo.html"
            "$<TARGET_FILE_DIR:cefosr>/demo.html"
    )
endif()

# ---------------------------------------------------------------------------
# jkagentd: Desktop Agent MCP broker (spec §2 sidecar). stdin MCP JSON-RPC →
# window-server pipe queries → stdout. Links jkcore for JKAgentClient (pipe)
# and JKAgentJson (quickjs) — the same stack the server side uses.
# ---------------------------------------------------------------------------
add_executable(jkagentd tools/jkagentd/main.cpp)
target_link_libraries(jkagentd PRIVATE jkcore)
if(WIN32)
    target_link_options(jkagentd PRIVATE -static-libstdc++ -static-libgcc)
endif()

# ---------------------------------------------------------------------------
# jkwinserver.exe (P1 ③, spec §2): thin server host. The client host exe is
# jkdesktop.exe (SetClientHostExe) — smoke scripts keep driving jkdesktop,
# which keeps its --server mode unchanged.
# ---------------------------------------------------------------------------
add_executable(jkwinserver src/jkwinserver_main.cpp)
target_link_libraries(jkwinserver PRIVATE jkserver)
if(WIN32)
    target_link_options(jkwinserver PRIVATE -static-libstdc++ -static-libgcc)
endif()

# Ship the assets/ tree next to jkwinserver.exe too — the in-process shell
# (launcher grid / desktop background) loads assets relative to SDL_GetBasePath.
add_custom_command(TARGET jkwinserver POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_directory
        "${CMAKE_CURRENT_SOURCE_DIR}/assets"
        "$<TARGET_FILE_DIR:jkwinserver>/assets"
)

# ---------------------------------------------------------------------------
# jkchat: Desktop Agent chat window (spec §6.2). Plain Win32 UI —
# deliberately OUTSIDE the JKWindow/SDL system (user constraint; keeps the
# door open for STT later). Links jkcore for the same JKAgentClient stack.
# Windows-only (docs/68 W8 마킹, docs/69 stage-3): raw USER32/GDI calls need
# a direct windows.h port, so the whole target sits out the Linux build.
# ---------------------------------------------------------------------------
if(WIN32)
    add_executable(jkchat WIN32 tools/jkchat/main.cpp)
    target_link_libraries(jkchat PRIVATE jkcore)
    # -municode: wWinMain entry (the app is UTF-16 end-to-end for hangul).
    target_link_options(jkchat PRIVATE -municode -static-libstdc++ -static-libgcc)
endif()

# ---------------------------------------------------------------------------
# jktalk: 단말 채팅 REPL (스펙 2026-10-07-desktop-chat-app §5 — X11 밖 입력 문).
# 폰 Termux 등 X11 밖 단말의 발화를 T1 ChatRouterRoute로 해석해 창 서버에
# JKAgentClient 도구 질의(launch_app 등)로 위임하는 콘솔 CLI — jkctl/jkagentd
# 선준(jkcore 링크, UI 없음). REPL·원컷(--ask)·파이프·--route(서버 무접촉
# 진단) 4모드. wmain(-municode): docs/48 CP949 argv 레슨 — 한국어 발화 UTF-8.
# ---------------------------------------------------------------------------
add_executable(jktalk tools/jktalk/main.cpp)
target_link_libraries(jktalk PRIVATE jkcore)
if(WIN32)
    target_link_options(jktalk PRIVATE -municode -static-libstdc++ -static-libgcc)
endif()

# ---------------------------------------------------------------------------
# jkweb: 폰 웹 채팅 HTTP 서버 (스펙 2026-10-07-desktop-chat-app §5.1 — X11 밖
# 입력 문의 웹 판). 폰 Termux 브라우저가 채팅 페이지(GET /, 단일 HTML 내장,
# 브라우저 native 키보드)를 열고 발화하면 POST /talk로 라우트(T1
# ChatRouterRoute 단일 진실원 — 어휘 2본 금지)해 창 서버에 JKAgentClient 도구
# 질의로 위임하는 콘솔 서버 — jkbridge HTTP 기하 선준(jk::net adapter 양다리,
# winsock은 jkcore PUBLIC이 소유). 서버 미기동 시 정직 500(fail-loud — 이
# 서버는 jkdesktop --server를 기동하지 않는다). wmain(-municode): jktalk의
# docs/48 CP949 argv 레슨 승계.
# ---------------------------------------------------------------------------
add_executable(jkweb tools/jkweb/main.cpp)
target_link_libraries(jkweb PRIVATE jkcore)
if(WIN32)
    target_link_options(jkweb PRIVATE -municode -static-libstdc++ -static-libgcc)
endif()

# jkbridge: phone web gateway (spec docs/superpowers/specs/2026-09-18-jkbridge-design).
# Console HTTP+WebSocket gateway — the phone's browser is the UI; jkbridge is
# a generic relay (JKAgentClient pipe + JKLlmEngine turn runner). LAN + URL
# token; ws2_32 (TCP/WS), bcrypt (token CSPRNG). LAN IP print uses the
# UDP-connect/getsockname trick — no iphlpapi.
add_executable(jkbridge tools/jkbridge/main.cpp)
target_link_libraries(jkbridge PRIVATE jkcore)
# stage-3 task 8: ws2_32/bcrypt are windows-only system libs — unguarded here
# failed the Linux link (stage-2 residual). jkcore PUBLIC-carries bcrypt+ws2_32
# under WIN32 already; the explicit lines stay for the win32 leg.
if(WIN32)
    target_link_libraries(jkbridge PRIVATE ws2_32 bcrypt)
    target_link_options(jkbridge PRIVATE -static-libstdc++ -static-libgcc)
endif()

# M2b trigger-script host: console process, no UI (outside JKWindow/SDL).
# bcrypt: SHA-256 for the script trust model (docs/37 spec, CNG BCrypt).
add_executable(jktriggers tools/jktriggers/main.cpp)
target_link_libraries(jktriggers PRIVATE jkcore)
# stage-3 task 8: bcrypt win32-only (jkcore PUBLIC carries it under WIN32).
if(WIN32)
    target_link_libraries(jktriggers PRIVATE bcrypt)
    target_link_options(jktriggers PRIVATE -static-libstdc++ -static-libgcc)
endif()

# jkctl: 앱→에이전트 원컷 CLI (P4 SDK specs/2026-09-16-p4-sdk-contract §4).
# 콘솔 앱이 에이전트를 호출하는 표준 수단 — notify/agent(서버 쿼리, JKAgentClient)
# + ask(로컬 LLM 원컷, jkchat의 claude 래퍼 관례). wmain: docs/48 CP949 레슨.
# pack/install: miniz 벤더링(zip 배포, third_party/miniz — Explorer/PowerShell이
# 만드는 DEFLATE zip을 읽어야 하므로 zlib 유사 구현 필수) + bcrypt(SHA-256
# trust 선기록, docs/51 §3.4).
add_executable(jkctl tools/jkctl/main.cpp
    third_party/miniz/miniz.c
    third_party/miniz/miniz_zip.c
    third_party/miniz/miniz_tinfl.c
    third_party/miniz/miniz_tdef.c)
target_include_directories(jkctl PRIVATE third_party/miniz)
target_link_libraries(jkctl PRIVATE jkcore)
# stage-3 task 8: bcrypt win32-only (jkcore PUBLIC carries it under WIN32).
if(WIN32)
    target_link_libraries(jkctl PRIVATE bcrypt)
    target_link_options(jkctl PRIVATE -municode -static-libstdc++ -static-libgcc)
endif()

# Pack the trigger bundle: tools/triggers/<name>/ -> apps/triggers/<name>.jkx
# (the packer is jktriggers itself; --pack is offline, never contacts the
# server). Runs in the default build via ALL.
file(GLOB JK_TRIGGER_SOURCES "${CMAKE_SOURCE_DIR}/tools/triggers/*/*")
add_custom_command(OUTPUT "${CMAKE_BINARY_DIR}/apps/triggers/.packed"
    COMMAND "$<TARGET_FILE:jktriggers>" --pack
            "${CMAKE_SOURCE_DIR}/tools/triggers"
            "${CMAKE_BINARY_DIR}/apps/triggers"
    COMMAND ${CMAKE_COMMAND} -E touch "${CMAKE_BINARY_DIR}/apps/triggers/.packed"
    DEPENDS jktriggers ${JK_TRIGGER_SOURCES}
    COMMENT "Packing trigger containers"
    VERBATIM)
add_custom_target(triggers ALL
    DEPENDS "${CMAKE_BINARY_DIR}/apps/triggers/.packed")

if(WIN32)
    # Keep each module self-contained: no libstdc++/libgcc runtime DLLs needed
    # next to the app modules.
    foreach(jkapp_mod jkapp_minesweeper jkapp_tetris jkapp_testwin
                      jkapp_jango jkapp_occ jkapp_pcx jkapp_vector
                      jkapp_iconedit jkapp_recog jkapp_vfont jkapp_vpres
                      jkapp_terminal jkapp_script jkapp_taskbar
                      jkapp_imguidemo jkapp_taskmgr jkapp_vplayer jkapp_clock)
        target_link_options(${jkapp_mod} PRIVATE -static-libstdc++ -static-libgcc)
    endforeach()
endif()

# Ship the assets/ tree next to the executable so SDL_GetBasePath()-relative
# asset paths work regardless of where the exe is launched from.
add_custom_command(TARGET jkdesktop POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_directory
        "${CMAKE_CURRENT_SOURCE_DIR}/assets"
        "$<TARGET_FILE_DIR:jkdesktop>/assets"
)

# Ship the MinGW/SDL runtime DLL closure next to the executable (relink only)
# so a fresh build tree runs without the MSYS bin dirs on PATH. Windows-only
# shipping step (stage-3): SEED_DLLS are PE names and objdump -p walks PE
# import tables — Linux .so resolution needs none of it.
if(WIN32)
get_filename_component(JK_TOOLCHAIN_BIN "${CMAKE_CXX_COMPILER}" DIRECTORY)
find_program(JK_OBJDUMP objdump HINTS "${JK_TOOLCHAIN_BIN}")
if(JK_OBJDUMP)
    add_custom_command(TARGET jkdesktop POST_BUILD
        COMMAND ${CMAKE_COMMAND}
            -DTARGET_FILE="$<TARGET_FILE:jkdesktop>"
            -DDEST_DIR="$<TARGET_FILE_DIR:jkdesktop>"
            -DSEARCH_DIRS="${JK_TOOLCHAIN_BIN}"
            -DSEED_DLLS="SDL2.dll;SDL2_image.dll;SDL2_mixer.dll;avformat-63.dll;avcodec-63.dll;avutil-61.dll;swscale-10.dll;swresample-7.dll"
            -DOBJDUMP="${JK_OBJDUMP}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/CopyRuntimeDlls.cmake"
    )
endif()
endif()

# ---------------------------------------------------------------------------
# Console app staging (앱 커버리지 Task 3 — 설치 트윈). engine/apps/<dir> is
# the single source of truth for console apps (manifest.json + launcher
# twins); the build tree needs a copy next to the exe so the catalog console
# scan (JKLibraryCatalog.cpp — basePath = exe dir) finds it on both
# platforms. Windows staged sampletodo by hand since 2026-09-16; this rule
# replaces the hand copy (copy_if_different is a no-op when identical, so the
# already-staged tree converges without churn). The catalog's spawn key comes
# from the manifest itself ("cmd" on win32 / "cmd_posix" on posix), so the
# staging is deliberately format-blind: ship the whole source dir.
# ---------------------------------------------------------------------------
add_custom_target(console_apps ALL
    COMMAND ${CMAKE_COMMAND} -E make_directory "${CMAKE_BINARY_DIR}/apps/sampletodo"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${CMAKE_SOURCE_DIR}/apps/sampletodo/manifest.json"
        "${CMAKE_SOURCE_DIR}/apps/sampletodo/sampletodo.cmd"
        "${CMAKE_SOURCE_DIR}/apps/sampletodo/sampletodo.sh"
        "${CMAKE_BINARY_DIR}/apps/sampletodo/"
    COMMENT "Staging console apps (sampletodo manifest + .cmd/.sh twins)"
    VERBATIM)

# ---------------------------------------------------------------------------
# .jkx auto-repack (Phase C). Client app code ships INSIDE apps/<app>.jkx
# (MODL entry), so a plain `cmake --build` is not enough after touching app
# sources — the containers must be regenerated. This custom target reruns
# `jkx-pack` whenever the host exe or a module DLL is newer than its package.
# Depends on target names (not files) so Ninja always links exe+DLLs first.
# ---------------------------------------------------------------------------
# Launcher icon art is embedded by jkx-pack at repack time. The packer reads
# assets/ next to the exe (build dir), where the tree is only refreshed by the
# jkdesktop POST_BUILD copy — i.e. never after an icons-only edit. Sync each
# icon into the build tree as an explicit output so icon edits chain into
# repacking (minesweeper uses the launcher_mine prefix).
# Linux v1 exclusion is lifted for the pack host itself (앱 커버리지 확대 1단):
# jkx-pack grew a posix leg (dlopen module loader twin of the 플랜 G2
# RunClientModule leg — main.cpp RunJkxPack), so the auto-repack block is now
# dual-path: CMake emits native separators on both (posix paths here are
# forward-slash ${CMAKE_BINARY_DIR}/apps/... — the drvfs U+F05x warning in the
# availability inventory requires forward separators only, which this form
# satisfies). Only the browser rule stays WIN32-gated: it packs jkapp_browser
# which links libcef.dll, a Windows-only dist (docs/70 §4).
set(JKX_ICON_APPS
    mine tetris testwin jango occ pcx vector iconedit recog vfont vpres
    terminal imguidemo taskmgr vplayer browser scriptdemo passworddemo
    notify shot agentmgr gallery)
set(JKX_ICONS "${CMAKE_BINARY_DIR}/assets/icons")
foreach(icon_app IN LISTS JKX_ICON_APPS)
    foreach(icon_px IN ITEMS 1x 2x)
        set(icon_src "${CMAKE_SOURCE_DIR}/assets/icons/launcher_${icon_app}@${icon_px}.png")
        set(icon_dst "${JKX_ICONS}/launcher_${icon_app}@${icon_px}.png")
        add_custom_command(OUTPUT "${icon_dst}"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different "${icon_src}" "${icon_dst}"
            DEPENDS "${icon_src}"
            COMMENT "Syncing ${icon_dst}"
            VERBATIM)
    endforeach()
endforeach()
add_custom_command(OUTPUT "${CMAKE_BINARY_DIR}/apps/minesweeper.jkx"
    COMMAND "$<TARGET_FILE:jkdesktop>" jkx-pack minesweeper
    DEPENDS jkdesktop jkapp_minesweeper
        "${JKX_ICONS}/launcher_mine@1x.png"
        "${JKX_ICONS}/launcher_mine@2x.png"
    COMMENT "Repacking apps/minesweeper.jkx"
    VERBATIM)
add_custom_command(OUTPUT "${CMAKE_BINARY_DIR}/apps/tetris.jkx"
    COMMAND "$<TARGET_FILE:jkdesktop>" jkx-pack tetris
    DEPENDS jkdesktop jkapp_tetris
        "${JKX_ICONS}/launcher_tetris@1x.png"
        "${JKX_ICONS}/launcher_tetris@2x.png"
    COMMENT "Repacking apps/tetris.jkx"
    VERBATIM)
add_custom_command(OUTPUT "${CMAKE_BINARY_DIR}/apps/testwin.jkx"
    COMMAND "$<TARGET_FILE:jkdesktop>" jkx-pack testwin
    DEPENDS jkdesktop jkapp_testwin
        "${JKX_ICONS}/launcher_testwin@1x.png"
        "${JKX_ICONS}/launcher_testwin@2x.png"
    COMMENT "Repacking apps/testwin.jkx"
    VERBATIM)
add_custom_command(OUTPUT "${CMAKE_BINARY_DIR}/apps/jango.jkx"
    COMMAND "$<TARGET_FILE:jkdesktop>" jkx-pack jango
    DEPENDS jkdesktop jkapp_jango
        "${JKX_ICONS}/launcher_jango@1x.png"
        "${JKX_ICONS}/launcher_jango@2x.png"
    COMMENT "Repacking apps/jango.jkx"
    VERBATIM)
add_custom_command(OUTPUT "${CMAKE_BINARY_DIR}/apps/occ.jkx"
    COMMAND "$<TARGET_FILE:jkdesktop>" jkx-pack occ
    DEPENDS jkdesktop jkapp_occ
        "${JKX_ICONS}/launcher_occ@1x.png"
        "${JKX_ICONS}/launcher_occ@2x.png"
    COMMENT "Repacking apps/occ.jkx"
    VERBATIM)
add_custom_command(OUTPUT "${CMAKE_BINARY_DIR}/apps/pcx.jkx"
    COMMAND "$<TARGET_FILE:jkdesktop>" jkx-pack pcx
    DEPENDS jkdesktop jkapp_pcx
        "${JKX_ICONS}/launcher_pcx@1x.png"
        "${JKX_ICONS}/launcher_pcx@2x.png"
    COMMENT "Repacking apps/pcx.jkx"
    VERBATIM)
add_custom_command(OUTPUT "${CMAKE_BINARY_DIR}/apps/vector.jkx"
    COMMAND "$<TARGET_FILE:jkdesktop>" jkx-pack vector
    DEPENDS jkdesktop jkapp_vector
        "${JKX_ICONS}/launcher_vector@1x.png"
        "${JKX_ICONS}/launcher_vector@2x.png"
    COMMENT "Repacking apps/vector.jkx"
    VERBATIM)
add_custom_command(OUTPUT "${CMAKE_BINARY_DIR}/apps/iconedit.jkx"
    COMMAND "$<TARGET_FILE:jkdesktop>" jkx-pack iconedit
    DEPENDS jkdesktop jkapp_iconedit
        "${JKX_ICONS}/launcher_iconedit@1x.png"
        "${JKX_ICONS}/launcher_iconedit@2x.png"
    COMMENT "Repacking apps/iconedit.jkx"
    VERBATIM)
add_custom_command(OUTPUT "${CMAKE_BINARY_DIR}/apps/recog.jkx"
    COMMAND "$<TARGET_FILE:jkdesktop>" jkx-pack recog
    DEPENDS jkdesktop jkapp_recog
        "${JKX_ICONS}/launcher_recog@1x.png"
        "${JKX_ICONS}/launcher_recog@2x.png"
    COMMENT "Repacking apps/recog.jkx"
    VERBATIM)
add_custom_command(OUTPUT "${CMAKE_BINARY_DIR}/apps/vfont.jkx"
    COMMAND "$<TARGET_FILE:jkdesktop>" jkx-pack vfont
    DEPENDS jkdesktop jkapp_vfont
        "${JKX_ICONS}/launcher_vfont@1x.png"
        "${JKX_ICONS}/launcher_vfont@2x.png"
    COMMENT "Repacking apps/vfont.jkx"
    VERBATIM)
add_custom_command(OUTPUT "${CMAKE_BINARY_DIR}/apps/vpres.jkx"
    COMMAND "$<TARGET_FILE:jkdesktop>" jkx-pack vpres
    DEPENDS jkdesktop jkapp_vpres
        "${JKX_ICONS}/launcher_vpres@1x.png"
        "${JKX_ICONS}/launcher_vpres@2x.png"
    COMMENT "Repacking apps/vpres.jkx"
    VERBATIM)
add_custom_command(OUTPUT "${CMAKE_BINARY_DIR}/apps/terminal.jkx"
    COMMAND "$<TARGET_FILE:jkdesktop>" jkx-pack terminal
    DEPENDS jkdesktop jkapp_terminal
        "${JKX_ICONS}/launcher_terminal@1x.png"
        "${JKX_ICONS}/launcher_terminal@2x.png"
    COMMENT "Repacking apps/terminal.jkx"
    VERBATIM)
add_custom_command(OUTPUT "${CMAKE_BINARY_DIR}/apps/imguidemo.jkx"
    COMMAND "$<TARGET_FILE:jkdesktop>" jkx-pack imguidemo
    DEPENDS jkdesktop jkapp_imguidemo
        "${JKX_ICONS}/launcher_imguidemo@1x.png"
        "${JKX_ICONS}/launcher_imguidemo@2x.png"
    COMMENT "Repacking apps/imguidemo.jkx"
    VERBATIM)
add_custom_command(OUTPUT "${CMAKE_BINARY_DIR}/apps/taskmgr.jkx"
    COMMAND "$<TARGET_FILE:jkdesktop>" jkx-pack taskmgr
    DEPENDS jkdesktop jkapp_taskmgr
        "${JKX_ICONS}/launcher_taskmgr@1x.png"
        "${JKX_ICONS}/launcher_taskmgr@2x.png"
    COMMENT "Repacking apps/taskmgr.jkx"
    VERBATIM)
add_custom_command(OUTPUT "${CMAKE_BINARY_DIR}/apps/vplayer.jkx"
    COMMAND "$<TARGET_FILE:jkdesktop>" jkx-pack vplayer
    DEPENDS jkdesktop jkapp_vplayer
        "${JKX_ICONS}/launcher_vplayer@1x.png"
        "${JKX_ICONS}/launcher_vplayer@2x.png"
    COMMENT "Repacking apps/vplayer.jkx"
    VERBATIM)
add_custom_command(OUTPUT "${CMAKE_BINARY_DIR}/apps/notify.jkx"
    COMMAND "$<TARGET_FILE:jkdesktop>" jkx-pack notify
    DEPENDS jkdesktop jkapp_notify
        "${JKX_ICONS}/launcher_notify@1x.png"
        "${JKX_ICONS}/launcher_notify@2x.png"
    COMMENT "Repacking apps/notify.jkx"
    VERBATIM)
add_custom_command(OUTPUT "${CMAKE_BINARY_DIR}/apps/agentmgr.jkx"
    COMMAND "$<TARGET_FILE:jkdesktop>" jkx-pack agentmgr
    DEPENDS jkdesktop jkapp_agentmgr
        "${JKX_ICONS}/launcher_agentmgr@1x.png"
        "${JKX_ICONS}/launcher_agentmgr@2x.png"
    COMMENT "Repacking apps/agentmgr.jkx"
    VERBATIM)
add_custom_command(OUTPUT "${CMAKE_BINARY_DIR}/apps/snap.jkx"
    COMMAND "$<TARGET_FILE:jkdesktop>" jkx-pack snap
    DEPENDS jkdesktop jkapp_snap
    COMMENT "Repacking apps/snap.jkx"
    VERBATIM)
add_custom_command(OUTPUT "${CMAKE_BINARY_DIR}/apps/settings.jkx"
    COMMAND "$<TARGET_FILE:jkdesktop>" jkx-pack settings
    DEPENDS jkdesktop jkapp_settings
    COMMENT "Repacking apps/settings.jkx"
    VERBATIM)
add_custom_command(OUTPUT "${CMAKE_BINARY_DIR}/apps/notes.jkx"
    COMMAND "$<TARGET_FILE:jkdesktop>" jkx-pack notes
    DEPENDS jkdesktop jkapp_notes
    COMMENT "Repacking apps/notes.jkx"
    VERBATIM)
add_custom_command(OUTPUT "${CMAKE_BINARY_DIR}/apps/files.jkx"
    COMMAND "$<TARGET_FILE:jkdesktop>" jkx-pack files
    DEPENDS jkdesktop jkapp_files
    COMMENT "Repacking apps/files.jkx"
    VERBATIM)
add_custom_command(OUTPUT "${CMAKE_BINARY_DIR}/apps/shot.jkx"
    COMMAND "$<TARGET_FILE:jkdesktop>" jkx-pack shot
    DEPENDS jkdesktop jkapp_shot
        "${JKX_ICONS}/launcher_shot@1x.png"
        "${JKX_ICONS}/launcher_shot@2x.png"
    COMMENT "Repacking apps/shot.jkx"
    VERBATIM)
add_custom_command(OUTPUT "${CMAKE_BINARY_DIR}/apps/gallery.jkx"
    COMMAND "$<TARGET_FILE:jkdesktop>" jkx-pack gallery
    DEPENDS jkdesktop jkapp_gallery
        "${JKX_ICONS}/launcher_gallery@1x.png"
        "${JKX_ICONS}/launcher_gallery@2x.png"
    COMMENT "Repacking apps/gallery.jkx"
    VERBATIM)
add_custom_command(OUTPUT "${CMAKE_BINARY_DIR}/apps/music.jkx"
    COMMAND "$<TARGET_FILE:jkdesktop>" jkx-pack music
    DEPENDS jkdesktop jkapp_music
    COMMENT "Repacking apps/music.jkx"
    VERBATIM)
add_custom_command(OUTPUT "${CMAKE_BINARY_DIR}/apps/styleguide.jkx"
    COMMAND "$<TARGET_FILE:jkdesktop>" jkx-pack styleguide
    DEPENDS jkdesktop jkapp_styleguide
    COMMENT "Repacking apps/styleguide.jkx"
    VERBATIM)
# Browser needs libcef.dll next to jkdesktop.exe at pack time (the packer
# LoadLibraryA's the module), hence the cef_deploy dependency. Windows-only
# (docs/69 stage-3): jkapp_browser/cefosr/cef_deploy are excluded from Linux,
# and a DEPENDS on a vanished target would become a missing-file input that
# hard-fails ninja planning, so the pack rule goes away with them.
if(WIN32)
add_custom_command(OUTPUT "${CMAKE_BINARY_DIR}/apps/browser.jkx"
    COMMAND "$<TARGET_FILE:jkdesktop>" jkx-pack browser
    DEPENDS jkdesktop jkapp_browser cef_deploy
        "${JKX_ICONS}/launcher_browser@1x.png"
        "${JKX_ICONS}/launcher_browser@2x.png"
    COMMENT "Repacking apps/browser.jkx"
    VERBATIM)
endif()
# Script packages: the script source itself is a payload dependency so an
# app.js edit repacks without a rebuild.
add_custom_command(OUTPUT "${CMAKE_BINARY_DIR}/apps/scriptdemo.jkx"
    COMMAND "$<TARGET_FILE:jkdesktop>" jkx-pack scriptdemo
    DEPENDS jkdesktop jkapp_script
        "${CMAKE_SOURCE_DIR}/scripts/apps/scriptdemo/manifest.txt"
        "${CMAKE_SOURCE_DIR}/scripts/apps/scriptdemo/app.js"
        "${JKX_ICONS}/launcher_scriptdemo@1x.png"
        "${JKX_ICONS}/launcher_scriptdemo@2x.png"
    COMMENT "Repacking apps/scriptdemo.jkx"
    VERBATIM)
add_custom_command(OUTPUT "${CMAKE_BINARY_DIR}/apps/passworddemo.jkx"
    COMMAND "$<TARGET_FILE:jkdesktop>" jkx-pack passworddemo
    DEPENDS jkdesktop jkapp_script
        "${CMAKE_SOURCE_DIR}/scripts/apps/passworddemo/manifest.txt"
        "${CMAKE_SOURCE_DIR}/scripts/apps/passworddemo/app.js"
        "${JKX_ICONS}/launcher_passworddemo@1x.png"
        "${JKX_ICONS}/launcher_passworddemo@2x.png"
    COMMENT "Repacking apps/passworddemo.jkx"
    VERBATIM)
# browser.jkx is Windows-only (jkapp_browser excluded on Linux — see the
# jkx-pack block above); the list entry collapses to nothing there.
if(WIN32)
    set(JKX_DEP_BROWSER "${CMAKE_BINARY_DIR}/apps/browser.jkx")
endif()
add_custom_target(jkx_packages ALL
    DEPENDS "${CMAKE_BINARY_DIR}/apps/minesweeper.jkx"
            "${CMAKE_BINARY_DIR}/apps/tetris.jkx"
            "${CMAKE_BINARY_DIR}/apps/testwin.jkx"
            "${CMAKE_BINARY_DIR}/apps/jango.jkx"
            "${CMAKE_BINARY_DIR}/apps/occ.jkx"
            "${CMAKE_BINARY_DIR}/apps/pcx.jkx"
            "${CMAKE_BINARY_DIR}/apps/vector.jkx"
            "${CMAKE_BINARY_DIR}/apps/iconedit.jkx"
            "${CMAKE_BINARY_DIR}/apps/recog.jkx"
            "${CMAKE_BINARY_DIR}/apps/vfont.jkx"
            "${CMAKE_BINARY_DIR}/apps/vpres.jkx"
            "${CMAKE_BINARY_DIR}/apps/terminal.jkx"
            "${CMAKE_BINARY_DIR}/apps/imguidemo.jkx"
            "${CMAKE_BINARY_DIR}/apps/taskmgr.jkx"
            "${CMAKE_BINARY_DIR}/apps/vplayer.jkx"
            "${CMAKE_BINARY_DIR}/apps/notify.jkx"
            "${CMAKE_BINARY_DIR}/apps/snap.jkx"
            "${CMAKE_BINARY_DIR}/apps/shot.jkx"
            "${CMAKE_BINARY_DIR}/apps/gallery.jkx"
            "${CMAKE_BINARY_DIR}/apps/music.jkx"
            "${CMAKE_BINARY_DIR}/apps/styleguide.jkx"
            "${CMAKE_BINARY_DIR}/apps/settings.jkx"
            "${CMAKE_BINARY_DIR}/apps/notes.jkx"
            "${CMAKE_BINARY_DIR}/apps/files.jkx"
            "${CMAKE_BINARY_DIR}/apps/agentmgr.jkx"
            ${JKX_DEP_BROWSER}
            "${CMAKE_BINARY_DIR}/apps/scriptdemo.jkx"
            "${CMAKE_BINARY_DIR}/apps/passworddemo.jkx")
# (end dual-path jkx auto-repack — browser rule above carries the only WIN32
# gate left in this block)
