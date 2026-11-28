// jk::media::MediaScanner 구현 — 헤더의 계약 주석이 단일 진실. 여기서는
// 플랫폼 파일 접점(정체성·머리 읽기)과 열거 상태기만 담는다: UI/전역 상태
// 없음, 단일 작성자 전제(락 없음).
//
// Windows 경로 함정: CreateFileA는 한글 경로를 ACP로 해석해 깨진다. 이 TU는
// windows.h를 끌어오지 않고(레거시 엔진 헤더와 공존하는 TU 오염 금지 계약)
// MusicModel.h:2284 선례대로 kernel32 함수를 수동 선언하고, 경로는
// jk::text::Utf8ToUtf16으로 UTF-8 → UTF-16 변환해 CreateFileW에 넘긴다.
// 열거는 std::filesystem을 쓴다(MusicModel 스캔 leg의 UTF-8 narrow 실측
// 수형 — libstdc++ fs가 UTF-8 경로를 왕복한다).

#include <media/JKMediaScanner.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <string>
#include <system_error>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include <media/JKMediaMeta.h>
#include <text/JKTextConv.h>

#if defined(_WIN32)

namespace jk::media {
namespace {

// kernel32 수동 선언 — windows.h 전개 금지(MusicModel.h 원문 선례 수형:
// DWORD = unsigned long, LPCWSTR = const wchar_t*, HANDLE/LPVOID = void*).
// FILETIME·BY_HANDLE_FILE_INFORMATION은 winnt.h 원문 배치와 ABI 호환.
struct WinFileTime {
    unsigned long lo;
    unsigned long hi;
};
struct WinFileInfo {
    unsigned long attributes;
    WinFileTime creation;
    WinFileTime access;
    WinFileTime write;
    unsigned long volumeSerial;
    unsigned long sizeHigh;
    unsigned long sizeLow;
    unsigned long links;
    unsigned long indexHigh;
    unsigned long indexLow;
};

extern "C" __declspec(dllimport) void* __stdcall CreateFileW(
    const wchar_t* fileName, unsigned long desiredAccess,
    unsigned long shareMode, void* securityAttributes,
    unsigned long creationDisposition, unsigned long flagsAndAttributes,
    void* templateFile);
extern "C" __declspec(dllimport) int __stdcall GetFileInformationByHandle(
    void* file, WinFileInfo* info);
extern "C" __declspec(dllimport) int __stdcall ReadFile(
    void* file, void* buffer, unsigned long toRead, unsigned long* read,
    void* overlapped);
extern "C" __declspec(dllimport) int __stdcall CloseHandle(void* object);
extern "C" __declspec(dllimport) unsigned long __stdcall GetLastError();

// winbase/wnint 상수 로컬 복제(원문 형식 주석).
constexpr unsigned long kGenericRead = 0x80000000ul;       // GENERIC_READ
constexpr unsigned long kFileReadAttributes = 0x80ul;      // FILE_READ_ATTRIBUTES
constexpr unsigned long kShareAll = 0x7ul;                 // READ|WRITE|DELETE
constexpr unsigned long kOpenExisting = 3ul;               // OPEN_EXISTING
constexpr unsigned long kFileAttributeNormal = 0x80ul;     // FILE_ATTRIBUTE_NORMAL
constexpr unsigned long kBackupSemantics = 0x02000000ul;   // FILE_FLAG_BACKUP_SEMANTICS
constexpr unsigned long kAttributeReparsePoint = 0x400ul;  // FILE_ATTRIBUTE_REPARSE_POINT
constexpr unsigned long kAttributeOffline = 0x1000ul;      // FILE_ATTRIBUTE_OFFLINE
constexpr unsigned long kAttributeRecallOnDataAccess = 0x400000ul;  // RECALL_ON_DATA_ACCESS
constexpr unsigned long kErrorFileNotFound = 2ul;
constexpr unsigned long kErrorPathNotFound = 3ul;
constexpr unsigned long kErrorAccessDenied = 5ul;

}  // namespace
}  // namespace jk::media

#else  // !_WIN32

#include <cerrno>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#endif

namespace jk::media {
namespace {

namespace fs = std::filesystem;

enum class OpenStatus { Ok, NotFound, Denied, Other };

#if defined(_WIN32)

void* InvalidHandleValue() {
    return reinterpret_cast<void*>(static_cast<std::intptr_t>(-1));
}

OpenStatus StatusFromWinError(unsigned long e) {
    if (e == kErrorFileNotFound || e == kErrorPathNotFound)
        return OpenStatus::NotFound;  // ENOENT 상당
    if (e == kErrorAccessDenied) return OpenStatus::Denied;  // EACCES 상당
    return OpenStatus::Other;  // EBUSY/EIO/공유 위반 등 — 항목 보존
}

// 열린 네이티브 핸들 + 메타정보. dir=true면 디렉터리(속성 접근 + BACKUP
// SEMANTICS), false면 데이터 읽기 가능한 파일 핸들.
struct Native {
    void* handle = InvalidHandleValue();
    WinFileInfo info{};
    bool valid = false;
};

OpenStatus NativeOpen(const std::string& path, bool dir, Native* n) {
    const std::wstring wide = jk::text::Utf8ToUtf16(path);
    if (wide.empty()) return OpenStatus::Other;  // 부적합 UTF-8 = fail-closed
    const unsigned long access = dir ? kFileReadAttributes : kGenericRead;
    const unsigned long flags = dir ? kBackupSemantics : kFileAttributeNormal;
    void* h = CreateFileW(wide.c_str(), access, kShareAll, nullptr,
                          kOpenExisting, flags, nullptr);
    if (h == InvalidHandleValue()) return StatusFromWinError(GetLastError());
    WinFileInfo info{};
    if (GetFileInformationByHandle(h, &info) == 0) {
        const OpenStatus st = StatusFromWinError(GetLastError());
        CloseHandle(h);
        return st;
    }
    n->handle = h;
    n->info = info;
    n->valid = true;
    return OpenStatus::Ok;
}

void NativeClose(Native* n) {
    if (n->valid) {
        CloseHandle(n->handle);
        n->valid = false;
    }
}

FileIdentity IdentityFrom(const Native& n) {
    FileIdentity id;
    id.dev = static_cast<std::uint64_t>(n.info.volumeSerial);
    id.ino = (static_cast<std::uint64_t>(n.info.indexHigh) << 32) |
             static_cast<std::uint64_t>(n.info.indexLow);
    return id;
}

bool NativeIsReparse(const Native& n) {
    return (n.info.attributes & kAttributeReparsePoint) != 0;
}

// OneDrive 등 클라우드 자리표시자: reparse + OFFLINE/RECALL_ON_DATA_ACCESS.
// 데이터 핸들을 열면 수화(hydration)를 유발하므로 스캔에서 건너뛴다.
// 속성 접근(FILE_READ_ATTRIBUTES)만으로 판정한다.
bool NativeIsCloudPlaceholder(const Native& n) {
    const unsigned long a = n.info.attributes;
    return (a & kAttributeReparsePoint) != 0 &&
           (a & (kAttributeOffline | kAttributeRecallOnDataAccess)) != 0;
}

bool NativeReadHead(Native* n, std::uint8_t* buf, std::size_t cap,
                    std::size_t* got, OpenStatus* st) {
    unsigned long read = 0;
    if (ReadFile(n->handle, buf, static_cast<unsigned long>(cap), &read,
                 nullptr) == 0) {
        *st = StatusFromWinError(GetLastError());
        return false;
    }
    *got = static_cast<std::size_t>(read);
    *st = OpenStatus::Ok;
    return true;
}

#else  // !_WIN32

OpenStatus StatusFromErrno(int e) {
    if (e == ENOENT || e == ENOTDIR) return OpenStatus::NotFound;
    if (e == EACCES || e == EPERM) return OpenStatus::Denied;
    return OpenStatus::Other;  // EBUSY/EIO/EMFILE 등 — 항목 보존
}

struct Native {
    int fd = -1;
    struct stat st {};
};

OpenStatus NativeOpen(const std::string& path, bool dir, Native* n) {
    (void)dir;  // posix는 디렉터리도 O_RDONLY로 열린다
    int flags = O_RDONLY;
#ifdef O_CLOEXEC
    flags |= O_CLOEXEC;
#endif
    const int fd = ::open(path.c_str(), flags);
    if (fd < 0) return StatusFromErrno(errno);
    if (::fstat(fd, &n->st) != 0) {
        const int e = errno;
        ::close(fd);
        return StatusFromErrno(e);
    }
    n->fd = fd;
    return OpenStatus::Ok;
}

void NativeClose(Native* n) {
    if (n->fd >= 0) {
        ::close(n->fd);
        n->fd = -1;
    }
}

FileIdentity IdentityFrom(const Native& n) {
    FileIdentity id;
    id.dev = static_cast<std::uint64_t>(n.st.st_dev);
    id.ino = static_cast<std::uint64_t>(n.st.st_ino);
    return id;
}

bool NativeIsReparse(const Native&) { return false; }
bool NativeIsCloudPlaceholder(const Native&) { return false; }  // posix 무해당

bool NativeReadHead(Native* n, std::uint8_t* buf, std::size_t cap,
                    std::size_t* got, OpenStatus* st) {
    for (;;) {
        const ssize_t r = ::read(n->fd, buf, cap);
        if (r >= 0) {
            *got = static_cast<std::size_t>(r);
            *st = OpenStatus::Ok;
            return true;
        }
        if (errno == EINTR) continue;
        *st = StatusFromErrno(errno);
        return false;
    }
}

#endif

// ---- 정체성 키 -----------------------------------------------------------
// 두 축을 한 문자열 키 공간에 모은다: "i:<dev>:<ino>"(정체성) /
// "p:<path>"(경로 폴백). 경로 폴백은 정체성을 얻지 못한 파일·디렉터리도
// 크래시 없이 같은 패스 안에서 중복 진입을 막는다.

std::string IdentityKey(const FileIdentity& id) {
    return "i:" + std::to_string(id.dev) + ":" + std::to_string(id.ino);
}

std::string PathKey(const std::string& path) { return "p:" + path; }

// ---- 시간 변환 -----------------------------------------------------------

std::int64_t ToUnixSeconds(fs::file_time_type t) {
    // file_clock → system_clock: 두 clock의 "지금" 차이를 빼서 옮긴다
    // (C++17 이식 수형; file_clock epoch는 플랫폼마다 다르다).
    using namespace std::chrono;
    const auto systemT = time_point_cast<system_clock::duration>(
        t - fs::file_time_type::clock::now() + system_clock::now());
    return static_cast<std::int64_t>(
        duration_cast<seconds>(systemT.time_since_epoch()).count());
}

// 500ms 안정화 대기(스펙: 외부 쓰기 중인 파일은 pending). 스캔 시작 기준이
// 아니라 호출 시점의 file_clock now와 비교한다.
// 미래 mtime은 시계 오차/다른 기기 복사일 수 있다 — 약 [-5s, 500ms) 창만
// pending으로 본다. 그보다 먼 미래 값이 항목을 영원히 pending으로 숨기는
// 것을 막는다(§4.5).
bool IsPending(fs::file_time_type t) {
    using namespace std::chrono;
    const auto age = fs::file_time_type::clock::now() - t;
    return age < milliseconds(500) && age >= milliseconds(-5000);
}

// ---- 촬영시각 ------------------------------------------------------------

// JPEG 마커열에서 APP1 "Exif\0\0" 뒤 TIFF 블록 오프셋/길이를 찾는다.
// ParseExifDateTimeOriginal은 TIFF 블록 시작을 기대하므로 여기서 벗긴다.
bool JpegExifTiff(const std::uint8_t* d, std::size_t n, std::size_t* off,
                  std::size_t* len) {
    if (n < 4 || d[0] != 0xFF || d[1] != 0xD8) return false;
    std::size_t pos = 2;
    while (pos < n) {
        if (d[pos] != 0xFF) return false;  // 마커 정렬 깨짐 = 손상
        std::size_t markerPos = pos;
        while (markerPos + 1 < n && d[markerPos + 1] == 0xFF) ++markerPos;
        if (markerPos + 1 >= n) return false;
        const std::uint8_t marker = d[markerPos + 1];
        if (marker == 0xD8 || marker == 0x01 ||
            (marker >= 0xD0 && marker <= 0xD7)) {
            pos = markerPos + 2;  // 길이 없는 스탠드얼론 마커
            continue;
        }
        if (marker == 0xD9 || marker == 0xDA) return false;  // SOS 전에 없음
        if (markerPos + 4 > n) return false;
        const std::size_t segLen =
            (static_cast<std::size_t>(d[markerPos + 2]) << 8) | d[markerPos + 3];
        if (segLen < 2 || markerPos + 2 + segLen > n) return false;
        if (marker == 0xE1 && segLen >= 8 &&
            std::memcmp(d + markerPos + 4, "Exif\0\0", 6) == 0) {
            *off = markerPos + 10;  // 0xFF 0xE1 | length | "Exif\0\0" (6)
            *len = segLen - 8;
            return true;
        }
        pos = markerPos + 2 + segLen;
    }
    return false;
}

constexpr std::size_t kMetaHeadCap = 64u * 1024u;  // 스펙: 파일 머리 64KiB

// ---- 열거 상태 -----------------------------------------------------------

struct ScanCtx {
    MediaStore* store = nullptr;
    ScanStats* stats = nullptr;
    std::uint32_t source_id = 0;
    int max_depth = 0;
    const std::function<bool()>* cancel = nullptr;
    bool cancelled = false;
    // 정체성/경로 → id. 스캔 시작 시 저장소의 같은 소스 항목에서 재구성하고,
    // 이번 패스에서 만난 항목으로 갱신한다.
    std::unordered_map<std::string, std::uint64_t> idsByKey;
    std::unordered_map<std::string, std::uint64_t> idsByPath;
    std::unordered_set<std::string> visitedDirs;
    // 이번 패스에서 보존/신규 배정한 id — 오류 0인 패스의 삭제 청소 근거.
    std::vector<std::uint64_t> seen;
};

// 열거 오류 → err 코드. 접근 거부 = "denied", 부재 = "not_found", 그 밖 = "io".
const char* ListErrorCode(const std::error_code& ec) {
    if (ec == std::errc::permission_denied) return "denied";
    if (ec == std::errc::no_such_file_or_directory) return "not_found";
    return "io";
}

bool Cancelled(ScanCtx& ctx) {
    if (ctx.cancelled) return true;
    if (ctx.cancel != nullptr && *ctx.cancel && (*ctx.cancel)())
        ctx.cancelled = true;
    return ctx.cancelled;
}

// 저장소의 기존 항목(같은 source_id)의 영속 identity 필드에서 정체성→id
// 맵을 재구성한다 — 경로를 다시 열지 않으므로 이름이 바뀐 파일도 id가 산다.
// identity가 0인 구스냅샷 항목은 경로 키만 남고, 첫 재스캔이 값을 채운다.
void BuildKnownIds(ScanCtx& ctx) {
    for (const MediaItem& it : ctx.store->Items()) {
        if (it.source_id != ctx.source_id) continue;
        ctx.idsByPath[it.path] = it.id;
        if (it.identity_ino != 0) {
            FileIdentity id;
            id.dev = it.identity_dev;
            id.ino = it.identity_ino;
            ctx.idsByKey[IdentityKey(id)] = it.id;
        }
    }
}

void HandleFile(ScanCtx& ctx, const fs::directory_entry& entry) {
    ++ctx.stats->files;
    const std::string path = entry.path().generic_string();
    MediaKind kind = MediaKind::Image;
    if (!ClassifyMediaPath(path, &kind, nullptr)) {
        ++ctx.stats->skipped;
        return;
    }

    std::error_code ec;
    const fs::file_time_type lwt = entry.last_write_time(ec);
    const bool haveTime = !ec;
    std::error_code sizeEc;
    const std::uintmax_t size = entry.file_size(sizeEc);

    // 1) 속성/정체성 핸들 — 데이터 접근 없는 FILE_READ_ATTRIBUTES(Windows)/
    //    O_RDONLY+stat(posix). 클라우드 자리표시자 판정을 데이터 개방보다 먼저
    //    해야 OneDrive 수화를 유발하지 않는다.
    Native attrs;
    const OpenStatus ost = NativeOpen(path, true, &attrs);
    if (ost == OpenStatus::NotFound) {
        // 열거 후 소멸(ENOENT) — 경로로 기존 id를 알면 항목 제거 후보.
        auto known = ctx.idsByPath.find(path);
        if (known != ctx.idsByPath.end()) {
            ctx.store->Remove(known->second);
            ctx.idsByPath.erase(known);
        }
        return;
    }
    if (ost != OpenStatus::Ok) {
        ++ctx.stats->errors;  // EACCES/EBUSY/EIO — 기존 항목 보존
        return;
    }
    const FileIdentity identity = IdentityFrom(attrs);
    if (NativeIsCloudPlaceholder(attrs)) {
        // 수화 방지 — 이번 패스에서 열지 않는다. 기존 항목이 있으면 seen에
        // 넣어 오류 0 삭제 청소에서 지워지지 않게 보존한다(일시적 미열람 =
        // 삭제 아님).
        NativeClose(&attrs);
        ++ctx.stats->skipped;
        auto known = ctx.idsByPath.find(path);
        if (known != ctx.idsByPath.end()) ctx.seen.push_back(known->second);
        return;
    }
    NativeClose(&attrs);

    const std::string key =
        identity.ino != 0 ? IdentityKey(identity) : PathKey(path);
    std::uint64_t id = 0;
    auto byKey = ctx.idsByKey.find(key);
    if (byKey != ctx.idsByKey.end()) {
        id = byKey->second;
    } else {
        auto byPath = ctx.idsByPath.find(path);
        if (byPath != ctx.idsByPath.end()) id = byPath->second;
    }

    MediaItem item;
    if (id != 0) {
        if (const MediaItem* old = ctx.store->Get(id)) item = *old;  // 휴지통 등 보존
    }
    item.id = id;  // 0이면 Upsert가 NextId 배정
    item.kind = kind;
    item.path = path;
    item.source_id = ctx.source_id;
    item.identity_dev = identity.dev;
    item.identity_ino = identity.ino;
    item.size = sizeEc ? 0 : static_cast<std::uint64_t>(size);
    item.mtime = haveTime ? ToUnixSeconds(lwt) : 0;
    item.is_pending = haveTime && IsPending(lwt);

    // 촬영시각: 파서가 있는 종류만 데이터 핸들로 머리 64KiB를 읽는다(그 밖은
    // mtime 폴백 — 불필요한 I/O 없음). 읽기 실패 = mtime 폴백 + 오류 계수.
    const std::string ext = detail::ExtensionOf(path);
    const bool wantsExif = ext == ".jpg" || ext == ".jpeg";
    const bool wantsMp4 = ext == ".mp4" || ext == ".mov" || ext == ".m4v";
    const bool wantsPng = ext == ".png";
    std::int64_t exif = 0;
    std::int64_t container = 0;
    // 표시 메타(§4.2) — 실패는 0(미상) 유지. 이미지 width/height, 영상
    // duration_ms. 스캔마다 다시 읽으므로 이전 값이 남지 않게 로컬에 모은다.
    std::int32_t width = 0;
    std::int32_t height = 0;
    std::int64_t durationMs = 0;
    // EXIF Orientation(0x0112, 1..8)도 같은 JPEG 머리에서 스탬프한다. 실패 =
    // 0(미상) — 썸네일 서비스는 0을 "회전 없음"으로 소비한다.
    std::uint8_t orientation = 0;
    if (wantsExif || wantsMp4 || wantsPng) {
        Native reader;
        const OpenStatus rost = NativeOpen(path, false, &reader);
        if (rost == OpenStatus::NotFound) {
            auto known = ctx.idsByPath.find(path);
            if (known != ctx.idsByPath.end()) {
                ctx.store->Remove(known->second);
                ctx.idsByPath.erase(known);
            }
            return;
        }
        if (rost != OpenStatus::Ok) {
            ++ctx.stats->errors;  // 데이터 개방 거부/잠김 — 기존 항목 보존
            return;
        }
        std::uint8_t head[kMetaHeadCap];
        std::size_t got = 0;
        OpenStatus readStatus = OpenStatus::Ok;
        if (!NativeReadHead(&reader, head, sizeof head, &got, &readStatus)) {
            if (readStatus != OpenStatus::Ok) ++ctx.stats->errors;
            got = 0;
        }
        NativeClose(&reader);
        if (wantsExif) {
            std::size_t off = 0, len = 0;
            if (JpegExifTiff(head, got, &off, &len)) {
                ParseExifDateTimeOriginal(head + off, len, &exif);
                ParseExifOrientation(head + off, len, &orientation);
            }
            ParseJpegDimensions(head, got, &width, &height);
        } else if (wantsPng) {
            ParsePngDimensions(head, got, &width, &height);
        } else {
            ParseMp4CreationTime(head, got, &container);
            ParseMp4DurationMs(head, got, &durationMs);
        }
    }
    item.orientation = orientation;
    item.width = width;
    item.height = height;
    // duration_ms는 int32 필드 — 파서의 int64를 포화시킨다.
    if (durationMs > INT32_MAX)
        item.duration_ms = INT32_MAX;
    else if (durationMs > 0)
        item.duration_ms = static_cast<std::int32_t>(durationMs);
    else
        item.duration_ms = 0;
    item.captured_at =
        ChooseCapturedAt(exif, container, 0, item.mtime, &item.captured_src);

    MediaItem* stored = ctx.store->Upsert(std::move(item));
    ctx.idsByKey[key] = stored->id;
    ctx.idsByPath[path] = stored->id;
    ctx.seen.push_back(stored->id);
    ++ctx.stats->indexable;
}

void ScanDir(ScanCtx& ctx, const fs::path& dir, int depth) {
    if (Cancelled(ctx)) return;  // 디렉터리 경계 — 취소 청구 지점
    std::error_code ec;
    fs::directory_iterator it(dir, ec);
    if (ec) {
        ++ctx.stats->errors;
        return;
    }
    const fs::directory_iterator end;
    for (; it != end; it.increment(ec)) {
        const fs::directory_entry& entry = *it;
        std::error_code kindEc;
        const bool isDir = entry.is_directory(kindEc);
        if (kindEc) {
            ++ctx.stats->errors;
            continue;
        }
        if (!isDir) {
            std::error_code fileEc;
            const bool regular = entry.is_regular_file(fileEc);
            if (fileEc) {
                ++ctx.stats->errors;
            } else if (regular) {
                HandleFile(ctx, entry);
            } else {
                ++ctx.stats->skipped;  // 장치·소켓·소멸 링크 등
            }
            continue;
        }

        // 깊이 계약: d < max_depth일 때만 자식(d+1)으로 내려간다.
        if (depth >= ctx.max_depth) continue;
        const std::string name = entry.path().filename().string();
        if (IsIgnoredDirName(name)) continue;

        const std::string childPath = entry.path().generic_string();
        Native n;
        const OpenStatus ost = NativeOpen(childPath, true, &n);
        if (ost == OpenStatus::NotFound) continue;  // 열거 후 소멸
        if (ost != OpenStatus::Ok) {
            ++ctx.stats->errors;
            continue;
        }
        // Windows 심링크·junction(reparse point)은 재귀 금지 — MinGW
        // libstdc++가 is_symlink()로 놓치는 형이 있어 속성 비트로 판정한다
        // (MusicModel.h IsReparseDir 원문 실측 승계).
        if (NativeIsReparse(n)) {
            NativeClose(&n);
            continue;
        }
        const FileIdentity identity = IdentityFrom(n);
        NativeClose(&n);
        const std::string key =
            identity.ino != 0 ? IdentityKey(identity) : PathKey(childPath);
        if (!ctx.visitedDirs.insert(key).second) continue;  // 순환/중복 진입
        ScanDir(ctx, entry.path(), depth + 1);
        if (ctx.cancelled) return;
    }
    // increment 실패는 it를 end로 만들어 루프 몸통에서 관측되지 않는다 —
    // 루프 종료 후 ec를 검사해야 사문이 없다(리뷰 Minor).
    if (ec) ++ctx.stats->errors;
}

}  // namespace

bool FileIdentityOf(const std::string& path, FileIdentity* out) {
    if (out == nullptr) return false;
    *out = FileIdentity{};
    Native n;
    // 속성 접근은 파일/디렉터리 모두에 성립한다(BACKUP_SEMANTICS는 Win 전용).
    if (NativeOpen(path, true, &n) != OpenStatus::Ok) return false;
    const FileIdentity id = IdentityFrom(n);
    NativeClose(&n);
    if (id.ino == 0) return false;  // index 미상 = 경로 폴백 계약
    *out = id;
    return true;
}

bool MediaScanner::ScanRoot(const std::string& root, std::uint32_t source_id,
                            int max_depth, MediaStore& store, ScanStats* stats,
                            std::function<bool()> cancel, std::string* err) {
    if (err != nullptr) err->clear();
    ScanStats local;
    ScanCtx ctx;
    ctx.store = &store;
    ctx.stats = stats != nullptr ? stats : &local;
    ctx.source_id = source_id;
    ctx.max_depth = max_depth < 0 ? 0 : max_depth;
    ctx.cancel = &cancel;

    Native rootNative;
    const OpenStatus ost = NativeOpen(root, true, &rootNative);
    if (ost != OpenStatus::Ok) {
        if (err != nullptr) {
            *err = ost == OpenStatus::NotFound
                       ? "not_found"
                       : (ost == OpenStatus::Denied ? "denied" : "io");
        }
        return false;
    }
    const FileIdentity rootId = IdentityFrom(rootNative);
    NativeClose(&rootNative);
    {
        std::error_code dirEc;
        if (!fs::is_directory(fs::path(root), dirEc)) {
            if (err != nullptr)
                *err = dirEc ? ListErrorCode(dirEc) : "not_a_directory";
            return false;
        }
    }
    // 루트 열거 사전 검사 — 접근 불가 루트가 빈 성공으로 보고되면 안 된다
    // (헤더 계약: 실패 = false + "denied"/"io").
    {
        std::error_code listEc;
        const fs::directory_iterator probe(fs::path(root), listEc);
        if (listEc) {
            if (err != nullptr) *err = ListErrorCode(listEc);
            return false;
        }
    }
    ctx.visitedDirs.insert(rootId.ino != 0 ? IdentityKey(rootId)
                                           : PathKey(root));

    BuildKnownIds(ctx);
    const std::uint32_t errorsBefore = ctx.stats->errors;
    ScanDir(ctx, fs::path(root), 0);
    // 삭제 반영은 오류 0 + 미취소인 완전한 패스에서만 — 열거/개방의 일시
    // 오류가 항목 삭제로 오인되지 않게. 취소는 true로 보고한다(부분 결과는
    // 이미 store에 반영돼 있다).
    if (!ctx.cancelled && ctx.stats->errors == errorsBefore)
        ctx.store->RemoveUnseen(ctx.source_id, ctx.seen);
    return true;
}

namespace {

// 감시 통지 경로가 전체 스캐너의 제외/깊이 계약 밖인가(Task 9 리뷰 R1).
// root가 주어지면 루트 기준 상대 구성요소로 판정한다 — 루트 자신의 이름은
// 검사하지 않는다(사용자가 루트로 등록한 `D:/build` 폴더는 전체 스캐너도
// 스캔한다). 마지막 구성요소는 파일명이므로 제외 이름 검사에서 뺀다.
// 깊이 = 루트 기준 디렉터리 수(파일 포함 깊이 d는 d개 디렉터리 아래).
// max_depth=16이면 디렉터리 16단까지 내려가므로 17단 이상 파일은 스킵.
constexpr int kScanPathMaxDepth = 16;

bool IsExcludedWatchPath(const std::string& path, const std::string& root) {
    std::string rel = path;
    if (!root.empty() && rel.size() > root.size() &&
        rel.compare(0, root.size(), root) == 0 &&
        (rel[root.size()] == '/' || rel[root.size()] == '\\')) {
        rel = rel.substr(root.size() + 1);
    }
    std::size_t dirs = 0;
    std::size_t start = 0;
    while (start < rel.size()) {
        std::size_t end = rel.find_first_of("/\\", start);
        if (end == std::string::npos) end = rel.size();
        const bool last = (end == rel.size());
        const std::string component = rel.substr(start, end - start);
        if (!component.empty() && !last) {
            if (IsIgnoredDirName(component)) return true;
            ++dirs;
        }
        if (last) break;
        start = end + 1;
    }
    if (!root.empty() &&
        dirs > static_cast<std::size_t>(kScanPathMaxDepth))
        return true;
    return false;
}

}  // namespace

bool MediaScanner::ScanPath(const std::string& path, std::uint32_t source_id,
                            MediaStore& store, ScanStats* stats,
                            std::string* err, bool stable,
                            const std::string& scanRoot) {
    if (err != nullptr) err->clear();
    ScanStats local;
    ScanCtx ctx;
    ctx.store = &store;
    ctx.stats = stats != nullptr ? stats : &local;
    ctx.source_id = source_id;
    ctx.max_depth = 0;  // 단일 경로 — 하위 열거 없음
    ctx.cancel = nullptr;
    BuildKnownIds(ctx);

    const fs::path p(path);
    const std::string norm = p.generic_string();  // 스캔 경로 키와 같은 표기

    // 전체 스캐너가 절대 들어가지 않는 경로(제외 이름/깊이 초과)는 감시 subtree
    // 통지로만 도달한다 — 인덱스에 넣지 않는다(다음 전체 스캔에서 사라질
    // 항목의 깜빡임 방지).
    if (IsExcludedWatchPath(norm, scanRoot)) {
        std::uint64_t doomed = 0;
        for (const MediaItem& it : store.Items()) {
            if (it.source_id == source_id && it.path == norm) {
                doomed = it.id;
                break;
            }
        }
        if (doomed != 0) store.Remove(doomed);
        ++ctx.stats->skipped;
        return true;
    }

    std::error_code ec;
    const bool exists = fs::exists(p, ec);
    if (ec) {
        ++ctx.stats->errors;
        if (err != nullptr) *err = "io";
        return false;  // 일시 오류 — 기존 항목 보존
    }
    if (!exists) {
        // 삭제/이름변경(OLD_NAME) — 경로 키로 기존 항목만 정리한다.
        auto known = ctx.idsByPath.find(norm);
        if (known != ctx.idsByPath.end()) store.Remove(known->second);
        return true;
    }

    if (!ClassifyMediaPath(norm, nullptr, nullptr)) {
        // 미디어가 아니게 바뀐 경로(확장자 변경 등) — 잔재 정리.
        std::uint64_t doomed = 0;
        for (const MediaItem& it : store.Items()) {
            if (it.source_id == source_id && it.path == norm) {
                doomed = it.id;
                break;
            }
        }
        if (doomed != 0) store.Remove(doomed);
        ++ctx.stats->skipped;
        return true;
    }

    const std::uint32_t errorsBefore = ctx.stats->errors;
    fs::directory_entry entry(p, ec);
    if (ec) {
        ++ctx.stats->errors;
        if (err != nullptr) *err = "io";
        return false;
    }
    HandleFile(ctx, entry);
    if (ctx.stats->errors != errorsBefore) {
        if (err != nullptr) *err = "io";  // 접근 실패 — 기존 항목 보존
        return false;
    }
    if (stable) {
        // 내부 캡처(NotifyWritten)는 mtime이 방금이어도 확정이다 — pending을
        // 내리고 다시 Upsert한다(썸네일/쿼리 대상으로 즉시 편입).
        std::uint64_t id = 0;
        for (const MediaItem& it : store.Items()) {
            if (it.source_id == source_id && it.path == norm) {
                id = it.id;
                break;
            }
        }
        if (id != 0) {
            MediaItem copy = *store.Get(id);
            if (copy.is_pending) {
                copy.is_pending = false;
                store.Upsert(copy);
            }
        }
    }
    return true;
}

}  // namespace jk::media
