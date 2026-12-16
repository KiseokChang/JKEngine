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
