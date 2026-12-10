// include/media/JKRankFusion.h — RRF(Reciprocal Rank Fusion) 순수 부품
// (P3 골격, 2026-12-10)
//
// 왜 지금: P3-lite의 관련도 정렬은 태그/경로 한 채널이지만, 설계(docs/…
// semantic-search-design §3 D6)는 태그·텍스트·벡터 세 채널을 RRF로 융합한다.
// 벡터 채널이 붙기 전에 융합식을 순수 함수로 고정해 두면, 벡터 공급원이
// 결정될 때 쿼리 경로만 연결하면 된다(융합식 재설계 0).
//
// 식: score(id) = Σ_lists weight / (k + rank) — rank는 1부터. 같은 목록에
// 중복 id가 있으면 첫 순위만 계상한다(검색기 계약). 동점은 id 오름차순
// (결정론 — 테스트/재현성).
#ifndef JK_RANK_FUSION_H
#define JK_RANK_FUSION_H

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <unordered_map>
#include <utility>
#include <vector>

namespace jk {
namespace media {

struct RankedList {
    std::vector<std::uint64_t> ids;  // 순위 순(앞이 1위)
    double weight = 1.0;
};

struct RrfHit {
    std::uint64_t id = 0;
    double score = 0.0;
};

inline std::vector<RrfHit> RrfFuse(const std::vector<RankedList>& lists,
                                   int k = 60) {
    if (k < 1) k = 1;
    std::unordered_map<std::uint64_t, double> scores;
    for (const RankedList& list : lists) {
        std::vector<std::uint64_t> seen;
        seen.reserve(list.ids.size());
        int rank = 0;
        for (std::uint64_t id : list.ids) {
            if (id == 0) continue;
            if (std::find(seen.begin(), seen.end(), id) != seen.end())
                continue;  // 같은 목록 중복 = 첫 순위만
            seen.push_back(id);
            ++rank;
            scores[id] += list.weight / static_cast<double>(k + rank);
        }
    }
    std::vector<RrfHit> hits;
    hits.reserve(scores.size());
    for (const auto& kv : scores) hits.push_back(RrfHit{kv.first, kv.second});
    std::sort(hits.begin(), hits.end(), [](const RrfHit& a, const RrfHit& b) {
        if (a.score != b.score) return a.score > b.score;
        return a.id < b.id;
    });
    return hits;
}

}  // namespace media
}  // namespace jk

#endif  // JK_RANK_FUSION_H
