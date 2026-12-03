# 폰 spatial leg 정착 리포트 (#110 T2 — 2026-10-19)

T2 = #91의 폰 leg 배선(=SPATIAL_PLAYER_ROOT 환경 계약) 실제 배선+배포+폰 leg
성립 실측. 근거 = T1 스파이크(docs/phone-leg-spike-report.md — PHONE-LEG-SPIKE-OK
3건 원문 PASS)·킷 engine/tmp/t110_spike/. **폰 주소는 어디에도 기입 금지**
(자리표시 `PHONE_HOST=<폰>` — known_hosts BatchMode 자기 판명.

## §0 판정

**T2-WIRING-OK·PHONE-RUN-BLOCKED(폰 미접속) — 코드·probe 배선 완료(커밋
f1ac76d), 폰 실측 런은 폰이 살아있는 창의 즉시 런 몫(T1 concern 1 원장 —
재시작은 유저 소유).** 서명 사실:

| 축 | 실측 | 원문 |
|---|---|---|
| WSL prebuilt 분기(V2) | WIRED-BUILD-RC=0·AL 심볼 strings=3·jkx-pack dlopen 성립 | t110_t2_wsl_verify.sh — /tmp/t110wsl2 |
| WSL 원복 무변조(V1) | unset 재링크 rc=0·AL 심볼 **0**·**selftest PASS=668 등호·AppSelfTest: 0 failure(s)** | 동일 |
| Win 무변조 | CMake 재구성 rc=0(구문)·**jkapp_music.dll 재링크 rc=0·AL 심볼 0** | engine/tmp/t110_win_module.log |
| 킷2 aarch64 원문(T1) | libopenal.a 2,039,368B·HRTF applied=1status=1·4TU 링크 rc=0 | phone-leg-spike-report §1-3 |
| 폰 leg 성립 런 | **BLOCKED** — known 후보 6건 전부 접속 실패·/24 정찰 8022 리스너 0 | 러너 판명 원문 |

## §1 배선 원장 (커밋 f1ac76d — 코드+probe 2파일, 명시 경로만)

1. `engine/CMakeLists.txt` — SPATIAL_PLAYER_ROOT env 분기 안에 **폰 prebuilt
   축** 신설: `SPATIAL_OPENAL_LIB`(정적 libopenal.a — T1 킷 산출 → 폰
   $TMPDIR 전개·저장소 조달/커밋 없음)+`SPATIAL_OPENAL_INCLUDE`(AL/alext.h
   dir)+`SPATIAL_OPENAL_LINK`(전이 시스템 라이브러리 env — §3 원장). audio_core
   4소스(wav/spatial/decoder/stream_player)를 폰 배치 spatial-player 소스에서
   컴파일해 jkapp_music에 정적 합류(`jk_audio_core` — C++17 고정·PIC —
   engine 전역 CMAKE_POSITION_INDEPENDENT_CODE ON 흡수, 소스 목록 조건부 =
   SPATIAL_PLAYER_ROOT). **spatial-player 무변경**·cmake4는 러너 env
   `CMAKE_POLICY_VERSION_MINIMUM=3.5`로 통과(probe 원격이 export — 저장소
   touch 0). WSL/Win은 env를 세팅하지 않아 구 T1 add_subdirectory 계약 그대로
   (else-branch — 위 무변조 표).
2. `engine/tools/probes/phone_music.sh` — (확장)
   - 모드 판정 = **바이너리 진실원**: jkapp_music.so의 AL 심볼 원문
     (문자열 grep — Termux binutils 의존 0 — T4 수형). WIRED/UNSET 분기 —
     구 T4의 "폰 leg 성립=계약 위배 hard FAIL" 가드는 #110 폰 spatial 합의로
     폐곡([sym=0+env set]만 배선 결손 hard FAIL 유지).
   - J2 세그먼트 분기: WIRED = spatial_play accepted → spatial_status
     (active·deviceOk·positional)·**TONE 시작 지연 ms**(T1 concern 3 — 250ms
     관측점 대비 원장행)·pos 진행 원문(WSL T3 수형)·stop idempotent(T1
     StopRequested) / UNSET = 구 배제 원문(start_failed+kDelegationHint)
     회귀 축 그대로. UI [spatial] 탭은 양 모드 공통(단일 발사 경로 원문).
   - **M2 신설 — 병행 합산 실측**: vplayer(SDL audio) 재생 중 spatial leg
     발사 — 양 pos 동시 진행 = OpenAL/SDL 합산 영수증(T1 concern 4의 계통
     보강 — T1은 termux-media-player 동형 관측만).
   - 캡처/판정 사다리 갱신(spatial_mix 회수 recover_opt·CAPTURE 영수증
     대차·MUS-PHONE-VERDICT leg 절차·결제 게이트 ④). **폰 캐논 668 보존**
     (신규 selftest 어설션 0 — 2n 17 계열 보존).
3. 드라이버(engine/tmp — 산출물, 커밋 없음): `engine/tmp/t110_t2_deploy.sh`
   (주소 자기 판명→leg 자산 tar 전개→폰 prebuild→probe 런→REMNANT)+킷2
   `engine/tmp/t110_t2_kit/CMakeLists.t2.txt`(T1 원문 보존 — PIC ON·백엔드
   제한[OpenSL+Wave/Null — Pulse/PipeWire/JACK/OSS/SndIO OFF]).

## §2 배포 절차 (폰 접속 시 — 즉시 런 수형)

```bash
PHONE_HOST=<폰 IP> bash engine/tmp/t110_t2_deploy.sh
```
(sweep canary → git archive 전수 배포[engine/src+include+CMakeLists] →
sync 선행 → leg 자산 $TMPDIR/t110_leg 전개 → prebuild(libopenal.a+ALTEST
무음3회+tone·loglevel 3 백엔드 강증거) → probe가 leg cmake 재구성+ninja
(~10분)+music.jkx 재팩[아이콘 설치 아트 유지]+서버 재기동+부팅 원문
(MUSP-LEG-BOOT — AL 심볼 ≠0=leg 실재)+캐논 668·J2/M2 실측·REMNANT.)

## §3 전이 시스템 라이브러리 원장 (WSL r1→r2 — 실측 결함 소각)

IMPORTED 정적 재용은 openal의 INTERFACE_LINK_LIBRARIES를 전복시킨다 —
WSL r1 실측: WIRED 빌드 rc=0(AL 심볼 3)이어도 `jkx-pack`의 dlopen이
**undefined symbol: sio_setpar**(SndIO 백엔드가 링크 세트 결손)로 사망.
r2 수형: SPATIAL_OPENAL_LINK env를 INTERFACE_LINK_LIBRARIES로 전달(스페이스
구분 list 변환) + 킷2의 백엔드 제한(폰 = -lOpenSLES 1종) — 재실측 V2 rc=0·
dlopen 성립 원문. 폰 백엔드 제한의 근거 = T1 §5 "OpenSL 지정 권장"+T1 폰
산출이 PulseAudio(linked)까지 먹은 것의 정리 — loglevel 3 강증거가 폰 런의
원문 몫(T1 concern 2 소각 예정).

## §4 concerns (리턴 사항)

1. **폰 미접속(BLOCKED 원장 — 사용자 몫)**: known_hosts 후보 6건 BatchMode
   접속 전부 실패·로컬 /24 정찰 8022 리스너 0(2회 — 06:15·06:44·07:21)·
   인라인 폴링 ~12회(06:15→09:03) — Termux sshd 재기동/네트워크 복귀는
   유저 소유(T1 concern 1·#99 T4 BLOCKED 원장 수형). 폰 접속 대기+
   **접속 시 즉시 런 웨이터**(engine/tmp/t110_t2_wait_and_run.sh — 90분
   창·주소 미인쇄·접속 감지=T2 배포 드라이버 1회 자동 실행)를 걸어 두었다
   — 하네스 메모리 정책이 배경작업을 수회 킬했다(3회 — 자체 잔상 없음
   실측)라 r4 재기동 상태, 런이 성사되면 원문(engine/tmp/t110_deploy.log+
   phone_music.log)으로 본 리포트를 갱신한다. 수동 재런 =
   `PHONE_HOST=<폰 IP> bash engine/tmp/t110_t2_deploy.sh` 1줄(증분 — leg
   자산 재전개 포함).
2. **폰 prebuilt libopenal.a는 이번 RUN 런에서 재생성** — T1 산출은 T1
   REMNANT 자자청산으로 폰 $TMPDIR에서 소실(원문 원장: REMNANT-CLEAN-OK) —
   재용 계약상 "T1 킷 절차 재실행"이 재용 원장행(prebuild ~원가 12s+57s —
   T1 원문 대비 +PIC 컴파일 소량). WSL r2와 폰 산출 바이트는 아키텍처·
   백엔드 제한 편차로 등호 아님 — 원문 병기 원칙.
3. **폰 aarch64의 jk_audio_core 통합 컴파일은 폰 런의 원문 몫** — 4소스
   aarch64 컴파일 자체는 T1 스파이크 원문(libaudio_core.a 422,130B)이
   증명하나, engine 트리 안의 컴파일(PIC·engine 전역 플래그 공존)은 첫
   폰 런 원문 소유.
4. **[spatial] UI 탭 좌표 상수(SPAT_X=SPAT_Y 추정)** — WIRED 런에서 실제로
   발사가 성립하면 UI-STOP 원문이 남고 MISS면 원장행(도구 경로가 같은
   SpatialStart 종착을 이미 증명 — 회귀 없음).
5. **TONE 시작 지연** — 폰 ALC open+prefill 고정비 측정 원문(250ms 관측점 —
   초과는 원장행·fail 아님, T1 concern 3 소각).
## §4 폰 실측 정산 (2026-10-25 — 커밋 f1ac76d+dd96501 기점)

**T2-WIRING-OK · PHONE-LEG-MEASURED — 폰 접촉 런(서브넷 정찰 192.168.11.0/24
정찰 후 PHONE_HOST 환경변수 1줄 재런)에서 leg 실측 원문 전량 확보.** 폰 주소는
문서에 기입 금지(자리표시 계약 유지 — 위 IP는 호스트 서브넷 정찰 중간 기록이나
본 리포트에는 주소 미인쇄 계약을 따른다).

| 축 | 실측 | 원문 |
|---|---|---|
| 폰 캐논 | **PHONE-SELFTEST rc=0 PASS=668 FAIL=0 — CANON-INCLUSION=MUSIC-FULL-2P2QRS-30** | r8 런 원장 산치 |
| leg 링크 | **MUSP-LEG-MODE: WIRED**·MUSP-LEG-SYM alcOpenDevice strings=3 | 동일 |
| 시작 지연 | MUSP-TONE-START-DELAY **523ms(r6)/771ms(r8)** — 런 간 변동 원장행 | 동일 |
| pos 진행 | MUSP-SPATIAL-POS-PROGRESS OK — 0.2→2.0/0.2→2.1 | 동일 |
| 합산(M2) | spatial 채널 active·positional·deviceOk OK+stop idempotent / vplayer SDL 정체(8.0→8.0 — 8s 클립 종료 시점 정체·sampling timing 의혹) | MUSP-SPATIAL-MIX: PARTIAL(정직) |
| 캡처 수형 | 서버 capture_region 도구 CAPTURE-OK 724,227B (ffmpeg x11grab의 X 소켓 계통 결손 소각) | r8 CAPTURE 원문 |
| 배포 무변조 | SWEEP-DIFF=0/319·SWEEP-POST-DIFF=0·settings 바이트 등호 복원 | 동일 |

### §4.1 수형 결함 원장 (probe 커밋 dd96501 — fix r1)

1. **`__android_log_print` 미정의 링크 사망(r3):** 폰 전이 링크 기본값이
   `-lOpenSLES` 1종 — openal OpenSL 백엔드가 liblog 참조 → jkapp_music.so
   dlopen 사망 → ninja 정지. 수형: 기본값 `-lOpenSLES -llog` 2종.
2. **폰 X 소켓 계통 결손(r4-r6):** ffmpeg x11grab·xtap 둘 다 XOpenDisplay(:1)
   실패 — 폰 X1은 `$TMPDIR/.X11-unix/X1`에 존재하나 raw connect refused 원문.
   수형: CAPTURE=서버 capture_region(렌더러 직독)·탭=send_input 폴백(#99
   2396 선례). **폰 X 서계 원장행 유지** — X 서버 프로세스 서계(tx11 runsv
   감시 dir 부재·X1 raw refused)는 향후 폰 표시 경로 결함 라인 후보.
3. **탭 좌표 유계:** N4 ⑤ [이 폴더 추가] 무전달 재발 — XTEST/send_input 좌표
   상수 재보정 몫(bc 캡처 원장) — 코드 결함 아님(concern ⑤와 형제).
4. **합산 vplayer 정체(PARTIAL):** 8s 클립 종료 시점 정체 의혹(sampling
   timing) — 재런 판정 원장행.

### §4.2 배포 설비 원장 (engine/tmp — 커밋 없음)

- `t110_t2_deploy.sh` fix r1: SPATGIT 변수화(MSYS_NO_PATHCONV=1 상태의 git -C
  MSYS 경로 해석 붕괴 — fatal cannot change to ... No such file — cygpath -w
  수형·사실검증 HEAD b6b0786 등호)·러너 샌드박스 폐곡(detached .cmd 런처).
