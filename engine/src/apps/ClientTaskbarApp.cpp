// Desktop shell / taskbar client (docs/28). Registers the shell role right
// after connecting, renders one button per window from the server's
// WindowList snapshots, and sends WindowActivate on click.
#include <apps/ClientTaskbarApp.h>
#include <apps/JKAppDisplay.h>  // 표시명·아이콘 정본(docs/116 X6)
#ifdef __ANDROID__
#include <android/log.h>
#endif

#include "theme/JKTheme.h"
#include <text/JKTextParts.h>  // 벡터 텍스트 부품 번들(docs/106 §3)

#include <JKHangulManager.h>
#include <JKHangulUtil.h>
#include <JKResourceCache.h>
#include <JKImageLoader.h>
#include <JKSDLRenderBackend.h>
#include <JKTextAtlas.h>
#include <net/JKNet.h>
#include <cstdio>
#include <algorithm>
#include <map>
#include <cmath>
#include <thread>

namespace jk {

namespace {
// Bar/button geometry (logical points).
constexpr int kButtonHeight = 44;   // 셸 2.0 S2 — 바 56px(SendShellRegister 갱신).
constexpr int kTrayW = 90;          // [트레이 시계] 셀 최소 폭(우측 고정).
// [실측 원존 2026-11-16 "트레이 시계가 잘려 십분 단위가 안 보임"] 고정 90px에
// 글자 폭이 커지면(font_scale) 오른쪽이 클립된다 → 글자 폭 기반 동적 폭.
inline int TrayWidthPx() {
    const jk::text::CellMetrics m = jk::text::GetCellMetrics();
    return std::max(kTrayW, m.engW * 5 + 20);   // "HH:MM" 실폭 + 좌우 여백
}
constexpr int kButtonGap = 4;
constexpr int kBarMargin = 4;
constexpr int kButtonMaxWidth = 180;   // Windows-style cap
constexpr int kButtonMinWidth = 40;    // overflow floor (docs/28): 축소 하한
constexpr int kChipSize = 10;
constexpr int kChipPad = 6;

// [트레이·라벨 텍스처 미니 실장 — 2026-11-09 실측 원존: 자식 TextOutX가
// 전부 불발(빈 셀 원문) → 셸의 TextTexture 정확한 수형을 자식에 미니 실장.
// 벡터 폰트(ResolveDesktopFontPath — JKENGINE_FONT_DIR compile leg 원존)
// + 비트맵 폴백 — 문구별 1회 렌더 캐시(캐시는 프로세스 수명 소유 —
// 승인 배너 선례). 투명 배경.
struct MiniRenderKit {
    SDL_Renderer* r = nullptr;          // GetSurfaceRenderer() — OnInit 봉입.
    jk::text::FontParts parts;          // [docs/106 §3] 셸과 같은 부품 번들.
};
// [2026-11-28] 네비 라벨 픽셀(파일 스코프) — PNG를 읽어 두고 버튼이 참조.
struct NavLabelPixels {
    std::vector<uint8_t> rgba;
    int w = 0;
    int h = 0;
    bool loaded = false;
};
NavLabelPixels g_navLabels[4];

void LoadNavLabel(int idx, const char* key) {
    if (idx < 0 || idx > 3) return;
    jk::LoadedImage img;
    if (!jk::LoadImageFile(jk::ResolveAssetPath(std::string("assets/icons/") +
                                               key + ".png"), img)) {
        std::fprintf(stderr, "[taskbar] nav label missing: %s\n", key);
        return;
    }
    g_navLabels[idx].rgba = std::move(img.rgba);
    g_navLabels[idx].w = img.w;
    g_navLabels[idx].h = img.h;
    g_navLabels[idx].loaded = true;
}

// [2026-12-20 docs/116 X6] 창 버튼 앱 아이콘 — 런처 자산(launcher_<app>@1x.png)을
// 앱 키별 1회 로드·캐시(프로세스 수명). 실패 = 1회 로그 후 해시색 칩 폴백.
struct AppIconPixels {
    std::vector<uint8_t> rgba;
    int w = 0;
    int h = 0;
    bool loaded = false;
};
std::map<std::string, AppIconPixels>& AppIconCache() {
    static std::map<std::string, AppIconPixels> c;
    return c;
}
const AppIconPixels* GetAppIcon(const std::string& appKey) {
    if (appKey.empty()) return nullptr;
    auto& cache = AppIconCache();
    auto it = cache.find(appKey);
    if (it == cache.end()) {
        AppIconPixels px;
        const std::string base = jk::AppIconAssetBase(appKey);
        if (!base.empty()) {
            jk::LoadedImage img;
            if (jk::LoadImageFile(jk::ResolveAssetPath(base + "@1x.png"),
                                  img)) {
                px.rgba = std::move(img.rgba);
                px.w = img.w;
                px.h = img.h;
                px.loaded = px.w > 0 && px.h > 0 && !px.rgba.empty();
            } else {
                std::fprintf(stderr, "[taskbar] app icon missing: %s@1x.png\n",
                             base.c_str());
            }
        }
        it = cache.emplace(appKey, std::move(px)).first;
    }
    return it->second.loaded ? &it->second : nullptr;
}

// [2026-12-20 docs/116 X6] 창 버튼 한글 라벨 픽셀 — 런처 라벨 자산
// (label_<app>@1x.png)을 앱 키별 1회 로드·캐시. 자식 dc TextOutX 한글 경로가
// 폰에서 불성립하는 원존(네비 라벨도 같은 이유로 픽셀 blit) — 데스크톱과
// 동일한 라벨 자산을 blit해 두 플랫폼 공통으로 보이게 한다.
std::map<std::string, AppIconPixels>& AppLabelCache() {
    static std::map<std::string, AppIconPixels> c;
    return c;
}
const AppIconPixels* GetAppLabelPixels(const std::string& appKey) {
    if (appKey.empty()) return nullptr;
    std::string asset;
    if (appKey.rfind("terminal:", 0) == 0) asset = "label_terminal";
    else if (jk::AppDisplayTitleFor(appKey) != nullptr)
        asset = "label_" + appKey;
    else return nullptr;
    auto& cache = AppLabelCache();
    auto it = cache.find(asset);
    if (it == cache.end()) {
        AppIconPixels px;
        jk::LoadedImage img;
        if (jk::LoadImageFile(
                jk::ResolveAssetPath("assets/icons/" + asset + "@1x.png"),
                img)) {
            px.rgba = std::move(img.rgba);
            px.w = img.w;
            px.h = img.h;
            px.loaded = px.w > 0 && px.h > 0 && !px.rgba.empty();
        } else {
            std::fprintf(stderr, "[taskbar] app label missing: %s@1x.png\n",
                         asset.c_str());
        }
        it = cache.emplace(asset, std::move(px)).first;
    }
    return it->second.loaded ? &it->second : nullptr;
}

MiniRenderKit& MiniKit() {
    static MiniRenderKit k;
    return k;
}

// [수형 2026-11-11 — KSSM 부분집합(2350음절) 한계 우회] 아틀라스 = 유니코드
// 직행 — 자식 dc에 아틀라스를 장착해 DrawGlyph(cp) 로 KSSM 밖 한글(홈·최·정 등)
// 까지 렌더. 실패(폰트 부재) = 아틀라스 미장착 상태로 통과(평태 비트맵 경로 보존).
bool EnsureMiniAtlas(SDL_Renderer* r) {
    // [docs/106 §3 통합] 초기화 파라미터(셀 메트릭·폴백 체인) = 셸과 동일 번들.
    MiniRenderKit& k = MiniKit();
    if (!r) return false;
    k.r = r;
    return k.parts.Ensure(r);
}

// UTF-8 문자열 → 아틀라스 직행(압축 평활자)·중앙 정렬.
void DrawUnicodeCentered(JKDC& dc, const JKRect& rect, const std::string& utf8) {
    const jk::text::CellMetrics m = jk::text::GetCellMetrics();
    // 폭 계산(추정 — ASCII engW·그 외 hanW)
    int w = 0;
    for (size_t i = 0; i < utf8.size(); ) {
        const unsigned char c = static_cast<unsigned char>(utf8[i]);
        int len = (c < 0x80) ? 1 : (c >= 0xF0 ? 4 : (c >= 0xE0 ? 3 : 2));
        w += (len == 1) ? m.engW : m.hanW;
        i += static_cast<size_t>(len);
    }
    int x = rect.x + (rect.w - w) / 2;
    const int y = rect.y + (rect.h - static_cast<int>(m.cellH)) / 2;
    for (size_t i = 0; i < utf8.size(); ) {
        const unsigned char c = static_cast<unsigned char>(utf8[i]);
        uint32_t cp = c;
        int len = 1;
        if (c >= 0xF0) { cp = c & 0x07; len = 4; }
        else if (c >= 0xE0) { cp = c & 0x0F; len = 3; }
        else if (c >= 0xC0) { cp = c & 0x1F; len = 2; }
        for (int k = 1; k < len; ++k) cp = (cp << 6) | (utf8[i + k] & 0x3F);
        (void)dc.DrawUnicodeGlyph(JKPoint{ x, y }, cp, (len == 1) ? m.engW : m.hanW);
        x += (len == 1) ? m.engW : m.hanW;
        i += static_cast<size_t>(len);
    }
}
SDL_Texture* MiniTextTexture(SDL_Renderer* r, const std::string& utf8,
                             int* w, int* h) {
    static std::map<std::string, std::pair<SDL_Texture*, SDL_Point>> texs;
    // 테마 세대 무효화 — 라벨 색이 텍스처에 베이크되므로 프리셋 전환 시 파괴(docs/106 §3).
    static unsigned texGen = jk::theme::Generation();
    if (texGen != jk::theme::Generation()) {
        for (auto& kv : texs) {
            if (kv.second.first) SDL_DestroyTexture(kv.second.first);
        }
        texs.clear();
        texGen = jk::theme::Generation();
    }
    r = r ? r : MiniKit().r;
    *w = 0; *h = 0;
    auto it = texs.find(utf8);
    if (it != texs.end()) {
        *w = it->second.second.x;
        *h = it->second.second.y;
        return it->second.first;
    }
    MiniRenderKit& k = MiniKit();
    k.r = r;     // 재부팅(닫았다 다시 열기) 대비 — r의 최신 봉입.
    if (!r) return nullptr;
    (void)k.parts.Ensure(r);   // [docs/106 §3] 셸과 같은 부품 번들(1회)
    std::string kssm = jk::Utf8ToKssm(utf8.c_str());
    if (kssm.empty()) kssm = utf8;
    const JKPoint m = jk::JKDC::MeasureText(kssm.c_str());
    constexpr int pad = 3;
    const int texW = m.x + pad * 2;
    const int texH = (m.y > 0 ? m.y : 16) + pad * 2;
    if (!SDL_RenderTargetSupported(r)) return nullptr;
    SDL_Texture* tex = SDL_CreateTexture(r, SDL_PIXELFORMAT_RGBA8888,
                                         SDL_TEXTUREACCESS_TARGET,
                                         texW, texH);
    if (!tex) {
        std::fprintf(stderr, "[taskbar] mini texture create failed");
        return nullptr;
    }
    SDL_Texture* prev = SDL_GetRenderTarget(r);
    SDL_SetRenderTarget(r, tex);
    SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_BLEND);
    SDL_SetRenderDrawColor(r, 0, 0, 0, 0);
    SDL_RenderClear(r);
    jk::JKSDLRenderBackend backend(r);
    jk::JKDC dc(&backend);
    k.parts.AttachTo(dc);
    // 테마 토큰(태스크바 라벨 색) — 구 리터럴 235,235,240 대체.
    {
        const auto& th = jk::theme::current();
        dc.SetTextColor(th.taskbarTextNormal.r, th.taskbarTextNormal.g,
                        th.taskbarTextNormal.b);
    }
    dc.TextOut(JKPoint{pad, pad}, kssm.c_str());
    // [봉합 — 2026-11-09 실측] GetImage가 업로드 플러시 이전에 null을 주는
    // 셸 TextTexture의 재시도 패턴 승계(docs/63 §8) — 플러시 누락 = 빈
    // 텍스처(라벨 미표기 원존).
    if (k.parts.cache && k.parts.backend) k.parts.cache->FlushUploads(k.parts.backend.get());
    SDL_SetRenderTarget(r, prev);
    texs[utf8] = {tex, SDL_Point{texW, texH}};
    *w = texW; *h = texH;
    return tex;
}

// [S3 — 시계 셀 텍스트] HH:MM 24시(로컬).
std::string CurrentClockText() {
    time_t now = time(nullptr);
    tm lt{};
#ifdef _WIN32
    localtime_s(&lt, &now);
#else
    tm* pp = std::localtime(&now);
    if (pp) lt = *pp;
#endif
    char buf[8];
    std::snprintf(buf, sizeof(buf), "%02d:%02d", lt.tm_hour, lt.tm_min);
    return buf;
}

// FNV-1a title hash -> stable per-window chip color.
void TitleChipColor(const std::string& title, uint8_t& r, uint8_t& g, uint8_t& b) {
    uint32_t h = 2166136261u;
    for (char c : title) {
        h ^= static_cast<uint8_t>(c);
        h *= 16777619u;
    }
    r = static_cast<uint8_t>(96 + ((h >> 16) & 63));
    g = static_cast<uint8_t>(96 + ((h >> 8) & 63));
    b = static_cast<uint8_t>(96 + (h & 63));
}

// 네비 셀 지시 채널(스펙 §3 — 수단 통일 계약): :8091/talk POST 단발 —
// 라우터 exact 행("브라우저 뒤로"·"바탕화면으로"·"창 목록")이 소비한다.
// 워커 스레드 단발(detach) — UI 스레드 블록 금지. 실패 = 조용한 포기
// (콘솔 행 없음 — 컨트롤 앱/구두 폴백이 남는다).
void PostTalkAsync(const std::string& text) {
    std::thread([text] {
        if (!jk::net::Startup()) return;
        jk::net::Socket s = jk::net::ConnectTcp("127.0.0.1", 8091);
        if (s == jk::net::kInvalidSocket) return;
        jk::net::SetTimeouts(s, 5000);
        const std::string body = "{\"text\":\"" + text + "\"}";
        std::string req =
            "POST /talk HTTP/1.1\r\n"
            "Host: 127.0.0.1:8091\r\n"
            "Content-Type: application/json\r\n"
            "Connection: close\r\n"
            "Content-Length: " + std::to_string(body.size()) + "\r\n\r\n" + body;
        if (jk::net::Send(s, req.data(), static_cast<int>(req.size())) <= 0) {
            jk::net::Close(s);
            return;
        }
        char buf[256];
        (void)jk::net::Recv(s, buf, sizeof(buf));  // 1회 회신 폐기(단발 소화)
        jk::net::Close(s);
    }).detach();
}
} // namespace

ClientTaskbarApp::~ClientTaskbarApp() = default;

void ClientTaskbarApp::OnInit() {
    auto main = std::make_unique<TaskbarWindow>("Taskbar");
    main->SetWindowRect(JKRect{ 0, 0, 1280, 40 });
    main->SetAttrFlags(WA_CHROMELESS);

    // 네비 셀 3종(스펙 §4 — DeX 하단바 관례 순서: 뒤·홈·최근 — 좌측 고정).
    // 창 버튼 pool과 별개 — Relayout에서 스트립 폭만큼 창 버튼을 미끼친다.
    struct NavCell {
        const char* label;
        const char* say;
        TaskbarButton** dst;
        TaskbarButton::NavGlyph glyph;
    };
    const NavCell nav[] = {
        { "뒤",  "브라우저 뒤로",   &navBack_,    TaskbarButton::NavGlyph::Back },
        { "홈",  "바탕화면으로",    &navHome_,    TaskbarButton::NavGlyph::Home },
        { "최근", "창 목록",        &navRecents_, TaskbarButton::NavGlyph::Recents },
    };
    LoadNavLabel(0, "nav_back@1x");
    LoadNavLabel(1, "nav_home@1x");
    LoadNavLabel(2, "nav_recents@1x");
    LoadNavLabel(3, "nav_cleanup@1x");
    for (const NavCell& n : nav) {
        auto btn = std::make_unique<TaskbarButton>();
        btn->SetNavMode(true);
        btn->SetNavGlyph(n.glyph);  // 그림 계약 = 역할(docs/106 §3)
        btn->SetText(n.label);
        TaskbarButton* raw = btn.get();
        static const int kIdxByGlyph[6] = {-1, 0, 1, 2, 3, -1};
        const int gi = kIdxByGlyph[static_cast<int>(n.glyph)];
        if (gi >= 0 && g_navLabels[gi].loaded)
            raw->SetLabelPixels(&g_navLabels[gi].rgba, g_navLabels[gi].w,
                                g_navLabels[gi].h);
        const char* say = n.say;
        raw->SetOnClickWindow([say](uint32_t, bool) {
            PostTalkAsync(say);
        });
        main->AddControl(std::move(btn));
        *n.dst = raw;
    }
    {
        // [S5 정리 셀] 창 배치 저장 서버 도구 위임(save_layout 라우터 재용).
        auto btn = std::make_unique<TaskbarButton>();
        btn->SetNavMode(true);
        btn->SetText("정리");
        btn->SetNavGlyph(TaskbarButton::NavGlyph::Cleanup);
        cleanupCell_ = btn.get();
        if (g_navLabels[3].loaded)
            cleanupCell_->SetLabelPixels(&g_navLabels[3].rgba, g_navLabels[3].w,
                                         g_navLabels[3].h);
        cleanupCell_->SetOnClickWindow([](uint32_t, bool) {
            PostTalkAsync("창 정리해줘");
        });
        main->AddControl(std::move(btn));
    }
    {
        // [트레이 시계 셀 — 사용자 결정 원존] HH:MM — Timer 틱마다 갱신.
        auto btn = std::make_unique<TaskbarButton>();
        btn->SetNavMode(true);
        btn->SetText(CurrentClockText());
        btn->SetNavGlyph(TaskbarButton::NavGlyph::Clock);
        clockCell_ = btn.get();
        // [2026-11-16 사용자 판정] 트레이 시계를 누르면 **시계 앱**이 열린다
        // (데스크톱 우상단 대형 시계 위젯은 제거 — 중복 표면 소각).
        clockCell_->SetOnClickWindow([](uint32_t, bool) {
            PostTalkAsync("시계 켜줘");
        });
        main->AddControl(std::move(btn));
    }
    SetTimerInterval(10000);  // [트레이] 시계 갱신(1분 해상도·10초 틱).
    MiniKit().r = GetSurfaceRenderer();  // 자식 텍스처 대상(표면 렌더러).
    // [2026-11-09 정산] 중복 정리 셀·폐기 주석 소각(파이썬 편집 적중 2회 원존
    // — 첫 적용은 커밋 미포함 상태로 파일에 남았던 실측).

    // Button pool (WindowListPayload caps at 32 windows).
    for (size_t i = 0; i < 32; ++i) {
        auto btn = std::make_unique<TaskbarButton>();
        btn->SetOnClickWindow([this](uint32_t surfaceId, bool wasActive) {
            jk::client::JKClientSurface* surface = Surface();
            if (!surface) return;
            if (wasActive) {
                surface->SendWindowMinimizeToggle(surfaceId);
            } else {
                surface->SendWindowActivate(surfaceId);
            }
        });
        btn->Hide();
        TaskbarButton* raw = btn.get();
        main->AddControl(std::move(btn));
        buttons_.push_back(raw);
    }

    SetMainWindow(std::move(main));

    // Claim the shell role: bottom edge, 40pt requested thickness. The
    // server acks (accepted/denied) and replies with an initial WindowList
    // snapshot; the shell layer goes topmost from here on.
    jk::client::JKClientSurface* surface = Surface();
    if (!surface || !surface->SendShellRegister(0 /*bottom*/, 56)) {
        std::fprintf(stderr, "[taskbar] SendShellRegister failed\n");
        std::fflush(stderr);
    }
}

void ClientTaskbarApp::OnClose() {
}

bool ClientTaskbarApp::PreProcessMessage(const JKEvent& ev) {
    if (ev.type == JKEventType::WindowListChanged) {
        RefreshWindowList();
        return true;
    }
    if (ev.type == JKEventType::Timer) {
        // [트레이] 시계 텍스트 갱신(10초 틱 — 1분 해상도). UI 스레드 전처리.
        if (clockCell_ && clockCell_->IsVisible()) {
            clockCell_->SetText(CurrentClockText());
            JKWindow* win = GetMainWindow();
            if (win) win->Invalidate();
        }
        return true;
    }

    // Docking resize: the server reshapes the bar to the desktop width —
    // re-flow the buttons into the new client rect.
    if (ev.type == JKEventType::SizeChanged) {
        Relayout();
        return true;
    }
    return true;
}

void ClientTaskbarApp::RefreshWindowList() {
    jk::client::JKClientSurface* surface = Surface();
    if (!surface || !surface->GetWindowList(windows_)) {
        return;
    }

    const size_t count = std::min(windows_.size(), buttons_.size());
    for (size_t i = 0; i < buttons_.size(); ++i) {
        TaskbarButton* btn = buttons_[i];
        if (i < count) {
            const auto& w = windows_[i];
            // [2026-12-20 docs/116 X6] 앱 키 → 한국어 표시명. 서버가 앱 키를
            // 모르는 창은 창 제목 역조회(표시명 표)로 보완, 최종 폴백 = 창 제목.
            std::string appKey = w.app;
            if (appKey.empty()) appKey = jk::AppKeyForDisplayTitle(w.title);
            std::string label = w.title;
            if (!appKey.empty()) {
                const char* dt = jk::AppDisplayTitleFor(appKey);
                if (dt != nullptr) label = dt;
                else if (appKey.rfind("terminal:", 0) == 0) label = "터미널";
            }
            btn->Bind(w.surfaceId, label,
                      (w.flags & 0x1u) != 0,   // ipc::kShellWindowActive
                      (w.flags & 0x2u) != 0,   // ipc::kShellWindowMinimized
                      appKey);
            const AppIconPixels* lbl = GetAppLabelPixels(appKey);
            btn->SetLabelPixels(lbl ? &lbl->rgba : nullptr,
                                lbl ? lbl->w : 0, lbl ? lbl->h : 0);
            btn->Show();
        } else {
            btn->Hide();
        }
    }
    Relayout();
}

// Overflow rule (docs/28, 최소 너비 보장형 동적 축소): split the available
// width across buttons, cap at kButtonMaxWidth, never below kButtonMinWidth.
// Titles wider than the button are simply clipped by TextOutX.
// 창 개수 무관 항상 보이는 네비 스트립 폭(뒤·홈·최근 — DeX 하단바 관례).
void ClientTaskbarApp::Relayout() {
    JKWindow* win = GetMainWindow();
    if (!win) return;
    const JKRect client = win->GetClientRect();

    constexpr int kNavW = 44;
    constexpr int kNavCount = 3;
    const int navStrip = kNavW * kNavCount + kButtonGap * (kNavCount - 1);

    // 네비 셀 — 좌측 뒤·홈·최근, 그 옆 정리(S5), 우측 끝 시계(S3).
    int x = kBarMargin;
    const int y = std::max(0, (client.h - kButtonHeight) / 2);
    TaskbarButton* navs[] = { navBack_, navHome_, navRecents_ };
    for (TaskbarButton* nav : navs) {
        if (nav) {
            nav->SetRect(JKRect{ x, y, kNavW, kButtonHeight });
            nav->Show();
        }
        x += kNavW + kButtonGap;
    }
    if (cleanupCell_) {
        cleanupCell_->SetRect(JKRect{ x, y, kNavW, kButtonHeight });
        cleanupCell_->Show();
        x += kNavW + kButtonGap;
    }
    // [트레이] 우측 고정 — 시계(텍스트 중앙 — 나비 글리프 계열과 경계 분리).
    const int trayW = TrayWidthPx();
    const int trayLeft = client.w - kBarMargin - trayW;
    if (clockCell_) {
        clockCell_->SetRect(JKRect{ trayLeft, y, trayW, kButtonHeight });
        clockCell_->Show();
    }
    // 창 버튼 — 시계를 피해 배치.
    // [P0 수형 — docs/106 §1-1 검증 확정] 1판 avail 산식이 정리 셀(44px)과
    // 시작 x를 누락해 겹침 = 52-r px(창 6개@1280 = 시계 앞 36px 가림 실측).
    // 계약 = 실제 커서 x에서 트레이 좌단까지의 폭만 소비 + 배치 클램프.

    // [2026-11-24 감사 봉합] 종전엔 '현재 보이는 버튼'만 세어서, 오버플로로
    // 숨겨진 버튼은 창이 줄어도 **영원히 숨은 채**였다(창이 사라진 것처럼 보임).
    // 후보 = 창이 있는 버튼 전부 → 먼저 전부 표시한 뒤 넘치는 것만 숨긴다.
    for (TaskbarButton* btn : buttons_) {
        if (btn->HasWindow()) btn->Show();
    }
    size_t count = 0;
    for (TaskbarButton* btn : buttons_) {
        if (btn->HasWindow()) ++count;
    }
    if (count == 0) {
        for (TaskbarButton* btn : buttons_) btn->Hide();
        win->Invalidate();
        return;
    }

    const int avail = trayLeft - kButtonGap - x
                      - kButtonGap * static_cast<int>(count - 1);
    int btnW = avail / static_cast<int>(count);
    btnW = std::max(kButtonMinWidth, std::min(kButtonMaxWidth, btnW));

    for (TaskbarButton* btn : buttons_) {
        if (!btn->HasWindow()) { btn->Hide(); continue; }
        if (x + btnW > trayLeft - kButtonGap) {   // 클램프 — 트레이 침범 금지
            btn->Hide();                          // 자리 없음 = 정직 숨김
            continue;
        }
        btn->SetRect(JKRect{ x, y, btnW, kButtonHeight });
        x += btnW + kButtonGap;
    }
    win->Invalidate();
}

// --- TaskbarButton -------------------------------------------------------

void TaskbarButton::Bind(uint32_t surfaceId, const std::string& title,
                         bool active, bool minimized,
                         const std::string& appKey) {
    surfaceId_ = surfaceId;
    active_ = active;
    minimized_ = minimized;
    appKey_ = appKey;
    SetText(title);
}

void TaskbarButton::OnClick() {
    if (onClickWindow_) {
        onClickWindow_(surfaceId_, active_);
    }
}

void TaskbarButton::OnPaintClient(JKDC& dc) {
    const JKRect client = GetScreenClientRect();
    if (client.IsEmpty()) return;

    // 네비 셀(스펙 §4) — 의미 그림(관례 글리프)+소형 라벨: 뒤=◀(좌향 삼각형
    // 세로 절단 스윕), 홈=◯(Android HOME 관례 동형 원), 최근=겹쳐린 두 창
    // (Recents 관례). 라벨 = 셀 하단 한글(그림 만으로 의미가 끊기지 않게 —
    // 사용자 원존 "그림도 없고 설명도 없고 → 의미 있게 그려주세요").
    if (navMode_) {
        const auto& t = jk::theme::current();
        // [2026-11-20 사용자 "무엇보다 안 이뻐요"] 시계 셀은 버튼 테두리를 빼서
        // 시스템 트레이 시계처럼 보이게 한다(네비 셀만 테두리 유지).
        if (GetNavGlyph() != NavGlyph::Clock) {
            dc.SetColor(t.taskbarBorderActive.r, t.taskbarBorderActive.g,
                        t.taskbarBorderActive.b, 255);
            dc.DrawRect(client);
        }
        dc.SetColor(t.taskbarTextActive.r, t.taskbarTextActive.g,
                    t.taskbarTextActive.b, 255);
        dc.SetTextColor(t.taskbarTextActive.r, t.taskbarTextActive.g,
                        t.taskbarTextActive.b);
        const int cx = client.x + client.w / 2;
        // [2026-11-28] 픽셀 라벨이 있으면 글리프를 조금 위로(겹침 방지).
        const int cy = client.y + (client.h - 14) / 2 + 2 -
                       (labelPixels_ ? 7 : 0);
        const std::string& label = GetText();
        // [docs/106 §3] 그림 분기 = 역할(enum) — 표시 문자열 분기를 소각
        // (문구 변경 시 그림 퇴화·"HH:MM" 형태 오판 위험).
        switch (GetNavGlyph()) {
        case NavGlyph::Back:
            // ◀ — 세로 1px 절단 스윕(왼쪽 끝=끝점·오른쪽 끝=만폭).
            for (int j = 0; j < 10; ++j) {
                const int half = 6 * j / 10;
                dc.FillRect(JKRect{ cx - 6 + j, cy - half, 1, half * 2 + 1 });
            }
            break;
        case NavGlyph::Home:
            // ◯ — Android HOME 관례 동형(수평 절단 스윕 원).
            for (int dy = -5; dy <= 5; ++dy) {
                const int w2 = static_cast<int>(
                    std::lround(std::sqrt(25.0 - dy * dy)));
                dc.FillRect(JKRect{ cx - w2, cy + dy, w2 * 2, 1 });
            }
            break;
        case NavGlyph::Recents:
            // ▤ — Recents 관례 동형(겹쳐진 두 창 외곽선).
            dc.DrawRect(JKRect{ cx - 7, cy - 7, 10, 10 });
            dc.DrawRect(JKRect{ cx - 3, cy - 3, 10, 10 });
            break;
        case NavGlyph::Cleanup:
            // ‖ — 정렬(창 배치 save_layout) 기호(두 수직 바).
            dc.FillRect(JKRect{ cx - 5, cy - 6, 3, 12 });
            dc.FillRect(JKRect{ cx + 2, cy - 6, 3, 12 });
            break;
        case NavGlyph::Clock: {
            // [2026-11-16 사용자 판정 2차 "트레이 시계에 글자 안 보임"] 자식은
            // 소프트웨어 렌더러라 **미니 아틀라스(렌더 타겟 텍스처) 경로가 화면에
            // 도달하지 않는다**(이 파일 540행 주석의 실측 그대로). 시계 셀은 dc
            // 직접 그리기(TextOutX)만 사용 — 7세그 폐기, 자릿수 잘림 없음.
            const jk::text::CellMetrics cm2 = jk::text::GetCellMetrics();
            const int tw = static_cast<int>(label.size()) * static_cast<int>(cm2.engW);
            const JKRect box{ client.x + std::max(2, (client.w - tw) / 2),
                              client.y, std::max(tw, 1), client.h };
            dc.TextOutX(box, label.c_str(), ADJ_YCENTER, false);
            return;
        }
        case NavGlyph::None:
            break;
        }
        if (labelPixels_ && labelPixW_ > 0 && labelPixH_ > 0) {
            // 셀 폭/높이에 맞춰 축소(최근접) — 원본 22px는 셀을 넘는다.
            int dh = std::min(labelPixH_,
                              std::max(8, static_cast<int>(client.h * 0.30f)));
            int dw = std::max(1, labelPixW_ * dh / labelPixH_);
            if (dw > client.w - 6) {   // 폭 우선 클램프
                dw = client.w - 6;
                dh = std::max(6, labelPixH_ * dw / labelPixW_);
            }
            const int lx = client.x + (client.w - dw) / 2;
            const int ly = client.y + client.h - dh - 4;
            const std::vector<uint8_t>& px = *labelPixels_;
            for (int y = 0; y < dh; ++y) {
                for (int x = 0; x < dw; ++x) {
                    const int sy = y * labelPixH_ / dh;
                    const int sx = x * labelPixW_ / dw;
                    const size_t o =
                        (static_cast<size_t>(sy) * labelPixW_ + sx) * 4;
                    if (o + 3 >= px.size() || px[o + 3] < 96) continue;
                    dc.SetColor(px[o], px[o + 1], px[o + 2], 255);
                    dc.FillRect(JKRect{ lx + x, ly + y, 1, 1 });
                }
            }
            return;
        }
        // 소형 라벨(셀 하단) — 직접 dc 텍스트(TextOutX).
        // [원존 정정 2026-11-11] "미니 텍스처가 불발"로 보였던 증거는 **스텔이 APK**
        // 였다(이후 클러 프로베원으로 폐기) — 자식은 소프트웨어 렌더러라
        // 렌더 타갓 텍스처(미니 킷)가 안되는 것이고, dc 직접 그리기는
        // 상종 국소이다. 라벨 밴드 = 셀 메트릭(cellH — font_scale 승계).
        const jk::text::CellMetrics cm = jk::text::GetCellMetrics();
        const JKRect textRect{ client.x, client.y + client.h
                                   - static_cast<int>(cm.cellH) - 1,
                               client.w, static_cast<int>(cm.cellH) };
        {
            // [수형] 아틀라스 유니코드 직행 우선(KSSM 부분집합 한계 우회)·
            // 실패 시 기존 KSSM/비트맵 경로 평태 보존.
            if (MiniKit().r && EnsureMiniAtlas(MiniKit().r)) {
                MiniKit().parts.AttachTo(dc);
                DrawUnicodeCentered(dc, textRect, label);
            } else {
                const std::string kssm = Utf8ToKssm(label.c_str());
                dc.TextOutX(textRect,
                            kssm.empty() ? label.c_str() : kssm.c_str(),
                            ADJ_YCENTER, false);
            }
        }
        return;
    }

    // Variant faces (docs/28): active = light + white border,
    // minimized = dark + dim text, normal = mid grey.
    // colors: jk::theme::current() (P2) — 값 불변 토큰화.
    const auto& t = jk::theme::current();
    uint8_t fr, fg, fb, tr, tg, tb;
    if (active_) {
        fr = t.taskbarFaceActive.r; fg = t.taskbarFaceActive.g; fb = t.taskbarFaceActive.b;
        tr = t.taskbarTextActive.r; tg = t.taskbarTextActive.g; tb = t.taskbarTextActive.b;
    } else if (minimized_) {
        fr = t.taskbarFaceMinimized.r; fg = t.taskbarFaceMinimized.g; fb = t.taskbarFaceMinimized.b;
        tr = t.taskbarTextMinimized.r; tg = t.taskbarTextMinimized.g; tb = t.taskbarTextMinimized.b;
    } else {
        fr = t.taskbarFaceNormal.r; fg = t.taskbarFaceNormal.g; fb = t.taskbarFaceNormal.b;
        tr = t.taskbarTextNormal.r; tg = t.taskbarTextNormal.g; tb = t.taskbarTextNormal.b;
    }
    dc.SetColor(fr, fg, fb, 255);
    dc.FillRect(client);
    const SDL_Color& border = active_ ? t.taskbarBorderActive : t.taskbarBorderInactive;
    dc.SetColor(border.r, border.g, border.b, 255);
    dc.DrawRect(client);

    // [2026-12-20 docs/116 X6] 앱 아이콘 + 한국어 표시명 — 아이콘을 모르면
    // 기존 해시색 칩 + 창 제목 폴백(정직 열화).
    const std::string& title = GetText();
    const AppIconPixels* icon = GetAppIcon(appKey_);
    int textX = client.x;
    int textRightPad = 0;
    if (icon != nullptr) {
        constexpr int kIconSize = 28;
        const int size = std::min(kIconSize,
                                  std::min(client.h - 4, client.w - 4));
        const bool showText = client.w >= 8 + kIconSize + 6 + 24;
        int ix = client.x + 8;
        if (!showText) ix = client.x + (client.w - size) / 2;
        const int iy = client.y + (client.h - size) / 2;
        if (size > 0) {
            for (int y = 0; y < size; ++y) {
                const int sy = y * icon->h / size;
                for (int x = 0; x < size; ++x) {
                    const int sx = x * icon->w / size;
                    const size_t o =
                        (static_cast<size_t>(sy) * static_cast<size_t>(icon->w) +
                         static_cast<size_t>(sx)) * 4;
                    if (o + 3 >= icon->rgba.size() ||
                        icon->rgba[o + 3] < 96)
                        continue;
                    dc.SetColor(icon->rgba[o], icon->rgba[o + 1],
                                icon->rgba[o + 2], 255);
                    dc.FillRect(JKRect{ ix + x, iy + y, 1, 1 });
                }
            }
        }
        if (!showText) return;  // 좁은 버튼 = 아이콘 전용(오버플로 하한)
        textX = ix + size + 6;
        textRightPad = 6;
    } else {
        // Title hash-color chip (unknown app fallback).
        uint8_t cr = 0, cg = 0, cb = 0;
        TitleChipColor(title, cr, cg, cb);
        dc.SetColor(cr, cg, cb, 255);
        const JKRect chip{ client.x + kChipPad,
                           client.y + (client.h - kChipSize) / 2,
                           kChipSize, kChipSize };
        dc.FillRect(chip);
        textX = client.x + kChipPad * 2 + kChipSize;
    }

    // Label — [2026-12-20 X6] 앱 키가 해석되면 런처 라벨 자산 픽셀 blit
    // (폰·데스크톱 공통 성립 경로), 아니면 기존 TextOutX 폴백.
    const JKRect textRect{ textX, client.y,
                           client.x + client.w - textX - textRightPad,
                           client.h };
    if (labelPixels_ && labelPixW_ > 0 && labelPixH_ > 0 && textRect.w > 0) {
        int dh = std::min(labelPixH_,
                          std::max(8, static_cast<int>(client.h * 0.40f)));
        int dw = std::max(1, labelPixW_ * dh / labelPixH_);
        if (dw > textRect.w) {
            dw = textRect.w;
            dh = std::max(6, labelPixH_ * dw / labelPixW_);
        }
        const int lx = textRect.x;
        const int ly = client.y + (client.h - dh) / 2;
        const std::vector<uint8_t>& px = *labelPixels_;
        for (int y = 0; y < dh; ++y) {
            const int sy = y * labelPixH_ / dh;
            for (int x = 0; x < dw; ++x) {
                const int sx = x * labelPixW_ / dw;
                const size_t o =
                    (static_cast<size_t>(sy) * static_cast<size_t>(labelPixW_) +
                     static_cast<size_t>(sx)) * 4;
                if (o + 3 >= px.size() || px[o + 3] < 96) continue;
                dc.SetColor(px[o], px[o + 1], px[o + 2], 255);
                dc.FillRect(JKRect{ lx + x, ly + y, 1, 1 });
            }
        }
    } else if (!title.empty() && textRect.w > 0) {
        dc.SetTextColor(tr, tg, tb);
        dc.TextOutX(textRect, Utf8ToKssm(title.c_str()).c_str(),
                    ADJ_YCENTER, false);
    }
}

// --- TaskbarWindow -------------------------------------------------------

void ClientTaskbarApp::TaskbarWindow::OnPaintClient(JKDC& dc) {
    const JKRect client = GetScreenClientRect();
    const auto& t = jk::theme::current();
    dc.SetColor(t.taskbarBg.r, t.taskbarBg.g, t.taskbarBg.b, 255);
    dc.FillRect(client);
    for (const auto& child : GetChildren()) {
        if (child->IsVisible()) {
            child->PaintClient(dc);
        }
    }
}

} // namespace jk
