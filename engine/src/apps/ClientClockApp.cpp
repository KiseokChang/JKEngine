// 시계 앱 (2026-11-16 사용자 판정: "트레이 시계를 클릭하면 뜨는 앱").
// 데스크톱 우상단 대형 시계 위젯을 없애고 시간 표시를 앱 창 하나로 모은다.
// 서버 도구 접촉 0 — 시간·날짜만 그리는 순수 클라이언트.
#include <apps/ClientClockApp.h>
#include <JKTextAtlas.h>  // ScaleUiPx/ScaleUiPxF — 화면 배율(docs/130 §7)
#include <text/JKImGuiFont.h>  // ImGui 한글 폰트 정본

#include <client/JKClientSurface.h>
#include <imgui_impl_jkwindow.h>
#include "theme/JKThemeImGui.h"
#include <JKWindow.h>
#include <SDL.h>

#include <cstdio>
#include <ctime>
#include <chrono>
#include <algorithm>
#include <JKSoundManager.h>

namespace jk {
namespace {
// 루트 = 테마 클리어색(뒤가 흰색으로 번쩍이지 않게 — shot/notify 동형).
class ClockRoot : public JKWindow {
public:
    explicit ClockRoot(const std::string& title) : JKWindow(title) {}
    void OnPaintClient(JKDC& dc) override {
        const JKRect client = GetClientRect();
        const auto& t = jk::theme::current();
        dc.SetColor(t.appClearBg.r, t.appClearBg.g, t.appClearBg.b, 255);
        dc.FillRect(client);
    }
};
} // namespace

ClientClockApp::~ClientClockApp() = default;

void ClientClockApp::OnInit() {
    auto main = std::make_unique<ClockRoot>("시계");
    main->SetWindowRect(JKRect{ 0, 0, jk::text::ScaleUiPx(420),
                                   jk::text::ScaleUiPx(260) });
    main->SetAttrFlags(WA_CHROMELESS);
    SetMainWindow(std::move(main));

    SetTimerInterval(200);   // 초 경계 감지용 — 1초 미만이면 충분

    ImGui::CreateContext();
    jk::theme::ApplyImGuiTheme();
    ImGui::GetIO().IniFilename = nullptr;
    ImGuiIO& io = ImGui::GetIO();
    (void)jk::text::AddImGuiKoreanFont(io.Fonts);
}

void ClientClockApp::OnClose() {
    if (imguiReady_) {
        ImGui_ImplJKWindow_Shutdown();
        ImGui::DestroyContext();
        imguiReady_ = false;
    }
}

void ClientClockApp::OnThemeChanged() {
    if (imguiReady_) jk::theme::ApplyImGuiTheme();
    frameDirty_ = true;
}

bool ClientClockApp::PreProcessMessage(const JKEvent& ev) {
    ImGui_ImplJKWindow_ProcessJKEvent(ev);
    return true;
}

void ClientClockApp::OnFrameCommitted() { frameDirty_ = false; }

void ClientClockApp::BuildUi(int w, int h) {
    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(ImVec2(static_cast<float>(w), static_cast<float>(h)));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    const ImGuiWindowFlags flags =
        ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
        ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoScrollbar |
        ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoSavedSettings;
    if (!ImGui::Begin("##clock", nullptr, flags)) {
        ImGui::End();
        ImGui::PopStyleVar(2);
        return;
    }
    const auto& t = jk::theme::current();
    const float pad = jk::text::ScaleUiPxF(14.0f);
    const float gap = jk::text::ScaleUiPxF(8.0f);
    const float btnH = jk::text::ScaleUiPxF(40.0f);
    // [2026-12-20] 비활성 탭 면 = 표면에서 파생(light/classic에서 widgetFace가
    // 표면과 같아 버튼이 안 보이는 것 방지) + 1px 테두리.
    const bool darkBg = (t.windowClientBg.r + t.windowClientBg.g +
                         t.windowClientBg.b) < 384;
    const SDL_Color tabFill = darkBg ? theme::Lighten(t.windowClientBg, 0.10f)
                                     : theme::Lighten(t.windowClientBg, -0.07f);
    const SDL_Color tabBorder = theme::Lighten(tabFill, darkBg ? 0.18f : -0.20f);
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.0f);
    ImGui::PushStyleColor(ImGuiCol_Border, theme::ToImVec4(tabBorder));

    // [2026-12-20 폰 육안 검토] 탭 3종 — 활성 표시를 대괄호 문자열("[시계]")
    // 에서 선택 토큰 스타일로 교체(문구가 상태에 따라 바뀌는 불합리 소각).
    static const char* kTabs[3] = { "시계", "타이머", "스톱워치" };
    float tx = pad;
    for (int i = 0; i < 3; ++i) {
        const bool active = tab_ == i;
        const ImVec2 tsz = ImGui::CalcTextSize(kTabs[i]);
        const float bw = tsz.x + jk::text::ScaleUiPxF(28.0f);
        const SDL_Color fill = active ? t.selectionBg : tabFill;
        const SDL_Color fg = active ? t.selectionText : t.widgetText;
        ImGui::SetCursorScreenPos(ImVec2(tx, pad));
        ImGui::PushID(i);
        ImGui::PushStyleColor(ImGuiCol_Button,
                              IM_COL32(fill.r, fill.g, fill.b, 255));
        ImGui::PushStyleColor(
            ImGuiCol_ButtonHovered,
            theme::ToImVec4(theme::Lighten(fill, 0.10f)));
        ImGui::PushStyleColor(
            ImGuiCol_ButtonActive,
            theme::ToImVec4(theme::Lighten(fill, -0.12f)));
        ImGui::PushStyleColor(ImGuiCol_Text,
                              IM_COL32(fg.r, fg.g, fg.b, 255));
        if (ImGui::Button(kTabs[i], ImVec2(bw, btnH))) {
            tab_ = i;
            frameDirty_ = true;
        }
        ImGui::PopStyleColor(4);
        ImGui::PopID();
        tx += bw + gap;
    }
    const float contentTop = pad + btnH + gap;
    ImGui::SetCursorScreenPos(ImVec2(pad, contentTop));
    if (tab_ == 1) {
        BuildTimerTab(w);
        ImGui::PopStyleColor(1);
        ImGui::PopStyleVar(1);
        ImGui::End();
        ImGui::PopStyleVar(2);
        return;
    }
    if (tab_ == 2) {
        BuildStopwatchTab(w);
        ImGui::PopStyleColor(1);
        ImGui::PopStyleVar(1);
        ImGui::End();
        ImGui::PopStyleVar(2);
        return;
    }

    time_t now = time(nullptr);
    tm lt{};
#ifdef _WIN32
    localtime_s(&lt, &now);
#else
    tm* pp = std::localtime(&now);
    if (pp) lt = *pp;
#endif

    // [2026-12-20 폰 육안 검토] 큰 시간이 창 오른쪽에서 잘림(SetWindowFontScale
    // + 엉뚱한 x 산식) — 폰트 실측으로 폭·높이에 맞춰 자동 스케일·중앙 정렬.
    char hhBuf[8];
    std::snprintf(hhBuf, sizeof(hhBuf), "%02d:%02d", lt.tm_hour, lt.tm_min);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImFont* font = ImGui::GetFont();
    const float baseFs = ImGui::GetFontSize();
    const ImVec2 unit = font->CalcTextSizeA(baseFs, FLT_MAX, 0.0f, hhBuf);
    const float availW = static_cast<float>(w) - pad * 2.0f;
    const float availH = static_cast<float>(h) - contentTop - pad;
    const float scale = std::min(availW / std::max(unit.x, 1.0f),
                                 (availH * 0.58f) / std::max(unit.y, 1.0f));
    const float bigFs = baseFs * std::max(1.0f, scale);
    const ImVec2 bigSz = font->CalcTextSizeA(bigFs, FLT_MAX, 0.0f, hhBuf);
    const float bigY = contentTop + std::max(0.0f, (availH - bigSz.y) * 0.30f);
    dl->AddText(font, bigFs, ImVec2((w - bigSz.x) * 0.5f, bigY),
                IM_COL32(t.widgetText.r, t.widgetText.g, t.widgetText.b, 255),
                hhBuf);

    static const char* kWeek[] = { "일", "월", "화", "수", "목", "금", "토" };
    char date[64];
    std::snprintf(date, sizeof(date), "%d년 %d월 %d일 (%s)",
                  lt.tm_year + 1900, lt.tm_mon + 1, lt.tm_mday,
                  kWeek[(lt.tm_wday + 7) % 7]);
    const ImVec2 dsz = ImGui::CalcTextSize(date);
    const float dateY = bigY + bigSz.y + gap;
    dl->AddText(font, baseFs, ImVec2((w - dsz.x) * 0.5f, dateY),
                IM_COL32(t.widgetText.r, t.widgetText.g, t.widgetText.b, 255),
                date);

    char sec[16];
    std::snprintf(sec, sizeof(sec), "%02d초", lt.tm_sec);
    const ImVec2 ssz = ImGui::CalcTextSize(sec);
    dl->AddText(font, baseFs,
                ImVec2((w - ssz.x) * 0.5f, dateY + dsz.y + gap * 0.5f),
                IM_COL32(t.widgetText.r, t.widgetText.g, t.widgetText.b, 160),
                sec);

    ImGui::PopStyleColor(1);
    ImGui::PopStyleVar(1);
    ImGui::End();
    ImGui::PopStyleVar(2);
}

namespace {
long long NowEpochMs() {
    return static_cast<long long>(
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::system_clock::now().time_since_epoch())
            .count());
}
std::string FmtMmSs(long long ms) {
    if (ms < 0) ms = 0;
    const long long total = ms / 1000;
    char b[16];
    std::snprintf(b, sizeof(b), "%02lld:%02lld", total / 60, total % 60);
    return std::string(b);
}
} // namespace

// 타이머 — 분 설정 + 시작/일시정지/초기화, 0이 되면 안내(삑).
void ClientClockApp::BuildTimerTab(int w) {
    ImGui::PushFont(nullptr);
    ImGui::SetWindowFontScale(2.0f);
    long long remain;
    if (timerRunning_) {
        remain = timerEndMs_ - NowEpochMs();
        if (remain <= 0) {                 // 종료
            timerRunning_ = false;
            remain = 0;
            timerRemainMs_ = 0;
            JKSoundManager::GetInstance().PlaySFX("button_click");
            ImGui::TextUnformatted("시간 종료!");
        } else {
            ImGui::TextUnformatted(FmtMmSs(remain).c_str());
        }
    } else {
        remain = timerRemainMs_ > 0 ? timerRemainMs_ : timerMin_ * 60000LL;
        ImGui::TextUnformatted(FmtMmSs(remain).c_str());
    }
    ImGui::SetWindowFontScale(1.0f);
    ImGui::PopFont();

    if (!timerRunning_) {
        if (ImGui::Button("-5분")) { timerMin_ = std::max(1, timerMin_ - 5); timerRemainMs_ = 0; }
        ImGui::SameLine();
        if (ImGui::Button("+5분")) { timerMin_ = std::min(60, timerMin_ + 5); timerRemainMs_ = 0; }
        ImGui::SameLine();
        if (ImGui::Button("시작")) {
            const long long base = timerRemainMs_ > 0 ? timerRemainMs_ : timerMin_ * 60000LL;
            timerEndMs_ = NowEpochMs() + base;
            timerRunning_ = true;
        }
        if (timerRemainMs_ > 0) {
            ImGui::SameLine();
            if (ImGui::Button("초기화")) timerRemainMs_ = 0;
        }
    } else {
        if (ImGui::Button("일시정지")) {
            timerRemainMs_ = std::max<long long>(0, timerEndMs_ - NowEpochMs());
            timerRunning_ = false;
        }
        ImGui::SameLine();
        if (ImGui::Button("취소")) { timerRunning_ = false; timerRemainMs_ = 0; }
    }
}

// 스톱워치 — 시작/일시정지/초기화, 0.1초 표기.
void ClientClockApp::BuildStopwatchTab(int w) {
    long long elapsed = swAccumMs_;
    if (swRunning_) elapsed += NowEpochMs() - swStartMs_;
    char b[32];
    std::snprintf(b, sizeof(b), "%02lld:%02lld.%lld", elapsed / 60000,
                  (elapsed / 1000) % 60, (elapsed / 100) % 10);
    ImGui::PushFont(nullptr);
    ImGui::SetWindowFontScale(2.0f);
    ImGui::TextUnformatted(b);
    ImGui::SetWindowFontScale(1.0f);
    ImGui::PopFont();
    if (ImGui::Button(swRunning_ ? "일시정지" : "시작")) {
        if (swRunning_) {
            swAccumMs_ += NowEpochMs() - swStartMs_;
            swRunning_ = false;
        } else {
            swStartMs_ = NowEpochMs();
            swRunning_ = true;
        }
    }
    ImGui::SameLine();
    if (ImGui::Button("초기화")) { swRunning_ = false; swAccumMs_ = 0; }
}

void ClientClockApp::RenderOverlay(SDL_Renderer* renderer, int w, int h) {
    if (!imguiReady_) {
        if (!ImGui_ImplJKWindow_Init(renderer)) return;
        imguiReady_ = true;
    }

    // 1초 경계에서만 다시 그린다 — 정지 화면 프레임 낭비 없음(활동 게이트 계약).
    const long long sec = static_cast<long long>(time(nullptr));
    if (sec != lastSecond_) {
        lastSecond_ = sec;
        frameDirty_ = true;
    }

    ImGui_ImplJKWindow_NewFrame(1.0f / 60.0f, w, h);
    ImGui::NewFrame();
    BuildUi(w, h);
    ImGui::Render();
    ImGui_ImplJKWindow_RenderDrawData(ImGui::GetDrawData(), renderer);
}

} // namespace jk
