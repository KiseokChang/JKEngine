# 폰 통합 재빌드·배포 배치 — 최종판 리포트 (2026-10-10)

배포만(커밋 0·서브에이전트 스폰 0). 배포 스트림 = **그리드 posix 개방 fix r1(43e1599) +
fit-to-display(d27980e) + #94/#93 전체 = HEAD d25ea9d 통합판**. 폰 주소는 어디에도
기입하지 않는다(자리표시 PHONE_HOST=<폰> — known_hosts 후보 BatchMode 자기 판명 사용).

## §0 판정

- **FINDEPLOY-OK** — status 배포 성립: HEAD d25ea9d 전수 git archive 배포 →
  aarch64 ninja 재컴파일 → music.jkx 아이콘 설치 아트 재팩 → 서버 재기동 →
  **런처 그리드에 Music 아이콘 등장 캡처 확정** → Music 창 실행 체험 ok →
  폰 캐논 638 등호 2런 → 사용자 화면 = Music 창 열린 상태 복원.
- **폰 캐논 등호(본 배치 2런 — 런A=4번째 런·런B=5번째 런, 계보=T4 2런+#96 1런 선행)**:
  - 런A(재컴파일 직후): `PHONE-SELFTEST-A rc=0 PASS=638 FAIL=0 2m=26` ·
    `AppSelfTest: 0 failure(s)` · `CANON-A=638 (등호)`
  - 런B(폐곡): `PHONE-SELFTEST-B rc=0 PASS=638 FAIL=0 · AppSelfTest: 0 failure(s) ·
    CANON-B=638 (등호)` — 638 등호 유지(라인 정산 등호 승계).
- **그리드 Music 등장 원문 1행**:
  `SCAN-MUSIC: JKWindowServer: installed app 'music' from music.jkx (icon decoded)` —
  부팅 스캔 27 installed app 중 8번째(agentmgr·files·gallery·iconedit·imguidemo·
  jango·minesweeper 다음 — 파일명 case-insensitive 사전순) · 캡처
  `engine/tmp/final_grid2.png`(md5 9a640339fe2225a653239a5456c3b2ba, 1,376,877B)에서
  **그리드 1행 8열 셀 = 앰버 겹음표 아이콘 렌더 육안 원문**(30셀 그리드 — 26 jkx
  디코드 + 콘솔/아이콘 결손 4셀 행별 §3).
- **부팅 시간 1행**: `BOOT-SECONDS=8` (1차 기동 — boot→ping-ok) ·
  `BOOT2-SECONDS=9` (재기동 — boot→ping-ok) — llvmpipe 부팅 원가 원장행
  (ping-ok 이후 셸/그리드 렌더 지속 — 부팅 원가는 원격 계측 관문 기준).
- **Music 창 실행 체험 원문**: `MUSIC-LAUNCH: {"ok":true}` →
  `MUSIC-WINDOW: {"id":36,"title":"Music","pid":25080,"x":720,"y":262,"w":560,"h":520,
  "dw":560,"dh":520,"focused":true,"minimized":false}` · 캡처
  `engine/tmp/final_music_win.png`(md5 f810e4302695b551f1d67cbc7eae3563, 1,040,060B) —
  Music 창 실렌더(폴더 관리 토글·spatial leg 패널·POSITIONAL 체크·
  "지원: mp3·flac·ogg(vorbis 코덱)·wav — m4a·aac·wma는 vplayer 위임" 상태행).
- **복원 원문(사용자 화면)**: `MUSIC-RESTORE: {"ok":true}` →
  `FINAL-WINDOWS: {"ok":true,"windows":[{"id":16,"title":"Music","pid":26492,"x":700,
  "y":242,"w":560,"h":520,"focused":true,...}]}` — 돌아오셨을 때 바로 보는 화면.

## §1 배포 원장

- **전수 sweep canary**: `SWEEP-DIFF=0 / 319`·`phone-tree-missing=0` — 폰 트리가
  이미 HEAD d25ea9d 동일(선행 배치가 착지). **배포는 최종판 계약으로 그대로 수행**:
  `git -c core.autocrlf=false archive HEAD -- engine/src engine/include
  engine/CMakeLists.txt` → tar-over-ssh 전개 → `SWEEP-POST-DIFF=0` hard 게이트 →
  `DEPLOY-FRESHNESS-OK (blob 크기 등호)` → sync 선행 배수 원장(SYNC-PRE-BUILD/
  SYNC-POST-BUILD/SYNC-POST-PACK drained 3행).
- **ninja 재컴파일(aarch64)**: `NINJA-RC=0 SECONDS=405`(1차 — 전량 264 타깃) +
  `NINJA-RC=0 SECONDS=529`(재개 런 — 2런 함정 원장, §4-3) — ~10분 원장 규합.
  산출 원문 `JKDESK-BYTES: 34,327,424B · JKAPP-MUSIC: 16,796,488B`.
- **music.jkx 아이콘 설치 아트 재팩(이전 배치 수형)**: 배포 아트를
  `engine/final_stage_icons/`에 랜딩 후 재컴파일을 피해 재팩 직전 설치 —
  `ICON-INSTALLED: 1x=554B 2x=995B` → `PACK-RC=0` →
  `entries=4 · ICON launcher@1x.png 554B · ICON launcher@2x.png 995B ·
  ICON-ENTRIES=2 (2 기대)` · `MUSIC-JKX-AFTER-BYTES: 16,798,680`(재팩 전 등호 유지).
- **부팅 원문**: `SRV-BOOT-OK pid=24241` → fit 원문 2행
  `phone fit-to-display 1920x1005 (native X mode)` ·
  `fit-scale log=1920x1005 phys=1920x1005 (equal — 등호=셀 픽셀 불변)`(#96 수형 원문
  — 등호=UI 셀 크기 유지 확정) → 스캔 원문 `SCAN-COUNT=27`(26 jkx 디코드 +
  sampletodo 콘솔 1) → `SCAN-SORTED=OK (43e1599 C-2 fix r1 결정론)` —
  `sort -f -c` 검증 · `ICON-DECODED=26`.
- **런처 그리드(posix 개방 fix r1) 원문**: 부팅 로그에 `spawned jkdesktop --client
  taskbar` · `surface 1 registered as shell` · `[surface] shell register accepted` +
  콘솔 아이콘 4종 로그(phoneprobe·sampletodo·lf·helix) — 캡처에서 그리드 30셀 렌더
  (1행 18열 + 2행 12열) — **이전 배치의 "posix 그리드 .jkx 미스캔(내장 4셀만)" 갭이
  본 배포 전 스트림에서 해소된 실측 원문**.

## §2 검증 게이트 (전부 원문)

| 게이트 | 원문 |
| --- | --- |
| sweep canary | `SWEEP-DIFF=0 / 319` · `phone-tree-missing=0` |
| 배포 신선도 | `SWEEP-POST-DIFF=0` → `DEPLOY-FRESHNESS-OK` |
| 재컴파일 | `NINJA-RC=0` (405s/529s — 2런 원장 §4-3) |
| 캐논 런A | `rc=0 PASS=638 FAIL=0 2m=26 · AppSelfTest: 0 failure(s)` |
| 캐논 런B | `rc=0 PASS=638 FAIL=0 · AppSelfTest: 0 failure(s)` |
| jkx 재팩 | `PACK-RC=0 · ICON-ENTRIES=2 (기대 2) · 16,798,680B` |
| 부팅 스캔 | `SCAN-COUNT=27 · SCAN-MUSIC icon decoded · SCAN-SORTED=OK · ICON-DECODED=26` |
| 부팅 시간 | `BOOT-SECONDS=8 · BOOT2-SECONDS=9 (boot→ping-ok — llvmpipe 원가 원장행)` |
| Music 실행 | `MUSIC-LAUNCH: {"ok":true}` · 창 560x520 focused |
| Music 복원 | `MUSIC-RESTORE: {"ok":true}` · FINAL-WINDOWS에 Music focused |
| 무변경 | `SETTINGS-BYTES: OK (136 bytes 등호) · PERM-BYTES: OK (33 bytes 등호)` |
| jkweb 상시 | `BEFORE 21177 / AFTER 21177 (등호 — 절사 0)` |
| 잔존 | `REMNANT-LS-RC=2`(본체+재개+보조 3 절차 전원 자기 소각) · tar 멤버=engine/tmp 산출물+배포 아트(오염 게이트 예외 원장) · 폰 측 tmp 소각(캡처 3+백업 2+아이콘 스테이지+로그 전량 — 잔상 0) |
| 캡처 회수 | base64 1파이프 + md5 대차 등호 3종(§0 표기) · `IP 0건`(본 리포트에 주소 미기입 — 자기 판명 자리표시만) |

## §3 원장 부기 (정직)

- **아이콘 missing 2셀**: `phoneprobe`(jkx 스캔 행 — jkx에 ICON 엔트리 부재)·
  `sampletodo`(콘솔 앱 — `icon@1x.png` 파일 부재) — 런처 셀은 아이콘 없이 등장
  (선존 상태 — 본 배치 스코프 밖).
- **그리드 셀 수 30**: 27 installed app(jkx 26+콘솔 sampletodo)+콘솔 lf·helix+
  아이콘 결손 가산 — library 스캔 `apps=30` 선례와 등수. (정확한 셀-별 대응표는
  후속 승인 라인 몫 — 본 배치는 Music 셀 위치(1행 8열)가 원문.)

## §4 함정 원장 (본 배치 실측)

1. **재개 배치 분할**: 1차 드라이버가 아이콘 tar 랜딩 누락으로 section C hard FAIL
   (`launcher_music@1x.png staging missing`) — 수형=아이콘 tar 전송 절차 추가+재실행
   (재실행=증분 계약 승계).
2. **재실행이 ninja 전량 재컴파일을 부른다(529초)**: git archive 재착지가 전수
   mtime을 리셋해 SWEEP-DIFF=0이어도 ninja가 264 타깃 전량 재빌드 — **재개 절차는
   아카이브 재착지 없이 잔여 섹션만 수행**(2run 원장 — 무존재 재빌드 회피).
3. **close_window의 id 추출 grep 결함**: `grep -oE '[0-9]+$'`는 매치행이 title에서
   끝나 맵핑 0(종결 앵커 결손) — 진단 Terminal 창이 첫 그리드 캡처에 잔존 →
   **청정 그리드 보조 절차(final_grid2.png)**로 소각(사용자 화면 복원 유지).
4. **list_windows가 taskbar(shell 서피스)를 미표기**: 부팅 원문에선 `surface 1
   registered as shell` + `[surface] shell register accepted`로 등재되고 창 목록
   열거에서 제외됨 — 종전 원문(musinst: list_windows에 Taskbar 표기)과의 동작 차이.
   taskbar 렌더는 캡처(캡처 하단 스트립 + 창 버튼)로 육안 확정 — 서피스 등재 경로
   변화의 원장행(코드 라인 소유 확인 권고 — 본 배치 접촉 0).
5. **판정 토큰 파싱 표기 결함(드라이버 몫)**: FINRES-VERDICT 행이 각 원문행 통째
   인용(`CANON-B=638 (등호)` 통째 비교)으로 FAIL로 오타됐다 — 영수증 전 행은 위
   표 원문대로 green. musinst 드라이버의 verdict parse 결함과 동류(§4-4 — 토큰
   파싱은 행 원문 비교).

## §5 사용자 결제 대기 (육안 스탭 = 사용자 — 드라이버가 결제를 기록하지 않는다)

1. **그리드**: 폰 화면에 있는 런처 그리드에서 **Music 셀(1행 8열 — 앰버 겹음표)**
   육안 (캡처 final_grid2.png = 동일 원문).
2. **Music 창**: 최종 복원 상태(지금 폰 화면)가 Music 창 열림·focused — 캡처
   final_music_win.png 등호 육안.