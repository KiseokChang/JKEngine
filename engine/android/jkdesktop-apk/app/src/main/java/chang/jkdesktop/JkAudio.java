// JkAudio — Android 오디오 브리지 (2026-11-22)
//
// 배경: 엔진 오디오(JKSDLAudioBackend)는 SDL_mixer API를 쓰는데, Android NDK
// 빌드에는 SDL_mixer 소스가 없어 `mixer_shim.c`가 **의도적 음소거** 스텁이었다
// (실측: "SDLAudioBackend::Init failed: spike-B: audio muted"). 그래서 음악 앱이
// 무음이었다.
//
// 수형: shim을 **Android MediaPlayer 위임**으로 바꾼다. 파일 경로를 그대로 받아
// BGM 1개 + SFX 풀 8개를 재생한다(코덱·포커스·라우팅은 플랫폼 몫).
// 실패는 정직 false — 조용한 성공 금지(엔진은 fail-closed로 로그만 남긴다).
package chang.jkdesktop;

import android.content.Context;
import android.media.AudioAttributes;
import android.media.MediaPlayer;
import android.util.Log;

import java.io.File;

public final class JkAudio {
    private static final String TAG = "jkdesk";
    private static final int SFX_POOL = 8;

    private static MediaPlayer bgm;
    private static boolean bgmLoop;
    private static float bgmVolume = 1f;
    private static final MediaPlayer[] sfx = new MediaPlayer[SFX_POOL];
    private static Context appCtx;

    public static void attach(Context ctx) {
        if (ctx != null) {
            appCtx = ctx.getApplicationContext();
            Log.i(TAG, "audio attach: ctx ok");
        } else {
            Log.w(TAG, "audio attach: ctx null");
        }
    }

    /** 준비 가능 여부(컨텍스트 확보) — shim의 Mix_OpenAudio가 이걸 본다. */
    public static int open() {
        if (appCtx == null) {
            Log.w(TAG, "audio open: no context");
            return 0;
        }
        Log.i(TAG, "audio open ok");
        return 1;
    }

    private static void applyVolume(MediaPlayer mp, float v) {
        if (mp == null) return;
        try { mp.setVolume(v, v); } catch (Exception ignored) { }
    }

    /** BGM 재생 — path는 절대경로. loop면 무한 반복. */
    public static int playMusic(String path, boolean loop) {
        try {
            if (appCtx == null) return 0;
            stopMusic();
            MediaPlayer mp = new MediaPlayer();
            mp.setAudioAttributes(new AudioAttributes.Builder()
                    .setUsage(AudioAttributes.USAGE_MEDIA)
                    .setContentType(AudioAttributes.CONTENT_TYPE_MUSIC)
                    .build());
            mp.setDataSource(new File(path).getAbsolutePath());
            mp.prepare();
            mp.setLooping(loop);
            applyVolume(mp, bgmVolume);
            mp.start();
            bgm = mp;
            bgmLoop = loop;
            Log.i(TAG, "music play: " + path + " loop=" + loop +
                    " dur=" + mp.getDuration() + "ms");
            return 1;
        } catch (Exception e) {
            Log.w(TAG, "music play failed: " + path + " (" + e + ")");
            return 0;
        }
    }

    public static void stopMusic() {
        try {
            if (bgm != null) {
                bgm.stop();
                bgm.release();
            }
        } catch (Exception ignored) { }
        bgm = null;
    }

    public static void pauseMusic() {
        try { if (bgm != null && bgm.isPlaying()) bgm.pause(); } catch (Exception ignored) { }
    }

    public static void resumeMusic() {
        try { if (bgm != null && !bgm.isPlaying()) bgm.start(); } catch (Exception ignored) { }
    }

    public static int musicPlaying() {
        try {
            return (bgm != null && bgm.isPlaying()) ? 1 : 0;
        } catch (Exception e) {
            Log.w(TAG, "musicPlaying failed: " + e);
            return 0;
        }
    }

    public static void setMusicVolume(float v) {
        bgmVolume = Math.max(0f, Math.min(1f, v));
        applyVolume(bgm, bgmVolume);
    }

    /** SFX 재생 — 빈 채널을 찾아 재생. 반환 = 채널 인덱스(없으면 -1). */
    public static int playSfx(String path, boolean loop) {
        try {
            if (appCtx == null) {
                Log.w(TAG, "sfx: no context");
                return -1;
            }
            for (int i = 0; i < SFX_POOL; ++i) {
                final MediaPlayer cur = sfx[i];
                boolean free = cur == null;
                if (!free) {
                    try { free = !cur.isPlaying(); } catch (Exception e) { free = true; }
                }
                if (!free) continue;
                if (cur != null) { try { cur.release(); } catch (Exception ignored) { } }
                MediaPlayer mp = new MediaPlayer();
                mp.setAudioAttributes(new AudioAttributes.Builder()
                        .setUsage(AudioAttributes.USAGE_GAME)
                        .setContentType(AudioAttributes.CONTENT_TYPE_SONIFICATION)
                        .build());
                mp.setDataSource(new File(path).getAbsolutePath());
                mp.prepare();
                mp.setLooping(loop);
                mp.start();
                sfx[i] = mp;
                Log.i(TAG, "sfx play[" + i + "]: " + path + " loop=" + loop);
                return i;
            }
            Log.w(TAG, "sfx pool full: " + path);
            return -1;
        } catch (Exception e) {
            Log.w(TAG, "sfx play failed: " + path + " (" + e + ")");
            return -1;
        }
    }

    public static void stopSfx(int channel) {
        if (channel < 0 || channel >= SFX_POOL) return;
        try {
            MediaPlayer mp = sfx[channel];
            if (mp != null) { mp.stop(); mp.release(); }
        } catch (Exception ignored) { }
        sfx[channel] = null;
    }

    public static int sfxPlaying(int channel) {
        if (channel < 0 || channel >= SFX_POOL) return 0;
        try {
            MediaPlayer mp = sfx[channel];
            return (mp != null && mp.isPlaying()) ? 1 : 0;
        } catch (Exception e) {
            Log.w(TAG, "sfxPlaying failed: " + e);
            return 0;
        }
    }

    public static void stopAllSfx() {
        for (int i = 0; i < SFX_POOL; ++i) stopSfx(i);
    }

    public static void setSfxVolume(int channel, float v) {
        if (channel < 0 || channel >= SFX_POOL) return;
        applyVolume(sfx[channel], Math.max(0f, Math.min(1f, v)));
    }
}
