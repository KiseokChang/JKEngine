# 133. 타이틀 바 재설계 — 큰 버튼·서버 공통 크롬·창 제목·최소화 (2026-12-22)

> 사용자 보고: "타이틀 바 좀 다시 디자인 합시다. 마우스로 찍으려 해도 불편할
> 정도로 작아요. 전반적인 재검토 해줘요."

## 1. 현행 재검토에서 드러난 문제

- 타이틀 밴드 높이 = `max(24, cellH+8)` → 데스크톱 24px(phone touch 44px).
  버튼은 **20x20, 여백·간격 2px** — 마우스·터치 모두 표적이 너무 작다.
- 대부분의 클라이언트 앱이 `WA_CHROMELESS` ImGui 창이라 클라 표면에 타이틀
  밴드/제목을 그리지 않았고, 서버 오버레이는 **작은 닫기/최대화 버튼만** 그려
  "타이틀 바"가 사실상 앱 배경 + 20px 버튼 두 개였다. 창 제목 텍스트 없음.
- 최소화 버튼 부재(작업표시줄로만 가능), 최대화 버튼 호버 피드백 없음,
  닫기 호버 글리프가 밝은 테마에서 빨강 위 검정색.

## 2. 재설계

- **단일 기하원 `include/JKChromeMetrics.h`** — 클라(JKWindow 단일 프로세스
  페인트/히트테스트)와 서버(크롬 페인트·히트테스트·호버·패스스루 클램프)가
  같은 함수를 소비.
  - 타이틀 밴드: `max(40, cellH+16)` — 데스크톱 40px, 터치(Android) 최소 48px.
  - 버튼: `clamp(titleBarH-8, 32, 48)` — 데스크톱 32px, 터치 40px.
    여백 4px, 간격 4px, 세로 중앙. 우측부터 [최소화][최대화/복원][닫기].
  - `AppContentTopOffset` = 밴드 + 6 → 데스크톱 46, 터치 54 (앱 본문 자동 정렬).
- **서버 공통 크롬 페인트**: `JKCompositor::SetLayerChromeHook`으로 레이어 복사
  직후 서버가 밴드 배경(`chromeTitleBg`)·하단 1px 구분선(`chromeBorder`)·창 제목
  (`chromeTitleText`, 레이어별 캐시 텍스처, 레거시 JKDC 글리프 경로)·버튼 3종을
  그린다. 셸·캡처 오버레이·전체화면은 면제. 레거시 비크롬리스 창의 클라 자체
  타이틀 밴드는 이 서버 밴드가 덮어 전 창이 동일한 크롬을 쓴다.
- **버튼**: 닫기(X)/최대화·복원(겹친 사각형)/최소화(가로 막대), 글리프 두께는
  버튼 크기 비례(32px→2px). 호버: 닫기=빨강+흰 X, 최대화/최소화=면 +14% 밝게.
  최소화는 서버에서 레이어 숨김 + 포커스 인계 + 창 목록 갱신(작업표시줄 복원).
  시스템 대화상자(모달)에는 최소화 버튼을 그리지 않는다(숨기면 회수 불가).
- **호버 상태**는 서버 `chromeHoverLayerId_/chromeHoverButton_` 단일 소유 —
  전이 시 전체 프레젠트+합성 1회. 창 제목 변경 시 레이어 dirty로 재그리기.
- 창 번호 오버레이(#118)가 켜진 동안에는 제목 왼쪽 44px 배지 자리를 비운다.
- 단일 프로세스 레거시 `JKWindow`의 닫기 버튼도 같은 Box/글리프 비례를 쓴다.

## 3. 검증

- 셀프테스트 3b-a..h 갱신/추가(밴드 40/48·오프셋 46/54·버튼 박스 32px/4px) +
  109-3 계약 등호 — **1,208 PASS 0 failure**.
- PC 격리 서버 캡처: 메모 창 타이틀 밴드·"메모" 제목·[최소화][최대화][닫기]
  3버튼이 정상 렌더(32px 버튼, 40px 밴드). 
- phone release_20 설치 후 `/shot`·`input mouse -d 2 tap`으로 버튼 실동작 확인.
- 프로브 `probe_agent_maximize.ps1`·`probe_desktop_resize.ps1` 좌표 갱신
  (maximize 중심 `w-56, 20`).

## 4. 제목 글자 깨짐 수형 (2026-12-22 — release_21/22)

- release_20 폰 실측에서 타이틀 제목이 "왼뺨"처럼 깨짐: 서버 텍스트 래스터가
  `Utf8ToKssm` → `JKDC::TextOut`(KSSM) 경로인데 Android 에서 `Utf8ToKssm`의
  직접 변환은 Unicode 인덱스 <2350 음절만 처리하고(표 인덱스 의미 혼동), 나머지
  ('메·모' 등 다수)는 CP949 iconv leg로 가는데 바이오닉에 CP949가 없어 빈 문자열
  → 원문 UTF-8 바이트를 KSSM으로 오해석.
- 수형: 서버 텍스트(타이틀·승인 배너·번호 배지)가 아틀라스 장착 시 UTF-8 코드
  포인트를 `JKDC::DrawUnicodeGlyph`로 직접 그린다(`ServerTextWidthPx`/
  `ServerDrawTextPx`). 아틀라스 미장착 시에만 기존 KSSM 비트맵 경로.
- Android 서버 폰트 후보: 설정 경로(폰에 복원된 `C:\Windows\...\malgun.ttf`
  실패) → `OneUISansKR-VF.ttf`(한글 cmap 보유) → 플랫폼 기본 → SECCJK(정적이지만
  cmap 공백). 보조 체인 기본은 `DroidSans.ttf`(ASCII 보충).
- PC 캡처에서 "메모" 정상 표시 확인(release_22 폰 실측 대기).

## 5. 마감 검증 (2026-12-22/23)

- **폰 release_23(`001dfa47`)**: 제목 "메모" 정상(깨짐·누락 없음), 밴드 48px·
  버튼 40px [최소화][최대화][닫기]. `input mouse` 탭으로 최소화→작업표시줄 복원→
  최대화(1920x1024) 실동작, 최대화 캡처 정상.
- **프로브 재실행(PASS)**:
  - `probe_agent_maximize.ps1`: spawn+list / button-maximize(1280x664) /
    button-restore / dblclick-maximize / dblclick-restore / minimize 전부 PASS.
    (한국어 표시명 이후 제목 매칭을 id·기하 독립 판독으로, taskbar 예약 56px 반영.)
  - `probe_desktop_resize.ps1`: os-maximize+log(1536x793) / spawn-while-maximized
    (두 번째 앱은 launch_app 중복 포커스 계약 때문에 notes 사용, 760x520 inside) /
    app-maximize-on-big-desktop(1536x737) / os-restore-remaximize(1280x664, 무이벤트)
    전부 PASS. re-maximized 로그 정규식은 re-fullscreened 추가 형식 수용.
- 셀프테스트 1,208 PASS 0 failure.

## 6. 제목 자연 자간 수정 (2026-12-24)

- **증상**: 폰 제목이 "아 이 콘  편 집 기"처럼 음절 사이가 벌어짐. PC도 셀
  전진(16px) 대비 글리프 자연 전진(12px) 차이로 약간 벌어짐.
- **진원**: 서버 텍스트(`ServerTextWidthPx`/`ServerDrawTextPx`)가 글리프 래스터
  스케일과 무관하게 셀 폭(`engW`/`hanW`)을 전진으로 사용. OneUI VF는
  `hanScale=24/860` 뒤 em 높이(1336 units > 24px) 클램프로 실제 전진이
  ~15.4px로 줄지만 전진은 24px 고정 — 음절당 ~8.6px 공백.
- **수형**: `JKTextAtlas::GlyphAdvance(cp)` — 1차/보조 폰트 커버리지 선택 후
  `advance × engScale/hanScale`(클램프 반영) 반올림. 서버 제목/배너/배지
  텍스트 폭과 커서 전진을 이 값으로 계산(블릿 폭은 셀 폭 유지 — 글리프 비율
  왜곡 없음). 미장착/미커버는 셀 폭 폴백, 비정상 메트릭은 2셀 상한 가드.
- **실측**: PC 캡처 "아이콘 편집기" 자연 자간, 셀프테스트 1,208 PASS 0 failure,
  폰 release_31 캡처 제목 정상.
