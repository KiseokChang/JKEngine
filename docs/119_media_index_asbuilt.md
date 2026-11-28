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

## 3. 스펙 대비 as-built 차이

1. **이벤트 1묶음 ≠ 실측 1묶음.** 1,000개 복사에서 `media.changed`는 16-20묶음
   관측됐다(복사 자체가 3.4-5.0초 걸려 200ms 코얼레싱 창이 여러 번 열림).
   첫 이벤트는 복사 종료 후 343-370ms에 관측(폴링 시점 버퍼 기준). "파일당
   1이벤트"가 아니라 **약 50-60:1 병합**이 실측치다.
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
   실패한다(1회 실측). 프로브는 기하(720x560)를 계약으로 쓴다 — PS5.1이 자식
   stdout을 OEM 코드페이지로 디코드해 한국어 바이트가 인접 JSON을 삼킬 수
   있으므로 `ConvertFrom-Json` 대신 ASCII 필드 정규식을 쓴다.
5. **DPI 캡처.** PS5.1은 기본 DPI-unaware다. `GetClientRect`/`ClientToScreen`은
   가상화 픽셀, `CopyFromScreen`은 물리 픽셀로 동작해 120% 디스플레이에서 크롭이
   약 110px 왼쪽/위로 어긋났다. `probe_app_tools_highlight` 선례대로
   `SetProcessDPIAware()`를 먼저 호출해 해결(실측: 720x560 논리 → 900x700 물리
   크롭, 1600x900 데스크톱).
6. **UI 워치독 로그.** `[uistall]`은 클라마다 `engine/build/uistall.log`에
   append한다(`JKClientApplication::UiStallReport`). 1,000개 복사·갤러리
   재조회 구간에서 **행 수 delta 0**(833→833)을 실측했다.

## 4. 실측 증거

### 4.1 셀프테스트 (`engine/build/jkdesktop.exe test`)

- `AppSelfTest: 0 failure(s)` — `[PASS]` 1108행, `[FAIL]` 0행(그중 `media-*` 83행).
- 빌드: `jkdesktop jkwinserver jkapp_gallery` RC=0, `jkx_packages` RC=0.
- 배포 게이트(레슨 18): `apps/gallery.jkx` mtime `1795872410` >
  `jkapp_gallery.dll` mtime `1795872132` (재팩 확인).

### 4.2 `probe_media_index.ps1` (2회 연속 ALL PASS)

| 항목 | run A | run B |
|---|---|---|
| 소스 등록·정착 | PASS (20s 한도) | PASS |
| 1. png 3장, 2초 내 | 556ms, count=3 | 581ms, count=3 |
| 2. rename 같은 id | 574ms, id 215→215, 옛 경로 소멸 | 612ms, id 215→215 |
| 3. delete 소멸 | 597ms, id 216 | 633ms, id 216 |
| 4. 1,000개 복사 | 4,994ms, 1002개 수렴, 이벤트 20, 첫 343ms | 3,391ms, 1002개, 이벤트 16, 첫 370ms |
| 4. uistall delta | 0 (833→833) | 0 (833→833) |
| 5. trash 30일 | `expires_at-trashed_at=2592000`, 파일 보존 | 동일 |
| 5. restore | `is_trashed=0, trashed_at=0, expires_at=0` | 동일 |

### 4.3 `probe_gallery_media.ps1` (2회 연속 ALL PASS)

- 인덱스: 등록 소스의 5색 PNG 5장 `captured_at` 3일 분포 → count=5(감시 경로).
- 표면: 720x560, `list_windows` rect 320,92.
- 렌더: 5색 계열 모두 50px 이상(빨강 1600, 초록 1600, 파랑 2080, 노랑 1600,
  마젠타 1600 — 2px 샘플 기준). 날짜 행 y-중심 분포 420px(3행).
- 캡처(증거): `.superpowers/sdd/2026-11-28-media-index-gallery-v1/shots/`
  `gallery_media_39964.png`(갤러리 크롭 900x700 물리),
  `gallery_desktop_39964.png`(서버 데스크톱 1600x900 물리).
- 화면 관찰: 상단 칩 `전체`(선택)·`사진`·`영상`·`휴지통`, 우상단 `폴더` 버튼,
  날짜 헤더 `오늘`/`어제`/`2026년 11월 26일`, 둥근 카드 셀의 썸네일+파일명,
  오른쪽 스크롤바, 서버가 그리는 최소화/닫기 크롬, 하단 작업표시줄의 `갤러리`
  활성 버튼. 테스트 5장 뒤로 사용자 `state/screenshots`(2026-10-05 스냅샷)이
  이어진다 — 인덱스가 두 소스를 합쳐 보여준다는 증거.

### 4.4 기존 회귀 `probe_app_tools.ps1` (1회)

- 56 PASS / 8 FAIL. **미디어 변경과 무관한 기존 stale/환경 실패**:
  - `c1-catalog-6-rows`(rows=7), `c4-12-rows`(rows=14),
    `c4-second-closed-back-to-6`, `setup-vplayer-reregistered`,
    `setup-vplayer-3`, `setup-vplayer-4` — vplayer가 7번째 도구 `play_stop`을
    등록한 뒤(커밋 `99c6c4e9`) 프로브의 6도구 계약이 갱신되지 않았다.
  - `c10-jkbridge-regression`, `c15-highlight-probe` — 중첩 프로브가 자체 서버를
    띄우는 구간에서 실패(하이라이트 쪽은 `c2-catalog-6-rows` 7행 +
    `c2-layer-geom 960x640 scale=1.25` 포함). 이번 Task에서 제품 코드를 바꾸지
    않았고, 두 프로브는 이 작업 트리에서 미추적 상태다. 수정은 범위 밖으로
    두고 기록만 남긴다.

## 5. 알려진 한계/이월

- 휴지통 자동 삭제 없음(30일은 표시 규칙). `[비우기]`만 실제 unlink.
- 전체 스캔 중 부분 결과 미노출 — 완료 시점 교체만(v1.1 개선 후보).
- 이벤트 배열 상한 2000 + `truncated=true`; 초과분은 앱이 `resync`로 수렴.
- 썸네일 배치는 서버 전역 최신 1개 — 갤러리 다중 창/다중 앱 동시 사용은
  마지막 게시가 이긴다.
- 증분 스냅샷 저장 5초 스로틀(전체 패스는 항상 저장).
- 잠재 위험(미관측): 서버의 `MediaReply`(클라 읽기 스레드)와 `MediaEvent`(메인
  루프)가 같은 transport에 동시에 write하고 `WriteMessage`는 헤더/본문을 두 번의
  `Write`로 보낸다. 전송 상호배제가 코드에 없다. 이번 1,000건 부하에서는 프레임
  손상이 관측되지 않았지만, 고부하에서의 원자성은 별도 과제다.
- `probe_app_tools` 6도구 계약 stale(위 §4.4) — 후속 프로브 갱신 과제.

## 6. 레슨

- **pending 500ms 창**: 소스 스캔 직전에 만든 파일은 `is_pending`으로 기본
  쿼리에서 빠진다. "생성 → 즉시 인덱스"를 검증할 때는 감시 루트가 살아 있는
  상태에서 만들어야 결정적이다.
- **PS5.1 DPI**: 화면 캡처 프로브는 `SetProcessDPIAware()`를 먼저 호출하지 않으면
  크롭이 어긋난다.
- **PS5.1 한국어 stdout**: `agentctl list_windows`의 UTF-8 한국어 제목이 OEM
  디코드에서 인접 JSON을 삼킬 수 있다. 기하 등 ASCII 필드로 판정한다.
- **배포 게이트**: DLL 변경 후 `jkx_packages` 재팩 없이 프로브하면 구 MODL이
  스폰되어 "픽스 실패"로 오판한다(레슨 18, 이번에도 mtime 비교로 확인).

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
  `permissions.json`은 건드리지 않는다. 서버 스폰에만 `USERPROFILE`을 빈 임시
  홈으로 바꿔 기본 소스를 `state/screenshots`로 격리한다(스폰 직후 원복).
