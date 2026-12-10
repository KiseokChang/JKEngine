// jk::media::MediaStore 구현 — 스펙 2026-11-28-media-index-gallery-design
// §4.4. 헤더의 계약 주석이 단일 진실; 여기서는 세대/diff 누적과
// vector + id→index 맵의 동작만 담는다. 플랫폼 I/O·스레드 없음.

#include <media/JKMediaStore.h>
#include <media/JKMediaTags.h>  // 한국어 태그 매칭(P2, 2026-12-09)
#include <media/JKRankFusion.h>  // P3 — 텍스트/벡터 RRF 융합
#include <cmath>

#include <algorithm>
#include <cstdint>
#include <limits>
#include <unordered_set>
#include <utility>

namespace jk::media {
namespace {

bool IsKindIn(const std::vector<MediaKind>& kinds, MediaKind k) {
    for (MediaKind v : kinds) {
        if (v == k) return true;
    }
    return false;
}

// 대소문자 무시(ASCII) 부분 일치 — UTF-8 바이트(한글)는 그대로 비교한다.
bool ContainsFolded(const std::string& hay, const std::string& needle) {
    if (needle.empty()) return true;
    if (hay.size() < needle.size()) return false;
    for (std::size_t i = 0; i + needle.size() <= hay.size(); ++i) {
        bool same = true;
        for (std::size_t j = 0; j < needle.size(); ++j) {
            unsigned char a = static_cast<unsigned char>(hay[i + j]);
            unsigned char b = static_cast<unsigned char>(needle[j]);
            if (a >= 'A' && a <= 'Z') a = static_cast<unsigned char>(a - 'A' + 'a');
            if (b >= 'A' && b <= 'Z') b = static_cast<unsigned char>(b - 'A' + 'a');
            if (a != b) { same = false; break; }
        }
        if (same) return true;
    }
    return false;
}

// 태그가 토큰과 '정확히' 같은가 — 영어 라벨 또는 한국어 별칭.
bool TagExact(const std::string& tag, const std::string& token) {
    return TagAsciiEqFolded(tag, token) || TagKoExact(tag, token);
}

// 관련도 점수(P3-lite, 2026-12-10): 공백 토큰 AND가 기본(불일치 = -1).
// 토큰별 최고 일치를 합산한다 — 태그 정확 10 > 태그/별칭 부분 6 > 경로 2.
// 같은 태그가 여러 토큰에 걸쳐도 토큰당 1회만 계상(간단·결정론).
int TextScoreItem(const MediaItem& m, const std::string& text) {
    int score = 0;
    std::size_t i = 0;
    while (i < text.size()) {
        while (i < text.size() &&
               (text[i] == ' ' || text[i] == '\t' || text[i] == '\n' ||
                text[i] == '\r'))
            ++i;
        const std::size_t start = i;
        while (i < text.size() && !(text[i] == ' ' || text[i] == '\t' ||
                                    text[i] == '\n' || text[i] == '\r'))
            ++i;
        if (i > start) {
            const std::string token = text.substr(start, i - start);
            int best = 0;
            for (const std::string& tag : m.tags) {
                if (TagExact(tag, token)) {
                    best = 10;
                    break;  // 정확 일치가 최고 — 더 볼 필요 없음
                }
                // 영어 라벨 부분 일치 + 한국어 별칭("고양이"→cat).
                if (ContainsFolded(tag, token) || TagMatchesKo(tag, token))
                    best = (best < 6) ? 6 : best;
            }
            if (ContainsFolded(m.path, token) && best < 2) best = 2;
            if (best == 0) return -1;  // 모든 토큰이 어딘가에 있어야 함(AND)
            score += best;
        }
    }
    return score;
}

// 코사인 유사도(P3). 차원 불일치/0 벡터 = -1(질의에서 제외 표지).
double CosineSim(const std::vector<float>& a, const std::vector<float>& b) {
    if (a.empty() || a.size() != b.size()) return -1.0;
    double dot = 0.0, na = 0.0, nb = 0.0;
    for (std::size_t i = 0; i < a.size(); ++i) {
        const double x = static_cast<double>(a[i]);
        const double y = static_cast<double>(b[i]);
        dot += x * y;
        na += x * x;
        nb += y * y;
    }
    if (na <= 0.0 || nb <= 0.0) return -1.0;
    return dot / (std::sqrt(na) * std::sqrt(nb));
}

bool IsIdIn(const std::vector<std::uint32_t>& ids, std::uint32_t id) {
    for (std::uint32_t v : ids) {
        if (v == id) return true;
    }
    return false;
}

bool IsIdIn(const std::vector<std::uint64_t>& ids, std::uint64_t id) {
    for (std::uint64_t v : ids) {
        if (v == id) return true;
    }
    return false;
}

// 재스캔이 같은 값을 다시 Upsert하는 것은 "변경"이 아니다. 필드가 전부
// 같으면 diff에 올리지 않는다 — 10분 전체 재조정이 전 항목을 updated로
// 폭주시키던 문제(최종 리뷰 Minor)를 막는다.
bool SameItemFields(const MediaItem& a, const MediaItem& b) {
    return a.kind == b.kind && a.path == b.path &&
           a.source_id == b.source_id && a.size == b.size &&
           a.mtime == b.mtime && a.captured_at == b.captured_at &&
           a.captured_src == b.captured_src && a.width == b.width &&
           a.height == b.height && a.duration_ms == b.duration_ms &&
           a.orientation == b.orientation && a.is_trashed == b.is_trashed &&
           a.trashed_at == b.trashed_at && a.expires_at == b.expires_at &&
           a.is_pending == b.is_pending && a.poster_key == b.poster_key &&
           a.identity_dev == b.identity_dev &&
           a.identity_ino == b.identity_ino;
}

// 정렬 규칙(브리프 Step 3): captured_at desc/asc, 동률 id asc, NameAsc는 path.
bool ItemLess(const MediaItem& a, const MediaItem& b, MediaQuery::Sort sort) {
    switch (sort) {
        case MediaQuery::Sort::NameAsc:
            if (a.path != b.path) return a.path < b.path;
            return a.id < b.id;
        case MediaQuery::Sort::CapturedAsc:
            if (a.captured_at != b.captured_at) return a.captured_at < b.captured_at;
            return a.id < b.id;
        case MediaQuery::Sort::CapturedDesc:
        default:
            if (a.captured_at != b.captured_at) return a.captured_at > b.captured_at;
            return a.id < b.id;
    }
}

}  // namespace

MediaItem* MediaStore::Upsert(MediaItem item) {
    if (item.id == 0) item.id = NextId();
    const std::uint64_t id = item.id;
    auto found = index_.find(id);
    if (found != index_.end()) {
        const std::size_t pos = found->second;
        if (SameItemFields(items_[pos], item)) return &items_[pos];
        items_[pos] = std::move(item);
        MarkUpdated(id);
        return &items_[pos];
    }
    items_.push_back(std::move(item));
    index_[id] = items_.size() - 1;
    if (id >= next_id_) next_id_ = id + 1;
    MarkAdded(id);
    return &items_.back();
}

const MediaItem* MediaStore::Get(std::uint64_t id) const {
    auto found = index_.find(id);
    return found == index_.end() ? nullptr : &items_[found->second];
}

std::size_t MediaStore::Size() const { return items_.size(); }

const std::vector<MediaItem>& MediaStore::Items() const { return items_; }

void MediaStore::RemoveUnseen(std::uint32_t source_id,
                              const std::vector<std::uint64_t>& seen) {
    // id 집합으로 O(1) 판정 — seen은 순서/중복 무관 계약.
    std::unordered_set<std::uint64_t> keep(seen.begin(), seen.end());
    std::vector<std::uint64_t> doomed;
    doomed.reserve(items_.size());
    for (const MediaItem& m : items_) {
        if (m.source_id != source_id) continue;
        if (keep.find(m.id) == keep.end()) doomed.push_back(m.id);
    }
    for (std::uint64_t id : doomed) Remove(id);
}

bool MediaStore::SetTrashed(std::uint64_t id, bool trashed, std::int64_t now) {
    auto found = index_.find(id);
    if (found == index_.end()) return false;
    MediaItem& m = items_[found->second];
    if (trashed) {
        m.is_trashed = true;
        m.trashed_at = now;
        m.expires_at = TrashExpiresAt(now);
    } else {
        m.is_trashed = false;
        m.trashed_at = 0;
        m.expires_at = 0;
    }
    MarkUpdated(id);
    return true;
}

bool MediaStore::SetTags(std::uint64_t id, std::vector<std::string> tags,
                         std::uint32_t source) {
    auto found = index_.find(id);
    if (found == index_.end()) return false;
    MediaItem& m = items_[found->second];
    if (m.tag_source == source && m.tags == tags) return true;  // no-op
    m.tags = std::move(tags);
    m.tag_source = source;
    MarkUpdated(id);
    return true;
}

bool MediaStore::SetVector(std::uint64_t id, std::vector<float> vec) {
    if (id == 0 || vec.empty() || vec.size() > 1024) return false;
    if (index_.find(id) == index_.end()) return false;
    vectors_[id] = std::move(vec);
    return true;
}

void MediaStore::ClearVectors() { vectors_.clear(); }

const std::vector<float>* MediaStore::GetVector(std::uint64_t id) const {
    auto found = vectors_.find(id);
    return found == vectors_.end() ? nullptr : &found->second;
}

std::vector<std::uint64_t> MediaStore::VectorIds() const {
    std::vector<std::uint64_t> ids;
    ids.reserve(vectors_.size());
    for (const auto& kv : vectors_) ids.push_back(kv.first);
    std::sort(ids.begin(), ids.end());
    return ids;
}

bool MediaStore::Remove(std::uint64_t id) {
    auto found = index_.find(id);
    if (found == index_.end()) return false;
    const std::size_t pos = found->second;
    const std::size_t last = items_.size() - 1;
    index_.erase(found);
    vectors_.erase(id);  // 벡터 채널도 함께 소거(세션 스코프)
    if (pos != last) {
        items_[pos] = std::move(items_[last]);
        index_[items_[pos].id] = pos;
    }
    items_.pop_back();
    MarkRemoved(id);
    return true;
}

std::vector<std::uint64_t> MediaStore::RemoveSourceIdsNotIn(
    const std::vector<std::uint32_t>& keepSourceIds) {
    std::unordered_set<std::uint32_t> keep(keepSourceIds.begin(),
                                           keepSourceIds.end());
    std::vector<std::uint64_t> doomed;
    doomed.reserve(items_.size());
    for (const MediaItem& m : items_) {
        if (keep.find(m.source_id) == keep.end()) doomed.push_back(m.id);
    }
    for (std::uint64_t id : doomed) Remove(id);
    std::sort(doomed.begin(), doomed.end());
    return doomed;
}

MediaQueryResult MediaStore::Query(const MediaQuery& q) const {
    MediaQueryResult out;
    out.generation = generation_;

    // ids 직접 조회 모드(설계 §4.4: "kinds/sort 무시"). kinds와 정렬을
    // 우회하고 id 오름차순으로 돌려준다 — include_trashed는 계속 적용한다.
    const bool by_ids = !q.ids.empty();

    std::vector<const MediaItem*> picked;
    std::vector<int> scores;  // picked와 병렬 — Relevance 정렬 전용
    picked.reserve(items_.size());
    scores.reserve(items_.size());
    for (const MediaItem& m : items_) {
        if (!q.include_trashed && m.is_trashed) continue;
        // pending(외부 쓰기 500ms 안정화 대기)은 기본 목록에서 숨긴다 — 아직
        // 쓰이는 파일을 보여주면 깨진 썸네일/항목이 노출된다(스펙 §4.5,
        // Task 9). id 직접 조회는 예외(이벤트 보강 경로).
        if (!by_ids && m.is_pending) continue;
        if (!by_ids && !q.kinds.empty() && !IsKindIn(q.kinds, m.kind)) continue;
        if (!q.source_ids.empty() && !IsIdIn(q.source_ids, m.source_id)) continue;
        if (by_ids && !IsIdIn(q.ids, m.id)) continue;
        int score = 0;
        if (!by_ids && !q.text.empty()) {
            score = TextScoreItem(m, q.text);
            if (score < 0) continue;  // 토큰 AND 불충족
        }
        picked.push_back(&m);
        scores.push_back(score);
    }

    // P3 벡터 채널: 질의 벡터가 있으면 텍스트 순위와 벡터 순위를 RRF로 융합.
    const bool useVec = !q.vec.empty();
    std::vector<double> sims;
    if (useVec) {
        if (q.text.empty()) {
            // 순수 벡터 모드 — 벡터 없는 항목은 매칭 불가(제외).
            std::vector<const MediaItem*> p2;
            std::vector<int> s2;
            p2.reserve(picked.size());
            s2.reserve(picked.size());
            for (std::size_t i = 0; i < picked.size(); ++i) {
                auto v = vectors_.find(picked[i]->id);
                if (v == vectors_.end() || v->second.size() != q.vec.size())
                    continue;
                p2.push_back(picked[i]);
                s2.push_back(scores[i]);
            }
            picked.swap(p2);
            scores.swap(s2);
        }
        sims.assign(picked.size(), -1.0);
        for (std::size_t i = 0; i < picked.size(); ++i) {
            auto v = vectors_.find(picked[i]->id);
            if (v != vectors_.end()) sims[i] = CosineSim(q.vec, v->second);
        }
    }

    // total은 벡터 필터(순수 벡터 모드는 벡터 없는 항목을 제외) 이후에
    // 확정한다 — 필터 전 크기로 자르면 picked 범위를 넘어 UB가 된다
    // (media-2o가 이 함정을 잡았다, 2026-12-10).
    const std::uint64_t total = static_cast<std::uint64_t>(picked.size());
    out.total_estimate =
        picked.size() > std::numeric_limits<std::uint32_t>::max()
            ? std::numeric_limits<std::uint32_t>::max()
            : static_cast<std::uint32_t>(picked.size());

    if (by_ids) {
        std::sort(picked.begin(), picked.end(),
                  [](const MediaItem* a, const MediaItem* b) { return a->id < b->id; });
    } else if (useVec) {
        // 순위 목록 2개(텍스트·벡터) → RRF(k=60). 텍스트가 없으면 벡터 단독.
        std::vector<std::size_t> order(picked.size());
        for (std::size_t i = 0; i < order.size(); ++i) order[i] = i;
        auto byText = [&](std::size_t a, std::size_t b) {
            if (scores[a] != scores[b]) return scores[a] > scores[b];
            return ItemLess(*picked[a], *picked[b],
                            MediaQuery::Sort::CapturedDesc);
        };
        auto byVec = [&](std::size_t a, std::size_t b) {
            if (sims[a] != sims[b]) return sims[a] > sims[b];
            return ItemLess(*picked[a], *picked[b],
                            MediaQuery::Sort::CapturedDesc);
        };
        std::vector<RankedList> lists;
        if (!q.text.empty()) {
            std::vector<std::size_t> torder = order;
            std::stable_sort(torder.begin(), torder.end(), byText);
            RankedList tl;
            tl.weight = 1.0;
            for (std::size_t i : torder) tl.ids.push_back(picked[i]->id);
            lists.push_back(std::move(tl));
        }
        std::vector<std::size_t> vorder;
        for (std::size_t i = 0; i < picked.size(); ++i)
            if (sims[i] >= 0.0) vorder.push_back(i);
        std::stable_sort(vorder.begin(), vorder.end(), byVec);
        RankedList vl;
        vl.weight = 1.0;
        for (std::size_t i : vorder) vl.ids.push_back(picked[i]->id);
        lists.push_back(std::move(vl));
        const std::vector<RrfHit> fused = RrfFuse(lists, 60);
        std::unordered_map<std::uint64_t, std::size_t> pos;
        for (std::size_t i = 0; i < fused.size(); ++i) pos[fused[i].id] = i;
        std::vector<std::size_t> finalOrder = order;
        std::stable_sort(
            finalOrder.begin(), finalOrder.end(),
            [&](std::size_t a, std::size_t b) {
                auto pa = pos.find(picked[a]->id);
                auto pb = pos.find(picked[b]->id);
                const std::size_t ra =
                    pa == pos.end() ? fused.size() : pa->second;
                const std::size_t rb =
                    pb == pos.end() ? fused.size() : pb->second;
                if (ra != rb) return ra < rb;
                return ItemLess(*picked[a], *picked[b],
                                MediaQuery::Sort::CapturedDesc);
            });
        std::vector<const MediaItem*> ordered;
        ordered.reserve(picked.size());
        for (std::size_t i : finalOrder) ordered.push_back(picked[i]);
        picked.swap(ordered);
    } else if (q.sort == MediaQuery::Sort::Relevance && !q.text.empty()) {
        // 관련도 정렬(P3-lite): 점수 desc, 동점 = captured desc·id asc.
        // 텍스트가 없으면 의미 없음 — 아래 일반 정렬(ItemLess default=desc)로.
        std::vector<std::size_t> order(picked.size());
        for (std::size_t i = 0; i < order.size(); ++i) order[i] = i;
        std::stable_sort(
            order.begin(), order.end(),
            [&](std::size_t a, std::size_t b) {
                if (scores[a] != scores[b]) return scores[a] > scores[b];
                return ItemLess(*picked[a], *picked[b],
                                MediaQuery::Sort::CapturedDesc);
            });
        std::vector<const MediaItem*> ordered;
        ordered.reserve(picked.size());
        for (std::size_t i : order) ordered.push_back(picked[i]);
        picked.swap(ordered);
    } else {
        std::sort(picked.begin(), picked.end(), [&q](const MediaItem* a, const MediaItem* b) {
            return ItemLess(*a, *b, q.sort);
        });
    }

    // 스펙 §4.4: 기본 200, 최대 500. 0은 기본값(200)으로 본다.
    std::uint32_t limit = q.limit;
    if (limit == 0) limit = 200;
    if (limit > 500) limit = 500;

    // cursor = 필터·정렬 후 offset.
    const std::uint64_t start = std::min(q.cursor, total);
    std::uint64_t take = 0;
    if (start < total) {
        const std::uint64_t avail = total - start;
        take = std::min<std::uint64_t>(avail, limit);
    }
    out.items.reserve(static_cast<std::size_t>(take));
    for (std::uint64_t i = 0; i < take; ++i) {
        out.items.push_back(*picked[static_cast<std::size_t>(start + i)]);
    }
    out.next_cursor = (start + take >= total) ? 0 : start + take;

    if (q.include_sources) out.sources = sources_;
    return out;
}

MediaDiff MediaStore::Since(std::uint64_t generation) const {
    if (generation >= generation_) {
        MediaDiff up_to_date;
        up_to_date.generation = generation_;
        return up_to_date;
    }
    MediaDiff diff = last_diff_;
    diff.generation = generation_;
    return diff;
}

std::uint64_t MediaStore::generation() const { return generation_; }

void MediaStore::BumpGeneration() {
    ++generation_;
    last_diff_.generation = generation_;
    last_diff_.added = std::move(pending_added_);
    last_diff_.updated = std::move(pending_updated_);
    last_diff_.removed = std::move(pending_removed_);
    pending_added_.clear();
    pending_updated_.clear();
    pending_removed_.clear();
}

void MediaStore::SetItemId(MediaItem* item, std::uint64_t id) {
    if (item == nullptr) return;
    if (!items_.empty()) {
        // 소속 판정은 정수 주소로 한다 — 서로 무관한 포인터의 관계 비교는
        // 표준상 정의되지 않으므로(스택 항목이 들어올 수 있다) uintptr_t 사용.
        const std::uintptr_t raw = reinterpret_cast<std::uintptr_t>(item);
        const std::uintptr_t begin = reinterpret_cast<std::uintptr_t>(items_.data());
        const std::uintptr_t end =
            begin + items_.size() * sizeof(MediaItem);
        if (raw >= begin && raw < end &&
            (raw - begin) % sizeof(MediaItem) == 0) {
            const std::size_t pos = static_cast<std::size_t>((raw - begin) / sizeof(MediaItem));
            const std::uint64_t old_id = item->id;
            item->id = id;
            if (old_id != id) {
                index_.erase(old_id);
                index_[id] = pos;
                if (id >= next_id_) next_id_ = id + 1;
            }
            return;
        }
    }
    item->id = id;
    if (id >= next_id_) next_id_ = id + 1;
}

std::uint64_t MediaStore::NextId() { return next_id_++; }

void MediaStore::SetSources(std::vector<MediaSource> sources) {
    sources_ = std::move(sources);
}

const std::vector<MediaSource>& MediaStore::Sources() const { return sources_; }

void MediaStore::MarkAdded(std::uint64_t id) {
    // 같은 세대 창에서 remove 후 다시 추가되면 removed 표시를 지운다.
    Erase(pending_removed_, id);
    if (!Contains(pending_added_, id)) pending_added_.push_back(id);
    Erase(pending_updated_, id);  // added가 updated를 이긴다
}

void MediaStore::MarkUpdated(std::uint64_t id) {
    if (Contains(pending_added_, id)) return;  // 이 창에서는 여전히 "새 항목"
    if (!Contains(pending_updated_, id)) pending_updated_.push_back(id);
}

void MediaStore::MarkRemoved(std::uint64_t id) {
    Erase(pending_added_, id);
    Erase(pending_updated_, id);
    if (!Contains(pending_removed_, id)) pending_removed_.push_back(id);
}

bool MediaStore::Contains(const std::vector<std::uint64_t>& v, std::uint64_t id) {
    return std::find(v.begin(), v.end(), id) != v.end();
}

void MediaStore::Erase(std::vector<std::uint64_t>& v, std::uint64_t id) {
    v.erase(std::remove(v.begin(), v.end(), id), v.end());
}

}  // namespace jk::media
