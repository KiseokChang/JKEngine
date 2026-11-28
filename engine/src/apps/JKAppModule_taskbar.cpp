// Taskbar (shell) app module (docs/28). The shell is NOT an app in the
// launcher sense — it is never packaged as .jkx; the server auto-spawns it
// from jkapp_taskbar.dll in stage 2. Dynamic-loading entry points follow the
// JKAppModule pattern.
#include <apps/JKAppModule.h>
#include <apps/ClientTaskbarApp.h>

JKAPP_EXPORT const jk::JKAppMeta* jk_app_meta() {
    // [2026-11-28] 56px = 한글 라벨 밴드 확보(40→56). 서버는 shell->Height()를
    // 그대로 쓰므로 이 값이 곧 바 두께다(docs/118 §8).
    static const jk::JKAppMeta meta{ "taskbar", "작업 표시줄", 1280, 56 };
    return &meta;
}

JKAPP_EXPORT int jk_app_run_client(const char* pipeName) {
    const jk::JKAppMeta* meta = jk_app_meta();
    jk::ClientTaskbarApp app;
    if (!app.Init(meta->title, meta->width, meta->height, pipeName)) {
        return 1;
    }
    return app.Run();
}