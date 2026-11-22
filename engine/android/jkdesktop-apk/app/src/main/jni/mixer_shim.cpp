// mixer_shim.cpp — SDL_mixer API의 **Android 실장** (2026-11-22)
//
// 이전 상태: mixer_shim.c는 Mix_OpenAudio가 항상 실패하는 음소거 스텁이었다
// (실측: "SDLAudioBackend::Init failed: spike-B: audio muted"). 그래서 엔진 앱
// (음악 등)은 Android에서 무음이었다.
//
// 현행: 파일 기반 재생을 **Android MediaPlayer(Java JkAudio)** 로 위임한다.
// SDL_mixer 소스가 NDK 빌드에 없어도 플랫폼 코덱으로 mp3/mp4/wav를 모두 처리.
// JNI 환경이 없는 프로세스에서는 종전처럼 **정직 실패**(조용한 성공 금지).
#include "SDL_mixer.h"
#include <SDL_system.h>
#include <jni.h>

namespace {

JNIEnv* Env() {
    return static_cast<JNIEnv*>(SDL_AndroidGetJNIEnv());
}

// [실측 2026-11-22] 네이티브 스레드의 FindClass는 시스템 로더만 봐서 앱 클래스를
// 못 찾는다("audio: JkAudio not found"). JkVoice 클래스 캐시와 동형으로
// **액티비티의 클래스로더**를 경유해 찾고, 전역으로 캐시한다.
jclass g_audioClass = nullptr;

jclass AudioClass(JNIEnv* env) {
    if (g_audioClass) return g_audioClass;
    jclass local = env->FindClass("chang/jkdesktop/JkAudio");
    if (local) {
        g_audioClass = static_cast<jclass>(env->NewGlobalRef(local));
        env->DeleteLocalRef(local);
        return g_audioClass;
    }
    env->ExceptionClear();
    jobject activity = static_cast<jobject>(SDL_AndroidGetActivity());
    if (!activity) return nullptr;
    jclass actCls = env->GetObjectClass(activity);
    jmethodID getLoader = env->GetMethodID(actCls, "getClassLoader",
                                           "()Ljava/lang/ClassLoader;");
    if (!getLoader) { env->ExceptionClear(); env->DeleteLocalRef(actCls);
                      env->DeleteLocalRef(activity); return nullptr; }
    jobject loader = env->CallObjectMethod(activity, getLoader);
    env->DeleteLocalRef(actCls);
    env->DeleteLocalRef(activity);
    if (!loader) { env->ExceptionClear(); return nullptr; }
    jclass loaderCls = env->GetObjectClass(loader);
    jmethodID loadClass = env->GetMethodID(loaderCls, "loadClass",
                                           "(Ljava/lang/String;)Ljava/lang/Class;");
    if (!loadClass) { env->ExceptionClear(); env->DeleteLocalRef(loaderCls);
                      env->DeleteLocalRef(loader); return nullptr; }
    jstring name = env->NewStringUTF("chang.jkdesktop.JkAudio");
    jclass cls = static_cast<jclass>(env->CallObjectMethod(loader, loadClass, name));
    env->ExceptionClear();
    env->DeleteLocalRef(name);
    env->DeleteLocalRef(loaderCls);
    env->DeleteLocalRef(loader);
    if (!cls) return nullptr;
    g_audioClass = static_cast<jclass>(env->NewGlobalRef(cls));
    return g_audioClass;
}

// attach(Context) — Java 쪽에 컨텍스트를 심는다(부팅 후 첫 OpenAudio에서 1회).
void AttachContext(JNIEnv* env, jclass cls) {
    jmethodID mid = env->GetStaticMethodID(cls, "attach",
                                           "(Landroid/content/Context;)V");
    if (!mid) { env->ExceptionClear(); return; }
    jobject activity = static_cast<jobject>(SDL_AndroidGetActivity());
    if (!activity) return;
    env->CallStaticVoidMethod(cls, mid, activity);
    env->ExceptionClear();
    env->DeleteLocalRef(activity);
}

jmethodID Method(JNIEnv* env, jclass cls, const char* name, const char* sig) {
    jmethodID mid = env->GetStaticMethodID(cls, name, sig);
    if (!mid) env->ExceptionClear();
    return mid;
}

void CallVoid(JNIEnv* env, jclass cls, const char* name, const char* sig,
              jvalue* args) {
    jmethodID mid = Method(env, cls, name, sig);
    if (!mid) return;
    env->CallStaticVoidMethodA(cls, mid, args);
    env->ExceptionClear();
}

int CallInt(JNIEnv* env, jclass cls, const char* name, const char* sig,
            jvalue* args) {
    jmethodID mid = Method(env, cls, name, sig);
    if (!mid) return -1;
    const jint rc = env->CallStaticIntMethodA(cls, mid, args);
    env->ExceptionClear();
    return static_cast<int>(rc);
}

} // namespace

extern "C" {

int Mix_OpenAudio(int frequency, Uint16 format, int channels, int chunksize) {
    (void)frequency; (void)format; (void)channels; (void)chunksize;
    JNIEnv* env = Env();
    if (!env) {
        SDL_SetError("audio: no JNI env");
        return -1;
    }
    jclass cls = AudioClass(env);
    if (!cls) {
        SDL_SetError("audio: JkAudio not found");
        return -1;
    }
    AttachContext(env, cls);
    const int ok = CallInt(env, cls, "open", "()I", nullptr);
    if (ok <= 0) {
        SDL_SetError("audio: open failed");
        return -1;
    }
    return 0;
}

int Mix_AllocateChannels(int numchans) { return numchans; }

// 볼륨 0..MIX_MAX_VOLUME → Java 0..1.
int Mix_Volume(int channel, int volume) {
    JNIEnv* env = Env();
    if (!env) return 0;
    jclass cls = AudioClass(env);
    if (!cls) return 0;
    jvalue a[2];
    a[0].i = channel;
    a[1].f = static_cast<jfloat>(static_cast<float>(volume) / MIX_MAX_VOLUME);
    CallVoid(env, cls, "setSfxVolume", "(IF)V", a);
    return volume;
}

int Mix_VolumeMusic(int volume) {
    JNIEnv* env = Env();
    if (!env) return 0;
    jclass cls = AudioClass(env);
    if (!cls) return 0;
    jvalue a[1];
    a[0].f = static_cast<jfloat>(static_cast<float>(volume) / MIX_MAX_VOLUME);
    CallVoid(env, cls, "setMusicVolume", "(F)V", a);
    return volume;
}

// 핸들 = 파일 경로 문자열(재생 시 Java가 파일을 연다).
Mix_Chunk* Mix_LoadWAV(const char* file) {
    return file ? reinterpret_cast<Mix_Chunk*>(const_cast<char*>(file)) : nullptr;
}

Mix_Music* Mix_LoadMUS(const char* file) {
    return file ? reinterpret_cast<Mix_Music*>(const_cast<char*>(file)) : nullptr;
}

void Mix_FreeChunk(Mix_Chunk* chunk) { (void)chunk; }
void Mix_FreeMusic(Mix_Music* music) { (void)music; }

int Mix_PlayChannel(int channel, Mix_Chunk* chunk, int loops) {
    (void)channel;
    if (!chunk) return -1;
    JNIEnv* env = Env();
    if (!env) return -1;
    jclass cls = AudioClass(env);
    if (!cls) return -1;
    jmethodID mid = Method(env, cls, "playSfx", "(Ljava/lang/String;Z)I");
    if (!mid) { env->DeleteLocalRef(cls); return -1; }
    const char* path = reinterpret_cast<const char*>(chunk);
    jstring js = env->NewStringUTF(path);
    const int rc = static_cast<int>(env->CallStaticIntMethod(
        cls, mid, js, loops < 0 ? JNI_TRUE : JNI_FALSE));
    env->ExceptionClear();
    env->DeleteLocalRef(js);
    return rc;
}

int Mix_PlayMusic(Mix_Music* music, int loops) {
    if (!music) return -1;
    JNIEnv* env = Env();
    if (!env) return -1;
    jclass cls = AudioClass(env);
    if (!cls) return -1;
    jmethodID mid = Method(env, cls, "playMusic", "(Ljava/lang/String;Z)I");
    if (!mid) { env->DeleteLocalRef(cls); return -1; }
    const char* path = reinterpret_cast<const char*>(music);
    jstring js = env->NewStringUTF(path);
    const int rc = static_cast<int>(env->CallStaticIntMethod(
        cls, mid, js, loops < 0 ? JNI_TRUE : JNI_FALSE));
    env->ExceptionClear();
    env->DeleteLocalRef(js);
    return rc > 0 ? 0 : -1;
}

int Mix_HaltChannel(int channel) {
    JNIEnv* env = Env();
    if (!env) return 0;
    jclass cls = AudioClass(env);
    if (!cls) return 0;
    jvalue a[1];
    a[0].i = channel;
    CallVoid(env, cls, "stopSfx", "(I)V", a);
    return 0;
}

int Mix_HaltMusic(void) {
    JNIEnv* env = Env();
    if (!env) return 0;
    jclass cls = AudioClass(env);
    if (!cls) return 0;
    CallVoid(env, cls, "stopMusic", "()V", nullptr);
    return 0;
}

void Mix_PauseMusic(void) {
    JNIEnv* env = Env();
    if (!env) return;
    jclass cls = AudioClass(env);
    if (!cls) return;
    CallVoid(env, cls, "pauseMusic", "()V", nullptr);
}

void Mix_ResumeMusic(void) {
    JNIEnv* env = Env();
    if (!env) return;
    jclass cls = AudioClass(env);
    if (!cls) return;
    CallVoid(env, cls, "resumeMusic", "()V", nullptr);
}

int Mix_Playing(int channel) {
    JNIEnv* env = Env();
    if (!env) return 0;
    jclass cls = AudioClass(env);
    if (!cls) return 0;
    int rc = 0;
    if (channel < 0) {
        rc = CallInt(env, cls, "musicPlaying", "()I", nullptr);
    } else {
        jvalue a[1];
        a[0].i = channel;
        rc = CallInt(env, cls, "sfxPlaying", "(I)I", a);
    }
    return rc > 0 ? 1 : 0;
}

void Mix_CloseAudio(void) {
    JNIEnv* env = Env();
    if (!env) return;
    jclass cls = AudioClass(env);
    if (!cls) return;
    CallVoid(env, cls, "stopMusic", "()V", nullptr);
    CallVoid(env, cls, "stopAllSfx", "()V", nullptr);
}

const char* Mix_GetError(void) { return SDL_GetError(); }

} // extern "C"
