// Region-capture overlay app module (agent platform, docs/35 Task 3). All
// C++ — app object construction, Init and Run — happens inside this DLL; the
// host only sees the C ABI from JKAppModule.h. The meta size is a placeholder:
// the server resizes the surface to the full desktop on spawn.
#include <apps/JKAppModule.h>
#include <apps/ClientSnapApp.h>
#include <JKTextAtlas.h>  // ScaleUiPx — 창 기본 크기 배율(docs/130 §7)

JKAPP_EXPORT const jk::JKAppMeta* jk_app_meta() {
    // Title must stay in sync with kCaptureOverlayTitle (JKCompositor.h) —
    // the server keys its fullscreen placement + chromeless treatment on it.
    static const jk::JKAppMeta meta{ "snap", "영역 캡처", 800, 600 };
    return &meta;
}

JKAPP_EXPORT int jk_app_run_client(const char* pipeName) {
    const jk::JKAppMeta* meta = jk_app_meta();
    jk::ClientSnapApp app;
    if (!app.Init(meta->title, jk::text::ScaleUiPx(meta->width),
                  jk::text::ScaleUiPx(meta->height), pipeName)) {
        return 1;
    }
    return app.Run();
}