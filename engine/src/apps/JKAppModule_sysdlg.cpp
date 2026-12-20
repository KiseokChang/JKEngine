// System dialog app module (docs/131 R1). Server-owned separate window: the
// server spawns it via `sysdlg:<json>` and resolves the parked caller query
// from system_dialog_result over this window's own connection.
#include <apps/JKAppModule.h>
#include <apps/ClientSystemDialogApp.h>
#include <JKTextAtlas.h>  // ScaleUiPx — 창 기본 크기 배율

JKAPP_EXPORT const jk::JKAppMeta* jk_app_meta() {
    static const jk::JKAppMeta meta{ "sysdlg", "시스템 대화상자", 480, 220 };
    return &meta;
}

JKAPP_EXPORT int jk_app_run_client(const char* pipeName) {
    const jk::JKAppMeta* meta = jk_app_meta();
    jk::ClientSystemDialogApp app;
    if (!app.Init(meta->title, jk::text::ScaleUiPx(meta->width),
                  jk::text::ScaleUiPx(meta->height), pipeName)) {
        return 1;
    }
    return app.Run();
}
