// jk::server::BuildMediaSources 구현 — 헤더 계약 참조.
//
// settings.json 읽기는 서버의 다른 KV 소비처(LoadSettingsKv, GalleryModel)와
// 같은 fail-safe 계약: 파일 부재/파손 = 사용자 소스 0건. 배열 리더는
// jk::agent::AgentJson의 GetArraySize/GetArrValStr(평면 키 "gallery.dirs").

#include <server/JKMediaSources.h>

#include <agent/JKAgentJson.h>
#include <port/JKCrtShim.h>
#include <text/JKTextConv.h>

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <system_error>
#include <vector>

namespace jk::server {
namespace {

constexpr std::size_t kMaxSettingsBytes = 1024 * 1024;
constexpr int kMaxUserDirs = 64;

// UTF-8 정본 경로를 generic 표기('/')로 정규화한다. Windows에서는 좁은
// 문자열이 ACP로 해석되므로 UTF-16 경유로 generic_wstring을 얻고 다시
// UTF-8로 돌려준다 — 한글 사용자 폴더가 깨지지 않게.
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

bool IsDirectoryUtf8(const std::string& utf8) {
    namespace fs = std::filesystem;
    std::error_code ec;
#ifdef _WIN32
    const std::wstring wide = jk::text::Utf8ToUtf16(utf8);
    if (wide.empty()) return false;
    return fs::is_directory(fs::path(wide), ec) && !ec;
#else
    return fs::is_directory(fs::path(utf8), ec) && !ec;
#endif
}

std::uint32_t Fnv32(const std::string& s) {
    std::uint32_t h = 2166136261u;  // FNV-1a 32 offset basis
    for (unsigned char c : s) {
        h ^= c;
        h *= 16777619u;             // FNV-1a 32 prime
    }
    return h;
}

std::string JoinGeneric(const std::string& dir, const char* leaf) {
    if (dir.empty()) return std::string(leaf);
    std::string out = dir;
    while (!out.empty() && (out.back() == '/' || out.back() == '\\'))
        out.pop_back();
    out += '/';
    out += leaf;
    return out;
}

// 설정 파일 전체 읽기 — 실패/상한 초과는 빈 문자열(파손과 같은 fail-safe).
std::string ReadSettingsText(const std::string& path) {
    std::FILE* f = nullptr;
    if (jk::crt::FopenS(&f, path.c_str(), "rb") != 0 || f == nullptr)
        return std::string();
    std::string text;
    char chunk[4096];
    std::size_t n = 0;
    while ((n = std::fread(chunk, 1, sizeof(chunk), f)) > 0) {
        text.append(chunk, n);
        if (text.size() >= kMaxSettingsBytes) break;
    }
    const bool ok = std::ferror(f) == 0;
    std::fclose(f);
    return ok ? text : std::string();
}

std::vector<std::string> UserDirsFromSettings(const std::string& text) {
    std::vector<std::string> out;
    if (text.empty()) return out;
    const jk::agent::AgentJson root(text);
    if (!root.ok()) return out;
    int n = 0;
    if (!root.GetArraySize("gallery.dirs", n) || n <= 0) return out;
    if (n > kMaxUserDirs) n = kMaxUserDirs;
    for (int i = 0; i < n; ++i) {
        std::string v;
        if (root.GetArrValStr("gallery.dirs", i, v) && !v.empty())
            out.push_back(std::move(v));
    }
    return out;
}

}  // namespace

std::vector<media::MediaSource> BuildMediaSources(const std::string& stateDir) {
    std::vector<media::MediaSource> out;

    // stateDir는 서버 StateDir() 계약상 네이티브 경로 바이트열(Windows=ACP,
    // posix=UTF-8)이다. 소스 경로는 UTF-8 정본으로 정규화해야 하므로 Windows
    // 에서만 AnsiToUtf8로 승격한다(posix는 항등). 설정 파일 fopen은 네이티브
    // 바이트열 그대로 쓴다 — 기존 state 파일 소비처와 같은 CRT 계약.
    const std::string stateUtf8 = jk::text::AnsiToUtf8(stateDir);

    auto add = [&out](const std::string& raw, bool user, bool requireExisting) {
        const std::string path = NormalizePath(raw);
        if (path.empty()) return;
        if (requireExisting && !IsDirectoryUtf8(path)) return;
        for (const media::MediaSource& s : out) {
            if (s.path == path) return;  // 첫 등장 유지
        }
        media::MediaSource s;
        s.id = Fnv32(path);
        s.path = path;
        s.user = user;
        s.enabled = true;
        s.status = IsDirectoryUtf8(path) ? media::MediaSource::Status::Ok
                                         : media::MediaSource::Status::Offline;
        out.push_back(std::move(s));
    };

    // 촬영 원전 — shot 앱이 쓰는 state/screenshots. 부재면 건너뛴다.
    if (!stateUtf8.empty())
        add(JoinGeneric(stateUtf8, "screenshots"), false, true);

    // 기본 사용자 폴더 — 플랫폼 홈. 존재하는 것만.
    const char* home = std::getenv(
#ifdef _WIN32
        "USERPROFILE"
#else
        "HOME"
#endif
    );
    if (home != nullptr && home[0] != '\0') {
        const std::string homeUtf8 = jk::text::AnsiToUtf8(home);
        add(JoinGeneric(homeUtf8, "Pictures"), false, true);
        add(JoinGeneric(homeUtf8, "Videos"), false, true);
        add(JoinGeneric(homeUtf8, "Downloads"), false, true);
    }

    // 사용자 등록 폴더 — 평면 키 "gallery.dirs". 존재하지 않아도 보존하고
    // status=Offline으로 UI에 정직하게 표시한다.
    if (!stateDir.empty()) {
        const std::string settingsPath = JoinGeneric(stateDir, "settings.json");
        for (const std::string& dir : UserDirsFromSettings(ReadSettingsText(settingsPath)))
            add(dir, true, false);
    }
    return out;
}

}  // namespace jk::server
