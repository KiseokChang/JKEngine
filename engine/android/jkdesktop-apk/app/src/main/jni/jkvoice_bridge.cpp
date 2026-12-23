// #126 jkdesktop-apk — 음성 브리지 C 수신부 (스펙 §5 — STT 단일 축).
// ① JNI_OnLoad: SDLActivity의 loadLibrary 스레드(앱 클래스로더 보유)에서
//    JkVoice 클래스를 전역 참조로 캐시 — 네이티브 스레드 FindClass는 시스템
//    로더만 봐서 "JkVoice class missing"(02:2x 원문 — FatalError = 재기동
//    주기 원진) 함정 수형. ② Java 결과 → 큐 → 자동 턴(POST /talk 8091).
// ③ /voice(jkweb 경유) → begin(ctx) — SDL_AndroidGetActivity() = Context.
#include <algorithm>
#include <android/log.h>
#include <arpa/inet.h>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <jni.h>
#include <mutex>
#include <netinet/in.h>
#include <string>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>
#include <vector>

#include <SDL_system.h>  // SDL_AndroidGetJNIEnv / SDL_AndroidGetActivity
#include <SDL.h>
#ifdef main
#undef main
#endif

#include <agent/JKLlmTurnHttp.h>  // T7 — cloud transport 주입(SetHttpsPostTransport)

static JavaVM* g_vm = nullptr;
static jclass g_voiceClass = nullptr;
static jclass g_ttsClass = nullptr;
static jclass g_httpClass = nullptr;
// [P0 — docs/106 §4] BrowserActivity 클래스 캐시(JNI_OnLoad — Java 스레드
// 진입점이라 FindClass 성립): 훅 3종의 호출마다 getClassLoader
// .loadClass 30줄 반복 소각 — 실패 시 기존 로더 댄스 폴백.
static jclass g_browserClass = nullptr;
// [P2 2026-12-07] 객체 태그 검출기 클래스 캐시(JNI_OnLoad — Java 스레드
// 진입점이라 FindClass 성립). 태그 워커(std::thread)에서 호출한다.
static jclass g_tagClass = nullptr;
// [2026-12-16 docs/128] 전원 상태(JkPower.state()) — 야간 벡터 배치 게이트.
static jclass g_powerClass = nullptr;

// 전방 선언(정의는 g_voiceMtx 뒤 — JNI_OnLoad의 주입이 앞서 쓴다).
static jk::agent::LlmHttpPostResult JkHttpsTransportCall(
    const std::string& url, const std::string& bodyJson,
    const std::string& bearer, int timeoutMs);

extern "C" jint JNI_OnLoad(JavaVM* vm, void*) {
    g_vm = vm;
    JNIEnv* env = nullptr;
    if (vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6) != JNI_OK) {
        return JNI_ERR;
    }
    jclass ttsLocal = env->FindClass("chang/jkdesktop/JkTts");
    if (ttsLocal) {
        g_ttsClass = static_cast<jclass>(env->NewGlobalRef(ttsLocal));
        env->DeleteLocalRef(ttsLocal);
    }
    if (!g_voiceClass) {
        jclass local = env->FindClass("chang/jkdesktop/JkVoice");
        if (local) {
            g_voiceClass = static_cast<jclass>(env->NewGlobalRef(local));
            env->DeleteLocalRef(local);
            __android_log_print(ANDROID_LOG_INFO, "jksrv",
                                "[jkdesk] JkVoice class cached");
        } else {
            env->ExceptionClear();
            __android_log_print(ANDROID_LOG_WARN, "jksrv",
                                "[jkdesk] JkVoice class not found at load");
        }
    }
    if (!g_tagClass) {
        // P2 객체 태그 — JkTagDetector.detectTags(path). 실패 = 태그 없음
        // (정직 — DetectImageTags가 false로 남고 다음 스캔에서 재시도).
        jclass local = env->FindClass("chang/jkdesktop/JkTagDetector");
        if (local) {
            g_tagClass = static_cast<jclass>(env->NewGlobalRef(local));
            env->DeleteLocalRef(local);
        } else {
            env->ExceptionClear();
            __android_log_print(ANDROID_LOG_WARN, "jksrv",
                                "[jkdesk] JkTagDetector class not found at load");
        }
    }
    if (!g_powerClass) {
        jclass local = env->FindClass("chang/jkdesktop/JkPower");
        if (local) {
            g_powerClass = static_cast<jclass>(env->NewGlobalRef(local));
            env->DeleteLocalRef(local);
        } else {
            env->ExceptionClear();
            __android_log_print(ANDROID_LOG_WARN, "jksrv",
                                "[jkdesk] JkPower class not found at load");
        }
    }
    if (!g_httpClass) {
        // T7 — cloud TLS leg의 클래스 캐시(JkVoice 원존 계약과 동형 — 네이티브
        // 스레드 FindClass는 시스템 로더만 봐서 실패하는 함정의 승계 방어).
        jclass local = env->FindClass("chang/jkdesktop/JkHttp");
        if (local) {
            g_httpClass = static_cast<jclass>(env->NewGlobalRef(local));
            env->DeleteLocalRef(local);
        } else {
            env->ExceptionClear();
            __android_log_print(ANDROID_LOG_WARN, "jksrv",
                                "[jkdesk] JkHttp class not found at load");
        }
        // BrowserActivity 캐시(최적화 — 실패는 무해 폴백).
        if (!g_browserClass) {
            jclass lb = env->FindClass("chang/jkdesktop/BrowserActivity");
            if (lb) {
                g_browserClass = static_cast<jclass>(env->NewGlobalRef(lb));
                env->DeleteLocalRef(lb);
            } else {
                env->ExceptionClear();
            }
        }
        // transport 주입 — 라이브러리 적재 때 1회(결정론). 주입 후 모든
        // llm_mode=cloud 턴이 이 브리지로 간다(주입 부재 = 정직 실패 계약이
        // 백업으로 남는다 — 데스크톱/클란 빌드 = 주입 0이라 정직 거부 원존).
        jk::agent::SetHttpsPostTransport(&JkHttpsTransportCall);
        __android_log_print(ANDROID_LOG_INFO, "jksrv",
                            "[jkdesk] https transport wired=%d", g_httpClass ? 1 : 0);
    }
    return JNI_VERSION_1_6;
}

static std::mutex g_voiceMtx;
static std::vector<std::string> g_voiceQueue;

// --- T7 cloud TLS leg: 네이티브 → Java HttpsURLConnection ------------------
// 폰의 cloud 턴이 지나는 유일 수형. 호출 스레드 = LLM 턴 워커(std::thread —
// SDL 메인 스레드의 env가 아니므로 Attach/Detach 필수 — GetEnv가 JNI_EDEDET
// ACHED를 주는 실측 원존 계약의 일반화). JkVoice env 원존(SDL_AndroidGetJNIEnv
// 는 SDL 시작 스레드 한정)과 다른 점 = 워커 스레드라 Attach+Detach 사거리가
// 턴당 왕복한다.
static JNIEnv* AttachTurnEnv() {
    if (!g_vm) return nullptr;
    JNIEnv* env = nullptr;
    const jint got = g_vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6);
    if (got == JNI_OK) return env;
    if (got != JNI_EDETACHED) return nullptr;
    if (g_vm->AttachCurrentThread(&env, nullptr) != JNI_OK) return nullptr;
    return env;
}

static void DetachTurnEnv() {
    if (g_vm) g_vm->DetachCurrentThread();
}

// --- P2 객체 태그: 네이티브 태그 워커 → Java MediaPipe 검출기 --------------
// 반환 1 = 검출기 실행 성공(out은 빈 문자열일 수 있음 = COCO 태그 없음),
// 0 = 실패(클래스/스레드/예외) — 호출자는 태그 미기록으로 재시도한다.
extern "C" int JkDetectTags(const char* path, char* out, int cap) {
    if (!g_vm || !g_tagClass || !path || !out || cap <= 0) return 0;
    JNIEnv* env = nullptr;
    bool attached = false;
    const jint got = g_vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6);
    if (got == JNI_EDETACHED) {
        if (g_vm->AttachCurrentThread(&env, nullptr) != JNI_OK) return 0;
        attached = true;
    } else if (got != JNI_OK) {
        return 0;
    }
    int result = 0;
    jmethodID mid = env->GetStaticMethodID(
        g_tagClass, "detectTags",
        "(Ljava/lang/String;)Ljava/lang/String;");
    if (mid) {
        jstring jPath = env->NewStringUTF(path);
        if (jPath != nullptr) {
            jstring jTags = static_cast<jstring>(
                env->CallStaticObjectMethod(g_tagClass, mid, jPath));
            if (env->ExceptionCheck()) {
                env->ExceptionClear();
            } else if (jTags != nullptr) {
                const char* utf = env->GetStringUTFChars(jTags, nullptr);
                if (utf != nullptr) {
                    const int len = static_cast<int>(std::strlen(utf));
                    const int copy = (len < cap - 1) ? len : cap - 1;
                    std::memcpy(out, utf, static_cast<std::size_t>(copy));
                    out[copy] = '\0';
                    env->ReleaseStringUTFChars(jTags, utf);
                    result = 1;  // 감지 성공(빈 문자열 = 태그 없음)
                }
                env->DeleteLocalRef(jTags);
            }
            env->DeleteLocalRef(jPath);
        }
    } else {
        env->ExceptionClear();
    }
    if (attached) g_vm->DetachCurrentThread();
    return result;
}

// [2026-12-16 docs/128] 전원 상태 — JkPower.state() ("1,87") 파스.
extern "C" int JkPowerState(int* charging, int* pct) {
    if (!g_vm || !g_powerClass || !charging || !pct) return 0;
    JNIEnv* env = nullptr;
    bool attached = false;
    const jint got = g_vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6);
    if (got == JNI_EDETACHED) {
        if (g_vm->AttachCurrentThread(&env, nullptr) != JNI_OK) return 0;
        attached = true;
    } else if (got != JNI_OK) {
        return 0;
    }
    int result = 0;
    jmethodID mid =
        env->GetStaticMethodID(g_powerClass, "state", "()Ljava/lang/String;");
    if (mid) {
        jstring js = static_cast<jstring>(
            env->CallStaticObjectMethod(g_powerClass, mid));
        if (env->ExceptionCheck()) {
            env->ExceptionClear();
        } else if (js != nullptr) {
            const char* utf = env->GetStringUTFChars(js, nullptr);
            if (utf != nullptr) {
                int c = 0, p = 0;
                if (std::sscanf(utf, "%d,%d", &c, &p) == 2) {
                    *charging = (c != 0) ? 1 : 0;
                    *pct = p < 0 ? 0 : (p > 100 ? 100 : p);
                    result = 1;
                }
                env->ReleaseStringUTFChars(js, utf);
            }
            env->DeleteLocalRef(js);
        }
    } else {
        env->ExceptionClear();
    }
    if (attached) g_vm->DetachCurrentThread();
    return result;
}

// SetHttpsPostTransport에 심는 C 진입(torch 계약: jk::agent::HttpsPostFn).
// 실패(null 응답) = ok=false의 정직 전달 — 소비자 stub 폴백 계약과 동형.
static jk::agent::LlmHttpPostResult JkHttpsTransportCall(
    const std::string& url, const std::string& bodyJson,
    const std::string& bearer, int timeoutMs) {
    jk::agent::LlmHttpPostResult out;
    JNIEnv* env = AttachTurnEnv();
    if (!env || !g_httpClass) {
        out.status = "cloud: env/class missing";
        DetachTurnEnv();
        return out;
    }
    jmethodID mid =
        env->GetStaticMethodID(g_httpClass, "httpPost",
                               "(Ljava/lang/String;Ljava/lang/String;"
                               "Ljava/lang/String;I)Ljava/lang/String;");
    if (!mid) {
        env->ExceptionClear();
        out.status = "cloud: method missing";
        DetachTurnEnv();
        return out;
    }
    jstring jUrl = env->NewStringUTF(url.c_str());
    jstring jBody = env->NewStringUTF(bodyJson.c_str());
    jstring jBearer =
        env->NewStringUTF(bearer.empty() ? "" : bearer.c_str());
    jobject res = env->CallStaticObjectMethod(g_httpClass, mid, jUrl, jBody,
                                              jBearer,
                                              static_cast<jint>(timeoutMs));
    env->ExceptionClear();
    env->DeleteLocalRef(jUrl);
    env->DeleteLocalRef(jBody);
    env->DeleteLocalRef(jBearer);
    if (res) {
        const char* utf = env->GetStringUTFChars(
            static_cast<jstring>(res), nullptr);
        if (utf) {
            out.body = utf;
            env->ReleaseStringUTFChars(static_cast<jstring>(res), utf);
        }
        env->DeleteLocalRef(res);
        out.status = "200";
        out.ok = !out.body.empty();
    } else {
        out.status = "cloud: java http null (non-200/exception)";
    }
    DetachTurnEnv();
    return out;
}

static void VoiceEnqueue(const std::string& text) {
    std::lock_guard<std::mutex> lk(g_voiceMtx);
    g_voiceQueue.push_back(text);
}

// --- Java → C 콜백 (JkVoice의 native 명명 계약) -----------------------------
extern "C" JNIEXPORT void JNICALL
Java_chang_jkdesktop_JkVoice_nVoiceResult(JNIEnv* env, jclass, jstring text) {
    if (!text) return;
    const char* utf = env->GetStringUTFChars(text, nullptr);
    if (utf) {
        VoiceEnqueue(std::string(utf));
        env->ReleaseStringUTFChars(text, utf);
    }
    __android_log_print(ANDROID_LOG_INFO, "jksrv", "[jkdesk] voice result queued");
}

extern "C" JNIEXPORT void JNICALL
Java_chang_jkdesktop_JkVoice_nVoiceError(JNIEnv* env, jclass, jstring err) {
    std::string msg = "(null)";
    if (err) {
        const char* utf = env->GetStringUTFChars(err, nullptr);
        if (utf) {
            msg = utf;
            env->ReleaseStringUTFChars(err, utf);
        }
    }
    __android_log_print(ANDROID_LOG_WARN, "jksrv", "[jkdesk] voice error: %s",
                        msg.c_str());
}

// --- C → Java 개시 요청 (HTTP /voice 경유) ----------------------------------
extern "C" int JkTtsStopAll(void);  // jkweb /voice — 안내 즉시 정지 leg
extern "C" int JkTtsStopAll(void) {
    JNIEnv* env = static_cast<JNIEnv*>(SDL_AndroidGetJNIEnv());
    if (!env || !g_ttsClass) return 0;
    jmethodID mid = env->GetStaticMethodID(
        g_ttsClass, "stopAll", "()V");
    if (!mid) { env->ExceptionClear(); return 0; }
    env->CallStaticVoidMethod(g_ttsClass, mid);
    env->ExceptionClear();
    std::fprintf(stderr, "[jkdesk] tts stopAll delivered\n");
    return 1;
}

extern "C" int JKAndroidVoiceBegin() {
    JNIEnv* env = static_cast<JNIEnv*>(SDL_AndroidGetJNIEnv());
    if (!env || !g_voiceClass) {
        std::fprintf(stderr, "[jkdesk] voice begin: env/class 없음\n");
        return 0;
    }
    jobject activity = static_cast<jobject>(SDL_AndroidGetActivity());
    if (!activity) {
        std::fprintf(stderr, "[jkdesk] voice begin: activity 없음\n");
        return 0;
    }
    jmethodID mid = env->GetStaticMethodID(
        g_voiceClass, "begin", "(Landroid/content/Context;)Z");
    if (!mid) {
        env->ExceptionClear();
        std::fprintf(stderr, "[jkdesk] voice begin: begin(Context) 미검출\n");
        env->DeleteLocalRef(activity);
        return 0;
    }
    jboolean ok = env->CallStaticBooleanMethod(g_voiceClass, mid, activity);
    env->ExceptionClear();
    env->DeleteLocalRef(activity);
    std::fprintf(stderr, "[jkdesk] voice begin ok=%d\n", (int)ok);
    return ok ? 1 : 0;
}

// --- 자동 턴 스레드: 큐 drain → POST /talk --------------------------------
static std::string HttpPostTalk(const std::string& body) {
    int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return "";
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(8091);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (::connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
        ::close(fd);
        return "";
    }
    std::string req =
        "POST /talk HTTP/1.0\r\nHost: localhost:8091\r\n"
        // [2026-11-22] 발화 leg 표식 — 웹/타이핑 표면은 AppTool을 안내문으로만
        // 처리하고, 이 헤더가 있을 때만 실제 app_tool 질의를 보낸다.
        "X-JK-Voice: 1\r\n"
        "Content-Type: application/json\r\nContent-Length: " +
        std::to_string(body.size()) + "\r\n\r\n" + body;
    if (::send(fd, req.data(), req.size(), 0) < 0) {
        ::close(fd);
        return "";
    }
    // [2026-12-24] 응답 전체 수취(4096 루프) — 512 1회 recv는 긴 안내/오류
    // JSON을 잘라 TTS reply 파서가 조용히 실패했다.
    std::string resp;
    char buf[4096];
    for (;;) {
        const ssize_t n = ::recv(fd, buf, sizeof(buf), 0);
        if (n <= 0) break;
        resp.append(buf, static_cast<size_t>(n));
        if (resp.size() > 65536) break;
    }
    ::close(fd);
    return resp;
}

// --- T1.5: 앱 자체 브라우저 개봉(jkweb AmpkOpen 소비 leg) -----------------
#include <agent/JKLlmTurnHttp.h>

// [앱 클래스 획득 수형 — 2026-11-07 실측 1판 정산] SDL_AndroidGetActivity =
// MainActivity 인스턴스 → GetObjectClass = MainActivity 클래스 → 거기엔
// BrowserActivity 정적 메서드가 없다(mid-null 원문). HTTP 스레드 Attach
// 계층에서 FindClass(앱 클래스)는 시스템 로더로 파산(switch 원문 앞 무기명
// 조기 귀환 원존). 수형 = MainActivity.getClassLoader().loadClass(확정 문자)
// — 로더 우회 정식 leg. java/lang/ClassLoader 자체는 시스템 클래스라
// FindClass 성립(로더 무관).
static jclass FetchAppClass(JNIEnv* env, jobject activity,
                            const char* dotName, const char* logTag) {
    if (g_browserClass && std::strcmp(dotName,
                                      "chang.jkdesktop.BrowserActivity") == 0) {
        return g_browserClass;   // 캐시 히트 — 로더 댄스 생략
    }
    jclass clz = env->GetObjectClass(activity);
    if (!clz) { env->ExceptionClear(); return nullptr; }
    jclass loaderClz = env->FindClass("java/lang/ClassLoader");
    if (!loaderClz) {
        env->ExceptionClear(); env->DeleteLocalRef(clz);
        std::fprintf(stderr, "%s loaderClz-null\n", logTag);
        return nullptr;
    }
    jmethodID gcl = env->GetMethodID(
        clz, "getClassLoader", "()Ljava/lang/ClassLoader;");
    jobject loader = gcl ? env->CallObjectMethod(activity, gcl) : nullptr;
    env->ExceptionClear();
    if (!loader) {
        env->DeleteLocalRef(loaderClz); env->DeleteLocalRef(clz);
        std::fprintf(stderr, "%s loader-null\n", logTag);
        return nullptr;
    }
    jmethodID ldc = env->GetMethodID(
        loaderClz, "loadClass", "(Ljava/lang/String;)Ljava/lang/Class;");
    jclass cls = nullptr;
    if (ldc) {
        jstring jn = env->NewStringUTF(dotName);
        cls = (jclass)env->CallObjectMethod(loader, ldc, jn);
        env->ExceptionClear();
        env->DeleteLocalRef(jn);
    }
    env->DeleteLocalRef(loaderClz);
    env->DeleteLocalRef(clz);
    env->DeleteLocalRef(loader);
    if (!cls) std::fprintf(stderr, "%s class-null\n", logTag);
    return cls;
}

extern "C" int JkStartBrowserActivity(const char* url);
extern "C" int JkStartBrowserActivity(const char* url) {
    if (!url) url = "";   // 빈 = 마지막 주소 그대로(BrowserActivity 기본 페이지)
    JNIEnv* env = static_cast<JNIEnv*>(SDL_AndroidGetJNIEnv());
    jobject activity = static_cast<jobject>(SDL_AndroidGetActivity());
    if (!env || !activity) {
        std::fprintf(stderr, "[browser] open early-return env=%p activity=%p\n",
                     (void*)env, (void*)activity);
        return 0;
    }
    // [수형 — 2026-11-07 실측 원존: switch hook=1 이후 mid-null 2판 —
    // getActivity=MainActivity → GetObjectClass에 openWithUrl 없음] —
    // FetchAppClass(로더 loadClass)로 BrowserActivity 클래스 직취.
    jclass cls = FetchAppClass(env, activity,
                               "chang.jkdesktop.BrowserActivity", "[browser]");
    if (!cls) { env->ExceptionClear(); env->DeleteLocalRef(activity); return 0; }
    jmethodID mid = env->GetStaticMethodID(
        cls, "openWithUrl", "(Landroid/content/Context;Ljava/lang/String;)V");
    if (!mid) {
        env->ExceptionClear();
        env->DeleteLocalRef(cls); env->DeleteLocalRef(activity);
        std::fprintf(stderr, "[browser] open early-return mid-null\n");
        return 0;
    }
    jstring ju = env->NewStringUTF(url);
    env->CallStaticVoidMethod(cls, mid, activity, ju);
    env->ExceptionClear();
    env->DeleteLocalRef(ju);
    env->DeleteLocalRef(cls);
    env->DeleteLocalRef(activity);
    std::fprintf(stderr, "[browser] open delivered: %s\n", url);
    return 1;
}

// --- 폰 브라우저 닫기(jkweb AmpkClose 소비 leg — 2026-11-07 사용자 mic 원존)
// --- 개봉 훅과 동형(JNI — 같은 앱 프로세스라 background 규제 밖 — 실측 원존
// docs/102). 브라우저는 브로드캐스트 수신자로 자기 finish를 소화한다(다중
// 인스턴스도 각자 수신 — static 참조 보유 금지 원칙).
// --- 네비 뒤/앞(스펙 2026-11-08-jkdesktop-navigation-design §2) — 닫기 훅과
// --- 동형 단일 훅(dir 0=뒤 1=앞 — 브로드캐스트로 BrowserActivity가 소화).
extern "C" int JkBrowserNavigate(int dir);
extern "C" int JkBrowserNavigate(int dir) {
    JNIEnv* env = static_cast<JNIEnv*>(SDL_AndroidGetJNIEnv());
    jobject activity = static_cast<jobject>(SDL_AndroidGetActivity());
    if (!env || !activity) return 0;
    jclass cls = FetchAppClass(env, activity,
                               "chang.jkdesktop.BrowserActivity", "(browser]");
    if (!cls) { env->ExceptionClear(); env->DeleteLocalRef(activity); return 0; }
    jmethodID mid = env->GetStaticMethodID(
        cls, "navigateBroadcast", "(Landroid/content/Context;I)V");
    if (!mid) {
        env->ExceptionClear();
        env->DeleteLocalRef(cls); env->DeleteLocalRef(activity);
        return 0;
    }
    env->CallStaticVoidMethod(cls, mid, activity,
                              static_cast<jint>(dir));
    env->ExceptionClear();
    env->DeleteLocalRef(cls);
    env->DeleteLocalRef(activity);
    std::fprintf(stderr, "[browser] navigate dir=%d\n", dir);
    return 1;
}
extern "C" int JkCloseBrowserActivity(void) {
    JNIEnv* env = static_cast<JNIEnv*>(SDL_AndroidGetJNIEnv());
    jobject activity = static_cast<jobject>(SDL_AndroidGetActivity());
    if (!env || !activity) return 0;
    // 로더 loadClass leg — open 훅과 동수형(mid-null 2판 원존).
    jclass cls = FetchAppClass(env, activity,
                               "chang.jkdesktop.BrowserActivity", "[browser]");
    if (!cls) { env->ExceptionClear(); env->DeleteLocalRef(activity); return 0; }
    jmethodID mid = env->GetStaticMethodID(
        cls, "closeAllBroadcast", "(Landroid/content/Context;)V");
    if (!mid) {
        env->ExceptionClear();
        env->DeleteLocalRef(cls); env->DeleteLocalRef(activity);
        return 0;
    }
    env->CallStaticVoidMethod(cls, mid, activity);
    env->ExceptionClear();
    env->DeleteLocalRef(cls);
    env->DeleteLocalRef(activity);
    std::fprintf(stderr, "[browser] close delivered\n");
    return 1;
}

// --- TTS speak (HTTP /talk 응답의 reply 본문) ------------------------------
extern "C" int JKTtsSpeak(const char*);
extern "C" int JKTtsSpeak(const char* text) {
    JNIEnv* env = static_cast<JNIEnv*>(SDL_AndroidGetJNIEnv());
    if (!env || !g_ttsClass) {
        std::fprintf(stderr, "[jkdesk] tts speak exit env=%p class=%p\n",
                     (void*)env, (void*)g_ttsClass);
        return 0;
    }
    jobject activity = static_cast<jobject>(SDL_AndroidGetActivity());
    if (!activity) {
        std::fprintf(stderr, "[jkdesk] tts speak exit activity-null\n");
        return 0;
    }
    jmethodID mid = env->GetStaticMethodID(g_ttsClass, "begin",
                                           "(Landroid/content/Context;)V");
    if (!mid) {
        env->ExceptionClear(); env->DeleteLocalRef(activity);
        std::fprintf(stderr, "[jkdesk] tts speak exit begin-mid-null\n");
        return 0;
    }
    env->CallStaticVoidMethod(g_ttsClass, mid, activity);
    env->DeleteLocalRef(activity);
    jmethodID mid2 = env->GetStaticMethodID(g_ttsClass, "speak",
                                            "(Ljava/lang/String;)V");
    if (!mid2) { env->ExceptionClear(); return 0; }
    jstring s = env->NewStringUTF(text ? text : "");
    env->CallStaticVoidMethod(g_ttsClass, mid2, s);
    env->ExceptionClear();
    env->DeleteLocalRef(s);
    return 1;
}

extern "C" int JKVoiceAutoturnStart() {
    std::thread([] {
        while (true) {
            std::string got;
            {
                std::lock_guard<std::mutex> lk(g_voiceMtx);
                if (!g_voiceQueue.empty()) {
                    got = g_voiceQueue.front();
                    g_voiceQueue.erase(g_voiceQueue.begin());
                }
            }
            if (!got.empty()) {
                std::fprintf(stderr, "[jkdesk] voice turn: %s\n", got.c_str());
                std::string esc;
                for (char c : got) {
                    if (c == '"') esc += '\\';
                    else if (c == '\\') esc += '\\';
                    else if (c == '\n') { esc += ' '; continue; }
                    esc += c;
                }
                const std::string resp =
                    HttpPostTalk("{\"text\":\"" + esc + "\"}");
                // TTS: 응답 JSON의 reply 본문 발화(최소 파서 — 첫 "reply":"…").
                std::string reply;
                const std::string key = "\"reply\":\"";
                const size_t kp = resp.find(key);
                if (kp != std::string::npos) {
                    for (size_t i = kp + key.size(); i < resp.size(); ++i) {
                        if (resp[i] == '\\') {
                            ++i;
                            if (i < resp.size()) reply += resp[i];
                            continue;
                        }
                        if (resp[i] == '"') break;
                        reply += resp[i];
                    }
                }
                if (!reply.empty()) {
                    const int sp = JKTtsSpeak(reply.c_str());
                    std::fprintf(stderr,
                                 "[jkdesk] voice turn tts r=%d : %s\n", sp,
                                 reply.c_str());
                }
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(300));
        }
    }).detach();
    return 0;
}

// --- 오버레이 버튼(UI v2 MVP) ---
// Java OverlayButton.toggle(Context)를 호출한다. 반환 = 토글 후 표시 여부
// (권한 없음 = 설정 화면을 열고 0 — 자동 부여 없음).
extern "C" int JkToggleOverlayButton() {
    JNIEnv* env = static_cast<JNIEnv*>(SDL_AndroidGetJNIEnv());
    jobject activity = static_cast<jobject>(SDL_AndroidGetActivity());
    if (!env || !activity) return 0;
    jclass cls = env->FindClass("chang/jkdesktop/OverlayButton");
    if (!cls) {
        env->ExceptionClear();
        env->DeleteLocalRef(activity);
        return 0;
    }
    jmethodID mid = env->GetStaticMethodID(cls, "toggle",
        "(Landroid/content/Context;)Z");
    if (!mid) {
        env->ExceptionClear();
        env->DeleteLocalRef(cls);
        env->DeleteLocalRef(activity);
        return 0;
    }
    jboolean shown = env->CallStaticBooleanMethod(cls, mid, activity);
    env->ExceptionClear();
    env->DeleteLocalRef(cls);
    env->DeleteLocalRef(activity);
    std::fprintf(stderr, "[jkdesk] overlay toggle -> %d\n", shown ? 1 : 0);
    return shown ? 1 : 0;
}

// --- 동영상 재생(MVP) ---
// Java VideoPlayerActivity.launchFrom(Context, path)로 위임한다. path 빈 문자열
// = 최근 동영상 자동 선택. 반환 = 1(전달됨).
// [2026-11-21] 재생 제어 위임 — VideoPlayerActivity.command(String).
// [2026-11-22] 오디오 진단 훅 — JkAudio.playSfx로 직접 재생(믹서 경유 없음).
extern "C" int JkAudioPing(const char* path) {
    JNIEnv* env = static_cast<JNIEnv*>(SDL_AndroidGetJNIEnv());
    jobject activity = static_cast<jobject>(SDL_AndroidGetActivity());
    if (!env || !activity) return 0;
    jclass cls = env->FindClass("chang/jkdesktop/JkAudio");
    if (!cls) { env->ExceptionClear(); env->DeleteLocalRef(activity); return 0; }
    jmethodID attachMid = env->GetStaticMethodID(cls, "attach",
                                                 "(Landroid/content/Context;)V");
    if (attachMid) {
        env->CallStaticVoidMethod(cls, attachMid, activity);
        if (env->ExceptionCheck()) {   // 대기 예외가 뒤 JNI 호출을 전부 무효화한다
            env->ExceptionDescribe();
            env->ExceptionClear();
        }
    }
    jmethodID mid = env->GetStaticMethodID(cls, "playSfx", "(Ljava/lang/String;Z)I");
    if (!mid) {
        std::fprintf(stderr, "[jkdesk] audio ping: playSfx mid null\n");
        std::fflush(stderr);
        env->ExceptionClear();
        env->DeleteLocalRef(cls);
        env->DeleteLocalRef(activity);
        return 0;
    }
    jstring js = env->NewStringUTF(path ? path : "");
    const jint rc = env->CallStaticIntMethod(cls, mid, js, JNI_FALSE);
    if (env->ExceptionCheck()) {
        env->ExceptionDescribe();
        env->ExceptionClear();
        std::fprintf(stderr, "[jkdesk] audio ping: java exception\n");
        std::fflush(stderr);
    }
    env->DeleteLocalRef(js);
    env->DeleteLocalRef(cls);
    env->DeleteLocalRef(activity);
    std::fprintf(stderr, "[jkdesk] audio ping -> %s rc=%d\n", path ? path : "", (int) rc);
    return (int) rc;   // [진단] 채널 인덱스 그대로 — 실패는 -1
}

extern "C" int JkVideoCommand(const char* cmd) {
    JNIEnv* env = static_cast<JNIEnv*>(SDL_AndroidGetJNIEnv());
    jobject activity = static_cast<jobject>(SDL_AndroidGetActivity());
    if (!env || !activity) return 0;
    jclass cls = env->FindClass("chang/jkdesktop/VideoPlayerActivity");
    if (!cls) {
        env->ExceptionClear();
        env->DeleteLocalRef(activity);
        return 0;
    }
    jmethodID mid = env->GetStaticMethodID(cls, "command", "(Ljava/lang/String;)I");
    if (!mid) {
        env->ExceptionClear();
        env->DeleteLocalRef(cls);
        env->DeleteLocalRef(activity);
        return 0;
    }
    jstring jc = env->NewStringUTF(cmd ? cmd : "");
    const jint rc = env->CallStaticIntMethod(cls, mid, jc);
    env->ExceptionClear();
    env->DeleteLocalRef(jc);
    env->DeleteLocalRef(cls);
    env->DeleteLocalRef(activity);
    std::fprintf(stderr, "[jkdesk] video cmd -> %s rc=%d\n", cmd ? cmd : "", (int) rc);
    return (int) rc;
}

extern "C" int JkOpenWithView(const char* uri, const char* mime) {
    JNIEnv* env = static_cast<JNIEnv*>(SDL_AndroidGetJNIEnv());
    jobject activity = static_cast<jobject>(SDL_AndroidGetActivity());
    if (!env || !activity) return 0;
    jclass cls = FetchAppClass(env, activity,
                               "chang.jkdesktop.ViewLauncher", "[view]");
    if (!cls) {
        env->ExceptionClear();
        env->DeleteLocalRef(activity);
        return 0;
    }
    jmethodID mid = env->GetStaticMethodID(
        cls, "open",
        "(Landroid/content/Context;Ljava/lang/String;Ljava/lang/String;)I");
    if (!mid) {
        env->ExceptionClear();
        env->DeleteLocalRef(cls);
        env->DeleteLocalRef(activity);
        return 0;
    }
    jstring ju = env->NewStringUTF(uri ? uri : "");
    jstring jm = env->NewStringUTF(mime ? mime : "");
    const jint rc = env->CallStaticIntMethod(cls, mid, activity, ju, jm);
    env->ExceptionClear();
    env->DeleteLocalRef(jm);
    env->DeleteLocalRef(ju);
    env->DeleteLocalRef(cls);
    env->DeleteLocalRef(activity);
    std::fprintf(stderr, "[jkdesk] view intent -> %s [%s] rc=%d\n",
                 uri ? uri : "", mime ? mime : "", (int) rc);
    return (int) rc;
}

extern "C" int JkPlayVideo(const char* path) {
    JNIEnv* env = static_cast<JNIEnv*>(SDL_AndroidGetJNIEnv());
    jobject activity = static_cast<jobject>(SDL_AndroidGetActivity());
    if (!env || !activity) return 0;
    jclass cls = env->FindClass("chang/jkdesktop/VideoPlayerActivity");
    if (!cls) {
        env->ExceptionClear();
        env->DeleteLocalRef(activity);
        return 0;
    }
    jmethodID mid = env->GetStaticMethodID(cls, "launchFrom",
        "(Landroid/content/Context;Ljava/lang/String;)V");
    if (!mid) {
        env->ExceptionClear();
        env->DeleteLocalRef(cls);
        env->DeleteLocalRef(activity);
        return 0;
    }
    jstring jp = env->NewStringUTF(path ? path : "");
    env->CallStaticVoidMethod(cls, mid, activity, jp);
    env->ExceptionClear();
    env->DeleteLocalRef(jp);
    env->DeleteLocalRef(cls);
    env->DeleteLocalRef(activity);
    std::fprintf(stderr, "[jkdesk] play video -> %s\n", path ? path : "(latest)");
    return 1;
}
