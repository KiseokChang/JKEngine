// ClientTetrisApp.cpp — 테트리스 클라 UI (ImGui 재작성, 2026-12-20).
//
// 사용자 "디자인이 너무 구림" — 레거시 JKDC(Win95 3D 툴바·회색)를 갤러리·설정과
// 같은 디자인 시스템(theme::current() 토큰·ImGui 한글 폰트·10-foot 치수)으로
// 재작성. 게임 모델은 TetrisGame(순수) 그대로, 터치/마우스 버튼 + 키보드 조작,
// 다음 조각 패널, 일시정지/게임오버 오버레이, 최고점 영속(state/games.json).
#include <apps/ClientTetrisApp.h>

#include <apps/TetrisApp.h>       // TetrisGame (순수 모델)
#include <JKTextAtlas.h>          // ScaleUiPx/AppContentTopOffset
#include <text/JKImGuiFont.h>     // ImGui 한글 폰트 정본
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

namespace jk {
namespace {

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

}  // namespace

class ClientTetrisApp::Impl {
public:
    ClientTetrisApp* app = nullptr;
    TetrisGame game;
    bool paused = false;
    bool gameOverShown_ = false;
    int best_ = 0;
    int fallAccumMs_ = 0;

    bool imguiReady_ = false;
    bool frameDirty_ = true;

    uint32_t nextResizeSeq_ = 0;
    uint32_t resizeQueryInFlight_ = 0;
    static constexpr int kTimerMs = 50;

    void RequestSelfResize(int w, int h) {
        jk::client::JKClientSurface* surface = app ? app->Surface() : nullptr;
        if (!surface || !surface->IsConnected()) return;
        if (resizeQueryInFlight_ != 0) return;
        const uint32_t id = 0x5F100000u + nextResizeSeq_++;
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

    static void DesiredSize(int* outW, int* outH) {
        const float s = jk::text::LiveImGuiScale();
        const int top = jk::text::AppContentTopOffset();
        const int margin = jk::text::ScaleUiPx(14);
        const int gap = static_cast<int>(jk::text::ScaleUiPxF(8.0f));
        const int rowH = static_cast<int>(jk::text::ScaleUiPxF(44.0f));
        const int cell = jk::text::ScaleUiPx(24);
        const int sideW = jk::text::ScaleUiPx(96);
        const int fontH = static_cast<int>(std::lround(16.0f * s));
        const int pad = static_cast<int>(std::lround(28.0f * s));
        const int btnPad = static_cast<int>(std::lround(40.0f * s));
        const int headerMinW =
            margin * 2 + gap * 4 +
            static_cast<int>(std::lround(5.3 * fontH)) + pad +
            static_cast<int>(std::lround(3.5 * fontH)) + pad +
            static_cast<int>(std::lround(5.3 * fontH)) + pad +
            static_cast<int>(std::lround(4.0 * fontH)) + btnPad +
            static_cast<int>(std::lround(4.3 * fontH)) + btnPad;
        const int playMinW =
            margin * 2 + cell * TetrisGame::kCols + gap * 2 + sideW;
        *outW = std::max(headerMinW, playMinW);
        *outH = top + gap / 2 + rowH + gap + cell * TetrisGame::kRows + gap +
                rowH + margin;
    }

    void NewGame() {
        game.NewGame();
        paused = false;
        gameOverShown_ = false;
        fallAccumMs_ = 0;
        frameDirty_ = true;
    }

    void ShowGameOver() {
        gameOverShown_ = true;
        if (game.GetScore() > best_) {
            best_ = game.GetScore();
            TetrisSaveBestScore(best_);
        }
        frameDirty_ = true;
    }

    void AfterMove(bool moved) {
        if (!moved) return;
        frameDirty_ = true;
        if (game.IsGameOver() && !gameOverShown_) ShowGameOver();
    }

    void Tick(int deltaMs) {
        if (paused || gameOverShown_ || game.IsGameOver()) return;
        fallAccumMs_ += deltaMs;
        while (!game.IsGameOver()) {
            const int interval =
                std::max(50, static_cast<int>(game.GetTimerInterval()));
            if (fallAccumMs_ < interval) break;
            fallAccumMs_ -= interval;
            if (game.Tick()) frameDirty_ = true;
        }
        if (game.IsGameOver() && !gameOverShown_) ShowGameOver();
    }

    void BuildUi(float w, float h);
};

void ClientTetrisApp::Impl::BuildUi(float w, float h) {
    const auto& t = jk::theme::current();
    const float s = jk::text::LiveImGuiScale();
    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(ImVec2(w, h));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    const bool open = ImGui::Begin(
        "##tetris", nullptr,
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
    const float rowH = jk::text::ScaleUiPxF(44.0f);
    const float top = std::max(jk::text::ScaleUiPxF(12.0f),
                               static_cast<float>(jk::text::AppContentTopOffset()));
    const auto& bg = t.appClearBg;
    const bool dark = IsDarkC(bg);
    const SDL_Color cardFill = dark ? LightC(bg, 0.10f) : DarkC(bg, 0.06f);
    const SDL_Color cardBorder = MixC(cardFill, t.widgetText, 0.22f);
    const SDL_Color gridLine = MixC(bg, t.widgetText, 0.14f);
    // [2026-12-20 폰 classic 테마] widgetFace == appClearBg면 버튼 면이 배경에
    // 묻힘 — 카드 면(cardFill)+1px 테두리(cardBorder)로 어포던스 보강.
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.0f);
    ImGui::PushStyleColor(ImGuiCol_Border, ColU32(cardBorder));

    dl->AddRectFilled(ImVec2(0, 0), ImVec2(w, h), ColU32(bg));

    // ---- 헤더: 상태 칩 + 일시정지/새 게임 ----
    const float y1 = top + gap * 0.5f;
    auto drawPill = [&](float x, const std::string& text) -> float {
        const ImVec2 ts = ImGui::CalcTextSize(text.c_str());
        const float padX = jk::text::ScaleUiPxF(14.0f);
        const float pw = ts.x + padX * 2.0f;
        const float rad = rowH * 0.5f;
        dl->AddRectFilled(ImVec2(x, y1), ImVec2(x + pw, y1 + rowH),
                          ColU32(cardFill), rad);
        dl->AddRect(ImVec2(x, y1), ImVec2(x + pw, y1 + rowH),
                    ColU32(cardBorder), rad, 0, std::max(1.0f, 1.2f * s));
        dl->AddText(font, fs, ImVec2(x + padX, y1 + (rowH - ts.y) * 0.5f),
                    ColU32(t.widgetText), text.c_str());
        return x + pw;
    };
    char scoreBuf[64], levelBuf[64], bestBuf[64];
    const int shownBest = std::max(best_, game.GetScore());
    std::snprintf(scoreBuf, sizeof(scoreBuf), "점수 %d", game.GetScore());
    std::snprintf(levelBuf, sizeof(levelBuf), "레벨 %d", game.GetLevel());
    std::snprintf(bestBuf, sizeof(bestBuf), "최고 %d", shownBest);
    float px = margin;
    px = drawPill(px, scoreBuf) + gap;
    px = drawPill(px, levelBuf) + gap;
    drawPill(px, bestBuf);

    // 우측 버튼: 새 게임(가장 우측) + 일시정지(그 왼쪽).
    auto accentButton = [&](const char* lbl, float x, float bw) -> bool {
        ImGui::SetCursorScreenPos(ImVec2(x, y1));
        ImGui::PushStyleColor(ImGuiCol_Button, ColU32(t.selectionBg));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered,
                              ColU32(theme::Lighten(t.selectionBg, 0.12f)));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive,
                              ColU32(DarkC(t.selectionBg, 0.12f)));
        ImGui::PushStyleColor(ImGuiCol_Text, ColU32(t.selectionText));
        const bool clicked = ImGui::Button(lbl, ImVec2(bw, rowH));
        ImGui::PopStyleColor(4);
        return clicked;
    };
    auto plainButton = [&](const char* lbl, float x, float bw,
                           bool active) -> bool {
        const SDL_Color fill = active ? t.selectionBg : cardFill;
        const SDL_Color fg = active ? t.selectionText : t.widgetText;
        ImGui::SetCursorScreenPos(ImVec2(x, y1));
        ImGui::PushStyleColor(ImGuiCol_Button, ColU32(fill));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered,
                              ColU32(theme::Lighten(fill, 0.10f)));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive,
                              ColU32(DarkC(fill, 0.12f)));
        ImGui::PushStyleColor(ImGuiCol_Text, ColU32(fg));
        const bool clicked = ImGui::Button(lbl, ImVec2(bw, rowH));
        ImGui::PopStyleColor(4);
        return clicked;
    };
    {
        const char* newLbl = "새 게임";
        const ImVec2 nts = ImGui::CalcTextSize(newLbl);
        const float newW = std::max(jk::text::ScaleUiPxF(84.0f),
                                    nts.x + jk::text::ScaleUiPxF(32.0f));
        const float newX = w - margin - newW;
        const char* pauseLbl = paused ? "계속" : "일시정지";
        const ImVec2 pts = ImGui::CalcTextSize("일시정지");
        const float pauseW = std::max(jk::text::ScaleUiPxF(84.0f),
                                      pts.x + jk::text::ScaleUiPxF(32.0f));
        const float pauseX = newX - gap - pauseW;
        if (plainButton(pauseLbl, pauseX, pauseW, paused)) {
            if (!gameOverShown_ && !game.IsGameOver()) paused = !paused;
            frameDirty_ = true;
        }
        if (accentButton(newLbl, newX, newW)) NewGame();
    }

    // ---- 키보드 ----
    if (gameOverShown_) {
        if (ImGui::IsKeyPressed(ImGuiKey_Enter, false) ||
            ImGui::IsKeyPressed(ImGuiKey_Space, false)) {
            NewGame();
        }
    } else if (paused) {
        if (ImGui::IsKeyPressed(ImGuiKey_P, false) ||
            ImGui::IsKeyPressed(ImGuiKey_Enter, false)) {
            paused = false;
            frameDirty_ = true;
        }
    } else {
        bool moved = false;
        if (ImGui::IsKeyPressed(ImGuiKey_LeftArrow, true))
            moved |= game.MoveLeft();
        if (ImGui::IsKeyPressed(ImGuiKey_RightArrow, true))
            moved |= game.MoveRight();
        if (ImGui::IsKeyPressed(ImGuiKey_UpArrow, false))
            moved |= game.RotateClockwise();
        if (ImGui::IsKeyPressed(ImGuiKey_DownArrow, true))
            moved |= game.SoftDrop();
        if (ImGui::IsKeyPressed(ImGuiKey_Space, false))
            moved |= game.HardDrop();
        if (ImGui::IsKeyPressed(ImGuiKey_P, false)) {
            paused = true;
            frameDirty_ = true;
        }
        AfterMove(moved);
    }

    // ---- 레이아웃: 보드 + 다음 패널 ----
    const float boardTop = y1 + rowH + gap;
    const float controlsH = rowH;
    const float availW = std::max(1.0f, w - margin * 2.0f);
    const float availH =
        std::max(1.0f, h - boardTop - controlsH - gap - margin);
    const int sideW = std::max(1, jk::text::ScaleUiPx(96));
    int cell = jk::text::ScaleUiPx(24);
    cell = std::min(cell,
                    static_cast<int>((availW - gap * 2.0f - sideW) /
                                     TetrisGame::kCols));
    cell = std::min(cell, static_cast<int>(availH / TetrisGame::kRows));
    cell = std::max(cell, 10);
    const int boardW = cell * TetrisGame::kCols;
    const int boardH = cell * TetrisGame::kRows;
    const int totalW = static_cast<int>(boardW + gap * 2.0f + sideW);
    const int startX = static_cast<int>(
        margin + std::max(0.0f, (availW - totalW) * 0.5f));
    const int bx = startX;
    const int by = static_cast<int>(
        boardTop + std::max(0.0f, (availH - boardH) * 0.5f));
    const float pad = jk::text::ScaleUiPxF(6.0f);
    const float cardRad = jk::text::ScaleUiPxF(10.0f);

    // 보드 배경 카드 + 격자선.
    dl->AddRectFilled(ImVec2(bx - pad, by - pad),
                      ImVec2(bx + boardW + pad, by + boardH + pad),
                      ColU32(cardFill), cardRad);
    dl->AddRect(ImVec2(bx - pad, by - pad),
                ImVec2(bx + boardW + pad, by + boardH + pad),
                ColU32(cardBorder), cardRad, 0, std::max(1.0f, s));
    for (int c = 1; c < TetrisGame::kCols; ++c) {
        const float x = bx + c * cell;
        dl->AddLine(ImVec2(x, by), ImVec2(x, by + boardH), ColU32(gridLine),
                    1.0f);
    }
    for (int r = 1; r < TetrisGame::kRows; ++r) {
        const float y = by + r * cell;
        dl->AddLine(ImVec2(bx, y), ImVec2(bx + boardW, y), ColU32(gridLine),
                    1.0f);
    }

    auto drawBlock = [&](float x0, float y0, float size,
                         const SDL_Color& base) {
        const float inset = std::max(1.0f, s * 0.8f);
        const float rad = std::max(2.0f, size * 0.16f);
        const ImVec2 p0(x0 + inset, y0 + inset);
        const ImVec2 p1(x0 + size - inset, y0 + size - inset);
        dl->AddRectFilled(p0, p1, ColU32(base), rad);
        dl->AddRect(p0, p1, ColU32(DarkC(base, 0.35f)), rad, 0,
                    std::max(1.0f, s));
        dl->AddRectFilled(ImVec2(p0.x + inset, p0.y + inset),
                          ImVec2(p1.x - inset,
                                 p0.y + (p1.y - p0.y) * 0.30f),
                          ColU32(LightC(base, 0.30f), 90), rad * 0.6f);
    };

    // 잠긴 블록.
    const auto& board = game.GetBoard();
    for (int r = 0; r < TetrisGame::kRows; ++r) {
        for (int c = 0; c < TetrisGame::kCols; ++c) {
            const auto& cellData = board[r][c];
            if (!cellData.filled) continue;
            SDL_Color col{ cellData.r, cellData.g, cellData.b, 255 };
            if (dark) col = LightC(col, 0.12f);
            drawBlock(bx + c * cell, by + r * cell, static_cast<float>(cell),
                      col);
        }
    }
    // 현재 조각.
    if (!game.IsGameOver() && !gameOverShown_) {
        const auto& p = game.GetCurrentPiece();
        uint8_t pr = 0, pg = 0, pb = 0;
        TetrisGame::GetPieceColor(p.type, pr, pg, pb);
        SDL_Color col{ pr, pg, pb, 255 };
        if (dark) col = LightC(col, 0.12f);
        for (int y = 0; y < 4; ++y) {
            for (int x = 0; x < 4; ++x) {
                if (!TetrisGame::ShapeCell(p.type, p.rotation, y, x)) continue;
                const int br = p.row + y;
                const int bc = p.col + x;
                if (br < 0 || br >= TetrisGame::kRows || bc < 0 ||
                    bc >= TetrisGame::kCols)
                    continue;
                drawBlock(bx + bc * cell, by + br * cell,
                          static_cast<float>(cell), col);
            }
        }
    }

    // 다음 조각 패널.
    {
        const int miniCell = std::max(6, cell / 2);
        const float boxH = 4.0f * miniCell;
        const float titleH = fs + gap;
        const float panelW = std::max(static_cast<float>(sideW),
                                      boxH + jk::text::ScaleUiPxF(28.0f));
        const float panelH = titleH + boxH + jk::text::ScaleUiPxF(24.0f);
        const float px0 = bx + boardW + gap * 2.0f;
        const float py0 = static_cast<float>(by);
        dl->AddRectFilled(ImVec2(px0, py0), ImVec2(px0 + panelW, py0 + panelH),
                          ColU32(cardFill), cardRad);
        dl->AddRect(ImVec2(px0, py0), ImVec2(px0 + panelW, py0 + panelH),
                    ColU32(cardBorder), cardRad, 0, std::max(1.0f, s));
        const char* title = "다음";
        const ImVec2 ts = ImGui::CalcTextSize(title);
        dl->AddText(font, fs,
                    ImVec2(px0 + (panelW - ts.x) * 0.5f,
                           py0 + jk::text::ScaleUiPxF(8.0f)),
                    ColU32(t.widgetText), title);
        const TetrisGame::PieceType nt = game.GetNextType();
        uint8_t nr = 0, ng = 0, nb = 0;
        TetrisGame::GetPieceColor(nt, nr, ng, nb);
        SDL_Color ncol{ nr, ng, nb, 255 };
        if (dark) ncol = LightC(ncol, 0.12f);
        int minx = 4, maxx = -1, miny = 4, maxy = -1;
        for (int y = 0; y < 4; ++y) {
            for (int x = 0; x < 4; ++x) {
                if (TetrisGame::ShapeCell(nt, 0, y, x)) {
                    minx = std::min(minx, x);
                    maxx = std::max(maxx, x);
                    miny = std::min(miny, y);
                    maxy = std::max(maxy, y);
                }
            }
        }
        if (maxx >= minx && maxy >= miny) {
            const float bw = (maxx - minx + 1) * static_cast<float>(miniCell);
            const float bh = (maxy - miny + 1) * static_cast<float>(miniCell);
            const float ox = px0 + (panelW - bw) * 0.5f;
            const float oy = py0 + titleH + jk::text::ScaleUiPxF(8.0f) +
                             (boxH - bh) * 0.5f;
            for (int y = miny; y <= maxy; ++y) {
                for (int x = minx; x <= maxx; ++x) {
                    if (!TetrisGame::ShapeCell(nt, 0, y, x)) continue;
                    drawBlock(ox + (x - minx) * miniCell,
                              oy + (y - miny) * miniCell,
                              static_cast<float>(miniCell), ncol);
                }
            }
        }
    }

    // ---- 하단 조작 버튼(터치/마우스) ----
    {
        const float ctrlY = h - margin - controlsH;
        const float segW = (w - margin * 2.0f - gap * 4.0f) / 5.0f;
        static const char* kCtrl[5] = { "왼쪽", "회전", "아래", "오른쪽",
                                        "낙하" };
        ImGui::BeginDisabled(paused || gameOverShown_ || game.IsGameOver());
        for (int i = 0; i < 5; ++i) {
            const SDL_Color fill = cardFill;
            ImGui::SetCursorScreenPos(ImVec2(margin + i * (segW + gap), ctrlY));
            ImGui::PushID(i);
            ImGui::PushStyleColor(ImGuiCol_Button, ColU32(fill));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered,
                                  ColU32(theme::Lighten(fill, 0.10f)));
            ImGui::PushStyleColor(ImGuiCol_ButtonActive,
                                  ColU32(DarkC(fill, 0.12f)));
            ImGui::PushStyleColor(ImGuiCol_Text, ColU32(t.widgetText));
            const bool clicked =
                ImGui::Button(kCtrl[i], ImVec2(segW, controlsH));
            ImGui::PopStyleColor(4);
            ImGui::PopID();
            if (clicked) {
                bool moved = false;
                switch (i) {
                    case 0: moved = game.MoveLeft(); break;
                    case 1: moved = game.RotateClockwise(); break;
                    case 2: moved = game.SoftDrop(); break;
                    case 3: moved = game.MoveRight(); break;
                    case 4: moved = game.HardDrop(); break;
                    default: break;
                }
                AfterMove(moved);
            }
        }
        ImGui::EndDisabled();
    }

    // ---- 일시정지 오버레이(보드 위) ----
    if (paused && !gameOverShown_) {
        dl->AddRectFilled(ImVec2(bx - pad, by - pad),
                          ImVec2(bx + boardW + pad, by + boardH + pad),
                          IM_COL32(0, 0, 0, 150), cardRad);
        const float bigFs = fs * 1.35f;
        const char* msg = "일시정지";
        const ImVec2 ms = font->CalcTextSizeA(bigFs, FLT_MAX, 0.0f, msg);
        dl->AddText(font, bigFs,
                    ImVec2(bx + (boardW - ms.x) * 0.5f,
                           by + boardH * 0.5f - ms.y),
                    ColU32(t.widgetText), msg);
        const char* hint = "계속 버튼 또는 P";
        const ImVec2 hs = ImGui::CalcTextSize(hint);
        dl->AddText(font, fs,
                    ImVec2(bx + (boardW - hs.x) * 0.5f,
                           by + boardH * 0.5f + gap),
                    ColU32(MixC(t.widgetText, bg, 0.25f)), hint);
    }

    // ---- 게임오버 오버레이 ----
    if (gameOverShown_) {
        dl->AddRectFilled(ImVec2(0, 0), ImVec2(w, h), IM_COL32(0, 0, 0, 140));
        const char* title = "게임 오버";
        char detail[96];
        std::snprintf(detail, sizeof(detail), "점수 %d · 최고 %d",
                      game.GetScore(), shownBest);
        const float titleFs = fs * 1.35f;
        const ImVec2 tsz = font->CalcTextSizeA(titleFs, FLT_MAX, 0.0f, title);
        const ImVec2 dsz = ImGui::CalcTextSize(detail);
        const float cardW =
            std::min(w - margin * 2.0f,
                     std::max(jk::text::ScaleUiPxF(300.0f),
                              std::max(tsz.x, dsz.x) + margin * 3.0f));
        const float cardH =
            margin + tsz.y + gap + dsz.y + gap + rowH + margin;
        const float cx0 = (w - cardW) * 0.5f;
        const float cy0 = (h - cardH) * 0.5f;
        dl->AddRectFilled(ImVec2(cx0, cy0), ImVec2(cx0 + cardW, cy0 + cardH),
                          ColU32(cardFill), cardRad);
        dl->AddRect(ImVec2(cx0, cy0), ImVec2(cx0 + cardW, cy0 + cardH),
                    ColU32(cardBorder), cardRad, 0, std::max(1.5f, 1.5f * s));
        dl->AddText(font, titleFs,
                    ImVec2(cx0 + (cardW - tsz.x) * 0.5f, cy0 + margin),
                    ColU32(t.widgetText), title);
        dl->AddText(font, fs,
                    ImVec2(cx0 + (cardW - dsz.x) * 0.5f,
                           cy0 + margin + tsz.y + gap),
                    ColU32(t.widgetText), detail);
        const float btnW =
            std::min(cardW - margin * 2.0f, jk::text::ScaleUiPxF(170.0f));
        ImGui::SetCursorScreenPos(
            ImVec2(cx0 + (cardW - btnW) * 0.5f,
                   cy0 + cardH - margin - rowH));
        ImGui::PushStyleColor(ImGuiCol_Button, ColU32(t.selectionBg));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered,
                              ColU32(theme::Lighten(t.selectionBg, 0.12f)));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive,
                              ColU32(DarkC(t.selectionBg, 0.12f)));
        ImGui::PushStyleColor(ImGuiCol_Text, ColU32(t.selectionText));
        if (ImGui::Button("다시 하기", ImVec2(btnW, rowH))) NewGame();
        ImGui::PopStyleColor(4);
    }

    ImGui::PopStyleColor(1);
    ImGui::PopStyleVar(1);   // FrameBorderSize (Begin 이후 푸시)
    ImGui::End();
    ImGui::PopStyleVar(2);   // WindowPadding/BorderSize (Begin 이전 푸시)
}

// ---------------------------------------------------------------------------
// ClientTetrisApp
// ---------------------------------------------------------------------------

ClientTetrisApp::ClientTetrisApp() : impl_(std::make_unique<Impl>()) {}
ClientTetrisApp::~ClientTetrisApp() = default;

void ClientTetrisApp::OnInit() {
    impl_->app = this;
    auto main = std::make_unique<JKWindow>("테트리스");
    main->SetWindowRect(JKRect{ 0, 0, jk::text::ScaleUiPx(400),
                                   jk::text::ScaleUiPx(560) });
    main->SetAttrFlags(WA_CHROMELESS);
    SetMainWindow(std::move(main));
    SetTimerInterval(Impl::kTimerMs);

    ImGui::CreateContext();
    jk::theme::ApplyImGuiTheme();
    ImGui::GetIO().IniFilename = nullptr;
    (void)jk::text::AddImGuiKoreanFont(ImGui::GetIO().Fonts);

    impl_->best_ = TetrisLoadBestScore();
    impl_->NewGame();
    int w = 0, h = 0;
    Impl::DesiredSize(&w, &h);
    impl_->RequestSelfResize(w, h);
}

void ClientTetrisApp::OnClose() {
    if (impl_->imguiReady_) {
        ImGui_ImplJKWindow_Shutdown();
        ImGui::DestroyContext();
        impl_->imguiReady_ = false;
    }
}

void ClientTetrisApp::OnThemeChanged() {
    jk::theme::ApplyImGuiTheme();
    impl_->frameDirty_ = true;
}

void ClientTetrisApp::OnDisplayScaleChanged() { impl_->frameDirty_ = true; }

bool ClientTetrisApp::PreProcessMessage(const JKEvent& ev) {
    if (ev.type == JKEventType::Timer) {
        impl_->Tick(Impl::kTimerMs);
        impl_->DrainAgentReplies();
    } else {
        impl_->frameDirty_ = true;
    }
    ImGui_ImplJKWindow_ProcessJKEvent(ev);
    return true;
}

bool ClientTetrisApp::IsFrameDirty() const { return impl_->frameDirty_; }

void ClientTetrisApp::OnFrameCommitted() { impl_->frameDirty_ = false; }

void ClientTetrisApp::RenderOverlay(SDL_Renderer* renderer, int w, int h) {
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

}  // namespace jk
