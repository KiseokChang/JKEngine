// [P1 — docs/108 1단계] 서버 상태 경로·지문 헬퍼 — JKWindowServer.cpp에서
// 원문 이동(동작 무변). 호출측은 별칭(같은 이름 static 래퍼)으로 승계.
#include <server/JKServerState.h>

#include <fs/JKFs.h>
#include <cstdio>
#include <filesystem>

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

bool ValidFingerprint(const std::string& fp) {
    if (fp.size() != 7 + 64 || fp.compare(0, 7, "sha256:") != 0) return false;
    for (size_t i = 7; i < fp.size(); ++i) {
        const char c = fp[i];
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
    }
    return true;
}

}  // namespace state
}  // namespace server
}  // namespace jk
