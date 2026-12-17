#ifndef JKMEDIASTORE_H
#define JKMEDIASTORE_H

// jk::media::MediaStore — 서버 측 인메모리 미디어 인덱스 (스펙
// 2026-11-28-media-index-gallery-design §4.4). 단일 작성자(single-writer):
// 스캐너/핸들러가 한 스레드에서 호출하고 락을 두지 않는다. 저장소는 항목·
// 소스 상태를 단독 소유하며, 정렬/필터/페이지는 여기 안에서 수행한다(앱은
// 보이는 구간만 요청).
//
// 세대(generation) 규칙: BumpGeneration()이 스캔 패스 경계다. 그 사이의
// 추가/갱신/삭제 id를 누적했다가 BumpGeneration에서 last_diff_ 스냅샷으로
// 옮기고 세대를 1 올린다. Since(gen)은 v1 단순형 — gen >= 현재 세대면 빈
// diff, 그보다 과거면 마지막 스냅샷을 돌려준다(여러 세대를 거슬러 올라가는
// 이력 추적은 하지 않는다; 클라이언트는 resync로 복구한다).
//
// 포인터 수명: Upsert가 돌려주는 MediaItem* / Get의 포인터는 다음 변경
// (Upsert/Remove) 전까지만 유효하다 — 내부 vector 재할당·swap-remove 때문.

#include <cstddef>
#include <cstdint>
#include <unordered_map>
#include <vector>

#include <media/JKMediaModel.h>

namespace jk::media {

// §4.4 Query 계약. kinds/source_ids/ids가 빈 배열이면 "전체"(필터 없음).
// 단 ids가 비어있지 않으면 직접 조회 모드다 — kinds와 sort를 무시하고
// 일치 항목을 id 오름차순으로 돌려준다(설계 §4.4 "kinds/sort 무시").
struct MediaQuery {
    std::vector<MediaKind> kinds;
    std::vector<std::uint32_t> source_ids;
    std::vector<std::uint64_t> ids;
    bool include_trashed = false;
    bool resync = false;      // v1: 전체 스냅샷 요청 표식(서버 쿼리는 무상태)
    bool include_sources = false;
    enum class Sort { CapturedDesc, CapturedAsc, NameAsc, Relevance };
    Sort sort = Sort::CapturedDesc;
    std::uint64_t cursor = 0;  // offset(0부터)
    std::uint32_t limit = 200; // 기본 200, Query에서 [1,500]으로 클램프(0 → 200)
    // 텍스트 검색(2026-12-05): 공백 구분 토큰 AND, path(파일명 포함)에
    // 대소문자 무시(ASCII) 부분 일치. 최대 256바이트 — 초과는 파싱 fail-closed.
    // ids 직접 조회 모드는 텍스트를 무시한다(kinds/sort와 같은 우회 계약).
    std::string text;
    // 질의 벡터(P3, 2026-12-10) — 선택. 비어 있으면 기존 경로 그대로.
    // 텍스트와 함께 오면 RRF로 융합(태그/텍스트 순위 + 벡터 순위, k=60).
    // 차원은 저장 벡터와 같아야 하며(불일치 = 그 항목 제외), 최대 1024.
    // [2026-12-18] vec가 있으면 text는 **필터가 아니라 순위 채널**이다 —
    // 태그 불일치 항목도 벡터 채널에 실려 RRF 융합 결과에 포함된다.
    std::vector<float> vec;
    // [2026-12-18 질의측 임베딩] 검색어 원문 — 서버(MediaService)가 폰의
    // 텍스트 임베딩(llama-server, 0.3s)로 vec를 채운다. 최대 256B, fail-closed.
    // 임베딩 불가(모델 부재 등)면 vec 없이 text 채널만으로 응답(정직 폴백).
    std::string semantic;
};

struct MediaQueryResult {
    std::vector<MediaItem> items;
    std::uint64_t next_cursor = 0;  // 0 = 마지막 페이지
    std::uint32_t total_estimate = 0;  // 필터 후 전체 수(페이지 무관)
    std::uint64_t generation = 0;
    bool scanning = false;
    std::uint32_t scanned = 0;
    std::uint32_t total_hint = 0;
    std::vector<MediaSource> sources;  // include_sources일 때만 채운다
};

// 세대 간 증분. removed에 있는 id는 더 이상 Get되지 않는다.
struct MediaDiff {
    std::uint64_t generation = 0;
    std::vector<std::uint64_t> added;
    std::vector<std::uint64_t> updated;
    std::vector<std::uint64_t> removed;
};

class MediaStore {
public:
    // id==0이면 NextId()를 배정한다. 기존 id면 교체(updated), 새 id면
    // 추가(added). next_id_는 어떤 경우에도 id+1 이상을 유지한다.
    MediaItem* Upsert(MediaItem item);
    const MediaItem* Get(std::uint64_t id) const;
    std::size_t Size() const;  // 휴지통 포함 저장 항목 수

    // 저장 항목 전체(휴지통 포함)의 읽기 전용 뷰. 포인터/참조 수명은 다음
    // 변경(Upsert/Remove/SetTrashed) 전까지 — 내부 vector가 그대로일 때만.
    const std::vector<MediaItem>& Items() const;

    // 스캔 패스 청소: source_id 소속이면서 이번 패스에서 보지 못한(seen에
    // 없는) 항목을 제거하고 removed diff에 누적한다. 호출 계약 — 오류 0인
    // 완전한 패스에서만 부른다(스캐너가 오류/취소 시 건너뛴다). seen은 id
    // 목록이며 순서 무관·중복 무관.
    void RemoveUnseen(std::uint32_t source_id,
                      const std::vector<std::uint64_t>& seen);

    // 휴지통 표시. trashed=true면 trashed_at=now, expires_at=TrashExpiresAt(now).
    // 해제하면 두 시각을 0으로 되돌린다. 없는 id면 false.
    bool SetTrashed(std::uint64_t id, bool trashed, std::int64_t now);
    // 객체 태그(P2) — 검출기 결과 기록. 동일 값이면 no-op(업데이트/diff 없음).
    // 없는 id = false. 호출자가 세대 증가/이벤트 큐잉을 소유한다(Upsert 동형).
    bool SetTags(std::uint64_t id, std::vector<std::string> tags,
                 std::uint32_t source);
    // 벡터 채널(P3) — id별 임베딩. 스냅샷에는 직렬화하지 않는다(항목 JSON
    // 비대 방지). 영속화는 sidecar(`media_vectors.json`, JKVectorStore.h)가
    // 소유한다 — 야간 배치 결과가 재시작에도 살아남는다(docs/128).
    // 0 벡터/차원 불일치는 질의에서 제외.
    bool SetVector(std::uint64_t id, std::vector<float> vec);
    void ClearVectors();
    std::size_t VectorCount() const { return vectors_.size(); }
    // id의 벡터(없으면 nullptr). 포인터는 다음 변경까지 유효.
    const std::vector<float>* GetVector(std::uint64_t id) const;
    // 벡터가 있는 id 오름차순 — sidecar 저장의 결정론 순회.
    std::vector<std::uint64_t> VectorIds() const;

    // 제거(휴지통 비우기/소스 소실). swap-remove 후 인덱스를 보정한다.
    bool Remove(std::uint64_t id);

    // keepSourceIds에 없는 source_id 항목을 모두 제거한다(소스 제거 purge).
    // 휴지통 여부와 무관하게 지운다 — 소스가 사라지면 그 항목의 정본 경로도
    // 더 이상 유효하지 않다(§4.2 "소스 제거는 명시적 API에서만 purge").
    // 제거한 id를 오름차순으로 돌려준다(호출자는 BumpGeneration/이벤트/저장).
    std::vector<std::uint64_t> RemoveSourceIdsNotIn(
        const std::vector<std::uint32_t>& keepSourceIds);

    // 정렬: captured_desc(동률 id asc) / captured_asc(동률 id asc) /
    // name_asc(path, 동률 id asc) — q.ids가 비면. q.ids가 있으면 kinds/sort를
    // 무시하고 id 오름차순(include_trashed는 계속 적용). cursor는 필터·정렬
    // 후 offset, limit은 [1,500]으로 클램프(0 → 200, 스펙 §4.4).
    MediaQueryResult Query(const MediaQuery& q) const;

    // 요청 세대 이후의 변경 스냅샷(위 세대 규칙 참조).
    MediaDiff Since(std::uint64_t generation) const;

    std::uint64_t generation() const;
    void BumpGeneration();

    // 항목 id 지정. item이 저장소 내부 항목이면 인덱스 키도 함께 옮긴다.
    void SetItemId(MediaItem* item, std::uint64_t id);
    std::uint64_t NextId();  // 1부터 단조 증가

    // §4.4 Sources() — 소스(루트) 상태의 단일 소유자. 브리프 필수 목록 밖의
    // 최소 등록 경로지만, QueryResult::sources/include_sources가 의미를
    // 가지려면 필요하다(스캐너가 스캔 시작/종료 시 갱신).
    void SetSources(std::vector<MediaSource> sources);
    const std::vector<MediaSource>& Sources() const;

private:
    void MarkAdded(std::uint64_t id);
    void MarkUpdated(std::uint64_t id);
    void MarkRemoved(std::uint64_t id);
    static bool Contains(const std::vector<std::uint64_t>& v, std::uint64_t id);
    static void Erase(std::vector<std::uint64_t>& v, std::uint64_t id);

    std::vector<MediaItem> items_;
    std::unordered_map<std::uint64_t, std::size_t> index_;
    std::unordered_map<std::uint64_t, std::vector<float>> vectors_;
    std::vector<MediaSource> sources_;

    std::uint64_t generation_ = 0;
    std::uint64_t next_id_ = 1;

    MediaDiff last_diff_;  // 가장 최근 BumpGeneration 시점의 변경 스냅샷
    std::vector<std::uint64_t> pending_added_;
    std::vector<std::uint64_t> pending_updated_;
    std::vector<std::uint64_t> pending_removed_;
};

}  // namespace jk::media

#endif  // JKMEDIASTORE_H
