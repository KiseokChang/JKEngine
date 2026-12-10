// src/media/JKVectorBatch.cpp — 야간 벡터 배치 정책(계약: JKVectorBatch.h).
#include <media/JKVectorBatch.h>

#include <algorithm>

namespace jk {
namespace media {

bool BatchWindowOpen(int local_hour, bool charging, int battery_pct,
                     const VectorBatchPolicy& policy) {
    if (local_hour < 0 || local_hour > 23) return false;
    if (policy.require_charging && !charging) return false;
    if (battery_pct < policy.min_battery_pct) return false;
    int start = policy.start_hour;
    int end = policy.end_hour;
    if (start < 0 || start > 23) start = 0;
    if (end < 0 || end > 24) end = 24;
    if (start == end) return true;  // 24시간 창(명시 선택)
    if (start < end) return local_hour >= start && local_hour < end;
    // 자정 넘김 — [start,24) ∪ [0,end)
    return local_hour >= start || local_hour < end;
}

std::vector<std::uint64_t> NextVectorBatch(const MediaStore& store,
                                           std::size_t max_images) {
    std::vector<std::uint64_t> ids;
    if (max_images == 0) return ids;
    for (const MediaItem& m : store.Items()) {
        if (m.kind != MediaKind::Image) continue;
        if (m.is_trashed) continue;
        if (store.GetVector(m.id) != nullptr) continue;
        ids.push_back(m.id);
    }
    std::sort(ids.begin(), ids.end());
    if (ids.size() > max_images) ids.resize(max_images);
    return ids;
}

}  // namespace media
}  // namespace jk
