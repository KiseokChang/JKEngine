// #126 jkdesktop-apk — SDL_main 심.
// SDLActivity가 libjkdesk.so에서 dlsym("SDL_main")한 뒤 SDL_Android_Init을
// 마친 스레드에서 부른다. 우리는 엔진의 plain main()을 그대로 호출한다 —
// SDL_AndroidInit 이후이므로 SDL_AndroidGetInternalStoragePath()가 유효하고,
// 이 시점이 env(TMPDIR)를 심을 수 있는 최후의 해자(server spawn이 자식에게
// environ을 그대로 물려준다 — fork+exec 계약).
#include <SDL.h>
#ifdef main
#undef main
#endif

#include <android/log.h>
#include <dlfcn.h>
#include <sys/stat.h>
#include <unistd.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <system_error>
extern "C" int JKVoiceAutoturnStart();
#include <string>

// fdsan 합법 수신부(SDL2의 stdio unique_fd 점유 정리 — 01:36 사형 원존).
// fdsan API는 29 도입(빌드 타깃 28 = 헤더 게이트 미노출 원문) → dlsym으로
// 런타임 해석(Android 15 실기 = 29+ 존재).
static void TakeoverStdio() {
    auto getTag = reinterpret_cast<uint64_t (*)(int)>(
        ::dlsym(RTLD_DEFAULT, "android_fdsan_get_owner_tag"));
    auto exchange = reinterpret_cast<void (*)(int, uint64_t, uint64_t)>(
        ::dlsym(RTLD_DEFAULT, "android_fdsan_exchange_owner_tag"));
    if (!getTag || !exchange) return;
    for (int fd : {1, 2}) {
        const uint64_t oldTag = getTag(fd);
        if (oldTag != 0) exchange(fd, oldTag, 0);
    }
}

extern "C" int main(int argc, char* argv[]);
extern "C" int JKAndroidVoiceBegin();  // jkvoice_bridge.cpp — 구두 개시(정리 leg)

// [2026-12-18 docs/127 §7] 릴리스 서명 전환용 외부 백업 복원.
// 서명이 다른 release APK를 덮어 설치할 수 없고, 완전 삭제는 state(chat.json
// API 키·이력·벡터·설정)와 models(865MB)를 지운다. 전환 절차가 준비한
// /sdcard/Download/jkdesktop-backup/{state,theme.json,models} + restore.flag를
// **새 설치(내부 state 부재)에서 1회만** 복원하고 flag를 소비(restore.done)한다.
// flag가 없으면 아무것도 하지 않는다(사용자가 데이터를 지운 뒤 옛 백업이
// 조용히 되살아나는 사고 방지). MANAGE_EXTERNAL_STORAGE 허용 또는
// JK_RESTORE_DIR env로 백업 경로 지정.
static void RestoreBackupIfNeeded(const std::string& internal) {
    namespace fs = std::filesystem;
    std::error_code ec;
    const char* envDir = ::getenv("JK_RESTORE_DIR");
    const std::string backup = (envDir && *envDir)
        ? std::string(envDir)
        : std::string("/storage/emulated/0/Download/jkdesktop-backup");
    const fs::path bRoot(backup);
    const fs::path bState = bRoot / "state";
    const fs::path flag = bRoot / "restore.flag";
    if (!fs::exists(flag, ec) || !fs::exists(bState, ec)) {
        return;
    }
    const fs::path stateDir = fs::path(internal) / "state";
    const bool fresh = !fs::exists(stateDir / "chat.json", ec) &&
                       !fs::exists(stateDir / "settings.json", ec);
    if (!fresh) {
        std::fprintf(stderr, "[restore] flag present but state exists — skip\n");
        return;
    }
    std::fprintf(stderr, "[restore] fresh install — restoring from %s\n",
                 backup.c_str());
    int copied = 0;
    fs::create_directories(stateDir, ec);
    for (fs::recursive_directory_iterator it(bState, ec), end;
         !ec && it != end; it.increment(ec)) {
        const fs::path rel = fs::relative(it->path(), bState, ec);
        if (ec) break;
        const fs::path dst = stateDir / rel;
        std::error_code cec;
        if (it->is_directory()) {
            fs::create_directories(dst, cec);
        } else if (it->is_regular_file()) {
            fs::create_directories(dst.parent_path(), cec);
            fs::copy_file(it->path(), dst,
                          fs::copy_options::overwrite_existing, cec);
            if (!cec) ++copied;
        }
    }
    // theme.json
    const fs::path bTheme = bRoot / "theme.json";
    if (fs::exists(bTheme, ec)) {
        fs::copy_file(bTheme, fs::path(internal) / "theme.json",
                      fs::copy_options::overwrite_existing, ec);
    }
    // models — backup에 있을 때만, 내부에 없을 때만(865MB 1회 복사).
    const fs::path bModels = bRoot / "models";
    const fs::path iModels = fs::path(internal) / "models";
    if (fs::exists(bModels, ec)) {
        fs::create_directories(iModels, ec);
        for (const char* nm :
             {"embeddinggemma-2-Q8_0.gguf",
              "mmproj-embeddinggemma-2-Q8_0.gguf"}) {
            const fs::path src = bModels / nm;
            const fs::path dst = iModels / nm;
            std::error_code mec;
            if (!fs::exists(src, mec)) continue;
            if (fs::exists(dst, mec)) continue;
            fs::copy_file(src, dst, fs::copy_options::overwrite_existing, mec);
            std::fprintf(stderr, "[restore] model %s ec=%d\n", nm,
                         (int)mec.value());
        }
    }
    std::fprintf(stderr, "[restore] done files=%d\n", copied);
    // 1회 소비 — flag → restore.done (이후 지워도 옛 백업이 되살아나지 않음).
    const fs::path done = bRoot / "restore.done";
    fs::rename(flag, done, ec);
    if (ec) fs::remove(flag, ec);
}

__attribute__((visibility("default")))
extern "C" int SDL_main(int argc, char* argv[]) {
    __android_log_print(ANDROID_LOG_INFO, "jksrv", "[jkdesk] SDL_main argc=%d argv0=%s",
                        argc, argc > 0 ? argv[0] : "(null)");
    TakeoverStdio();  // 로그 채널 — freopen의 합법 전재(01:36 fdsan 원존)
    if (const char* logBase = SDL_AndroidGetInternalStoragePath()) {
        const std::string logPath = std::string(logBase) + "/srv.err";
        if (!std::freopen(logPath.c_str(), "w", stderr)) {
            __android_log_print(ANDROID_LOG_WARN, "jksrv",
                                "[jkdesk] stderr freopen miss");
        }
        std::setvbuf(stderr, nullptr, _IONBF, 0);
    }

    const char* internal = SDL_AndroidGetInternalStoragePath();

// 정직 원문 수취 — argv·/proc/self/exe·exe-dir 관측(각 SDL_main마다 1행):
        char selfExe[512] = {};
        const ssize_t selfLen = ::readlink("/proc/self/exe", selfExe, sizeof(selfExe) - 1);
        if (selfLen > 0) selfExe[selfLen] = '\0';
        std::fprintf(stderr, "[jkdesk] SDL_main argv0=%s selfExe=%s args=%s%s%s\n",
                     argc > 0 ? argv[0] : "(null)",
                     selfLen > 0 ? selfExe : "(unread)",
                     argc > 1 ? argv[1] : "",
                     argc > 2 ? " " : "",
                     argc > 2 ? argv[2] : "");

        // 엔진 exe-dir 규약의 Android 수형 — r11/r13 실측: SDLActivity는 argv0
        // 에 "app_process"를 준다(lib 경로 아님) → dladdr로 이 진입 심보가
        // 속한 물리(libjkdesk.so) 경로를 얻는다. 동시에 W^X 실측 원문.
        // r13 원문: exec 자식("libjkc.so" PIE)은 bionic 링커 기동까지 성립했으나
        // "libSDL2.so not found" — 앱 프로세스 env에 nativeLibraryDir가 없어
        // 자식 DT_NEEDED 해석 실패 → LD_LIBRARY_PATH에 nativeLibraryDir를
        // 추가해 자식에게 물려준다(exec가 environ을 상속하는 계약).
        if (selfLen <= 0 || std::strncmp(selfExe, "/system/bin/app_process", 23) == 0) {
            Dl_info info{};
            if (::dladdr(reinterpret_cast<void*>(&SDL_main), &info) != 0 &&
                info.dli_fname) {
                const std::string libPath(info.dli_fname);
                const size_t slash = libPath.find_last_of('/');
                const std::string natDir = libPath.substr(0, slash + 1);
                const std::string resolved = natDir + "libjkdesk.so";
                const bool xok = ::access(resolved.c_str(), X_OK) == 0;
                ::setenv("JK_EXE_PATH", resolved.c_str(), 1);
                std::fprintf(stderr,
                    "[jkdesk] exe=%s X_OK=%d (W^X 실측: %s)\n",
                    resolved.c_str(), (int)xok,
                    xok ? "nativeLibraryDir exec 허용"
                        : "exec 거부 — 방향 B 클라 exec leg 불성립 원문");
                std::string ldl;
                const char* cur = ::getenv("LD_LIBRARY_PATH");
                if (cur) ldl = cur;
                if (ldl.find(natDir) == std::string::npos)
                    ldl = natDir + (ldl.empty() ? "" : ":") + ldl;
                ::setenv("LD_LIBRARY_PATH", ldl.c_str(), 1);
                std::fprintf(stderr, "[jkdesk] LD_LIBRARY_PATH=%s\n", ldl.c_str());
            } else
                std::fprintf(stderr, "[jkdesk] FATAL dladdr 실패 — exe-dir 규약 무해 저하\n");
        }
        // 상대 에셋 경로("assets/…")의 CWD 수형 — r11 원문: 서버가
        // assets/backgrounds·icons를 CWD에서 못 찾음(zygote 계승 CWD).
        // MainActivity가 files/assets 트리로 추출해 둔 곳으로 chdir한다.
        if (internal) {
            std::string assetsDir = std::string(internal) + "/assets";
            ::mkdir(assetsDir.c_str(), 0700);
            if (::chdir(internal) == 0) {
                std::fprintf(stderr, "[jkdesk] CWD=%s (relative assets/ 해석점)\n", internal);
                // [2026-12-18] 새 설치(서명 전환) 시 외부 백업 1회 복원.
                RestoreBackupIfNeeded(internal);
            }
            // lf/helix 폰 조달 leg — assets/bin(execl sh 자식이 이 env를 상속).
            // HELIX_RUNTIME = opt/helix 래퍼 규약 이식(원존: hx는 env로 런타임을
            // 찾는다 — grammars 193MB는 무장애 제외, 기본 편집 leg).
            std::string binDir = std::string(internal) + "/assets/bin";
            ::mkdir(binDir.c_str(), 0700);
            std::string hrEnv = std::string(internal) + "/assets/helix-runtime";
            ::setenv("HELIX_RUNTIME", hrEnv.c_str(), 1);
            ::setenv("HOME", internal, 1);  // hx 로그/캐시 — /.cache 무권한 원인 소각
            const char* curPath = ::getenv("PATH");
            std::string seeded = binDir + ":/system/bin:/system/xbin:"
                "/data/data/com.termux/files/usr/bin";
            if (curPath && *curPath)
                seeded = binDir + ":" + std::string(curPath) + ":/system/bin:"
                         "/data/data/com.termux/files/usr/bin";
            ::setenv("PATH", seeded.c_str(), 1);
            std::fprintf(stderr, "[jkdesk] PATH seed=%s HELIX_RUNTIME=%s\n",
                         seeded.c_str(), hrEnv.c_str());
        }
        // 클라 exec 흔적 — 서버 스폰 자식이 이 fd를 물려받아 같은 파일에 남는다.
        if (argc > 1 && std::strcmp(argv[1], "--client") == 0)
            std::fprintf(stderr, "[jkdesk] CLIENT MAIN REACHED app=%s — exec leg OK\n",
                         argc > 2 ? argv[2] : "?");

    // TMPDIR — 엔진 TempDir()/shm 폴백·인스턴스 락·IPC 소켓이 전부 이곳을
    // 기준으로 만들어진다. files/tmp (#126 규약 — app files dir 하위).
    if (!getenv("TMPDIR") && internal) {
        std::string tmp = std::string(internal) + "/tmp";
        ::mkdir(tmp.c_str(), 0700);
        std::string fonts = std::string(internal) + "/fonts";
        ::mkdir(fonts.c_str(), 0700);
        ::setenv("TMPDIR", tmp.c_str(), 1);
        __android_log_print(ANDROID_LOG_INFO, "jksrv", "[jkdesk] TMPDIR=%s JK tmp seeded",
                            tmp.c_str());
    }

    static bool started = false;
    if (started) {
        // SDL_main 재진입(닫았다 다시 열기 — 같은 프로세스): 선행 부트의
        // leaked fd/acceptor가 있으므로(r16 원문 — 무성 return 1 사망)
        // 가드 우회 플래그를 심고 재실행한다.
        ::setenv("JK_SPIKE_NO_GUARD", "1", 1);
        std::fprintf(stderr, "[jkdesk] RE-ENTRY — guard bypass armed\n");
    }
    JKVoiceAutoturnStart();
    // [정리 leg — 2026-11-08 사용자 판정 "정리해야죠"] PhoneControlActivity
    // 내부 컨트롤 판 폐기(jkcontrol 독립 앱이 유일 컨트롤 표면 — 정직 유지
    // 계약). 1판 = 부팅 마이크 자가 개시 — **사용자 원존 폐기("MIC를 누르고
    // 있지 않은데도 마이크 활성화")** — 기본 = push-to-talk(MIC 탭·/voice로만
    // 개시). 상시 leg 재개토하려면JKAndroidVoiceBegin() 부만 복원(한 줄 토글).
    started = true;
    return main(argc, argv);
}