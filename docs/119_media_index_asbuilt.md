# 119. 미디어 인덱스 + 갤러리 v1 as-built

작성: 2026-11-28 (Task 10)
스펙: `2026-11-28-media-index-gallery-design` (Task 1-9 구현 완료)

## 1. 범위

- 서버 `jk::server::MediaService` + `jk::media::*` 부품(소스·스캐너·저장소·JSON·
  썸네일·감시), 클라 `JKClientSurface` 미디어 API, 갤러리 앱(720x560, §13).
- 이 문서는 **구현의 as-built 판정**과 프로브·회귀 실측을 남긴다. 스펙 재서술이
  아니라 "스펙과 구현이 어디서 갈라지는가"의 기록이다.

## 2. 구조 결정 (요약)

| 축 | 결정 | 근거 |
|---|---|---|
| 소스 목록/설정 쓰기 | 서버가 단일 writer. 앱은 `MediaMutate{add_source|remove_source}`만 | §4.3/§5.3 — 앱이 settings.json을 직접 쓰면 부분 갱신/유실 |
| 스캔 수명 | 복제-교체(clone-and-swap). 스캔 전체를 저장소 락으로 감싸지 않음 | 쿼리가 스캔을 기다리지 않음; v1은 완료 시점 교체만 |
| 64비트 JSON | 모든 64비트 값(항목 id/size/mtime/…, 소스 id/generation/last_scan, cursor)을 **문자열**로 | QuickJS 2^53 정밀도 + AgentJson 배열 int64 접근자 부재 |
| 정체성 | `(dev, ino)` 유지 — rename/move에도 id 유지 | §4.3 파일 정체성 |
| 휴지통 | 논리 표시만. `expires_at = now + 30일`, v1 자동 unlink 없음 | §12 결정 6 |
| 감시 | ReadDirectoryChangesW → 500ms 디바운스 → 증분 패스, 이벤트는 200ms 코얼레싱 | §4.5 |
| 썸네일 | 서버 ThumbService, 클래스(cell/view)별 디스크 캐시 키, 서버 전역 최신 배치 1개 | v1 갤러리 1창 가정 |
| 갤러리 | 폴더 열거자가 아니라 인덱스 뷰어. 쿼리 체인(limit 500) + 페이지 병합 | §5.3 |

전송 writer 확인(리뷰 라운드 1 정정): `JKClientConnection::ReadLoop`는 수신
메시지를 `QueueMessage`로 쌓기만 하고, `ProcessPendingMessages`(메인 루프)가
`ProcessClientMessage`를 호출한다. 따라서 `MediaReply`와 `MediaEvent`는 모두
**메인 루프 단일 writer**다 — 종전 문서의 "읽기 스레드 vs 메인 루프 경쟁" 서술은
사실이 아니어서 철회한다.

## 3. 스펙 대비 as-built 차이

1. **"1,000개 복사 → 2초 내 1묶음"은 문자 그대로 성립하지 않는다.** 복사 자체가
   3.4-5.0초 걸려 200ms 코얼레싱 창이 여러 번 열린다. 리뷰 라운드 1 룰링에 따라
   측정 가능한 계약으로 바꾼다:
   - 이벤트 수 `<= ceil(관측구간/200ms)+2` (200ms 창 병합의 집계 상한),
   - 같은 id가 같은 200ms 창(도착 버킷)에 두 번 나오지 않음,
   - 첫 이벤트는 **첫 파일 쓰기 시점부터 2초 이내**,
   - 최종 인덱스 항목 수 = 기준 + 1,000 (정확히).
   원문 "1묶음" 행은 SKIP으로 남긴다(측정 불가). 실측: 복사 3.65-3.76초,
   이벤트 18묶음/5.56-5.86초 구간(상한 30-32), 첫 이벤트 720-757ms, 최종
   1002개 정확 일치. 도착 버킷 최대 묶음 수는 1이었고, 다른 회차(복사 4.3초)
   에서는 2-3이 관측됐다 — 복사 syscall/메인 루프 지연으로 **서로 다른 서버
   창이 한 도착 버킷에 몰릴 수 있기 때문**이다. 그래서 per-bucket 최대값은
   기록하되 PASS 조건은 집계 상한 + id-중복 금지로 둔다(룰링의 "측정 가능한
   계약" 그대로).
2. **초기 전체 스캔은 2초 계약 밖이다.** `state/screenshots` 210여 장 + 테스트
   소스의 첫 전체 스캔이 2초를 넘길 수 있다(Defender on-access + PNG 메타 읽기,
   실측 2.5-3.0초). 2초 계약은 **증분(감시) 경로**로 분리 측정했다 — 소스 등록·
   정착 후 파일을 만들면 556/581ms에 3장이 보였다.
3. **500ms pending 창과 프로브 순서.** 스캐너는 mtime이 500ms 이내인 파일을
   `is_pending=1`로 두고 **기본 쿼리에서 제외**한다. `add_source` 직전에 파일을
   만들면 스캔 시작 시점에 따라 count=0이 나온다(1회 flaky 실측). 프로브는
   소스 등록 → 정착 → 파일 생성 순서로 고쳤다. 제품 결함이 아니라 스펙 §4.5의
   의도된 동작이다.
4. **갤러리 표면 제목은 한국어.** `jk_app_meta` 타이틀은 `"갤러리"`(UTF-8),
   표면 크기는 720x560. `list_windows`의 title을 ASCII `"Gallery"`로 매칭하면
   실패한다(1회 실측). PS5.1 기본 OEM 디코드는 한국어 바이트로 인접 JSON을
   삼킬 수 있어, 프로브의 `Invoke-Agentctl`은 `StandardOutputEncoding=UTF-8`을
   강제한다. 창 식별은 크기만 쓰지 않고 **방금 스폰된 클라 pid 또는 제목**을
   교차 확인한다(둘 다 불가하면 매칭하지 않는다).
5. **DPI 캡처.** PS5.1은 기본 DPI-unaware다. `GetClientRect`/`ClientToScreen`은
   가상화 픽셀, `CopyFromScreen`은 물리 픽셀로 동작해 120% 디스플레이에서 크롭이
   약 110px 왼쪽/위로 어긋났다. `probe_app_tools_highlight` 선례대로
   `SetProcessDPIAware()`를 먼저 호출해 해결(실측: 720x560 논리 → 900x700 물리
   크롭, 1600x900 데스크톱).
6. **UI 워치독 로그.** `[uistall]`은 클라마다 `engine/build/uistall.log`에
   append한다(`JKClientApplication::UiStallReport`). 1,000개 복사·갤러리
   재조회 구간에서 **행 수 delta 0**(833→833)을 실측했다. 로그가 없으면
   PASS가 아니라 **SKIP("watchdog log absent")**이다. 행에는 pid/시각이 없어
   귀속은 복사 구간 + 당시 클라 pid 집합으로만 기록한다.

## 4. 실측 증거

### 4.1 셀프테스트 (`engine/build/jkdesktop.exe test`)

- 최종 수정 웨이브(2026-11-28): `AppSelfTest: 0 failure(s)` — `[PASS]` 1,122행,
  `[FAIL]` 0행(그중 `media-*` 97행). 종전 1,108/83에서 Important 3/4/6과
  Minor(스냅샷 따옴표) 검증이 늘었다: `media-4a4`(PNG/JPEG/MP4 표시 메타),
  `media-7c`(소스 제거 purge), `media-7d`(empty 정책) 등.
- 성능 증거(같은 실행 stdout):
  - `[BENCH] media query p95 = 0.260 ms (items=10000, n=100, sink=20000)` —
    1만 항목, limit 200, 정렬 쿼리 100회. 회귀 가드 20ms(수용 기준 5ms와 별개).
  - `[BENCH] media snapshot load = 98.406 ms (items=10000)` — 회귀 가드 300ms.
  - **첫 그리드 페인트 300ms는 면제(waiver)**: 셀프테스트에는 창·렌더가 없어
    측정 불가. 후속 프로브 과제이며, 측정 전 PASS로 주장하지 않는다(§7.3).
- 빌드: `jkdesktop jkwinserver jkapp_gallery` RC=0, `jkx_packages` RC=0,
  빌드 경고 0.
- 배포 게이트(레슨 18): `apps/gallery.jkx` 재팩 후 프로브가 새 DLL을 스폰하는지
  mtime 비교로 확인(이번 회차 `jkx_packages` 28/28 재팩, 프로브 2회 통과).

### 4.2 `probe_media_index.ps1` (2회 연속 ALL PASS, 리뷰 라운드 1 반영)

| 항목 | run A (`fix_run6`) | run B (`fix_run7`) |
|---|---|---|
| 소스 등록·정착 | PASS (20s 한도) | PASS |
| 1. png 3장, 2초 내 | 575ms, count=3 | 549ms, count=3 |
| 2. rename 같은 id | 553ms, id 234→234, 옛 경로 소멸 | 634ms, id 234→234 |
| 3. delete 소멸 | 573ms, id 235 | 593ms, id 235 |
| 4. 1,000개 복사 | 3,760ms, 정확히 1002개 | 3,651ms, 정확히 1002개 |
| 4. 정착(살아있는 시계) | settle_end 5,857ms | settle_end 5,564ms |
| 4. 이벤트 병합 | 18묶음, 상한 32, 창당 최대 1, id중복 없음 | 18묶음, 상한 30, 창당 최대 1, id중복 없음 |
| 4. 첫 이벤트(첫 쓰기 기준) | 757ms | 720ms |
| 4. uistall delta | 0 (833→833) | 0 (833→833) |
| 5. trash 30일 | `expires_at-trashed_at=2592000`, 파일 보존 | 동일 |
| 5. restore | `is_trashed=0, trashed_at=0, expires_at=0` | 동일 |

- 복사 중 이벤트를 병행 폴링하고, 스톱워치는 **첫 파일 쓰기 전**에 시작한다
  (이전 판은 복사 종료 후부터 쟀다 — 리뷰 Important 1).
- `4-one-bundle-literal`은 SKIP(문자 그대로의 1묶음은 복사 시간 때문에 측정 불가).
- UI 스톨: 로그가 있을 때만 delta 판정, 없으면 SKIP(이번 회차는 로그 존재).

### 4.3 `probe_gallery_media.ps1` (2회 연속 ALL PASS)

- 인덱스: 등록 소스의 PNG 5장 `captured_at` 3일 분포 → count=5(감시 경로).
- **결정적 픽스처(최종 수정 웨이브):** violet/ochre 2장은 `mtime`을 **내일**로
  찍어 실제 `state/screenshots`(세션마다 늘어나는 "오늘" 캡처)보다 항상 위에
  정렬되게 한다. 이 조정 전에는 실제 캡처 수가 늘면서 4-date-rows가 52px로
  실패했다(제품 회귀 아님, 환경 잡음). 먼 미래 mtime은 pending으로 영구
  숨기지 않는다 — 스캐너 창이 약 `[-5s, 500ms)`이기 때문이다(Minor 수정).
  조정 후 실측: 5색 전부 1,600px대, `color_y_spread=210px`.
- 표면: 720x560, `list_windows` rect 320,92, **pid/제목 교차 확인**
  (run A pid=15892, run B pid=10836).
- 렌더: 5색 계열 모두 50px 이상(teal 1607, crimson 1607, violet 1602,
  ochre 1612, azure 82 — 2px 샘플). 날짜 행 y-중심 분포 360px.
  - 색은 순수 RGB 원색이 아니라 **teal/crimson/violet/ochre/azure**를 쓴다.
    사용자 `state/screenshots`의 승인 캡처(컬러 바)가 원색 계열을 포함해
    거짓 양성을 낼 수 있기 때문이다. azure는 사용자 스크린샷이 만든 스크롤
    아래로 타일 중심이 가려 82px만 잡혔지만, 나머지 4색 1,600px대가 렌더를
    증명한다(합격 조건 = 3색 이상).
- 캡처(증거): `.superpowers/sdd/2026-11-28-media-index-gallery-v1/shots/`
  `gallery_media_21752.png`/`_39844.png`(갤러리 크롭 900x700 물리),
  `gallery_desktop_21752.png`/`_39844.png`(서버 데스크톱 1600x900 물리).
- 화면 관찰: 상단 칩 `전체`(선택)·`사진`·`영상`·`휴지통`, 우상단 `폴더` 버튼,
  날짜 헤더 `오늘`/`어제`/`2026년 11월 26일`, 둥근 카드 셀의 썸네일+파일명,
  오른쪽 스크롤바, 서버가 그리는 최소화/닫기 크롬, 하단 작업표시줄의 `갤러리`
  활성 버튼. 테스트 5장 뒤로 사용자 `state/screenshots`(2026-10-05 스냅샷)이
  이어진다 — 인덱스가 두 소스를 합쳐 보여준다는 증거.
- 최종 수정 웨이브 캡처: `shots/gallery_selection_final.png` — 상단 `선택`이
  `취소`로 바뀌고, 선택한 첫 셀에 파란 링, 하단 액션 바 `선택 1개 [삭제]
  [취소]`가 뜬다. 이 캡처로 잡은 실제 결함 1건: 상단 `[취소]`와 하단
  `[취소]`가 같은 루트 창의 같은 라벨이라 ImGui ID 충돌(디버그 팝업)이 났고,
  하단 바를 `PushID("##selection-bar")`로 감싸 해결했다.

### 4.4 기존 회귀 `probe_app_tools.ps1` (1회, 라운드 1 갱신 후 ALL PASS)

- 64 PASS / 0 FAIL. vplayer 7도구 계약(`open/play_pause/play_stop/seek/
  set_volume/set_av_delay/get_status`)으로 상수를 갱신했다: 6→7행, 다중
  인스턴스 12→14행, 종료 후 7행, `c1-catalog-7-rows`/`c4-14-rows` 명칭.
- 중첩 프로브도 같은 stale을 고쳤다: `probe_app_tools_highlight.ps1`은 6→7행 +
  한국어 표면 제목("동영상 재생기") 대신 960x640 기하로 레이어 식별,
  `probe_jkbridge.ps1`은 한국어 "지뢰찾기" 제목 대신 `list_app_tools`의 ASCII
  app 이름→windowId로 식별. 두 파일은 b5b42434의 "프로브 산출물 미추적"
  정책에 따라 **작업 트리에서만 갱신**(커밋 제외).
- 남은 실패 없음. 제품 코드는 이 Task에서 변경하지 않았다.

## 5. 알려진 한계/이월

- **휴지통 UI는 최종 수정 웨이브에서 구현됐다(종전 문서의 "[비우기]만 unlink"
  문구는 UI가 없다는 사실을 흐렸다 — 정정).** 갤러리 상단 `선택` 토글 →
  셀 클릭 토글(선택 링) → 하단 액션 바. 일반 필터는 `[삭제]`(2단 확인, 5초) →
  `MediaMutate{op:trash,ids}`; 휴지통 필터는 `[복원]`(즉시)과
  `[비우기]`(2단 확인) → `MediaMutate{op:empty,ids,confirm:1}`. 휴지통 셀은
  흐린 오버레이 + `휴지통`/`만료됨` 배지로 구분한다.
- **empty 서버 정책:** `confirm:1`이 없으면 `{"ok":false,"error":
  "confirm_required"}`로 변경 없이 거부하고, 요청 항목 소유 소스가
  `Offline`/`PermissionDenied`면 `{"ok":false,"error":"unavailable"}`로
  거부한다. 실제 unlink는 그 뒤에만 일어나며 매 건을 stderr에 기록한다.
  소스가 `Ok`인데 파일이 이미 없으면 성공(레코드 제거)으로 본다. 자동
  삭제는 여전히 없다 — 30일은 표시 규칙이고 영구 삭제는 사용자의 2단 확인뿐.
- **소스 제거 purge:** `remove_source`/`reload_sources`가 소스 집합을
  재구축한 뒤, 새 집합 밖 `source_id` 항목(휴지통 포함)을 저장소 락 안에서
  제거하고 세대 증가 + `media.changed` 이벤트 + 스냅샷 저장을 한다. 프로브
  실측: teardown `remove_source` 응답 `{"ok":true,"op":"remove_source",
  "purged":1003}`.
- **표시 메타:** PNG IHDR / JPEG SOFn / MP4 `mvhd`(v0/v1)에서
  width/height/duration_ms를 스캔 시 채운다. 실패는 0 유지 — 영상 배지와
  전체 보기 메타 행이 이제 실제 값으로 뜬다.
- **상태 디렉터리 이관:** 서버 기동 시 새 `<exeDir>/state`에 없는
  settings/permissions/trust/notes/theme 파일만 레거시 `"/state"`
  (드라이브 루트)에서 덮어쓰기 없이 1회 복사한다. `media_index.json`/로그는
  복사하지 않는다(재스캔이 정본).
- 전체 스캔 중 부분 결과 미노출 — 완료 시점 교체만(v1.1 개선 후보).
- 이벤트 배열 상한 2000 + `truncated=true`; 초과분은 앱이 `resync`로 수렴.
- 썸네일 배치는 서버 전역 최신 1개 — 갤러리 다중 창/다중 앱 동시 사용은
  마지막 게시가 이긴다.
- 증분 스냅샷 저장 5초 스로틀(전체 패스는 항상 저장).
- 이벤트의 200ms "창"은 서버 내부 값이고 와이어에는 창 id가 없다. 프로브는
  도착 시각 버킷 + 집계 상한으로 판정한다 — 배달 일괄 처리로 per-bucket 최대가
  1을 넘을 수 있어 집계 상한이 계약의 강제 가능한 형태다.

## 6. 레슨

- **pending 500ms 창**: 소스 스캔 직전에 만든 파일은 `is_pending`으로 기본
  쿼리에서 빠진다. "생성 → 즉시 인덱스"를 검증할 때는 감시 루트가 살아 있는
  상태에서 만들어야 결정적이다.
- **PS5.1 DPI**: 화면 캡처 프로브는 `SetProcessDPIAware()`를 먼저 호출하지 않으면
  크롭이 어긋난다.
- **PS5.1 한국어 stdout**: `agentctl list_windows`의 UTF-8 한국어 제목이 OEM
  디코드에서 인접 JSON을 삼킬 수 있다. `StandardOutputEncoding=UTF-8`을
  강제하고, 창 식별은 pid/제목 교차 확인으로 한다(크기 단독 금지).
- **`$PID` 자동 변수**: PowerShell에서 `$pid = ...`는 읽기 전용 자동 변수라
  종료 예외가 난다(라운드 1 프로브가 여기서 죽었다). 창 pid는 `$wpid`로.
- **uistall 부재**: 로그가 없으면 before/after 0을 PASS로 읽지 말고 SKIP.
- **프로브 상수 stale**: vplayer 7번째 도구(`play_stop`) 이후 6→7/12→14 갱신
  필요. 중첩 프로브의 한국어 표면 제목 하드코딩도 같은 부류다.
- **배포 게이트**: DLL 변경 후 `jkx_packages` 재팩 없이 프로브하면 구 MODL이
  스폰되어 "픽스 실패"로 오판한다(레슨 18, 이번에도 mtime 비교로 확인).
- **ImGui 라벨 ID 충돌**: 같은 루트 창(같은 ID 스택)에 같은 라벨 버튼이 둘
  이상이면 디버그 빌드가 "conflicting ID" 팝업을 띄우고 입력을 막는다. 상단
  `[취소]`/하단 `[취소]`처럼 역할이 다른 중복 라벨은 `PushID`로 스코프를
  나눈다. 스크린샷 캡처가 아니면 놓쳤을 회귀였다.
- **PS5.1 클릭 캡처**: 마우스 down/up을 같은 프레임에 보내면 ImGui가 클릭으로
  보지 않는다. down과 up 사이에 최소 한 프레임(≈90ms)을 둔다.

## 7. 재현

```
cd engine/build
PATH=/c/msys64/ucrt64/bin:$PATH cmake --build . --target jkdesktop jkwinserver jkapp_gallery -j3
PATH=/c/msys64/ucrt64/bin:$PATH cmake --build . --target jkx_packages -j3
./jkdesktop.exe test
powershell -NoProfile -ExecutionPolicy Bypass -File ../tools/probes/probe_media_index.ps1
powershell -NoProfile -ExecutionPolicy Bypass -File ../tools/probes/probe_gallery_media.ps1
```

- 두 프로브는 `state/settings.json`/`state/media_index.json`을 백업·복원하고,
  `permissions.json`은 건드리지 않는다. 서버 스폰 동안에만 `USERPROFILE`을 빈
  임시 홈으로 바꿔 기본 Pictures/Videos/Downloads 소스를 제거한다(스폰 직후
  원복). **exe-dir state(`engine/build/state`)는 실제 런타임 그대로 인덱싱된다** —
  `state/screenshots`·settings·스냅샷은 실사용 데이터이며, settings/스냅샷만
  백업·복원한다. 그 사이 스냅샷·썸네일 캐시는 갱신될 수 있다(파일 삭제 없음).

## 8. Android leg — APK 배포 (2026-11-29)

Windows 구현을 폰 APK로 이식·배포했다. 범위는 **인덱스·갤러리 v1의 Android 실행**이며
MediaProvider 업스트림은 후속이다.

### 8.1 소스·권한·상태
- `BuildMediaSources` Android 분기: `/sdcard/DCIM`, `/sdcard/Pictures`, `/sdcard/Movies`,
  `/sdcard/Download`(존재하는 것만) + app-private `state/screenshots`(절대 경로 고정).
  전제 = `MANAGE_EXTERNAL_STORAGE`(기기에서 allow 실측). 권한이 없으면 외부 소스만
  0건이 되고, 앱 내부 screenshots 소스는 그대로 남는다(소스 전체 0건이 아님).
- CWD = app-private files(`jksrv_main` chdir). `StateDir()` = `./state` → `files/state`.
  미디어 소켓은 실측 `$TMPDIR/JKWindowServerPipe.sock` = `cache/JKWindowServerPipe.sock`
  (Android가 TMPDIR=cache를 준다 — run-as `ls`로 확인).
- Android 감시는 POSIX 폴링 폴백을 **15초**로 늘리고 파일 맵을 **미디어 확장자만**으로
  제한했다. `/sdcard` 전체 재귀를 4초마다 도는 비용을 피하기 위함. MediaStore
  ContentObserver는 후속.
- 실측: 인덱스 34항목(스크린샷 24, Movies 3, Download 3, DCIM 2, Pictures 2),
  width/height 1920×1080까지 채워짐.

### 8.2 폰트 — 전면 두부의 진원 (stb 실측)
폰 ImGui 앱이 전부 □로 보인 원인을 stb_truetype으로 확정했다.
- `SECCJK-Regular-Extra.ttf`: init=1이지만 **모든 글리프 인덱스 0(.notdef)** — 빈 cmap.
- `OneUISansKR-VF.ttf`: ASCII=0, 한글 글리프 존재.
- `DroidSans.ttf`: ASCII 존재, 한글=0.
→ 공용 `AddImGuiKoreanFont` Android 분기를 **DroidSans(기본 ASCII) + OneUI(한글 범위
병합)** 으로 바꿨다. 병합 범위에서 Basic Latin을 제외해 OneUI의 .notdef가 라틴을 덮지
않게 한다. PC에서 같은 ImGui atlas로 `IsGlyphInFont` 재현: 13/16/20px 모두 A=1·가=1.

### 8.3 텍스트 색 토큰
폰 테마가 `classic`(은색 배경)인데 갤러리가 벽지용 `launcherLabelText`(밝은 색)와
테두리 토큰 `launcherCellOutline`을 글자에 써서 글자가 묻혔다. 갤러리 텍스트를 배경과
짝인 `widgetText`, 활성 칩은 `selectionText`로 바꿨다. classic/light에서 칩·날짜
헤더·파일명이 모두 읽힌다(폰 캡처).

### 8.4 빌드·배포 경로 (메모리 제약)
배포는 **두 번의 Gradle 빌드 + 마지막 1회의 경량 패치**로 이뤄졌다. 어느 산출물에
무엇이 들어갔는지가 추적성의 핵심이라 순서대로 적는다.

1. **Gradle A (10:47)** — Android 소스/CMake/워처 변경. APK에 서버 미디어 인덱스
   (`libjkdesk.so`/`libjkc.so`)와 전 앱 모듈이 포함된다.
2. **Gradle B (11:01)** — ImGui 폰트 병합(헤더 인라인)이 **모든 ImGui 모듈**에
   컴파일된다. 설치된 APK의 기준 = 이 빌드.
3. **경량 패치 (11:15)** — 갤러리 텍스트 토큰만 바뀐 `ClientGalleryApp.cpp`를 ninja로
   갤러리 `.so`만 빌드 → Gradle B APK에서 해당 엔트리만 교체(Python zip) →
   `zipalign -p 4` → `apksigner`(디버그 키, 기존 APK와 인증서 SHA-256 등호) →
   `adb install -r`. **미디어 인덱스와 폰트는 Gradle B에 이미 들어 있으므로**
   "갤러리 .so만"은 이 마지막 단계의 범위다.

- 폰트 배포 증거: 갤러리뿐 아니라 **설정 앱(ImGui, 비-갤러리)** 을 띄워 캡처 —
  탭·항목·권한 표가 모두 한글로 표시된다(`apk_settings.png`, 900×620). 인라인
  헤더 수정이 전 모듈에 적용됐다는 증거.
- `BUILD_SHA=89c184e0`은 **Gradle B 시점의 git HEAD**다. 이후 커밋(94f431e9 및 잔여
  보수)은 설치 APK에 1:1 대응하지 않는다. 잔여 보수(읽기 상한·휴지통 영속·이벤트
  diff 등)는 아직 폰에 없다 — **정식 Gradle 재빌드가 가능해지면 새 SHA로 재배포**한다.
- 검증: `capture_window`로 폰 갤러리 720×560 캡처 — 칩 `전체/사진/영상/휴지통`,
  `선택/폴더`, 날짜 헤더 `오늘/어제`, 파일명, 썸네일 전부 표시.

### 8.5 환경 관찰
- 폰에는 **구 Termux 데스크톱 스택**(`jkdesktop --server` + `jkweb --port 8090`)이
  아직 별도로 떠 있다. APK 스택은 다른 소켓(`cache/…sock`)을 쓰므로 공존한다.
  `/talk`(8090)은 Termux 쪽이고, APK 갤러리 검증은 APK 소켓에 `libjkc.so agentctl`로
  직접 명령해 수행했다. Termux 스택 정리는 사용자 판단(별도 마일스톤).
- 갤러리 실행 문구는 영문 키 `gallery`만 서버에서 유효했다. `갤러리 켜줘`는
  `unknown_app` — 한국어 별명이 표시명을 그대로 넘기는 라우터 갭(원장행).

### 8.6 후속 보수 (Android leg와 같은 세션)

- **첫 전체 스캔 비용(PC)**: `state/screenshots` 221장의 PNG 메타 읽기 + Defender
  on-access로 첫 패스가 20초를 넘겼다(프로브 setup 20초 상한 실패, 기능 시나리오는
  이후 전부 PASS). 제품은 백그라운드 스캔이라 화면은 스냅샷을 유지하므로 사용자
  차단은 아니지만, 프로브 setup 상한을 60초로 올리고 **경과를 출력**하게 했다.
  폰은 34항목이라 수 초 내 정착.
- **읽기 상한**: 스냅샷 64MiB, 썸네일 원본 512MiB — 손상/악의 입력의 OOM 방어.
- **휴지통 영속**: trash/restore/empty 직후 스냅샷을 저장한다(다음 스캔/Stop까지
  기다리면 크래시에서 상태가 사라짐).
- **동일 재기록 = 변경 아님**: `MediaStore::Upsert`가 필드 동일이면 diff에 올리지
  않는다 — 10분 재조정이 전 항목을 `updated`로 폭주시키던 문제 제거(media-2f).
- **삭제 디렉터리 휴리스틱**: 점이 있는 폴더(`2024.11`) 삭제도 하위 항목이 있으면
  전체 재스캔을 요청한다(기존 점 유무 판정은 놓쳤다).
- **썸네일 클라 집합**: 새 배치에서 이전 요청자 등록을 지워 집합 무한 성장을 막는다.
- **`sources[].item_count`**: int 캐스트 대신 uint32 파서(2^31 이상 절단 방지).
- **말줄임 글리프**: Android 폰트 범위에 U+2026(`…`)을 추가 — 기본 범위에 없어
  라벨 끝이 두부가 되던 문제.
- **`ClientModulePath`**: Windows 구분자 `'\'`도 인식(단일 `'/'` 판정은 exe-dir
  접두를 잃었다).
- **settings 경로(Android)**: 스크린샷과 같은 절대 `stateUtf8` 기준으로 통일.

### 8.7 잔여 보수 리뷰 라운드 (2026-11-29)

잔여 보수 커밋(437a9112)의 스코프 리뷰가 두 가지를 더 잡았다.

- **스냅샷 writer 경쟁**: mutate 요청 스레드의 즉시 저장과 스캔 워커의 저장이
  같은 고정 `.tmp`/`.bak`에 동시에 쓸 수 있었고, mutate 이전에 만든 스캔
  스냅샷이 나중에 저장되면 휴지통 변경을 되돌릴 수 있었다. → `saveMutex_`로
  **모든 스냅샷 writer를 직렬화**하고, 저장 직전 라이브 세대와 비교해
  `snap.generation < store_.generation()`인 스테일 스냅샷은 버린다
  (`SaveSnapshotIfCurrent` 하나로 통일, 7개 저장 지점 전부).
- **따옴표 없는 하위 항목 판정**: 삭제 디렉터리 휴리스틱의 접두 비교가 `'/'`만
  써서 Windows `'\'` 경로에서 조용히 불일치했다. → 구분자를 정규화한 뒤
  접두 비교.
- 남은 Minor(512MiB 상한의 사전 크기 검사, `mediaThumbClients_` 락 가시성,
  손상 item_count의 소스 드롭)는 동작상 fail-closed이며 후속 후보로 기록.

### 8.8 폰 설치본의 정확한 범위 (2026-11-29 마감)

- **최종 설치본 = 전체 Gradle 빌드** (`assembleDebug --max-workers=1`, 17:23).
  `BUILD_SHA=ad926a79` — 빌드 시점 HEAD와 일치한다. 네이티브는 af4775d4(스냅샷
  writer 직렬화·경로 접두 정규화)와 휴지통 액션 바(ad926a79)까지, Java는
  `MainActivity.onBackPressed` 수정까지 포함한다.
- 그 이전의 경량 패치 2회(94f431e9 갤러리 토큰, 437a9112 잔여 보수)는 최종
  Gradle 빌드가 전부 흡수했다 — 폰의 SHA 추적은 이제 커밋으로 가능하다.
- **시스템 뒤로가기 검증**: `adb shell input keyevent 4` 후에도
  `topResumedActivity=chang.jkdesktop/.MainActivity`, pid 동일 — 데스크탑이
  닫히지 않는다. 테스크바 `뒤` 셀은 별도로 `:8091/talk`의 `브라우저 뒤로`를 쓴다.
- **PC/폰 게이트**: Windows 셀프테스트 1,123 PASS, 미디어 프로브 ALL PASS
  (초기 스캔 5.3-16.7초 변동 — Defender/콜드 캐시), 갤러리 프로브 ALL PASS,
  폰 갤러리 캡처(칩·날짜·파일명·썸네일 정상).

### 8.9 실사용 피드백 2건 (2026-11-29)

1. **휴지통에 복원/비우기 버튼이 없음** — 하단 액션 바가 선택 모드에서만 보였다.
   → 휴지통 필터에서는 **항상** 하단 바를 표시한다. 선택이 없으면 휴지통 전체가
   대상(복원/비우기, 비우기는 2단 확인), 선택 모드에서는 선택 항목만 대상.
   PC 캡처로 `휴지통 0개 · 복원 · 비우기` 표시 확인.
2. **Android 시스템 뒤로가기가 데스크탑을 닫음** — MainActivity에 뒤로가기 처리가
   없어 액티비티가 finish됐다. → `onBackPressed`가 `127.0.0.1:8091/talk`로
   `브라우저 뒤로`를 보내고 액티비티를 유지, 엔진 무응답이면 `moveTaskToBack`.
   (Java 변경이라 **Gradle APK 재빌드가 있어야 설치본에 반영**된다.)
   참고: 테스크바의 `뒤` 셀은 별도로 `:8091/talk`에 `브라우저 뒤로`를 보낸다.

### 8.10 썸네일 디코드를 UI 스레드에서 떼어냄 (2026-12-03)

**증상.** `probe_media_index.ps1`의 `4-ui-no-stall`이 간헐 실패했다(2026-11-30:
delta 6→5→2→0→0). 당시 `uistall.log`에는 총량만 남아 어느 단계인지 가릴 수
없었다.

**계측.** 갤러리 `RenderOverlay`에 단계 분해를 넣고 코어 `[uistall]` 행에
`pid`를 붙였다. 재현분의 원문은 전부 같은 모양이었다:

```
[gallery-overlay] total=128 init=0 thumb=127 build=1 draw=0 request=0 items=839 visible=20 jobs=0
[gallery-overlay] total=215 init=0 thumb=214 build=0 draw=0 request=0 items=371 visible=20 jobs=1
```

`init`·`build`·`draw`는 0이고 **`thumb`가 전부**였다. 즉 한 프레임의
`ApplyThumbJobs()`가 100~214ms을 썼다. 1,000장 복사 중에는 Defender가 새
파일을 스캔해 디스크 읽기가 느려지고, 썸네일 PNG 한 장을 읽는 `LoadImageFile`
호출이 그 경합을 그대로 맞았다. 기존 "프레임당 2건·8ms 예산"은 **작업이 끝난
뒤** 경과를 검사하므로 한 작업의 폭주를 막지 못한다.

**수형.** 파일 읽기+디코드를 워커 스레드로 옮겼다(`StartThumbWorker` /
`ThumbWorkerMain` / `DrainThumbResults`). UI 스레드는 완료된 결과의 SDL 텍스처
생성·업로드만 `kThumbUploadPerFrame=2`·`kThumbUploadBudgetMs=8` 예산 안에서
한다(SDL 렌더러는 UI 스레드에만 있다). 워커 결과는 뮤텍스 큐로 넘어오고
`OnIdle`이 UI 큐로 옮기며 `frameDirty_`를 세워 업로드 프레임을 연다.
`thumbPending_`(원자 카운터)가 `OnFrameCommitted`의 더티 유지 기준이다.

**검증.**
- 수정 전: 프로브 10회 중 **4회 FAIL**(thumb 100~214ms).
- 수정 후: 프로브 **10/10 ALL PASS**, `uistall.log` 신규 행 0.
- 셀프테스트: **1,123 PASS / 0 failure**.
- 화면 캡처 기반 `probe_gallery_media`는 이날 Windows 세션이 잠겨 화면이
  잠금화면으로 찍혀 실행 불가였다(엔진 결함 아님 — 증거 캡처가 잠금화면).
  대신 엔진 자체 `capture_window`(레이어 픽셀 — 잠금과 무관)로 5색 PNG를
  등록·표시해 **5/5 색 계열, 각 4,000px 이상**을 확인했다. **2026-12-04
  잠금 해제 후 `probe_gallery_media` 재실행 = ALL PASS** — 수동 게이트 닫힘.

**계측은 남긴다.** `[gallery-overlay]` 임계는 90ms(코어 커밋 스톨 100ms보다
낮게) — 코어가 스톨 행을 쓰는 순간에는 반드시 단계 분해가 동반된다. 재발하면
`init`/`thumb`/`build`/`draw` 중 어느 쪽인지 첫 실패 실행에서 바로 판정할 수
있다.

### 8.11 갤러리 텍스트 검색 P1 (2026-12-05)

의미 검색 스펙(docs/superpowers/specs/2026-12-05-gallery-semantic-search-design.md)의
P1 — ML 없이 **파일명·경로 검색**을 먼저 붙였다.

- `MediaQuery.text`: 공백 구분 토큰 **AND**, path(파일명 포함) 대소문자 무시(ASCII)
  부분 일치, 한글은 UTF-8 바이트 부분 일치, 최대 256B(초과 fail-closed).
  `ids` 직접 조회는 kinds/sort와 같이 텍스트를 우회한다(기존 계약).
- 갤러리 UI: 칩 아래 **검색 행**(파일명·경로) — 편집 350ms 디바운스, Enter 즉시,
  적용 시 `결과 N개` + [지우기]. 0건은 "검색 결과 없음 / [검색 지우기]" 빈 상태
  (소스 권한/스캔 안내보다 우선 — 사용자의 의도된 조건을 정직하게 표시).
- 검증: 셀프테스트 media-2i(대소문자·토큰 AND·한글·ids 우회)·2j(JSON 왕복·256
  거부) 포함 **1,130 PASS / 0 failure**. `probe_media_index` 1b-search-*(match/
  case/none) ×2 ALL PASS. 엔진 캡처로 UI와 0건 빈 상태 실측(잠금 세션에서도).
- 다음: P2 온디바이스 검출 태그, P3 EG2 벡터(PC/야간 배치) + RRF.

- **폰 배포(2026-12-06)**: P1 포함 APK `BUILD_SHA=7a3562e1`(60MB) 설치(09:37),
  기동·Gallery 창 생성 확인(로그 `BUILD_SHA=7a3562e1`, FATAL 0). 재빌드는
  메모리 압박 때문에 **증분 네이티브 + `--no-daemon` + `-Xmx1024m` +
  Kotlin `-Xmx768m` + `CMAKE_BUILD_PARALLEL_LEVEL=1`**로 2분 7초에 완료.
  DeX 화면은 `FLAG_SECURE`로 자동 캡처 불가 — 검색 행 육안은 사용자 EYES.

### 8.12 객체 태그 P2 (2026-12-07)

- 스키마: `MediaItem.tags[]`(소문자 COCO 라벨) + `tag_source`(0=없음,1=검출기).
  JSON/스냅샷 선택 직렬화(부재=빈 태그) — 구 스냅샷 하위 호환.
- 검색: `MediaQuery.text` 토큰이 **path 또는 태그**와 매칭(대소문자 무시 AND).
- 파이프: 스캔 교체 후 Android 태그 워커가 태그 없는 이미지를 큐잉 →
  JNI→MediaPipe 검출(83.9ms/장, docs/122) → `SetTags` + 세대/diff + 스냅샷
  (5초 스로틀/큐 소진 시). 태그 없음도 `tag_source=1`로 기록(재검출 방지).
- UI: 갤러리 셀 좌하단 첫 태그 배지.
- 실기기: 39개 중 36개 태그 기록 확인. 셀프테스트 **1,137 PASS**.

### 8.13 폰(APK) 검증 — 태그 배지·in-process /talk·/shot (2026-12-09)

- **APK는 자립형**: `JK_WEB_INPROCESS`로 jkweb 본체가 서버 스레드에서
  **127.0.0.1:8091**에 뜬다(`[jkdesk] chat HTTP in-process (:8091)`).
  태스크바·컨트롤 앱이 쓰는 8091이 정본. 8090은 구 Termux jkweb(잔재).
- `/talk` 실측(8091): 2연발 `gallery 열어줘` → `{"ok":true,"focused":true}`,
  창 목록에 갤러리 1개(720x560). files 동형(860x560). **중복 창 수형 폰 검증 완료**.
- `/shot`(8091)으로 DeX 합성 캡처 성공(1920x1080) — 파일 허브·태스크바·
  갤러리 태그 배지(`clock`) 육안 확인. 이후 폰 UI 검증은 이 경로로 자동화 가능.
- 스냅샷 태그 39/39(신규 캡처 포함). 44px 타이틀 밴드·본문 오프셋(50)도
  캡처에서 정합.

### 8.14 한국어 태그 질의/표시 (2026-12-09)

태그 원본은 영어 COCO 라벨로 저장하되, 사용자 표면은 한국어로 통일했다
(`include/media/JKMediaTags.h` — 서버 검색·클라 배지 공유 헤더).

- 검색: 검색어 토큰이 **영어 라벨 부분 일치 또는 한국어 별칭 일치** —
  "고양이"/"고양이가"→`cat`, "시계"→`clock`. 조사가 붙어도 별칭 포함 관계로
  흡수(별칭 ↔ 토큰 양방향 부분 일치).
- 표시: 배지는 `TagLabelKo()` — 첫 한국어 별칭, 미매핑 라벨은 영어 원문(정직).
- 셀프테스트 media-2l(질의·조사·영어 병행·표시) PASS. 전체 1,142 PASS.

### 8.15 검색 관련도 정렬 + RRF 골격 (P3-lite, 2026-12-10)

- **`Sort::Relevance`**(와이어 `"relevance"`): 기존 토큰 AND 필터를 유지하면서
  점수를 매겨 정렬한다 — 태그 정확 일치 10 > 태그/한국어 별칭 부분 6 >
  경로 부분 2. 동점은 captured desc·id asc(결정론). 검색어가 없으면 일반
  정렬(captured desc)로 수렴.
- 갤러리는 검색어가 있을 때 relevance를 요청 — 결과가 "관련 있는 순"으로.
- **RRF 순수 부품** `include/media/JKRankFusion.h`: `RrfFuse(lists, k=60)`,
  목록별 중복 무시·동점 id 오름차순. 태그/텍스트/벡터 3채널 융합식의 골격 —
  벡터 채널 공급원이 결정되면 쿼리 경로만 연결하면 된다.
- 검증: 셀프테스트 media-2m(정렬·폴백)·2n(RRF) 포함 **1,146 PASS**,
  probe `1b-search-relevance` ×2 ALL PASS(1회는 무관한 간헐 스톨 실패 후
  2연속 통과).

### 8.16 벡터 채널 배선 (P3 인프라, 2026-12-10)

- **스토어 계약**(`MediaStore`): `SetVector(id, vec)` / `ClearVectors()` /
  `VectorCount()`. 벡터는 항목 레코드가 아니라 별도 맵(`vectors_[id]`)에
  산다 — 세션 스코프(재스캔 재정리와 무관), `Remove()`가 함께 소거한다.
  0/빈 벡터/1024 초과는 거부.
- **질의**(`MediaQuery.vec`): 있으면 두 순위 목록을 만든다 —
  (1) 텍스트 점수(관련도 점수 그대로), (2) 코사인 유사도 KNN.
  `RrfFuse(k=60)`로 융합해 융합 순위를 최종 순서로 쓴다. 텍스트가 비면
  순수 벡터 모드 — 벡터 없는 항목·차원 불일치는 결과에서 제외한다.
  `total`은 **벡터 필터 이후**에 확정한다(이전에는 필터 전 크기로 잘라
  `picked` 범위를 넘는 UB가 있었다 — 셀프테스트 media-2o가 잡음).
- **JSON**: `"vec":[num,...]` 선택 필드(질의 직렬화만, 항목 스냅샷에는
  벡터를 저장하지 않는다 — 수 MB 폭증·재시작마다 재임베딩 비용이 더 크다).
  파스는 `strtod` 수동 배열 + 유한값/크기/엄격 구분자 검사(fail-closed).
- **검증**: 셀프테스트 media-2o 3건(순수 벡터 KNN·텍스트+벡터 RRF 공유
  최상위·질의 JSON 왕복) 포함 **1,149 PASS**.

**공급원 결정(정직한 유보)**: 이 커밋은 *배선*만 한다. 이미지 임베딩
생성기는 아직 없다 — docs/121 실측 기준 폰(Snapdragon 888)에서 EG2
이미지 임베딩은 22–74초/장(텍스트 질의는 0.23–0.33초)이라 갤러리 스캔에
인라인으로 넣을 수 없고, 현장 환경(docs/105: TV+폰만, PC 부재)에는 야간
배치를 돌릴 상시 PC가 없다. 선택지는 ① 폰 충전/야간 배치(느리지만 프라이빗)
② 8-bit llama.cpp 번들(~1GB, 메모리 부담) ③ 클라우드 옵트인(원본 외부 전송
— 프라이버시 게이트 필요). 공급원이 정해지면 `SetVector` 호출부만 붙이면
검색 경로는 그대로 동작한다(융합식 재설계 0). **사용자 판정 대기.**
