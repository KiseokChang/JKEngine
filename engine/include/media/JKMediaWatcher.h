#ifndef JKMEDIAWATCHER_H
#define JKMEDIAWATCHER_H

// jk::media::MediaWatcher — 미디어 소스 폴더 변경 감시 (스펙
// 2026-11-28-media-index-gallery-design §4.5, Task 9).
//
// 계약:
//  - Windows: 루트별 스레드가 ReadDirectoryChangesW(overlapped, 64KiB 버퍼,
//    하위 트리)로 변경을 받는다. 이벤트 하나마다 onChange(절대 경로 UTF-8,
//    generic '/')를 호출한다. 버퍼 오버플로(ERROR_NOTIFY_ENUM_DIR)는 변경
//    목록을 잃는 유일한 경우다 — 이때 onChange(루트 경로)를 호출해 호출자가
//    해당 소스 전체 재스캔을 예약하게 한다(루트 == 소스 루트이므로 서비스가
//    "디렉터리/루트 통지 = 전체 재스캔"으로 판정한다).
//  - posix: 3-5초 폴링 폴백. 첫 패스는 기준선만 만들고 발화하지 않는다.
//    두 번째 패스부터 추가/변경(size 또는 mtime)/삭제 파일 경로를 onChange로
//    하나씩 흘린다. 디렉터리 변경은 그 안의 파일 단위로 환산된다.
//  - onChange는 감시 스레드에서 호출된다 — 호출자는 짧은 락과 큐 삽입만 해야
//    한다(스캔/디스크 I/O 금지). Stop()은 모든 감시 스레드를 join한다.
//  - 실패한 루트(오프라인·권한)는 조용히 건너뛴다 — 인덱스 스캔이 정본이고,
//    감시는 신선도 가속일 뿐이다. Start는 "감시를 시작했다"만 뜻하며 true를
//    돌려준다.
//
// DebounceQueue는 순수 부품이다(파일 I/O·스레드 없음) — selftest media-9a가
// 규칙을 직접 단정한다. 같은 경로를 다시 Push하면 마감 시각만 연장되고
// (마지막 쓰기 기준 windowMs), TakeReady는 마감된 경로만 삽입 순서대로
// 넘겨준다.

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace jk::media {

class DebounceQueue {
public:
    explicit DebounceQueue(int windowMs);

    // path를 등록/연장한다. nowMs는 호출자 단조 시계(milliseconds).
    void Push(const std::string& path, int64_t nowMs);

    // 마감(nowMs >= push + windowMs)된 경로를 삽입 순서대로 out에 append하고
    // 큐에서 제거한다.
    void TakeReady(int64_t nowMs, std::vector<std::string>* out);

    // 가장 이른 마감 시각(ms). 비어 있으면 false.
    bool EarliestDueMs(int64_t* out) const;

    bool empty() const { return entries_.empty(); }

private:
    struct Entry {
        std::string path;
        int64_t due = 0;
    };
    int windowMs_;
    std::vector<Entry> entries_;
};

// 구현 상태(스레드 핸들·변경 콜백)는 TU 내부 정의 — 헤더는 전방선언만 둔다
// (windows.h를 헤더로 끌어오지 않는 경계, 스캐너 TU 선례).
struct MediaWatcherImpl;

class MediaWatcher {
public:
    MediaWatcher();
    ~MediaWatcher();

    MediaWatcher(const MediaWatcher&) = delete;
    MediaWatcher& operator=(const MediaWatcher&) = delete;

    // roots를 감시한다. 이미 실행 중이면 먼저 Stop한다(재호출 안전).
    bool Start(const std::vector<std::string>& roots,
               std::function<void(const std::string&)> onChange);

    // 모든 감시 스레드를 join한다. 재호출 안전.
    void Stop();

    bool running() const;

private:
    std::unique_ptr<MediaWatcherImpl> impl_;
};

}  // namespace jk::media

#endif  // JKMEDIAWATCHER_H
