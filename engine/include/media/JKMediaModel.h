#ifndef JKMEDIAMODEL_H
#define JKMEDIAMODEL_H

// jk::media — media index model + pure rules (spec
// 2026-11-28-media-index-gallery-design §4.3). Header-inline on purpose: the
// selftest (engine/src/tests/JKSelfTest.cpp, block media-1a..1e) asserts these
// parts by direct link with no extra TU, and the store/scanner/gallery tasks
// consume the same structs. This header is the single truth for the type
// matrix — it must stay free of platform file I/O, SDL/ImGui/client types and
// third-party dependencies (v1: no SQLite, no FFmpeg).
//
// Contract highlights:
//  - 미디어 인식(목록 노출)과 디코드/메타 가능 여부는 별개 축이다
//    (§4.3.1: HEIC/WebP 등은 인식하되 디코드 불가 — 조용히 숨기지 않고
//    개수로 노출하는 쪽이 소비자 책임).
//  - captured_at은 EXIF → 컨테이너(MP4) → 파일 생성시각 → mtime 순으로 고른다
//    (0/음수는 "미상"으로 보아 다음 후보로).
//  - 휴지통 만료는 표시 규칙일 뿐이다 — v1은 자동 unlink가 없다(§12 결정 6).
//    TrashExpiresAt은 "언제 만료되는가"만 계산한다.

#include <cstdint>
#include <string>
#include <vector>

namespace jk::media {

// §4.3.1 미디어 타입 매트릭스. Audio는 v1 스캔 제외지만 계약의 kind는 준비한다.
enum class MediaKind : std::uint8_t { Image = 0, Video = 1, Audio = 2 };

// captured_at의 출처 — UI가 "이 날짜는 정확하지 않을 수 있다"를 판단하는 근거.
enum class CapturedSrc : std::uint8_t { Exif = 0, Container = 1, Birth = 2, Mtime = 3 };

// 인덱스가 들고 있는 미디어 항목. 기본값은 "미지정/없음" 쪽으로 둔다 —
// 부분 초기화한 MediaItem이 조용히 trashed/pending으로 읽히지 않게.
struct MediaItem {
    std::uint64_t id = 0;
    // 파일 정체성(dev, ino) — 스캔 사이 이동/이름변경에도 id를 유지하는 근거.
    // 0 = 미상(구스냅샷·정체성 미획득) — 그때는 경로가 유일한 키다.
    std::uint64_t identity_dev = 0;
    std::uint64_t identity_ino = 0;
    MediaKind kind = MediaKind::Image;
    std::string path;  // UTF-8 정본(스펙 전역 제약)
    std::uint32_t source_id = 0;
    std::uint64_t size = 0;
    std::int64_t mtime = 0;        // unix sec
    std::int64_t captured_at = 0; // unix sec (0 = 미상)
    CapturedSrc captured_src = CapturedSrc::Mtime;
    std::int32_t width = 0;
    std::int32_t height = 0;
    std::int32_t duration_ms = 0;  // video만; 미상 0
    std::uint8_t orientation = 0;  // EXIF 1..8; 0 = 미상
    bool is_trashed = false;
    std::int64_t trashed_at = 0;
    std::int64_t expires_at = 0;
    bool is_pending = false;       // 500ms 안정화 대기(외부 쓰기)
    std::string poster_key;        // 영상 포스터 캐시 키(없으면 빈값)
    // 객체 태그(P2, 2026-12-07): 소문자 COCO 라벨, 중복 없음, 최대 20.
    // tag_source: 0=없음, 1=온디바이스 검출기. 이 필드는 선택 직렬화 —
    // 구 스냅샷/응답에는 없고, 없으면 빈 태그로 읽는다(하위 호환).
    std::vector<std::string> tags;
    std::uint32_t tag_source = 0;
};

// 스캔 소스(루트 폴더)와 그 건강 상태. status는 UI 칩·에러 문구의 단일 근거다.
struct MediaSource {
    std::uint32_t id = 0;
    std::string path;  // UTF-8 정본
    bool user = false; // 사용자가 추가한 폴더인가
    bool enabled = true;
    enum class Status : std::uint8_t {
        Ok,
        Scanning,
        PermissionDenied,
        Offline,
        Degraded,
        Error,
    };
    Status status = Status::Ok;
    std::string last_error;
    std::uint32_t item_count = 0;
    std::uint64_t generation = 0;
    std::int64_t last_scan = 0;
};

namespace detail {

inline char LowerAscii(char c) {
    return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
}

// ASCII 대소문자 무시 비교 — 경로는 바이트열이므로 로케일을 타면 안 된다.
inline bool EqualsCaseless(const std::string& s, const char* lit) {
    std::size_t i = 0;
    for (; i < s.size() && lit[i] != '\0'; ++i) {
        if (LowerAscii(s[i]) != LowerAscii(lit[i])) return false;
    }
    return i == s.size() && lit[i] == '\0';
}

inline bool StartsWithCaseless(const std::string& s, const char* prefix) {
    std::size_t i = 0;
    for (; prefix[i] != '\0'; ++i) {
        if (i >= s.size() || LowerAscii(s[i]) != LowerAscii(prefix[i])) return false;
    }
    return true;
}

// 마지막 '.' 이후(구분자 이후)를 소문자 확장자로 돌려준다. 점이 없거나
// 마지막 성분이 점으로 시작하면 빈 문자열.
inline std::string ExtensionOf(const std::string& path) {
    std::size_t sep = path.find_last_of("/\\");
    std::size_t start = (sep == std::string::npos) ? 0 : sep + 1;
    std::size_t dot = path.find_last_of('.');
    if (dot == std::string::npos || dot < start) return std::string();
    std::string ext;
    ext.reserve(path.size() - dot);
    for (std::size_t i = dot; i < path.size(); ++i) ext.push_back(LowerAscii(path[i]));
    return ext;
}

inline std::string Hex64(std::uint64_t v) {
    static const char kHex[] = "0123456789abcdef";
    std::string out(16, '0');
    for (int i = 15; i >= 0; --i) {
        out[static_cast<std::size_t>(i)] = kHex[v & 0xFu];
        v >>= 4;
    }
    return out;
}

}  // namespace detail

// 경로 확장자로 미디어 종류를 판정한다(§4.3.1 그대로). 인식하면 true를 돌려주고
// kind/decodable(둘 다 null 허용)을 채운다. 인식하지 못하면 false이고 출력은
// 건드리지 않는다 — 호출부는 "미디어 아님"만 알면 된다.
// decodable = 썸네일/뷰 렌디션을 만들 수 있는가(image), duration·captured_at을
// 읽을 수 있는가(video). 인식하지만 false인 항목은 목록에는 남긴다.
inline bool ClassifyMediaPath(const std::string& path, MediaKind* kind,
                              bool* decodable) {
    const std::string ext = detail::ExtensionOf(path);
    if (ext.empty()) return false;
    auto assign = [&](MediaKind k, bool dec) {
        if (kind != nullptr) *kind = k;
        if (decodable != nullptr) *decodable = dec;
        return true;
    };
    if (ext == ".png" || ext == ".jpg" || ext == ".jpeg")
        return assign(MediaKind::Image, true);
    if (ext == ".heic" || ext == ".heif" || ext == ".webp" || ext == ".gif" ||
        ext == ".bmp" || ext == ".tif" || ext == ".tiff")
        return assign(MediaKind::Image, false);
    if (ext == ".mp4" || ext == ".mov" || ext == ".m4v")
        return assign(MediaKind::Video, true);
    if (ext == ".mkv" || ext == ".webm" || ext == ".avi")
        return assign(MediaKind::Video, false);
    return false;
}

// 디렉터리 이름 하나가 기본 제외 대상인가(§4.3.1). ASCII 대소문자 무시 —
// Windows($RECYCLE.BIN), 리눅스(node_modules) 표기가 섞여도 같은 규칙.
// "Program Files*"는 접두 일치로 Program Files / Program Files (x86) /
// Program Files (Arm)을 한꺼번에 덮는다.
inline bool IsIgnoredDirName(const std::string& name) {
    static const char* const kExact[] = {
        "Windows",
        "ProgramData",
        "AppData",
        "$Recycle.Bin",
        "System Volume Information",
        "node_modules",
        ".git",
        ".svn",
        "__pycache__",
        ".cache",
        ".gradle",
        ".cxx",
        "build",
        "out",
    };
    for (const char* lit : kExact) {
        if (detail::EqualsCaseless(name, lit)) return true;
    }
    return detail::StartsWithCaseless(name, "Program Files");
}

// 정규화된 경로(구분자 '/' 또는 '\')의 어느 성분이라도 제외 이름이면 true.
// 스캐너는 이 술어로 하위 트리를 통째로 건너뛴다 — 성분 단위 판정이라
// "C:/Users/build/..."도 걸리고 "C:/Users/me/Pictures/..."는 통과한다.
inline bool IsIgnoredPath(const std::string& normalizedPath) {
    std::size_t start = 0;
    while (start <= normalizedPath.size()) {
        std::size_t end = normalizedPath.find_first_of("/\\", start);
        if (end == std::string::npos) end = normalizedPath.size();
        if (end > start) {
            const std::string component = normalizedPath.substr(start, end - start);
            if (IsIgnoredDirName(component)) return true;
        }
        if (end == normalizedPath.size()) break;
        start = end + 1;
    }
    return false;
}

// captured_at 우선순위: EXIF → 컨테이너(MP4) → 파일 생성시각 → mtime.
// 0/음수는 "미상"으로 보고 다음 후보로 넘어간다. 전부 미상이면 mtime을 그대로
// 돌려주고 src=Mtime — mtime이 0/음수여도 그대로 반환한다(호출부가 1970 표시
// 대신 "날짜 없음"을 고르는 것은 표시 계약의 몫이고, 여기서 임의 보정하면
// 정렬이 흔들린다).
inline std::int64_t ChooseCapturedAt(std::int64_t exif, std::int64_t container,
                                     std::int64_t birth, std::int64_t mtime,
                                     CapturedSrc* src) {
    if (exif > 0) {
        if (src != nullptr) *src = CapturedSrc::Exif;
        return exif;
    }
    if (container > 0) {
        if (src != nullptr) *src = CapturedSrc::Container;
        return container;
    }
    if (birth > 0) {
        if (src != nullptr) *src = CapturedSrc::Birth;
        return birth;
    }
    if (src != nullptr) *src = CapturedSrc::Mtime;
    return mtime;
}

// 디스크 썸네일 캐시 키(§4.6): id + 클래스(cell/view) + 스탬프를 '|' 구분
// 원문으로 묶어 FNV-1a 64 → 16자리 소문자 hex. 클래스가 다르면 같은 항목·
// 같은 스탬프라도 다른 키가 된다 — cell(120x90 격자)과 view(장변 2560)
// 렌디션이 서로를 덮어쓰지 않게 하는 계약.
inline std::string ThumbCacheKey(std::uint64_t id, const char* cls,
                                 std::uint64_t stamp) {
    const std::string seed = std::to_string(id) + "|" + (cls ? cls : "") + "|" +
                             std::to_string(stamp);
    std::uint64_t h = 14695981039346656037ULL;  // FNV-1a 64 offset basis
    for (unsigned char c : seed) {
        h ^= c;
        h *= 1099511628211ULL;  // FNV-1a 64 prime
    }
    return detail::Hex64(h);
}

// 휴지통 만료 시각 = now + 30일. v1은 이 시각에 자동 삭제하지 않는다 — 표시
// 규칙(§12 결정 6)과 [비우기] 동작의 근거로만 쓴다.
inline std::int64_t TrashExpiresAt(std::int64_t now) {
    return now + 30LL * 24 * 3600;
}

}  // namespace jk::media

#endif  // JKMEDIAMODEL_H
