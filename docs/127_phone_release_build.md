# 127. 폰 릴리스 빌드 — 서명·버전·산출 (2026-12-10)

> 그동안 폰 APK는 **debug 서명**(AOSP 기본 키) 사이드로드였다. 이 문서는
> 릴리스 서명 키를 만들고 `assembleRelease` 산출을 고정한 기록이다. 키와
> 비밀번호는 **리포에 절대 커밋하지 않는다**(사내 리포라도 서명 키는 비밀).

## 1. 서명 키

- 키: `engine/android/jkdesktop-apk/keys/jkdesktop-release.jks`
  (RSA 2048, SHA256withRSA, 유효 10,000일, alias `jkdesktop`)
- 비밀번호·경로: `engine/android/jkdesktop-apk/keystore.properties`
- 둘 다 `.gitignore`(141–142행)로 제외. **백업 대상**: 키스토어 + properties를
  함께 보관 — 키를 잃으면 같은 applicationId로 업데이트 설치가 영구 불가.
- 키 생성(이미 있으면 skip):

```bash
/i/progwork/JKENGINE/build/android-sdk/jdk17/bin/keytool.exe -genkeypair -v \
  -keystore keys/jkdesktop-release.jks -alias jkdesktop \
  -keyalg RSA -keysize 2048 -validity 10000 \
  -storepass <from keystore.properties> -keypass <same> \
  -dname "CN=JKEngine Desktop, OU=JKEngine, O=JKEngine, L=Seoul, C=KR"
```

## 2. Gradle 구성 (`app/build.gradle.kts`)

- `keystore.properties`가 있으면 `signingConfigs.create("release")`, 없으면
  release 빌드가 **debug 키로 폴백하며 경고를 인쇄**한다(조용한 폴백 금지).
- `buildTypes.release { isMinifyEnabled = false }` — 난독화는 스크립트/리플렉션
  경계 재검증 후로 이월(지금 켜면 회귀 원인을 가릴 수 있다).
- 버전: `versionCode 2`, `versionName "0.21"` (구 `1`/`spike-0.20`).
- `BUILD_SHA`는 종전대로 BuildConfig에 주입된다(스테일 APK 판별 원존).

## 3. 빌드 명령 (표준 — docs/2026-11-01-unified 계획 원존)

```bash
cd engine/android/jkdesktop-apk
ANDROID_HOME=I:/progwork/JKENGINE/build/android-sdk/sdk \
JAVA_HOME=I:/progwork/JKENGINE/build/android-sdk/jdk17 \
GRADLE_USER_HOME=I:/progwork/JKENGINE/build/android-sdk/gradle-user-home \
CMAKE_BUILD_PARALLEL_LEVEL=1 \
/i/progwork/JKENGINE/build/android-sdk/gradle-8.9/bin/gradle.bat assembleRelease \
  --no-daemon --max-workers=1 -Dorg.gradle.jvmargs=-Xmx1024m \
  -Pkotlin.daemon.jvmargs=-Xmx768m
```

메모리 압박 대응: 16GB 머신에서 병렬 네이티브 빌드가 리퍼에 죽은 이력
(docs/104) — `CMAKE_BUILD_PARALLEL_LEVEL=1`·`--max-workers=1`·1GB JVM 고정.
산출: `app/build/outputs/apk/release/app-release.apk`.

## 4. 설치·검증 (사용자 손 또는 adb)

```bash
adb push app/build/outputs/apk/release/app-release.apk /sdcard/Download/jkdesktop-release.apk
adb shell pm install -r /sdcard/Download/jkdesktop-release.apk
adb shell am start --display 2 -n chang.jkdesktop/.MainActivity
```

- 서명 확인: `apksigner verify --print-certs app-release.apk` (build-tools)
  — CN=JKEngine Desktop, debug 키와 다른 지문.
- 기능 확인 순서: `/shot`(화면 수확) → `/talk` `{"text":"오늘 정리해줘"}` /
  `지난 7일 정리해줘` / `정리 이력` (docs/124) → 갤러리 태그 배지(한국어).
- debug 설치본 위에 release를 덮어쓰려면 **서명이 달라 실패**한다 —
  `adb uninstall chang.jkdesktop` 후 설치(런타임 파일 `state/`, `files/state/`는
  앱 데이터와 함께 삭제되므로 필요한 산출물은 먼저 `adb pull`).

## 5. 실측 (이번 세션, 정직 표기)

- **1차**: `app/build.gradle.kts:12` — Kotlin DSL에서 `java.util.Properties`가
  `java` 확장에 가려져 "Unresolved reference: util". 상단 `import
  java.util.Properties` + `Properties()`로 수정(커밋 대상).
- **2차**: cwd 함정 — gradle는 프로젝트 루트(jkdesktop-apk)에서 실행해야 한다
  (로그: "Directory 'I:\progwork\JKENGINE' does not contain a Gradle build").
  명령에 `cd engine/android/jkdesktop-apk &&`을 붙여 재실행.
- **3차**: 구성 단계에서 **메모리 압박 리퍼가 프로세스를 종료**(시스템 자유
  메모리 334MB/16.7GB). 산출물 없음, 로그 `gradle_release_3.log`는 프리앰블에서
  끝난다. **이 세션에서는 재시도하지 않는다** — 메모리가 회복된 뒤 사용자 판단으로
  아래 명령을 실행한다.

```bash
cd /i/progwork/JKENGINE/engine/android/jkdesktop-apk
ANDROID_HOME=I:/progwork/JKENGINE/build/android-sdk/sdk \
JAVA_HOME=I:/progwork/JKENGINE/build/android-sdk/jdk17 \
GRADLE_USER_HOME=I:/progwork/JKENGINE/build/android-sdk/gradle-user-home \
CMAKE_BUILD_PARALLEL_LEVEL=1 \
/i/progwork/JKENGINE/build/android-sdk/gradle-8.9/bin/gradle.bat assembleRelease \
  --no-daemon --max-workers=1 -Dorg.gradle.jvmargs=-Xmx1024m \
  -Pkotlin.daemon.jvmargs=-Xmx768m; echo RC=$?
```

- 서명 키·properties·버전·gradle 구성은 **커밋됨**(산출 검증만 대기). 빌드가
  성공하면 `apksigner verify --print-certs`로 지문을, 설치 후 `/talk` 세 레그로
  기능을 확인한다(§4 순서).

## 6. 실측 (2026-12-16 — 저메모리 프로필로 빌드 성공)

- `assembleDebug`/`assembleRelease` 모두 성공(저메모리 프로필: Gradle workers=1·
  JVM 896m·lint off·NDK `-O2 -g0`·JKSelfTest `-O1`·llama 프리빌트 strip).
  - `app-release.apk` **61,757,615B**, 서명 `CN=JKEngine Desktop`,
    SHA-256 `7897ae23…83bca`(릴리스 키), versionCode 2 / versionName 0.21.
  - `app-debug.apk` **68,965,712B** — 폰 설치·검증용(아래 서명 문제).
- **설치 함정(실측)**: 기존 폰 설치본은 debug 서명(AOSP 키, 인증서 226b9dcd)이라
  release APK를 덮어쓰면 `INSTALL_FAILED_UPDATE_INCOMPATIBLE`. `pm uninstall -k`로
  데이터를 남겨도 패키지의 기존 서명 레코드가 남아 같은 오류가 난다(run-as도
  불가). 완전 삭제 시 `files/models`(865MB)·`state/chat.json`(API 키)·정리 이력·
  벡터 sidecar가 함께 소실.
- **현재 폰 상태**: 같은 코드의 debug APK(빌드 9, 저메모리·stat 수정 포함)를
  재설치해 데이터를 보존하고 전 기능을 검증했다. release APK는 산출·서명
  검증 완료 상태로 보관 — 서명 전환은 백업/복원 경로(또는 데이터 소실 동의)
  결정 후 진행.

## 7. 서명 전환 데이터 보존 — 외부 백업 1회 복원 (2026-12-18)

- 수형: `jksrv_main.cpp`의 `RestoreBackupIfNeeded()` — 부팅 시(chdir 직후)
  `/storage/emulated/0/Download/jkdesktop-backup/`에 `restore.flag`가 있고
  내부 state가 비어 있으면(새 설치) `state/`·`theme.json`·`models/`를 복원하고
  flag를 `restore.done`으로 소비한다. flag 없는 백업은 무시(사용자가 데이터를
  지운 뒤 옛 백업이 되살아나는 사고 방지). `JK_RESTORE_DIR` env로 경로 변경.
- 전환 절차(실측):
  1. debug 앱에서 백업 생성: `run-as cp -r files/state`, `files/theme.json`,
     `files/models/*.gguf` → `/sdcard/Download/jkdesktop-backup/` + `restore.flag`
     (`appops set chang.jkdesktop MANAGE_EXTERNAL_STORAGE allow` 선행, 865MB
     로컬 복사 7초).
  2. `pm uninstall chang.jkdesktop`(완전 삭제) → release APK 설치(1m25s) →
     `appops set ... MANAGE_EXTERNAL_STORAGE allow` → `am start --display 2`.
  3. 부팅 로그(`/sdcard/Download/jk_srv.err.log` — MainActivity가 8초 간격으로
     `srv.err`를 Downloads로 내보내는 기존 채널): `[restore] fresh install —
     restoring from ...`, `[restore] model ... ec=0` ×2, `[restore] done
     files=118`. `restore.flag` → `restore.done` 확인.
- 릴리스 앱은 비디버그라 run-as 불가 — 로그는 위 Downloads 사본과 `/shot/latest`
  로만 확인한다(둘 다 릴리스 빌드에서 동작).
- 같은 release 서명 유지 중 증분 업데이트는 `adb install -r`로 데이터 보존.
- **폰 실측 상태(2026-12-18)**: release 설치·복원 완료 확인. 폰이 잠금(Doze)
  상태여서 화면·`/talk` 라이브 확인은 잠금 해제 후로 대기.

## 8. 2026-12-18 오후 — 릴리스 빌드 메모리 리퍼 중단 (정직)

- release_9(02:19 완료, 5m, SUCCESS)를 폰에 `install -r`(같은 릴리스 서명,
  데이터 보존)로 설치 완료 — 포함: 백업 복원 훅, 벡터 야간 배치(게이트 재확인·
  질의 임베딩 `MediaQuery.semantic`·하이브리드 RRF), 설정 앱 하루 정리 이력,
  저메모리/`jkFullOpt` 빌드 스위치.
- 그 후 `orch_status`(및 `day_summary_history` 최종 반영) 포함 재빌드
  release_10은 네이티브 컴파일(02:30~31 libjkc/libjkdesk — 심볼 확인)까지
  진행 후 APK 패키징 단계에서 **시스템 메모리 리퍼가 프로세스를 종료**했다.
  산출물 `app-release.apk` 없음(산출 디렉터리 정리됨). 시스템 규칙상 자동
  재시도하지 않았고, 메모리 회복 후 사용자 지시로 `assembleRelease` 1회 재실행
  (명령은 §3). 변경된 네이티브 오브젝트는 남아 있어 증분 빌드로 짧게 끝난다.

## 9. 2026-12-19 — release_10 빌드·설치·실기기 확인 (잔여 닫힘)

- **빌드**: PC 여유 메모리 4.5GB에서 §3 명령 재실행 → 증분 **2m53s SUCCESS**.
  `app-release.apk` 61,767,723B, 서명 `CN=JKEngine Desktop` SHA-256
  `7897ae23…83bca`(릴리스 키), versionCode 2 / versionName 0.21.
  `classes.dex`의 `BUILD_SHA=32912be1`, `libjkdesk.so`/`libjkc.so`에
  `orch_status`·`day_summary_history` 문자열 확인.
- **설치 함정**: `/sdcard/Download`에서 `pm install -r`이 실패(FUSE context
  `u:object_r:fuse:s0`를 system_server가 못 읽음) → `/data/local/tmp`로 push
  후 `pm install -r` **Success**(`lastUpdateTime 2026-12-19 13:25:20`, 데이터
  보존, 서명 동일 릴리스).
- **실기기**: mDNS 재발견(192.168.11.107) → `adb forward tcp:18091 tcp:8091`
  → `am start --display 2` → pid 23506, logcat `BUILD_SHA=32912be1`.
  `/shot` 캡처 = 런처 20셀+태스크바+시계 정상, `/talk` `"정리 이력"` →
  `kind=DaySummaryHistory`(기존 이력 1건 반환), FATAL 0.
- **함정**: Git Bash curl에서 `MSYS_NO_PATHCONV=1`과 POSIX 경로 `/i/...`를
  함께 쓰면 `--data-binary @`가 빈 몸통이 된다("빈 발화입니다." 400) →
  `I:/progwork/...` Windows 경로를 쓴다.
- 잔여: cloud LLM 턴(오늘/지난 7일 정리)은 이번 세션에서 미실측. 930MB 백업은
  `/sdcard/Download/jkdesktop-backup`에 유지(삭제 가능).

## 10. 2026-12-19 — release_11 (배율 창/컬럼·orch_run 포함) 폰 반영

- 빌드: PC 여유 6.5GB에서 `assembleRelease` **4m41s SUCCESS** —
  `app-release.apk` 61,787,263B, 서명 `7897ae23…`(릴리스 키 동일),
  `classes.dex` BUILD_SHA=**257a1e84**, `libjkdesk.so`에 `orch_run` 포함.
- 설치: `/data/local/tmp` push(242s) + `pm install -r` Success
  (`lastUpdateTime 2026-12-19 14:25:14`, 데이터 보존).
- 실기기 검증:
  - logcat `BUILD_SHA=257a1e84`·FATAL 0, `/talk "정리 이력"` →
    `DaySummaryHistory`(기존 이력 보존 원문).
  - exported log(`/sdcard/Download/jk_srv.err.log`) — `media: vectors loaded 51`,
    `[qembed] text llama-server pid=28495 port=18092 model_dir=models/`
    (release_10에서 확인한 벡터·질의 임베딩 스택이 재기동 후에도 유지).
  - **배율 창 실측**: 폰 settings.json `text.font_scale=1.5` 명시 상태에서
    `/talk "갤러리 열어줘"` → `/shot` 캡처에서 갤러리 창이 720x560→**1080x840**
    (1.5배)로 커지고 칩·검색창·버튼·글자가 함께 커져 표시됨(docs/130 §8 실기기 확인).

## 11. 2026-12-20 — release_12 (병렬 오케스트레이션·MCP 노출 포함)

- 빌드: `assembleRelease` 6m41s SUCCESS — `app-release.apk` 61,797,483B,
  서명 `7897ae23…` 동일, `classes.dex` BUILD_SHA=**d07f73e0**(`orch_run` 포함).
- 설치: `/data/local/tmp` push(66s) + `pm install -r` Success
  (`lastUpdateTime 2026-12-20 17:30:46`, 데이터 보존).
- 실기기: logcat `BUILD_SHA=d07f73e0`·FATAL 0, `/talk "갤러리 열어줘"` →
  `Launch gallery` ok, `/shot`에서 1.5배 배율 갤러리(1080x840) 유지 확인.
  exported log — `media: vectors loaded 177`(전일 51 → 177, sidecar 지속·증가),
  `[qembed] text llama-server pid=19877 port=18092 model_dir=models/`.

## 12. 2026-12-20 밤 — release_14/15/16 (앱 완성도·디자인 시스템 정리분)

- **release_14**(`de68abf4`): 지뢰찾기·테트리스 ImGui 재작성, 시계 수형,
  스크립트 모듈 셀 제외, 테트리스 next 미리보기·작업표시줄 라벨 픽셀 blit 포함.
  폰 `/shot`: 새 지뢰찾기(지뢰/시간 칩·초급/중급/고급·격자)·새 테트리스(점수/
  레벨/최고·다음 패널) 렌더, 작업표시줄 아이콘+"지뢰찾기"/"테트리스" 라벨 확인.
  **발견**: 테트리스 하단이 화면 밖(클라 자기 리사이즈가 좌상단 유지).
- **release_15**(`a41b03ee`): `window_resize` 후 작업 영역 안으로 위치 클램프
  — 폰 테트리스가 화면 안에 들어와 하단 조작 버튼 표시 확인. **부수 발견**:
  classic 테마에서 widgetFace==appClearBg라 비활성 버튼 면이 배경에 묻힘.
- **release_16**(`bb8bb5a3`): 버튼을 카드/표면 파생 면+1px 테두리로 보강(지뢰·
  테트리스·시계), ImGui 스타일 스택 팝 순서 수형. 폰 `/shot` 최종 확인 —
  테트리스 조작 버튼 5종 테두리 표시·일시정지/새 게임 정상.
- 참고: 폰 테마는 `classic`(Win95 팔레트) — 새 UI는 디자인 시스템 토큰이라
  설정에서 `dark`/`light`로 바꾸면 현대 팔레트로 표시된다.

## 13. 2026-12-21 — release_17 (앱 간 통신 R1+R2+R3·잔여 소각분)

- **빌드**: §3 저메모리 명령으로 `assembleRelease` **5m40s SUCCESS** —
  `app-release.apk` **61,910,373B**, 서명 동일(릴리스 키), `classes.dex`
  `BUILD_SHA=3f69ad99`, `libjkdesk.so`에 `app_open_platform` 심볼 확인.
  포함: 시스템 대화상자(`jkapp_sysdlg`)·`app_call`·`app_open`+intents(갤러리
  image/*·음악 audio/*·vplayer video/*)·메모/갤러리 파괴 조작 서버 대화상자
  적용·Android 플랫폼 브리지(브라우저/영상 JNI 훅).
- **설치**: mDNS 무선 adb(디바이스 2항목 중 `..._adb-tls-connect._tcp` 사용)
  → `/data/local/tmp/jkdesktop-release-17.apk` push(4.7s) → `pm install -r`
  **Success**(데이터 보존, 릴리스 서명 유지).
- **실기기**: `am start --display 2 -n chang.jkdesktop/.MainActivity` →
  pid 27721, logcat `BUILD_SHA=3f69ad99`, FATAL 0. `adb forward tcp:18091
  tcp:8091` → `GET /shot/latest` 200(1,050,218B) 캡처에서 런처·작업표시줄·
  테트리스 창 정상(기존 상태 보존). `GET /shot` 단독은 404(엔드포인트는
  `/shot/latest`) — 부기.

## 14. 2026-12-21 오후 — release_18 (모달 시스템 대화상자·최대화 강제 렌더·메모 입력줄 수형)

- **빌드**: 1차 `assembleRelease` 5m21s SUCCESS → 커밋 `c9f12428` 뒤 SHA
  반영 재빌드 증분 1m15s SUCCESS — `app-release.apk` **61,912,297B**,
  `classes.dex` `BUILD_SHA=c9f12428`, `libjkdesk.so`에 `modal_blocked` 확인.
- **포함**: 시스템 대화상자 모달 배치(요청자 창 중앙·최상단, 요청자 입력/
  포커스/`send_input` 차단 `modal_blocked`, 크기조정 후 재중앙), SizeChanged
  후 1프레임 강제 렌더 + ImGui 리바인드 훅 Init 재등록, 메모 하단 입력줄
  폭 수형(콤보 고정 폭·입력 남은 폭·추가/새로고침 항상 표시).
- **설치·실기기**: `/data/local/tmp` push(5.3s)·`pm install -r` Success →
  `am start --display 2` → logcat `BUILD_SHA=c9f12428`. 폰 `/shot`에서 메모
  창 하단 `범용` 콤보·입력란·`추가`·`새로고침` 모두 표시 확인, 최대화 후에도
  탭·목록·하단 입력줄 정상 렌더 확인(1차 release_18 동일 코드에서 최대화
  캡처). PC 셀프테스트 **1,206 PASS** 0 failure.

## 15. 2026-12-22 — release_19 (한글 IME 조합 입력 지연 수형)

- **빌드**: `assembleRelease` 4m37s SUCCESS — `app-release.apk` **61,912,281B**,
  `BUILD_SHA=819412e7`, `libjkdesk.so`에 pending-input 훅 심볼 확인.
- **포함**: ImGui trickle 입력 큐 잔여 조회 훅(`JKImguiRebind`/`JKImguiHooks`/
  `imgui_impl_jkwindow` `InputEventsQueue`) + 클라 렌더 게이트가 잔여 큐가
  빌 때까지 후속 프레임을 이어 렌더 — Android 한글 IME `setComposingText`가
  보내는 백스페이스+문자 배치가 다음 입력/5초 폴링까지 큐에 묶이던 지연의
  구조 수형(docs/132).
- **설치·실기기**: `/data/local/tmp` push·`pm install -r` Success →
  `am start --display 2` → logcat `BUILD_SHA=819412e7`, `/talk "메모 열어줘"`
  실행·`/shot` 정상. 셀프테스트 **1,207 PASS** 0 failure(rebind-3/4 포함).

## 16. 2026-12-22 — release_20..23 (타이틀 바 재설계·제목 글자 수형)

- **release_20**(`b211c1e9`): 타이틀 바 재설계(밴드 40/터치 48·버튼 32/40·최소화
  추가·서버 공통 크롬·창 제목) 1차 빌드 — 폰에서 제목이 "왼뺨"처럼 깨짐 확인.
- **release_21/22**(`babef781`/`b6dd0238` 코드 `e6b26dec`): 서버 텍스트를 Unicode
  코드포인트 직접(`DrawUnicodeGlyph`)으로 바꿔 PC 에서는 "메모" 정상, 폰은
  제목이 아예 안 보임 — `ResolveDesktopFontPath`가 Android 에서 SECCJK
  (파일은 열리지만 cmap 공백)를 골라 Init은 성공하나 글리프가 0.
- **release_23**(`001dfa47`): Android 서버 텍스트 폰트 후보 순서를 명시 설정 →
  OneUISansKR-VF(한글 cmap) → 플랫폼 기본/SECCJK로 고치고 DroidSans를 ASCII
  보조 체인으로. `app-release.apk` **61,921,077B**, `BUILD_SHA=001dfa47`,
  `pm install -r` Success·`am start --display 2`. 폰 `/shot` 실측:
  - 메모 창 타이틀 제목 "메모" 정상 표시(밴드 48px·버튼 40px).
  - `input mouse -d 2 tap`으로 최소화(1458,186) → list_windows minimized:true →
    작업표시줄 복원 → minimized:false, 최대화(1502,186) → 1920x1024 실동작 확인.
  - 최대화 캡처에서도 타이틀 "메모"·[최소화][최대화/복원][닫기] 정상 렌더.

## 17. 2026-12-23 — release_24 (에이전트 관리자 공용 대화상자 적용분)

- **빌드**: `assembleRelease` 4m48s SUCCESS — `app-release.apk` **61,923,337B**,
  `BUILD_SHA=c41cdad7`. 포함: 에이전트 관리자 권한 변경·신뢰 해지 확인을 서버
  소유 `system_dialog`로 대체(docs/131 §6.3), 타이틀 바 재설계·제목 글자 수형·
  한글 IME 수형 포함.
- **설치**: `/data/local/tmp` push(38.4s)·`pm install -r` Success →
  `am start --display 2` 기동. (폰 화면 실측은 release_23 타이틀 바 검증 승계;
  release_24 차이는 AgentMgr 대화상자뿐.)

## 18. 2026-12-23 — release_25 (레거시 JKDC 6앱 디자인 시스템 전환분)

- **빌드**: §3 저메모리 명령으로 `assembleRelease` **2m28s SUCCESS** —
  `app-release.apk` **61,978,113B**, SHA-256
  `2008bfb9…f471a538d9`(파일 해시; 서명 지문은 release_24와 동일 키).
  `classes.dex` `BUILD_SHA=a4805bd1`, APK 내
  `lib/arm64-v8a/libjkapp_{iconedit,recog,vector,pcx,jango,occ}.so` 6종이
  모두 새 ImGui 구현 마커(`##iconedit` 등)를 포함함을 zip 검사로 확인.
- **포함**: 아이콘 편집기·벡터·인식·JANGO·OCC·PCX 뷰어의 테마 토큰/ImGui/
  UI 키트 전환(docs/116 §18). 모듈 CMake는 레거시 UI 소스를 제거하고
  `imgui`를 링크한다.
- **폰 반영**: 빌드 시점에 adb 무선 디버깅 기기가 연결돼 있지 않아
  (`adb devices` 0대, `_adb-tls-connect._tcp` resolve 실패) **설치·실기기
  확인은 미완**. APK는
  `engine/android/jkdesktop-apk/app/build/outputs/apk/release/app-release.apk`에
  산출됨 — 기기 연결 후 `adb push /data/local/tmp` → `pm install -r` →
  `am start --display 2 -n chang.jkdesktop/.MainActivity`.
- **PC 게이트**: 전체 `cmake --build engine/build -j3` RC=0(168/168),
  `jkdesktop.exe test` **1,208 PASS 0 failure**. 격리 서버 캡처로 6개 앱
  렌더 확인 + OCC 목표 추가 모달, PCX 잘못된 경로 오류 배너(모달 내) 실측.

## 19. 2026-12-23 — release_26 (디자인 시스템 6앱 소소한 후속 정리분)

- **빌드**: §3 저메모리 명령으로 `assembleRelease` **6m15s SUCCESS** —
  `app-release.apk` **61,978,693B**, SHA-256
  `ba91af42…6f33e74a`, `classes.dex` `BUILD_SHA=b4d71861`.
- **포함**: 벡터 창 리사이즈 제어점 비율 보존, PCX 열기 모달 자동 포커스·
  경로 프리필·Enter 열기·미사용 상태 제거, JANGO 비밀번호/검색 모달 Enter 제출.
- **PC 게이트**: incremental full build RC=0, 셀프테스트 **1,208 PASS 0 failure**.
- **폰 반영(2026-12-23, 무선 디버깅 연결 후)**: `adb push` → `pm install -r`
  `Success`(lastUpdateTime 07:57:31), `am start --display 2` 기동(pid 20518),
  서버 로그(`files/jk_srv.err.log`) 폰트/모델 초기화 확인. `/talk`로 6개 앱
  (iconedit·occ·jango·vector·recog·pcx) 모두 Launch `{"ok":true}` 확인,
  `/shot` 캡처로 아이콘 편집기·OCC·JANGO·PCX 화면과 작업표시줄 6개 창 버튼
  (한글 라벨·아이콘) 렌더 확인. PCX 빈 상태 모달 입력 자동 포커스 확인.

## 20. 2026-12-23 — release_27 (JANGO/OCC 데이터 계층 분리분)

- **빌드**: `assembleRelease` **5m50s SUCCESS** — `app-release.apk`
  **61,908,553B**(release_26 대비 약 70KB 감소), SHA-256
  `9354ea22…6ee1c82b`, `classes.dex` `BUILD_SHA=6f974bff`.
- **포함**: JANGO/OCC 모듈에서 레거시 UI 소스 제거 — 데이터 매니저를
  `Equip24Data.cpp`·`EquipData.cpp`·`InsaData.cpp`·`OccData.cpp`로 분리하고
  ImGui 모듈은 데이터 TU만 링크. APK 내 `libjkapp_jango.so` 171,688B·
  `libjkapp_occ.so` 128,144B로 축소.
- **폰 반영**: 무선 adb 연결 상태에서 `pm install -r` Success, 기동 후
  `/talk`로 JANGO·OCC 실행 `{"ok":true}`, `/shot`에서 두 창(한글 UI·지도)
  및 작업표시줄 라벨 렌더 확인.
- **PC 게이트**: 전체 `cmake --build engine/build -j3` RC=0(213/213),
  셀프테스트 **1,208 PASS 0 failure**.

## 21. 2026-12-23 — release_30 (공용 대화상자 확장·ACTION_VIEW 브리지·vfont/vpres ImGui)

- **빌드**: §3 저메모리 명령 `assembleRelease` **2m44s SUCCESS** —
  `app-release.apk` **61,927,537B**, SHA-256
  `3d349e2b…0bb517fb`, `classes.dex` `BUILD_SHA=3b4cfa35`.
  (release_28 `ff3261c9` = 음악·알림 대화상자, release_29 `d6f6eafd` =
  ACTION_VIEW+vfont/vpres 전환 빌드는 모두 성공, 본 빌드가 VFT 대문자 폴백
  수리 포함 최종본.)
- **포함**:
  - 음악 폴더 제거/태그 저장, 알림 기록 지우기 → 서버 소유 공용 대화상자
    (docs/131 §6.4).
  - Android generic `ACTION_VIEW` 브리지: `JkOpenWithView` JNI + `ViewLauncher`
    + `FileProvider` (docs/131 §6.5).
  - vfont/vpres 클라 모듈을 `ui::ImGuiDrawBackend` 기반 디자인 시스템 ImGui로
    전환 + Android 대문자 `.VFT` 폴백 수리.
- **PC 게이트**: 전체 빌드 RC=0(325 targets), 셀프테스트 **1,208 PASS 0 failure**.
- **폰 반영**: `pm install -r` Success, `/talk`로 vfont·vpres 실행 `{"ok":true}`,
  `/shot`에서 두 창(그리기 캔버스·글리프 "I92Run 장기석"·작업표시줄 V폰트/
  프레젠) 렌더 확인.

## 22. 2026-12-24 — release_31 (서버 제목 자연 자간 수정분)

- **빌드**: `assembleRelease` **5m38s SUCCESS** — `app-release.apk`
  **61,928,097B**, SHA-256 `f1977ee9…bef8e0165`, `classes.dex`
  `BUILD_SHA=bebf2a78`.
- **포함**: 서버 크롬 제목/승인 배너/배지 텍스트를 고정 셀 전진(한글 24px)이
  아니라 `JKTextAtlas::GlyphAdvance`(폰트 자연 전진×스케일)로 배치 — Android
  OneUI VF의 em 높이 클램프(실제 전진 ~15px) 때문에 생기던 "아 이 콘  편 집 기"
  과대 자간 소멸. Windows 제목도 자연 자간으로 정렬.
- **PC 게이트**: 전체 빌드 RC=0(152 targets incremental), 셀프테스트
  **1,208 PASS 0 failure**; 캡처에서 "아이콘 편집기" 정상 자간 확인.
- **폰 반영**: `pm install -r` Success, `/talk`로 아이콘 편집기 실행, `/shot`에서
  제목 "아이콘 편집기" 자연 자간 렌더 확인.

## 23. 2026-12-24 — release_32 (DeX 자유창 설정·구두 파이프라인 점검분)

- **빌드**: `assembleRelease` **12m58s SUCCESS** —
  `app-release.apk` **61,932,261B**, SHA-256
  `44a93c7a…5d80fa21`, `classes.dex` `BUILD_SHA=343d9dfd`.
- **DeX 자유창 옵트인**: 서버 부팅이 `JK_WINDOW_DEX_FREEFORM` env 또는
  `state/settings.json`의 `jk.window_dex_freeform`(점 표기/중첩 `jk` 객체)을
  읽어 풀스크린 요청을 건너뛴다. `settings_read`/`settings_set`에 키 노출
  (원자적 쓰기·타 키 원문 보존, 재시작 적용), Android 설정 앱 '디스플레이'
  섹션 체크박스 추가.
  - PC 실측: `settings_set` `{"applied":{"jk.window_dex_freeform":1},
    "note":"applies_on_restart"}` → `settings_read` value=1, 기존
    `gallery.dirs`/`text`/`audio`/`retention` 키 보존 확인.
  - 폰 실측: 시작 로그 `phone fit-to-display 1920x1080` +
    `[jkdesk] Dex fullscreen requested` + `fit-scale ... equal` 확인, 설정
    앱 캡처에서 '디스플레이 / DeX 자유창 모드 (재시작 적용)' 표시 확인.
- **구두 파이프라인 점검**:
  - `/voice` 개시 `{"ok":true,"kind":"Voice"}` + logcat `voice: listening start`
    확인(RECORD_AUDIO 부여 후 code=9 권한 오류 소거, 무발화 타임아웃 code=7).
  - `/talk` 타이핑 표면은 AppTool을 안내문으로만 처리하고 `X-JK-Voice: 1`
    표면은 실제 `app_tool`을 전송함을 원문 대조 확인(`정지` → 타이핑 안내문 vs
    구두 `vplayer` `player_not_open` 응답). 구두 표면 Launch
    `{"text":"아이콘 열어줘"}` → `{"ok":true,"app":"iconedit"}` 확인.
  - `HttpPostTalk` 응답을 4096B 루프로 전체 수취하도록 수정(512B 1회 recv
    절단으로 긴 안내/오류 JSON의 TTS reply 파서가 조용히 실패하던 잠재 결함).
  - 실제 마이크 발화 종단은 사람 목소리 입력이 필요해 미실시(개시·라우팅·
    앱 실행 경로까지 실측).
- **PC 게이트**: 전체 빌드 RC=0, 셀프테스트 **1,208 PASS 0 failure**.

## 24. 2026-12-25 — release_33 (음악 폴더 힌트 Android 문구 수정분)

- **빌드**: `assembleRelease` **3m45s SUCCESS** — `app-release.apk`
  **61,932,269B**, SHA-256 `50486d1e…18591f0869`, `classes.dex`
  `BUILD_SHA=384f4e74`.
- **포함**: Android 음악 [폴더 관리] 경로 입력 힌트가 데스크톱 예시
  `D:/음악`으로 보이던 문제를 플랫폼 분기로 수정 —
  `__ANDROID__`에서는 `/storage/emulated/0/Music` 표시(데스크톱은 기존 유지).
- **PC 게이트**: 빌드 RC=0, 셀프테스트 **1,208 PASS 0 failure**; 폰 설치·기동 확인.

## 25. 2026-12-25 — release_34 (앱 내부 확인 모달 회귀·시스템 대화상자 화면 중앙)

- **빌드**: `assembleRelease` **6m19s SUCCESS** — `app-release.apk`
  **61,932,829B**, SHA-256 `52855f7f…826ad25a`, `classes.dex`
  `BUILD_SHA=a3da48cf`. 폰 설치·기동 Success.
- **포함**:
  - `ui::ConfirmModal` 신설(JKUIKit) — 별도 창 없이 앱 표면 안에 그려지고
    앱 영역에 클립되는 확인 모달.
  - 음악 폴더 제거/태그 저장, 알림 기록 지우기 → 앱 내부 ConfirmModal로
    회귀(서버 `system_dialog` 별도 창 제거). 도구 경로는 직접 유지.
  - 서버 소유 공용 시스템 대화상자는 작업 영역(화면) 중앙 배치로 수정
    (`CenterDialogRect` 요청 창 위치 무시; selftest 108-5 갱신).
  - 부수 수형: 알림 앱이 서버 크롬 밴드 아래에서 시작하지 않아 헤더 버튼이
    타이틀바에 가리고 입력 이벤트에 프레임 더티가 없던 문제 수정.
- **PC 실측**: 알림 앱 캡처로 앱 내부 모달(빨강 지우기/취소) 표시·확인 후
  `notify_history.json` `{"entries":[]}` 및 제목 배지 소멸 확인. 셀프테스트
  **1,208 PASS 0 failure**.

## 26. 2026-12-25 — release_35 (전 앱 확인 모달 앱 내부 클립 마감)

- **빌드**: `assembleRelease` **2m40s SUCCESS** — `app-release.apk`
  **61,934,081B**, SHA-256 `98e14f79…3d3df5`, `classes.dex`
  `BUILD_SHA=dec87933`. 폰 설치·기동 Success.
- **포함**: 남아 있던 메모(삭제), 갤러리(삭제/휴지통 비우기), 에이전트
  관리자(권한 변경/신뢰 해지) 확인도 `ui::ConfirmModal`로 전환 — 앱 영역 밖으로
  나가지 않고 앱 표면 안에 클립되는 모달. 이로써 앱 기능 확인은 전부 앱 내부
  모달이고, 서버 소유 `system_dialog`는 시스템 수준 전용(화면 중앙)이 된다.
- **PC 게이트**: 전체 빌드 RC=0, 셀프테스트 **1,208 PASS 0 failure**.

## 27. 2026-12-25 — release_36 (확인 창 시스템 대화상자 회귀·화면 중앙)

- **빌드**: `assembleRelease` **3m26s SUCCESS** — `app-release.apk`
  **61,932,213B**, SHA-256 `cddcc1db…b58e4d447`, `classes.dex`
  `BUILD_SHA=bc39aea5`. 폰 설치·기동 Success.
- **정정 반영**: 사용자 확인 — "확인 창은 앱 영역 밖으로 나가도 되고
  클립되면 안 된다". 앱 내부 ConfirmModal(§25)을 되돌리고 음악·알림·메모·
  갤러리·에이전트 관리자의 파괴 확인을 서버 소유 `system_dialog` 별도 창으로
  복원(앱 표면에 클립되지 않음, 화면/작업 영역 중앙 배치).
- **유지 수형**: `CenterDialogRect` 화면 중앙(selftest 108-5), 음악 Android
  경로 힌트, 알림 크롬 밴드 오프셋·입력 이벤트 프레임 더티.
- **PC 게이트**: 전체 빌드 RC=0, 셀프테스트 **1,208 PASS 0 failure**.
