# 131. 앱 간 통신 검토 — Android·iOS·Windows·macOS·Linux·Tizen 비교와 JKDesktop 설계 권고

작성 2026-12-21. 사용자 요청: "안드로이드나 다른 OS의 앱간 통신을 검토해줘요"
(+ 앞선 질문: "앱간 통신·메시지 박스 공통" 진행 상황).

> 정직 표기 — 조사 방법: Android 공식 문서(intents-and-filters)와 D-Bus
> freedesktop 위키 원문을 확인했고, 그 외 OS 항목은 공개 API 지식 기반
> 정리다(버전별 제약은 릴리스마다 바뀌므로 구현 착수 시 공식 문서 재확인
> 필요). Tizen docs 사이트는 SPA라 본문 추출 실패 — 내용은 API 지식 기반.
> 사용자가 공유한 Gemini 대화 링크는 Google 로그인을 요구해 열람하지
> 못했다(내용 미반영).

## 0. 요약 (판단 3줄)

1. **JKDesktop은 이미 OS 패턴의 절반을 갖고 있다** — 서버 중재형 앱 도구
   허브(`app_tool`, docs/58) = 명시적 호출, 에이전트 이벤트 버스 = 시그널/
   브로드캐스트, `launch_app`/위임 = 실행·핸드오프, 권한 매트릭스·승인·감사
   = 샌드박스 경계. 다만 **호출의 주체가 에이전트(브로커)뿐이고 일반 앱은
   다른 앱을 호출할 수 없다**.
2. **OS들이 공통으로 가진데 JKDesktop에 없는 축**: ①앱이 앱을 겨냥하는
   **명시적 메시지 호출**(Android explicit intent / D-Bus method call /
   Tizen app control), ②**암시적 라우팅**(operation + URI + MIME 필터 선언
   → 서버가 대상 선택), ③**비동기 결과의 앱-대-앱 반송**(오늘 만든
   `DeferredReply` 큐가 그대로 재사용 가능), ④**앱 공통 메시지/확인 UI 부품**
   (docs/116 D2 `ui::Confirm` — 설계만 있고 미구현).
3. **권고**: 서버 중재 모델은 유지하되(보안·감사·권한 단일원) 3단계로
   확장 — (R1) 공용 확인/메시지 UI 부품, (R2) 앱→앱 명시 호출 도구
   (`app_call`, 지연 응답·권한·감사), (R3) operation/URI/MIME 선언형 암시
   라우팅(`open_uri`/`app_send`). 1차 범위는 사용자 결정(§5).

---

## 1. OS별 앱 간 통신 모델

### 1.1 Android — Intent(명시/암시) + 컴포넌트 4종 + 권한 경계

- **Intent = 메시지 객체**. 용도 3종: Activity 시작(`startActivity`,
  결과는 `startActivityForResult`/Activity Result API), Service 시작
  (백그라운드 작업 — 최신 버전은 JobScheduler·Foreground Service 제약),
  Broadcast(다수 수신자), Bound Service(Binder/AIDL — 클라이언트-서버
  인터페이스).
- **명시적 Intent**: 대상 컴포넌트 이름(package/class)을 지정.
  앱 내부 또는 계약으로 아는 대상.
- **암시적 Intent**: action + category + data(URI/MIME)를 적으면 시스템이
  **intent-filter를 매니페스트에 선언한 앱**을 찾아 연결. 여러 앱이 맞으면
  선택기(chooser). 공식 문서 확인: "Intent는 다른 앱 구성요소에서 작업을
  요청하는 데 사용할 수 있는 메시지 객체".
- **발견/가시성(Android 11+)**: 패키지 가시성이 제한 — 다른 앱을 보려면
  `<queries>`/`<intent>` 선언. 암시적 호출은 시스템 라우팅을 받지만
  query·resolve 결과는 선언 범위 안에서만 보인다.
- **보안 경계**: `android:exported`(컴포넌트 노출), 런타임 권한, Android 8+
  **백그라운드 암시적 브로드캐스트 제한**(명시·예외 목록만), Android 14+
  런타임 등록 수신자의 `RECEIVER_NOT_EXPORTED`/`RECEIVER_EXPORTED` 명시,
  Android 12+ PendingIntent mutability 플래그.
- **공유/딥링크**: share/send intent, App Links(검증된 https 도메인),
  custom URI scheme, FileProvider(ContentProvider로 파일 URI 공개).
- **교훈**: ①명시(대상 지정)와 암시(계약 매칭)를 둘 다 둔다 ②수신자는
  **매니페스트 선언**으로 발견된다 ③호출 인자와 결과가 1급 ④암시적
  브로드캐스트는 남용되기 쉬워 OS가 뒤늦게 제한했다 ⑤노출·가시성·권한은
  프레임워크가 경계에서 강제한다.

### 1.2 iOS / macOS — 샌드박스 경계와 명시적 공유 표면

- **iOS(강한 샌드박스)**: 앱 간 직접 IPC는 사실상 불가. 허용된 표면만:
  - **URL scheme**(`openURL`/`UIApplicationDelegate` — 앱 간 소량 데이터),
    **Universal Links**(https + apple-app-site-association)
  - **Share/Action/App Extensions**(시스템 선택기 경유 — 공유·편집 확장)
  - **App Groups**(같은 팀 개발 앱 컨테이너 공유), Keychain access groups
  - **App Intents**(iOS 16+, Siri/단축어 — OS가 중재하는 명시 호출)
  - XPC는 iOS에서 앱 간 공개 API 아님(내부 프레임워크/확장 경계)
- **macOS**: **XPC**(launchd 서비스·Mach 기반, 코드 서명/entitlement로
  신뢰), **Apple Events**(스크립팅/NSAppleScript), **Distributed
  Notifications**(레거시 브로드캐스트), URL scheme/NSUserActivity(Handoff),
  App Groups(샌드박스).
- **교훈**: ①샌드박스 OS는 일반 IPC를 막고 **선언된 표면(URL/확장/그룹)만**
  연다 ②OS 중재자(시스템 선택기/Shortcuts)가 라우팅과 사용자 동의를
  소유한다 ③데이터 공유와 코드 호출을 분리한다.

### 1.3 Windows — 느슨한 IPC + 패키지(UWP)의 capability 계층

- **Win32 클래식**: COM/OLE(local server 등록, Running Object Table),
  **WM_COPYDATA**(창 간 동기 메시지), named pipe, `RegisterWindowMessage`,
  DDE, 파일 연관/URI 스킴(`ShellExecute`), 클립보드.
- **WinRT/UWP(패키지 앱)**: **URI/Protocol activation**(커스텀 스킴을
  매니페스트에 선언 → 다른 앱이 `LaunchUriAsync`), **App Service**
  (`AppServiceConnection`, 패키지 패밀리 이름 + 서비스 이름, `appService`
  capability 선언), Share contract, 파일/URI picker(브로커 경유 — 샌드박스
  파일 접근).
- **교훈**: ①비패키지는 전통적으로 자유롭지만 UAC/무결성 수준 경계가
  있다 ②패키지 앱은 capability 선언이 호출 조건 ③URI activation은 OS
  전반의 공통 명시/암시 겸용 진입점.

### 1.4 Linux 데스크톱 — D-Bus(표준 버스) + XDG

- **D-Bus**(freedesktop 확인): 앱 간 통신을 위한 메시지 버스. **system
  버스**(하드웨어/프린터 등 시스템 이벤트)와 **세션 버스**(사용자 앱 간)
  두 데몬. 애플리케이션은 서비스 이름(well-known name)·오브젝트 경로·
  인터페이스로 **method 호출(동기/비동기, 반환값)/signal(브로드캐스트)/
  property**를 주고받는다. introspection XML, 서비스 활성화(on-demand
  launch), 버스 정책 XML로 허용/거부, 샌드박스 앱은 `xdg-desktop-portal`
  경유(파일 선택·URI 열기 중재).
- **그 밖**: `.desktop` 엔트리 + MIME 타입(`xdg-open`/`xdg-mime`)으로
  파일/URI 핸들러 라우팅, Wayland는 앱 간 전역 소켓 없음.
- **교훈**: ①버스가 **서비스 레지스트리·라우팅·활성화·정책**을 한 곳에서
  제공(우리 서버와 가장 가까운 모델) ②method/reply(유향)와 signal(무향)을
  구분 ③샌드박스는 portal(중재 브로커)로 보완.

### 1.5 Tizen — App Control(의도와 동형) + Data Control·Message Port

- **App Control**(`app_control` API): Android Intent와 동형.
  - **operation** 문자열(`http://tizen.org/appcontrol/operation/view`,
    `share`, `pick`, `create_content`, `send_text`, `default` 등) +
    **URI + MIME + extra data**.
  - **명시적**: 대상 앱 ID 지정. **암시적**: operation/MIME/URI로 매칭 —
    수신 앱은 매니페스트 `<app-control>`로 선언.
  - 호출 `app_control_send_launch_request`(+결과 콜백), 앱 실행 서비스가
    레지스트리·실행 중개. Web/.NET에도 대응 API.
- **Data Control**: SQLite 계열 데이터를 provider/consumer로 공유(매니페스트
  권한 선언).
- **Message Port**: 로컬 포트 등록 + 신뢰된 원격 앱 간 메시지(기기 내
  앱→앱 메시지).
- **Application Service**: UI 없는 서비스 앱을 호출·이벤트 콜백으로 구동.
- **교훈**: 모바일 OS의 intent 모델을 셸/서비스/데이터까지 일관되게
  확장. 사용자(삼성/타이젠 현업) 관점에서 **JKDesktop의 app_tool을
  operation/URI/MIME 어휘로 확장**하면 Android·Tizen 양쪽 습관과 정합.

### 1.6 한눈 비교

| 축 | Android | iOS/macOS | Windows | Linux | Tizen | JKDesktop 현행 |
|---|---|---|---|---|---|---|
| 명시 호출 | explicit Intent(ComponentName) | App Intents/XPC(macOS) | COM/app service/URI | D-Bus method(서비스명) | App Control(app id) | `app_tool`(에이전트 경유만) |
| 암시 호출 | implicit Intent(action+data+MIME 필터) | URL scheme/Universal Link | URI activation/MIME | D-Bus 이름·xdg MIME | App Control(operation+MIME) | **없음** |
| 발견/선언 | 매니페스트 intent-filter + `<queries>` | Info.plist/entitlement/AASA | 매니페스트 capability | 버스 이름/introspection | `<app-control>` 매니페스트 | `AgentToolRegister`(런타임) |
| 결과 반송 | Activity Result | completion/URL callback | async/await·AppService reply | D-Bus reply | launch_request callback | `AgentToolResult`(reqId) — 앱 발신 불가 |
| 브로드캐스트 | Broadcast(암시 제한) | Distributed Notifications(mac) | WM_* / 등록 메시지 | D-Bus signal | 이벤트/메시지 포트 | `AgentEventSubscribe`/`publish_event` |
| 데이터 공유 | ContentProvider/FileProvider | App Groups/확장 | 클립보드/파일 피커 | portal/파일 | Data Control | `files_*`·`file_open`(문서 허브) |
| 보안 경계 | exported·권한·가시성 | 샌드박스·entitlement | UAC/IL·capability | 버스 정책·portal | 매니페스트 권한 | 권한 매트릭스·승인 ask·receipts |
| 활성화 | 시스템이 컴포넌트 기동 | OS 중재 | ShellExecute/activation | D-Bus 서비스 활성화 | app control 레지스트리 | `launch_app`(수동) |

---

## 2. JKDesktop 현행 대응 — 있는 것과 빠진 것

### 2.1 있는 것 (실측 근거)

- **서버 중재 구조**: 모든 클라가 창 서버 파이프(unix 소켓/네임드 파이프)에
  연결, 서버가 클라이언트 테이블·권한·감사 소유 (`engine/src/server/`).
- **명시적 도구 허브**: `AgentToolRegister`/`AgentToolCall`/
  `AgentToolResult` 3메시지 + 서버 게이트 + 3단 권한 키(`app_tool.<app>.<tool>`
  > `<app>` > `app_tool`) + 승인 파이프라인. MCP 동적 tools/list로 노출
  (`jkagentd`). 등록 앱: vplayer, music(spatial), filedlg, minesweeper(act/
  snapshot), workshop script. 실사용: 음악 → vplayer 위임, 갤러리 →
  `file_open`(filedlg).
- **이벤트 버스**: `AgentEventSubscribe` + `publish_event`(주제 상한·레이트
  리밋) + 서버 내부 이벤트(`window.created/destroyed/focused`,
  `media.changed/thumb_ready`, `file.open_result`, `agent.approval_request`
  등). 구독자: 채팅·알림·트리거.
- **실행/활성화**: `launch_app`(중복 창 포커스 수형 2026-12-07), 최소화/
  복원, `file_open` 대화상자, 알림 센터(`agent.notify`).
- **오늘의 자산**: `DeferredReply` 큐 + 워커 스레드(orch_run, 2026-12-19) —
  **비동기 호출 응답을 나중에 요청자에게 회송하는 배관**이 이미 있다.
  `orch_run`은 셸 파이프라인 실행 + MCP 노출까지.

### 2.2 빠진 것 (OS 비교에서 드러남)

1. **앱 발신 호출 불가**: `app_tool`은 에이전트/브로커(AgentQuery)가
   호출하는 경로. 일반 창 앱이 "다른 앱 도구를 부른다"는 1급 API가 없다
   (`JKClientApplication`에 호출 헬퍼·결과 수신 API 없음).
2. **암시적 라우팅 없음**: operation/URI/MIME 필터 선언·매칭이 없다.
   파일→뷰어(이미지 갤러리·영상 vplayer), 브라우저 링크→앱, 공유하기 같은
   라우팅은 앱마다 하드코딩(위임)이다.
3. **수신 계약의 선언 계층**: 도구 이름/스키마만 있고 "어떤 콘텐츠를
   받을 수 있는가"(MIME/URI/operation) 선언이 없다.
4. **앱 공통 메시지/확인 UI 부품**: docs/116 D2 `ui::Confirm` 설계만 있고
   미구현. ImGui 앱에는 공용 다이얼로그가 없고(2단 확인 버튼 + D1 Banner가
   현 관례), 레거시 `JKMessageBox`(JKDC)만 구형 앱에 남아 있다.
5. **활성화 결합**: `app_tool`은 대상 앱이 이미 실행·등록되어 있어야
   한다(미실행 = `unknown_app_tool`). Android/Tizen/D-Bus는 필요 시
   시스템이 대상 앱을 기동(launch-on-demand)한다. (`launch_app`은 별도 호출.)

---

## 3. 설계 권고안

원칙: **서버 중재 유지**(권한·승인·감사·수명의 단일원 — 이미 확립된 구조).
새 소켓/버스를 만들지 않고 기존 파이프·도구 허브·이벤트 버스·지연 응답
큐를 확장한다.

### R1. 공용 확인/메시지 UI 부품 (docs/116 D2 이행)

- `include/ui/JKDialog.h`(ImGui, 테마 토큰): `ui::ConfirmDialog` — 제목/본문
  /[주 동작][취소], 기본 포커스=취소, Enter/Esc, 10-foot 치수(버튼 ≥44px),
  호출 앱 **창 안 오버레이**(오늘 지뢰찾기/테트리스 오버레이와 같은 기법 —
  프로세스 분리 앱에서 서버 전역 모달은 소유/포커스 계약이 비싸다).
- 결과 통보는 기존 `ui::Banner`(D1)와 역할 분리: Banner=결과, Dialog=결정.
- 적용: 파괴 동작이 있는 앱(알림 전체 지우기, 메모 삭제, AgentMgr 권한/
  신뢰, 음악 태그 덮어쓰기, 라이브러리·파일 위험 동작) — 기존 2단 확인은
  유지해도 무방(규약에 "확인 방식은 Dialog 또는 2단" 명시).
- 레거시 `JKMessageBox`는 구형 JKDC 앱용으로 유지하되 새 앱은 사용 금지.
- UI 키트 앱·프로브 게이트(docs/120 §7) 절차 동일.

### R2. 앱→앱 명시 호출 — `app_call` (explicit intent)

- **신규 서버 도구(앱 발신)**: 클라 API `JKClientApplication::CallApp
  (targetApp, tool, argsJson, callback)` → 서버 `app_call` 처리.
  - `args`: `{app, tool, args, timeoutMs?}`. 서버는 `app_tool`과 같은 3단
    게이트 + **호출자 식별**(출발 앱)로 `app_call.<src>.<dst>` 권한 키(없으면
    `app_call` 전역, 기본 ask 또는 allow — 사용자 결정).
  - 중계는 기존 `AgentToolCall` → 대상 앱 `AgentToolResult`. 결과는 오늘
    만든 **`DeferredReply` 큐**로 발신 앱 연결에 회송(deferred 응답 패턴
    재사용). 타임아웃 = 기존 10s 규약.
  - 감사 = receipts/use_journal에 src→dst 기록.
- **실행 중 조건**: 1차는 대상 미실행 = `app_not_running` 즉답(fail-closed).
  자동 기동은 R3와 함께 사용자 결정(§5 Q3).

### R3. 암시 라우팅 — `operation`/URI/MIME 필터

- `AgentToolRegister`에 선택 블록 추가:
  `"intents":[{"operation":"view","mime":["image/*","video/*"],"uriPrefix":"file://"}, ...]`
  (Android intent-filter / Tizen app-control 매니페스트의 대응물).
- 서버 도구 `app_open`(또는 에이전트 `open_uri`): `{uri, mime?, operation?}` →
  등록된 필터 매칭 → 후보 1 = 자동 호출, 복수 = `ambiguous`+후보(기존
  app_tool 자기교정 규약) 또는 choose 이벤트.
- 매칭 우선순위: 명시 URI 스킴 > MIME 정확 > MIME 와일드카드 > operation
  기본. 동점은 등록 순/창 포커스.
- 용례: 파일/갤러리 → 영상(vplayer·폰 VideoPlayerActivity), 이미지 →
  갤러리, 문서 → 터미널/외부, 브라우저 링크, 채팅의 "열어줘".
- 폰 플랫폼 브리지: 엔진 앱이 없으면 기존 JNI 훅(`JkPlayVideo`,
  `BrowserActivity` OPEN_BROWSER, `JkVideoCommand`)으로 위임 — Android
  Intent와 같은 어휘(`view`+MIME)를 유지해 TV·폰 동작이 갈리지 않게.

### R4. 이벤트 버스의 주제 계약 (기존 확장)

- `app.<name>.<event>` 주제 네임스페이스 + 페이로드 JSON 스키마를 앱 등록 시
  선언. 구독 필터(접두/정규식)는 트리거 선례 승계.
- 암시 브로드캐스트 남용 제한(Android 8 교훈): 주제 구독은 명시 등록 앱만,
  레이트 리밋은 기존 publish 예산 유지, 민감 이벤트는 권한 키.

### R5. 보안·감사 체크리스트

- 호출자 식별(연결 id → 앱 키: 2026-12-20 `spawnedAppByPid_`/WindowList.app
  재사용), 대상 노출(`app_call`/`intents` 선언), 승인 ask 파이프라인,
  receipts 기록, 타임아웃, 페이로드 크기 상한(기존 256KiB args 규약),
  fail-closed 기본값.

### R6. 단계 배치

1. **1차(작음)**: R1 공용 Dialog 부품 + 2~3개 앱 적용 + UI 키트/probe.
2. **2차(중간)**: R2 `app_call`(명시 호출, DeferredReply 재사용, 권한·감사,
   클라 헬퍼, 셀프테스트·프로브).
3. **3차(큼)**: R3 필터 선언 + `app_open` 라우팅 + 폰/플랫폼 브리지 매핑.

---

## 4. 위험·트레이드오프

- **호출 루프/재진입**: 앱 A→B→A 상호 호출 — 깊이 상한(예: 4)·호출자
  스택 추적 필요.
- **지연 응답 수명**: 발신 앱이 먼저 종료/리사이즈 — 기존 연결 id 회송
  규약으로 안전하게 버린다(orch_run 선례).
- **암시 라우팅 모호성**: 다중 후보 = ambiguous 규약(임의 선택 금지 — 기존
  app_tool 자기교정 정합).
- **과잉 설계**: v1은 도구 호출(app_tool) 재사용만으로 명시 호출 충분 —
  URI/MIME 필터는 실제 라우팅 수요(파일→뷰어 등)가 확인된 뒤 R3로.

## 5. 결정 질문 (사용자 몫)

- **Q1 시작 범위**: (a) R1 공용 메시지/확인 UI 부품만 / (b) R1+R2 명시
  `app_call` / (c) R1+R2+R3 암시 라우팅까지.
- **Q2 앱→앱 호출 권한**: 기본 allow(창 앱 간 신뢰) vs 기본 ask(승인 스트립)
  vs 앱별 키(`app_call.<src>.<dst>`).
- **Q3 미실행 대상**: 즉시 `app_not_running` 오류 vs 자동 실행 후 전달
  (Android/Tizen 방식 — 스폰 지연·실패 처리가 추가됨).
- **Q4 공용 Dialog의 형태**: 앱 창 내 오버레이(권고 — 프로세스 독립, 테마
  토큰, 10-foot) vs 서버 소유 별도 창.

---
관련: docs/58(app_tool hub), docs/107(ruflo — 자체 코어 선택), docs/111
(데스크톱 OS 전략), docs/116 §3(D1 Banner·D2 Confirm), docs/120(디자인
시스템), docs/125·§8(오케스트레이션·DeferredReply), docs/129·130(배율),
docs/114(세션 정산).

## 6. 사용자 결정 및 구현 (2026-12-21 — R1+R2+R3 전부)

> 사용자 결정: ①범위 = **c (R1+R2+R3)** ②`app_call` 기본 권한 = **allow**
> ③미실행 대상 = **오류(자동 실행은 상위 레이어)** ④공용 대화상자 =
> **서버 소유 별도 창(System call)**.

### R1. 서버 소유 시스템 대화상자 (모듈 `sysdlg`)

- 서버 도구 `system_dialog`: `args {title?, message, buttons?}` (message ≤1024,
  buttons 1..4개 각 ≤32 — 미지정 = `["확인"]`). 단일 슬롯 — 사용 중 =
  `dialog_busy`, 스폰 실패 = `spawn_failed`. 요청자 쿼리를 파킹하고
  `SpawnClient("sysdlg:<json>")`로 별도 창을 띄운다.
- 모듈 `jkapp_sysdlg`: `--sysdlg` 경로(main.cpp, filedlg 동형), chromeless +
  ImGui 디자인 토큰 카드 — 제목/자동 줄바꿈 본문/버튼(우측 정렬, index 0 =
  액센트·Enter, Esc = 마지막). 파라미터는 `system_dialog_params`(1회),
  결과는 `system_dialog_result {request, choice}` → 서버가 원 요청자에게
  `{"ok":true,"choice":N,"button":"..."}` 회송. 메시지 길이에 따라 높이를
  window_resize로 조정. 서버 크롬 X/만료(600s) → 원 요청자에
  `dialog_closed`/`dialog_timeout` 회수 + 잔존 창 Close.
- 창 목록·작업표시줄 제외(`sysdlg:` 스폰 키 — capture overlay와 같은 내부
  표면 분류), Android 런처 모듈 셀 제외.
- 실측(PC 격리 서버): `system_dialog` → 창 생성(480x180)·캡처 정상 카드 →
  `send_input` Enter → agentctl 회신 `{"ok":true,"choice":0,"button":"삭제"}`·
  창 소멸.

### R2. 앱→앱 명시 호출 `app_call`

- 서버 도구 `app_call`: `args {app, tool, args?}`. 호출자 앱 키 =
  `ClientAppKeyUnsafe`(스폰 pid 맵 + posix `/proc` 보완·제어 연결 = "agent").
  권한 3단 키 `app_call.<src>.<dst>` > `app_call.<src>` > `app_call`
  (allow/ask/deny; 기본 **allow** — deny = `permission_denied`, ask = 승인
  파킹 kind `app_call`). 기존 `app_tool` 중계를 합성 요청 재진입으로 재사용
  — 게이트·후보 선정·ambiguous·지연 응답(AgentToolResult) 전부 동일 경로.
  미실행 대상 = 기존 `unknown_app_tool` 오류(자동 실행 없음 — 사용자 결정).
- 승인 해소(`approve`)는 app_call/app_open 공용 — pendingApprovals_ 루프
  밖(erase 후)에서 원 요청자에게 재중계(이터레이터 안전).
- 실측: `app_call minesweeper snapshot` → 보드 JSON(result 봉투),
  permissions `app_call=deny` → `permission_denied`, 미지 tool →
  `unknown_app_tool`.

### R3. 암시 라우팅 `app_open` + intents 필터

- `AgentToolRegister` 선택 `intents` 블록(≤16): `[{operation, tool, mime[]?,
  uriPrefix[]?}]` — `include/server/JKAppIntents.h`의 순수 `IntentMatchScore`
  (operation 일치 필수, MIME 정확 2/와일드 1, URI 접두 +2, operation 전용 = 1).
  파싱 실패 = 등록 전체 거부(`bad_intents`, cursor 선례).
- 서버 도구 `app_open`: `args {uri?, mime?, operation?("view"), data?}` ≥1개
  필수. 등록 매니페스트의 필터 최고 점수 1개 → 해당 앱 도구를 `args{
  uri, mime, operation, data?}`로 중계(app_tool 합성 재진입, windowId 직행).
  동점 복수 = `ambiguous`+후보, 0 = `no_handler`, 권한 `app_open`
  (allow/ask/deny 기본 allow). 클라 헬퍼 `SendAppCallAsync`/
  `SendAppOpenAsync` 추가.
- 첫 소비자: vplayer — `intents=[{operation:"view", mime:["video/*"],
  tool:"open"}]` 선언, open 도구가 `uri`(file:// 제거)를 경로로 수용.
- 실측: vplayer 미기동 → `no_handler`; 기동 후 `app_open view video/mp4` →
  vplayer open `{"accepted":true}`; `image/png` → `no_handler`.

### 게이트·정산

- 권한 매트릭스 48행(app_call·app_open·system_dialog 추가), 셀프테스트
  108-3a(48행)·108-4(인텐트 매칭) 포함 **1,208 PASS 0 failure**.
- 잔여: R3 플랫폼 브리지(폰에서 엔진 핸들러 부재 시 Android 인텐트/JNI 훅
  위임)·다른 앱들의 intents 선언 확장(파일→갤러리/영상 등)·system_dialog
  호출 앱 헬퍼(클라 API)와 공용 앱 적용(파괴 조작)·폰 APK 반영.

### 6.1 잔여 소각 (2026-12-21 같은 날)

- **클라 시스템 대화상자 헬퍼** — `JKClientSurface::SendSystemDialogAsync`
  (title/message/buttons JSON 배열 원문). 적용: **메모** 코멘트·백로그 삭제
  (2단 버튼 확인 제거 → 서버 대화상자 `["삭제","취소"]`, choice 0만
  `notes_write del`), **갤러리** 선택 삭제/휴지통 비우기(2단 확인 제거 →
  `["삭제","취소"]` / `["비우기","취소"]`, 요청 시점 대상 스냅샷, 응답은
  `PollAgentReply`로 `PumpDialogReply`가 소화, 대화상자 오류는 Banner).
- **intents 확장** — vplayer `video/*`→`open`(기존), **music**
  `audio/*`→`spatial_play`(인자 `uri` 수용, `file://` 제거), **gallery**
  `image/*`→`open`(전체 보기; 현재 필터/검색에 없으면 전체 목록 재조회 후
  스냅샷 도착 시 열기, 실패는 Banner). 세 앱 모두 선언 파싱은 기존
  `HandleToolRegister` intents 경로 공용.
- **폰 플랫폼 브리지** — `app_open` 매칭 0일 때 `__ANDROID__`에서만 JNI 훅
  위임: http/https URI → `JkStartBrowserActivity`(브라우저), video MIME 또는
  영상 확장자(로컬 경로) → `JkPlayVideo`. 응답
  `{"ok":true,"via":"platform","handler":"browser"|"video"}`. `app_open`
  권한(deny/ask) 승계 — ask는 `app_open_platform` 파킹 후 승인 시 재시도.
  데스크톱은 훅 부재로 기존 `no_handler` 유지.
- **실측(PC 격리 서버, 빌드 RC=0·셀프테스트 1,203 PASS 0 failure)**:
  gallery 기동 후 `app_open view image/png` → `{"ok":true,"windowId":4,
  "result":{"accepted":true,"id":"1"}}`; music 기동 후 `audio/mpeg` →
  `result.accepted:true`; vplayer 미기동 `video/mp4` → `no_handler`.
- **폰 반영**: release_17(아래 docs/127 §13).

### 6.2 모달 피드백·메모 최대화 수형 (2026-12-21 오후)

- **사용자 피드백**: ①"메시지창은 이전 창 위에 모달로 떠야 하는 거 아닌가요?"
  ②"메모 앱도 최대화만 하면 화면 다 날아가네요"(이전 설정 최대화=회색 수형의
  재발 의심).
- **모달 수형** — `include/server/JKDialogRect.h`의 순수 `CenterDialogRect`
  (요청자 창 중앙·작업 영역 클램프, selftest 108-5a/b/c). `system_dialog_params`
  수락 시·대화상자 자기 리사이즈(`window_resize`) 후 `PlaceSystemDialogModal`이
  요청자 레이어 중앙에 배치하고 최상단 포커스. 대화상자 활성 동안:
  - `HandleSDLEvent` 마우스 게이트가 요청자 창(+크롬) 위 입력을 차단,
  - `FocusClient`가 요청자 활성화를 대화상자로 승계, 키/텍스트/휠은
    `FocusTargetId()`로 대화상자에 라우팅,
  - `send_input` 합성 입력도 요청자 대상이면 `modal_blocked`.
  - 해소(`system_dialog_result`) 또는 만료/닫힘 회수 시 슬롯이 비며 요청자
    입력이 복원된다.
- **메모 최대화 수형(구조선 + 레이아웃)**:
  - `JKClientApplication::forceRender_` — SizeChanged 수신 시 activity 계수와
    무관하게 최소 1프레임 강제 렌더(새 공유 메모리 표면이 비어 보이는 창 차단).
  - `ImGui_ImplJKWindow_Init`에서 훅 레지스트리를 재등록(정적 registrar 이중
    안전판) — Android 렌더러 재생성 시 리바인드가 누락되지 않게.
  - 메모 하단 입력줄: ImGui 기본 항목 폭(창 폭 65%) 때문에 콤보가 한 줄을
    먹고 입력/버튼이 화면 밖으로 밀려나던 문제 — 콤보 고정 폭(150px×배율),
    입력은 남은 폭 계산, 추가/새로고침 버튼 항상 표시(코멘트/백로그 탭 공용).
- **실측**: PC 셀프테스트 1,206 PASS 0 failure(108-5 포함). PC 서버에서 메모
  삭제 버튼 클릭 → 대화상자가 메모 창 정중앙에 표시(캡처), 대화상자 활성 중
  요청자로 `send_input` → `modal_blocked`, 대화상자 취소 클릭 후 요청자 입력
  복원 확인. 폰 release_18에서 메모 창 하단 입력·버튼 표시와 최대화 렌더 정상
  확인(새 메모 창 최대화/복원 반복 및 기존 창 배경-only 상태 관찰 기록).

### 6.3 공용 대화상자 적용 확장 — 에이전트 관리자 (2026-12-23)

- 에이전트 관리자의 파괴적 조작 2단 버튼 확인(5초)을 서버 소유
  `system_dialog`로 대체: 권한 탭의 allow/ask/deny 변경(`DialogPerm`, arg
  `tool|decision`)과 신뢰 탭의 [해지](`DialogRevoke`, arg fingerprint).
  선택 0일 때만 `permission_set`/`trust_revoke` 전송, 취소/오류는 상태줄 표기.
- `probe_agent_maximize.ps1`·`probe_desktop_resize.ps1` 마감(한국어 창 제목
  이후 id·기하 독립 파싱, 새 버튼 중심 `w-56,20`, taskbar 예약 56px,
  launch_app 중복 포커스 계약 반영해 두 번째 앱 notes, re-fullscreened 로그
  정규식) — 둘 다 PASS. classic/light 테마 타이틀 밴드 대비 캡처 확인.
- 셀프테스트 1,208 PASS 0 failure.

### 6.4 공용 대화상자 적용 확장 — 음악·알림 (2026-12-23)

- **음악**: [폴더 관리] 사용자 폴더 행 [제거]와 태그 편집 [저장]을
  `SendSystemDialogAsync` 확인 후 choice 0일 때만 실행(`RequestDirRemoveConfirm`
  /`RequestTagSaveConfirm`, `DialogKind`+경로 스냅샷, `PollReplies`에서 대화상자
  질의 id 우선 소비). 폴더 메시지는 파일이 삭제되지 않음을 명시. 자동화 도구
  `music_dir_remove`/`music_tag_write` 경로는 직접 실행 유지.
- **알림**: 기록 [지우기]의 5초 2클릭 확인을 공용 대화상자로 대체(취소/오류 시
  기록 유지, choice 0만 `ClearHistory`). OnIdle에서 `PollAgentReply` 펌프.
- **실측(PC)**: 셀프테스트 1,208 PASS 0 failure. 임시 알림 기록으로 격리 서버
  실행 → [지우기] 클릭 → 서버 소유 "시스템 대화상자"가 알림 창 중앙에 표시,
  요청자 대상 `send_input`은 `modal_blocked`, 대화상자 [지우기] 클릭 후
  `notify_history.json`이 `{"entries":[]}`로 비워지고 창 제목 배지가 사라짐.

### 6.5 Android generic ACTION_VIEW 브리지 확장 (2026-12-23)

- `TryPlatformAppOpen`(Android 전용)이 브라우저(http/https)와 영상(vplayer)
  외의 view 요청도 플랫폼 기본 앱에 위임한다: 새 weak 훅 `JkOpenWithView(uri,
  mime)` → Java `ViewLauncher.open` → `Intent.ACTION_VIEW`. 로컬 경로는
  `FileProvider`(`${applicationId}.fileprovider` + `res/xml/file_paths.xml`)로
  `content://` URI + `FLAG_GRANT_READ_URI_PERMISSION`을 사용해 Android 7+
  `file://` 노출 예외를 피한다. MIME 미지정 시 확장자 추론(png/jpg/gif/webp/
  bmp/heif/pdf/txt/json/audio) 후 기본 `*/*`. 응답은
  `{"ok":true,"via":"platform","handler":"view"}` — `app_open` 권한·승인 파킹
  경로 승계, 실패/훅 부재 시 기존 `no_handler`/`unknown_app` 유지.
- **검증**: PC 빌드 RC=0(325 targets), 셀프테스트 1,208 PASS 0 failure; Android
  release_30 APK `libjkdesk.so`에 `JkOpenWithView`/`view intent` 심볼,
  `classes.dex`에 `ViewLauncher` 포함 확인, FileProvider 매니페스트 등록 확인.
  실기기 ACTION_VIEW 호출은 자동화 경로 노출이 없어 앱 내부 동작 캡처는 미실시
  (컴파일·패키징·훅 심볼 확인까지).

### 6.6 앱 내부 확인은 앱 내부 모달로 (2026-12-25 사용자 피드백)

- 사용자 피드백: "공용 시스템 대화상자라면 화면 중앙이 맞죠. 근데 이 경우는
  앱 기능의 일부라 공용 시스템 대화상자일 필요는 없지 않아요? 앱 영역을
  벗어나서 클리핑이 되니 별도 창이 없으면 좋겠네요."
- **회귀**: §6.4의 음악(폴더 제거·태그 저장)과 알림(기록 지우기)은 별도 서버
  창 `system_dialog` 대신 `ui::ConfirmModal`(앱 표면 내 ImGui 모달, 앱 영역
  클립, 화면이 아니라 앱 표면 중앙)로 실행한다. 취소/Esc 유지, 확인 시에만
  실제 동작. 자동화 도구 경로는 직접 실행 유지.
- **공용 시스템 대화상자**: 시스템 수준 확인 전용으로 남기고, 배치는
  `CenterDialogRect`가 요청 창 위치를 무시하고 **작업 영역(화면) 중앙**으로
  계산하도록 변경(selftest 108-5 갱신).
- **부수 수형(알림)**: 서버 크롬 밴드 아래로 본문을 내리지 않아 헤더 버튼이
  타이틀바에 가리던 문제 + 입력 이벤트에 프레임 더티가 없어 클릭이 반영되지
  않던 문제를 함께 수정.
- **실측(PC)**: 알림 앱에서 [지우기] → 앱 내부 모달 표시 → 확인 후 기록/배지
  소거 확인. 셀프테스트 1,208 PASS 0 failure.

### 6.7 앱 내부 확인 모달 전면 통일 (2026-12-25)

- "앱 영역에 클립 안 되는 걸 말한 것"이라는 사용자 정정에 따라, 앱 기능의
  파괴적 확인은 전부 `ui::ConfirmModal`(앱 표면 내 클립)로 통일:
  - 음악(폴더 제거·태그 저장), 알림(기록 지우기) — §6.6
  - 메모(코멘트/백로그 삭제), 갤러리(삭제/휴지통 비우기),
    에이전트 관리자(권한 변경·신뢰 해지) — §6.7
- 서버 소유 `system_dialog`는 시스템 수준 대화상자 전용으로 남기며, 배치는
  화면(작업 영역) 중앙이다. 앱 확인 모달은 별도 top-level 창을 만들지 않고
  앱 표면 안에 그려져 앱 영역에 클립된다.
- PC 빌드 RC=0, 셀프테스트 1,208 PASS 0 failure, release_35 폰 설치 확인.

### 6.8 정정 — 확인 창은 앱 영역 밖으로 나가도 되고 클립되면 안 된다 (2026-12-25)

- 사용자 정정: "확인 창이 앱 영역 밖으로 나가서 클립되지 않아야 한다 /
  나가도 된다" — 이전 §6.6·§6.7의 앱 내부(앱 영역 클립) 모달 해석은 오해였다.
- **최종 동작**: 음악·알림·메모·갤러리·에이전트 관리자의 파괴 확인은 다시
  서버 소유 `system_dialog` 별도 창으로 표시한다. 앱 표면에 클립되지 않고
  앱 영역 밖으로 나갈 수 있으며, 배치는 화면(작업 영역) 중앙이다.
  `ui::ConfirmModal`은 제거했다(미사용 부품 잔존 금지).
- 유지한 수형: 음악 Android 경로 힌트, 알림 본문 크롬 밴드 오프셋·입력 이벤트
  프레임 더티, `CenterDialogRect` 화면 중앙(selftest 108-5).
- PC 빌드 RC=0, 셀프테스트 1,208 PASS 0 failure.
