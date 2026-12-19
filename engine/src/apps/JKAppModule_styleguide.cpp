// UI Kit app module (docs/120) — 디자인 시스템 견본. 출하 앱이 아니라 개발자
// 전용 참조 표면이다(런처 kDevOnlyApps). 호스트는 C ABI만 본다.
#include <apps/JKAppModule.h>
#include <apps/ClientStyleGuideApp.h>
#include <JKTextAtlas.h>  // ScaleUiPx — 창 기본 크기 배율(docs/130 §7)

JKAPP_EXPORT const jk::JKAppMeta* jk_app_meta() {
    // 660 = 720 논리 데스크톱 - 작업표시줄 52px(8px 여유) — 키트가 자기 마지막
    // 행까지 작업표시줄에 가리지 않고 보이게 하는 크기.
    static const jk::JKAppMeta meta{ "styleguide", "UI 키트", 1000, 660 };
    return &meta;
}

JKAPP_EXPORT int jk_app_run_client(const char* pipeName) {
    const jk::JKAppMeta* meta = jk_app_meta();
    jk::ClientStyleGuideApp app;
    if (!app.Init(meta->title, jk::text::ScaleUiPx(meta->width),
                  jk::text::ScaleUiPx(meta->height), pipeName)) {
        return 1;
    }
    return app.Run();
}
