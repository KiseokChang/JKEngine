#ifndef GALLERYTIMELINE_H
#define GALLERYTIMELINE_H

// jk::apps::GalleryTimeline — 갤러리 타임라인의 순수 부품 (스펙
// 2026-11-28-media-index-gallery-design §5.1/§13.2, Task 8).
//
// 갤러리는 이제 "미디어 인덱스의 뷰어"다. 이 TU는 인덱스가 돌려준 항목 벡터를
// 날짜 행으로 묶는 계산만 소유한다 — 파일 열거·디코드·캐시는 없다(§5.3).
// 헤더는 SDL/ImGui/client 타입에 접촉하지 않는다(셀프테스트 직링크 + jkdesktop
// 링크 계약 — GalleryModel.h 선례).
//
// 계약:
//  - BuildTimeline: captured_at(0/음수 = 미상 → mtime 폴백)을 **로컬 자정**으로
//    내림해 그룹한다. 날짜 행은 최신 먼저, 같은 날 안의 항목은 촬영시각 내림차순
//    (동률 id 오름차순 — MediaStore Query의 captured_desc와 같은 순서).
//    day == 0은 "날짜 없음" 그룹이며 항상 마지막이다.
//  - MergeTimelinePage: 페이지 응답을 누적 목록에 병합한다. id가 같으면 기존
//    자리에서 항목을 교체(업데이트)하고, 새 id면 뒤에 붙인다. id == 0은 정체성
//    이 없으므로 중복 제거 대상이 아니다 — 항상 붙인다.
//
// 두 함수는 앱 프레임 루프(OnMediaReply가 페이지를 병합 → BuildUi가 행으로
// 묶음)에서 그대로 소비된다.

#include <cstdint>
#include <vector>

#include <media/JKMediaModel.h>

namespace jk::apps {

struct TimelineRow {
    std::int64_t day = 0;  // 로컬 자정 unix sec (0 = 날짜 없음)
    std::vector<jk::media::MediaItem> items;
};

// 항목 벡터 → 날짜 행(최신 날짜 먼저). 순수: 시계/파일 I/O 없음.
std::vector<TimelineRow> BuildTimeline(
    const std::vector<jk::media::MediaItem>& items);

// 페이지 병합 — id 중복 제거(동일 id는 교체), 새 항목은 뒤에 추가.
void MergeTimelinePage(std::vector<jk::media::MediaItem>* all,
                       const std::vector<jk::media::MediaItem>& page);

}  // namespace jk::apps

#endif  // GALLERYTIMELINE_H
