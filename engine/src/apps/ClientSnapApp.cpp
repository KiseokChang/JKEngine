// Rubber-band region-capture overlay (agent platform, docs/35 Task 3).
// Structure mirrors ClientNotifyApp (16 ms timer, ImGui over a root window)
// with two snap-specific twists: the root paints NOTHING — ComposeScene
// clears the surface to transparent (WantsTransparentSurface) and ImGui's
// dim rectangle is the only thing the desktop sees through — and the app's
// lifetime is one drag: mouse-up sends capture_region, the reply closes it.
#include <apps/ClientSnapApp.h>
#include <text/JKImGuiFont.h>  // ImGui 한글 폰트 정본

#include <client/JKClientSurface.h>
#include <imgui_impl_jkwindow.h>
#include "theme/JKThemeImGui.h"
#include <JKTextAtlas.h>
#include <JKWindow.h>
#include <SDL.h>

#include <algorithm>
#include <chrono>
#include <cstdio>

namespace jk {
namespace {
// Transparent root: without an override JKWindow paints chrome/background
// into the surface, which would turn the overlay into an opaque sheet.
class SnapRoot : public JKWindow {
public:
    explicit SnapRoot(const std::string& title) : JKWindow(title) {}
    void OnPaintClient(JKDC&) override {}
};

// Epoch ms (notify center idiom) — deadline math for the capture reply.
uint64_t NowMs() {
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::system_clock::now().time_since_epoch())
            .count());
}
} // namespace

ClientSnapApp::~ClientSnapApp() = default;

void ClientSnapApp::OnInit() {
    auto main = std::make_unique<SnapRoot>("Region Capture");
    // Placeholder rect — the server resizes the surface to the output size
    // on spawn (JKWindowServer spawn placement, kCaptureOverlayTitle hook).
    main->SetWindowRect(JKRect{ 0, 0, jk::text::ScaleUiPx(800),
                                   jk::text::ScaleUiPx(600) });
    main->SetAttrFlags(WA_CHROMELESS);
    SetMainWindow(std::move(main));

    SetTimerInterval(16); // 틱 = 배송 채널(#89 T1/T2 — 활동·더티 아님)

    ImGui::CreateContext();
    jk::theme::ApplyImGuiTheme(); // JKTheme 팔레트 봉합 (P2 단계 3)
    ImGui::GetIO().IniFilename = nullptr;
    // The hint line is Korean — load the resolved desktop font (docs/63 §4.1
    // resolver: Windows default malgun, Linux Noto CJK candidates, settings
    // override wins). An empty resolve (font missing everywhere) degrades to
    // the ImGui default font — the hardcoded-malgun path aborted ImGui apps
    // at AddFontFromFileTTF's load assert on Linux (vplayer WSL boot 실측).
    ImGuiIO& io = ImGui::GetIO();
    (void)jk::text::AddImGuiKoreanFont(io.Fonts);
}

void ClientSnapApp::OnClose() {
    if (imguiReady_) {
        ImGui_ImplJKWindow_Shutdown();
        ImGui::DestroyContext();
        imguiReady_ = false;
    }
}

bool ClientSnapApp::PreProcessMessage(const JKEvent& ev) {
    ImGui_ImplJKWindow_ProcessJKEvent(ev);
    // #89 T2 — Timer 무조건 더티 관용구 삭제: 드래그 밴드는 마우스 이동
    // (입력 — 게이트 활동)이 프레임을 만들고, 마우스를 멈춘 순간은 화면도
    // 변하지 않는다(정적). 남는 프레임 원은 응답 대기 중(아래 RenderOverlay
    // 조건)과 ESC 등 입력.
    return true;
}

void ClientSnapApp::OnFrameCommitted() {
    frameDirty_ = false;
}

void ClientSnapApp::RenderOverlay(SDL_Renderer* renderer, int w, int h) {
    if (!imguiReady_) {
        if (!ImGui_ImplJKWindow_Init(renderer))
            return;
        imguiReady_ = true;
    }

    // Reply poll (palette's 1-deep pattern): the capture_region reply or the
    // 3 s deadline ends the overlay. Closing mid-frame is precedented (the
    // palette closes itself from BuildUi) — the frame just finishes first.
    bool done = false;
    if (pendingQueryId_ != 0) {
        jk::client::JKClientSurface* surface = Surface();
        jk::client::AgentReply reply;
        if (surface && surface->PollAgentReply(reply) &&
            reply.queryId == pendingQueryId_) {
            done = true;
            // [2026-11-24 감사 봉합] 실패(권한/ask/도구 오류)도 조용히 닫혔다 →
            // 사유를 2.5초 보여주고 닫는다(정직 피드백).
            const std::string& body = reply.json;
            if (body.find("\"ok\":false") != std::string::npos) {
                std::string err = "capture failed";
                const auto kp = body.find("\"error\":\"");
                if (kp != std::string::npos) {
                    const auto e0 = kp + 9;
                    const auto e1 = body.find('"', e0);
                    if (e1 != std::string::npos) err = body.substr(e0, e1 - e0);
                }
                failMsg_ = "[!] 캡처 실패 — " + err;
                failUntilMs_ = NowMs() + 2500;
            }
        } else if (NowMs() >= queryDeadlineMs_) {
            done = true;
            failMsg_ = "[!] 캡처 응답 시간 초과";
            failUntilMs_ = NowMs() + 2500;
        }
    }

    if (!done) {
        ImGui_ImplJKWindow_NewFrame(1.0f / 60.0f, w, h);
        ImGui::NewFrame();
        BuildUi(w, h);
        ImGui::Render();
        ImGui_ImplJKWindow_RenderDrawData(ImGui::GetDrawData(), renderer);
        // #89 T2 — 자기유지 더티의 조건화: 응답 대기 중(캡처 결과 도착 or
        // 3s 사망선)만 프레임을 지속한다 — 폴백이 렌더 프레임에서만 폴백하면
        // 수령 시점에 오버레이가 못 닫힌다. 드래그 자체는 마우스 이동
        // (입력 활동)이 프레임을 만든다.
        if (pendingQueryId_ != 0)
            frameDirty_ = true; // keep animating until the overlay is gone
    }

    if (done) {
        // [2026-11-24] 실패는 사유를 잠깐 보여준 뒤 닫는다(침묵 종료 금지).
        if (!failMsg_.empty() && NowMs() < failUntilMs_) {
            ImGui_ImplJKWindow_NewFrame(1.0f / 60.0f, w, h);
            ImGui::NewFrame();
            ImGui::SetNextWindowPos(ImVec2(w * 0.5f - 260, h * 0.5f - 30),
                                    ImGuiCond_Always);
            ImGui::Begin("##snapfail", nullptr,
                         ImGuiWindowFlags_NoDecoration |
                             ImGuiWindowFlags_NoInputs |
                             ImGuiWindowFlags_AlwaysAutoResize);
            ImGui::TextUnformatted(failMsg_.c_str());
            ImGui::End();
            ImGui::Render();
            ImGui_ImplJKWindow_RenderDrawData(ImGui::GetDrawData(), renderer);
            frameDirty_ = true;
            return;
        }
        if (!failMsg_.empty()) {
            std::fprintf(stderr, "[snap] %s\n", failMsg_.c_str());
        }
        CloseSelf();
    }
}

void ClientSnapApp::BuildUi(int w, int h) {
    ImGuiIO& io = ImGui::GetIO();

    // ESC cancels without capturing.
    if (ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
        CloseSelf();
        return;
    }

    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(ImVec2((float)w, (float)h));
    // 의도적 잔존 — 의미색 (P2 테마 스왑 제외): 투명 표면 필수 (오버레이)
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
    if (ImGui::Begin("snap", nullptr,
                     ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                         ImGuiWindowFlags_NoScrollbar |
                         ImGuiWindowFlags_NoBackground)) {
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const ImVec2 full((float)w, (float)h);
        // Desktop dim — the only non-transparent pixels on the surface.
        dl->AddRectFilled(ImVec2(0.0f, 0.0f), full, IM_COL32(0, 0, 0, 70));

        if (io.MouseDown[0]) {
            if (!dragging_) {
                dragging_ = true;
                dragX0_ = io.MousePos.x;
                dragY0_ = io.MousePos.y;
            }
            dragX1_ = io.MousePos.x;
            dragY1_ = io.MousePos.y;
        } else if (dragging_) {
            dragging_ = false;
            const int x = static_cast<int>(std::min(dragX0_, dragX1_));
            const int y = static_cast<int>(std::min(dragY0_, dragY1_));
            const int rw = static_cast<int>(std::abs(dragX1_ - dragX0_));
            const int rh = static_cast<int>(std::abs(dragY1_ - dragY0_));
            // Sub-4 px drags are clicks, not selections — just dismiss.
            if (rw >= 4 && rh >= 4) {
                SendCapture(x, y, rw, rh);
            } else {
                CloseSelf();
            }
        }

        if (dragging_) {
            const float x0 = std::min(dragX0_, dragX1_);
            const float y0 = std::min(dragY0_, dragY1_);
            const float rw = std::abs(dragX1_ - dragX0_);
            const float rh = std::abs(dragY1_ - dragY0_);
            // Amber selection: faint fill + 2 px border + live size readout.
            dl->AddRectFilled(ImVec2(x0, y0), ImVec2(x0 + rw, y0 + rh),
                              IM_COL32(255, 176, 64, 30));
            dl->AddRect(ImVec2(x0, y0), ImVec2(x0 + rw, y0 + rh),
                        IM_COL32(255, 176, 64, 255), 0.0f, 0, 2.0f);
            char label[32];
            std::snprintf(label, sizeof(label), "%d × %d",
                          static_cast<int>(rw), static_cast<int>(rh));
            dl->AddText(ImVec2(x0 + 6.0f, y0 + 6.0f),
                        IM_COL32(255, 176, 64, 255), label);
        } else {
            dl->AddText(ImVec2(12.0f, 10.0f), IM_COL32(255, 255, 255, 200),
                        "영역을 드래그하세요 · ESC 취소");
        }
    }
    ImGui::End();
    ImGui::PopStyleColor();
}

void ClientSnapApp::SendCapture(int x, int y, int w, int h) {
    jk::client::JKClientSurface* surface = Surface();
    if (!surface) {
        CloseSelf();
        return;
    }
    // Client coords == desktop logical coords: the layer sits at (0,0) with
    // scale 1 after the server's spawn resize (header comment).
    char json[160];
    std::snprintf(json, sizeof(json),
                  "{\"tool\":\"capture_region\",\"args\":{\"x\":%d,\"y\":%d,"
                  "\"w\":%d,\"h\":%d}}",
                  x, y, w, h);
    pendingQueryId_ = nextQueryId_++;
    if (!surface->SendAgentQuery(pendingQueryId_, json)) {
        CloseSelf();
        return;
    }
    queryDeadlineMs_ = NowMs() + 3000;
}

void ClientSnapApp::CloseSelf() {
    // Called from at most one place per frame (ESC in BuildUi, or the
    // reply/deadline branch in RenderOverlay) — the run loop exits before
    // the next frame, so a second Close() cannot happen.
    Close();
}


// P3 theme hot-swap (docs/52): the palette was snapshotted into ImGuiStyle
// at OnInit - re-apply it after a preset swap.
void ClientSnapApp::OnThemeChanged() { jk::theme::ApplyImGuiTheme(); }

} // namespace jk