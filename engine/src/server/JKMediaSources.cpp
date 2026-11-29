// jk::server::BuildMediaSources 구현 — 헤더 계약 참조.
//
// settings.json 읽기는 서버의 다른 KV 소비처(LoadSettingsKv, GalleryModel)와
// 같은 fail-safe 계약: 파일 부재/파손 = 사용자 소스 0건. 배열 리더는
// jk::agent::AgentJson의 GetArraySize/GetArrValStr(평면 키 "gallery.dirs").

#include <server/JKMediaSources.h>

#include <agent/JKAgentJson.h>
#include <port/JKCrtShim.h>
#include <text/JKTextConv.h>

#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <system_error>
#include <vector>

#include <json/JKJson.h>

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

bool RewriteGalleryDirsText(std::string* text,
                            const std::vector<std::string>& dirs) {
    if (text == nullptr) return false;
    constexpr const char* kKey = "gallery.dirs";
    std::string array = "[";
    for (std::size_t i = 0; i < dirs.size(); ++i) {
        if (i != 0) array += ',';
        array += jk::json::Quote(dirs[i]);
    }
    array += "]";

    const std::string& src = *text;
    const std::size_t n = src.size();
    const auto isWs = [](char c) {
        return std::isspace(static_cast<unsigned char>(c)) != 0;
    };

    // 1) 최상위 객체 키 "gallery.dirs" 뒤(콜론 다음)를 찾는다. 문자열 리터럴
    //    안의 중괄호/대괄호/콜론은 무시한다.
    std::size_t valuePos = std::string::npos;
    int depth = 0;
    for (std::size_t i = 0; i < n;) {
        const char c = src[i];
        if (c == '"') {
            const std::size_t tokStart = i;
            bool esc = false;
            ++i;
            bool closed = false;
            for (; i < n; ++i) {
                const char d = src[i];
                if (esc) {
                    esc = false;
                } else if (d == '\\') {
                    esc = true;
                } else if (d == '"') {
                    ++i;
                    closed = true;
                    break;
                }
            }
            if (!closed) return false;  // 미종결 문자열 = 파손
            if (depth == 1) {
                std::size_t j = i;
                while (j < n && isWs(src[j])) ++j;
                if (j < n && src[j] == ':') {
                    // 키 원문(이스케이프 없는 평면 키만 매칭 — 충분 조건).
                    const std::string key = src.substr(tokStart + 1,
                                                        (i - 1) - (tokStart + 1));
                    if (key == kKey) {
                        valuePos = j + 1;
                        break;
                    }
                }
            }
            continue;
        }
        if (c == '{') {
            ++depth;
        } else if (c == '}') {
            --depth;
        }
        ++i;
    }

    if (valuePos != std::string::npos) {
        std::size_t v = valuePos;
        while (v < n && isWs(src[v])) ++v;
        if (v >= n || src[v] != '[') return false;  // 값이 배열이 아님 — 거부
        // 문자열 리터럴을 존중해 짝 맞는 ']'를 찾는다(경로 안의 대괄호 무시).
        int brackets = 0;
        bool inStr = false;
        bool esc = false;
        std::size_t end = n;
        for (std::size_t j = v; j < n; ++j) {
            const char c = src[j];
            if (inStr) {
                if (esc) {
                    esc = false;
                } else if (c == '\\') {
                    esc = true;
                } else if (c == '"') {
                    inStr = false;
                }
                continue;
            }
            if (c == '"') {
                inStr = true;
            } else if (c == '[') {
                ++brackets;
            } else if (c == ']') {
                --brackets;
                if (brackets == 0) {
                    end = j + 1;
                    break;
                }
            }
        }
        if (end == n) return false;  // 짝 없는 배열 = 파손
        text->replace(v, end - v, array);
        return true;
    }

    // 2) 키가 없다 — 최상위 객체의 닫는 '}' 앞에 삽입한다(문자열 밖 기준).
    std::size_t close = std::string::npos;
    int depth2 = 0;
    bool inStr = false;
    bool esc = false;
    bool sawOpen = false;
    for (std::size_t i = 0; i < n; ++i) {
        const char c = src[i];
        if (inStr) {
            if (esc) {
                esc = false;
            } else if (c == '\\') {
                esc = true;
            } else if (c == '"') {
                inStr = false;
            }
            continue;
        }
        if (c == '"') {
            inStr = true;
        } else if (c == '{') {
            ++depth2;
            sawOpen = true;
        } else if (c == '}') {
            --depth2;
            if (sawOpen && depth2 == 0) {
                close = i;
                break;
            }
        }
    }
    if (close == std::string::npos) return false;  // 객체가 아님
    std::size_t before = close;
    while (before > 0 && isWs(src[before - 1])) --before;
    const bool emptyObject = before > 0 && src[before - 1] == '{';
    std::string add = emptyObject ? std::string() : ",";
    add += '"';
    add += kKey;
    add += "\":";
    add += array;
    text->insert(close, add);
    return true;
}

std::vector<media::MediaSource> BuildMediaSources(const std::string& stateDir) {
    std::vector<media::MediaSource> out;

    // stateDir는 서버 StateDir() 계약상 네이티브 경로 바이트열(Windows=ACP,
    // posix=UTF-8)이다. 소스 경로는 UTF-8 정본으로 정규화해야 하므로 Windows
    // 에서만 AnsiToUtf8로 승격한다(posix는 항등). 설정 파일 fopen은 네이티브
    // 바이트열 그대로 쓴다 — 기존 state 파일 소비처와 같은 CRT 계약.
    std::string stateUtf8 = jk::text::AnsiToUtf8(stateDir);
#if defined(__ANDROID__)
    // APK의 StateDir()는 "."(app-private files CWD). 클라/서버의 CWD 해석 차이를
    // 없애기 위해 소스 경로는 절대 경로로 고정한다.
    {
        std::error_code absEc;
        const auto absState =
            std::filesystem::absolute(std::filesystem::path(stateUtf8), absEc);
        if (!absEc) stateUtf8 = absState.generic_string();
    }
#endif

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

#if defined(__ANDROID__)
    // Android 기본 미디어 폴더 — MANAGE_EXTERNAL_STORAGE(전체 파일 접근) 전제.
    // 존재하는 폴더만 추가한다. 권한이 없으면 소스가 0건이 되고 앱이 그 상태를
    // "소스 없음/권한 없음"으로 정직하게 표시한다.
    static const char* kAndroidRoots[] = {
        "/sdcard/DCIM", "/sdcard/Pictures", "/sdcard/Movies", "/sdcard/Download",
    };
    for (const char* root : kAndroidRoots) add(root, false, true);
#else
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
#endif

    // 사용자 등록 폴더 — 평면 키 "gallery.dirs". 존재하지 않아도 보존하고
    // status=Offline으로 UI에 정직하게 표시한다.
    // Android는 위에서 stateUtf8을 절대 경로로 고정했으므로 settings도 그
    // 기준을 쓴다(스크린샷 소스와 같은 CWD 해석).
#if defined(__ANDROID__)
    const std::string settingsBase = stateUtf8;
#else
    const std::string settingsBase = stateDir;
#endif
    if (!settingsBase.empty()) {
        const std::string settingsPath =
            JoinGeneric(settingsBase, "settings.json");
        for (const std::string& dir : UserDirsFromSettings(ReadSettingsText(settingsPath)))
            add(dir, true, false);
    }
    return out;
}

}  // namespace jk::server
