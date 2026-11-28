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
//  - MediaEvent 구독은 서버가 연결 id 집합으로 등록만 한다(스캔 완료 이벤트
//    발행은 후속 — 앱은 연결 직후 resync 쿼리로 전체를 받는다).
//  - NotifyWritten은 경로가 등록 소스 아래일 때 전체 재스캔을 요청한다(소스
//    단위 부분 재스캔은 v1.1).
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
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <media/JKMediaStore.h>
#include <media/JKMediaThumb.h>

namespace jk::server {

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
    void HandleMutate(const std::string& json, std::string* reply);

    // {"ids":[...],"class":"cell"|"view"} → 최신 ThumbWanted 배치 교체.
    // ids 부재/빈 배열 = 배치 비움. 원소는 문자열/숫자 모두 허용. class 누락
    // 또는 미지 값은 "cell".
    void HandleThumbWanted(const std::string& json);

    // 완료분을 out에 옮긴다(비운다). null이면 폐기.
    void PollThumbReady(std::vector<media::ThumbReady>* out);

    // 외부 쓰기 통지 — 경로가 등록 소스 아래면 재스캔 요청. 소스 밖/미시작 =
    // false.
    bool NotifyWritten(const std::string& path);

    // 테스트 전용 — HandleQuery/HandleThumbWanted가 이 저장소를 읽는다.
    void SetStoreForTest(media::MediaStore* store);

private:
    void ScanLoop();
    void RunScanPass();

    mutable std::mutex mu_;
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

    media::ThumbService thumbs_;
};

}  // namespace jk::server

#endif  // JKMEDIASERVICE_H
