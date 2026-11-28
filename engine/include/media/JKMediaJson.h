#ifndef JKMEDIAJSON_H
#define JKMEDIAJSON_H

// jk::media — 미디어 인덱스 JSON 계약 (스펙
// 2026-11-28-media-index-gallery-design §4.4). 와이어 본문(MediaQuery/
// MediaReply/MediaEvent)과 앱 API가 같은 왕복을 쓴다.
//
// 계약:
//  - 쿼리 필드명은 스펙 그대로: kinds, source_ids, ids, include_trashed,
//    resync, include_sources, sort, cursor, limit.
//  - sort는 문자열 "captured_at_desc" | "captured_at_asc" | "name_asc".
//    kinds는 문자열 "image" | "video" | "audio".
//  - 응답: items[], next_cursor, total_estimate, generation, scanning,
//    scanned, total_hint. sources[]는 호출자가 include_sources로 요청해
//    MediaQueryResult.sources가 채워졌을 때만 실는다(비어 있으면 생략 —
//    진행 원장의 "include_sources일 때만" 판정).
//  - **모든 64비트 값은 JSON 문자열**로 쓴다: MediaItem 64비트 필드,
//    MediaSource.generation/last_scan, 그리고 최상위 query cursor /
//    응답 next_cursor·generation. 전역 계약("64비트 JSON 숫자는 문자열")은
//    writer에 무조건 적용된다(QuickJS 수는 2^53 위에서 정밀도를 잃고,
//    서버 판독기 AgentJson에는 배열 int64 접근자가 없다). 판독은
//    GetInt64가 수치 문자열을 ToNumber로 수용하므로 양쪽 표기를 읽는다 —
//    숫자로 쓴 구버전/외부 생산자와 호환.
//  - 스칼라 배열(kinds/source_ids/ids)의 원소도 문자열로 쓴다. AgentJson의
//    유일한 원소 접근자 GetArrValStr가 문자열만 돌려주기 때문이다. 판독은
//    fail-closed — 배열 길이와 판독 개수가 다르면(예: 원소가 숫자) false.
//  - ids 직접 조회에 limit이 없으면 limit = min(500, ids.size())로 올린다
//    (Task 2 캐리: 기본 200에서 이벤트 보강 배치가 잘리지 않게). ToJson이
//    limit을 항상 쓰므로 "없음"은 필드 부재뿐 아니라 기본값(200/0)도 센다 —
//    아니면 자체 직렬화를 거친 ids 쿼리가 다시 200에서 잘린다.

#include <cstdint>
#include <string>

#include <media/JKMediaStore.h>

namespace jk::media {

// 쿼리 → JSON. 항상 모든 필드를 명시한다(안정된 모양 — 로그 비교 용이).
std::string MediaQueryToJson(const MediaQuery& q);

// JSON → 쿼리. 파스 실패·타입 불일치·enum 범위 밖 = false(out 미변경).
bool MediaQueryFromJson(const std::string& json, MediaQuery* out);

// 쿼리 결과 → JSON(응답 본문).
std::string MediaItemsToJson(const MediaQueryResult& r);

// 응답 본문 → 쿼리 결과. items 배열은 필수(스냅샷 로더와 같은 엄격도),
// 나머지 최상위 필드는 부재 시 기본값. 실패 시 out 미변경(fail-closed).
bool MediaItemsFromJson(const std::string& json, MediaQueryResult* out);

}  // namespace jk::media

#endif  // JKMEDIAJSON_H
