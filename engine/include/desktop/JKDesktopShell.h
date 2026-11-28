#ifndef JKDESKTOPSHELL_H
#define JKDESKTOPSHELL_H

#include <JKTypes.h>
#include <text/JKTextParts.h>
#include <text/JKTextPng.h>   // [2026-11-28] 런타임 텍스트 → 텍스처  // 벡터 텍스트 부품 번들(docs/106 §3)
#include <SDL.h>

#include <functional>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace jk {
struct LoadedImage;
class JKTextAtlas;
class JKResourceCache;
class JKSDLRenderBackend;
class HangulManager;
}

namespace jk {
namespace desktop {

// 개발자 앱 표시 상태/토글 — state/desktop.json {"showDev":bool}.
// 셸 Init이 이 값을 읽어 데모 앱 셀을 숨긴다(P1 제품/개발 경계).
bool ShellShowDevApps();
void ShellToggleShowDevApps();

// In-process privileged shell (P1 ③, spec D7): the launcher desktop. Owns
// the icon grid, the background photo and the .jkx scan. Every service it
// needs from the server arrives through the injected ShellHost callbacks —
// this unit never includes jkserver headers, so a future out-of-process
// shell can reuse it as-is.
class JKDesktopShell {
public:
    struct ShellHost {
        SDL_Renderer* renderer = nullptr;
        std::function<float()> outputScale;
        std::function<SDL_Texture*(const jk::LoadedImage&, const char*)> makeTexture;
        std::function<void(const char*, bool)> launch;  // (appName, fromJkx)
        // 콘솔 앱 스폰 (P4 SDK, specs/2026-09-16-p4-sdk-contract §3): 터미널
        // 위에 cmd를 띄운다 (cwd = 앱 폴더, 상대경로).
        std::function<void(const std::string& cmd, const std::string& cwd,
                           const std::string& name)> spawnConsole;
        // (T2 fix r1 NT2-1) 동적 드로잉 토크백 — 셸이 합성기 위에 직접 그리는
        // "rect 사건 없는" 변화(툴팁 on/off·자리 이동 — hoverActive_ 시간 기반
        // 전이)를 물리 픽셀 rect 사건으로 서버에 흘린다. 더티프레젠트 스킵 분기가
        // 이런 변화를 먹던 회귀의 봉합(overlayDrewThisFrame_ 패턴 동형). 미설정이면
        // 사건 소각(기존 동작).
        std::function<void(const SDL_Rect&)> onDynamicDraw;
    };

    // Scan apps/*.jkx, add built-in fallbacks, load the background photo,
    // lay the grid out and draw once (the per-frame draw happens via Draw
    // from Composite).
    JKDesktopShell();
    ~JKDesktopShell();
    void Init(const ShellHost& host);

    // Frame background painter — the server's Composite() calls this before
    // compositing layers. No-op with no icons (legacy empty-desktop behavior).
    void Draw(SDL_Renderer* renderer);

    void Destroy();

    // Physical-pixel hit test → launcher icon index, or -1.
    int HitTest(int x, int y) const;

    // 마우스 호버 툴팁 (docs/67 후속): 서버 SDL 마우스 경로가 런처 영역의
    // 물리 픽셀 히트 인덱스를 중계한다. 인덱스가 바뀌면 지연 타이머를 리셋하고,
    // 300ms 머무르면 Draw()가 아이콘 아래에 툴팁을 렌더한다. 아이콘 밖(-1)이나
    // 클라이언트 표면 위에서는 ClearHover로 즉시 숨긴다.
    void UpdateHover(int hitIndex);
    void ClearHover();

    // Launcher click dispatch (server SDL mouse path): hit-tests (x, y) and,
    // on a hit, invokes the ShellHost launch callback with the icon's spawn
    // key ("--client" app name, or the "--jkx" container path). Returns true
    // when an icon was hit — the icon table is shell-private, so the server
    // never sees the index.
    bool LaunchAt(int x, int y);
    // [UI v2 — 2026-11-13] 바탕화면 우클릭 메뉴(docs/106 §3 후속). 아이콘
    // 히트가 아닌 빈 데스크톱에서 열린다. 항목 = 새로고침 / 테마 순환 /
    // 닫기. 메뉴는 Draw()가 마지막에 그리고, 열림/닫힘 자리는 onDynamicDraw로
    // 서버에 사건을 흘린다(더티 스킵 봉합 계약 동형).
    void OpenDesktopMenu(int x, int y);
    bool IsMenuOpen() const { return menuOpen_; }
    // 좌클릭 좌표가 메뉴 안이면 항목 실행 후 true(서버가 소비). 밖이면 닫고 false.
    bool HandleMenuClick(int x, int y);
    void CloseDesktopMenu();

    // 콘솔 앱 조회 (P4 SDK §5): 설치된 매니페스트 앱의 스폰 cmd/디렉토리/
    // cmd 지문을 돌려준다. 매니페스트 앱이 아니면 false. 에이전트
    // run_console_app 도구가 재사용한다.
    bool ConsoleAppInfo(const std::string& name, std::string& cmd,
                        std::string& dir, std::string& fingerprint) const;

    // 에이전트 관리자 (specs/2026-09-16-agent-manager §2.4): 설치 앱의
    // 이름/kind 열람. kind = "console"(consoleCmd 비지 않음) | "jkx" |
    // "builtin". cmd/지문은 run_console_app 승인 경로의 관심사 — 최소 노출.
    void ListInstalled(
        std::vector<std::pair<std::string, const char*>>& out) const;

private:
    struct LauncherIcon {
        JKRect rect;
        std::string appName;   // spawn key / display name
        // 툴팁 표시명 (docs/67 후속): .jkx는 매니페스트 title, 콘솔 앱은
        // manifest.json desc. 빈 값이면 그리기 때 appName로 폴백.
        std::string title;
        std::string jkxPath;   // non-empty → spawn "--jkx <path>"
        // 콘솔 앱 kind (P4 SDK §3): 비었으면 .jkx/내장 앱 셀. cmd는 서버
        // cwd(engine/build) 기준 상대경로 — 인용 겹침 방지(453a327).
        std::string consoleCmd;
        std::string consoleDir;
        SDL_Texture* texture = nullptr;
        // [2026-11-27] 한글 라벨 PNG(빌드 산출물) — 셸 텍스트 스택이 폰에서
        // 한글을 못 그려(텍스처/비트맵/벡터 3경로 실패, docs/118) 라벨을
        // **이미지로 굽는다**. 아이콘과 같은 텍스처 경로라 렌더가 보장된다.
        SDL_Texture* labelPng = nullptr;
        int labelPngW = 0;
        int labelPngH = 0;
        // [셸 2.0 S1 — 라벨 텍스처] 제목 텍스트 1회 렌더 캐시(표시명별 —
        // TooltipTex 기계 재용·박스 없는 변형).
        SDL_Texture* labelTex = nullptr;
        int labelTexW = 0;
        int labelTexH = 0;
    };

    // 툴팁 텍스처 (표시명별 1회 렌더 후 캐시 — 승인 배너 approvalBannerTexs_
    // 선례). 표시명별 가로·세로는 물리 픽셀 크기.
    struct TooltipTex {
        SDL_Texture* tex = nullptr;
        int w = 0;
        int h = 0;
    };

    // 표시명 UTF-8 → 지연 부품(JKTextAtlas/JKResourceCache/백엔드/한글
    // 매니저)으로 배경·테두리·글자를 실은 텍스처 1장 렌더. 실패는 빈 항목을
    // 캐시해 매 프레임 재시도하지 않는다(배너 선례).
    SDL_Texture* TooltipTexture(const std::string& utf8, int* w, int* h);
    // [셸 2.0 S1] 라벨 텍스처 — 박스 없는 투명 배경 변형(표기명 캐시).
    SDL_Texture* LabelTexture(const std::string& utf8, int* w, int* h);
    // 둘의 본체 — boxed = 박스 배경·테두리(툴팁) / false = 투명(라벨).
    SDL_Texture* TextTexture(const std::string& utf8, int* w, int* h, bool boxed);
    // 본체 — 색까지 명시(툴팁/라벨/시계가 같은 렌더 경로를 공유).
    SDL_Texture* TextTextureEx(const std::string& utf8, int* w, int* h,
                               bool boxed, SDL_Color textColor);
    // [docs/106 §3 — 텍스트 색 토큰] 시계는 라벨과 다른 토큰(desktopClockText)을
    // 쓰지만 캐시 키는 같은 계열이어야 무효화가 한 곳에서 돈다 — 명시 색 변형.
    SDL_Texture* LabelTextureColored(const std::string& utf8, SDL_Color color,
                                     int* w, int* h);
    // 테마 세대 추적 — 색이 텍스처에 베이크된 캐시(라벨/툴팁/시계)는 세대가
    // 바뀌면 파괴한다(핫스왑 후 낡은 색 잔존 방지).
    unsigned themeGen_ = 0;
    void InvalidateThemeTextCaches();
    // 표면 출력 크기 추적 — 변화 시 런처 그리드 재계산(docs/106 §3).
    int lastOutW_ = 0;
    int lastOutH_ = 0;
    // 호버 중인 아이콘 셀 아래(바닥에 닿으면 위) 툴팁을 물리 픽셀로 렌더.
    // 반환 = 실제 그린 dst rect(물리 픽셀; 못 그리면 0x0 — (T2 fix r1) 동적
    // 드로잉 사건 판정을 Draw()가 반환값으로 한다).
    SDL_Rect DrawTooltip(SDL_Renderer* renderer, const LauncherIcon& icon);

    void ScanJkxApps();
    void ScanConsoleApps();
    void RelayoutLauncherIcons();
    SDL_Texture* LoadTextureScaled(const char* assetBase);

    ShellHost host_;
    std::vector<LauncherIcon> launcherIcons_;
    SDL_Texture* backgroundTexture_ = nullptr;
    // [docs/112] 데스크톱 위젯 — 바탕에 상주하는 자기갱신 패널(앱/아이콘 아님).
    struct DesktopWidget {
        std::string type;       // "clock" (v1)
        std::string anchor;     // "top-right" | "top-left" | "bottom-right"
        int dx = 20, dy = 20;   // 앵커로부터의 오프셋(논리 pt)
        int w = 220, h = 96;    // 논리 크기
        int lastMin = -1;       // 갱신 판정(1분)
        SDL_Texture* tex = nullptr;   // HH:MM
        int texW = 0, texH = 0;
        SDL_Texture* subTex = nullptr;  // 날짜/요일
        int subW = 0, subH = 0;
    };
    std::vector<DesktopWidget> desktopWidgets_;
    void LoadDesktopWidgets();
    SDL_Rect DesktopWidgetRect(const DesktopWidget& w, int logicalW,
                               int logicalH) const;
    SDL_Rect AnyWidgetRectLogical(int logicalW, int logicalH) const;

    // 우클릭 메뉴 상태(물리 픽셀).
    bool menuOpen_ = false;
    SDL_Rect menuRect_{0, 0, 0, 0};
    bool showDevApps_ = false;   // 개발자 앱 표시(state/desktop.json)
    int menuHover_ = -1;

    // 호버 상태: hoverIndex_는 최근 모션의 런처 히트 인덱스(-1 = 런처 밖).
    // 같은 아이콘에 kTooltipHoverDelayMs 이상 머무르면 hoverActive_가 서고
    // Draw()가 툴팁을 렌더한다. 텍스처 캐시와 렌더 지연 부품은 툴팁 전용 —
    // 서버의 승인 배너 부품(bannerAtlas_ 등)과 키·수명이 분리된다.
    static constexpr Uint32 kTooltipHoverDelayMs = 300;
    int hoverIndex_ = -1;
    Uint32 hoverStartMs_ = 0;
    bool hoverActive_ = false;
    // (T2 fix r1 NT2-1) 마지막 프레임의 툴팁 표기 — Draw()가 전이(off→on·
    // 자리 이동·on→off)를 판정해 onDynamicDraw로 흘린다. Draw 전용 상태
    // (서버 합성 스레드 — overlayDrewThisFrame_와 같은 스레드 규약).
    bool tooltipShownLast_ = false;
    SDL_Rect tooltipLastRect_{0, 0, 0, 0};
    // [셸 2.0 S4 — 시계 위젯] 바탕화면 우상단 큰 HH:MM — 분이 바뀔 때만
    // 텍스처 재렌더+onDynamicDraw 사운(합성 스레드 규약 — 툴팁 토큰 본보기).
    SDL_Texture* clockTex_ = nullptr;
    int clockMinute_ = -1;
    int clockW_ = 0;
    int clockH_ = 0;
    SDL_Rect clockLastRect_{0, 0, 0, 0};
    std::map<std::string, TooltipTex> tooltipTexs_;
    // 벡터 텍스트 지연 부품 = text/JKTextParts 번들(docs/106 §3 통합).
    jk::text::FontParts textParts_;
    jk::text::TextPng labelPngMaker_;   // [2026-11-28] 라벨/툴팁 런타임 래스터
};

} // namespace desktop
} // namespace jk

#endif // JKDESKTOPSHELL_H