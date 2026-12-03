# 폰 Music 런처 설치·검증 리포트 (2026-10-10)

사용자 보고: "폰 화면에 뮤직이 전혀 안 보여요" — 런처에 Music 아이콘이 없다.
본 배치 = **배포만**(리포 변경 0 → 커밋 0). 폰 주소는 어디에도 기입 금지(자리표시
`PHONE_HOST=<폰>` — known_hosts BatchMode self-resolve 판명).

## §0 판정

- **MUSINST-OK** — 폰 캐논 **PASS=638 FAIL=0 rc=0 · `AppSelfTest: 0 failure(s)` ·
  2m=26** (드라이버 재실측 원문 — 2026-10-10 T4 폰 2런 실측 638 등호·docs/90 §7.7
  "폰 638 불변" 등호).
- **런처 Music 등장 실측**: 폰 Library 허브 창(920x640) 목록에 **music 행 +
  앰버 겹음표 아이콘 렌더 캡처 확보** (`engine/tmp/musinst_music_row.png`,
  md5 8209621d672f770ecbc048ee2d680f8a). `[library] apps=30` · 카탈로그 행
  `name=music title=Music source=jkx size=16798680`.
- 드라이버 표기 1건 정산: `MUSINST-VERDICT: MUSINST-FAIL` 행은 **판정 토큰
  파싱 결함**(ICON-ENTRIES 본문 주석 흡수 — `${IC} = "2"` 비교 실패) — 영수증
  전 행(sweep=0·icon=2·Library 창·캡처 2종·canon=638)은 실측 green. 결함
  자체는 untracked 드라이버(engine/tmp/musinst_driver.sh)의 표기 몫.

## §1 배포 원장 (단계 1 — 폰 현황 실측)

- HEAD = 97b2d8e(과제 기점) → 배치 도중 docs-only 커밋 1a4d651(T5 as-built 갱신,
  코드 접촉 0·selftest 불변) 착지 — 전수 sweep는 **1a4d651 기준** 수행.
- **SWEEP-DIFF=0 / 319** (전수 sweep canary — HEAD blob 크기 CR 정규화 vs 폰
  전수, phone_music.sh 수형) → phone-tree-missing=0 → **폰 트리=HEAD 동일**,
  소스 재배포·빌드term 재컴파일 **불요** 원장행.
- 폰 buildterm 바이너리 = 오늘(10-10) 17:14 빌드(jkdesktop 33,868,304B ·
  jkapp_music.so 16,796,488B · jkapp_gallery.so 16,265,544B) — music 스캔 취소
  라인 T4 폰 probe(17:22 원문 `phone_music.log`: SWEEP-DIFF=0/319 ·
  SWEEP-SCOPE=CLEAN · SWEEP-POST-DIFF=0 · PHONE-SELFTEST PASS=638·2p=7·2q=7)
  이 벌써 HEAD=97b2d8e 배포·리빌드·selftest를 수행해 둔 상태.
- **music.jkx 실존 원문(재팩 전)**: buildterm/apps ~27 jkx 중
  `apps/music.jkx: version=1 codec=0 entries=2 — name=music title=Music
  module=jkapp_music.dll 560x520` (manifest 67B·MODL 16,796,488B — **ICON
  엔트리 0**, mtime Oct 10 17:15 부재 아님).
- 서버 태스크바 원문: `{"title":"Taskbar","pid":8796,"x":0,"y":340,"w":1280,
  "h":40}` + Terminal 창 · jkweb pid 21177 (절사 금지 계약 — 전 절차 무접촉,
  BEFORE/AFTER 동일 21177).

## §2 배포 원장 (단계 2 — 설치·보존)

- **music.jkx 아이콘 재팩(배포 측 자산 설치 — 저장소 무변경)**: D-5 원장
  (launcher_music 아이콘 2장 = 후속 라인 몫 park, docs/89 §4)을 배포 축에서만
  소각 — 정책 아트 신설(gen_gallery_icon.ps1 관습 계슑: 슬레이트 그라데이션
  타일 r14 + 앰버 겹음표 글리프, 기존 아이콘 복제 아님 — 신규 art),
  `engine/tmp/gen_music_icon.py` → **폰 buildterm/assets/icons/ 에만 설치** →
  폰에서 `jkdesktop jkx-pack music` 재팩. **저장소 assets/·CMakeLists 무접촉**
  — D-5 park(저장소 재작+JKX_ICON_APPS 등재)은 후속 코드 라인 몫 그대로.
- 재팩 후 원문: `apps/music.jkx: version=1 codec=0 entries=4 — name=music
  title=Music module=jkapp_music.dll 560x520 · ICON launcher@1x.png 554B ·
  ICON launcher@2x.png 995B` — `ICON-ENTRIES=2`(2 기대)· 바이트
  16,796,831 → **16,798,680**(mtime Oct 10 17:34)·PACK-RC=0.
- 아이콘 신선도: DEPLOY-FRESHNESS-OK(1x/2x 로컬 vs 폰 크기 대차 등호).
- **permissions/settings 보존**: 무변경 계약 — entry 백업 후
  `SETTINGS-BYTES: OK (무변경 — 121 bytes 등호)` · `PERM-BYTES: OK (무변경
  — 33 bytes 등호)`. 휠 실측에서만 phone_gallery.sh H0 선례의 병합·원복
  수형(`PERM-MERGE: +send_input allow` → 캡처 뒤 `PERM-RESTORED-BYTES: OK
  (33 = ORIG 33 등호)`).
- 원격 소각: 원격 절차 스크립트 자기 소각(`rm -f -- "$0"`) 2건 +
  **REMNANT-LS-RC=2** 게이트 2건 모두 충족 · sweep 임시 목록 2건 +
  캡처·백업 5건 폰 측 소각(잔상 0) · tar 멤버는 저장소 파일 아님(전부
  engine/tmp 산출물 — 오염 게이트 예외 원장: 비-리포 생성물).

## §3 런처 실측 (단계 3 — 서버 재기동 후 스캔)

- 서버 재기동(브래킷 pkill+wk-lock) → `SRV-BOOT-OK pid=11058` →
  `SRV-SHELL-ICON-LOGS: 4`(내장 폴백만 점화) → taskbar 자동 스폰 원문 유지.
- **런처 스캔 실측**: launch_app library → `{"id":8,"title":"Library","pid":
  11157,"x":220,"y":40,"w":920,"h":640,"focused":true}` →
  `[library] apps=30` (CLI library-list와 동일 스캔 — 단일 진실원 증명).
- 캡처 3종(engine/tmp, md5 등호 회수):
  - `musinst_desktop.png`(1,072,974B) — 재기동 직후 데스크톱 **런처 그리드 =
    내장 4셀만**(mine·tetris·lf·hx) — 아래 §4 갭 원장의 1차 원문.
  - `musinst_library.png`(334,779B) — Library 허브 목록 상단(30행·아이콘 렌더).
  - `musinst_music_row.png`(384,286B) — **휠 스크롤(dy=-1×16 +2) 후 music 행
    +앰버 겹음표 아이콘 프레임 등장 원문**(music 행 = 목록 하단 — jkx 27종
    fs순 스캔에서 재팩 최신이라 마지막 .jkx 행).
- 보조 원문: CATALOG-MUSIC `name=music title=Music source=jkx caps= size=
  16798680 path=buildterm/apps/music.jkx`.

## §4 결함 원장 — 코드 갭(본 배치 스코프 밖)

- **데스크톱 런처 그리드(posix)는 .jkx를 스캔하지 않는다**:
  `engine/src/desktop/JKDesktopShell.cpp:364` ScanJkxApps·:423 ScanConsoleApps
  본문 전부 `#ifdef _WIN32` — 폰/WSL 셸 그리드는 Init의 내장 폴백
  (minesweeper·tetris) + terminal 2종만 띄운다(musinst_desktop.png 4셀 실측).
  → **Music이 데스크톱 그리드에 절대 안 뜨는 구조적 사유**. 갤러리·Files 등
  모든 설치 앱 동일. docs/79 Q1 룰링("런처 무접촉 — Library posix 개방"으로
  해소)의 후속 라인 몫: posix 스캔 개방(JKLibraryCatalog 어댑터리 재용
  선례)이면 그리드에 전 설치 앱 등장. 코드 라인 후보로 원장 인계 — 본 배치는
  배포만 계약으로 커밋 0.
- Music 아이콘 = 배포 설치 아트(폰 전용) — 저장소 원문은 D-5 park 유지
  (커밋 계약 밖). 후속 라인에서 저장소 재작(gen 원문) + JKX_ICON_APPS
  등재 + music.jkx pack DEPENDS 3건이 정식 원장 폐곡.
- 드라이버 표기 결함 1건(§0 정산 — verdict 토큰 파싱, 영수증 green).

## §5 사용자 안내 — 폰에서 뮤직 띄우기 (지금 상태 기준)

1. **지금 폰 화면**: 서버 UP 상태로 **Library(앱 라이브러리) 창이 열려 있다**
   (920x640, id 8). 목록을 아래로 스크롤하면(가운데 목록 휠/스크롤바)
   **music 행 — "Music", 출처 jkx, 앰버 겹음표 아이콘**이 보인다(목록 맨 아래쪽,
   Gallery의 다음 행 · 캡처 musinst_music_row.png 참조).
2. **Music 실행**: music 행을 한 번 눌러 선택 → 우측 "상세" 창의
   **"실행" 버튼 클릭** (docs/79 §2.4 사용자 결제 경로 — 행 더블클릭 실행은
   미실장·UX 백로그).
3. **Library 창을 닫은 뒤 다시 열 때**: 폰 Terminal에서
   `cd ~/JKENGINE/engine && ./buildterm/jkdesktop agentctl '{"tool":"launch_app","args":{"app":"library"}}'`
   (폰 런처 그리드는 위 §4 갭으로 설치 앱을 못 보여준다 — 허브 창 경로가
   현 정식 경로).
4. **Music 동작 조건**: 처음엔 빈 목록 — 상단 "폴더 관리"에서 음악 폴더를
   등록(music.dirs → settings.json)하면 스캔 → 표행 **더블클릭 = vplayer 위임
   재생**(docs/89 계약 — mp3·flac·ogg는 vplayer 위임, wav는 직접).
5. 위 ①~④ 육안 선언이 있어야 결제 — 본 배치는 결제를 기록하지 않는다.