// ClientMineSweeperApp.cpp — 지뢰찾기 클라 UI (ImGui 재작성, 2026-12-20).
//
// 사용자 보고: "Mines:Time:"로 찍힘·정보 안 찍힘 + "디자인이 너무 구림".
// 진원: 레거시 JKDC 위젯(고정 70px 라벨 폭이 font_scale 1.5에서 숫자를 클립)
// + Win95 3D 팔레트. 수형 = 다른 ImGui 앱(갤러리·설정)과 같은 디자인 시스템
// (theme::current() 토큰·ImGui 한글 폰트·10-foot 치수)으로 UI 전체를 재작성.
// 게임 로직은 MineSweeperGame(순수 모델) 그대로, 의미 커서 act/snapshot 계약도
// 유지한다(격자 선언서 = 실제 렌더 지오메트리 실측 보고).
#include <apps/ClientMineSweeperApp.h>

#include <apps/MineSweeperApp.h>   // MineSweeperGame (순수 모델)
#include <json/JKJson.h>           // JSON 이스케이프 정본
#include <agent/JKAgentJson.h>

#include <JKTextAtlas.h>           // ScaleUiPx/AppContentTopOffset
#include <text/JKImGuiFont.h>      // ImGui 한글 폰트 정본
#include <client/JKClientSurface.h>
#include <imgui.h>
#include <imgui_impl_jkwindow.h>
#include "theme/JKThemeImGui.h"
#include <JKWindow.h>
#include <JKSoundManager.h>
#include <SDL.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

namespace jk {
namespace {

// 색 보간 소품 — 토큰만으로 파생(리터럴 팔레트 최소화).
SDL_Color MixC(const SDL_Color& a, const SDL_Color& b, float t) {
    t = std::max(0.0f, std::min(1.0f, t));
    auto mix = [t](int x, int y) {
        return static_cast<uint8_t>(std::lround(x * (1.0 - t) + y * t));
    };
    return SDL_Color{ mix(a.r, b.r), mix(a.g, b.g), mix(a.b, b.b), 255 };
}
SDL_Color LightC(const SDL_Color& c, float a) {
    return MixC(c, SDL_Color{ 255, 255, 255, 255 }, a);
}
SDL_Color DarkC(const SDL_Color& c, float a) {
    return MixC(c, SDL_Color{ 0, 0, 0, 255 }, a);
}
bool IsDarkC(const SDL_Color& c) {
    auto lin = [](int v) {
        const double s = static_cast<double>(v) / 255.0;
        return s <= 0.03928 ? s / 12.92 : std::pow((s + 0.055) / 1.055, 2.4);
    };
    const double l = 0.2126 * lin(c.r) + 0.7152 * lin(c.g) + 0.0722 * lin(c.b);
    return l < 0.35;
}
ImU32 ColU32(const SDL_Color& c, int alpha = 255) {
    return IM_COL32(c.r, c.g, c.b, alpha);
}

struct MsRGB { uint8_t r, g, b; };
// 숫자 색 — 다크 표면은 밝은 팔레트, 라이트/클래식은 어두운 팔레트(대비 유지).
const MsRGB kNumDark[9] = {
    { 0, 0, 0 },       { 96, 165, 250 },  { 74, 222, 128 },
    { 248, 113, 113 }, { 167, 139, 250 }, { 251, 191, 36 },
    { 45, 212, 191 },  { 229, 231, 235 }, { 156, 163, 175 },
};
const MsRGB kNumLight[9] = {
    { 0, 0, 0 },       { 37, 99, 235 },   { 21, 128, 61 },
    { 220, 38, 38 },   { 109, 40, 217 },  { 180, 83, 9 },
    { 13, 148, 136 },  { 31, 41, 55 },    { 107, 114, 128 },
};

std::string JsonEsc(const std::string& s) { return jk::json::Escape(s); }

}  // namespace

class ClientMineSweeperApp::Impl {
public:
    ClientMineSweeperApp* app = nullptr;
    MineSweeperGame game;
    int elapsedSeconds = 0;
    int tickCounter = 0;
    bool timerRunning = false;
    bool gameOverShown_ = false;
    bool won_ = false;
    std::string overlayDetail_;
    int hitRow_ = -1;
    int hitCol_ = -1;

    bool imguiReady_ = false;
    bool frameDirty_ = true;

    uint32_t nextResizeSeq_ = 0;
    uint32_t resizeQueryInFlight_ = 0;
    static constexpr int kTimerMs = 100;

    // 마지막 프레임 실측 지오메트리(클라 좌표) — 커서 선언서 진실원.
    int boardX_ = 0;
    int boardY_ = 0;
    int cellSize_ = 0;
    bool declDirty_ = true;
    int declOriginX_ = 0;
    int declOriginY_ = 0;
    int declCellW_ = 0;
    int declCellH_ = 0;

    void UpdateGeometry(int bx, int by, int cell, int rows, int cols) {
        boardX_ = bx;
        boardY_ = by;
        cellSize_ = cell;
        if (!declDirty_ && (bx != declOriginX_ || by != declOriginY_ ||
                            cell != declCellW_ || cell != declCellH_)) {
            declDirty_ = true;
        }
        (void)rows;
        (void)cols;
    }

    std::string CursorDeclJson() const {
        if (cellSize_ <= 0 || game.GetRows() <= 0 || game.GetCols() <= 0)
            return std::string();
        char buf[384];
        std::snprintf(
            buf, sizeof(buf),
            "{\"type\":\"cell-grid\",\"coordSpace\":\"client\","
            "\"origin\":{\"x\":%d,\"y\":%d},\"cellW\":%d,\"cellH\":%d,"
            "\"rows\":%d,\"cols\":%d,\"cursorOwner\":\"platform\","
            "\"act\":{\"kinds\":[\"reveal\",\"flag\",\"question\","
            "\"clear\",\"chord\",\"reset\"],\"gate\":\"ask\"}}",
            boardX_, boardY_, cellSize_, cellSize_, game.GetRows(),
            game.GetCols());
        return buf;
    }

    void RegisterAgentTools(jk::client::JKClientSurface* surface) {
        if (!surface) return;
        const std::string decl = CursorDeclJson();
        if (decl.empty()) return;
        using Decl = jk::client::JKClientSurface::AgentToolDecl;
        std::vector<Decl> tools = {
            {"act",
             "Minesweeper semantic act on the cursor cell: reveal (flood-fill "
             "open, echoes opened), flag/question/clear (cell mark), chord "
             "(open neighbors around a flagged number cell), reset "
             "(new board; reset ignores row/col - send 0,0). Echoes "
             "kind/row/col/opened/status; invalid transitions return "
             "error=bad_state.",
             "{\"type\":\"object\",\"properties\":{\"kind\":{\"type\":"
             "\"string\",\"enum\":[\"reveal\",\"flag\",\"question\",\"clear\","
             "\"chord\",\"reset\"]},\"row\":{\"type\":\"integer\"},\"col\":"
             "{\"type\":\"integer\"}},\"required\":[\"kind\",\"row\",\"col\"]}"},
            {"snapshot",
             "Serialize the minesweeper board: 9 text lines (one per row, "
             "'#' closed / 'F' flag / '?' question / digit opened / '*' mine "
             "exposed after game over) plus status/mine/flag/opened counts. "
             "Cursor-independent (the cursor header is added by the server).",
             "{\"type\":\"object\",\"properties\":{}}"},
        };
        surface->SendAgentToolRegister("minesweeper", tools, false, decl);
        declOriginX_ = boardX_;
        declOriginY_ = boardY_;
        declCellW_ = cellSize_;
        declCellH_ = cellSize_;
        declDirty_ = false;
    }

    void RequestSelfResize(int w, int h) {
        jk::client::JKClientSurface* surface = app ? app->Surface() : nullptr;
        if (!surface || !surface->IsConnected()) return;
        if (resizeQueryInFlight_ != 0) return;
        const uint32_t id = 0x5F000000u + nextResizeSeq_++;
        if (!surface->SendAgentQuery(
                id,
                "{\"tool\":\"window_resize\",\"args\":{\"w\":" +
                    std::to_string(w) + ",\"h\":" + std::to_string(h) + "}}"))
            return;
        resizeQueryInFlight_ = id;
    }

    void DrainAgentReplies() {
        jk::client::JKClientSurface* surface = app ? app->Surface() : nullptr;
        if (!surface) return;
        jk::client::AgentReply reply;
        while (surface->PollAgentReply(reply)) {
            if (reply.queryId == resizeQueryInFlight_) resizeQueryInFlight_ = 0;
        }
    }

    static void DesiredSize(int diff, int* outW, int* outH) {
        const MineSweeperGame::Settings set = MineSweeperGame::GetSettings(
            static_cast<MineSweeperGame::Difficulty>(diff));
        const float s = jk::text::LiveImGuiScale();
        const int top = jk::text::AppContentTopOffset();
        const int margin = jk::text::ScaleUiPx(14);
        const int gap = static_cast<int>(jk::text::ScaleUiPxF(8.0f));
        const int rowH = static_cast<int>(jk::text::ScaleUiPxF(44.0f));
        const int row2H = static_cast<int>(jk::text::ScaleUiPxF(40.0f));
        const int cell = jk::text::ScaleUiPx(30);
        // 헤더 최소 폭 — 폰트 실측은 첫 프레임 전에 부정확할 수 있어 보수 추정
        // (16*s px 폰트, 한글 1.0em·ASCII 0.6em).
        const int fontH = static_cast<int>(std::lround(16.0f * s));
        const int pad = static_cast<int>(std::lround(28.0f * s));
        const int btnPad = static_cast<int>(std::lround(40.0f * s));
        const int headerMinW =
            margin * 2 + gap * 2 +
            static_cast<int>(std::lround(3.4 * fontH)) + pad +
            static_cast<int>(std::lround(3.8 * fontH)) + pad +
            static_cast<int>(std::lround(4.3 * fontH)) + btnPad;
        const int headerH = gap / 2 + rowH + gap + row2H + gap;
        const int boardW = set.cols * cell + margin * 2;
        const int boardH = top + headerH + set.rows * cell + margin;
        *outW = std::max(boardW, headerMinW);
        *outH = std::max(boardH, top + headerH + cell * 4 + margin);
    }

    void NewGame() {
        game.NewGame();
        elapsedSeconds = 0;
        tickCounter = 0;
        timerRunning = false;
        gameOverShown_ = false;
        hitRow_ = -1;
        hitCol_ = -1;
        frameDirty_ = true;
    }

    void SetDifficulty(int d) {
        const auto diff = static_cast<MineSweeperGame::Difficulty>(d);
        game.SetDifficulty(diff);
        MinesweeperSaveLastDifficulty(d);
        NewGame();
        int w = 0, h = 0;
        DesiredSize(d, &w, &h);
        RequestSelfResize(w, h);
        frameDirty_ = true;
    }

    void ShowGameOver() {
        gameOverShown_ = true;
        timerRunning = false;
        won_ = game.IsWon();
        if (won_) {
            const int diff = static_cast<int>(game.GetDifficulty());
            int best = MinesweeperLoadBest(diff);
            if (best <= 0 || elapsedSeconds < best) {
                MinesweeperSaveBest(diff, elapsedSeconds);
                best = elapsedSeconds;
            }
            char buf[160];
            std::snprintf(buf, sizeof(buf),
                          "클리어 %d초 · 최고 기록 %d초", elapsedSeconds, best);
            overlayDetail_ = buf;
        } else {
            overlayDetail_ = "지뢰를 밟았습니다";
        }
        frameDirty_ = true;
    }

    void AfterChange() {
        frameDirty_ = true;
        if (game.IsGameOver() && !gameOverShown_) ShowGameOver();
    }

    void DoReveal(int r, int c) {
        if (game.IsGameOver()) return;
        const bool wasStarted = game.IsStarted();
        const bool changed = game.OpenCell(r, c);
        if (!changed) {
            frameDirty_ = true;
            return;
        }
        if (game.IsGameOver() && !game.IsWon()) {
            hitRow_ = r;
            hitCol_ = c;
        }
        if (!wasStarted && game.IsStarted()) timerRunning = true;
        if (game.IsGameOver() && !game.IsWon()) {
            JKSoundManager::GetInstance().PlaySFX("mine_explosion", kAudioBusMine);
        } else {
            JKSoundManager::GetInstance().PlaySFX("mine_open", kAudioBusMine);
        }
        AfterChange();
    }

    void DoMark(int r, int c) {
        if (game.IsGameOver() || game.IsRevealed(r, c)) return;
        game.CycleMark(r, c);
        JKSoundManager::GetInstance().PlaySFX("button_click", kAudioBusMine);
        AfterChange();
    }

    void TryChord(int r, int c) {
        if (game.IsGameOver()) return;
        const bool changed = game.ChordReveal(r, c);
        if (!changed) return;
        if (game.IsGameOver() && !game.IsWon()) {
            // 챠드로 터진 지뢰 — 이웃 중 첫 노출 지뢰를 강조.
            for (int dr = -1; dr <= 1 && hitRow_ < 0; ++dr) {
                for (int dc = -1; dc <= 1; ++dc) {
                    const int rr = r + dr, cc = c + dc;
                    if (game.IsValid(rr, cc) && game.IsMine(rr, cc) &&
                        game.IsRevealed(rr, cc)) {
                        hitRow_ = rr;
                        hitCol_ = cc;
                        break;
                    }
                }
            }
        }
        JKSoundManager::GetInstance().PlaySFX("mine_open", kAudioBusMine);
        AfterChange();
    }

    std::string ActEcho(const std::string& kind, int row, int col,
                        const MineSweeperGame::ActOutcome& o) {
        char buf[288];
        if (o.ok) {
            std::snprintf(buf, sizeof(buf),
                          "{\"ok\":true,\"kind\":\"%s\",\"row\":%d,\"col\":%d,"
                          "\"opened\":%d,\"status\":\"%s\"}",
                          kind.c_str(), row, col, o.opened, game.Status());
        } else {
            std::snprintf(buf, sizeof(buf),
                          "{\"ok\":true,\"error\":\"%s\",\"kind\":\"%s\","
                          "\"row\":%d,\"col\":%d,\"opened\":%d,"
                          "\"status\":\"%s\"}",
                          o.error, kind.c_str(), row, col, o.opened,
                          game.Status());
        }
        return buf;
    }

    bool HandleAct(const std::string& kind, int row, int col,
                   std::string& resultJson) {
        MineSweeperGame::ActKind parsed;
        if (!MineSweeperGame::ParseActKind(kind, parsed)) {
            resultJson = "{\"ok\":true,\"error\":\"bad_args\"}";
            return true;
        }
        const bool wasStarted = game.IsStarted();
        const MineSweeperGame::ActOutcome o = game.Act(kind, row, col);
        if (o.ok) {
            if (kind != "reset") {
                if (!game.IsGameOver()) {
                    JKSoundManager::GetInstance().PlaySFX(
                        kind == "reveal" ? "mine_open" : "button_click",
                        kAudioBusMine);
                }
                if (!wasStarted && game.IsStarted()) timerRunning = true;
            } else {
                NewGame();
            }
            frameDirty_ = true;
            AfterChange();
        }
        resultJson = ActEcho(kind, row, col, o);
        return true;
    }

    bool Snapshot(std::string& resultJson) {
        const std::vector<std::string> lines = game.SnapshotLines();
        std::string linesArr = "[";
        std::string board;
        for (size_t i = 0; i < lines.size(); ++i) {
            if (i) {
                linesArr += ",";
                board += "\\n";
            }
            linesArr += "\"" + lines[i] + "\"";
            board += lines[i];
        }
        linesArr += "]";
        char buf[256];
        std::snprintf(buf, sizeof(buf),
                      "{\"ok\":true,\"status\":\"%s\",\"rows\":%d,\"cols\":%d,"
                      "\"mines\":%d,\"flags\":%d,\"opened\":%d,\"lines\":",
                      game.Status(), game.GetRows(), game.GetCols(),
                      game.GetMineCount(), game.GetFlagCount(),
                      game.GetRevealedCount());
        resultJson = std::string(buf) + linesArr + ",\"board\":\"" + board +
                     "\"}";
        return true;
    }

    void Tick(int deltaMs) {
        if (gameOverShown_ || !timerRunning) return;
        tickCounter += deltaMs;
        while (tickCounter >= 1000) {
            tickCounter -= 1000;
            ++elapsedSeconds;
            frameDirty_ = true;
        }
    }

    void BuildUi(float w, float h);

private:
    void DrawFlag(ImDrawList* dl, float x0, float y0, float x1, float y1,
                  float cellPx, bool dark, const SDL_Color& fg);
    void DrawMine(ImDrawList* dl, float x0, float y0, float x1, float y1,
                  float cellPx, ImU32 glyph, ImU32 hole);
};

void ClientMineSweeperApp::Impl::DrawFlag(ImDrawList* dl, float x0, float y0,
                                          float x1, float y1, float cellPx,
                                          bool dark, const SDL_Color& fg) {
    const float cx = (x0 + x1) * 0.5f;
    const float cy = (y0 + y1) * 0.5f;
    const float r = cellPx * 0.22f;
    const float th = std::max(1.4f, cellPx * 0.06f);
    const SDL_Color redC =
        dark ? SDL_Color{ 248, 113, 113, 255 } : SDL_Color{ 220, 38, 38, 255 };
    const ImU32 pole = ColU32(fg);
    const ImU32 flag = ColU32(redC);
    dl->AddLine(ImVec2(cx - r * 0.45f, cy - r), ImVec2(cx - r * 0.45f, cy + r),
                pole, th);
    dl->AddTriangleFilled(ImVec2(cx - r * 0.45f, cy - r),
                          ImVec2(cx + r, cy - r * 0.22f),
                          ImVec2(cx - r * 0.45f, cy + r * 0.22f), flag);
    dl->AddLine(ImVec2(cx - r, cy + r), ImVec2(cx + r * 0.3f, cy + r), pole, th);
}

void ClientMineSweeperApp::Impl::DrawMine(ImDrawList* dl, float x0, float y0,
                                          float x1, float y1, float cellPx,
                                          ImU32 glyph, ImU32 hole) {
    const float cx = (x0 + x1) * 0.5f;
    const float cy = (y0 + y1) * 0.5f;
    const float rad = std::max(2.5f, cellPx * 0.16f);
    const float th = std::max(1.4f, cellPx * 0.055f);
    for (int k = 0; k < 4; ++k) {
        const float ang = k * 3.14159265358979f / 4.0f;
        const float dx = std::cos(ang) * rad * 1.5f;
        const float dy = std::sin(ang) * rad * 1.5f;
        dl->AddLine(ImVec2(cx - dx, cy - dy), ImVec2(cx + dx, cy + dy), glyph,
                    th);
    }
    dl->AddCircleFilled(ImVec2(cx, cy), rad, glyph, 18);
    dl->AddCircleFilled(ImVec2(cx - rad * 0.35f, cy - rad * 0.35f),
                        rad * 0.28f, hole, 8);
}

void ClientMineSweeperApp::Impl::BuildUi(float w, float h) {
    const auto& t = jk::theme::current();
    const float s = jk::text::LiveImGuiScale();
    // 절대 좌표 드로잉(0..w, 0..h) — 창위치·크기를 표면 전체로 고정한다(미지정 시
    // ImGui 기본 자동 배치 창에 드로리스트가 잘리는 실측).
    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(ImVec2(w, h));
    // WindowPadding 0 — 절대 좌표 드로잉(0..w, 0..h)이 창 내부 여백에 잘리지 않게.
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    const bool open = ImGui::Begin(
        "##minesweeper", nullptr,
        ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
            ImGuiWindowFlags_NoSavedSettings |
            ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse |
            ImGuiWindowFlags_NoBringToFrontOnFocus);
    if (!open) {
        ImGui::End();
        ImGui::PopStyleVar(2);
        return;
    }
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImFont* font = ImGui::GetFont();
    const float fs = ImGui::GetFontSize();
    const float margin = jk::text::ScaleUiPxF(14.0f);
    const float gap = jk::text::ScaleUiPxF(8.0f);
    const float row1H = jk::text::ScaleUiPxF(44.0f);
    const float row2H = jk::text::ScaleUiPxF(40.0f);
    const float top = std::max(jk::text::ScaleUiPxF(12.0f),
                               static_cast<float>(jk::text::AppContentTopOffset()));

    // 배경 = 앱 표면 토큰(다른 ImGui 앱과 같은 클리어색).
    dl->AddRectFilled(ImVec2(0, 0), ImVec2(w, h), ColU32(t.appClearBg));
    const bool dark = IsDarkC(t.appClearBg);
    const SDL_Color tileFill = dark ? LightC(t.appClearBg, 0.12f)
                                    : DarkC(t.appClearBg, 0.07f);
    const SDL_Color tileBorder = MixC(tileFill, t.widgetText, 0.22f);
    const SDL_Color openBorder = MixC(t.appClearBg, t.widgetText, 0.10f);
    // [2026-12-20 폰 classic 테마 육안] widgetFace == appClearBg라 버튼 면이
    // 배경에 묻힘 — 카드 토큰 면+1px 테두리로 버튼 어포던스 보강.
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.0f);
    ImGui::PushStyleColor(ImGuiCol_Border, ColU32(tileBorder));

    // ---- 헤더 1행: 상태 칩(지뢰·시간) + 새 게임 ----
    const float y1 = top + gap * 0.5f;
    auto drawPill = [&](float x, const std::string& text) -> float {
        const ImVec2 ts = ImGui::CalcTextSize(text.c_str());
        const float padX = jk::text::ScaleUiPxF(14.0f);
        const float pw = ts.x + padX * 2.0f;
        const float rad = row1H * 0.5f;
        dl->AddRectFilled(ImVec2(x, y1), ImVec2(x + pw, y1 + row1H),
                          ColU32(tileFill), rad);
        dl->AddRect(ImVec2(x, y1), ImVec2(x + pw, y1 + row1H),
                    ColU32(tileBorder), rad, 0, std::max(1.0f, 1.2f * s));
        dl->AddText(font, fs,
                    ImVec2(x + padX, y1 + (row1H - ts.y) * 0.5f),
                    ColU32(t.widgetText), text.c_str());
        return x + pw;
    };
    char mineBuf[64];
    char timeBuf[64];
    std::snprintf(mineBuf, sizeof(mineBuf), "지뢰 %d",
                  game.GetRemainingMines());
    std::snprintf(timeBuf, sizeof(timeBuf), "시간 %d", elapsedSeconds);
    float px = margin;
    px = drawPill(px, mineBuf) + gap;
    drawPill(px, timeBuf);

    {
        const char* lbl = "새 게임";
        const ImVec2 nts = ImGui::CalcTextSize(lbl);
        const float newW = std::max(jk::text::ScaleUiPxF(84.0f),
                                    nts.x + jk::text::ScaleUiPxF(32.0f));
        ImGui::SetCursorScreenPos(ImVec2(w - margin - newW, y1));
        ImGui::PushStyleColor(ImGuiCol_Button, ColU32(t.selectionBg));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered,
                              ColU32(theme::Lighten(t.selectionBg, 0.12f)));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive,
                              ColU32(DarkC(t.selectionBg, 0.12f)));
        ImGui::PushStyleColor(ImGuiCol_Text, ColU32(t.selectionText));
        if (ImGui::Button(lbl, ImVec2(newW, row1H))) NewGame();
        ImGui::PopStyleColor(4);
    }

    // ---- 헤더 2행: 난이도 세그먼트 ----
    const float y2 = y1 + row1H + gap;
    static const char* kDiffLabels[3] = { "초급", "중급", "고급" };
    {
        const float segW = (w - margin * 2.0f - gap * 2.0f) / 3.0f;
        for (int i = 0; i < 3; ++i) {
            const bool active = static_cast<int>(game.GetDifficulty()) == i;
            const SDL_Color fill = active ? t.selectionBg : tileFill;
            const SDL_Color fg = active ? t.selectionText : t.widgetText;
            ImGui::SetCursorScreenPos(
                ImVec2(margin + i * (segW + gap), y2));
            ImGui::PushID(i);
            ImGui::PushStyleColor(ImGuiCol_Button, ColU32(fill));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered,
                                  ColU32(theme::Lighten(fill, 0.10f)));
            ImGui::PushStyleColor(ImGuiCol_ButtonActive,
                                  ColU32(DarkC(fill, 0.12f)));
            ImGui::PushStyleColor(ImGuiCol_Text, ColU32(fg));
            if (ImGui::Button(kDiffLabels[i], ImVec2(segW, row2H)))
                SetDifficulty(i);
            ImGui::PopStyleColor(4);
            ImGui::PopID();
        }
    }

    // ---- 보드 레이아웃 ----
    const int rows = game.GetRows();
    const int cols = game.GetCols();
    const float boardTop = y2 + row2H + gap;
    const float availW = std::max(1.0f, w - margin * 2.0f);
    const float availH = std::max(1.0f, h - boardTop - margin);
    int cell = jk::text::ScaleUiPx(30);
    if (cols > 0) cell = std::min(cell, static_cast<int>(availW / cols));
    if (rows > 0) cell = std::min(cell, static_cast<int>(availH / rows));
    cell = std::max(cell, 14);
    const int boardW = cell * cols;
    const int boardH = cell * rows;
    const int bx = static_cast<int>(margin + (availW - boardW) * 0.5f);
    const int by = std::max(static_cast<int>(boardTop),
                            static_cast<int>(boardTop +
                                             (availH - boardH) * 0.5f));
    UpdateGeometry(bx, by, cell, rows, cols);

    // 호버 셀(그리기 전 — 하이라이트용).
    int hRow = -1, hCol = -1;
    if (!gameOverShown_ && ImGui::IsWindowHovered()) {
        const ImVec2 mp = ImGui::GetIO().MousePos;
        if (mp.x >= bx && mp.x < bx + boardW && mp.y >= by &&
            mp.y < by + boardH) {
            hCol = static_cast<int>((mp.x - bx) / cell);
            hRow = static_cast<int>((mp.y - by) / cell);
        }
    }

    // ---- 보드 셀 ----
    const float inset = std::max(1.0f, s);
    const float rounding = std::max(3.0f, cell * 0.16f);
    const float numFs = std::min(fs, cell * 0.64f);
    const float borderTh = std::max(1.0f, s);
    const MsRGB* numPal = dark ? kNumDark : kNumLight;
    for (int r = 0; r < rows; ++r) {
        for (int c = 0; c < cols; ++c) {
            const float x0 = bx + c * cell + inset;
            const float y0 = by + r * cell + inset;
            const float x1 = bx + (c + 1) * cell - inset;
            const float y1c = by + (r + 1) * cell - inset;
            const bool revealed = game.IsRevealed(r, c);
            const bool mine = game.IsMine(r, c);
            const auto mark = game.GetMark(r, c);
            const bool isHit = (r == hitRow_ && c == hitCol_ &&
                                game.IsGameOver() && !game.IsWon());
            const bool showMine =
                mine && game.IsGameOver() &&
                mark != MineSweeperGame::Mark::Flag;
            if (!revealed && !showMine) {
                SDL_Color fill = tileFill;
                if (r == hRow && c == hCol) fill = LightC(fill, 0.07f);
                dl->AddRectFilled(ImVec2(x0, y0), ImVec2(x1, y1c),
                                  ColU32(fill), rounding);
                dl->AddRect(ImVec2(x0, y0), ImVec2(x1, y1c),
                            ColU32(tileBorder), rounding, 0, borderTh);
                if (mark == MineSweeperGame::Mark::Flag) {
                    DrawFlag(dl, x0, y0, x1, y1c, static_cast<float>(cell),
                             dark, t.widgetText);
                } else if (mark == MineSweeperGame::Mark::Question) {
                    const ImVec2 ts = font->CalcTextSizeA(numFs, FLT_MAX, 0.0f, "?");
                    dl->AddText(font, numFs,
                                ImVec2((x0 + x1 - ts.x) * 0.5f,
                                       (y0 + y1c - ts.y) * 0.5f),
                                ColU32(t.widgetText), "?");
                }
                continue;
            }
            // 공개 칸(또는 게임오버 지뢰 노출).
            SDL_Color fill = t.appClearBg;
            if (isHit) fill = t.bannerErrBg;
            else if (showMine) fill = dark ? LightC(t.appClearBg, 0.05f)
                                           : DarkC(t.appClearBg, 0.03f);
            dl->AddRectFilled(ImVec2(x0, y0), ImVec2(x1, y1c), ColU32(fill),
                              rounding);
            dl->AddRect(ImVec2(x0, y0), ImVec2(x1, y1c), ColU32(openBorder),
                        rounding, 0, borderTh);
            if (showMine) {
                DrawMine(dl, x0, y0, x1, y1c, static_cast<float>(cell),
                         ColU32(isHit ? t.bannerText : t.widgetText),
                         ColU32(fill));
                continue;
            }
            const int adj = game.GetAdjacent(r, c);
            if (adj > 0) {
                char ch[2] = { static_cast<char>('0' + adj), '\0' };
                const MsRGB& nc = numPal[adj];
                const ImVec2 ts = font->CalcTextSizeA(numFs, FLT_MAX, 0.0f, ch);
                dl->AddText(font, numFs,
                            ImVec2((x0 + x1 - ts.x) * 0.5f,
                                   (y0 + y1c - ts.y) * 0.5f),
                            IM_COL32(nc.r, nc.g, nc.b, 255), ch);
            }
        }
    }

    // ---- 보드 입력 ----
    if (!gameOverShown_) {
        ImGui::SetCursorScreenPos(ImVec2(static_cast<float>(bx),
                                         static_cast<float>(by)));
        ImGui::InvisibleButton("##board", ImVec2(static_cast<float>(boardW),
                                                 static_cast<float>(boardH)),
                               ImGuiButtonFlags_MouseButtonLeft |
                                   ImGuiButtonFlags_MouseButtonRight |
                                   ImGuiButtonFlags_MouseButtonMiddle);
        if (ImGui::IsItemHovered()) {
            const ImVec2 mp = ImGui::GetIO().MousePos;
            const int r = static_cast<int>((mp.y - by) / cell);
            const int c = static_cast<int>((mp.x - bx) / cell);
            if (r >= 0 && r < rows && c >= 0 && c < cols) {
                if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
                    if (ImGui::IsMouseDown(ImGuiMouseButton_Right) ||
                        game.IsRevealed(r, c)) {
                        TryChord(r, c);
                    } else {
                        DoReveal(r, c);
                    }
                } else if (ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
                    if (ImGui::IsMouseDown(ImGuiMouseButton_Left))
                        TryChord(r, c);
                    else
                        DoMark(r, c);
                } else if (ImGui::IsMouseClicked(ImGuiMouseButton_Middle)) {
                    TryChord(r, c);
                }
            }
        }
    }

    // ---- 게임오버 오버레이 ----
    if (gameOverShown_) {
        dl->AddRectFilled(ImVec2(0, 0), ImVec2(w, h), IM_COL32(0, 0, 0, 140));
        const char* title = won_ ? "승리!" : "게임 오버";
        const float titleFs = fs * 1.35f;
        const ImVec2 tsz = font->CalcTextSizeA(titleFs, FLT_MAX, 0.0f, title);
        const ImVec2 dsz = ImGui::CalcTextSize(overlayDetail_.c_str());
        const float cardW =
            std::min(w - margin * 2.0f,
                     std::max(jk::text::ScaleUiPxF(300.0f),
                              std::max(tsz.x, dsz.x) + margin * 3.0f));
        const float cardH =
            margin + tsz.y + gap + dsz.y + gap + row1H + margin;
        const float cx0 = (w - cardW) * 0.5f;
        const float cy0 = (h - cardH) * 0.5f;
        const SDL_Color cardFill =
            dark ? LightC(t.appClearBg, 0.10f) : t.windowClientBg;
        const float rad = jk::text::ScaleUiPxF(14.0f);
        dl->AddRectFilled(ImVec2(cx0, cy0), ImVec2(cx0 + cardW, cy0 + cardH),
                          ColU32(cardFill), rad);
        dl->AddRect(ImVec2(cx0, cy0), ImVec2(cx0 + cardW, cy0 + cardH),
                    ColU32(tileBorder), rad, 0, std::max(1.5f, 1.5f * s));
        dl->AddText(font, titleFs,
                    ImVec2(cx0 + (cardW - tsz.x) * 0.5f, cy0 + margin),
                    ColU32(t.widgetText), title);
        dl->AddText(font, fs,
                    ImVec2(cx0 + (cardW - dsz.x) * 0.5f,
                           cy0 + margin + tsz.y + gap),
                    ColU32(t.widgetText), overlayDetail_.c_str());
        const float btnW =
            std::min(cardW - margin * 2.0f, jk::text::ScaleUiPxF(170.0f));
        ImGui::SetCursorScreenPos(
            ImVec2(cx0 + (cardW - btnW) * 0.5f,
                   cy0 + cardH - margin - row1H));
        ImGui::PushStyleColor(ImGuiCol_Button, ColU32(t.selectionBg));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered,
                              ColU32(theme::Lighten(t.selectionBg, 0.12f)));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive,
                              ColU32(DarkC(t.selectionBg, 0.12f)));
        ImGui::PushStyleColor(ImGuiCol_Text, ColU32(t.selectionText));
        if (ImGui::Button("다시 하기", ImVec2(btnW, row1H))) NewGame();
        ImGui::PopStyleColor(4);
        if (ImGui::IsKeyPressed(ImGuiKey_Enter, false) ||
            ImGui::IsKeyPressed(ImGuiKey_Space, false)) {
            NewGame();
        }
    }

    ImGui::PopStyleColor(1);
    ImGui::PopStyleVar(1);   // FrameBorderSize (Begin 이후 푸시)
    ImGui::End();
    ImGui::PopStyleVar(2);   // WindowPadding/BorderSize (Begin 이전 푸시)
}

// ---------------------------------------------------------------------------
// ClientMineSweeperApp
// ---------------------------------------------------------------------------

ClientMineSweeperApp::ClientMineSweeperApp()
    : impl_(std::make_unique<Impl>()) {}
ClientMineSweeperApp::~ClientMineSweeperApp() = default;

void ClientMineSweeperApp::OnInit() {
    impl_->app = this;
    auto main = std::make_unique<JKWindow>("지뢰찾기");
    main->SetWindowRect(JKRect{ 0, 0, jk::text::ScaleUiPx(340),
                                   jk::text::ScaleUiPx(440) });
    main->SetAttrFlags(WA_CHROMELESS);
    SetMainWindow(std::move(main));
    SetTimerInterval(Impl::kTimerMs);

    ImGui::CreateContext();
    jk::theme::ApplyImGuiTheme();
    ImGui::GetIO().IniFilename = nullptr;
    (void)jk::text::AddImGuiKoreanFont(ImGui::GetIO().Fonts);

    // 지난 난이도 복원(저장 없이 적용) — 창 크기도 그 난이도에 맞춰 요청.
    const int diff = MinesweeperLoadLastDifficulty();
    impl_->game.SetDifficulty(
        static_cast<MineSweeperGame::Difficulty>(diff));
    impl_->NewGame();
    int w = 0, h = 0;
    Impl::DesiredSize(diff, &w, &h);
    impl_->RequestSelfResize(w, h);
}

void ClientMineSweeperApp::OnClose() {
    if (impl_->imguiReady_) {
        ImGui_ImplJKWindow_Shutdown();
        ImGui::DestroyContext();
        impl_->imguiReady_ = false;
    }
}

void ClientMineSweeperApp::OnThemeChanged() {
    jk::theme::ApplyImGuiTheme();
    impl_->frameDirty_ = true;
}

void ClientMineSweeperApp::OnDisplayScaleChanged() { impl_->frameDirty_ = true; }

bool ClientMineSweeperApp::PreProcessMessage(const JKEvent& ev) {
    if (ev.type == JKEventType::Timer) {
        impl_->Tick(Impl::kTimerMs);
        impl_->DrainAgentReplies();
        if (impl_->declDirty_) impl_->RegisterAgentTools(Surface());
    } else {
        impl_->frameDirty_ = true;
    }
    ImGui_ImplJKWindow_ProcessJKEvent(ev);
    return true;
}

bool ClientMineSweeperApp::IsFrameDirty() const { return impl_->frameDirty_; }

void ClientMineSweeperApp::OnFrameCommitted() { impl_->frameDirty_ = false; }

void ClientMineSweeperApp::RenderOverlay(SDL_Renderer* renderer, int w, int h) {
    if (!impl_->imguiReady_) {
        if (!ImGui_ImplJKWindow_Init(renderer)) return;
        impl_->imguiReady_ = true;
    }
    ImGui_ImplJKWindow_NewFrame(1.0f / 60.0f, w, h);
    ImGui::NewFrame();
    impl_->BuildUi(static_cast<float>(w), static_cast<float>(h));
    ImGui::Render();
    ImGui_ImplJKWindow_RenderDrawData(ImGui::GetDrawData(), renderer);
}

bool ClientMineSweeperApp::OnAgentToolCall(const std::string& tool,
                                           const std::string& argsJson,
                                           std::string& resultJson) {
    if (tool == "act") {
        const agent::AgentJson args(argsJson.empty() ? "{}" : argsJson);
        std::string kind;
        int row = 0, col = 0;
        if (!args.ok() || !args.GetStr("kind", kind) ||
            !args.GetInt("row", row) || !args.GetInt("col", col)) {
            resultJson = "{\"ok\":true,\"error\":\"bad_args\"}";
            return true;
        }
        return impl_->HandleAct(kind, row, col, resultJson);
    }
    if (tool == "snapshot") {
        return impl_->Snapshot(resultJson);
    }
    resultJson = "{\"ok\":true,\"error\":\"unsupported_tool\",\"tool\":\"" +
                 JsonEsc(tool) + "\"}";
    return true;
}

}  // namespace jk
