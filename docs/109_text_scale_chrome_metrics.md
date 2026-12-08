# 109 — 텍스트 스케일 통일 + 크롬 메트릭 단일원 (2026-11-12)

docs/106 §3의 남은 두 항목(텍스트 스케일 3갈래 / 크롬 기하 상수 3곳 중복)의
설계. 착수 전 판정 근거·순서·게이트만 확정하고 구현은 별도 커밋.

## 1. 원존 (docs/106 §3 원문 요약)

| 경로 | 현재 | 증상 |
|---|---|---|
| 런처 라벨(셸) | 텍스처 = 셀 메트릭, 블릿 = **1×** | HiDPI(s=2)에서 라벨만 절반 크기 |
| 툴팁(셸) | 텍스처 = 셀 메트릭, 블릿 = **×s** | 주변 UI와 크기 일치(정상 기준) |
| 시계(셸) | 라벨 텍스처 **×4 고정** | 의도된 확대 — 토큰 아님 |
| 태스크바 라벨 | 미니 아틀라스(자체 메트릭) | 셸과 래스터 경로 이중 |

원칙 판정: **논리 좌표 = 셀 메트릭 1벌**, 물리 = `×outputScale` 블릿.
텍스처는 항상 셀 메트릭 해상도로 굽고, 그리는 쪽이 `s`를 곱한다(툴팁이
이미 그 계약 — 라벨을 그쪽으로 맞춘다).

## 2. 수형

### 2.1 라벨 블릿 = 툴팁 산식 (1줄 계열 수정)
`Draw()`의 라벨 dst를 `labelTexW*s`, `labelTexH*s`로. 셀 폭 클램프(458e43c)는
물리 폭 `icon.rect.w*s` 기준으로 유지 — 순서: `×s` → 클램프 → 중앙 정렬.

### 2.2 시계 = 토큰화된 배율
`const int scale = 4;` → `kClockScale` 상수 + 주석(의도 명시). 텍스처는
`(font_scale × outputScale)`로 굽는 대신 지금처럼 라벨 텍스처 재사용 + 블릿
배율 유지(굽기 해상도 이득 없음 — 벡터 아틀라스가 이미 스케일 독립).

### 2.3 텍스처 팩토리 (후속 — 이번 범위 밖)
셸 `TextTextureEx`와 태스크바 `MiniTextTexture`의 이중 래스터는 `jk::text::
TextureFactory`로 수렴(docs/106 §3). 이번 커밋은 계약 정렬까지만.

## 3. 크롬 메트릭 단일원 (2-6)

현재 3곳: `JKWindow.cpp`(kBorder=2·kTitle), 컴포지터 페인트, 서버 히트테스트.
수형 = `include/JKChromeMetrics.h`:

```cpp
namespace jk::chrome {
inline constexpr int kBorder = 2;
// kTitle = 셀 메트릭 연동(플랫폼값 베이크 아님 — JKWindow 주석 원존).
int TitleHeight();   // GetCellMetrics 기반
inline JKRect ClientRect(const JKRect& win);
}
```
셀프테스트: `JKWindow::GetClientRect()` == `chrome::ClientRect()` 등호(승격).

## 4. 순서·게이트

1. 라벨 블릿 ×s + 클램프 순서 정리 → PC 셀프테스트(993+) + s=2 눈확인.
2. 시계 kClockScale 명명 → 무동작(빌드만).
3. JKChromeMetrics.h + 등호 단정 → 1커밋.
4. 안드로이드 APK 1회 배포(DeX 표면 = s>1 실측 지점).

금지: 3과 1을 한 커밋에 섞지 말 것(원인 격리 — docs/108 §3 게이트 승계).

## 5. as-built (2026-11-12)

- §2.1 라벨 블릿 ×outputScale: 텍스처(셀 메트릭) → `×s` → 셀 폭 클램프 →
  중앙 정렬 순서로 정리. HiDPI에서 라벨이 절반이던 결함 소각.
- §2.2 시계 `kClockScale` 명명(동작 무변 — 의도된 확대임을 코드에 고정).
- §3 `include/JKChromeMetrics.h` 신설: `kBorder`·`TitleHeight()`(셀 메트릭
  연동 = `jk::text::ChromeTitleBarHeight` 재사용)·`ClientRect()`(하한 클램프
  포함). JKWindow::OnRectChanged가 이 헤더를 소비 — 서버 페인트/히트테스트와
  같은 산식임이 타입 수준에서 명시된다.
- 단정: `109-3 창 클라 rect = chrome::ClientRect 계약 등호`(4개 rect —
  경계·음수·작은 창 포함). 첫 시도 실패 원존 = 클램프 누락(작은 창에서 음수
  높이) — 헤더에 클램프를 넣어 계약 일치, PASS.
- 게이트: 빌드 RC=0 · 1,000 PASS 0 FAIL.
- 남은 것: 서버 페인트 콜사이트도 `chrome::` 소비로 교체(현재는 같은 함수를
  직접 호출 — 계약 동일, 호출 경로만 2벌)·태스크바/셸 래스터 팩토리 통합.

## 6. 후속 (2026-11-13) — 런처 셀 중복·자산 스탬프 원존

- 사용자 실측 "hx 두 개임. lf 두 개임": Android에서 apps-bin 경로형 셀과
  무접미(PATH seed) 셀이 함께 등록 → 플랫폼 분기로 소각(32b14b3). 안전망 =
  appName 중복 제거. 내부 모듈(taskbar·filedlg)은 런처 셀에서 제외.
- 아이콘 자산이 APK에는 있어도 폰에 안 풀리던 원인: 스탬프가 최상위 항목
  수만 셈 + 재추출 시 기존 파일 건너뜀(710690a). 수형 = lastUpdateTime+하위
  개수 스탬프, 재추출 = 전체 덮어쓰기.
- 로그 수출 결함: MediaStore 고정 이름 충돌("Failed to build unique file")
  → Downloads 고정 파일 직접 덮어쓰기(폴백 = 타임스탬프 이름).

## 터치 표면 타이틀 밴드 최소 44px (2026-12-06)

사용자 보고: "폰 앱은 타이틀 바가 너무 좁아요." — 폰(DeX)에서 서버 크롬
타이틀 밴드는 셀 메트릭 산식(cellH+8, cellH=24 → **32px**)이라 터치
드래그/탭 대상으로 얇았다.

- `ApplyTitleBarTouchMin(height, touchSurface)`: 터치 표면에서 최소 **44px**
  (docs/120 44px 히트 규약). 플랫폼 상수 `kTouchTitleBarSurface` =
  `__ANDROID__`에서만 true — **Windows/데스크톱 밴드 24px 무변**.
- `ChromeTitleBarHeight()`·`AppContentTopOffset()`가 이 최소를 적용:
  폰 셀 24 기준 밴드 32→**44**, 앱 본문 오프셋 38→**50**. 클라/서버가 같은
  헤더 함수를 쓰므로 크롬 히트존·본문 오프셋이 한 값으로 정합.
- 닫기/최대화 버튼은 밴드 안 **세로 중앙**(`ChromeButtonY(titleBarH)`):
  데스크톱 24→2(기존 여백과 등호·무변), 폰 44→12. 그리기·히트테스트·호버가
  같은 함수를 공유.
- 검증: 셀프테스트 3b-f/3b-g(데스크톱 무변·터치 44/50) PASS, 전체
  **1,132 PASS / 0 failure**. 폰 육안은 사용자 EYES(DeX FLAG_SECURE로 자동
  캡처 불가).

**배포(2026-12-06)**: `BUILD_SHA=2e7a09c4` APK(60MB) 설치(10:43) — 폰에서
새 서버/클라 기동 확인(FATAL 0), Gallery 창 복원. DeX 화면은 FLAG_SECURE로
자동 캡처 불가 → 44px 밴드 육안은 사용자 EYES.
부수 관찰(백로그): 앱 재시작 후 window 목록의 `pid`가 **이전(좀비) pid**로
표시되는 메타데이터 스테일 — 실제 클라 프로세스는 새로 스폰됨(ps 실측:
live pid 신규, 옛 pid는 Z). 표시/추적 결함으로 분리 기록.

**폰 육안 검증(2026-12-09, APK 8e27143c)**: `/shot`(8091) DeX 캡처에서
타이틀 밴드 44px·본문 오프셋 50 정합 확인(파일 창 경로행 y≈342, 밴드 상단
y≈292). 태그 배지·신규 파일 빈 상태도 같은 캡처로 확인.
