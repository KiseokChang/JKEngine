# 124. 하루 정리 심화 — 기간 회고 + 정리 이력 (2026-12-10)

> 범위: docs/superpowers/specs/2026-11-07-day-summary-friend-design.md v1
> ("오늘 정리해줘") 위에 **기간 회고**와 **이력**을 얹는다. 스펙 원문은
> 오늘 하루만 다뤘고, 사용자의 실제 질문은 "지난 7일 정리"·"정리 이력"처럼
> 하루를 넘는 시야다. v1의 읽기 전용 안전 계약을 유지한 채 읽는 범위와
> 표면만 넓힌다.

## 1. 어휘·라우팅

`ChatRouter` 표 끝에 exact 행을 추가했다(기존 kind 수치 계보 보존 —
`DaySummaryRange=16`, `DaySummaryHistory=17`는 `CloseAll` 뒤):

| 발화 | kind | days |
|---|---|---|
| 지난 7일 정리해줘 / 지난 일주일 정리해줘 / 이번 주 정리해줘 | DaySummaryRange | 7 |
| 지난 30일 정리해줘 / 지난 한 달 정리해줘 | DaySummaryRange | 30 |
| 정리 이력 / 요약 이력 | DaySummaryHistory | — |

`ChatAction.days`는 **명중 시에만** 채워진다(그 외 1 — fail-closed 동형).
exact 행이므로 접사 발화는 LLM/근사 경로로 간다(D1 무인자 강제 원존).

## 2. 기간 회고 프롬프트 (`BuildRangePrompt`)

- 대화: `state/dialogue/<YYYYMMDD>-*.jsonl` 중 날짜 접두가
  `[오늘-(days-1), 오늘]`에 드는 파일. 파일명 정렬 = 결정론.
- 저널: `state/use_journal.jsonl` 행 중 `ts`(epoch ms)의 **로컬 날짜**가 같은
  구간인 행. `ts`가 없는 행은 기간 판정 불가 = 제외(정직 — 오늘 프롬프트의
  `BuildPrompt`는 종전대로 전체를 넣는다).
- 날짜 연산: Hinnant civil-from-days(로컬 TZ·DST 무관). **함정**: 월 보정을
  `unsigned` 로 하면 `m + (-3u)` 랩어라운드 — 부호 있는 중간값으로 계산해야
  한다(이 버그를 셀프테스트 day-4/5가 잡았다).
- 상한: 헤더 2행 고정 + 원문 행 마지막 `maxRows`(기본 400)만. 생략 시
  `[... 오래된 기록 N행 생략 ...]` 표기를 남긴다(조용한 절단 금지).
- 기록 0건 = 빈 문자열 → jkweb이 정직 안내("지난 기간의 활동 기록이 아직
  없어요").

## 3. 정리 이력 (`AppendHistory` / `RecentHistory`)

- **하루** 정리(`DaySummary`)가 LLM 턴에 성공한 뒤에만
  `state/day_summary/history.jsonl`에 1건 append —
  `{"date":"YYYYMMDD","ts":<ms>,"text":"..."}` (`jk::json::Escape` 재사용).
  실패 턴은 기록하지 않는다. 기간 회고는 이력에 남기지 않는다(같은 날짜
  중복 방지 — 하루 기록만 이력의 단위라는 계약).
- "정리 이력"은 **LLM 왕복 0**: 최근 7건을 최신순으로 그대로 보여준다.
  형식 `[YYYY-MM-DD]\n<본문>` (건 사이 빈 줄). 파일 부재 = "", 호출부가
  "아직 저장된 정리가 없어요 — '오늘 정리해줘'로 한 번 만들면 여기에 쌓입니다".
- 쓰기 실패는 조용한 false — 응답을 막지 않는다(저널 D1 원존 동형).

## 4. 검증 (실측)

- 셀프테스트 **1,157 PASS** (RC=0): `1n-ds1..4`(라우팅·days fail-closed),
  `day-4`(7일 필터 — 3일 전 포함·10일 전 제외·저널 ts 필터·ts 없는 행 제외),
  `day-5`(1일), `day-6`(이력 최신순·인용/개행 이스케이프 왕복·날짜 표기),
  `day-7`(부재=""·빈 정리 append 거부).
- `jkweb.exe` 빌드 성공(데스크톱). 폰 leg(/talk)은 APK 재빌드 뒤 실측 예정.

## 4b. 데스크톱 HTTP 경로 실측 (2026-12-10)

`jkweb.exe --port 8095` + curl로 /talk leg을 직접 확인했다:

- `{"text":"정리 이력"}` → `kind=DaySummaryHistory`, 아직 기록 없음 정직 안내
  ("아직 저장된 정리가 없어요 — '오늘 정리해줘'로 한 번 만들면 …").
- `{"text":"지난 7일 정리해줘"}` → `kind=DaySummaryRange`, PC에 ollama 턴이
  실패해 정직 실패 안내(레그·kind는 성립).
- **함정(실측)**: Windows Git Bash의 curl에 한글을 argv로 넘기면 **CP949**로
  인코딩돼 서버가 9바이트 깨진 발화를 받는다(정본 UTF-8은 13바이트). 라우터가
  매치하지 않아 LLM 경로로 새는 것을 `[talkdbg] first=c1 a4`로 확인.
  → UTF-8 본문은 **파일로 써서 `--data-binary @file`**로 보낸다(터미널 표시가
  정상이어도 인자 인코딩은 별개).
- jktalk `--route`의 KindName 표에 CloseAll·DaySummaryRange·DaySummaryHistory를
  추가(진단 인쇄 "?" 제거).

## 5. 이월

- 기간을 자연어 숫자로("지난 14일") 받는 가변 어휘는 표 행 확장(D1) 또는
  LLM 턴 소관 — 현 표는 7/30 고정.
- 이력 표시에 앱 UI(설정 > 하루 정리)는 아직 없다 — /talk 표면 전용.

## 6. 4순위 보강 (2026-12-16)

- 기간 어휘 확장: "지난 2주 정리해줘"(days=14)·"지난 3일 정리해줘"(days=3) —
  표 행 추가, 셀프테스트 1n-ds5/1n-ds6.
- 폰 실측(디버그 APK): "정리 이력" → 아직 없음 정직 안내 → "오늘 정리해줘"
  (kind=DaySummary, 11.9s, cloud) → "정리 이력"이 방금 저장된 요약을 반환.
  "지난 7일 정리해줘" → kind=DaySummaryRange(6.7s, 한국어 3부 요약).
- 이월: 설정 앱 안 이력 화면은 미구현(/talk 표면 전용).

### 6.1 설정 앱 이력 표시 (2026-12-18 3순위)

- 서버 도구 `day_summary_history`(none/allow) — `RecentHistory(StateDir(), 7)`을
  그대로 반환(/talk "정리 이력"과 같은 진실원).
- 설정 앱: "하루 정리" 섹션 — 응답 텍스트를 그대로 표시, 없으면 안내 1행.
