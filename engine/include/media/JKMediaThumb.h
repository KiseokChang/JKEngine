#ifndef JKMEDIATHUMB_H
#define JKMEDIATHUMB_H

// jk::media — 썸네일 키·렌디션·방향 (스펙
// 2026-11-28-media-index-gallery-design §4.6).
//
// 한 헤더에 두 층을 둔다:
//  - 순수 계산부: FitCell/FitView/ThumbPath/MediaStamp/RotateDims/
//    ApplyOrientation — 파일 I/O 없음(셀프테스트가 직접 링크해 단정).
//  - 서버 워커: ThumbService — 소스 디코드·축소·PNG 인코딩을 워커 스레드가
//    맡고 SetWanted/PollReady는 짧은 락만 잡는다(호출자 비블로킹 계약).
//
// 캐시 키는 경로가 아니라 (id, 클래스, 스탬프)다 — 같은 파일이 이동해도
// 캐시가 살아 있고, size+mtime이 바뀌면 스탬프가 바뀌어 무효화된다. cell과
// view는 클래스가 달라 서로의 렌디션을 덮어쓰지 않는다.
//
// 디코드 실패 = ThumbReady.ok=false. 서비스 수준 1회 재시도 금지(앱은 기본
// 타일 유지). 손상된 캐시 PNG만 원본에서 1회 재생성한다 — 소스 실패가 아니다.

#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace jk::media {

struct ThumbFit {
    int w = 0;
    int h = 0;
};

// src를 cellW x cellH 상자에 비율 유지로 맞춘다. 정수 내림, 업스케일 없음
// (이미 상자 안이면 원본 크기). 퇴화 입력(<=0)은 {0,0}.
ThumbFit FitCell(int srcW, int srcH, int cellW, int cellH);

// 장변(long edge)을 capLong 이하로 제한한다. 업스케일 없음.
ThumbFit FitView(int srcW, int srcH, int capLong = 2560);

// 디스크 캐시 경로: <stateDir>/media/thumbs/<id>_<cls>_<stamp>.png.
std::string ThumbPath(const std::string& stateDir, std::uint64_t id,
                      const char* cls, std::uint64_t stamp);

// MediaItem의 (size, mtime) → FNV-1a 64 스탬프. 같은 입력이면 항상 같다.
std::uint64_t MediaStamp(std::uint64_t size, std::int64_t mtime);

// EXIF 방향으로 회전한 뒤의 치수. 5..8(90/270도)은 w/h 교환, 1..4는 그대로.
ThumbFit RotateDims(int srcW, int srcH, std::uint8_t orientation);

// RGBA8 버퍼를 EXIF 방향으로 제자리 변환한다(2/4/5/7 거울 포함). 성공 시
// rgba/w/h를 갱신하고 true. 0/범위 밖·크기 불일치 = false(원본 미변경).
bool ApplyOrientation(std::vector<std::uint8_t>* rgba, int* w, int* h,
                      std::uint8_t orientation);

struct ThumbRequest {
    std::uint64_t id = 0;
    std::string path;         // 원본 UTF-8 경로
    std::uint64_t stamp = 0;  // MediaStamp(item.size, item.mtime)
    std::string cls;          // "cell" | "view"
    int w = 0;                // cell: 셀 폭 / view: 장변 상한(0 = 기본값)
    int h = 0;                // cell: 셀 높이
};

struct ThumbReady {
    std::uint64_t id = 0;
    std::string cls;
    std::string cache_path;
    int w = 0;
    int h = 0;
    bool ok = false;
};

// 서버 측 썸네일 생성기. 수명: Start() → SetWanted/PollReady 반복 → Stop().
// Stop은 워커를 조인한다(진행 중 1건은 끝낸 뒤 합류). Start 재호출은 기존
// 워커를 먼저 조인한다. SetWanted는 최신 배치로 대체하며, 이전 배치의
// 진행 중 결과는 세대 비교로 폐기한다. 현재 배치와 내용이 같으면 세대를
// 올리지 않고 즉시 반환한다 — UI가 매 프레임 같은 배치를 재게시해도 진행
// 결과가 stale로 폐기되지 않는다.
class ThumbService {
public:
    ThumbService() = default;
    ~ThumbService();
    ThumbService(const ThumbService&) = delete;
    ThumbService& operator=(const ThumbService&) = delete;

    void Start(const std::string& stateDir, int workers = 1);
    void Stop();
    void SetWanted(const std::vector<ThumbRequest>& wanted);
    void PollReady(std::vector<ThumbReady>* out);  // 완료분을 out에 옮기고 비운다

private:
    void WorkerLoop();
    ThumbReady Produce(const ThumbRequest& req) const;

    std::string state_dir_;
    std::vector<std::thread> threads_;

    mutable std::mutex mu_;
    std::condition_variable cv_;
    std::vector<ThumbRequest> wanted_;  // 최신 배치
    std::size_t next_index_ = 0;        // 현재 배치에서 다음에 집을 요청
    std::uint64_t generation_ = 0;      // 배치 세대(결과 폐기 판정)
    bool stop_ = false;
    std::vector<ThumbReady> ready_;
};

}  // namespace jk::media

#endif  // JKMEDIATHUMB_H
