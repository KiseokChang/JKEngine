// Music app module (spec 2026-10-09-music-library-design, T2): 음악 모아보기
// 허브. All C++ — app object construction, Init and Run — happens inside this
// DLL; the host only sees the C ABI from JKAppModule.h (vplayer/gallery
// 원문 형태 — meta가 유일한 차이).
#include <apps/JKAppModule.h>
#include <apps/ClientMusicApp.h>
#include <JKTextAtlas.h>  // ScaleUiPx — 창 기본 크기 배율(docs/130 §7)

JKAPP_EXPORT const jk::JKAppMeta* jk_app_meta() {
    static const jk::JKAppMeta meta{ "music", "음악", 560, 520 };
    return &meta;
}

JKAPP_EXPORT int jk_app_run_client(const char* pipeName) {
    const jk::JKAppMeta* meta = jk_app_meta();
    jk::ClientMusicApp app;
    if (!app.Init(meta->title, jk::text::ScaleUiPx(meta->width),
                  jk::text::ScaleUiPx(meta->height), pipeName)) {
        return 1;
    }
    return app.Run();
}