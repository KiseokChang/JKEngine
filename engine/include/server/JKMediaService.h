#ifndef JKMEDIASERVICE_H
#define JKMEDIASERVICE_H

// jk::server::MediaService — 서버 미디어 인덱스의 수명·쿼리·변경·썸네일 배선
// (스펙 2026-11-28-media-index-gallery-design §4.4~§4.7, Task 7).
//
// 스레딩 판정(컨트롤러 룰링): **스캔 전체를 저장소 락으로 감싸지 않는다.**
// 복제-교체(clone-and-swap)를 쓴다 — 현재 저장소의 항목을 스캔 전용 저장소로
// 복사하고(락은 복사 동안만), 워커 스레드가 그 복제본에 MediaScanner::ScanRoot를
// 돌린 뒤, 결과를 짧은 락 안에서 라이브 저장소로 교체하고 세대를 올린다.
// 따라서:
//  - 쿼리는 스캔 완료를 기다리지 않는다(락 보유 시간 = Query 한 번).
//  - 첫 스캔 중에는 이전 스냅샷(또는 빈 인덱스)이 그대로 보이고 `scanning=true`,
//    `scanned`/`total_hint` 진행 카운터가 응답에 실린다. 부분 결과를 스캔
//    도중 노출하는 것은 v1.1 개선 — v1은 완료 시점 교체만 한다.
//
// 썸네일: ThumbService가 자체 워커를 소유한다. HandleThumbWanted는 락 안에서
// 요청 id를 저장소 항목으로 해석해 ThumbRequest로 바꾼 뒤(짧은 락) SetWanted로
// 최신 배치를 교체한다. 서버 루프가 PollThumbReady로 완료분을 회수해
// MediaThumbReady로 송신한다.
//
// v1 한계(의도된 범위):
//  - ThumbWanted에는 연결 id가 없다 — 서버 전체에 하나의 최신 배치만 유지한다
//    (갤러리 한 창 가정). 여러 앱이 동시에 배치를 게시하면 마지막 게시가 이긴다.
//  - MediaEvent 구독은 서버가 연결 id 집합으로 등록한다. 변경 이벤트는
//    PollEvents가 200ms 코얼레싱으로 내보낸다(스펙 §4.5, Task 9) — 서버 루프가
//    구독 연결에 MediaEvent로 송신한다.
//  - NotifyWritten은 내부 캡처 경로를 감시 디바운스 없이 즉시 확정한다
//    (스캔 워커에 즉시 경로로 넘겨 stable=true로 반영 — UI 루프는 I/O를 하지
//    않는다). 소스 밖 경로는 false.
//
// 반환 규약: HandleQuery/HandleMutate는 **빈 문자열 = 실패**다. 서버 분기는
// 이를 MediaReply.ok=0으로 보낸다(파스 불가 쿼리·미지원 op). 성공 응답은
// 항상 JSON이며 MediaItemsToJson / {"op":...} 형식이다.
//
// SetStoreForTest는 상태 없는 쿼리 경로 단정 전용이다 — 워커/스냅샷을 시작하지
// 않은 서비스에 외부 저장소를 꽂으면 HandleQuery/HandleThumbWanted가 그
// 저장소를 읽는다. 테스트 단일 스레드 전제.

#include <atomic>
#include <cstdint>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <set>
#include <unordered_map>
#include <string>
#include <thread>
#include <vector>

#include <media/JKMediaSnapshot.h>
#include <media/JKMediaStore.h>
#include <media/JKMediaThumb.h>
#include <media/JKMediaWatcher.h>

namespace jk::server {

// media.changed 이벤트 본문(스펙 §4.5): {"topic":"media.changed",
// "generation":"...", "added":["..."], "updated":[...], "removed":[...],
// "scanning":bool}. 64비트 id는 문자열 배열(전역 64비트 JSON 계약).
// 대량 변경은 배열 상한(2000)으로 자르고 truncated=true를 싣는다 — 앱은
// 이벤트 id만 쓰고 Query{ids}로 보강하며, 상한 초과는 resync로 수렴한다.
std::string MediaChangedEventToJson(std::uint64_t generation,
                                    const std::vector<std::uint64_t>& added,
                                    const std::vector<std::uint64_t>& updated,
                                    const std::vector<std::uint64_t>& removed,
                                    bool scanning, bool truncated = false);

class MediaService {
public:
    MediaService() = default;
    ~MediaService();

    MediaService(const MediaService&) = delete;
    MediaService& operator=(const MediaService&) = delete;

    // 소스 발견 → 스냅샷 로드(손상/스키마 불일치 = 무시+stderr 1행) →
    // 스캔 워커 시작 → 썸네일 서비스 시작. 재호출은 기존 워커를 먼저 정지한다.
    void Start(const std::string& stateDir);

    // 스캔 워커 join → 썸네일 워커 join → 스냅샷 원자 저장. 재호출 안전.
    void Stop();

    // JSON → MediaQuery → 저장소 Query → 응답 JSON. 실패 시 reply 비움.
    void HandleQuery(const std::string& json, std::string* reply);

    // op=trash|restore|empty|add_source|remove_source|reload_sources|rescan.
    // trash/restore는 상태 전이, empty는 명시 ids 중 휴지통 항목만 unlink +
    // Remove. add_source/remove_source는 settings.json의 flat "gallery.dirs"
    // 배열을 원자적으로 갱신한 뒤 소스를 재구축/재스캔한다(앱은 설정을 직접
    // 쓰지 않는다 — §4.3). reload_sources는 재구축, rescan은 재스캔만. 모두
    // {"ok":true,"op":...} 즉답(파일 쓰기 실패 = 빈 응답 = ok 0).
    // 입력: {"op":"add_source","path":"C:/pics"} / {"op":"trash","ids":[...]}
    //
    // empty 서버 정책(§4.2/§5.2): {"confirm":1} 없이는 아무것도 지우지 않고
    // {"ok":false,"error":"confirm_required"}로 답한다. 요청 항목의 소스가
    // Offline/PermissionDenied면 {"ok":false,"error":"unavailable"}로 변경
    // 없이 거부한다. 실제 unlink는 그 뒤에만 일어나며 매 건을 stderr에
    // 기록한다. 소스가 Ok인데 파일이 이미 없으면 "이미 사라짐"으로 성공
    // 처리하고 레코드를 지운다.
    void HandleMutate(const std::string& json, std::string* reply);

    // {"ids":[...],"class":"cell"|"view"} → 최신 ThumbWanted 배치 교체.
    // ids 부재/빈 배열 = 배치 비움. 원소는 문자열/숫자 모두 허용. class 누락
    // 또는 미지 값은 "cell".
    void HandleThumbWanted(const std::string& json);

    // 완료분을 out에 옮긴다(비운다). null이면 폐기.
    void PollThumbReady(std::vector<media::ThumbReady>* out);

    // 누적된 media.changed 이벤트를 out에 옮긴다(비운다). 200ms 코얼레싱 —
    // 첫 변경 후 200ms가 지나기 전에는 false. 서버 루프가 매 이터레이션
    // 호출해도 스캔/디스크 I/O를 하지 않는다(락 안에서 JSON 조립만).
    bool PollEvents(std::vector<std::string>* out);

    // 주기 재조정(스펙 §4.5, Task 9) — 서버 루프가 10분 간격, 구독자가 있을
    // 때만 호출한다. 소스를 재구축하고 전체 스캔을 요청한다(즉답, 비동기).
    void RequestReconcile();

    // 외부 쓰기 통지 — 경로가 등록 소스 아래면 감시 디바운스 없이 즉시
    // 확정(stat+정체성+메타 Upsert, pending=false)하고 이벤트를 큐잉한다.
    // 소스 밖/미시작 = false. 호출 스레드에서 파일 I/O를 하지 않는다.
    bool NotifyWritten(const std::string& path);

    // 테스트 전용 — HandleQuery/HandleThumbWanted가 이 저장소를 읽는다.
    void SetStoreForTest(media::MediaStore* store);

    // 테스트 전용 — 소스 집합을 주입한다. purge=true면 실제 remove_source/
    // reload_sources와 같은 "새 집합 밖 항목 제거 + 세대 증가 + 이벤트"를
    // 수행한다. 반환 = purge된 항목 수. 상태 없는 단일 스레드 전제.
    int SetSourcesForTest(std::vector<media::MediaSource> sources, bool purge);

private:
    void ScanLoop();
    // 호출자 mu_ 보유. sources_에 없는 source_id 항목을 제거하고, 제거가
    // 있으면 세대를 올리고 media.changed diff를 큐잉한다. 반환 = 제거 수.
    int PurgeItemsForRemovedSourcesLocked();
    void RunScanPass();
    // 스냅샷 저장 — saveMutex_로 모든 writer(스캔 워커·mutate 요청 스레드)를
    // 직렬화하고, 호출 시점의 라이브 세대보다 오래된 스냅샷은 쓰지 않는다
    // (mutate 직후 스캔의 옛 스냅샷이 새 상태를 덮는 경쟁 차단). 반환 = 기록됨.
    bool SaveSnapshotIfCurrent(media::MediaSnapshot snap);
    // 감시/NotifyWritten이 모은 경로를 증분 반영한다. stablePaths는 pending
    // 판정을 끄는 즉시 확정 집합(NotifyWritten). 디렉터리/소스 루트 경로는
    // 해당 소스 전체 재스캔으로 승격한다.
    void RunIncrementalPass(std::vector<std::string> paths,
                            std::vector<std::string> stablePaths);
    // 소스 목록이 바뀌었을 때 감시 루트를 재시작한다(mu_ 밖에서 호출).
    void RestartWatcher(std::vector<std::string> roots);
    // 이벤트 누적(mu_ 보유). 200ms 창의 첫 변경이 마감을 연다.
    void QueueEventLocked(const media::MediaDiff& diff);
    // 경로 → 소스 id(정규화 경로 기준). 없으면 false. mu_ 보유.
    bool SourceIdForPathLocked(const std::string& normalized,
                               std::uint32_t* out) const;

    mutable std::mutex mu_;
    std::mutex saveMutex_;  // 스냅샷 파일 writer 직렬화(스캔 vs mutate)
    std::condition_variable scanCv_;

    std::thread scanThread_;
    std::atomic<bool> stop_{false};
    bool scanRequested_ = false;
    bool scanning_ = false;

    std::string stateDir_;
    media::MediaStore store_;
    media::MediaStore* storeOverride_ = nullptr;  // 테스트 전용
    std::vector<media::MediaSource> sources_;
    std::uint32_t scanned_ = 0;
    std::uint32_t totalHint_ = 0;
    // HandleMutate가 올리는 변경 세대 — 스캔 복제 이후의 변경을 교체가
    // 덮어쓰지 않게 하는 가드(RunScanPass가 시작 시점 값을 기억하고 교체
    // 직전에 비교, 다르면 교체를 포기하고 재스캔을 요청한다).
    std::uint64_t mutationVersion_ = 0;

    // 감시(Task 9) — 감시 콜백은 mu_ 아래 DebounceQueue에 경로를 넣고 스캔
    // 워커를 깨운다. 즉시 확정 경로(NotifyWritten)는 별도 집합.
    media::MediaWatcher watcher_;
    media::DebounceQueue debounce_{ 500 };  // 스펙 §4.5 200-500ms
    std::set<std::string> immediatePaths_;  // mu_ 보유

    // media.changed 이벤트 누적(200ms 코얼레싱) — mu_ 보유.
    bool eventPending_ = false;
    std::int64_t eventDueMs_ = 0;
    std::uint64_t eventGeneration_ = 0;
    std::vector<std::uint64_t> eventAdded_;
    std::vector<std::uint64_t> eventUpdated_;
    std::vector<std::uint64_t> eventRemoved_;
    bool eventTruncated_ = false;

    // 증분 패스 스냅샷 저장 스로틀(ms) — 500ms 디바운스마다 전체 인덱스를
    // 다시 쓰면 대량 가져오기에서 디스크 폭주가 난다. 5초에 한 번만 저장하고,
    // 전체 스캔 패스는 항상 저장한다(스펙 §4.7 "변경 N건 또는 유휴"의 v1 근사).
    std::int64_t lastSnapshotMs_ = 0;

    // 객체 태그 워커(P2, 2026-12-07) — 스캔 교체 후 태그 없는 이미지 id를
    // 큐에 넣고 온디바이스 검출기로 순차 처리한다. Android 전용(데스크톱은
    // 검출기 없음 — 큐/워커를 만들지 않는다). 태그 없음도 tag_source=1로
    // 기록해 재검출 루프를 막는다.
    void StartTagWorker();
    void StopTagWorker();
    void TagLoop();
    void EnqueueUntaggedImages();  // mu_ 안에서 수집 후 tagMutex_ 큐로
    std::thread tagThread_;
    std::atomic<bool> tagStop_{false};
    std::condition_variable tagCv_;
    std::mutex tagMutex_;
    std::deque<std::uint64_t> tagQueue_;

    media::ThumbService thumbs_;

    // [2026-12-16 docs/128] 야간/충전 벡터 배치 워커(Android 전용).
    // 60초 주기로 정책(state/vector_batch.json 또는 기본 01-06시·충전·15%·
    // 500장)을 확인하고, 통과하면 폰 내장 llama-server(libllamaserver.so)를
    // 띄워 벡터 없는 이미지를 임베딩 → SetVector → sidecar 저장 → 종료.
    // 모델/서버 부재는 조용히 스킵하지 않고 1회 로그 후 대기(CLAUDE.md 규율).
    void StartVectorWorker();
    void StopVectorWorker();
    void VectorLoop();
    void RunVectorBatchOnce();
    std::thread vectorThread_;
    std::atomic<bool> vectorStop_{false};
    std::condition_variable vectorCv_;
    std::mutex vectorMutex_;
    void* vectorServerProc_ = nullptr;  // SpawnResult::process (vectorMutex_)
    void* vectorServerJob_ = nullptr;   // KillOnCloseJob — 셸 자식(llama) 트리 킬
    bool vectorModelWarned_ = false;
    bool vectorServerWarned_ = false;
    std::uint64_t vectorEmbedded_ = 0;  // 세션 누적(진단)

    // [2026-12-18 2순위] 질의측 텍스트 임베딩 — 검색어(semantic)를 텍스트 전용
    // llama-server(mmproj 없음, 127.0.0.1:18092)로 임베딩해 MediaQuery.vec를
    // 채운다(0.3s, 결과 캐시). MediaService 시작 시 백그라운드 로드, 부재 =
    // semantic 무시(텍스트 채널 폴백).
    void StartQueryEmbed();
    void StopQueryEmbed();
    bool QueryEmbed(const std::string& text, std::vector<float>* vec);
    std::mutex qembedMutex_;
    void* qembedProc_ = nullptr;
    void* qembedJob_ = nullptr;
    bool qembedWarned_ = false;
    std::unordered_map<std::string, std::vector<float>> qembedCache_;
};

}  // namespace jk::server

#endif  // JKMEDIASERVICE_H
