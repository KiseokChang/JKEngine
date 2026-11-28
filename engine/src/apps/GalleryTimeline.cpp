// jk::apps::GalleryTimeline 구현 — 헤더 계약 참조.
//
// 순수 계산만 둔다: 파일 시스템·SDL·ImGui 접촉 없음. 시각 변환은 현재 기기의
// 로컬 시간대를 쓴다(사용자가 보는 "오늘/어제"의 기준). 셀프테스트 쌍둥이와
// 앱이 같은 함수를 직링크한다.

#include <apps/GalleryTimeline.h>

#include <port/JKCrtShim.h>

#include <algorithm>
#include <ctime>
#include <utility>

namespace jk::apps {
namespace {

// 표시용 촬영시각: captured_at이 미상(0/음수)이면 mtime으로 폴백한다
// (스펙 §4.3 정렬 폴백과 같은 규칙 — 인덱서가 이미 고른 값을 여기서 뒤집지
// 않는다: captured_at > 0이면 그대로 신뢰).
std::int64_t EffectiveCaptured(const media::MediaItem& it) {
    return it.captured_at > 0 ? it.captured_at : it.mtime;
}

// 로컬 자정(unix sec). 변환 실패/비정상 입력은 0("날짜 없음") — 앱은 이를
// 마지막 행으로 표시하고 1970년으로 단정하지 않는다.
std::int64_t LocalDayStart(std::int64_t t) {
    if (t <= 0) return 0;
    std::time_t tt = static_cast<std::time_t>(t);
    std::tm tm{};
    if (jk::crt::LocaltimeS(&tm, &tt) != 0) return 0;
    tm.tm_hour = 0;
    tm.tm_min = 0;
    tm.tm_sec = 0;
    tm.tm_isdst = -1;  // DST 경계에서 mktime이 정규화하게 둔다.
    const std::time_t day = std::mktime(&tm);
    return day < 0 ? 0 : static_cast<std::int64_t>(day);
}

bool RowNewer(const TimelineRow& a, const TimelineRow& b) {
    // day 0(날짜 없음)은 언제나 마지막.
    if (a.day == 0) return false;
    if (b.day == 0) return true;
    return a.day > b.day;
}

bool ItemNewer(const media::MediaItem& a, const media::MediaItem& b) {
    const std::int64_t ca = EffectiveCaptured(a);
    const std::int64_t cb = EffectiveCaptured(b);
    if (ca != cb) return ca > cb;
    return a.id < b.id;  // 동률 = id 오름차순(MediaStore Query와 같은 규칙)
}

}  // namespace

std::vector<TimelineRow> BuildTimeline(
    const std::vector<media::MediaItem>& items) {
    std::vector<TimelineRow> rows;
    rows.reserve(items.size());

    for (const media::MediaItem& it : items) {
        const std::int64_t day = LocalDayStart(EffectiveCaptured(it));
        auto found = std::find_if(
            rows.begin(), rows.end(),
            [day](const TimelineRow& r) { return r.day == day; });
        if (found == rows.end()) {
            rows.push_back(TimelineRow{day, {}});
            found = rows.end() - 1;
        }
        found->items.push_back(it);
    }

    std::sort(rows.begin(), rows.end(), RowNewer);
    for (TimelineRow& row : rows)
        std::sort(row.items.begin(), row.items.end(), ItemNewer);
    return rows;
}

void MergeTimelinePage(std::vector<media::MediaItem>* all,
                       const std::vector<media::MediaItem>& page) {
    if (all == nullptr) return;
    for (const media::MediaItem& it : page) {
        if (it.id != 0) {
            auto found = std::find_if(
                all->begin(), all->end(),
                [&it](const media::MediaItem& cur) { return cur.id == it.id; });
            if (found != all->end()) {
                *found = it;  // 같은 id = 최신 페이지 값으로 교체(자리 유지)
                continue;
            }
        }
        all->push_back(it);
    }
}

}  // namespace jk::apps
