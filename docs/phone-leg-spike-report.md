# 폰 spatial leg spike 리포트 (#110 T1 — 2026-10-19)

조사 전용 스파이크 — **JKEngine/spatial-player 저장소 무변경·커밋 0·서브에이전트 0**.
질문: 폰(Termux aarch64·clang)에서 audio_core/OpenAL이 실제로 되는가.
폰 주소는 어디에도 기입하지 않는다(자리표시 `PHONE_HOST=<폰>` — runner는
`PHONE_HOST=<폰 IP> bash engine/tmp/t110_spike/t110_phone_leg_spike.sh`로 기동).

## §0 판정

**PHONE-LEG-SPIKE-OK — 3건 전부 원문 PASS.** 폰 leg 배선(=SPATIAL_PLAYER_ROOT 환경
해제)이 성립 근거를 얻었다. 세부:

1. **openal-soft 1.23.1 소스 빌드 aarch64 — 성립** — `CMAKE-CFG-RC=0 SECONDS=12`·
   `BUILD-RC=0 SECONDS=57 TOOL=ninja` (clang 21.1.8·ninja 1.13.2·7코어) ·
   정적 산출 `libopenal.a bytes=2039368 (current ar archive)` ·
   백엔드 원문 `PulseAudio (linked), OpenSL, WaveFile, Null`.
2. **ALC 디바이스 오픈+HRTF — 성립** — `DEVICE-SPEC: OpenAL Soft`·
   `ALC_SOFT_HRTF: PRESENT`·`HRTF: ext=1 applied=1 status=1 err=0x0`·
   `ALC-CLOSE-OK`·무음 3회 연속 `ALTEST-3X-OK: 3/3`. **포크 충돌 원문**:
   `termux-media-player` 병행 재생 중 열림/닫힘/톤 — `ALTEST-CONCURRENT-RC=0`·
   `TONE-START err=0x0`/`TONE-END err=0x0` (OS 믹서 합산 — 상대 스트림과 공존).
3. **audio_core 4소스(wav/decoder/stream_player/spatial) aarch64 — 성립** —
   `SPATIAL-INIT-OK: hrtf=1 connected=1`·`DECODER-OK`(dr_wav/dr_mp3/dr_flac/
   stb_vorbis 경유판)·`STREAM-OPEN-OK`·`SOUND-PROBE-PLAY: playing=1 frame=48000`·
   `SOUND-PROBE-RC=0` · 정적 산출 `libaudio_core.a bytes=422130` (4소스 링크 소비
   수형 — jkapp_music 식) · 4소스 실재생(Positional 모드 전환 포함) 통과.

## §1 Q1 — openal-soft 1.23.1 소스 빌드 (폰 aarch64) 원문

- **전개 방식**: Win `spatial-player/build/_deps/openal-soft-src` 캐시는 x86_64
  빌드 산출과 얽혀 폰 재용 불가 — **tag 1.23.1 체크아웃에서 `git archive` 소스만
  추출→tar-over-ssh 전개**(폰 네트워크 fetch 불요). Win 캐시 원문:
  `git describe --tags` = **`1.23.1`** (commit d3875f333 "Release 1.23.1") ·
  소스 내 `CMakeLists.txt:180-183` = `LIB_MAJOR 1 / MINOR 23 / REVISION 1`.
- **폰 도구 원문**(원문행, t110_logs/t110_res.txt):
  ```
  CC: clang version 21.1.8
  CMAKE: cmake version 4.4.4
  NINJA: 1.13.2
  MAKE: GNU Make 4.4.1
  CORES: 7
  PKG-NDK-SYSROOT: ndk-sysroot/now 29-2 aarch64 [installed,upgradable to: 30]
  PKG-OPENAL: none
  API: 15 / sdk 35
  ```
- **cmake 4 호환 함정(실측)**: openal-soft 1.23.1 `cmake_minimum_required(VERSION
  3.0.2)` → Termux cmake **4.4.4**는 거부. 킷에서 CMake 4 공식 에스케이프 해치
  `set(CMAKE_POLICY_VERSION_MINIMUM 3.5 …)` 적용 → `CMAKE-CFG-RC=0`.
  **T2 배선 시 spatial-player의 FetchContent 경로에도 동일 플래그 필요**(폰 한정).
- **백엔드 원문**(t110_cmake.log 3-5행):
  ```
  -- Building OpenAL with support for the following backends:
  --     PulseAudio (linked), OpenSL, WaveFile, Null
  ```
  — OpenSL ES 백엔드 컴파일+링크 실측(`alc/backends/opensl.cpp` 원문 2회 출현) ·
  `SLES/OpenSLES.h` = `$PREFIX/include`(ndk-sysroot pkg 판정)·
  `libOpenSLES.so` = **`$PREFIX/lib/libOpenSLES.so`**(ndk-sysroot 산출 — 
  Termux 표본 원문 `find_library` 직탑 성공). `/system/lib64/libOpenSLES.so`도
  존재(폴백 후보 2순)·`/system/lib64/libaaudio.so` 존재(1.23.1엔 AAudio 백엔드
  없음 — Oboe만; 표 조사에서는 무사용).
- **빌드 시간 원문**: configure **12s** / ninja **57s** (-j4·102 타깃) — 폰 캐논
  빌드(405-529s) 대비 소량 부가 원가 수형. warning 125건 대부분
  `-Wdeprecated-literal-operator`(alnumeric.h `_i64`/`_u64` — clang 21 노이즈,
  BUILD-RC=0·폰 leg 무장해).
- **산출 원문**:
  ```
  OPENAL-ARTIFACT: …/t110_work/spike-build/openal-build/libopenal.a
  ARTIFACT: …/libopenal.a bytes=2039368
  ARTIFACT-FILE-TYPE: current ar archive  (aarch64 — 폰 크로스검증: 빌드 기기 자체 aarch64)
  ```

## §2 Q2 — ALC 디바이스 오픈+HRTF+포크 충돌 원문

`t110_logs/t110_altest_silent.log` 원문(무음 — alcOpenDevice(nullptr)+컨텍스트
HRTF 속성 요청, alcCapture 없음, 생산 경로(소비 lib만 링크)):
```
DEFAULT-DEVICE: OpenAL Soft
ALL-DEVICES: OpenAL Soft
DEVICE-SPEC: OpenAL Soft
ALC_SOFT_HRTF: PRESENT
HRTF: ext=1 applied=1 status=1 err=0x0
AL-VENDOR: OpenAL Community / AL-RENDERER: OpenAL Soft
AL-VERSION: 1.1 ALSOFT 1.23.1
ALC-CLOSE-OK / ALTEST-OK      (silent·tone 런 rc 둘다 0)
```
- **확장 원문**(ALC-EXTENSIONS): `… ALC_EXT_EFX ALC_EXT_thread_local_context
  ALC_SOFT_loopback ALC_SOFT_reopen_device` — EFX/thread_local/reopen 유효
  (DEVICE LOST 판정 계약과 호환).
- **tone 런**: 0.5s 감쇠 사인 alSourcePlay → `TONE-START err=0x0` →
  `TONE-END state=4116 err=0x0` (4116=AL_PLAYING — 0.75s 대기 후이므로
  **시작 지연 ≥~250ms** 관측점 — §6 concern).
- **안정성**: 무음 오픈 3회 연속 `ALTEST-3X-OK: 3/3` — 열림/닫힘 반복 무성.
- **포크 충돌(백합성) 원문**: `termux-media-player` 병행 재생 중 동일 altest tone
  런 — `ALTEST-CONCURRENT-RC=0`·`TONE-START/TONE-END err=0x0`·
  `ALC-CLOSE-OK` — **OS 믹서 합산 + ALC device steal 없음 실측(1런)**.

## §3 Q3 — audio_core 4소스 컴파일+링크 원문

`t110_sound_probe.log` 원문(소비 수형 — kit/sound_probe.cpp가
wav/decoder/stream_player/spatial 4 TU를 audio_core.a로 링크해 소부):
```
WAV-OK: ch=1 sr=48000 frames=2880000                  ← wav.cpp
SPATIAL-INIT-OK: hrtf=1 connected=1                   ← spatial.cpp (alcOpen+HRTF)
DECODER-OK: ch=1 sr=48000 total=2880000 exact=1       ← decoder.cpp (dr_*/stb 경유)
STREAM-OPEN-OK: mode=0 → set_mode(Positional) 후 play  ← stream_player.cpp
SOUND-PROBE-PLAY: playing=1 frame=48000 err=
SOUND-PROBE-OK            (rc=0)
```
- 정적 산출 원문: `AUDIO_CORE: …/spike-build/libaudio_core.a bytes=422130` —
  `ar`/`llvm-ar` 부재(폰에 binutils 없음)로 OBJCOUNT 라인은 0(fail-closed MISS) —
  대체 증거 = **소비 수형 링크+4 TU 전부 실호출 성공**(링크 산출 원문이 각 TU 존재
  입증 — wav/spatial/decoder/stream_player 각 1행씩 위 원문).
- dr_*/stb_vorbis: decoder.cpp `#include "dr_wav.h"/"dr_mp3.h"/"dr_flac.h"`/
  `#include "stb_vorbis.c"`(third_party) — aarch64 clang 21 경유 실측 통과.

## §4 결론 (3건 — 원문 증거 계류 0)

| 질문 | 판정 | 원문 계류 |
| --- | --- | --- |
| Q1 openal 소스 빌드 폰 | **YES** | cfg 12s + ninja 57s + libopenal.a 2,039,368B |
| Q2 ALC 오픈+HRTF (+포크 충돌) | **YES** | HRTF applied=1 status=1 err=0x0·3/3·병행 rc=0 |
| Q3 audio_core 4소스 aarch64 | **YES** | libaudio_core.a 422,130B + 소비 수형 rc=0 |

**되는 지 — YES. 불가 사유 없음.** fail-closed 근거(오픈 실패 에러 원문)는 이번
런에서 발생하지 않았다(실패 없음 — 원문 부재가 곧 증거).

## §5 T2 배선 제안 (구체 파일/플래그)

- **근본 원칙 유지**: 저장소 무변경 — env `SPATIAL_PLAYER_ROOT` 뱉은 CMake 경로만
  폰에서도 지원하면 된다. #91 라인의 fail-closed 조건(`SPATIAL_PLAYER_ROOT`
  미설정 → vplayer 위임 유지)에 폰은 **설정만**(env 세팅)으로 leg 켜짐.
- **제1안(권장 — 조달 제로)**: #91 계약 그대로 — 폰에서도
  `SPATIAL_PLAYER_ROOT=~/SPATIAL_PLAYER_SRC`(spatial-player 소스 트리 태그
  b6b0786)만 세팅하고 리빌드. 폰 cmake 4 호환 위해 **`CMakeLists.txt` FetchContent
  앞단에 cmake 4 환경 분기 1행**만 필요:
  ```cmake
  if(NOT CMAKE_POLICY_VERSION_MINIMUM AND CMAKE_VERSION VERSION_GREATER_EQUAL 4)
      set(CMAKE_POLICY_VERSION_MINIMUM 3.5 CACHE STRING "" )
  endif()
  ```
  (Win cmake 3.x — 무영향. 실제 조달 소스는 킷 사용법 §7 — tarball 1.23.1 원전.)
- **제2안(폰 조달 — 소스 빌드 비용 제로, 계약 변동)**: `pkg install openal-soft`
  (Termux 표본: **Termux upstream이 `ALSOFT_REQUIRE_OPENSL=ON`로 1.25.2를
  OpenSL 백엔드 정통 빌드 — ndk-sysroot 연계**) — 단 **버전 계약 1.23.1→1.25.2**
  이동 + audio_core가 system shared lib 링크로 바뀜(Win 정적 계약과 등화 깨짐) —
  **판정권 컨트롤러 결정 필요**(제1안 무위험을 권한다).
- **폰 leg 배선 플래그 제안**: `LIBTYPE=STATIC`·`ALSOFT_UTILS/EXAMPLES/TESTS/
  INSTALL/DLOPEN=OFF`(spatial-player 계약 그대로) + 백엔드는 **OpenSL 지정 권장**
  — 폰 실측 기본 디바이스가 "OpenAL Soft" 이름뒤 백엔드가 PulseAudio인지 OpenSL인지
  1런으로 못 가렸고 — 킷에 `ALSOFT_LOGLEVEL=3` 강증거 행을 넣어뒀다(다음 폰 런에서
  실측 원문). 필요시 `alsoft.conf`(XDG)로 `driver=opensl` 고정 — T2 결정.
- **기대 등화**: 폰 캐논 668 유지 + audio_core 산출 검증 게이트(§3 원문 재생성).

## §6 concerns (리턴 사항)

1. **폰 sshd 수명**: 실측 중 폰 sshd가 수십 초간 죽는 관측 2회(스캔/스파이크 사이
   timeout) — Termux 앱 수명/Android 배터리 수명 원장 — 폰 leg T2는 **폰이 살아있는
   창 즉시 런** 필요(재시작은 유저 소유).
2. **기본 백엔드 판별 1런 부족**: 위 §5 — `ALSOFT_LOGLEVEL=3` 강증거를 킷에
   반영했으므로 **다음 폰 런에서 OpenSL vs PulseAudio 확정** 필요(앱 계약상 OpenSL
   또는 AAudio 지향 — PulseAudio가 기본이 되면 alsoft.conf 고정 1행).
3. **TONE-END state=4116(AL_PLAYING) 관측점** — 0.5s 소스가 0.75s 대기 후에도
   재생 표시 → 폰 오디오 시작 지연 ~≥250ms 가능 — 폰 leg의 prefill(200ms) 계약과
   상호작용 — T2에서 지연 실측 원문 보강 권장.
4. **vplayer(SDL audio) 병행 미관측**: 킷의 서버존중 원칙상 vplayer를 임의 기동하지
   않았고(기존 재생 상태도 no-reply — agentctl 읽기전용이지만 폰 서버 응답 MISS),
   `termux-media-player`(Android Media 프레임워크 — 별도 오디오 클라이언트)로
   동형 관측만 수행. **SDL_audio 클라이언트와의 합산은 T2 실재생 런에서 보강**
   (vplayer 위임 재생이 계속 유효한지 = leg 켬의 관찰 원문).
5. **arm-features**: build.log의 CPU extensions 행은 원문 보존(t110_cmake.log) —
   폰 leg 성능(음성 연속성)에 영향 가능 — T2에서 재생 체감 확인 절차(사용자 EYES).

## §7 킷 위치 + 재사용 (engine/tmp — 커밋 없음)

- Win 러너: `I:/progwork/JKENGINE/engine/tmp/t110_spike/t110_phone_leg_spike.sh`
  — `PHONE_HOST=<폰 IP> bash …`로 기동(주소 기본값 없음 — 기입 금지 계약).
- 폰 원문 원천: `I:/progwork/JKENGINE/engine/tmp/t110_spike/out/t110_logs/`
  (`t110_res.txt`·`t110_cmake.log`·`t110_build.log`·`t110_altest_{silent,tone,
  concurrent}.log`·`t110_sound_probe.log`) + 러너 출력 원문
  (`out/t110_remote_run_053013.log`·`out/t110_clean_053135.log`).
- 폰 remote 스크립트: `engine/tmp/t110_spike/kit/remote.sh` — REMNANT 자청산
  (러너가 pull 뒤 `clean` 콜).
- 소비 수형 원문: `kit/CMakeLists.spike.txt`(aarch64 단독 CMake — openal subbuild +
  audio_core 4소스)·`kit/altest.c`(Q2 raw ALC)·`kit/sound_probe.cpp`(Q3 4-TU 링크
  소비). **살아있는 증거**: 동일 킷 WSL x86_64 검증 1런 — `BUILD-RC=0 SECONDS=101`·
  `ALTEST-OK`(HRTF status=1)·`SOUND-PROBE-OK`(playing=1, frame=48000) — 킷 로직
  자체의 이식성 원문(WSL 검증 원가 제로 폰 위험 소각).

## §8 REMNANT

- 폰: `t110_work` + `t110_logs` 전부 청산 — 원문
  `REMNANT-CLEAN-OK: tmp에 t110 잔존 0`·`REMNANT-POST=0 (게이트: 0)` — **hard
  게이트 PASS**.
- Win: `engine/tmp/t110_spike/` (kit+runner+out 원문) — **보존**(T2 재런 즉시
  재사용 원천 — 커밋 없음).
- WSL: `/tmp/t110wsl` 검증 스크레치 청산 — `WSL-REMNANT-0`.
- JKEngine/spatial-player 저장소: **m차이 원문 0**(git status 동일 — 조사 전용
  계약 준수).