// jk::media::MediaWatcher 구현 — 헤더의 계약 주석이 단일 진실.
//
// Windows 경로는 ReadDirectoryChangesW(overlapped)를 루트별 스레드에서 돌린다.
// 취소는 공유 manual-reset 이벤트(stop)로 한다 — WaitForMultipleObjects가
// {overlapped 이벤트, stop}을 기다리므로 Stop()은 CancelIoEx 없이도 즉시
// 깨어날 수 있고, 종료 시에는 in-flight I/O를 CancelIoEx로 거둔 뒤 join한다
// (닫힌 핸들 위 in-flight I/O = UB).
//
// posix는 3-5초 폴링 폴백이다: 디렉터리를 걸어 (경로 → size+mtime) 맵을
// 만들고 이전 맵과 차분해 추가/변경/삭제 경로를 하나씩 흘린다.

#include <media/JKMediaWatcher.h>

#include <media/JKMediaModel.h>
#include <text/JKTextConv.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <map>
#include <string>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <unistd.h>
#endif

namespace jk::media {

namespace {

int64_t SteadyNowMs() {
    using namespace std::chrono;
    return duration_cast<milliseconds>(steady_clock::now().time_since_epoch())
        .count();
}

constexpr std::size_t kWatchBufferBytes = 64 * 1024;  // 스펙 §4.5
#if defined(__ANDROID__)
// Android /sdcard 전체 순회는 비싸다 — 주기를 늘리고 수동 새로고침을 출구로
// 둔다(MediaStore 관측자는 후속).
constexpr int kPollIntervalMs = 15000;
#else
constexpr int kPollIntervalMs = 4000;                 // posix 3-5초 폴백
#endif
constexpr int kScanMaxDepth = 16;

std::string NormalizeJoin(const std::string& root, const std::string& rel) {
    std::string out = root;
    if (!out.empty() && (out.back() == '/' || out.back() == '\\'))
        out.pop_back();
    std::string tail = rel;
    for (char& c : tail) {
        if (c == '\\') c = '/';
    }
    while (!tail.empty() && tail.front() == '/') tail.erase(tail.begin());
    if (tail.empty()) return out;
    return out + "/" + tail;
}

std::string NormalizeRoot(const std::string& root) {
    std::string out = root;
    while (!out.empty() && (out.back() == '/' || out.back() == '\\'))
        out.pop_back();
    return out;
}

bool SleepInterruptible(const std::atomic<bool>* stop, int totalMs) {
    // 100ms 슬라이스로 잘게 쪼개 Stop() 반응을 유지한다.
    for (int elapsed = 0; elapsed < totalMs; elapsed += 100) {
        if (stop->load()) return false;
        std::this_thread::sleep_for(
            std::chrono::milliseconds(std::min(100, totalMs - elapsed)));
    }
    return !stop->load();
}

}  // namespace

// ---- DebounceQueue -------------------------------------------------------

DebounceQueue::DebounceQueue(int windowMs)
    : windowMs_(windowMs < 0 ? 0 : windowMs) {}

void DebounceQueue::Push(const std::string& path, int64_t nowMs) {
    for (Entry& e : entries_) {
        if (e.path == path) {
            e.due = nowMs + windowMs_;
            return;
        }
    }
    entries_.push_back(Entry{ path, nowMs + windowMs_ });
}

void DebounceQueue::TakeReady(int64_t nowMs, std::vector<std::string>* out) {
    if (out == nullptr) return;
    std::vector<Entry> remain;
    remain.reserve(entries_.size());
    for (Entry& e : entries_) {
        if (nowMs >= e.due)
            out->push_back(std::move(e.path));
        else
            remain.push_back(std::move(e));
    }
    entries_.swap(remain);
}

bool DebounceQueue::EarliestDueMs(int64_t* out) const {
    if (out == nullptr || entries_.empty()) return false;
    int64_t minDue = entries_.front().due;
    for (const Entry& e : entries_) minDue = std::min(minDue, e.due);
    *out = minDue;
    return true;
}

// ---- MediaWatcher --------------------------------------------------------

struct MediaWatcherImpl {
    std::function<void(const std::string&)> onChange;
    std::vector<std::thread> threads;
    std::atomic<bool> stop{ false };

#if defined(_WIN32)
    void* stopEvent = nullptr;  // HANDLE (manual-reset)
#endif

    ~MediaWatcherImpl() { Stop(); }

    void Stop() {
        if (stop.exchange(true)) return;
#if defined(_WIN32)
        if (stopEvent != nullptr) SetEvent(static_cast<HANDLE>(stopEvent));
#endif
        for (std::thread& t : threads) {
            if (t.joinable()) t.join();
        }
        threads.clear();
#if defined(_WIN32)
        if (stopEvent != nullptr) {
            CloseHandle(static_cast<HANDLE>(stopEvent));
            stopEvent = nullptr;
        }
#endif
        stop = false;
        onChange = nullptr;
    }
};

namespace {
// 플랫폼 공통 — Windows 워처와 posix 폴링이 같은 콜백 경로를 쓴다.
void Emit(void* self, const std::string& path) {
    auto* impl = static_cast<MediaWatcherImpl*>(self);
    if (impl != nullptr && impl->onChange) impl->onChange(path);
}
}  // namespace

#if defined(_WIN32)

namespace {

void WatchWindowsRoot(MediaWatcherImpl* impl, std::string root) {
    const std::wstring wide = jk::text::Utf8ToUtf16(root);
    if (wide.empty()) return;
    HANDLE dir = CreateFileW(
        wide.c_str(), FILE_LIST_DIRECTORY,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
        OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED, nullptr);
    if (dir == INVALID_HANDLE_VALUE) return;
    HANDLE event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (event == nullptr) {
        CloseHandle(dir);
        return;
    }
    std::vector<unsigned char> buffer(kWatchBufferBytes);
    const DWORD filter = FILE_NOTIFY_CHANGE_FILE_NAME |
                         FILE_NOTIFY_CHANGE_DIR_NAME |
                         FILE_NOTIFY_CHANGE_LAST_WRITE |
                         FILE_NOTIFY_CHANGE_SIZE;

    for (;;) {
        if (impl->stop.load()) break;
        OVERLAPPED ov{};
        ov.hEvent = event;
        ResetEvent(event);
        const BOOL issued = ReadDirectoryChangesW(
            dir, buffer.data(), static_cast<DWORD>(buffer.size()), TRUE, filter,
            nullptr, &ov, nullptr);
        if (!issued) {
            if (GetLastError() != ERROR_IO_PENDING) break;
        }
        HANDLE waits[2] = { event, static_cast<HANDLE>(impl->stopEvent) };
        const DWORD waited = WaitForMultipleObjects(2, waits, FALSE, INFINITE);
        if (waited == WAIT_OBJECT_0 + 1) {
            // Stop — in-flight I/O를 거둔 뒤 루프를 나선다.
            CancelIoEx(dir, &ov);
            DWORD ignored = 0;
            GetOverlappedResult(dir, &ov, &ignored, TRUE);
            break;
        }
        if (waited != WAIT_OBJECT_0) break;  // WAIT_FAILED 등

        DWORD bytes = 0;
        if (!GetOverlappedResult(dir, &ov, &bytes, FALSE)) {
            const DWORD err = GetLastError();
            if (err == ERROR_NOTIFY_ENUM_DIR) {
                // 버퍼 오버플로 — 변경 목록을 잃었다. 루트 경로 통지 =
                // 호출자에게 "이 소스 전체 재스캔" 신호.
                Emit(impl, NormalizeRoot(root));
                continue;
            }
            if (err == ERROR_OPERATION_ABORTED) break;
            break;
        }
        if (bytes == 0) break;  // 디렉터리 핸들 소실

        // 레코드 경계 검사는 FileName 바로 앞(12바이트)까지만 본다 — sizeof
        // (FILE_NOTIFY_INFORMATION)는 WCHAR[1]+패딩이라 짧은 이름(1글자)의
        // 실제 레코드(14바이트)를 경계 밖으로 오판할 수 있다.
        constexpr std::size_t kNotifyHeader =
            offsetof(FILE_NOTIFY_INFORMATION, FileName);
        std::size_t off = 0;
        while (off + kNotifyHeader <= bytes) {
            const auto* info = reinterpret_cast<const FILE_NOTIFY_INFORMATION*>(
                buffer.data() + off);
            const std::size_t nameBytes = info->FileNameLength;
            if (off + kNotifyHeader + nameBytes > bytes) break;  // 손상
            const std::wstring name(info->FileName,
                                    nameBytes / sizeof(WCHAR));
            const std::string rel = jk::text::Utf16ToUtf8(name);
            if (!rel.empty()) Emit(impl, NormalizeJoin(root, rel));
            if (info->NextEntryOffset == 0) break;
            off += info->NextEntryOffset;
        }
    }

    CloseHandle(event);
    CloseHandle(dir);
}

}  // namespace

#else  // !_WIN32

namespace {

bool IsIgnoredDir(const std::string& name) { return IsIgnoredDirName(name); }

void CollectFiles(const std::string& root,
                  std::map<std::string, std::pair<std::uintmax_t, std::int64_t>>*
                      out) {
    namespace fs = std::filesystem;
    std::error_code ec;
    fs::recursive_directory_iterator it(
        fs::path(root), fs::directory_options::skip_permission_denied, ec);
    if (ec) return;
    const fs::recursive_directory_iterator end;
    for (; it != end; it.increment(ec)) {
        if (ec) break;
        const fs::directory_entry& entry = *it;
        std::error_code kindEc;
        const bool isDir = entry.is_directory(kindEc);
        if (kindEc) continue;
        const std::string path = entry.path().generic_string();
        if (isDir) {
            if (it.depth() >= kScanMaxDepth) {
                it.disable_recursion_pending();
                continue;
            }
            const std::string name = entry.path().filename().string();
            if (IsIgnoredDir(name)) it.disable_recursion_pending();
            continue;
        }
        std::error_code fileEc;
        if (!entry.is_regular_file(fileEc) || fileEc) continue;
        // 미디어만 추적한다 — /sdcard 전체 파일 맵은 비용·메모리가 크다.
        MediaKind kind{};
        bool decodable = false;
        if (!ClassifyMediaPath(path, &kind, &decodable)) continue;
        std::error_code timeEc;
        const auto wt = entry.last_write_time(timeEc);
        std::error_code sizeEc;
        const std::uintmax_t size = entry.file_size(sizeEc);
        const std::int64_t mtime =
            timeEc ? 0
                   : static_cast<std::int64_t>(
                         fs::file_time_type::clock::to_sys(wt)
                             .time_since_epoch()
                             .count());
        (*out)[path] = { sizeEc ? 0 : size, mtime };
    }
}

void WatchPosixRoot(MediaWatcherImpl* impl, std::string root) {
    std::map<std::string, std::pair<std::uintmax_t, std::int64_t>> previous;
    bool baseline = false;
    for (;;) {
        if (impl->stop.load()) return;
        std::map<std::string, std::pair<std::uintmax_t, std::int64_t>> current;
        CollectFiles(root, &current);
        if (!baseline) {
            previous = std::move(current);  // 첫 패스 = 기준선(발화 없음)
            baseline = true;
        } else {
            for (const auto& kv : current) {
                auto old = previous.find(kv.first);
                if (old == previous.end() || old->second != kv.second)
                    Emit(impl, kv.first);
            }
            for (const auto& kv : previous) {
                if (current.find(kv.first) == current.end())
                    Emit(impl, kv.first);
            }
            previous = std::move(current);
        }
        if (!SleepInterruptible(&impl->stop, kPollIntervalMs)) return;
    }
}

}  // namespace

#endif

MediaWatcher::MediaWatcher() = default;

MediaWatcher::~MediaWatcher() = default;

bool MediaWatcher::Start(const std::vector<std::string>& roots,
                         std::function<void(const std::string&)> onChange) {
    Stop();
    impl_ = std::make_unique<MediaWatcherImpl>();
    impl_->onChange = std::move(onChange);
#if defined(_WIN32)
    impl_->stopEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (impl_->stopEvent == nullptr) return false;
#endif
    for (const std::string& rawRoot : roots) {
        const std::string root = NormalizeRoot(rawRoot);
        if (root.empty()) continue;
#if defined(_WIN32)
        impl_->threads.emplace_back(WatchWindowsRoot, impl_.get(), root);
#else
        impl_->threads.emplace_back(WatchPosixRoot, impl_.get(), root);
#endif
    }
    return true;
}

void MediaWatcher::Stop() {
    if (!impl_) return;
    impl_->Stop();
    impl_.reset();
}

bool MediaWatcher::running() const {
    return impl_ != nullptr && !impl_->threads.empty();
}

}  // namespace jk::media
