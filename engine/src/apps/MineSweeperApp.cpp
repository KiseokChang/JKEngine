#include <apps/MineSweeperApp.h>

#include <apps/AppLauncherItem.h>
#include <apps/AppUtil.h>
#include <apps/TetrisApp.h>
#include <JKApplication.h>
#include <JKButton.h>
#include <JKMessageBox.h>
#include <JKResourceCache.h>
#include <JKSoundManager.h>
#include <JKTextAtlas.h>   // ChromeTitleBarHeight (T3 fix r1 — 밴드 산식 진실원)
#include <JKStatic.h>
#include <JKWindow.h>
#include <fs/JKFs.h>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <JKTypes.h>
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <queue>
#include <random>
#include <utility>
#include <vector>

namespace jk {

namespace {

constexpr int kButtonAreaHeight = 36;
constexpr int kButtonTopY = 4;
constexpr int kMargin = 10;
constexpr int kCellSize = 24;
// [2026-11-28] 최고 기록 영속 — state/games.json {"ms_best_<diff>":초}.
namespace {
std::string MsStatePath() {
#if defined(__ANDROID__)
    // [2026-12-20] APK state seam: GetExecutablePath = app_process 읽기전용
    // 경로 — CWD(app-private files) 상대가 정본(서버 StateDir 규약과 동일).
    return "state/games.json";
#endif
    const std::string exe = jk::fs::GetExecutablePath();
    std::string base;
    if (!exe.empty()) {
        // Windows '\' + posix '/' — 단일 '/'만 찾던 결함(빈 base → cwd 유출).
        const size_t cut = exe.find_last_of("/\\");
        if (cut != std::string::npos) base = exe.substr(0, cut);
    }
    return base.empty() ? std::string("state/games.json")
                        : base + "/state/games.json";
}
int MsLoadBest(const std::string& k) {
    std::ifstream in(MsStatePath());
    if (!in) return 0;
    std::stringstream ss;
    ss << in.rdbuf();
    const std::string body = ss.str();
    const std::string key = std::string("\"") + k + "\":";
    const auto p = body.find(key);
    return p == std::string::npos ? 0 : std::atoi(body.c_str() + p + key.size());
}
void MsSaveBest(const std::string& k, int v) {
    std::error_code ec;
    const std::string path = MsStatePath();
    std::filesystem::create_directories(std::filesystem::path(path).parent_path(), ec);
    std::ifstream in(path);
    std::stringstream ss;
    if (in) ss << in.rdbuf();
    std::string body = ss.str();
    if (body.empty()) body = "{}";
    const std::string key = std::string("\"") + k + "\"";
    const auto p = body.find(key);
    if (p != std::string::npos) {
        const auto c = body.find(':', p);
        if (c != std::string::npos) {
            const auto e = body.find_first_of(",}", c);
            body = body.substr(0, c + 1) + std::to_string(v) + body.substr(e);
        }
    } else {
        const auto rb = body.rfind('}');
        if (rb != std::string::npos) {
            const std::string entry = std::string("\"") + k + "\":" + std::to_string(v);
            body = body.substr(0, rb) + (body.size() > 2 ? "," : "") + entry + "}";
        }
    }
    std::ofstream out(path, std::ios::trunc);
    if (out) out << body;
}
std::string MsDiffKey(int diff) {   // 0=초급 1=중급 2=고급
    return std::string("ms_best_") + std::to_string(diff);
}
} // namespace

} // namespace

// [2026-12-20] state/games.json 영속 접근자(공용) — 내부 헬퍼 승격.
// (익명 네임스페이스 밖 = 외부 TU 링크 — 내부 헬퍼 MsLoadBest 등은 TU 가시.)
int MinesweeperLoadBest(int diffIndex) {
    if (diffIndex < 0 || diffIndex > 2) return 0;
    return MsLoadBest(MsDiffKey(diffIndex));
}
void MinesweeperSaveBest(int diffIndex, int seconds) {
    if (diffIndex < 0 || diffIndex > 2) return;
    MsSaveBest(MsDiffKey(diffIndex), seconds);
}
int MinesweeperLoadLastDifficulty() {
    const int d = MsLoadBest("ms_last_diff");
    return (d >= 0 && d <= 2) ? d : 0;
}
void MinesweeperSaveLastDifficulty(int diffIndex) {
    if (diffIndex < 0 || diffIndex > 2) return;
    MsSaveBest("ms_last_diff", diffIndex);
}

namespace {

constexpr int kMinWindowWidth = 200;
constexpr int kIconSize = 16;

// Simple container control that fills its client area with its back color.
// Used as the Minesweeper toolbar so the docked top band is visually distinct.
class JKPanel : public JKControl {
public:
    void OnPaintClient(JKDC& dc) override {
        const JKRect client = GetScreenClientRect();
        if (!client.IsEmpty()) {
            dc.SetColor(backR_, backG_, backB_, 255);
            dc.FillRect(client);
        }
        JKControl::OnPaintClient(dc);
    }
};

// Simple 16x16 RGBA icon generators (no external files needed).
std::vector<uint8_t> CreateMineIcon() {
    std::vector<uint8_t> data(kIconSize * kIconSize * 4, 0);
    auto set = [&](int x, int y, uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
        if (x < 0 || x >= kIconSize || y < 0 || y >= kIconSize) return;
        int idx = (y * kIconSize + x) * 4;
        data[idx + 0] = r;
        data[idx + 1] = g;
        data[idx + 2] = b;
        data[idx + 3] = a;
    };
    auto drawCircle = [&](int cx, int cy, int radius, uint8_t r, uint8_t g, uint8_t b) {
        for (int y = -radius; y <= radius; ++y) {
            for (int x = -radius; x <= radius; ++x) {
                if (x * x + y * y <= radius * radius + radius / 2) {
                    set(cx + x, cy + y, r, g, b, 255);
                }
            }
        }
    };
    auto drawLine = [&](int x1, int y1, int x2, int y2, uint8_t r, uint8_t g, uint8_t b) {
        int dx = std::abs(x2 - x1), sx = x1 < x2 ? 1 : -1;
        int dy = -std::abs(y2 - y1), sy = y1 < y2 ? 1 : -1;
        int err = dx + dy;
        while (true) {
            set(x1, y1, r, g, b, 255);
            if (x1 == x2 && y1 == y2) break;
            int e2 = 2 * err;
            if (e2 >= dy) { err += dy; x1 += sx; }
            if (e2 <= dx) { err += dx; y1 += sy; }
        }
    };
    // Black mine body with grey highlight.
    drawCircle(8, 8, 5, 0, 0, 0);
    drawCircle(6, 6, 1, 192, 192, 192);
    // Spikes.
    drawLine(8, 1, 8, 4, 0, 0, 0);
    drawLine(8, 11, 8, 14, 0, 0, 0);
    drawLine(1, 8, 4, 8, 0, 0, 0);
    drawLine(11, 8, 14, 8, 0, 0, 0);
    drawLine(3, 3, 5, 5, 0, 0, 0);
    drawLine(11, 3, 13, 5, 0, 0, 0);
    drawLine(3, 13, 5, 11, 0, 0, 0);
    drawLine(11, 13, 13, 11, 0, 0, 0);
    return data;
}

std::vector<uint8_t> CreateFlagIcon() {
    std::vector<uint8_t> data(kIconSize * kIconSize * 4, 0);
    auto set = [&](int x, int y, uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
        if (x < 0 || x >= kIconSize || y < 0 || y >= kIconSize) return;
        int idx = (y * kIconSize + x) * 4;
        data[idx + 0] = r;
        data[idx + 1] = g;
        data[idx + 2] = b;
        data[idx + 3] = a;
    };
    // Pole.
    for (int y = 2; y < 14; ++y) set(5, y, 0, 0, 0, 255);
    // Base.
    for (int x = 3; x < 8; ++x) set(x, 13, 0, 0, 0, 255);
    // Red flag.
    for (int y = 2; y < 7; ++y) {
        int width = 6 - (y - 2);
        for (int x = 6; x < 6 + width; ++x) set(x, y, 255, 0, 0, 255);
    }
    return data;
}

std::vector<uint8_t> CreateQuestionIcon() {
    std::vector<uint8_t> data(kIconSize * kIconSize * 4, 0);
    auto set = [&](int x, int y, uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
        if (x < 0 || x >= kIconSize || y < 0 || y >= kIconSize) return;
        int idx = (y * kIconSize + x) * 4;
        data[idx + 0] = r;
        data[idx + 1] = g;
        data[idx + 2] = b;
        data[idx + 3] = a;
    };
    auto setRect = [&](int x, int y, int w, int h, uint8_t r, uint8_t g, uint8_t b) {
        for (int yy = y; yy < y + h; ++yy)
            for (int xx = x; xx < x + w; ++xx)
                set(xx, yy, r, g, b, 255);
    };
    // Question mark shape (black).
    setRect(5, 3, 6, 2, 0, 0, 0);   // top bar
    setRect(9, 3, 2, 6, 0, 0, 0);   // right vertical
    setRect(5, 7, 6, 2, 0, 0, 0);   // middle bar
    setRect(5, 7, 2, 4, 0, 0, 0);   // left tail
    setRect(6, 12, 3, 2, 0, 0, 0);  // dot
    return data;
}

struct NumberColor {
    uint8_t r;
    uint8_t g;
    uint8_t b;
};

constexpr NumberColor kNumberColors[9] = {
    {  0,   0,   0}, // 0 unused
    {  0,   0, 255}, // 1 blue
    {  0, 128,   0}, // 2 green
    {255,   0,   0}, // 3 red
    {  0,   0, 128}, // 4 dark blue
    {128,   0,   0}, // 5 maroon
    {  0, 128, 128}, // 6 cyan
    {  0,   0,   0}, // 7 black
    {128, 128, 128}, // 8 gray
};

} // anonymous namespace

// ---------------------------------------------------------------------------
// MineSweeperGame
// ---------------------------------------------------------------------------

MineSweeperGame::MineSweeperGame() {
    Resize(rows_, cols_);
}

MineSweeperGame::Settings MineSweeperGame::GetSettings(Difficulty diff) {
    switch (diff) {
        case Difficulty::Beginner:      return { 9,  9, 10};
        case Difficulty::Intermediate:  return {16, 16, 40};
        case Difficulty::Expert:        return {16, 30, 99};
    }
    return {9, 9, 10};
}

void MineSweeperGame::SetDifficulty(Difficulty diff) {
    difficulty_ = diff;
    Settings s = GetSettings(diff);
    rows_ = s.rows;
    cols_ = s.cols;
    mineCount_ = s.mines;
    Resize(rows_, cols_);
}

void MineSweeperGame::Resize(int rows, int cols) {
    rows_ = rows;
    cols_ = cols;
    mines_.assign(rows_, std::vector<bool>(cols_, false));
    revealed_.assign(rows_, std::vector<bool>(cols_, false));
    marks_.assign(rows_, std::vector<Mark>(cols_, Mark::None));
    adjacent_.assign(rows_, std::vector<uint8_t>(cols_, 0));
}

void MineSweeperGame::Clear() {
    for (int r = 0; r < rows_; ++r) {
        for (int c = 0; c < cols_; ++c) {
            mines_[r][c] = false;
            revealed_[r][c] = false;
            marks_[r][c] = Mark::None;
            adjacent_[r][c] = 0;
        }
    }
    gameOver_ = false;
    won_ = false;
    minesGenerated_ = false;
    revealedCount_ = 0;
    flagCount_ = 0;
}

bool MineSweeperGame::IsValid(int row, int col) const {
    return row >= 0 && row < rows_ && col >= 0 && col < cols_;
}

void MineSweeperGame::NewGame(int firstRow, int firstCol) {
    Clear();
    if (IsValid(firstRow, firstCol)) {
        GenerateMines(firstRow, firstCol);
    }
}

void MineSweeperGame::NewGameWithMines(int rows, int cols,
                                       const std::vector<std::pair<int, int>>& mines) {
    SetDifficulty(Difficulty::Beginner);
    Resize(rows, cols);
    rows_ = rows;
    cols_ = cols;
    mineCount_ = static_cast<int>(mines.size());
    Clear();
    for (const auto& m : mines) {
        if (IsValid(m.first, m.second)) {
            mines_[m.first][m.second] = true;
        }
    }
    ComputeAdjacent();
    minesGenerated_ = true;
}

void MineSweeperGame::GenerateMines(int excludeRow, int excludeCol) {
    std::vector<std::pair<int, int>> candidates;
    candidates.reserve(rows_ * cols_);
    for (int r = 0; r < rows_; ++r) {
        for (int c = 0; c < cols_; ++c) {
            // Exclude the first-clicked cell and its 8 neighbors.
            if (std::abs(r - excludeRow) <= 1 && std::abs(c - excludeCol) <= 1) {
                continue;
            }
            candidates.emplace_back(r, c);
        }
    }

    int count = std::min(mineCount_, static_cast<int>(candidates.size()));
    std::random_device rd;
    std::mt19937 gen(rd());
    std::shuffle(candidates.begin(), candidates.end(), gen);

    for (int i = 0; i < count; ++i) {
        mines_[candidates[i].first][candidates[i].second] = true;
    }
    ComputeAdjacent();
    minesGenerated_ = true;
}

void MineSweeperGame::ComputeAdjacent() {
    for (int r = 0; r < rows_; ++r) {
        for (int c = 0; c < cols_; ++c) {
            if (mines_[r][c]) {
                adjacent_[r][c] = 0;
                continue;
            }
            int count = 0;
            for (int dr = -1; dr <= 1; ++dr) {
                for (int dc = -1; dc <= 1; ++dc) {
                    if (dr == 0 && dc == 0) continue;
                    int nr = r + dr;
                    int nc = c + dc;
                    if (IsValid(nr, nc) && mines_[nr][nc]) ++count;
                }
            }
            adjacent_[r][c] = static_cast<uint8_t>(count);
        }
    }
}

bool MineSweeperGame::OpenCell(int row, int col) {
    if (gameOver_ || !IsValid(row, col)) return false;
    if (revealed_[row][col] || marks_[row][col] != Mark::None) return false;

    if (!minesGenerated_) {
        GenerateMines(row, col);
    }

    if (mines_[row][col]) {
        revealed_[row][col] = true;
        ++revealedCount_;
        gameOver_ = true;
        won_ = false;
        JKSoundManager::GetInstance().PlaySFX("mine_explosion", kAudioBusMine);
        return true;
    }

    // Iterative flood fill: reveal the clicked cell and any connected zeros.
    std::queue<std::pair<int, int>> q;
    q.emplace(row, col);
    while (!q.empty()) {
        auto [r, c] = q.front();
        q.pop();
        if (revealed_[r][c] || marks_[r][c] != Mark::None) continue;
        revealed_[r][c] = true;
        ++revealedCount_;
        if (adjacent_[r][c] == 0) {
            for (int dr = -1; dr <= 1; ++dr) {
                for (int dc = -1; dc <= 1; ++dc) {
                    if (dr == 0 && dc == 0) continue;
                    int nr = r + dr;
                    int nc = c + dc;
                    if (IsValid(nr, nc) && !revealed_[nr][nc] && marks_[nr][nc] == Mark::None) {
                        q.emplace(nr, nc);
                    }
                }
            }
        }
    }

    CheckWin();
    return true;
}

void MineSweeperGame::CycleMark(int row, int col) {
    if (gameOver_ || !IsValid(row, col) || revealed_[row][col]) return;

    Mark oldMark = marks_[row][col];
    Mark newMark;
    switch (oldMark) {
        case Mark::None:    newMark = Mark::Flag; break;
        case Mark::Flag:    newMark = Mark::Question; break;
        case Mark::Question:
        default:            newMark = Mark::None; break;
    }
    marks_[row][col] = newMark;
    if (oldMark == Mark::Flag) --flagCount_;
    if (newMark == Mark::Flag) ++flagCount_;
}

bool MineSweeperGame::ChordReveal(int row, int col) {
    if (gameOver_ || !IsValid(row, col) || !revealed_[row][col]) return false;

    int adj = adjacent_[row][col];
    if (adj == 0) return false;

    int flagCountAround = 0;
    std::vector<std::pair<int, int>> neighbors;
    for (int dr = -1; dr <= 1; ++dr) {
        for (int dc = -1; dc <= 1; ++dc) {
            if (dr == 0 && dc == 0) continue;
            int nr = row + dr;
            int nc = col + dc;
            if (!IsValid(nr, nc)) continue;
            if (marks_[nr][nc] == Mark::Flag) ++flagCountAround;
            else if (!revealed_[nr][nc]) neighbors.emplace_back(nr, nc);
        }
    }

    if (flagCountAround != adj) return false;

    bool openedAny = false;
    for (const auto& n : neighbors) {
        if (OpenCell(n.first, n.second)) openedAny = true;
    }
    return openedAny;
}

void MineSweeperGame::CheckWin() {
    if (gameOver_) return;
    int safeCells = rows_ * cols_ - mineCount_;
    if (revealedCount_ >= safeCells) {
        gameOver_ = true;
        won_ = true;
    }
}

// ---------------------------------------------------------------------------
// MineSweeperGame — 의미 커서 act/snapshot (스펙 2026-09-22-semantic-cursor §3)
// 순수 게임 전이(뷰 배선은 MineGameWindow::Act) — TerminalHangulInput 선례의
// 로직/뷰 분리. 커서는 플랫폼 소유라 게임은 좌표 인자만 소비한다(스펙 §4).
// ---------------------------------------------------------------------------

bool MineSweeperGame::ParseActKind(const std::string& kind, ActKind& out) {
    if (kind == "reveal")   { out = ActKind::Reveal;   return true; }
    if (kind == "flag")     { out = ActKind::Flag;     return true; }
    if (kind == "question") { out = ActKind::Question; return true; }
    if (kind == "clear")    { out = ActKind::Clear;    return true; }
    if (kind == "chord")    { out = ActKind::Chord;    return true; }
    if (kind == "reset")    { out = ActKind::Reset;    return true; }
    return false;
}

const char* MineSweeperGame::Status() const {
    if (!gameOver_) return "playing";
    return won_ ? "won" : "lost";
}

MineSweeperGame::ActOutcome MineSweeperGame::Act(const std::string& kind,
                                                 int row, int col) {
    ActOutcome r;
    ActKind k;
    if (!ParseActKind(kind, k)) {
        r.error = "bad_args";
        return r;
    }
    if (k == ActKind::Reset) {
        // 상태 머신 리셋 전이 (스펙 §8) — 언제든 유효(게임 오버 포함).
        // 첫 개방 때 지뢰를 다시 생성하므로 status는 playing으로 돌아온다.
        // row/col 무시(서버 act 계약상 필수라 (0,0)로 온다).
        NewGame();
        r.ok = true;
        return r;
    }
    if (!IsValid(row, col)) {
        r.error = "bad_grid";   // 서버가 이미 걸러내는 방어선
        return r;
    }
    if (gameOver_) {
        // 리셋 외 전이는 게임 오버 봉쇄(네이티브 RespondMessage와 동일 규약).
        r.error = "bad_state";
        return r;
    }
    if (k == ActKind::Reveal) {
        // 개방은 닫힘+무마크 칸만 — 네이티브 좌클릭 경로(OpenCell)와 동일 규칙.
        // 마크 칸의 개방 요청은 조용한 무시가 아니라 명시 bad_state(에이전트는
        // 무시와 실패를 구별해야 한다).
        if (revealed_[row][col] || marks_[row][col] != Mark::None) {
            r.error = "bad_state";
            return r;
        }
        const int before = revealedCount_;
        if (!OpenCell(row, col)) {
            r.error = "bad_state";
            return r;
        }
        r.ok = true;
        r.opened = revealedCount_ - before;   // 플러드 필 확산 보고 (스펙 §3)
        return r;
    }
    if (k == ActKind::Chord) {
        // 펼치기(스펙 §3 "앱이 kind: chord 선언하면 수용") — 열린 숫자 칸의
        // 주변 깃발 수가 숫자와 일치할 때 무마크 닫힌 이웃을 연다(네이티브
        // ChordReveal과 동일 규칙). 닫힌/마크 칸, 숫자 0 칸, 깃발 수 불일치,
        // 열어낼 이웃이 없으면 명시 bad_state(무시와 실패를 구별 — reveal
        // 주석과 동일 원칙). 이웃에 지뢰가 있으면 폭발도 정상 전이(reveal과
        // 동일 — boom=ok+lost, 에코 status가 lost로 보고).
        const int before = revealedCount_;
        if (!ChordReveal(row, col)) {
            r.error = "bad_state";
            return r;
        }
        r.ok = true;
        r.opened = revealedCount_ - before;
        return r;
    }
    // flag/question/clear — 닫힌 칸의 마크 설정/제거(멱등 — 이미 같은 마크면
    // 무변화 ok; CycleMark의 3상 순환과 달리 kind가 목표 상태를 직접 말한다 —
    // LLM 인자는 의미라 목표 상태가 명시인 편이 재시도 안전하다).
    if (revealed_[row][col]) {
        r.error = "bad_state";
        return r;
    }
    const Mark target = k == ActKind::Flag     ? Mark::Flag
                        : k == ActKind::Question ? Mark::Question
                                                 : Mark::None;
    if (marks_[row][col] != target) {
        if (marks_[row][col] == Mark::Flag) --flagCount_;
        if (target == Mark::Flag) ++flagCount_;
        marks_[row][col] = target;
    }
    r.ok = true;
    r.opened = 1;   // 행위 대상 칸 1개(스펙 — flag/question 계열은 1)
    return r;
}

std::vector<std::string> MineSweeperGame::SnapshotLines() const {
    std::vector<std::string> lines;
    lines.reserve(static_cast<size_t>(rows_));
    for (int r = 0; r < rows_; ++r) {
        std::string line;
        line.reserve(static_cast<size_t>(cols_));
        for (int c = 0; c < cols_; ++c) {
            if (revealed_[r][c]) {
                // 폭발 칸 포함 — 지뢰 칸이 열리는 유일한 경로가 게임 오버다.
                line.push_back(mines_[r][c] ? '*'
                                            : static_cast<char>('0' + adjacent_[r][c]));
            } else if (marks_[r][c] == Mark::Flag) {
                line.push_back('F');
            } else if (marks_[r][c] == Mark::Question) {
                line.push_back('?');
            } else if (gameOver_ && mines_[r][c]) {
                // 게임 종료 후 지뢰 전체 공개 (스펙 §3 read — 패배는 물론
                // 승리 후 미마크 지뢰도; 표준 지뢰찾기 사후 진실원). 깃발 칸은
                // 위의 F가 이긴다(정확한 깃발 식별 — 표준 표기).
                line.push_back('*');
            } else {
                line.push_back('#');
            }
        }
        lines.push_back(std::move(line));
    }
    return lines;
}

bool MineSweeperGame::IsMine(int row, int col) const {
    return IsValid(row, col) && mines_[row][col];
}

bool MineSweeperGame::IsRevealed(int row, int col) const {
    return IsValid(row, col) && revealed_[row][col];
}

MineSweeperGame::Mark MineSweeperGame::GetMark(int row, int col) const {
    if (!IsValid(row, col)) return Mark::None;
    return marks_[row][col];
}

int MineSweeperGame::GetAdjacent(int row, int col) const {
    if (!IsValid(row, col)) return 0;
    return adjacent_[row][col];
}

// ---------------------------------------------------------------------------
// MineGrid
// ---------------------------------------------------------------------------

MineGrid::MineGrid(const JKRect& rect, MineSweeperGame& game,
                   std::function<void()> onChanged,
                   std::function<void(bool)> onGameOver,
                   std::function<void()> onFirstOpen)
    : game_(game), onChanged_(std::move(onChanged)),
      onGameOver_(std::move(onGameOver)),
      onFirstOpen_(std::move(onFirstOpen)) {
    SetRect(rect);
    SetFocusable(true);
}

void MineGrid::OnRectChanged(const JKRect& rect) {
    JKControl::OnRectChanged(rect);
    // 소유자는 dirty 플래그만 세운다 — 선언서 갱신은 타이머 틱에서 지연
    // (레이아웃 도중 발신 방지, docs/64 §8).
    if (onGeometryChanged_) onGeometryChanged_();
}

bool MineGrid::HitTestCell(int x, int y, int& row, int& col, JKRect* outCellRect) const {
    const JKRect client = GetScreenClientRect();
    int cols = game_.GetCols();
    int rows = game_.GetRows();
    int cellSize = std::min(client.w / cols, client.h / rows);
    if (cellSize <= 0) return false;
    int boardW = cellSize * cols;
    int boardH = cellSize * rows;
    int offsetX = (client.w - boardW) / 2;
    int offsetY = (client.h - boardH) / 2;

    int lx = x - (client.x + offsetX);
    int ly = y - (client.y + offsetY);
    if (lx < 0 || ly < 0) return false;

    col = lx / cellSize;
    row = ly / cellSize;
    if (col >= cols || row >= rows) return false;

    if (outCellRect) {
        outCellRect->x = client.x + offsetX + col * cellSize;
        outCellRect->y = client.y + offsetY + row * cellSize;
        outCellRect->w = cellSize;
        outCellRect->h = cellSize;
    }
    return true;
}

bool MineGrid::GetBoardGeometry(int& originX, int& originY,
                                int& cellW, int& cellH) const {
    // OnPaintClient/HitTestCell과 동일 산식 — 선언서는 렌더 코드의 실측 보고
    // (스펙 §2 "선언은 정적 설정이 아니라 현재 공간 지식의 보고").
    const JKRect client = GetScreenClientRect();
    const int cols = game_.GetCols();
    const int rows = game_.GetRows();
    if (cols <= 0 || rows <= 0) return false;
    const int cellSize = std::min(client.w / cols, client.h / rows);
    if (cellSize <= 0) return false;
    originX = client.x + (client.w - cellSize * cols) / 2;
    originY = client.y + (client.h - cellSize * rows) / 2;
    cellW = cellSize;
    cellH = cellSize;
    return true;
}

void MineGrid::OnPaintClient(JKDC& dc) {
    const JKRect client = GetScreenClientRect();
    dc.SetColor(192, 192, 192, 255);
    dc.FillRect(client);

    int cols = game_.GetCols();
    int rows = game_.GetRows();
    int cellSize = std::min(client.w / cols, client.h / rows);
    if (cellSize <= 0) return;
    int boardW = cellSize * cols;
    int boardH = cellSize * rows;
    int offsetX = (client.w - boardW) / 2;
    int offsetY = (client.h - boardH) / 2;

    for (int r = 0; r < rows; ++r) {
        for (int c = 0; c < cols; ++c) {
            JKRect cell{
                client.x + offsetX + c * cellSize,
                client.y + offsetY + r * cellSize,
                cellSize,
                cellSize
            };
            DrawCell(dc, r, c, cell);
        }
    }

    JKControl::OnPaintClient(dc);
}

void MineGrid::DrawCell(JKDC& dc, int row, int col, const JKRect& cell) const {
    bool revealed = game_.IsRevealed(row, col);
    bool isMine = game_.IsMine(row, col);
    auto mark = game_.GetMark(row, col);

    JKResourceCache* cache = g_jkAppHost ? g_jkAppHost->GetResourceCache() : nullptr;

    if (revealed && isMine) {
        // The mine that ended the game.
        dc.SetColor(255, 0, 0, 255);
        dc.FillRect(cell);
        if (cache) {
            auto tex = cache->GetImage("mine");
            dc.DrawSpriteX(cell, tex, kIconSize, kIconSize, ADJ_XYCENTER);
        } else {
            dc.SetTextColor(0, 0, 0);
            dc.TextOutX(cell, "*", ADJ_XYCENTER, false);
        }
        return;
    }

    if (!revealed) {
        // 게임 종료 후 지뢰 전체 공개 (SnapshotLines의 '*' 규약과 동일 — 픽셀과
        // 직렬화가 같은 진실원). 기존 DrawCell의 공개 분기(:522)는 열린 칸만
        // 봐서 도달 불능이었다 — 닫힌 지뢰 칸도 공개해야 표준 패배 화면이다.
        // MINOR-2 — 깃발/물음표 마크는 지뢰 공개보다 우선(SnapshotLines가
        // 마크 검사를 지뢰 검사보다 앞두는 것과 동일 순서 — 표준 표기: 정확한
        // 깃발은 F, 물음표는 ? 유지).
        if (game_.IsGameOver() && isMine && mark == MineSweeperGame::Mark::None) {
            dc.SetColor(192, 192, 192, 255);
            dc.FillRect(cell);
            dc.SetColor(128, 128, 128, 255);
            dc.DrawRect(cell);
            if (cache) {
                auto tex = cache->GetImage("mine");
                dc.DrawSpriteX(cell, tex, kIconSize, kIconSize, ADJ_XYCENTER);
            } else {
                dc.SetTextColor(0, 0, 0);
                dc.TextOutX(cell, "*", ADJ_XYCENTER, false);
            }
            return;
        }
        // Covered cell with raised border.
        dc.Box3D(cell, 2, 192, 192, 192, 255, 255, 255, 0, 0, 0);
        if (mark == MineSweeperGame::Mark::Flag) {
            if (cache) {
                auto tex = cache->GetImage("flag");
                dc.DrawSpriteX(cell, tex, kIconSize, kIconSize, ADJ_XYCENTER);
            } else {
                dc.SetTextColor(255, 0, 0);
                dc.TextOutX(cell, "F", ADJ_XYCENTER, false);
            }
        } else if (mark == MineSweeperGame::Mark::Question) {
            if (cache) {
                auto tex = cache->GetImage("question");
                dc.DrawSpriteX(cell, tex, kIconSize, kIconSize, ADJ_XYCENTER);
            } else {
                dc.SetTextColor(0, 0, 0);
                dc.TextOutX(cell, "?", ADJ_XYCENTER, false);
            }
        }
        return;
    }

    // Revealed empty/safe cell.
    dc.SetColor(224, 224, 224, 255);
    dc.FillRect(cell);
    dc.SetColor(128, 128, 128, 255);
    dc.DrawRect(cell);

    if (game_.IsGameOver() && isMine) {
        // Reveal all mines when the game is over.
        if (cache) {
            auto tex = cache->GetImage("mine");
            dc.DrawSpriteX(cell, tex, kIconSize, kIconSize, ADJ_XYCENTER);
        } else {
            dc.SetTextColor(0, 0, 0);
            dc.TextOutX(cell, "*", ADJ_XYCENTER, false);
        }
        return;
    }

    int adj = game_.GetAdjacent(row, col);
    if (adj > 0) {
        const auto& color = kNumberColors[adj];
        dc.SetTextColor(color.r, color.g, color.b);
        char buf[2] = { static_cast<char>('0' + adj), '\0' };
        dc.TextOutX(cell, buf, ADJ_XYCENTER, false);
    }
}

void MineGrid::ResetChordState() {
    leftDown_ = false;
    rightDown_ = false;
    chordRow_ = -1;
    chordCol_ = -1;
}

void MineGrid::OnKillFocus() {
    ResetChordState();
}

bool MineGrid::TryChordAt(int x, int y) {
    int row = 0, col = 0;
    if (!HitTestCell(x, y, row, col)) return false;

    bool wasStarted = game_.IsStarted();
    bool changed = game_.ChordReveal(row, col);
    if (changed) {
        if (!wasStarted && game_.IsStarted()) {
            onFirstOpen_();
        }
        onChanged_();
        if (game_.IsGameOver()) {
            onGameOver_(game_.IsWon());
        } else {
            // Chord may open multiple cells; invalidate the entire board region.
            Invalidate();
        }
    }
    return changed;
}

void MineGrid::RespondMessage(const JKEvent& ev) {
    if (ev.type == JKEventType::MouseDown) {
        SetFocus();

        if (game_.IsGameOver()) {
            ResetChordState();
            return;
        }

        int row = 0, col = 0;
        bool inside = HitTestCell(ev.x, ev.y, row, col);

        if (ev.detail == SDL_BUTTON_LEFT) {
            leftDown_ = true;
            // If right button is already held, trigger chord on this cell.
            if (rightDown_ && inside) {
                chordRow_ = row;
                chordCol_ = col;
                TryChordAt(ev.x, ev.y);
                return;
            }
            // 더블클릭 챠드 (DeX 트랙패드 챠드 게이트 — IsDoubleTapChordGesture
            // 주석): 좌 버튼 + 클릭 수 2 이상이면 챠드를 시도한다. 불성립
            // (닫힌 셀·마족 미충족 — ChordReveal 거부)이면 일반 개방으로
            // 통과한다 — 더블클릭의 첫 클릭이 이미 개방을 수행했으므로 통과
            // 클릭은 무해 no-op다.
            if (inside && IsDoubleTapChordGesture(ev.detail, ev.keyCode)) {
                chordRow_ = row;
                chordCol_ = col;
                if (TryChordAt(ev.x, ev.y)) return;
            }
            // Normal left-click open.
            if (inside) {
                bool wasStarted = game_.IsStarted();
                bool changed = game_.OpenCell(row, col);
                if (changed) {
                    if (!game_.IsGameOver()) {
                        JKSoundManager::GetInstance().PlaySFX("mine_open", kAudioBusMine);
                    }
                    if (!wasStarted && game_.IsStarted()) {
                        onFirstOpen_();
                    }
                    onChanged_();
                    if (game_.IsGameOver()) {
                        onGameOver_(game_.IsWon());
                    } else {
                        // Opening a zero cell flood-fills a region; invalidate the board.
                        Invalidate();
                    }
                }
            }
            return;
        }

        if (ev.detail == SDL_BUTTON_RIGHT) {
            rightDown_ = true;
            // If left button is already held, trigger chord on this cell.
            if (leftDown_ && inside) {
                chordRow_ = row;
                chordCol_ = col;
                TryChordAt(ev.x, ev.y);
                return;
            }
            // Normal right-click mark cycle.
            if (inside) {
                game_.CycleMark(row, col);
                JKSoundManager::GetInstance().PlaySFX("button_click", kAudioBusMine);
                onChanged_();
                JKRect cell;
                HitTestCell(ev.x, ev.y, row, col, &cell);
                // The raised border of a cell touches its neighbours, so expand
                // the invalidation rectangle by the border depth (2) to avoid
                // leaving visual artifacts on adjacent cells.
                cell.x -= 2;
                cell.y -= 2;
                cell.w += 4;
                cell.h += 4;
                InvalidateRect(cell);
            }
            return;
        }

        if (ev.detail == SDL_BUTTON_MIDDLE) {
            if (inside) {
                TryChordAt(ev.x, ev.y);
            }
            return;
        }

        JKControl::RespondMessage(ev);
        return;
    }

    if (ev.type == JKEventType::MouseUp) {
        if (ev.detail == SDL_BUTTON_LEFT) {
            leftDown_ = false;
            chordRow_ = -1;
            chordCol_ = -1;
        } else if (ev.detail == SDL_BUTTON_RIGHT) {
            rightDown_ = false;
            chordRow_ = -1;
            chordCol_ = -1;
        }
        return;
    }

    JKControl::RespondMessage(ev);
}

// ---------------------------------------------------------------------------
// MineWindow: floating game window
// ---------------------------------------------------------------------------

class MineWindow : public JKWindow {
public:
    MineWindow() : JKWindow("Minesweeper") {
        SetAttrFlags(WA_TITLEMOVEABLE | WA_BORDERRESIZABLE);
    }

    void OnPaintClient(JKDC& dc) override {
        const JKRect client = GetScreenClientRect();
        dc.SetColor(192, 192, 192, 255);
        dc.FillRect(client);
        JKWindow::OnPaintClient(dc);
    }
};

// ---------------------------------------------------------------------------
// MineGameWindow
// ---------------------------------------------------------------------------

class MineGameWindow::Impl {
public:
    MineSweeperGame game;
    MineWindow* window = nullptr;
    MineGrid* grid = nullptr;
    JKStatic* mineLabel = nullptr;
    JKStatic* timeLabel = nullptr;
    std::unique_ptr<JKMessageBox> gameOverBox;
    bool gameOverShown = false;
    bool timerRunning = false;
    int elapsedSeconds = 0;
    int mineTickCounter = 0;
    std::function<void()> cursorDeclChangedCb;   // MINOR-4 — 난이도 변경 알림
    // 클라 배치 자기 리사이즈 요청(MineGameWindow::SetSelfResizeRequestCb) —
    // 설정자는 클라 앱(ClientMineSweeperApp), 소비처는 ResizeMineWindow.
    std::function<void(int, int)> selfResizeRequestCb;

    // 라이브 재선언 (docs/64 §8): 격자 기하 변화는 SetRect마다 dirty만 세우고
    // 타이머 틱에서 실측 대조 후 재선언 — 서버 링이 항상 실제 그려지는 격자를
    // 따라간다(서버 주도 리사이즈 등 SetDifficulty 밖 경로도 커버).
    bool geomDirty = false;
    bool declValid = false;   // 마지막 선언 캐시 — 미선언 상태에서 시작해 첫 대조 수렴
    int declOriginX = 0;
    int declOriginY = 0;
    int declCellW = 0;
    int declCellH = 0;

    void CheckCursorDecl() {
        geomDirty = false;
        if (!grid) return;
        int ox, oy, cw, ch;
        if (!grid->GetBoardGeometry(ox, oy, cw, ch)) {
            declValid = false;
            return;
        }
        if (!declValid || ox != declOriginX || oy != declOriginY ||
            cw != declCellW || ch != declCellH) {
            declValid = true;
            declOriginX = ox;
            declOriginY = oy;
            declCellW = cw;
            declCellH = ch;
            if (cursorDeclChangedCb) cursorDeclChangedCb();
        }
    }

    void NewGame() {
        game.NewGame();
        ResetViewState();
    }

    // 뷰 상태 동기화 — game.NewGame()은 상태 머신만 리셋한다. 에이전트 reset
    // 경로(MINOR-1, docs 스펙 §4)는 game.Act만 거치므로 뷰 쪽 타이머/모달 래치/
    // 코드 상태가 죽은 게임에 남는다 — 네이티브 NewGame과 같은 뷰 리셋을
    // 보장하기 위해 game 전이 후 이 헬퍼를 부른다.
    void ResetViewState() {
        elapsedSeconds = 0;
        mineTickCounter = 0;
        timerRunning = false;
        gameOverShown = false;
        if (grid) grid->ResetChordState();
        UpdateLabels();
        if (grid) grid->SetFocus();
        // 에이전트 reset은 사용자 클릭 없이 여기로 오므로, 열려 있는 게임오버
        // 모달을 직접 내려야 한다(폰 "새 게임" 후 다이얼로그 잔존 실측 —
        // docs/64 §7). 사용자 Ok 경로는 onResult_ 실행 중 Close()를 지난
        // 뒤 여기로 들어오므로 이미 RequestClose된 박스는 건드리지 않는다
        // (실행 중 std::function 파괴 방지).
        if (gameOverBox && !gameOverBox->IsCloseRequested()) {
            gameOverBox->SetOnResult(nullptr);   // NewGame 재진입 봉쇄
            gameOverBox->RequestClose();         // 등록 해제+Hide
            if (g_jkAppHost &&
                g_jkAppHost->GetModalWindow() == gameOverBox.get()) {
                g_jkAppHost->SetModalWindow(window);
            }
        }
    }

    void SetDifficulty(MineSweeperGame::Difficulty diff) {
        game.SetDifficulty(diff);
        // [2026-12-20 docs/116 P2] 마지막 난이도 기억 — 다음 실행에서 복원
        // (RestoreSavedDifficulty). state/games.json 단일 키.
        MsSaveBest("ms_last_diff", static_cast<int>(diff));
        ResizeMineWindow();
        NewGame();
        if (cursorDeclChangedCb) cursorDeclChangedCb();   // MINOR-4 재등록
    }

    void ResizeMineWindow() {
        if (!window) return;
        // +4: 창 테두리 2×2 — 이전 산식은 grid 가용 폭이 cols*24보다 4px
        // 작아 min-fit이 셀을 1px 축소했다. 4를 더해 모든 모드에서 정확히
        // 맞는다.
        int w = std::max(kMinWindowWidth, kMargin * 2 + 4 + game.GetCols() * kCellSize);
        int clientH = kButtonAreaHeight + kMargin + game.GetRows() * kCellSize + kMargin;
        // 밴드 24 고정 리터럴 → 타이틀 밴드 산식 진실원(T3 fix r1 — 리뷰
        // Important I-1). s=1.0에서 산식=24 항등(Windows 무변), posix 1.5에서
        // 32로 커져 자기 리사이즈가 밴드를 정확히 예약한다(+2는 하단 테두리).
        int h = clientH + jk::text::ChromeTitleBarHeight() + 2;
        // 클라 프로세스 배치(docs/28)는 서버가 표면 지오메트리의 진실원 —
        // 로컬 SetWindowRect는 내부 창만 커져 표면 밖으로 그려진다(2026-10-05
        // 사용자 보고: B/I/E 전환 오버플로우, 수동 리사이즈로만 회복).
        // 계산 크기를 콜백으로 넘기고 로컬 rect는 손대지 않는다 — 서버 응답
        // 표준 리사이즈 에코(SizeChanged)가 루트를 키우고 도크 패스가 격자를
        // 따라간다. 미설정(싱글 프로세스)은 기존 로컬 경로.
        if (selfResizeRequestCb) {
            selfResizeRequestCb(w, h);
            return;
        }
        JKRect r = window->GetRect();
        r.w = w;
        r.h = h;
        window->SetWindowRect(r);
    }

    void OnFirstOpen() {
        if (!timerRunning) {
            timerRunning = true;
        }
    }

    void OnChanged() {
        UpdateLabels();
        if (game.IsGameOver() && !gameOverShown) {
            OnGameOver(game.IsWon());
        }
    }

    void OnGameOver(bool won) {
        timerRunning = false;
        gameOverShown = true;
        if (grid) grid->ResetChordState();
        std::string title = won ? "Victory" : "Game Over";
        std::string message = won ? "You cleared the minefield!" : "BOOM! You hit a mine.";
        // [2026-11-28] 최고 기록 — 이기면 난이도별 최단 초를 games.json에.
        if (won) {
            const int diff = static_cast<int>(game.GetDifficulty());
            const std::string key = MsDiffKey(diff);
            const int best = MsLoadBest(key);
            if (best <= 0 || elapsedSeconds < best) {
                MsSaveBest(key, elapsedSeconds);
                message += "  Best: " + std::to_string(elapsedSeconds) + "s";
            } else {
                message += "  Best: " + std::to_string(best) + "s";
            }
        }

        gameOverBox.reset();
        apputil::ShowModalMessage(window, gameOverBox, title, message,
                                  JKMessageBox::Buttons::Ok,
                                  [this](int) { NewGame(); });
    }

    void UpdateLabels() {
        char buf[64];
        if (mineLabel) {
            std::snprintf(buf, sizeof(buf), "Mines: %d", game.GetRemainingMines());
            mineLabel->SetText(buf);
        }
        if (timeLabel) {
            std::snprintf(buf, sizeof(buf), "Time: %d", elapsedSeconds);
            timeLabel->SetText(buf);
        }
    }

    void OnTimer(uint32_t deltaMs) {
        (void)deltaMs;
        if (geomDirty) {
            CheckCursorDecl();
        }
        if (timerRunning) {
            ++mineTickCounter;
            if (mineTickCounter >= 10) {
                mineTickCounter = 0;
                ++elapsedSeconds;
                UpdateLabels();
            }
        }
    }

    // 에코 빌더 — 성공/실패 공통 필드 순서 (스펙 §3 에코 규약, filedlg
    // docs/58 레슨 f 선례: 앱 실패도 ok:true, 에러는 필드). kind는 서버가
    // 선언 enum으로 검증해 오지만(스펙 §3 act) 여기서 ParseActKind를 다시
    // 통과한 토큰만 JSON에 실는다(외래 문자열의 JSON 주입 봉쇄).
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

    bool Act(const std::string& kind, int row, int col, std::string& resultJson) {
        // 미지원 kind는 kind 에코 없이 즉답(외래 문자열의 JSON 주입 봉쇄).
        MineSweeperGame::ActKind parsed;
        if (!MineSweeperGame::ParseActKind(kind, parsed)) {
            resultJson = "{\"ok\":true,\"error\":\"bad_args\"}";
            return true;
        }
        const bool wasStarted = game.IsStarted();
        const MineSweeperGame::ActOutcome o = game.Act(kind, row, col);
        if (o.ok) {
            // 뷰 배선 — 네이티브 마우스 경로(RespondMessage)와 동일 순서:
            // 사운드 → 첫 개방 타이머 → 무효화/라벨 → 게임오버 모달.
            if (kind != "reset") {
                if (!game.IsGameOver()) {
                    JKSoundManager::GetInstance().PlaySFX(
                        kind == "reveal" ? "mine_open" : "button_click",
                        kAudioBusMine);
                }
                if (!wasStarted && game.IsStarted()) {
                    OnFirstOpen();
                }
            } else {
                // MINOR-1 — 에이전트 reset도 뷰 리셋을 거친다(타이머 0/모달
                // 래치 해제/코드 상태 리셋). 네이티브 NewGame과 동일 뷰 상태.
                ResetViewState();
            }
            if (grid) grid->Invalidate();   // 플러드 필/리셋 = 전체 무효화
            UpdateLabels();
            OnChanged();   // 게임 오버 모달(기존 선례) — 실패해도 무해
        }
        resultJson = ActEcho(kind, row, col, o);
        return true;
    }

    bool Snapshot(std::string& resultJson) {
        const std::vector<std::string> lines = game.SnapshotLines();
        // lines 배열 = 직렬화 정본, board = "\n" 조인 편의 필드(내용 문자는
        // [#F?0-9*]뿐이라 JSON 이스케이프 무관).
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
};

MineGameWindow::MineGameWindow() : impl_(std::make_unique<Impl>()) {}
MineGameWindow::~MineGameWindow() = default;

void MineGameWindow::Build(JKControl* parent, const JKRect& rect) {
    auto win = std::make_unique<MineWindow>();
    win->SetWindowRect(rect);
    impl_->window = win.get();

    auto g = std::make_unique<MineGrid>(
        JKRect{ 0, 0, 100, 100 }, impl_->game,
        [this]() { impl_->OnChanged(); },
        [this](bool won) { impl_->OnGameOver(won); },
        [this]() { impl_->OnFirstOpen(); });
    g->SetDock(DOCK_FILL);
    g->SetMargins(kMargin, kMargin, kMargin, kMargin);
    g->SetOnGeometryChanged([this]() { impl_->geomDirty = true; });
    impl_->grid = g.get();
    win->AddControl(std::move(g));

    auto toolbar = std::make_unique<JKPanel>();
    toolbar->SetRect(JKRect{ 0, 0, 320, kButtonAreaHeight });
    toolbar->SetDock(DOCK_TOP);
    toolbar->SetPadding(2, 2, 2, 2);
    toolbar->SetBackColor(210, 210, 210);

    auto newGameBtn = std::make_unique<JKButton>(JKRect{ 10, kButtonTopY, 50, 26 }, 101);
    newGameBtn->SetText("New");
    newGameBtn->SetOnClick([this]() { impl_->NewGame(); });
    toolbar->AddControl(std::move(newGameBtn));

    auto beginnerBtn = std::make_unique<JKButton>(JKRect{ 70, kButtonTopY, 28, 26 }, 102);
    beginnerBtn->SetText("B");
    beginnerBtn->SetOnClick([this]() { impl_->SetDifficulty(MineSweeperGame::Difficulty::Beginner); });
    toolbar->AddControl(std::move(beginnerBtn));

    auto intermediateBtn = std::make_unique<JKButton>(JKRect{ 102, kButtonTopY, 28, 26 }, 103);
    intermediateBtn->SetText("I");
    intermediateBtn->SetOnClick([this]() { impl_->SetDifficulty(MineSweeperGame::Difficulty::Intermediate); });
    toolbar->AddControl(std::move(intermediateBtn));

    auto expertBtn = std::make_unique<JKButton>(JKRect{ 134, kButtonTopY, 28, 26 }, 104);
    expertBtn->SetText("E");
    expertBtn->SetOnClick([this]() { impl_->SetDifficulty(MineSweeperGame::Difficulty::Expert); });
    toolbar->AddControl(std::move(expertBtn));

    auto mineLabel = std::make_unique<JKStatic>(JKRect{ 170, kButtonTopY, 70, 24 }, 105);
    mineLabel->SetText("Mines: 10");
    mineLabel->SetTextColor(0, 0, 0);
    impl_->mineLabel = mineLabel.get();
    toolbar->AddControl(std::move(mineLabel));

    auto timeLabel = std::make_unique<JKStatic>(JKRect{ 240, kButtonTopY, 70, 24 }, 106);
    timeLabel->SetText("Time: 0");
    timeLabel->SetTextColor(0, 0, 0);
    impl_->timeLabel = timeLabel.get();
    toolbar->AddControl(std::move(timeLabel));

    win->AddControl(std::move(toolbar));

    if (parent) {
        parent->AddControl(std::move(win));
    }
}

JKWindow* MineGameWindow::GetWindow() const {
    return impl_->window;
}

MineSweeperGame& MineGameWindow::Game() {
    return impl_->game;
}

void MineGameWindow::SetSelfResizeRequestCb(std::function<void(int, int)> cb) {
    impl_->selfResizeRequestCb = std::move(cb);
}

void MineGameWindow::NewGame() {
    impl_->mineTickCounter = 0;
    impl_->NewGame();
}

// [2026-12-20 docs/116 P2] 지난 실행의 난이도 복원 — 호출부(Client 앱 OnInit)는
// SetSelfResizeRequestCb 설치 뒤·NewGame 앞에서 부른다(창 크기 재계산이
// 서버 요청을 타야 하므로).
void MineGameWindow::RestoreSavedDifficulty() {
    const int saved = MsLoadBest("ms_last_diff");
    MineSweeperGame::Difficulty d = MineSweeperGame::Difficulty::Beginner;
    if (saved == static_cast<int>(MineSweeperGame::Difficulty::Intermediate))
        d = MineSweeperGame::Difficulty::Intermediate;
    else if (saved == static_cast<int>(MineSweeperGame::Difficulty::Expert))
        d = MineSweeperGame::Difficulty::Expert;
    if (d != impl_->game.GetDifficulty()) impl_->SetDifficulty(d);
}

void MineGameWindow::OnTimer(uint32_t deltaMs) {
    impl_->OnTimer(deltaMs);
}

// ---------------------------------------------------------------------------
// MineGameWindow — 의미 커서 앱 도구 (스펙 2026-09-22-semantic-cursor §2-§3)
// ---------------------------------------------------------------------------

bool MineGameWindow::Act(const std::string& kind, int row, int col,
                         std::string& resultJson) {
    return impl_->Act(kind, row, col, resultJson);
}

bool MineGameWindow::Snapshot(std::string& resultJson) {
    return impl_->Snapshot(resultJson);
}

void MineGameWindow::SetCursorDeclChangedCb(std::function<void()> cb) {
    impl_->cursorDeclChangedCb = std::move(cb);
}

std::string MineGameWindow::CursorDeclJson() const {
    int originX = 0, originY = 0, cellW = 0, cellH = 0;
    if (!impl_->grid || !impl_->grid->GetBoardGeometry(originX, originY,
                                                       cellW, cellH)) {
        return std::string();   // 레이아웃 미완 — 선언 생략(미선언 앱 동작)
    }
    // kinds는 MineSweeperGame::ParseActKind의 어휘와 정확히 일치해야 한다
    // (선언 enum이 곧 서버 검증 집합 — 스펙 §2/§8). reset 포함(리셋 전이).
    char buf[384];
    std::snprintf(buf, sizeof(buf),
                  "{\"type\":\"cell-grid\",\"coordSpace\":\"client\","
                  "\"origin\":{\"x\":%d,\"y\":%d},\"cellW\":%d,\"cellH\":%d,"
                  "\"rows\":%d,\"cols\":%d,\"cursorOwner\":\"platform\","
                  "\"act\":{\"kinds\":[\"reveal\",\"flag\",\"question\","
                  "\"clear\",\"chord\",\"reset\"],\"gate\":\"ask\"}}",
                  originX, originY, cellW, cellH,
                  impl_->game.GetRows(), impl_->game.GetCols());
    return buf;
}

// ---------------------------------------------------------------------------
// MineSweeperApp
// ---------------------------------------------------------------------------

class MineSweeperApp::Impl {
public:
    MineSweeperApp* app = nullptr;
    std::unique_ptr<MineGameWindow> mineWindow;
    std::unique_ptr<TetrisGameWindow> tetrisWindow;
    bool iconsLoaded = false;

    // The launcher drives a shared 100 ms timer.
    static constexpr int kLauncherTimerMs = 100;

    void LoadIcons() {
        if (iconsLoaded) return;
        JKResourceCache* cache = app ? app->GetResourceCache() : nullptr;
        if (!cache) return;
        // PNG assets take precedence; the procedural fallback keeps the app
        // working without an assets/ tree (asset spec: ARCHITECTURE_DOCS/20).
        if (!cache->LoadImagePNG("mine", "assets/icons/mine@1x.png"))
            cache->CreateImageFromRGBA("mine", kIconSize, kIconSize, CreateMineIcon());
        if (!cache->LoadImagePNG("flag", "assets/icons/flag@1x.png"))
            cache->CreateImageFromRGBA("flag", kIconSize, kIconSize, CreateFlagIcon());
        if (!cache->LoadImagePNG("question", "assets/icons/question@1x.png"))
            cache->CreateImageFromRGBA("question", kIconSize, kIconSize, CreateQuestionIcon());
        if (!cache->LoadImagePNG("launcher_mine", "assets/icons/launcher_mine@1x.png"))
            cache->CreateImageFromRGBA("launcher_mine", 32, 32, CreateMineLauncherIcon());
        if (!cache->LoadImagePNG("launcher_tetris", "assets/icons/launcher_tetris@1x.png"))
            cache->CreateImageFromRGBA("launcher_tetris", 32, 32, CreateTetrisLauncherIcon());
        iconsLoaded = true;
    }

    void OpenMineWindow(JKWindow* desktop) {
        if (mineWindow && mineWindow->GetWindow() && !mineWindow->GetWindow()->IsCloseRequested()) {
            mineWindow->GetWindow()->FocusFirstChild();
            return;
        }
        if (mineWindow && mineWindow->GetWindow() && mineWindow->GetWindow()->IsCloseRequested()) {
            mineWindow.reset();
        }

        mineWindow = std::make_unique<MineGameWindow>();
        mineWindow->Build(desktop, JKRect{ 100, 100, 320, 380 });
        mineWindow->NewGame();
    }

    void OpenTetrisWindow(JKWindow* desktop) {
        if (tetrisWindow) {
            auto* w = tetrisWindow->GetWindow();
            if (w && !w->IsCloseRequested()) {
                w->FocusFirstChild();
                return;
            }
            tetrisWindow.reset();
        }

        tetrisWindow = std::make_unique<TetrisGameWindow>();
        tetrisWindow->Build(desktop, JKRect{ 140, 140, 320, 520 });
        tetrisWindow->NewGame();
    }

    void CleanupClosedWindows() {
        if (mineWindow && mineWindow->GetWindow() && mineWindow->GetWindow()->IsCloseRequested()) {
            mineWindow.reset();
        }
        if (tetrisWindow) {
            auto* w = tetrisWindow->GetWindow();
            if (!w || w->IsCloseRequested()) {
                tetrisWindow.reset();
            }
        }
    }
};

MineSweeperApp::MineSweeperApp() : impl_(std::make_unique<Impl>()) {}

MineSweeperApp::~MineSweeperApp() = default;

void MineSweeperApp::OnInit() {
    impl_->app = this;

    auto main = std::make_unique<JKWindow>("App Launcher");
    main->SetWindowRect(JKRect{ 0, 0, 1920, 1080 });

    auto mineItem = std::make_unique<AppLauncherItem>(
        JKRect{ 50, 50, 100, 90 }, "Minesweeper",
        [this, mainRaw = main.get()]() { impl_->OpenMineWindow(mainRaw); });
    mineItem->SetIconKey("launcher_mine");
    main->AddControl(std::move(mineItem));

    auto tetrisItem = std::make_unique<AppLauncherItem>(
        JKRect{ 170, 50, 100, 90 }, "Tetris",
        [this, mainRaw = main.get()]() { impl_->OpenTetrisWindow(mainRaw); });
    tetrisItem->SetIconKey("launcher_tetris");
    main->AddControl(std::move(tetrisItem));

    SetMainWindow(std::move(main));

    SetTimerInterval(Impl::kLauncherTimerMs);
    impl_->LoadIcons();
}

bool MineSweeperApp::PreProcessMessage(const JKEvent& ev) {
    impl_->CleanupClosedWindows();

    if (ev.type == JKEventType::Timer) {
        if (impl_->mineWindow) {
            impl_->mineWindow->OnTimer(Impl::kLauncherTimerMs);
        }
        if (impl_->tetrisWindow) {
            impl_->tetrisWindow->OnTimer(Impl::kLauncherTimerMs);
        }
    }
    return JKApplication::PreProcessMessage(ev);
}

} // namespace jk
