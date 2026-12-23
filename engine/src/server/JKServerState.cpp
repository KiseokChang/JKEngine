// [P1 — docs/108 1단계] 서버 상태 경로·지문 헬퍼 — JKWindowServer.cpp에서
// 원문 이동(동작 무변). 호출측은 별칭(같은 이름 static 래퍼)으로 승계.
#include <server/JKServerState.h>

#include <fs/JKFs.h>
#include <agent/JKAgentJson.h>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <set>
#include <string>
#include <vector>

namespace jk {
namespace server {
namespace state {

namespace {
// 절대 경로 판정 — throwing fs::path 생성 없이(문자열 계약 유지) 드라이브
// 문자('C:')와 posix 루트/UNC('\\')를 인정한다. 빈/상대 경로 = false.
bool IsAbsolutePath(const std::string& p) {
    if (p.empty()) return false;
    if (p[0] == '/' || p[0] == '\\') return true;
    return p.size() >= 2 && p[1] == ':' &&
           ((p[0] >= 'A' && p[0] <= 'Z') || (p[0] >= 'a' && p[0] <= 'z'));
}
}  // namespace

std::string ExeDirNoSlash() {
#if defined(__ANDROID__)
    // T8 Step 1 — APK의 state seam 수형: exe-dir = nativeLibraryDir(읽기전용
    // 원존) → CWD(app-private files — jksrv_main 부트 원문) 상대. 소비자 =
    // settings.json·permissions·trust 등 전 state 파일 — 1자 수형.
    return std::string(".");
#endif
    // 결함 원문: find_last_of("\/")은 C++에서 '/' 한 글자(unknown escape)라
    // Windows 백슬래시 경로를 자르지 못했다 → exeDir="" → state="/state"
    // (I:\state\media_index.json, state/screenshots 누락). 두 구분자 모두
    // 찾고, 절대 경로가 아니면 CWD로 폴백한다.
    const std::string exe = jk::fs::GetExecutablePath();
    if (!exe.empty()) {
        const size_t cut = exe.find_last_of("/\\");
        if (cut != std::string::npos && cut > 0) {
            const std::string dir = exe.substr(0, cut);
            if (IsAbsolutePath(dir)) return dir;
        }
    }
    std::error_code cwdEc;
    const std::filesystem::path cwd = std::filesystem::current_path(cwdEc);
    const std::string fallback = cwdEc ? std::string(".") : cwd.string();
    std::fprintf(stderr,
                 "state: executable path unusable ('%s') — using cwd '%s'\n",
                 exe.c_str(), fallback.c_str());
    return fallback;
}

std::string StateDir() {
    std::string dir = ExeDirNoSlash();
    dir += "/state";
    std::error_code dirEc;
    std::filesystem::create_directory(std::filesystem::path(dir), dirEc);
    return dir;
}

std::string SettingsKvPath() {
    const std::string dir = ExeDirNoSlash();
    return dir + "/state/settings.json";
}

std::string NotesPath() {
    const std::string dir = ExeDirNoSlash();
    return dir + "/state/notes.json";
}

int MigrateLegacyStateDir(const std::string& newDir) {
    if (newDir.empty()) return 0;
    namespace fsys = std::filesystem;
    std::error_code ec;
    const fsys::path dstDir(newDir);
    fsys::create_directories(dstDir, ec);  // StateDir이 이미 만들지만 멱등

    // 후보: (a) cwd 드라이브 루트의 /state — 버그 당시 실제 쓰기 위치,
    //       (b) 새 state 디렉터리의 드라이브 루트 /state — cwd가 다른
    //           드라이브일 때의 안전망.
    std::vector<fsys::path> candidates;
    std::error_code cwdEc;
    const fsys::path cwd = fsys::current_path(cwdEc);
    if (!cwdEc && !cwd.root_path().empty())
        candidates.push_back(cwd.root_path() / "state");
    const fsys::path root = dstDir.root_path();
    if (!root.empty()) candidates.push_back(root / "state");

    static const char* const kFiles[] = {"settings.json", "permissions.json",
                                         "trust.json", "notes.json",
                                         "theme.json"};
    const std::string dstCanon = dstDir.generic_string();
    std::set<std::string> visited;
    int copied = 0;
    for (const fsys::path& legacy : candidates) {
        const std::string canon = legacy.generic_string();
        if (canon == dstCanon) continue;  // 같은 디렉터리 = 자기 복사 금지
        if (!visited.insert(canon).second) continue;
        std::error_code dirEc;
        if (!fsys::is_directory(legacy, dirEc) || dirEc) continue;
        for (const char* name : kFiles) {
            const fsys::path src = legacy / name;
            const fsys::path dst = dstDir / name;
            std::error_code srcEc;
            if (!fsys::is_regular_file(src, srcEc) || srcEc) continue;
            std::error_code dstEc;
            if (fsys::exists(dst, dstEc) && !dstEc) continue;  // 덮어쓰기 금지
            std::error_code copyEc;
            fsys::copy_file(src, dst, fsys::copy_options::skip_existing,
                            copyEc);
            if (copyEc) continue;  // 실패 내성 — 다음 파일/부팅으로
            ++copied;
        }
    }
    if (copied > 0)
        std::fprintf(stderr,
                     "state: migrated %d legacy /state file(s) into '%s'\n",
                     copied, newDir.c_str());
    return copied;
}

bool ValidFingerprint(const std::string& fp) {
    if (fp.size() != 7 + 64 || fp.compare(0, 7, "sha256:") != 0) return false;
    for (size_t i = 7; i < fp.size(); ++i) {
        const char c = fp[i];
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
    }
    return true;
}

// [2026-12-24] DeX 자유창 설정 리더 — env 우선(기존 계약), 없으면
// settings.json. spec 키 jk.window_dex_freeform(점 표기) + 중첩 jk 객체 둘 다 수용.
bool DexFreeformPreferred() {
    if (const char* env = std::getenv("JK_WINDOW_DEX_FREEFORM")) {
        if (env[0]) return env[0] == '1';
    }
    std::FILE* f = std::fopen(SettingsKvPath().c_str(), "rb");
    if (!f) return false;
    std::string text;
    char chunk[2048];
    size_t n = 0;
    while ((n = std::fread(chunk, 1, sizeof(chunk), f)) > 0)
        text.append(chunk, n);
    std::fclose(f);
    jk::agent::AgentJson json(text);
    if (!json.ok()) return false;
    std::string raw;
    if (!json.GetRaw("jk.window_dex_freeform", raw) &&
        !json.GetObjRaw("jk", "window_dex_freeform", raw))
        return false;
    size_t lo = 0, hi = raw.size();
    while (lo < hi && (raw[lo] == ' ' || raw[lo] == '\t' || raw[lo] == '\n' || raw[lo] == '\r')) ++lo;
    while (hi > lo && (raw[hi - 1] == ' ' || raw[hi - 1] == '\t' || raw[hi - 1] == '\n' || raw[hi - 1] == '\r')) --hi;
    raw = raw.substr(lo, hi - lo);
    return raw == "true" || raw == "1" || raw == "\"true\"" || raw == "\"1\"";
}

}  // namespace state
}  // namespace server
}  // namespace jk
