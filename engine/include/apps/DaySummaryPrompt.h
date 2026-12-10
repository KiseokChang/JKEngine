// include/apps/DaySummaryPrompt.h — 하루 정리 친구 v1 회고 프롬프트 조립
// (스펙 docs/superpowers/specs/2026-11-07-day-summary-friend-design.md §2·§5).
//
// 왜 순수 TU로 분리하나: 종전엔 jkweb/main.cpp 안에 있었고 셀프테스트가
// 닿지 않았다(오늘 날짜 필터·꼬리 상한·멀티 표면 병합 = 무검증). 여기로 옮겨
// 읽기 전용 부품 계약(쓰기 0)을 고정하고 케이스로 단정한다. jkweb·셀프테스트가
// 같은 진실원을 먹는다.
//
// 계약:
//  - 읽기 전용(프롬프트 조립). 파일 부재/디렉터리 부재 = 빈 문자열(호출부가
//    정직 안심 안내).
//  - `BuildPrompt` = 오늘(로컬 날짜) 파일만: `state/dialogue/<YYYYMMDD>-*.jsonl`.
//  - `BuildRangePrompt` = 최근 days일(오늘 포함)의 대화 파일 + 저널 중
//    `ts`(ms)가 그 구간인 행. ts 없는 저널 행은 기간 판정 불가 = 제외(정직).
//  - 꼬리 상한 = maxRows(기본 200/400 — 오래된 행부터 제거, 행당 400바이트 절단).
//  - 쓰기·삭제 없음. 예외 없음(에러코드 오버로드만).
//
// 이력(docs/124, 2026-12-10): 성공한 **하루** 정리 1건을
// `state/day_summary/history.jsonl`에 append 한다(읽기 전용 계약 예외 —
// 호출부가 성공을 확인한 뒤 부르는 별도 함수). "정리 이력" 질의는 LLM 없이
// 이 파일 최근 N건을 그대로 보여준다.
#ifndef JK_DAY_SUMMARY_PROMPT_H
#define JK_DAY_SUMMARY_PROMPT_H

#include <cstddef>
#include <string>

namespace jk {
namespace daysummary {

// stateDir 아래 dialogue/·use_journal.jsonl을 읽어 오늘 회고 프롬프트를 만든다.
// nowSec = 로컬 시각 기준 초(테스트 결정론을 위해 주입 — 0이면 현재 시각).
std::string BuildPrompt(const std::string& stateDir, long long nowSec,
                        std::size_t maxRows = 200);

// 기간 회고(지난 days일, 오늘 포함) — dialogue 날짜 접두와 저널 ts로 거른다.
// days <= 0 은 1일로 본다. 기록이 없으면 빈 문자열. maxRows는 전체 행 상한.
std::string BuildRangePrompt(const std::string& stateDir, long long nowSec,
                             int days, std::size_t maxRows = 400);

// 성공한 하루 정리 1건 append. 빈 text = false(기록할 것 없음).
bool AppendHistory(const std::string& stateDir, long long nowSec,
                   const std::string& text);

// 최근 limit건을 최신순 표시 문자열로 돌려준다. 기록 없음/파일 부재 = "".
// 형식(각 건):
//   [YYYY-MM-DD]
//   <본문>
// (건 사이 빈 줄 1개). LLM 없이 그대로 사용자에게 보여주는 표면 전용.
std::string RecentHistory(const std::string& stateDir, std::size_t limit = 7);

// 오늘 날짜 문자열(YYYYMMDD) — 파일 필터·프롬프트 표기 공용.
std::string TodayStamp(long long nowSec);

}  // namespace daysummary
}  // namespace jk

#endif  // JK_DAY_SUMMARY_PROMPT_H
