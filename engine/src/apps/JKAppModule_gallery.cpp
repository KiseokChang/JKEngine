// Gallery app module (spec 2026-10-09-gallery-design): 사진 모아보기 허브.
// All C++ — app object construction, Init and Run — happens inside this DLL;
// the host only sees the C ABI from JKAppModule.h.
#include <apps/JKAppModule.h>
#include <apps/ClientGalleryApp.h>
#include <JKTextAtlas.h>  // ScaleUiPx — 창 기본 크기 배율(docs/130 §7)

JKAPP_EXPORT const jk::JKAppMeta* jk_app_meta() {
    // 창 720×560 — §13.1 디자인 계약(타임라인 격자 가독 폭).
    static const jk::JKAppMeta meta{ "gallery", "갤러리", 720, 560 };
    return &meta;
}

JKAPP_EXPORT int jk_app_run_client(const char* pipeName) {
    const jk::JKAppMeta* meta = jk_app_meta();
    jk::ClientGalleryApp app;
    if (!app.Init(meta->title, jk::text::ScaleUiPx(meta->width),
                  jk::text::ScaleUiPx(meta->height), pipeName)) {
        return 1;
    }
    return app.Run();
}