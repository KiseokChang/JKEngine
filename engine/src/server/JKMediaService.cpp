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

std::string ReadAllText(const std::string& path) {
    std::FILE* f = nullptr;
    if (jk::crt::FopenS(&f, path.c_str(), "rb") != 0 || f == nullptr)
        return std::string();
    std::string text;
    char chunk[4096];
    std::size_t n = 0;
    while ((n = std::fread(chunk, 1, sizeof(chunk), f)) > 0) {
        text.append(chunk, n);
        if (text.size() > 1024 * 1024) break;  // 설정 폭주 방어
    }
    const bool ok = std::ferror(f) == 0;
    std::fclose(f);
    return ok ? text : std::string();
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

// 배열만 교체하고 나머지 설정/주석은 보존한다. 키가 없으면 } 앞에 삽입.
bool RewriteGalleryDirsText(std::string* text,
                            const std::vector<std::string>& dirs) {
    std::string array = "[";
    for (std::size_t i = 0; i < dirs.size(); ++i) {
        if (i != 0) array += ',';
        array += jk::json::Quote(dirs[i]);
    }
    array += "]";
    const std::string key = "\"gallery.dirs\"";
    const auto kp = text->find(key);
    if (kp != std::string::npos) {
        const auto lb = text->find('[', kp);
        const auto rb = text->find(']', lb == std::string::npos ? kp : lb);
        if (lb == std::string::npos || rb == std::string::npos) return false;
        text->replace(lb, rb - lb + 1, array);
        return true;
    }
    const auto rb = text->rfind('}');
    if (rb == std::string::npos) return false;
    const std::string add =
        (text->find('{') + 1 == rb ? "" : ",") + key + ":" + array;
    text->insert(rb, add);
    return true;
}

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

}  // namespace

MediaService::~MediaService() { Stop(); }

void MediaService::Start(const std::string& stateDir) {
    Stop();  // 재호출 안전 — 기존 워커 join + 이전 스냅샷 저장.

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

        sources_ = BuildMediaSources(stateDir_);
        std::string err;
        media::MediaSnapshot snap;
        if (media::LoadMediaSnapshot(SnapshotPath(stateDir_), &snap, &err)) {
            LoadSnapshotIntoStore(snap, &store_);
        } else if (err != "io") {
            // 손상/스키마 불일치 = 무시 + 1행 로그(조용한 리셋 금지, 스펙 §4.7).
            std::fprintf(stderr, "media: snapshot ignored (%s)\n", err.c_str());
        }
        store_.SetSources(sources_);
        scanRequested_ = true;
        // 요청 시점부터 "스캔 중"으로 정직하게 표시한다 — 워커가 집기 전에
        // 들어온 쿼리가 완료 상태로 오인해 앱이 폴링을 멈추는 레이스를 막는다.
        scanning_ = true;
    }

    thumbs_.Start(stateDir_, 1);
    scanThread_ = std::thread([this] { ScanLoop(); });
}

void MediaService::Stop() {
    {
        std::lock_guard<std::mutex> lock(mu_);
        stop_ = true;
    }
    scanCv_.notify_all();
    if (scanThread_.joinable()) scanThread_.join();
    thumbs_.Stop();

    std::string dir;
    media::MediaSnapshot snap;
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (!stateDir_.empty()) {
            dir = stateDir_;
            snap = MakeSnapshot(&store_);
        }
        scanning_ = false;
        scanRequested_ = false;
        stop_ = false;
    }
    if (!dir.empty()) {
        std::string err;
        if (!media::SaveMediaSnapshot(snap, SnapshotPath(dir), &err)) {
            std::fprintf(stderr, "media: snapshot save failed (%s)\n",
                         err.c_str());
        }
        std::lock_guard<std::mutex> lock(mu_);
        stateDir_.clear();
    }
}

void MediaService::ScanLoop() {
    for (;;) {
        {
            std::unique_lock<std::mutex> lock(mu_);
            scanCv_.wait(lock, [this] { return stop_.load() || scanRequested_; });
            if (stop_.load()) return;
            scanRequested_ = false;
            scanning_ = true;
            scanned_ = 0;
            totalHint_ = 0;
        }
        RunScanPass();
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
            store_ = std::move(local);
            sources_ = sources;
            // 패스 도중 들어온 재스캔 요청이 있으면 계속 "스캔 중" — 교체 직후
            // 쿼리가 완료로 오인하지 않게(ScanLoop 꼬리와 같은 규칙).
            scanning_ = scanRequested_;
            scanned_ = ClampToU32(store_.Size());
            totalHint_ = scanned_;
            snap = MakeSnapshot(&store_);
        }
    }
    if (retry) return;  // 스캔 루프가 scanRequested_를 다시 집는다.
    std::string err;
    if (!media::SaveMediaSnapshot(snap, SnapshotPath(stateDir_), &err)) {
        std::fprintf(stderr, "media: snapshot save failed (%s)\n", err.c_str());
    }
}

void MediaService::HandleQuery(const std::string& json, std::string* reply) {
    if (reply == nullptr) return;
    reply->clear();
    media::MediaQuery q;
    if (!media::MediaQueryFromJson(json, &q)) return;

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

        std::string text = ReadAllText(settingsPath);
        if (text.empty()) text = "{}";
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
            if (!RewriteGalleryDirsText(&text, dirs) ||
                !WriteAtomicSettings(settingsPath, text)) {
                return;  // 빈 응답 = 실패(ok=0) — 부분 갱신 금지
            }
        }
        {
            std::lock_guard<std::mutex> lock(mu_);
            sources_ = BuildMediaSources(stateDir_);
            store_.SetSources(sources_);
            ++mutationVersion_;  // 진행 중 패스가 옛 소스로 교체하지 않게
            scanRequested_ = true;
            scanning_ = true;
        }
        scanCv_.notify_one();
        *reply = "{\"ok\":true,\"op\":";
        *reply += jk::json::Quote(op);
        *reply += "}";
        return;
    }

    // 소스 재구축/재스캔(Task 8) — reload_sources는 내부/호환용(설정을 이미
    // 바꾼 외부 호출자), rescan은 앱의 [새로고침]이 보낸다.
    // reload_sources: BuildMediaSources를 다시 돌려 sources_를 재구축한다.
    // rescan: 현재 소스 목록 그대로 스캔 워커를 다시 깨운다.
    // 둘 다 스캔 요청만 세우고 즉시 응답한다 — 쿼리는 스캔을 기다리지 않는다.
    if (op == "reload_sources" || op == "rescan") {
        {
            std::lock_guard<std::mutex> lock(mu_);
            if (op == "reload_sources" && storeOverride_ == nullptr) {
                sources_ = BuildMediaSources(stateDir_);
                store_.SetSources(sources_);
                // 진행 중인 스캔 패스가 옛 소스 복제본으로 교체하는 것을
                // 막는다(RunScanPass의 mutationVersion_ 가드가 재시도를 건다).
                ++mutationVersion_;
            }
            scanRequested_ = true;
            scanning_ = true;
        }
        scanCv_.notify_one();
        *reply = "{\"ok\":true,\"op\":";
        *reply += jk::json::Quote(op);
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
        {
            std::lock_guard<std::mutex> lock(mu_);
            media::MediaStore* store = storeOverride_ ? storeOverride_ : &store_;
            const std::int64_t now = static_cast<std::int64_t>(std::time(nullptr));
            for (std::uint64_t id : ids) {
                if (store->SetTrashed(id, op == "trash", now)) ++changed;
            }
            if (changed > 0) {
                store->BumpGeneration();
                ++mutationVersion_;
            }
        }
        *reply = MutateReply(op, changed, static_cast<int>(ids.size()) - changed);
        return;
    }

    // empty — 명시 ids 중 휴지통 항목만 unlink. 락 밖에서 파일을 지우고
    // 결과 성공분만 락 안에서 저장소에서 제거한다(쿼리 정지 최소화).
    std::vector<std::pair<std::uint64_t, std::string>> doomed;
    {
        std::lock_guard<std::mutex> lock(mu_);
        media::MediaStore* store = storeOverride_ ? storeOverride_ : &store_;
        for (std::uint64_t id : ids) {
            const media::MediaItem* it = store->Get(id);
            if (it != nullptr && it->is_trashed)
                doomed.emplace_back(id, it->path);
        }
    }
    std::vector<std::uint64_t> removed;
    int failed = 0;
    for (const auto& entry : doomed) {
        if (RemoveFileUtf8(entry.second))
            removed.push_back(entry.first);
        else
            ++failed;
    }
    int changed = 0;
    {
        std::lock_guard<std::mutex> lock(mu_);
        media::MediaStore* store = storeOverride_ ? storeOverride_ : &store_;
        for (std::uint64_t id : removed) {
            if (store->Remove(id)) ++changed;
        }
        if (changed > 0) {
            store->BumpGeneration();
            ++mutationVersion_;
        }
    }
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

bool MediaService::NotifyWritten(const std::string& path) {
    const std::string normalized = NormalizePath(path);
    if (normalized.empty()) return false;
    std::lock_guard<std::mutex> lock(mu_);
    bool underSource = false;
    for (const media::MediaSource& src : sources_) {
        if (normalized == src.path) {
            underSource = true;
            break;
        }
        if (normalized.size() > src.path.size() &&
            normalized.compare(0, src.path.size(), src.path) == 0 &&
            normalized[src.path.size()] == '/') {
            underSource = true;
            break;
        }
    }
    if (!underSource) return false;
    scanRequested_ = true;
    scanning_ = true;
    scanCv_.notify_one();
    return true;
}

void MediaService::SetStoreForTest(media::MediaStore* store) {
    std::lock_guard<std::mutex> lock(mu_);
    storeOverride_ = store;
}

}  // namespace jk::server
