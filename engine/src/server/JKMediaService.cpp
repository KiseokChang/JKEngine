// jk::server::MediaService 구현 — 헤더의 스레딩·반환 계약 참조.
//
// 스캔 경로 핵심: 라이브 저장소는 쿼리/변경/교체에서만 짧게 잠그고, 워커는
// 그 복제본을 밖에서 스캔한다. 교체 시에만 락을 잡고 세대를 올린다.

#include <server/JKMediaService.h>

#include <agent/JKAgentJson.h>
#include <json/JKJson.h>
#include <media/JKMediaJson.h>
#include <media/JKMediaScanner.h>
#include <media/JKMediaSnapshot.h>
#include <media/JKTagDetector.h>
#include <media/JKVectorBatch.h>   // docs/128 — 야간 배치 정책(후속 워커 공용)
#include <media/JKVectorStore.h>   // docs/128 — 벡터 sidecar 로드/저장
#if defined(__ANDROID__)
#include <jkhooks_android.h>       // JkPowerState (약한 JNI 훅)
#include <media/JKEmbedClient.h>   // llama-server /v1/embeddings 클라이언트
#include <fs/JKFs.h>
#include <net/JKNet.h>
#include <process/JKProcess.h>
#include <unistd.h>
#endif
#include <port/JKCrtShim.h>
#include <server/JKMediaSources.h>
#include <text/JKTextConv.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <system_error>
#include <utility>

namespace jk::server {
namespace {

// 스캔 깊이 — 스펙 §4.3.1 기본 최대 깊이 16.
constexpr int kScanMaxDepth = 16;
constexpr std::size_t kMaxThumbBatch = 512;

// 64비트 id 배열 파서 — JKMediaJson의 스칼라 배열은 문자열 원소를 쓰지만
// 서버는 외부 생산자의 숫자 원소도 받아준다(와이어 append-only 관용 계약).
// raw는 "[...]" 형태여야 하고, 실패 시 out은 비어 있지 않은 상태로 남을 수
// 있다 — 호출부는 반환값으로 판정한다.
bool ParseIdArray(const std::string& raw, std::vector<std::uint64_t>* out) {
    out->clear();
    std::size_t i = 0;
    auto skipWs = [&raw, &i] {
        while (i < raw.size() && std::isspace(static_cast<unsigned char>(raw[i])))
            ++i;
    };
    skipWs();
    if (i >= raw.size() || raw[i] != '[') return false;
    ++i;
    for (;;) {
        skipWs();
        if (i >= raw.size()) return false;
        if (raw[i] == ']') {
            ++i;
            break;
        }
        std::string token;
        if (raw[i] == '"') {
            ++i;
            while (i < raw.size() && raw[i] != '"') {
                if (raw[i] == '\\') return false;  // id에 이스케이프 불필요
                token.push_back(raw[i++]);
            }
            if (i >= raw.size()) return false;
            ++i;  // 닫는 인용부호
        } else {
            while (i < raw.size() && raw[i] != ',' && raw[i] != ']' &&
                   !std::isspace(static_cast<unsigned char>(raw[i])))
                token.push_back(raw[i++]);
        }
        if (token.empty()) return false;
        char* end = nullptr;
        if (token[0] == '-') return false;
        const unsigned long long v = std::strtoull(token.c_str(), &end, 10);
        if (end == token.c_str() || *end != '\0') return false;
        out->push_back(static_cast<std::uint64_t>(v));
        skipWs();
        if (i < raw.size() && raw[i] == ',') {
            ++i;
            continue;
        }
        if (i < raw.size() && raw[i] == ']') {
            ++i;
            break;
        }
        return false;
    }
    skipWs();
    return i == raw.size();
}

std::string NormalizePath(const std::string& raw) {
    if (raw.empty()) return std::string();
    namespace fs = std::filesystem;
#ifdef _WIN32
    const std::wstring wide = jk::text::Utf8ToUtf16(raw);
    if (wide.empty()) return std::string();
    std::string p = jk::text::Utf16ToUtf8(fs::path(wide).generic_wstring());
#else
    std::string p = fs::path(raw).generic_string();
#endif
    while (!p.empty() && p.back() == '/') p.pop_back();
    return p;
}

std::string SnapshotPath(const std::string& stateDir) {
    if (stateDir.empty()) return std::string();
    std::string dir = stateDir;
    while (!dir.empty() && (dir.back() == '/' || dir.back() == '\\'))
        dir.pop_back();
    return dir + "/media_index.json";
}

// 소스 관리(Task 8) — settings.json은 서버(인덱스)가 단일 소유자다. 앱은
// MediaMutate{op:add_source|remove_source,path}만 보내고, 여기서 flat
// "gallery.dirs" 배열을 원자적으로 갱신한다(설계 §4.3/§5.3).
std::string SettingsPath(const std::string& stateDir) {
    if (stateDir.empty()) return std::string();
    std::string dir = stateDir;
    while (!dir.empty() && (dir.back() == '/' || dir.back() == '\\'))
        dir.pop_back();
    return dir + "/settings.json";
}

constexpr std::size_t kMaxSettingsBytes = 1024 * 1024;
constexpr std::size_t kMaxEventIds = 2000;  // 이벤트 배열 상한(대량 변경)
constexpr int64_t kEventCoalesceMs = 200;   // 스펙 §4.5
constexpr int64_t kPendingRetryMs = 500;    // 외부 쓰기 안정화 대기
constexpr const char* kTopicMediaChanged = "media.changed";

int64_t NowMs() {
    using namespace std::chrono;
    return duration_cast<milliseconds>(steady_clock::now().time_since_epoch())
        .count();
}

enum class SettingsReadStatus { Missing, Ok, Failed };

// 설정 파일 전체 읽기 — **부분 읽기 금지**. 부재 = Missing(신규 {} 허용),
// 열기 실패·읽기 오류·1MiB 초과 = Failed(호출자는 변경을 거부해야 한다:
// 잘린 텍스트를 "{}"로 대체하면 다른 키를 통째로 덮어쓴다 — Task 9 rider).
SettingsReadStatus ReadSettingsFile(const std::string& path, std::string* out) {
    out->clear();
    std::FILE* f = nullptr;
    if (jk::crt::FopenS(&f, path.c_str(), "rb") != 0 || f == nullptr) {
        std::error_code ec;
        if (!std::filesystem::exists(std::filesystem::path(path), ec) && !ec)
            return SettingsReadStatus::Missing;
        return SettingsReadStatus::Failed;
    }
    char chunk[4096];
    std::size_t n = 0;
    while ((n = std::fread(chunk, 1, sizeof(chunk), f)) > 0) {
        out->append(chunk, n);
        if (out->size() > kMaxSettingsBytes) {
            std::fclose(f);
            out->clear();
            return SettingsReadStatus::Failed;  // 상한 초과 = 읽기 실패
        }
    }
    const bool ok = std::ferror(f) == 0;
    std::fclose(f);
    if (!ok) {
        out->clear();
        return SettingsReadStatus::Failed;
    }
    return SettingsReadStatus::Ok;
}

// 원자적 쓰기 — JKMediaSnapshot::WriteAtomic과 같은 .tmp→rename(.bak 사다리)
// 계약. 설정 파일은 인덱스가 단일 writer이므로 이 경로만 갱신한다.
bool WriteAtomicSettings(const std::string& path, const std::string& data) {
    namespace fs = std::filesystem;
    std::error_code ec;
    if (fs::is_directory(path, ec) && !ec) return false;
    const std::string tmp = path + ".tmp";
    const std::string bak = path + ".bak";
    std::FILE* f = nullptr;
    if (jk::crt::FopenS(&f, tmp.c_str(), "wb") != 0 || f == nullptr) return false;
    const std::size_t written = std::fwrite(data.data(), 1, data.size(), f);
    const int closeRc = std::fclose(f);
    if (written != data.size() || closeRc != 0) {
        std::remove(tmp.c_str());
        return false;
    }
    ec.clear();
    fs::rename(tmp, path, ec);
    if (!ec) return true;
    fs::remove(bak, ec);
    ec.clear();
    fs::rename(path, bak, ec);
    if (ec) {
        std::remove(tmp.c_str());
        return false;
    }
    ec.clear();
    fs::rename(tmp, path, ec);
    if (ec) {
        std::error_code restoreEc;
        fs::rename(bak, path, restoreEc);
        std::remove(tmp.c_str());
        return false;
    }
    std::error_code bakEc;
    fs::remove(bak, bakEc);
    return true;
}

// 현재 settings.json 텍스트의 flat "gallery.dirs" 배열(원문 보존).
std::vector<std::string> ReadGalleryDirs(const std::string& text) {
    std::vector<std::string> out;
    if (text.empty()) return out;
    const jk::agent::AgentJson root(text);
    if (!root.ok()) return out;
    int n = 0;
    if (!root.GetArraySize("gallery.dirs", n) || n <= 0) return out;
    if (n > 64) n = 64;
    for (int i = 0; i < n; ++i) {
        std::string value;
        if (root.GetArrValStr("gallery.dirs", i, value) && !value.empty())
            out.push_back(std::move(value));
    }
    return out;
}

// RewriteGalleryDirsText는 settings.json의 단일 소유 모듈(JKMediaSources.cpp)로
// 이동했다(Task 9 rider) — 문자열 리터럴을 존중하는 JSON-aware 교체.

// 파일 unlink — Windows는 UTF-8 → UTF-16 경유(한글 경로). 이미 없는 파일은
// "제거 성공"으로 본다(휴지통 비우기의 멱등 계약).
bool RemoveFileUtf8(const std::string& path) {
    namespace fs = std::filesystem;
    std::error_code ec;
#ifdef _WIN32
    const std::wstring wide = jk::text::Utf8ToUtf16(path);
    if (wide.empty()) return false;
    const fs::path p(wide);
    if (!fs::exists(p, ec)) return !ec;
    ec.clear();
    return fs::remove(p, ec) && !ec;
#else
    const fs::path p(path);
    if (!fs::exists(p, ec)) return !ec;
    ec.clear();
    return fs::remove(p, ec) && !ec;
#endif
}

// 스냅샷 → 저장소. MediaStore에는 next_id/generation 세터가 없으므로 공개
// API(NextId/BumpGeneration)로 재생한다. next_id는 절대 뒤로 가지 않는다 —
// 재생 중 한 칸을 더 소비할 수 있지만 id 재사용보다 안전하다.
void LoadSnapshotIntoStore(const media::MediaSnapshot& snap, media::MediaStore* store) {
    for (const media::MediaItem& it : snap.items) {
        if (it.id == 0) continue;
        media::MediaItem copy = it;
        store->Upsert(std::move(copy));
    }
    // 재생 상한 — 손상/악의 스냅샷의 거대 카운터로 기동이 멈추지 않게.
    constexpr std::uint64_t kReplayCap = 1000000;
    std::uint64_t spent = 0;
    while (store->NextId() + 1 < snap.next_id && spent < kReplayCap) ++spent;
    for (std::uint64_t i = 0; i < snap.generation && i < kReplayCap; ++i)
        store->BumpGeneration();
}

// 라이브 저장소 → 스냅샷. next_id는 NextId() 프로브로 얻는다(한 칸 소비는
// id 재사용 방지에 유리). 호출자는 락을 보유한다.
media::MediaSnapshot MakeSnapshot(media::MediaStore* store) {
    media::MediaSnapshot snap;
    snap.epoch = static_cast<std::uint64_t>(std::time(nullptr));
    snap.generation = store->generation();
    snap.items = store->Items();
    snap.next_id = store->NextId();
    return snap;
}

std::uint32_t ClampToU32(std::size_t v) {
    return v > 0xFFFFFFFFu ? 0xFFFFFFFFu : static_cast<std::uint32_t>(v);
}

media::MediaSource::Status StatusFromScanError(const std::string& err) {
    if (err == "not_found") return media::MediaSource::Status::Offline;
    if (err == "denied") return media::MediaSource::Status::PermissionDenied;
    if (err == "io") return media::MediaSource::Status::Error;
    return media::MediaSource::Status::Degraded;
}

std::string MutateReply(const std::string& op, int changed, int failed) {
    std::string out = "{\"op\":";
    out += jk::json::Quote(op);
    out += ",\"ok\":true,\"changed\":";
    out += std::to_string(changed);
    out += ",\"failed\":";
    out += std::to_string(failed);
    out += "}";
    return out;
}

// 정규화 경로가 어느 소스 아래인가(루트 자신 포함). 비활성 소스는 제외.
// root가 주어지면 매칭된 소스 루트 경로도 돌려준다 — ScanPath의 제외/깊이
// 판정이 전체 스캐너와 같은 기준(루트 상대)을 쓰게 하기 위함.
bool FindSourceForPath(const std::vector<media::MediaSource>& sources,
                       const std::string& normalized, std::uint32_t* out,
                       std::string* root) {
    if (out == nullptr) return false;
    for (const media::MediaSource& src : sources) {
        if (!src.enabled || src.path.empty()) continue;
        if (normalized == src.path ||
            (normalized.size() > src.path.size() &&
             normalized.compare(0, src.path.size(), src.path) == 0 &&
             normalized[src.path.size()] == '/')) {
            *out = src.id;
            if (root != nullptr) *root = src.path;
            return true;
        }
    }
    return false;
}

bool SourceIdForPathList(const std::vector<media::MediaSource>& sources,
                         const std::string& normalized,
                         std::uint32_t* out) {
    std::string ignored;
    return FindSourceForPath(sources, normalized, out, &ignored);
}

std::vector<std::string> WatchRoots(const std::vector<media::MediaSource>& sources) {
    std::vector<std::string> out;
    for (const media::MediaSource& src : sources) {
        if (!src.enabled || src.path.empty()) continue;
        out.push_back(src.path);
    }
    return out;
}

const media::MediaItem* FindItemByPath(const media::MediaStore& store,
                                       const std::string& path,
                                       std::uint32_t sourceId) {
    for (const media::MediaItem& it : store.Items()) {
        if (it.source_id == sourceId && it.path == path) return &it;
    }
    return nullptr;
}

std::string IdArrayJson(const std::vector<std::uint64_t>& ids) {
    std::string out = "[";
    for (std::size_t i = 0; i < ids.size(); ++i) {
        if (i != 0) out += ',';
        out += jk::json::Quote(std::to_string(ids[i]));
    }
    out += "]";
    return out;
}

}  // namespace

std::string MediaChangedEventToJson(std::uint64_t generation,
                                    const std::vector<std::uint64_t>& added,
                                    const std::vector<std::uint64_t>& updated,
                                    const std::vector<std::uint64_t>& removed,
                                    bool scanning, bool truncated) {
    std::string out = "{\"topic\":";
    out += jk::json::Quote(kTopicMediaChanged);
    out += ",\"generation\":";
    out += jk::json::Quote(std::to_string(generation));
    out += ",\"added\":";
    out += IdArrayJson(added);
    out += ",\"updated\":";
    out += IdArrayJson(updated);
    out += ",\"removed\":";
    out += IdArrayJson(removed);
    out += ",\"scanning\":";
    out += scanning ? "true" : "false";
    if (truncated) out += ",\"truncated\":true";
    out += "}";
    return out;
}

MediaService::~MediaService() { Stop(); }

void MediaService::Start(const std::string& stateDir) {
    Stop();  // 재호출 안전 — 기존 워커 join + 이전 스냅샷 저장.

    std::vector<std::string> roots;
    {
        std::lock_guard<std::mutex> lock(mu_);
        stateDir_ = stateDir;
        if (!stateDir_.empty()) {
            std::error_code ec;
            std::filesystem::create_directories(
                std::filesystem::path(stateDir_), ec);
        }
        stop_ = false;
        scanRequested_ = false;
        scanning_ = false;
        scanned_ = 0;
        totalHint_ = 0;
        mutationVersion_ = 0;
        storeOverride_ = nullptr;
        store_ = media::MediaStore{};
        // 이벤트/감시 상태 초기화(재시작에서 이전 창의 잔재를 물려받지 않는다).
        eventPending_ = false;
        eventDueMs_ = 0;
        eventGeneration_ = 0;
        eventAdded_.clear();
        eventUpdated_.clear();
        eventRemoved_.clear();
        eventTruncated_ = false;
        lastSnapshotMs_ = 0;
        debounce_ = media::DebounceQueue(500);
        immediatePaths_.clear();

        sources_ = BuildMediaSources(stateDir_);
        std::string err;
        media::MediaSnapshot snap;
        if (media::LoadMediaSnapshot(SnapshotPath(stateDir_), &snap, &err)) {
            LoadSnapshotIntoStore(snap, &store_);
        } else if (err != "io") {
            // 손상/스키마 불일치 = 무시 + 1행 로그(조용한 리셋 금지, 스펙 §4.7).
            std::fprintf(stderr, "media: snapshot ignored (%s)\n", err.c_str());
        }
        // [docs/128] 야간 배치 결과 sidecar 로드 — 항목 id+경로가 일치하는
        // 레코드만 적용(경로 변경 = stale). 파손/차원 불일치는 0건(다음 배치가
        // 다시 만든다). 스캔 복제(local = store_)가 vectors_까지 복사하므로
        // 첫 스캔 교체 뒤에도 유지된다.
        const int vectorsLoaded =
            media::LoadVectorsIntoStore(stateDir_, &store_);
        if (vectorsLoaded > 0) {
            std::fprintf(stderr, "media: vectors loaded %d\n", vectorsLoaded);
        }
        store_.SetSources(sources_);
        roots = WatchRoots(sources_);
        scanRequested_ = true;
        // 요청 시점부터 "스캔 중"으로 정직하게 표시한다 — 워커가 집기 전에
        // 들어온 쿼리가 완료 상태로 오인해 앱이 폴링을 멈추는 레이스를 막는다.
        scanning_ = true;
    }

    thumbs_.Start(stateDir_, 1);
    RestartWatcher(std::move(roots));
    scanThread_ = std::thread([this] { ScanLoop(); });
    StartTagWorker();
    EnqueueUntaggedImages();  // 복원 스냅샷의 태그 없는 이미지(첫 업데이트)
    StartVectorWorker();      // docs/128 — 야간/충전 벡터 배치(Android)
    StartQueryEmbed();        // 2026-12-18 — 질의측 텍스트 임베딩(Android)
}

void MediaService::Stop() {
    // 감시를 먼저 멈춘다 — 콜백이 디바운스 큐에 더 넣지 않게(join 후 스캔
    // 워커 종료). watcher_.Stop은 mu_를 잡지 않으므로 콜백과 교착 없음.
    watcher_.Stop();
    {
        std::lock_guard<std::mutex> lock(mu_);
        stop_ = true;
    }
    scanCv_.notify_all();
    if (scanThread_.joinable()) scanThread_.join();
    StopTagWorker();
    StopVectorWorker();
    StopQueryEmbed();
    thumbs_.Stop();

    std::string dir;
    media::MediaSnapshot snap;
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (!stateDir_.empty()) {
            dir = stateDir_;
            snap = MakeSnapshot(&store_);
            // [docs/128] 야간 배치 벡터 sidecar 저장 — 워커/스캔이 모두 join된
            // 뒤라 여기서는 저장소가 정지 상태다(짧은 락 유지, 종료 경로 한정).
            if (!media::SaveVectorsFromStore(stateDir_, store_)) {
                std::fprintf(stderr, "media: vector sidecar save failed\n");
            }
        }
        scanning_ = false;
        scanRequested_ = false;
        stop_ = false;
    }
    if (!dir.empty()) {
        SaveSnapshotIfCurrent(std::move(snap));
        std::lock_guard<std::mutex> lock(mu_);
        stateDir_.clear();
    }
}

bool MediaService::SaveSnapshotIfCurrent(media::MediaSnapshot snap) {
    // 모든 스냅샷 writer를 직렬화한다 — SaveMediaSnapshot은 고정 ".tmp"를
    // 쓰므로 두 writer가 겹치면 부분 파일이 남을 수 있었다.
    std::lock_guard<std::mutex> saveLock(saveMutex_);
    std::string dir;
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (storeOverride_ != nullptr || stateDir_.empty()) return false;
        // mutate가 이미 더 새 세대를 올렸다면 스캔의 옛 스냅샷은 버린다.
        if (snap.generation < store_.generation()) return false;
        dir = stateDir_;
    }
    std::string err;
    if (!media::SaveMediaSnapshot(snap, SnapshotPath(dir), &err)) {
        std::fprintf(stderr, "media: snapshot save failed (%s)\n", err.c_str());
        return false;
    }
    return true;
}

void MediaService::ScanLoop() {
    for (;;) {
        bool full = false;
        std::vector<std::string> ready;
        std::vector<std::string> immediate;
        {
            std::unique_lock<std::mutex> lock(mu_);
            for (;;) {
                if (stop_.load()) return;
                if (scanRequested_) {
                    scanRequested_ = false;
                    scanning_ = true;
                    scanned_ = 0;
                    totalHint_ = 0;
                    full = true;
                    break;
                }
                // 즉시 확정(NotifyWritten)이 디바운스를 앞선다.
                if (!immediatePaths_.empty()) {
                    immediate.assign(immediatePaths_.begin(),
                                     immediatePaths_.end());
                    immediatePaths_.clear();
                    debounce_.TakeReady(NowMs(), &ready);
                    break;
                }
                int64_t due = 0;
                if (!debounce_.EarliestDueMs(&due)) {
                    scanCv_.wait(lock);
                    continue;
                }
                const int64_t now = NowMs();
                if (now >= due) {
                    debounce_.TakeReady(now, &ready);
                    if (!ready.empty()) break;
                    // 마감이 now와 같았던 경계 — 시계 눈금 하나만 기다린다.
                    scanCv_.wait_for(lock, std::chrono::milliseconds(1));
                    continue;
                }
                scanCv_.wait_for(lock, std::chrono::milliseconds(due - now));
            }
        }
        if (full) {
            RunScanPass();
        } else {
            RunIncrementalPass(std::move(ready), std::move(immediate));
        }
        {
            std::lock_guard<std::mutex> lock(mu_);
            // 방금 패스 도중 새 요청(NotifyWritten/reload/rescan)이 들어왔으면
            // "스캔 중"을 유지한다 — false로 내렸다가 다음 반복에서 다시 true로
            // 올리는 사이에 쿼리가 들어오면 앱이 폴링을 멈춘다.
            scanning_ = scanRequested_;
            scanned_ = ClampToU32(store_.Size());
            totalHint_ = scanned_;
        }
    }
}

void MediaService::RunScanPass() {
    media::MediaStore local;
    std::vector<media::MediaSource> sources;
    std::uint64_t versionAtCopy = 0;
    {
        // 복제만 락 안 — 스캔 자체는 락 밖(스레딩 판정).
        std::lock_guard<std::mutex> lock(mu_);
        local = store_;
        sources = sources_;
        versionAtCopy = mutationVersion_;
    }

    for (media::MediaSource& src : sources) {
        if (!src.enabled) continue;
        src.status = media::MediaSource::Status::Scanning;
        media::ScanStats stats;
        std::string err;
        const bool ok = media::MediaScanner::ScanRoot(
            src.path, src.id, kScanMaxDepth, local, &stats,
            [this] { return stop_.load(); }, &err);
        if (stop_.load()) return;  // 취소 — 교체하지 않는다(이전 스냅샷 유지).
        src.status = ok ? media::MediaSource::Status::Ok
                        : StatusFromScanError(err);
        if (!ok) src.last_error = err;
        src.last_scan = static_cast<std::int64_t>(std::time(nullptr));
        {
            std::lock_guard<std::mutex> lock(mu_);
            scanned_ = ClampToU32(local.Size());
        }
    }

    local.BumpGeneration();
    const std::uint64_t gen = local.generation();

    // 소스별 항목 수 — 스캔 완료 후 한 번만 센다.
    std::vector<std::uint32_t> counts(sources.size(), 0);
    for (const media::MediaItem& it : local.Items()) {
        for (std::size_t i = 0; i < sources.size(); ++i) {
            if (sources[i].id == it.source_id) {
                ++counts[i];
                break;
            }
        }
    }
    for (std::size_t i = 0; i < sources.size(); ++i) {
        sources[i].item_count = counts[i];
        sources[i].generation = gen;
    }
    local.SetSources(sources);

    media::MediaSnapshot snap;
    bool retry = false;
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (stop_.load()) return;
        // 스캔 복제 이후 HandleMutate가 라이브 저장소를 바꿨다면 교체가 그
        // 변경(휴지통 표시/삭제)을 되돌린다 — 교체를 포기하고 재스캔한다.
        if (mutationVersion_ != versionAtCopy) {
            scanRequested_ = true;
            retry = true;
        } else {
            const std::uint64_t prevGen = store_.generation();
            store_ = std::move(local);
            sources_ = sources;
            // 패스 도중 들어온 재스캔 요청이 있으면 계속 "스캔 중" — 교체 직후
            // 쿼리가 완료로 오인하지 않게(ScanLoop 꼬리와 같은 규칙).
            scanning_ = scanRequested_;
            scanned_ = ClampToU32(store_.Size());
            totalHint_ = scanned_;
            if (prevGen != store_.generation())
                QueueEventLocked(store_.Since(prevGen));
            snap = MakeSnapshot(&store_);
        }
    }
    if (retry) return;  // 스캔 루프가 scanRequested_를 다시 집는다.
    if (SaveSnapshotIfCurrent(std::move(snap))) {
        std::lock_guard<std::mutex> lock(mu_);
        lastSnapshotMs_ = NowMs();
    }
    EnqueueUntaggedImages();  // 스캔 교체 후 태그 워커 깨우기(P2)
}

void MediaService::RunIncrementalPass(std::vector<std::string> paths,
                                      std::vector<std::string> stablePaths) {
    // 전체 패스와 같은 복제-교체 계약 — 복제는 락 안, I/O는 락 밖.
    media::MediaStore local;
    std::vector<media::MediaSource> sources;
    std::uint64_t versionAtCopy = 0;
    std::string stateDir;
    {
        std::lock_guard<std::mutex> lock(mu_);
        local = store_;
        sources = sources_;
        versionAtCopy = mutationVersion_;
        stateDir = stateDir_;
    }

    std::set<std::string> stable;
    std::vector<std::string> work;
    std::set<std::string> seen;
    for (const std::string& raw : paths) {
        const std::string p = NormalizePath(raw);
        if (!p.empty() && seen.insert(p).second) work.push_back(p);
    }
    for (const std::string& raw : stablePaths) {
        const std::string p = NormalizePath(raw);
        if (p.empty()) continue;
        stable.insert(p);  // 정규화 키로 비교(작업 목록과 같은 표기)
        if (seen.insert(p).second) work.push_back(p);
    }

    bool needFullScan = false;
    bool didWork = false;
    for (int round = 0; round < 3 && !work.empty(); ++round) {
        // 존재하는 경로를 먼저 반영한다 — 이름변경(OLD_NAME/NEW_NAME)이 한
        // 배치에 오면 새 경로의 정체성 Upsert가 id를 잇고, 사라진 옛 경로는
        // 나중에 정리된다(순서를 뒤집으면 id가 새로 배정된다).
        std::vector<std::string> present;
        std::vector<std::string> missing;
        for (const std::string& p : work) {
            std::error_code ec;
            const std::filesystem::path fp(p);
            if (std::filesystem::is_directory(fp, ec) && !ec) {
                needFullScan = true;  // 디렉터리/루트 통지 = 소스 전체 재스캔
                continue;
            }
            const bool exists = std::filesystem::exists(fp, ec);
            if (ec) {
                missing.push_back(p);  // 접근 불가 — 삭제 아님, 스캐너가 보존
                continue;
            }
            (exists ? present : missing).push_back(p);
        }

        std::vector<std::string> stillPending;
        for (const std::string& p : present) {
            std::uint32_t sourceId = 0;
            std::string sourceRoot;
            if (!FindSourceForPath(sources, p, &sourceId, &sourceRoot)) continue;
            media::ScanStats stats;
            std::string err;
            const bool stableNow = stable.count(p) != 0;
            didWork = true;
            // sourceRoot를 넘겨 전체 스캐너의 제외 이름/깊이 계약을 그대로
            // 적용한다(감시 subtree 통지가 node_modules 등으로 새는 것 방지).
            if (!media::MediaScanner::ScanPath(p, sourceId, local, &stats, &err,
                                               stableNow, sourceRoot)) {
                continue;  // 일시 오류 — 기존 항목 보존
            }
            if (!stableNow) {
                const media::MediaItem* it =
                    FindItemByPath(local, p, sourceId);
                if (it != nullptr && it->is_pending) stillPending.push_back(p);
            }
        }
        for (const std::string& p : missing) {
            std::uint32_t sourceId = 0;
            std::string sourceRoot;
            if (!FindSourceForPath(sources, p, &sourceId, &sourceRoot)) continue;
            // 사라진 경로가 미디어 파일명도 아니고 인덱스 항목도 아니면
            // 삭제된 **디렉터리**일 수 있다(감시는 디렉터리 삭제에서 그 경로
            // 하나만 보고하고 하위 파일은 보고하지 않는다 — rename은 NEW_NAME
            // 쪽이 디렉터리로 잡혀 아래 needFullScan 경로를 탄다). 하위 항목
            // 정리는 전체 재스캔에 맡긴다.
            const bool mediaName =
                media::ClassifyMediaPath(p, nullptr, nullptr);
            // 확장자가 없으면 디렉터리 이름일 가능성이 높다(삭제된 .txt 같은
            // 비미디어 파일마다 전체 스캔을 돌리지 않기 위한 노이즈 상한).
            const std::size_t slash = p.find_last_of("/\\");
            const bool dotInLeaf =
                p.find('.', slash == std::string::npos ? 0 : slash + 1) !=
                std::string::npos;
            const bool hadItem = FindItemByPath(local, p, sourceId) != nullptr;
            // 삭제된 경로가 인덱스 항목은 아니지만 **하위 항목을 가진 디렉터리**
            // 였다면(예: "2024.11"처럼 점이 있는 폴더) 하위 정리를 위해 전체
            // 재스캔이 필요하다. 점 유무만 보던 판정은 이런 폴더를 놓쳤다.
            bool hadChildren = false;
            if (!hadItem) {
                // 감시 경로는 Windows에서 '\'일 수 있고 저장소 경로는 '/'다 —
                // 구분자를 맞춘 뒤 접두 비교한다(단일 '/' 비교는 조용히 불일치).
                std::string pNorm = p;
                for (char& c : pNorm) {
                    if (c == '\\') c = '/';
                }
                const std::string prefix = pNorm + "/";
                for (const media::MediaItem& m : local.Items()) {
                    if (m.source_id != sourceId) continue;
                    if (m.path.size() > prefix.size() &&
                        m.path.compare(0, prefix.size(), prefix) == 0) {
                        hadChildren = true;
                        break;
                    }
                }
            }
            media::ScanStats stats;
            std::string err;
            didWork = true;
            media::MediaScanner::ScanPath(p, sourceId, local, &stats, &err,
                                          false, sourceRoot);
            if (!mediaName && !hadItem && (hadChildren || !dotInLeaf))
                needFullScan = true;
        }

        if (stillPending.empty()) break;
        stable.clear();  // 이후 라운드는 일반 pending 판정
        // 외부 쓰기는 size+mtime이 500ms 안정된 뒤에만 노출한다(스펙 §4.5).
        bool cancelled = false;
        for (int waited = 0; waited < kPendingRetryMs; waited += 100) {
            if (stop_.load()) {
                cancelled = true;
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
        if (cancelled) return;  // 교체하지 않는다(기존 스냅샷 유지)
        work = std::move(stillPending);
    }

    if (!didWork) {
        if (needFullScan) {
            {
                std::lock_guard<std::mutex> lock(mu_);
                // overflow/디렉터리 통지는 파일 작업과 같은 배치에 오는 것이
                // 정상이다 — didWork와 무관하게 요청을 세운다.
                scanRequested_ = true;
                scanning_ = true;
            }
            scanCv_.notify_one();
        }
        return;
    }

    media::MediaSnapshot snap;
    bool haveSnap = false;
    bool requestFull = needFullScan;
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (stop_.load()) return;
        if (mutationVersion_ != versionAtCopy) {
            // 복제 이후 변경(휴지통 표시/소스 교체)이 있었다 — 증분 결과로
            // 덮지 않고 전체 재스캔에 맡긴다(전체 패스 가드와 같은 규칙).
            requestFull = true;
        } else {
            const std::uint64_t prevGen = store_.generation();
            local.BumpGeneration();
            store_ = std::move(local);
            scanning_ = scanRequested_;
            scanned_ = ClampToU32(store_.Size());
            totalHint_ = scanned_;
            QueueEventLocked(store_.Since(prevGen));
            // 증분 저장 스로틀 — 디바운스마다 전체 인덱스를 쓰지 않는다.
            const std::int64_t now = NowMs();
            if (lastSnapshotMs_ == 0 || now - lastSnapshotMs_ >= 5000) {
                snap = MakeSnapshot(&store_);
                haveSnap = true;
                lastSnapshotMs_ = now;
            }
        }
        // 전체 재스캔 요청은 **락 안에서** 세운다 — 증분 파일 작업이 같은
        // 배치에 있어도 ScanLoop이 scanRequested_로만 깨어나므로, 밖에서
        // notify만 하면 요청이 조용히 드롭된다(버퍼 오버플로 = 플러드 중
        // 발생해 거의 항상 파일 경로와 같은 배치).
        if (requestFull) {
            scanRequested_ = true;
            scanning_ = true;
        }
    }
    if (requestFull) scanCv_.notify_one();
    if (haveSnap && !stateDir.empty()) SaveSnapshotIfCurrent(std::move(snap));
    EnqueueUntaggedImages();  // 증분으로 들어온 새 이미지 태그(P2)
}

// ── 객체 태그 워커(P2, 2026-12-07) ─────────────────────────────────────────
// Android 전용. 검출 비용 84ms/장(폰 실측, docs/122) — 스캔 교체 뒤 백그라운드로
// 순차 처리하고, 태그가 도착할 때마다 세대/diff를 올려 앱이 자동 갱신한다.
void MediaService::StartTagWorker() {
#if defined(__ANDROID__)
    if (tagThread_.joinable()) return;
    tagStop_ = false;
    tagThread_ = std::thread([this] { TagLoop(); });
#endif
}

void MediaService::StopTagWorker() {
#if defined(__ANDROID__)
    if (!tagThread_.joinable()) return;
    {
        std::lock_guard<std::mutex> lock(tagMutex_);
        tagStop_ = true;
    }
    tagCv_.notify_all();
    tagThread_.join();
    {
        std::lock_guard<std::mutex> lock(tagMutex_);
        tagQueue_.clear();
    }
#endif
}

void MediaService::EnqueueUntaggedImages() {
#if defined(__ANDROID__)
    std::vector<std::uint64_t> ids;
    {
        std::lock_guard<std::mutex> lock(mu_);
        for (const media::MediaItem& it : store_.Items()) {
            if (it.kind == media::MediaKind::Image && it.tag_source == 0 &&
                !it.is_pending)
                ids.push_back(it.id);
        }
    }
    if (ids.empty()) return;
    {
        std::lock_guard<std::mutex> lock(tagMutex_);
        for (std::uint64_t id : ids) tagQueue_.push_back(id);
    }
    tagCv_.notify_one();
#endif
}

void MediaService::TagLoop() {
#if defined(__ANDROID__)
    for (;;) {
        std::uint64_t id = 0;
        {
            std::unique_lock<std::mutex> lock(tagMutex_);
            tagCv_.wait(lock, [this] {
                return tagStop_.load() || !tagQueue_.empty();
            });
            if (tagStop_.load()) return;
            id = tagQueue_.front();
            tagQueue_.pop_front();
        }
        std::string path;
        {
            std::lock_guard<std::mutex> lock(mu_);
            const media::MediaItem* it = store_.Get(id);
            if (it == nullptr || it->tag_source != 0 ||
                it->kind != media::MediaKind::Image)
                continue;  // 이미 처리/삭제/비이미지
            path = it->path;
        }
        // 검출은 락 밖 — UI/쿼리를 막지 않는다.
        std::vector<std::string> tags;
        if (!media::DetectImageTags(path, &tags))
            continue;  // 실패 = 태그 미기록(다음 스캔에서 재시도)
        bool save = false;
        media::MediaSnapshot snap;
        {
            std::lock_guard<std::mutex> lock(mu_);
            const media::MediaItem* it = store_.Get(id);
            if (it == nullptr || it->tag_source != 0) continue;
            const std::uint64_t prevGen = store_.generation();
            // 태그 없음(빈 목록)도 source=1로 기록 — 재검출 루프 방지.
            if (!store_.SetTags(id, std::move(tags), 1)) continue;
            store_.BumpGeneration();
            QueueEventLocked(store_.Since(prevGen));
            bool queueEmpty = false;
            {
                std::lock_guard<std::mutex> qlock(tagMutex_);
                queueEmpty = tagQueue_.empty();
            }
            const std::int64_t now = NowMs();
            if (now - lastSnapshotMs_ >= 5000 || queueEmpty) {
                lastSnapshotMs_ = now;
                snap = MakeSnapshot(&store_);
                save = true;
            }
        }
        if (save) SaveSnapshotIfCurrent(std::move(snap));
    }
#endif
}

void MediaService::RestartWatcher(std::vector<std::string> roots) {
    if (stop_.load()) return;
    watcher_.Start(roots, [this](const std::string& path) {
        const std::string normalized = NormalizePath(path);
        if (normalized.empty()) return;
        {
            std::lock_guard<std::mutex> lock(mu_);
            if (stop_.load()) return;
            debounce_.Push(normalized, NowMs());
        }
        scanCv_.notify_one();
    });
}

void MediaService::QueueEventLocked(const media::MediaDiff& diff) {
    auto contains = [](const std::vector<std::uint64_t>& v, std::uint64_t id) {
        return std::find(v.begin(), v.end(), id) != v.end();
    };
    auto eraseId = [](std::vector<std::uint64_t>* v, std::uint64_t id) {
        v->erase(std::remove(v->begin(), v->end(), id), v->end());
    };
    // 상한 초과는 잘라내고 truncated 표식을 남긴다 — 앱은 이벤트 id만 쓰므로
    // 잘려도 resync/재조회로 수렴한다(와이어 페이로드 폭주 방지).
    auto push = [this, &contains](std::vector<std::uint64_t>* acc,
                                  std::uint64_t id) {
        if (contains(*acc, id)) return;
        if (acc->size() >= kMaxEventIds) {
            eventTruncated_ = true;
            return;
        }
        acc->push_back(id);
    };

    // 한 창 안에서 제거가 최종 상태다 — added/updated에서 지우고 removed에.
    for (std::uint64_t id : diff.removed) {
        eraseId(&eventAdded_, id);
        eraseId(&eventUpdated_, id);
        push(&eventRemoved_, id);
    }
    for (std::uint64_t id : diff.added) {
        if (contains(eventRemoved_, id)) continue;
        push(&eventAdded_, id);
        eraseId(&eventUpdated_, id);  // added가 updated를 이긴다
    }
    for (std::uint64_t id : diff.updated) {
        if (contains(eventRemoved_, id) || contains(eventAdded_, id)) continue;
        push(&eventUpdated_, id);
    }
    if (eventAdded_.empty() && eventUpdated_.empty() && eventRemoved_.empty())
        return;
    eventGeneration_ = diff.generation;
    if (!eventPending_) {
        eventPending_ = true;
        eventDueMs_ = NowMs() + kEventCoalesceMs;
    }
}

bool MediaService::SourceIdForPathLocked(const std::string& normalized,
                                         std::uint32_t* out) const {
    return SourceIdForPathList(sources_, normalized, out);
}

int MediaService::PurgeItemsForRemovedSourcesLocked() {
    media::MediaStore* store = storeOverride_ ? storeOverride_ : &store_;
    std::vector<std::uint32_t> keep;
    keep.reserve(sources_.size());
    for (const media::MediaSource& src : sources_) keep.push_back(src.id);
    const std::uint64_t prevGen = store->generation();
    const std::vector<std::uint64_t> gone = store->RemoveSourceIdsNotIn(keep);
    if (gone.empty()) return 0;
    store->BumpGeneration();
    // 세대만 올리면 구독자는 무엇이 사라졌는지 모른다 — diff를 큐잉해
    // media.changed의 removed로 알린다(§4.5).
    QueueEventLocked(store->Since(prevGen));
    ++mutationVersion_;
    std::fprintf(stderr, "media: purged %zu item(s) from removed source(s)\n",
                 gone.size());
    return static_cast<int>(gone.size());
}

void MediaService::HandleQuery(const std::string& json, std::string* reply) {
    if (reply == nullptr) return;
    reply->clear();
    media::MediaQuery q;
    if (!media::MediaQueryFromJson(json, &q)) return;

    // [2026-12-18] 검색어(semantic) → 텍스트 임베딩으로 vec 채움(서버 락 밖).
    // 임베딩 불가(모델 부재·타임아웃) = vec 없음 → 기존 텍스트 필터 경로.
    if (!q.semantic.empty() && q.vec.empty()) {
        std::vector<float> qv;
        if (QueryEmbed(q.semantic, &qv) && !qv.empty()) {
            q.vec = std::move(qv);
        }
    }

    media::MediaQueryResult result;
    {
        std::lock_guard<std::mutex> lock(mu_);
        media::MediaStore* store = storeOverride_ ? storeOverride_ : &store_;
        result = store->Query(q);
        result.scanning = scanning_;
        result.scanned = scanned_;
        result.total_hint = totalHint_;
        if (q.include_sources) result.sources = sources_;
    }
    *reply = media::MediaItemsToJson(result);
}

void MediaService::HandleMutate(const std::string& json, std::string* reply) {
    if (reply == nullptr) return;
    reply->clear();
    const jk::agent::AgentJson doc(json);
    if (!doc.ok()) return;
    std::string op;
    if (!doc.GetStr("op", op)) return;

    // 소스 추가/제거(Task 8) — 앱은 인덱스 API만 호출하고, 설정 JSON은 인덱스가
    // 단일 writer로 원자 갱신한다(설계 §4.3/§5.3). path는 UTF-8 정본.
    if (op == "add_source" || op == "remove_source") {
        std::string rawPath;
        if (!doc.GetStr("path", rawPath) || rawPath.empty()) return;
        const std::string normalized = NormalizePath(rawPath);
        if (normalized.empty()) return;
        const std::string settingsPath = SettingsPath(stateDir_);
        if (settingsPath.empty() || storeOverride_ != nullptr) return;

        // 부분 읽기 금지(Task 9 rider): 파일이 상한(1MiB)을 넘거나 읽기가
        // 실패하면 "{}"로 대체하지 않고 변경을 거부한다 — 잘린 텍스트에
        // 배열을 다시 쓰면 무관한 키가 통째로 사라진다.
        std::string text;
        const SettingsReadStatus readStatus =
            ReadSettingsFile(settingsPath, &text);
        if (readStatus == SettingsReadStatus::Failed) {
            std::fprintf(stderr,
                         "media: settings unreadable, refusing %s\n",
                         op.c_str());
            return;  // 빈 응답 = 실패(ok=0)
        }
        if (readStatus == SettingsReadStatus::Missing || text.empty())
            text = "{}";
        std::vector<std::string> dirs = ReadGalleryDirs(text);
        bool changed = false;
        if (op == "add_source") {
            bool exists = false;
            for (const std::string& dir : dirs) {
                if (NormalizePath(dir) == normalized) {
                    exists = true;
                    break;
                }
            }
            if (!exists) {
                dirs.push_back(normalized);  // 중복 제거 후 추가
                changed = true;
            }
        } else {
            std::vector<std::string> kept;
            kept.reserve(dirs.size());
            for (const std::string& dir : dirs) {
                if (NormalizePath(dir) == normalized) {
                    changed = true;
                    continue;
                }
                kept.push_back(dir);
            }
            dirs = std::move(kept);
        }
        if (changed) {
            if (!jk::server::RewriteGalleryDirsText(&text, dirs) ||
                !WriteAtomicSettings(settingsPath, text)) {
                return;  // 빈 응답 = 실패(ok=0) — 부분 갱신 금지
            }
        }
        std::vector<std::string> roots;
        media::MediaSnapshot snap;
        bool haveSnap = false;
        int purged = 0;
        {
            std::lock_guard<std::mutex> lock(mu_);
            sources_ = BuildMediaSources(stateDir_);
            store_.SetSources(sources_);
            // remove_source만 purge한다(add_source는 기존 항목을 건드리지
            // 않는다 — §4.2 "소스 제거는 명시적 API에서만"). 남은 소스
            // 집합 밖 항목(휴지통 포함)은 정본 경로가 사라졌으므로 제거.
            if (op == "remove_source") {
                purged = PurgeItemsForRemovedSourcesLocked();
                if (purged > 0) {
                    snap = MakeSnapshot(&store_);
                    haveSnap = true;
                }
            }
            roots = WatchRoots(sources_);
            ++mutationVersion_;  // 진행 중 패스가 옛 소스로 교체하지 않게
            scanRequested_ = true;
            scanning_ = true;
        }
        if (haveSnap) SaveSnapshotIfCurrent(std::move(snap));
        scanCv_.notify_one();
        RestartWatcher(std::move(roots));  // 소스 집합이 바뀜 — 감시 재시작
        *reply = "{\"ok\":true,\"op\":";
        *reply += jk::json::Quote(op);
        if (purged > 0) {
            *reply += ",\"purged\":";
            *reply += std::to_string(purged);
        }
        *reply += "}";
        return;
    }

    // 소스 재구축/재스캔(Task 8) — reload_sources는 내부/호환용(설정을 이미
    // 바꾼 외부 호출자), rescan은 앱의 [새로고침]이 보낸다.
    // reload_sources: BuildMediaSources를 다시 돌려 sources_를 재구축한다.
    // rescan: 현재 소스 목록 그대로 스캔 워커를 다시 깨운다.
    // 둘 다 스캔 요청만 세우고 즉시 응답한다 — 쿼리는 스캔을 기다리지 않는다.
    if (op == "reload_sources" || op == "rescan") {
        std::vector<std::string> roots;
        bool reloaded = false;
        media::MediaSnapshot snap;
        bool haveSnap = false;
        int purged = 0;
        {
            std::lock_guard<std::mutex> lock(mu_);
            if (op == "reload_sources" && storeOverride_ == nullptr) {
                sources_ = BuildMediaSources(stateDir_);
                store_.SetSources(sources_);
                roots = WatchRoots(sources_);
                reloaded = true;
                // 진행 중인 스캔 패스가 옛 소스 복제본으로 교체하는 것을
                // 막는다(RunScanPass의 mutationVersion_ 가드가 재시도를 건다).
                ++mutationVersion_;
                // 설정에서 사라진 소스의 항목을 여기서 정리한다 — 재시작
                // 없이도 목록/스냅샷이 정본과 일치하게.
                purged = PurgeItemsForRemovedSourcesLocked();
                if (purged > 0) {
                    snap = MakeSnapshot(&store_);
                    haveSnap = true;
                }
            }
            scanRequested_ = true;
            scanning_ = true;
        }
        if (haveSnap) SaveSnapshotIfCurrent(std::move(snap));
        scanCv_.notify_one();
        if (reloaded) RestartWatcher(std::move(roots));
        *reply = "{\"ok\":true,\"op\":";
        *reply += jk::json::Quote(op);
        if (purged > 0) {
            *reply += ",\"purged\":";
            *reply += std::to_string(purged);
        }
        *reply += "}";
        return;
    }

    if (op != "trash" && op != "restore" && op != "empty") return;

    std::string rawIds;
    if (!doc.GetRaw("ids", rawIds)) return;
    std::vector<std::uint64_t> ids;
    if (!ParseIdArray(rawIds, &ids)) return;

    if (op == "trash" || op == "restore") {
        int changed = 0;
        media::MediaSnapshot snap;
        bool haveSnap = false;
        {
            std::lock_guard<std::mutex> lock(mu_);
            media::MediaStore* store = storeOverride_ ? storeOverride_ : &store_;
            const std::int64_t now = static_cast<std::int64_t>(std::time(nullptr));
            for (std::uint64_t id : ids) {
                if (store->SetTrashed(id, op == "trash", now)) ++changed;
            }
            if (changed > 0) {
                const std::uint64_t prevGen = store->generation();
                store->BumpGeneration();
                // 세대만 올리면 구독자는 어떤 id가 바뀌었는지 모른다 —
                // 상태 전이 후 diff를 이벤트로 알린다(§4.5).
                QueueEventLocked(store->Since(prevGen));
                ++mutationVersion_;
                // 휴지통 상태는 사용자 조작 직후 영속한다 — 다음 스캔/Stop까지
                // 기다리면 크래시에서 상태가 사라진다.
                if (storeOverride_ == nullptr && !stateDir_.empty()) {
                    snap = MakeSnapshot(store);
                    haveSnap = true;
                }
            }
        }
        if (haveSnap) SaveSnapshotIfCurrent(std::move(snap));
        *reply = MutateReply(op, changed, static_cast<int>(ids.size()) - changed);
        return;
    }

    // empty — 영구 삭제(§4.2/§5.2). 정책을 unlink보다 앞세운다:
    //  1) {"confirm":1} 없이는 아무것도 지우지 않는다(앱은 2단 확인).
    //  2) 요청 항목의 소스가 Offline/PermissionDenied면 변경 없이 거부.
    //  3) 통과한 항목만 락 밖에서 unlink하고 매 건을 stderr에 기록한다.
    int confirm = 0;
    if (!doc.GetInt("confirm", confirm) || confirm != 1) {
        *reply = "{\"ok\":false,\"error\":\"confirm_required\"}";
        return;
    }
    struct DoomedEntry {
        std::uint64_t id;
        std::string path;
    };
    std::vector<DoomedEntry> doomed;
    {
        std::lock_guard<std::mutex> lock(mu_);
        media::MediaStore* store = storeOverride_ ? storeOverride_ : &store_;
        for (std::uint64_t id : ids) {
            const media::MediaItem* it = store->Get(id);
            if (it == nullptr || !it->is_trashed) continue;
            const media::MediaSource* owner = nullptr;
            for (const media::MediaSource& src : sources_) {
                if (src.id == it->source_id) {
                    owner = &src;
                    break;
                }
            }
            if (owner != nullptr &&
                (owner->status == media::MediaSource::Status::Offline ||
                 owner->status ==
                     media::MediaSource::Status::PermissionDenied)) {
                // 오프라인/권한 없음 소스에서는 영구 삭제를 절대 실행하지
                // 않는다 — "없는 파일"과 "지금 못 닿는 파일"을 구분할 수
                // 없기 때문이다.
                *reply = "{\"ok\":false,\"error\":\"unavailable\"}";
                return;
            }
            doomed.push_back(DoomedEntry{id, it->path});
        }
    }
    std::vector<std::uint64_t> removed;
    int failed = 0;
    for (const DoomedEntry& entry : doomed) {
        std::error_code ec;
        const bool exists = std::filesystem::exists(
            std::filesystem::path(entry.path), ec);
        if (!ec && !exists) {
            // 소스가 Ok인데 파일이 없다 = 이미 사라짐(외부 삭제). 성공으로
            // 보고 레코드만 지운다 — 실패로 남기면 인덱스가 유령을 문다.
            removed.push_back(entry.id);
            continue;
        }
        if (ec || !RemoveFileUtf8(entry.path)) {
            ++failed;
            continue;
        }
        std::fprintf(stderr, "media: permanent delete id=%llu path=%s\n",
                     static_cast<unsigned long long>(entry.id),
                     entry.path.c_str());
        removed.push_back(entry.id);
    }
    int changed = 0;
    media::MediaSnapshot snap;
    bool haveSnap = false;
    {
        std::lock_guard<std::mutex> lock(mu_);
        media::MediaStore* store = storeOverride_ ? storeOverride_ : &store_;
        for (std::uint64_t id : removed) {
            if (store->Remove(id)) ++changed;
        }
        if (changed > 0) {
            const std::uint64_t prevGen = store->generation();
            store->BumpGeneration();
            QueueEventLocked(store->Since(prevGen));
            ++mutationVersion_;
            if (storeOverride_ == nullptr && !stateDir_.empty()) {
                snap = MakeSnapshot(store);
                haveSnap = true;
            }
        }
    }
    if (haveSnap) SaveSnapshotIfCurrent(std::move(snap));
    *reply = MutateReply(op, changed, failed);
}

void MediaService::HandleThumbWanted(const std::string& json) {
    const jk::agent::AgentJson doc(json);
    if (!doc.ok()) return;

    std::string cls;
    if (!doc.GetStr("class", cls) || (cls != "cell" && cls != "view"))
        cls = "cell";

    std::string rawIds;
    if (!doc.GetRaw("ids", rawIds)) {
        // ids 부재 = 빈 배치(최신 배치 교체 계약).
        thumbs_.SetWanted({});
        return;
    }
    std::vector<std::uint64_t> ids;
    if (!ParseIdArray(rawIds, &ids)) return;
    if (ids.size() > kMaxThumbBatch) ids.resize(kMaxThumbBatch);

    std::vector<media::ThumbRequest> wanted;
    wanted.reserve(ids.size());
    {
        std::lock_guard<std::mutex> lock(mu_);
        media::MediaStore* store = storeOverride_ ? storeOverride_ : &store_;
        for (std::uint64_t id : ids) {
            const media::MediaItem* it = store->Get(id);
            if (it == nullptr) continue;
            // pending(외부 쓰기 안정화 전)은 썸네일을 만들지 않는다 — 디코드
            // 대상이 반쯤 쓰인 파일이면 실패 타일만 남는다(스펙 §4.5, Task 9).
            if (it->is_pending) continue;
            media::MediaKind kind = media::MediaKind::Image;
            bool decodable = false;
            if (!media::ClassifyMediaPath(it->path, &kind, &decodable)) continue;
            // v1: 영상 포스터 없음 — 이미지 중 디코드 가능한 항목만 렌디션.
            if (kind != media::MediaKind::Image || !decodable) continue;
            media::ThumbRequest req;
            req.id = it->id;
            req.path = it->path;
            req.stamp = media::MediaStamp(it->size, it->mtime);
            req.cls = cls;
            if (cls == "view") {
                req.w = 2560;  // 긴 변 상한(스펙 §4.6)
                req.h = 0;
            } else {
                req.w = 120;   // v1 격자 셀 120x90
                req.h = 90;
            }
            wanted.push_back(std::move(req));
        }
    }
    thumbs_.SetWanted(wanted);
}

void MediaService::PollThumbReady(std::vector<media::ThumbReady>* out) {
    thumbs_.PollReady(out);
}

bool MediaService::PollEvents(std::vector<std::string>* out) {
    if (out == nullptr) return false;
    out->clear();
    std::lock_guard<std::mutex> lock(mu_);
    if (!eventPending_) return false;
    if (NowMs() < eventDueMs_) return false;  // 200ms 코얼레싱 창
    out->push_back(MediaChangedEventToJson(eventGeneration_, eventAdded_,
                                           eventUpdated_, eventRemoved_,
                                           scanning_, eventTruncated_));
    eventPending_ = false;
    eventTruncated_ = false;
    eventAdded_.clear();
    eventUpdated_.clear();
    eventRemoved_.clear();
    return true;
}

void MediaService::RequestReconcile() {
    std::string stateDir;
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (storeOverride_ != nullptr) return;  // 테스트/무워커 모드
        stateDir = stateDir_;
    }
    if (stateDir.empty()) return;
    // 소스 재발견은 디스크 I/O — 락 밖에서. (스크린샷 폴더가 첫 캡처에서
    // 생긴 경우처럼 기동 뒤 새 폴더가 소스가 되는 경로를 회수한다.)
    std::vector<media::MediaSource> rebuilt = BuildMediaSources(stateDir);
    std::vector<std::string> roots;
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (stop_.load()) return;
        sources_ = rebuilt;
        store_.SetSources(sources_);
        ++mutationVersion_;
        scanRequested_ = true;
        scanning_ = true;
        roots = WatchRoots(sources_);
    }
    scanCv_.notify_one();
    RestartWatcher(std::move(roots));
}

bool MediaService::NotifyWritten(const std::string& path) {
    const std::string normalized = NormalizePath(path);
    if (normalized.empty()) return false;
    bool under = false;
    {
        std::lock_guard<std::mutex> lock(mu_);
        std::uint32_t sourceId = 0;
        under = SourceIdForPathLocked(normalized, &sourceId);
        if (under) immediatePaths_.insert(normalized);
    }
    if (under) {
        scanCv_.notify_one();
        return true;
    }

    // 미등록 경로 — 첫 캡처가 state/screenshots 폴더를 만든 경우 등. 소스를
    // 재발견해 다시 판정한다(설정 텍스트는 건드리지 않는다). 테스트 모드
    // (storeOverride_)에서는 워커가 없으므로 false.
    std::string stateDir;
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (storeOverride_ != nullptr) return false;
        stateDir = stateDir_;
    }
    if (stateDir.empty()) return false;
    std::vector<media::MediaSource> rebuilt = BuildMediaSources(stateDir);  // 락 밖
    std::vector<std::string> roots;
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (stop_.load()) return false;
        sources_ = rebuilt;
        store_.SetSources(sources_);
        ++mutationVersion_;
        std::uint32_t sourceId = 0;
        under = SourceIdForPathLocked(normalized, &sourceId);
        if (under) immediatePaths_.insert(normalized);
        roots = WatchRoots(sources_);
    }
    if (!under) return false;
    scanCv_.notify_one();
    RestartWatcher(std::move(roots));
    return true;
}

void MediaService::SetStoreForTest(media::MediaStore* store) {
    std::lock_guard<std::mutex> lock(mu_);
    storeOverride_ = store;
}

int MediaService::SetSourcesForTest(std::vector<media::MediaSource> sources,
                                    bool purge) {
    std::lock_guard<std::mutex> lock(mu_);
    sources_ = std::move(sources);
    media::MediaStore* store = storeOverride_ ? storeOverride_ : &store_;
    store->SetSources(sources_);
    if (!purge) return 0;
    return PurgeItemsForRemovedSourcesLocked();
}

// ---------------------------------------------------------------------------
// [2026-12-16 docs/128] 야간/충전 벡터 배치 워커 — 폰 안에서 완결.
// ---------------------------------------------------------------------------
#if defined(__ANDROID__)
namespace {

struct VectorBatchCfg {
    bool force = false;          // 테스트: 창/충전/배터리 무시
    int start_hour = 1;
    int end_hour = 6;
    bool require_charging = true;
    int min_battery = 15;
    int max_images = 500;
    int port = 18091;
    int threads = 4;
};

VectorBatchCfg LoadVectorBatchCfg(const std::string& stateDir) {
    VectorBatchCfg c;
    const std::string path = stateDir + "/vector_batch.json";
    std::FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return c;
    std::string text;
    char chunk[2048];
    size_t n;
    while ((n = std::fread(chunk, 1, sizeof(chunk), f)) > 0)
        text.append(chunk, n);
    std::fclose(f);
    agent::AgentJson doc(text);
    if (!doc.ok()) return c;  // 파손 = 기본 정책(보수적)
    int v = 0;
    if (doc.GetInt("force", v)) c.force = (v != 0);
    if (doc.GetInt("start_hour", v)) c.start_hour = v;
    if (doc.GetInt("end_hour", v)) c.end_hour = v;
    if (doc.GetInt("require_charging", v)) c.require_charging = (v != 0);
    if (doc.GetInt("min_battery", v)) c.min_battery = v;
    if (doc.GetInt("max_images", v) && v > 0) c.max_images = v;
    if (doc.GetInt("port", v) && v > 0 && v < 65536) c.port = v;
    if (doc.GetInt("threads", v) && v > 0 && v <= 16) c.threads = v;
    return c;
}

bool ReadPhonePower(bool* charging, int* pct) {
    if (!JkPowerState) return false;
    int c = 0, p = 0;
    if (!JkPowerState(&c, &p)) return false;
    *charging = (c != 0);
    *pct = p;
    return true;
}

std::string ExeDirWithSlash() {
    const std::string exe = jk::fs::GetExecutablePath();
    const size_t cut = exe.find_last_of('/');
    if (cut == std::string::npos) return "";
    return exe.substr(0, cut + 1);
}

bool FileReadable(const std::string& p) {
    return !p.empty() && ::access(p.c_str(), R_OK) == 0;
}
bool FileExecutable(const std::string& p) {
    return !p.empty() && ::access(p.c_str(), X_OK) == 0;
}

}  // namespace
#endif  // __ANDROID__

void MediaService::StartVectorWorker() {
#if defined(__ANDROID__)
    if (vectorThread_.joinable()) return;
    vectorStop_ = false;
    vectorThread_ = std::thread([this] { VectorLoop(); });
#endif
}

void MediaService::StopVectorWorker() {
#if defined(__ANDROID__)
    if (!vectorThread_.joinable()) return;
    {
        std::lock_guard<std::mutex> lock(vectorMutex_);
        vectorStop_ = true;
        // 임베딩 대기 중이면 서버를 먼저 내려 HTTP를 즉시 깨운다(join 지연
        // 최소화 — 최대 이미지 74초 대기 회피). 셸 자식(llama-server)까지
        // 죽이려면 Job(프로세스 그룹) 킬 — SpawnResult.process 단독 킬은
        // 셸만 죽고 llama가 살아남는 것을 폰 실측(2026-12-16).
        if (vectorServerJob_ != nullptr) {
            jk::process::TerminateJobTree(vectorServerJob_, 0);
        } else if (vectorServerProc_ != nullptr) {
            jk::process::KillProcess(vectorServerProc_, 0);
        }
    }
    vectorCv_.notify_all();
    vectorThread_.join();
    {
        std::lock_guard<std::mutex> lock(vectorMutex_);
        // RunVectorBatchOnce가 남긴 핸들이 있으면 여기서 닫는다(정상은 이미
        // 정리돼 null — Stop이 대기 중일 때만 도달).
        if (vectorServerJob_ != nullptr) {
            jk::process::CloseHandleLike(vectorServerJob_);
            vectorServerJob_ = nullptr;
        }
        if (vectorServerProc_ != nullptr) {
            jk::process::CloseHandleLike(vectorServerProc_);
            vectorServerProc_ = nullptr;
        }
    }
#endif
}

#if defined(__ANDROID__)
void MediaService::VectorLoop() {
    for (;;) {
        {
            std::unique_lock<std::mutex> lock(vectorMutex_);
            vectorCv_.wait_for(lock, std::chrono::seconds(60),
                               [this] { return vectorStop_.load(); });
        }
        if (vectorStop_.load()) return;
        RunVectorBatchOnce();
    }
}

void MediaService::RunVectorBatchOnce() {
    if (vectorStop_.load()) return;
    std::string stateDir;
    {
        std::lock_guard<std::mutex> lock(mu_);
        stateDir = stateDir_;
    }
    if (stateDir.empty()) return;
    const VectorBatchCfg cfg = LoadVectorBatchCfg(stateDir);

    // 1) 정책 게이트 — 충전/배터리/시간창(force면 생략). 배치 시작과 진행
    // 중(이미지마다) 모두 재확인한다 — 임베딩 도중 충전이 빠지거나 배터리가
    // 하한 아래로 떨어지면 중단(야간 배치 1회가 수 시간이라 필수).
    const auto GateOpen = [&cfg](int* hourOut, int* chargeOut, int* pctOut) {
        if (cfg.force) {
            if (hourOut) *hourOut = -1;
            if (chargeOut) *chargeOut = -1;
            if (pctOut) *pctOut = -1;
            return true;
        }
        const std::time_t now = std::time(nullptr);
        std::tm lt{};
        localtime_r(&now, &lt);
        bool charging = false;
        int pct = 0;
        if (!ReadPhonePower(&charging, &pct)) {
            charging = false;  // 조회 실패 = 보수적(충전 아님)
            pct = 0;
        }
        media::VectorBatchPolicy pol;
        pol.require_charging = cfg.require_charging;
        pol.min_battery_pct = cfg.min_battery;
        pol.start_hour = cfg.start_hour;
        pol.end_hour = cfg.end_hour;
        pol.max_images_per_run = cfg.max_images;
        if (hourOut) *hourOut = lt.tm_hour;
        if (chargeOut) *chargeOut = charging ? 1 : 0;
        if (pctOut) *pctOut = pct;
        return media::BatchWindowOpen(lt.tm_hour, charging, pct, pol);
    };
    {
        int hour = -1, chg = -1, pct = -1;
        if (!GateOpen(&hour, &chg, &pct)) return;
        std::fprintf(stderr, "[vectors] gate open hour=%d charging=%d pct=%d force=%d\n",
                     hour, chg, pct, (int)cfg.force);
    }

    // 2) 모델/서버 존재 — 부재는 조용히 스킵하지 않고 1회 로그 후 대기.
    std::string modelDir;
    {
        const char* candidates[] = { "models/",
            "/storage/emulated/0/Download/jkmodel/" };
        for (const char* dir : candidates) {
            const std::string text = std::string(dir) + "embeddinggemma-2-Q8_0.gguf";
            const std::string mm =
                std::string(dir) + "mmproj-embeddinggemma-2-Q8_0.gguf";
            if (FileReadable(text) && FileReadable(mm)) {
                modelDir = dir;
                break;
            }
        }
    }
    if (modelDir.empty()) {
        if (!vectorModelWarned_) {
            vectorModelWarned_ = true;
            std::fprintf(stderr,
                         "[vectors] model absent — expected models/ or "
                         "/sdcard/Download/jkmodel/ gguf pair\n");
        }
        return;
    }
    vectorModelWarned_ = false;
    const std::string serverPath = ExeDirWithSlash() + "libllamaserver.so";
    if (!FileExecutable(serverPath)) {
        if (!vectorServerWarned_) {
            vectorServerWarned_ = true;
            std::fprintf(stderr, "[vectors] llama-server absent: %s\n",
                         serverPath.c_str());
        }
        return;
    }
    vectorServerWarned_ = false;

    // 3) 대상 — 벡터 없는 이미지(정책 상한).
    std::vector<std::uint64_t> ids;
    {
        std::lock_guard<std::mutex> lock(mu_);
        ids = media::NextVectorBatch(store_, static_cast<std::size_t>(cfg.max_images));
    }
    if (ids.empty()) return;

    // 4) llama-server 스폰 + 준비 폴링.
    const std::string modelText = modelDir + "embeddinggemma-2-Q8_0.gguf";
    const std::string modelMmproj =
        modelDir + "mmproj-embeddinggemma-2-Q8_0.gguf";
    jk::process::SpawnOptions opt;
    opt.commandLineUtf8 = "'" + serverPath + "' -m '" + modelText +
                          "' --mmproj '" + modelMmproj +
                          "' --embeddings --host 127.0.0.1 --port " +
                          std::to_string(cfg.port) +
                          " --ctx-size 4096 --batch-size 4096 -t " +
                          std::to_string(cfg.threads);
    opt.hideWindow = true;
    const jk::process::SpawnResult sp = jk::process::Spawn(opt);
    if (!sp.ok) {
        std::fprintf(stderr, "[vectors] spawn failed (%s)\n",
                     sp.error.c_str());
        return;
    }
    // 셸(-c) 자식까지 통째로 죽이는 Job — 프로세스 그룹 킬(폰 실측: 단독
    // KillProcess는 셸만 죽여 llama-server가 포트를 쥔 채 고아로 남았다).
    void* job = jk::process::CreateKillOnCloseJob();
    if (job != nullptr && !jk::process::AssignToJob(job, sp)) {
        jk::process::CloseHandleLike(job);
        job = nullptr;
    }
    {
        std::lock_guard<std::mutex> lock(vectorMutex_);
        vectorServerProc_ = sp.process;
        vectorServerJob_ = job;
    }
    std::fprintf(stderr, "[vectors] llama-server pid=%u model_dir=%s\n",
                 sp.pid, modelDir.c_str());
    // 준비 = /health 200(모델 로드 완료). TCP 리슨만 보고 보내면 로드 중
    // 400이 온다(폰 실측: model loaded 3.3s vs connect 직후 요청).
    bool ready = false;
    for (int i = 0; i < 240 && !vectorStop_.load(); ++i) {
        if (media::EmbedServerReady(static_cast<std::uint16_t>(cfg.port))) {
            ready = true;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
    }
    if (!ready) {
        std::fprintf(stderr, "[vectors] llama-server not ready — abort\n");
    }

    // 5) 배치 순회 — 이미지 1장씩 임베딩 → SetVector → 주기적 sidecar.
    int done = 0, failed = 0;
    for (std::size_t n = 0; ready && n < ids.size() && !vectorStop_.load();
         ++n) {
        // [2026-12-18] 배치 중 정책 재확인 — 충전 해제/배터리 하한/창 이탈 시 중단.
        if (n > 0 && !cfg.force) {
            int hour = -1, chg = -1, pct = -1;
            if (!GateOpen(&hour, &chg, &pct)) {
                std::fprintf(stderr,
                             "[vectors] gate closed mid-batch hour=%d charging=%d "
                             "pct=%d — stop\n", hour, chg, pct);
                break;
            }
        }
        std::string path;
        {
            std::lock_guard<std::mutex> lock(mu_);
            const media::MediaItem* it = store_.Get(ids[n]);
            if (it != nullptr) path = it->path;
        }
        if (path.empty()) continue;
        std::string b64, mime, err;
        if (!media::Base64EncodeFile(path, &b64, &mime, &err)) {
            ++failed;
            std::fprintf(stderr, "[vectors] encode fail id=%llu (%s)\n",
                         static_cast<unsigned long long>(ids[n]), err.c_str());
            continue;
        }
        const std::string body = media::BuildEmbedImageJson(b64, mime);
        std::vector<float> vec;
        bool okEmbed = false;
        for (int attempt = 0; attempt < 2 && !vectorStop_.load(); ++attempt) {
            err.clear();
            if (media::EmbedRequest(static_cast<std::uint16_t>(cfg.port), body,
                                    180000, &vec, &err)) {
                okEmbed = true;
                break;
            }
            if (attempt == 0)
                std::this_thread::sleep_for(std::chrono::milliseconds(1500));
        }
        if (!okEmbed) {
            ++failed;
            std::fprintf(stderr,
                         "[vectors] embed fail id=%llu (%s) bodyLen=%zu "
                         "head=%.140s\n",
                         static_cast<unsigned long long>(ids[n]), err.c_str(),
                         body.size(), body.c_str());
            continue;
        }
        {
            std::lock_guard<std::mutex> lock(mu_);
            store_.SetVector(ids[n], vec);
        }
        ++done;
        ++vectorEmbedded_;
        std::fprintf(stderr,
                     "[vectors] embedded id=%llu dim=%zu (%d/%zu)\n",
                     static_cast<unsigned long long>(ids[n]), vec.size(), done,
                     ids.size());
        if (done % 5 == 0) {
            std::lock_guard<std::mutex> lock(mu_);
            media::SaveVectorsFromStore(stateDir, store_);
        }
    }
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (done > 0 && !media::SaveVectorsFromStore(stateDir, store_)) {
            std::fprintf(stderr, "[vectors] sidecar save failed\n");
        }
    }

    // 6) 서버 정리 — Job 트리 킬(셸+llama-server) 후 핸들 1회씩 닫는다
    // (Stop과 경합해도 lock+null 가드).
    void* proc = nullptr;
    void* jobDone = nullptr;
    {
        std::lock_guard<std::mutex> lock(vectorMutex_);
        proc = vectorServerProc_;
        jobDone = vectorServerJob_;
        vectorServerProc_ = nullptr;
        vectorServerJob_ = nullptr;
    }
    if (jobDone != nullptr) {
        jk::process::TerminateJobTree(jobDone, 0);
    } else if (proc != nullptr) {
        jk::process::KillProcess(proc, 0);
    }
    if (proc != nullptr) {
        jk::process::WaitForExit(proc, 3000);
        jk::process::CloseHandleLike(proc);
    }
    if (jobDone != nullptr) {
        jk::process::CloseHandleLike(jobDone);
    }
    std::fprintf(stderr, "[vectors] batch done embedded=%d failed=%d\n", done,
                 failed);
}

// [2026-12-18 2순위] 질의측 텍스트 임베딩 — 텍스트 전용 llama-server(18092).
namespace {
constexpr std::uint16_t kQueryEmbedPort = 18092;
}  // namespace

void MediaService::StartQueryEmbed() {
    std::string modelDir;
    const char* dirs[] = {"models/", "/storage/emulated/0/Download/jkmodel/"};
    for (const char* d : dirs) {
        if (FileReadable(std::string(d) + "embeddinggemma-2-Q8_0.gguf")) {
            modelDir = d;
            break;
        }
    }
    const std::string serverPath = ExeDirWithSlash() + "libllamaserver.so";
    if (modelDir.empty() || !FileExecutable(serverPath)) {
        if (!qembedWarned_) {
            qembedWarned_ = true;
            std::fprintf(stderr,
                         "[qembed] unavailable (model=%d server=%d) — semantic "
                         "falls back to text\n",
                         (int)modelDir.empty(), (int)!FileExecutable(serverPath));
        }
        return;
    }
    jk::process::SpawnOptions opt;
    opt.commandLineUtf8 = "'" + serverPath + "' -m '" + modelDir +
                          "embeddinggemma-2-Q8_0.gguf' --embeddings --host "
                          "127.0.0.1 --port " +
                          std::to_string(kQueryEmbedPort) +
                          " --ctx-size 512 --batch-size 512 -t 2";
    opt.hideWindow = true;
    const jk::process::SpawnResult sp = jk::process::Spawn(opt);
    if (!sp.ok) {
        std::fprintf(stderr, "[qembed] spawn failed (%s)\n", sp.error.c_str());
        return;
    }
    void* job = jk::process::CreateKillOnCloseJob();
    if (job != nullptr && !jk::process::AssignToJob(job, sp)) {
        jk::process::CloseHandleLike(job);
        job = nullptr;
    }
    {
        std::lock_guard<std::mutex> lock(qembedMutex_);
        qembedProc_ = sp.process;
        qembedJob_ = job;
        qembedCache_.clear();
    }
    std::fprintf(stderr, "[qembed] text llama-server pid=%u port=%u model_dir=%s\n",
                 sp.pid, (unsigned)kQueryEmbedPort, modelDir.c_str());
}

void MediaService::StopQueryEmbed() {
    void* job = nullptr;
    void* proc = nullptr;
    {
        std::lock_guard<std::mutex> lock(qembedMutex_);
        job = qembedJob_;
        proc = qembedProc_;
        qembedJob_ = nullptr;
        qembedProc_ = nullptr;
        qembedCache_.clear();
    }
    if (job != nullptr) {
        jk::process::TerminateJobTree(job, 0);
    } else if (proc != nullptr) {
        jk::process::KillProcess(proc, 0);
    }
    if (proc != nullptr) {
        jk::process::WaitForExit(proc, 3000);
        jk::process::CloseHandleLike(proc);
    }
    if (job != nullptr) jk::process::CloseHandleLike(job);
}

bool MediaService::QueryEmbed(const std::string& text, std::vector<float>* vec) {
    if (text.empty() || vec == nullptr) return false;
    {
        std::lock_guard<std::mutex> lock(qembedMutex_);
        auto it = qembedCache_.find(text);
        if (it != qembedCache_.end()) {
            *vec = it->second;
            return true;
        }
        if (qembedProc_ == nullptr) return false;  // 미기동(모델/서버 부재)
    }
    // 부팅 직후 첫 검색이면 모델 로드 중일 수 있다 — 최대 4초 대기.
    bool ready = false;
    for (int i = 0; i < 40 && !stop_.load(); ++i) {
        if (media::EmbedServerReady(kQueryEmbedPort)) {
            ready = true;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    if (!ready) {
        std::fprintf(stderr, "[qembed] not ready — semantic falls back\n");
        return false;
    }
    const std::string body = media::BuildEmbedTextQueryJson(text);
    std::vector<float> outVec;
    std::string err;
    if (!media::EmbedRequest(kQueryEmbedPort, body, 10000, &outVec, &err)) {
        std::fprintf(stderr, "[qembed] embed fail (%s)\n", err.c_str());
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(qembedMutex_);
        if (qembedCache_.size() >= 32) qembedCache_.clear();
        qembedCache_[text] = outVec;
    }
    *vec = std::move(outVec);
    return true;
}
#else
void MediaService::VectorLoop() {}
void MediaService::RunVectorBatchOnce() {}
void MediaService::StartQueryEmbed() {}
void MediaService::StopQueryEmbed() {}
bool MediaService::QueryEmbed(const std::string&, std::vector<float>*) {
    return false;
}
#endif  // __ANDROID__

}  // namespace jk::server
