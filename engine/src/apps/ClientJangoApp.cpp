// ClientJangoApp.cpp — JANGO 통합 관리 클라 UI (ImGui 재작성, 2026-12-23).
//
// 진원: 레거시 JKDC(Win95 회색 창·3D 버튼·JKDialog 입력 상자) — 디자인 시스템 밖.
// 수형: theme 토큰 + ImGui 한글 폰트 + 10-foot 치수. 저장 형식(EQP24.DAT,
// EQBOMB.DAT, INSA.DAT)과 데이터 매니저 CRUD 계약은 원형 그대로다.
#include <apps/ClientJangoApp.h>

#include <apps/Equip24App.h>
#include <apps/EquipApp.h>
#include <apps/InsaApp.h>
#include <apps/AppUtil.h>

#include <JKTextAtlas.h>
#include <text/JKImGuiFont.h>
#include <client/JKClientSurface.h>
#include <imgui.h>
#include <imgui_impl_jkwindow.h>
#include "theme/JKThemeImGui.h"
#include <ui/JKUIKit.h>
#include <JKWindow.h>
#include <SDL.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <string>
#include <vector>

namespace jk {
namespace {

const char* kDivisions[] = { "HQ", "1st Co", "2nd Co", "3rd Co" };
const char* kAmmoKinds[] = {
    "HE", "WP", "ICM", "DP-ICM", "ILL", "HEAT", "RAP", "RA-FAS",
    "5.56MM", "7.62MM", "40MM", "60MM", "81MM", "105MM", "ATM", "ETC",
};
const char* kRanks[] = { "Officer", "NCO", "Enlisted" };
const char* kUnits[] = { "HQ", "A Battalion", "B Battalion", "C Battalion" };
const char* kStubPassword = "1234";

SDL_Color MixC(const SDL_Color& a, const SDL_Color& b, float t) {
    t = std::max(0.0f, std::min(1.0f, t));
    auto mix = [t](int x, int y) {
        return static_cast<uint8_t>(std::lround(x * (1.0 - t) + y * t));
    };
    return SDL_Color{ mix(a.r, b.r), mix(a.g, b.g), mix(a.b, b.b), 255 };
}
bool IsDarkC(const SDL_Color& c) {
    auto lin = [](int v) {
        const double s = static_cast<double>(v) / 255.0;
        return s <= 0.03928 ? s / 12.92 : std::pow((s + 0.055) / 1.055, 2.4);
    };
    const double l = 0.2126 * lin(c.r) + 0.7152 * lin(c.g) + 0.0722 * lin(c.b);
    return l < 0.35;
}
void CopyBuf(char* dst, size_t n, const std::string& src) {
    std::snprintf(dst, n, "%s", src.c_str());
}
std::string BufStr(const char* b) { return std::string(b ? b : ""); }

}  // namespace

class ClientJangoApp::Impl {
public:
    ClientJangoApp* app = nullptr;
    Equip24DataManager eq24;
    BombManager bomb;
    PersonManager persons;
    std::string budae = "HQ";
    std::string status_ = "준비되었습니다";
    ui::BannerKind statusKind_ = ui::BannerKind::Info;

    enum Screen { Home = 0, Equip24 = 1, Equip = 2, Insa = 3 };
    Screen screen = Home;
    bool insaUnlocked = false;

    int eq24Filter = 0;  // 0 = all, 1+i = names[i]
    int eq24Sel = -1;
    int bombSel = -1;
    int insaSel = -1;

    // --- 모달 상태 ---
    enum Modal { MNone = 0, MM24Form, MBombForm, MInsaForm, MPassword,
                 MSearch, MUnit, MFile, MMessage, MConfirmEq24, MConfirmBomb,
                 MConfirmInsa, MTotalsEq24, MTotalsBomb, MTotalsInsa };
    Modal modal = MNone;
    bool modalRequested = false;
    bool formModify = false;
    int editIndex = -1;

    char fName[64] = "";
    char fNumber[64] = "";
    char fDivision[32] = "HQ";
    int fUseIndex = 0;
    char fA[32] = "0";
    char fB[32] = "0";
    char fC[32] = "0";
    char fDate[32] = "";
    char fKind[32] = "HE";
    char fCounts[4][32] = { "0", "0", "0", "0" };
    char fRank[32] = "Officer";
    char fSerial[32] = "";
    char fUnit[32] = "HQ";
    char fBirth[32] = "";
    char fEnlist[32] = "";
    char fSpecialty[32] = "";
    char fPassword[64] = "";
    char fSearch[64] = "";
    char fPath[512] = "";
    std::string msgTitle_;
    std::string msgBody_;
    std::string baseName_;
    std::string baseNumber_;
    std::string baseSerial_;

    bool imguiReady_ = false;
    bool frameDirty_ = true;

    void SetStatus(const std::string& s, ui::BannerKind k = ui::BannerKind::Info) {
        status_ = s;
        statusKind_ = k;
        frameDirty_ = true;
    }

    void OpenModal(Modal m) {
        modal = m;
        modalRequested = true;
        frameDirty_ = true;
    }

    void ShowMessage(const std::string& title, const std::string& body) {
        msgTitle_ = title;
        msgBody_ = body;
        OpenModal(MMessage);
    }

    void RefreshAll() {
        // 필터/선택 인덱스 범위 보정.
        if (eq24Filter > static_cast<int>(eq24.names.size())) eq24Filter = 0;
        if (eq24Sel < -1) eq24Sel = -1;
        if (bombSel < -1) bombSel = -1;
        if (insaSel < -1) insaSel = -1;
    }

    int SelectedEq24KindIndex() const {
        if (eq24Sel < 0) return -1;
        int row = 0;
        for (size_t i = 0; i < eq24.kinds.size(); ++i) {
            if (eq24Filter > 0 &&
                eq24.kinds[i].nameIndex != eq24Filter - 1)
                continue;
            if (row == eq24Sel) return static_cast<int>(i);
            ++row;
        }
        return -1;
    }

    void PrepareEq24Form(bool modify) {
        formModify = modify;
        editIndex = modify ? SelectedEq24KindIndex() : -1;
        if (modify && editIndex >= 0) {
            const Kind24& k = eq24.kinds[static_cast<size_t>(editIndex)];
            Name24 n;
            if (k.nameIndex >= 0 &&
                k.nameIndex < static_cast<int>(eq24.names.size()))
                n = eq24.names[static_cast<size_t>(k.nameIndex)];
            baseName_ = n.name.empty() ? k.name : n.name;
            baseNumber_ = n.number.empty() ? k.number : n.number;
            CopyBuf(fName, sizeof(fName), baseName_);
            CopyBuf(fNumber, sizeof(fNumber), baseNumber_);
            CopyBuf(fDivision, sizeof(fDivision),
                    n.division.empty() ? "HQ" : n.division);
            fUseIndex = k.inUse ? 0 : 1;
            std::snprintf(fA, sizeof(fA), "%d", k.a);
            std::snprintf(fB, sizeof(fB), "%d", k.b);
            std::snprintf(fC, sizeof(fC), "%d", k.c);
            CopyBuf(fDate, sizeof(fDate),
                    k.date.empty() ? apputil::TodayString() : k.date);
        } else {
            baseName_.clear();
            baseNumber_.clear();
            fName[0] = fNumber[0] = '\0';
            CopyBuf(fDivision, sizeof(fDivision), "HQ");
            fUseIndex = 0;
            CopyBuf(fA, sizeof(fA), "0");
            CopyBuf(fB, sizeof(fB), "0");
            CopyBuf(fC, sizeof(fC), "0");
            CopyBuf(fDate, sizeof(fDate), apputil::TodayString());
        }
        OpenModal(MM24Form);
    }

    void CommitEq24Form() {
        const std::string name = formModify ? baseName_ : BufStr(fName);
        const std::string number = formModify ? baseNumber_ : BufStr(fNumber);
        if (name.empty() || number.empty()) {
            ShowMessage("2.4G Equipment", "Name and Number are required.");
            return;
        }
        Name24 n;
        n.division = BufStr(fDivision);
        n.attached.clear();
        n.name = name;
        n.number = number;
        Kind24 k;
        k.name = name;
        k.number = number;
        k.inUse = (fUseIndex == 0);
        k.a = apputil::ParseInt(fA);
        k.b = apputil::ParseInt(fB);
        k.c = apputil::ParseInt(fC);
        k.date = BufStr(fDate);
        if (formModify && editIndex >= 0) {
            eq24.UpdateKind(static_cast<size_t>(editIndex), k);
        } else {
            eq24.AddRecord(n, k);
        }
        eq24.Save();
        modal = MNone;
        RefreshAll();
        SetStatus(formModify ? "2.4G 장비를 수정했습니다"
                             : "2.4G 장비를 추가했습니다",
                  ui::BannerKind::Ok);
    }

    void PrepareBombForm(bool modify) {
        formModify = modify;
        editIndex = modify ? bombSel : -1;
        if (modify && bombSel >= 0 &&
            bombSel < static_cast<int>(bomb.stocks.size())) {
            const BombStock& b = bomb.stocks[static_cast<size_t>(bombSel)];
            CopyBuf(fKind, sizeof(fKind), b.text);
            for (int u = 0; u < 4; ++u)
                std::snprintf(fCounts[u], sizeof(fCounts[u]), "%d",
                              b.counts[u]);
        } else {
            std::string pick = kAmmoKinds[0];
            for (const char* kind : kAmmoKinds) {
                if (bomb.FindIndexByText(kind) < 0) {
                    pick = kind;
                    break;
                }
            }
            CopyBuf(fKind, sizeof(fKind), pick);
            for (int u = 0; u < 4; ++u)
                std::snprintf(fCounts[u], sizeof(fCounts[u]), "%d", 0);
        }
        OpenModal(MBombForm);
    }

    void CommitBombForm() {
        BombStock s;
        s.text = formModify && editIndex >= 0
                     ? bomb.stocks[static_cast<size_t>(editIndex)].text
                     : BufStr(fKind);
        if (s.text.empty()) return;
        for (int u = 0; u < 4; ++u) s.counts[u] = apputil::ParseInt(fCounts[u]);
        if (formModify && editIndex >= 0) {
            bomb.UpdateRecord(static_cast<size_t>(editIndex), s);
        } else {
            bomb.AddRecord(s);
        }
        bomb.Save();
        modal = MNone;
        RefreshAll();
        SetStatus(formModify ? "장비 재고를 수정했습니다"
                             : "장비 재고를 추가했습니다",
                  ui::BannerKind::Ok);
    }

    void PrepareInsaForm(bool modify) {
        formModify = modify;
        editIndex = modify ? insaSel : -1;
        if (modify && insaSel >= 0 &&
            insaSel < static_cast<int>(persons.persons.size())) {
            const PersonRec& p = persons.persons[static_cast<size_t>(insaSel)];
            baseSerial_ = p.serial;
            CopyBuf(fName, sizeof(fName), p.name);
            CopyBuf(fRank, sizeof(fRank), p.rank.empty() ? "Officer" : p.rank);
            CopyBuf(fSerial, sizeof(fSerial), p.serial);
            CopyBuf(fUnit, sizeof(fUnit), p.unit.empty() ? "HQ" : p.unit);
            CopyBuf(fBirth, sizeof(fBirth), p.birth);
            CopyBuf(fEnlist, sizeof(fEnlist), p.enlist);
            CopyBuf(fSpecialty, sizeof(fSpecialty), p.specialty);
        } else {
            baseSerial_.clear();
            fName[0] = fSerial[0] = fBirth[0] = fEnlist[0] = fSpecialty[0] = '\0';
            CopyBuf(fRank, sizeof(fRank), "Officer");
            CopyBuf(fUnit, sizeof(fUnit), "HQ");
        }
        OpenModal(MInsaForm);
    }

    void CommitInsaForm() {
        PersonRec p;
        p.name = BufStr(fName);
        p.serial = formModify ? baseSerial_ : BufStr(fSerial);
        if (p.name.empty() || p.serial.empty()) {
            ShowMessage("Personnel", "Name and Serial No are required.");
            return;
        }
        p.rank = BufStr(fRank);
        p.unit = BufStr(fUnit);
        p.birth = BufStr(fBirth);
        p.enlist = BufStr(fEnlist);
        p.specialty = BufStr(fSpecialty);
        if (formModify && editIndex >= 0) {
            persons.UpdateRecord(static_cast<size_t>(editIndex), p);
        } else {
            if (persons.FindIndexBySerial(p.serial) >= 0) {
                ShowMessage("Personnel", "Serial number already exists.");
                return;
            }
            persons.AddRecord(p);
        }
        persons.Save();
        modal = MNone;
        RefreshAll();
        SetStatus(formModify ? "인사 정보를 수정했습니다"
                             : "인사 정보를 추가했습니다",
                  ui::BannerKind::Ok);
    }

    bool ButtonColors(const char* label, float w, float h, int kind);
    void BuildUi(float w, float h);
};

bool ClientJangoApp::Impl::ButtonColors(const char* label, float w, float h,
                                        int kind) {
    const auto& t = jk::theme::current();
    const SDL_Color bgBase = kind == 1   ? t.selectionBg
                             : kind == 2 ? t.chromeCloseHover
                                         : t.widgetFace;
    const SDL_Color fg = kind == 1 || kind == 2 ? t.selectionText : t.widgetText;
    ImGui::PushStyleColor(ImGuiCol_Button, theme::ToImVec4(bgBase));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered,
                          theme::ToImVec4(theme::Lighten(bgBase, 0.10f)));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive,
                          theme::ToImVec4(theme::Lighten(bgBase, -0.10f)));
    ImGui::PushStyleColor(ImGuiCol_Text, theme::ToImVec4(fg));
    const bool clicked = ImGui::Button(label, ImVec2(w, h));
    ImGui::PopStyleColor(4);
    return clicked;
}

void ClientJangoApp::Impl::BuildUi(float w, float h) {
    const auto& t = jk::theme::current();
    const float s = jk::text::LiveImGuiScale();
    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(ImVec2(w, h));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    const bool open = ImGui::Begin(
        "##jango", nullptr,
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
    const float rowH = jk::text::ScaleUiPxF(42.0f);
    const float top = std::max(jk::text::ScaleUiPxF(10.0f),
                               static_cast<float>(jk::text::AppContentTopOffset()));
    const auto& bg = t.appClearBg;
    const bool dark = IsDarkC(bg);
    const SDL_Color cardFill = dark ? MixC(bg, SDL_Color{255, 255, 255, 255}, 0.10f)
                                    : MixC(bg, SDL_Color{0, 0, 0, 255}, 0.06f);
    const SDL_Color cardBorder = MixC(cardFill, t.widgetText, 0.22f);
    const SDL_Color muted = MixC(t.widgetText, bg, 0.35f);
    const ImU32 colText = ui::KitColor(t.widgetText);

    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.0f);
    ImGui::PushStyleColor(ImGuiCol_Border, ui::KitColor(cardBorder));
    dl->AddRectFilled(ImVec2(0, 0), ImVec2(w, h), ui::KitColor(bg));

    // ---- 헤더 ----
    const float y1 = top;
    {
        const char* brand = "JANGO";
        const float bFs = fs * 1.25f;
        const ImVec2 bs = font->CalcTextSizeA(bFs, FLT_MAX, 0.0f, brand);
        dl->AddText(font, bFs, ImVec2(margin, y1 + (rowH - bs.y) * 0.5f),
                    colText, brand);
        float px = margin + bs.x + gap * 2.0f;
        const std::string unit = "부대: " + budae;
        const ImVec2 uts = ImGui::CalcTextSize(unit.c_str());
        const float uw = uts.x + jk::text::ScaleUiPxF(28.0f);
        dl->AddRectFilled(ImVec2(px, y1), ImVec2(px + uw, y1 + rowH),
                          ui::KitColor(t.selectionBg), rowH * 0.5f);
        dl->AddText(font, fs,
                    ImVec2(px + jk::text::ScaleUiPxF(14.0f),
                           y1 + (rowH - uts.y) * 0.5f),
                    ui::KitColor(t.selectionText), unit.c_str());

        const float exitW = jk::text::ScaleUiPxF(84.0f);
        ImGui::SetCursorScreenPos(ImVec2(w - margin - exitW, y1));
        if (ButtonColors("종료", exitW, rowH, 2)) app->RequestQuit();
    }

    // ---- 좌측 메뉴 ----
    const float sideW = jk::text::ScaleUiPxF(196.0f);
    const float sideX = margin;
    const float sideY = y1 + rowH + gap * 1.5f;
    const float sideH = std::max(jk::text::ScaleUiPxF(240.0f),
                                 h - sideY - margin);
    dl->AddRectFilled(ImVec2(sideX, sideY),
                      ImVec2(sideX + sideW, sideY + sideH),
                      ui::KitColor(cardFill), jk::text::ScaleUiPxF(10.0f));
    dl->AddRect(ImVec2(sideX, sideY),
                ImVec2(sideX + sideW, sideY + sideH),
                ui::KitColor(cardBorder), jk::text::ScaleUiPxF(10.0f), 0,
                std::max(1.0f, s));
    const float navPad = jk::text::ScaleUiPxF(10.0f);
    const float navW = sideW - navPad * 2.0f;
    const float navH = jk::text::ScaleUiPxF(46.0f);
    const float navGap = jk::text::ScaleUiPxF(6.0f);
    const char* navLabels[] = { "홈", "인사 관리", "2.4G 장비", "장비",
                                "파일 선택", "부대 변경" };
    float ny = sideY + navPad;
    for (int i = 0; i < 6; ++i) {
        ImGui::SetCursorScreenPos(ImVec2(sideX + navPad, ny));
        bool clicked = false;
        const bool active =
            (i == 0 && screen == Home) ||
            (i == 1 && screen == Insa) || (i == 2 && screen == Equip24) ||
            (i == 3 && screen == Equip);
        const SDL_Color base = active ? t.selectionBg : cardFill;
        const SDL_Color fg = active ? t.selectionText : t.widgetText;
        ImGui::PushStyleColor(ImGuiCol_Button, theme::ToImVec4(base));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered,
                              theme::ToImVec4(theme::Lighten(base, 0.10f)));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive,
                              theme::ToImVec4(theme::Lighten(base, -0.10f)));
        ImGui::PushStyleColor(ImGuiCol_Text, theme::ToImVec4(fg));
        clicked = ImGui::Button(navLabels[i], ImVec2(navW, navH));
        ImGui::PopStyleColor(4);
        if (clicked) {
            switch (i) {
                case 0: screen = Home; break;
                case 1:
                    if (insaUnlocked) {
                        screen = Insa;
                    } else {
                        fPassword[0] = '\0';
                        OpenModal(MPassword);
                    }
                    break;
                case 2:
                    screen = Equip24;
                    eq24.Load();
                    RefreshAll();
                    break;
                case 3:
                    screen = Equip;
                    bomb.Load();
                    RefreshAll();
                    break;
                case 4:
                    CopyBuf(fPath, sizeof(fPath), "");
                    OpenModal(MFile);
                    break;
                case 5:
                    OpenModal(MUnit);
                    break;
                default: break;
            }
            frameDirty_ = true;
        }
        ny += navH + navGap;
    }
    ny += gap;
    dl->AddLine(ImVec2(sideX + navPad, ny),
                ImVec2(sideX + sideW - navPad, ny), ui::KitColor(cardBorder),
                1.0f);
    ny += gap * 1.5f;
    if (!status_.empty()) {
        SDL_Color sbg = t.bannerInfoBg;
        switch (statusKind_) {
            case ui::BannerKind::Ok: sbg = t.bannerOkBg; break;
            case ui::BannerKind::Warn: sbg = t.bannerWarnBg; break;
            case ui::BannerKind::Err: sbg = t.bannerErrBg; break;
            default: break;
        }
        const float bh = std::min(jk::text::ScaleUiPxF(78.0f),
                                  std::max(0.0f, sideY + sideH - navPad - ny));
        if (bh > 20.0f) {
            dl->AddRectFilled(ImVec2(sideX + navPad, ny),
                              ImVec2(sideX + sideW - navPad, ny + bh),
                              ui::KitColor(sbg), jk::text::ScaleUiPxF(8.0f));
            dl->AddText(font, fs * 0.9f,
                        ImVec2(sideX + navPad + jk::text::ScaleUiPxF(8.0f),
                               ny + jk::text::ScaleUiPxF(8.0f)),
                        ui::KitColor(t.bannerText), status_.c_str(), nullptr,
                        navW - jk::text::ScaleUiPxF(16.0f));
        }
    }

    // ---- 메인 콘텐츠 ----
    const float contentX = sideX + sideW + gap;
    const float contentY = y1 + rowH + gap * 1.5f;
    const float contentW = std::max(1.0f, w - contentX - margin);
    const float contentH = std::max(1.0f, h - contentY - margin);
    dl->AddRectFilled(ImVec2(contentX, contentY),
                      ImVec2(contentX + contentW, contentY + contentH),
                      ui::KitColor(cardFill), jk::text::ScaleUiPxF(10.0f));
    dl->AddRect(ImVec2(contentX, contentY),
                ImVec2(contentX + contentW, contentY + contentH),
                ui::KitColor(cardBorder), jk::text::ScaleUiPxF(10.0f), 0,
                std::max(1.0f, s));

    const float cpad = jk::text::ScaleUiPxF(16.0f);
    ImGui::SetCursorScreenPos(ImVec2(contentX + cpad, contentY + cpad));
    ImGui::PushStyleColor(ImGuiCol_ChildBg, IM_COL32(0, 0, 0, 0));
    ImGui::BeginChild("##content",
                      ImVec2(std::max(1.0f, contentW - cpad * 2.0f),
                             std::max(1.0f, contentH - cpad * 2.0f)),
                      false,
                      ImGuiWindowFlags_NoBackground);
    const float availW = std::max(1.0f, contentW - cpad * 2.0f);
    const float btnH = jk::text::ScaleUiPxF(40.0f);

    auto actionButton = [&](const char* label, int kind,
                            float bw = 0.0f) -> bool {
        const float width = bw > 0.0f
                                ? bw
                                : ImGui::CalcTextSize(label).x +
                                      jk::text::ScaleUiPxF(28.0f);
        return ButtonColors(label, width, btnH, kind);
    };

    if (screen == Home) {
        ui::SectionHeader("JANGO 통합 관리");
        ui::SecondaryText("인사 · 2.4G 장비 · 장비 재고를 한 화면에서 관리합니다.");
        ImGui::Spacing();
        int officers = 0, ncos = 0, enlisted = 0;
        persons.RankCounts(officers, ncos, enlisted);
        int e24n = 0, e24a = 0, e24b = 0, e24c = 0;
        eq24.CountTotals(e24n, e24a, e24b, e24c);
        int bt[4] = {0, 0, 0, 0};
        bomb.UnitTotals(bt);
        struct Card {
            const char* title;
            char line1[64];
            char line2[64];
        } cards[3] = {
            { "인사 관리", "", "" },
            { "2.4G 장비", "", "" },
            { "장비 재고", "", "" },
        };
        std::snprintf(cards[0].line1, sizeof(cards[0].line1), "총 %zu명",
                      persons.persons.size());
        std::snprintf(cards[0].line2, sizeof(cards[0].line2),
                      "Officer %d · NCO %d · Enlisted %d", officers, ncos,
                      enlisted);
        std::snprintf(cards[1].line1, sizeof(cards[1].line1), "레코드 %d",
                      e24n);
        std::snprintf(cards[1].line2, sizeof(cards[1].line2), "A %d · B %d · C %d",
                      e24a, e24b, e24c);
        std::snprintf(cards[2].line1, sizeof(cards[2].line1), "종류 %zu",
                      bomb.stocks.size());
        std::snprintf(cards[2].line2, sizeof(cards[2].line2),
                      "HQ %d · 1st %d · 2nd %d · 3rd %d", bt[0], bt[1], bt[2],
                      bt[3]);
        const float cw = (availW - gap * 2.0f) / 3.0f;
        const float ch = jk::text::ScaleUiPxF(150.0f);
        for (int i = 0; i < 3; ++i) {
            ImGui::PushID(i);
            ImGui::BeginGroup();
            const ImVec2 p = ImGui::GetCursorScreenPos();
            dl->AddRectFilled(p, ImVec2(p.x + cw, p.y + ch),
                              ui::KitColor(dark ? MixC(bg, SDL_Color{0,0,0,255}, 0.18f)
                                                : MixC(bg, SDL_Color{255,255,255,255}, 0.45f)),
                              jk::text::ScaleUiPxF(8.0f));
            dl->AddRect(p, ImVec2(p.x + cw, p.y + ch), ui::KitColor(cardBorder),
                        jk::text::ScaleUiPxF(8.0f));
            dl->AddText(font, fs * 0.95f,
                        ImVec2(p.x + jk::text::ScaleUiPxF(14.0f),
                               p.y + jk::text::ScaleUiPxF(14.0f)),
                        ui::KitColor(muted), cards[i].title);
            dl->AddText(font, fs * 1.25f,
                        ImVec2(p.x + jk::text::ScaleUiPxF(14.0f),
                               p.y + jk::text::ScaleUiPxF(50.0f)),
                        colText, cards[i].line1);
            dl->AddText(font, fs * 0.9f,
                        ImVec2(p.x + jk::text::ScaleUiPxF(14.0f),
                               p.y + jk::text::ScaleUiPxF(92.0f)),
                        ui::KitColor(muted), cards[i].line2, nullptr,
                        cw - jk::text::ScaleUiPxF(28.0f));
            ImGui::Dummy(ImVec2(cw, ch));
            ImGui::EndGroup();
            ImGui::PopID();
            if (i < 2) ImGui::SameLine(0.0f, gap);
        }
        ImGui::Spacing();
        ui::SecondaryText("왼쪽 메뉴에서 관리 화면을 선택하세요. 변경 내용은 저장 버튼과 화면 전환 시 자동 저장됩니다.");
    } else if (screen == Equip24) {
        ui::SectionHeader("2.4G 장비");
        // 필터 + 동작 버튼.
        ImGui::SetNextItemWidth(jk::text::ScaleUiPxF(180.0f));
        char preview[64];
        std::snprintf(preview, sizeof(preview), "%s",
                      eq24Filter == 0 || eq24Filter > static_cast<int>(eq24.names.size())
                          ? "전체"
                          : eq24.names[static_cast<size_t>(eq24Filter - 1)].name.c_str());
        if (ImGui::BeginCombo("##eq24filter", preview)) {
            if (ImGui::Selectable("전체", eq24Filter == 0)) {
                eq24Filter = 0;
                eq24Sel = -1;
            }
            for (size_t i = 0; i < eq24.names.size(); ++i) {
                char item[128];
                std::snprintf(item, sizeof(item), "%s", eq24.names[i].name.c_str());
                if (ImGui::Selectable(item, eq24Filter == static_cast<int>(i) + 1)) {
                    eq24Filter = static_cast<int>(i) + 1;
                    eq24Sel = -1;
                }
            }
            ImGui::EndCombo();
        }
        ImGui::SameLine();
        if (actionButton("추가", 1)) PrepareEq24Form(false);
        ImGui::SameLine();
        if (actionButton("수정", 0)) {
            if (SelectedEq24KindIndex() < 0)
                ShowMessage("2.4G Equipment", "Select a record first.");
            else
                PrepareEq24Form(true);
        }
        ImGui::SameLine();
        if (actionButton("삭제", 2)) {
            if (SelectedEq24KindIndex() < 0)
                ShowMessage("2.4G Equipment", "Select a record first.");
            else
                OpenModal(MConfirmEq24);
        }
        ImGui::SameLine();
        if (actionButton("합계", 0)) OpenModal(MTotalsEq24);
        ImGui::SameLine();
        if (actionButton("저장", 0)) {
            eq24.Save();
            SetStatus("저장했습니다: " + eq24.fileName, ui::BannerKind::Ok);
        }
        const ImVec2 tblSize(std::max(1.0f, availW),
                             std::max(1.0f, ImGui::GetContentRegionAvail().y - jk::text::ScaleUiPxF(28.0f)));
        if (ImGui::BeginTable("##eq24tbl", 7,
                              ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg |
                                  ImGuiTableFlags_ScrollY,
                              tblSize)) {
            ImGui::TableSetupScrollFreeze(0, 1);
            ImGui::TableSetupColumn("Name", ImGuiTableColumnFlags_WidthStretch, 2.4f);
            ImGui::TableSetupColumn("Number", ImGuiTableColumnFlags_WidthStretch, 1.8f);
            ImGui::TableSetupColumn("Use", ImGuiTableColumnFlags_WidthStretch, 0.8f);
            ImGui::TableSetupColumn("A", ImGuiTableColumnFlags_WidthStretch, 0.7f);
            ImGui::TableSetupColumn("B", ImGuiTableColumnFlags_WidthStretch, 0.7f);
            ImGui::TableSetupColumn("C", ImGuiTableColumnFlags_WidthStretch, 0.7f);
            ImGui::TableSetupColumn("Date", ImGuiTableColumnFlags_WidthStretch, 1.4f);
            ImGui::TableHeadersRow();
            int row = 0;
            for (size_t i = 0; i < eq24.kinds.size(); ++i) {
                const Kind24& k = eq24.kinds[i];
                if (eq24Filter > 0 && k.nameIndex != eq24Filter - 1) continue;
                ImGui::PushID(static_cast<int>(i));
                ImGui::TableNextRow();
                ImGui::TableSetColumnIndex(0);
                const bool sel = (row == eq24Sel);
                if (ImGui::Selectable(k.name.c_str(), sel,
                                      ImGuiSelectableFlags_SpanAllColumns |
                                          ImGuiSelectableFlags_AllowDoubleClick)) {
                    eq24Sel = row;
                    if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
                        PrepareEq24Form(true);
                    }
                }
                ImGui::TableSetColumnIndex(1); ImGui::TextUnformatted(k.number.c_str());
                ImGui::TableSetColumnIndex(2); ImGui::TextUnformatted(k.inUse ? "Use" : "Idle");
                ImGui::TableSetColumnIndex(3); ImGui::Text("%d", k.a);
                ImGui::TableSetColumnIndex(4); ImGui::Text("%d", k.b);
                ImGui::TableSetColumnIndex(5); ImGui::Text("%d", k.c);
                ImGui::TableSetColumnIndex(6); ImGui::TextUnformatted(k.date.c_str());
                ImGui::PopID();
                ++row;
            }
            ImGui::EndTable();
        }
        ui::SecondaryTextF("레코드 %zu개 · 파일 %s · 부대 %s",
                           eq24.kinds.size(), eq24.fileName.c_str(),
                           budae.c_str());
    } else if (screen == Equip) {
        ui::SectionHeader("장비 재고");
        if (actionButton("추가", 1)) PrepareBombForm(false);
        ImGui::SameLine();
        if (actionButton("수정", 0)) {
            if (bombSel < 0 || bombSel >= static_cast<int>(bomb.stocks.size()))
                ShowMessage("Equipment", "Select a record first.");
            else
                PrepareBombForm(true);
        }
        ImGui::SameLine();
        if (actionButton("삭제", 2)) {
            if (bombSel < 0 || bombSel >= static_cast<int>(bomb.stocks.size()))
                ShowMessage("Equipment", "Select a record first.");
            else
                OpenModal(MConfirmBomb);
        }
        ImGui::SameLine();
        if (actionButton("합계", 0)) OpenModal(MTotalsBomb);
        ImGui::SameLine();
        if (actionButton("저장", 0)) {
            bomb.Save();
            SetStatus("저장했습니다: " + bomb.fileName, ui::BannerKind::Ok);
        }
        const ImVec2 tblSize(std::max(1.0f, availW),
                             std::max(1.0f, ImGui::GetContentRegionAvail().y - jk::text::ScaleUiPxF(28.0f)));
        if (ImGui::BeginTable("##bombtbl", 5,
                              ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg |
                                  ImGuiTableFlags_ScrollY,
                              tblSize)) {
            ImGui::TableSetupScrollFreeze(0, 1);
            ImGui::TableSetupColumn("Kind", ImGuiTableColumnFlags_WidthStretch, 2.2f);
            ImGui::TableSetupColumn("HQ", ImGuiTableColumnFlags_WidthStretch, 1.0f);
            ImGui::TableSetupColumn("1st Co", ImGuiTableColumnFlags_WidthStretch, 1.0f);
            ImGui::TableSetupColumn("2nd Co", ImGuiTableColumnFlags_WidthStretch, 1.0f);
            ImGui::TableSetupColumn("3rd Co", ImGuiTableColumnFlags_WidthStretch, 1.0f);
            ImGui::TableHeadersRow();
            for (size_t i = 0; i < bomb.stocks.size(); ++i) {
                const BombStock& b = bomb.stocks[i];
                ImGui::PushID(static_cast<int>(i));
                ImGui::TableNextRow();
                ImGui::TableSetColumnIndex(0);
                if (ImGui::Selectable(b.text.c_str(), static_cast<int>(i) == bombSel,
                                      ImGuiSelectableFlags_SpanAllColumns |
                                          ImGuiSelectableFlags_AllowDoubleClick)) {
                    bombSel = static_cast<int>(i);
                    if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
                        PrepareBombForm(true);
                }
                for (int u = 0; u < 4; ++u) {
                    ImGui::TableSetColumnIndex(u + 1);
                    ImGui::Text("%d", b.counts[u]);
                }
                ImGui::PopID();
            }
            ImGui::EndTable();
        }
        ui::SecondaryTextF("종류 %zu개 · 파일 %s · 부대 %s",
                           bomb.stocks.size(), bomb.fileName.c_str(),
                           budae.c_str());
    } else if (screen == Insa) {
        ui::SectionHeader("인사 관리");
        if (actionButton("추가", 1)) PrepareInsaForm(false);
        ImGui::SameLine();
        if (actionButton("수정", 0)) {
            if (insaSel < 0 || insaSel >= static_cast<int>(persons.persons.size()))
                ShowMessage("Personnel", "Select a record first.");
            else
                PrepareInsaForm(true);
        }
        ImGui::SameLine();
        if (actionButton("삭제", 2)) {
            if (insaSel < 0 || insaSel >= static_cast<int>(persons.persons.size()))
                ShowMessage("Personnel", "Select a record first.");
            else
                OpenModal(MConfirmInsa);
        }
        ImGui::SameLine();
        if (actionButton("검색", 0)) {
            fSearch[0] = '\0';
            OpenModal(MSearch);
        }
        ImGui::SameLine();
        if (actionButton("합계", 0)) OpenModal(MTotalsInsa);
        ImGui::SameLine();
        if (actionButton("저장", 0)) {
            persons.Save();
            SetStatus("저장했습니다: " + persons.fileName, ui::BannerKind::Ok);
        }
        const ImVec2 tblSize(std::max(1.0f, availW),
                             std::max(1.0f, ImGui::GetContentRegionAvail().y - jk::text::ScaleUiPxF(28.0f)));
        if (ImGui::BeginTable("##insatbl", 7,
                              ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg |
                                  ImGuiTableFlags_ScrollY,
                              tblSize)) {
            ImGui::TableSetupScrollFreeze(0, 1);
            ImGui::TableSetupColumn("Name", ImGuiTableColumnFlags_WidthStretch, 1.4f);
            ImGui::TableSetupColumn("Rank", ImGuiTableColumnFlags_WidthStretch, 1.0f);
            ImGui::TableSetupColumn("Serial", ImGuiTableColumnFlags_WidthStretch, 1.2f);
            ImGui::TableSetupColumn("Unit", ImGuiTableColumnFlags_WidthStretch, 1.2f);
            ImGui::TableSetupColumn("Birth", ImGuiTableColumnFlags_WidthStretch, 1.0f);
            ImGui::TableSetupColumn("Enlist", ImGuiTableColumnFlags_WidthStretch, 1.0f);
            ImGui::TableSetupColumn("Specialty", ImGuiTableColumnFlags_WidthStretch, 1.3f);
            ImGui::TableHeadersRow();
            for (size_t i = 0; i < persons.persons.size(); ++i) {
                const PersonRec& p = persons.persons[i];
                ImGui::PushID(static_cast<int>(i));
                ImGui::TableNextRow();
                ImGui::TableSetColumnIndex(0);
                if (ImGui::Selectable(p.name.c_str(), static_cast<int>(i) == insaSel,
                                      ImGuiSelectableFlags_SpanAllColumns |
                                          ImGuiSelectableFlags_AllowDoubleClick)) {
                    insaSel = static_cast<int>(i);
                    if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
                        PrepareInsaForm(true);
                }
                ImGui::TableSetColumnIndex(1); ImGui::TextUnformatted(p.rank.c_str());
                ImGui::TableSetColumnIndex(2); ImGui::TextUnformatted(p.serial.c_str());
                ImGui::TableSetColumnIndex(3); ImGui::TextUnformatted(p.unit.c_str());
                ImGui::TableSetColumnIndex(4); ImGui::TextUnformatted(p.birth.c_str());
                ImGui::TableSetColumnIndex(5); ImGui::TextUnformatted(p.enlist.c_str());
                ImGui::TableSetColumnIndex(6); ImGui::TextUnformatted(p.specialty.c_str());
                ImGui::PopID();
            }
            ImGui::EndTable();
        }
        ui::SecondaryTextF("인원 %zu명 · 파일 %s · 부대 %s",
                           persons.persons.size(), persons.fileName.c_str(),
                           budae.c_str());
    }
    ImGui::EndChild();
    ImGui::PopStyleColor(1);

    // ---- 모달 공통 ----
    const float popW = std::min(w - margin * 2.0f,
                                jk::text::ScaleUiPxF(480.0f));
    ImGui::SetNextWindowSize(ImVec2(popW, 0.0f));
    auto beginModal = [&](const char* id) -> bool {
        if (modalRequested) {
            ImGui::OpenPopup(id);
            modalRequested = false;
        }
        const ImGuiWindowFlags flags = ImGuiWindowFlags_NoResize |
                                       ImGuiWindowFlags_NoSavedSettings |
                                       ImGuiWindowFlags_NoTitleBar;
        if (!ImGui::BeginPopupModal(id, nullptr, flags)) return false;
        return true;
    };
    auto modalButtons = [&](const char* okLabel, int okKind,
                            const std::function<void()>& onOk) {
        const float bw = jk::text::ScaleUiPxF(120.0f);
        if (ButtonColors(okLabel, bw, btnH, okKind)) onOk();
        ImGui::SameLine();
        if (ButtonColors("취소", bw, btnH, 0)) modal = MNone;
    };
    auto formRow = [&](const char* label, const std::function<void()>& widget) {
        ImGui::PushID(label);
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(label);
        ImGui::SameLine(jk::text::ScaleUiPxF(130.0f));
        ImGui::SetNextItemWidth(popW - jk::text::ScaleUiPxF(180.0f));
        widget();
        ImGui::PopID();
    };

    // 2.4G form
    if (modal == MM24Form && beginModal("##m24form")) {
        ImGui::TextUnformatted(formModify ? "2.4G 장비 수정" : "2.4G 장비 추가");
        ImGui::Separator();
        formRow("장비 명칭", [&]() {
            if (!formModify) ImGui::InputText("##fname", fName, sizeof(fName));
            else ImGui::TextUnformatted(baseName_.c_str());
        });
        formRow("등록 번호", [&]() {
            if (!formModify) ImGui::InputText("##fnumber", fNumber, sizeof(fNumber));
            else ImGui::TextUnformatted(baseNumber_.c_str());
        });
        formRow("소속", [&]() {
            if (ImGui::BeginCombo("##div", fDivision)) {
                for (const char* d : kDivisions) {
                    if (ImGui::Selectable(d, BufStr(fDivision) == d))
                        CopyBuf(fDivision, sizeof(fDivision), d);
                }
                ImGui::EndCombo();
            }
        });
        formRow("상태", [&]() {
            const char* items[] = { "Use", "Idle" };
            if (ImGui::BeginCombo("##use", items[fUseIndex])) {
                for (int i = 0; i < 2; ++i)
                    if (ImGui::Selectable(items[i], fUseIndex == i)) fUseIndex = i;
                ImGui::EndCombo();
            }
        });
        formRow("A 수량", [&]() { ImGui::InputText("##fa", fA, sizeof(fA)); });
        formRow("B 수량", [&]() { ImGui::InputText("##fb", fB, sizeof(fB)); });
        formRow("C 수량", [&]() { ImGui::InputText("##fc", fC, sizeof(fC)); });
        formRow("등록 일자", [&]() { ImGui::InputText("##fdate", fDate, sizeof(fDate)); });
        ImGui::Spacing();
        modalButtons("저장", 1, [&]() { CommitEq24Form(); });
        if (modal != MM24Form) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    } else if (modal == MM24Form) {
        // 팝업이 닫힌 뒤 잔여 상태 정리.
        modal = MNone;
    }

    // Bomb form
    if (modal == MBombForm && beginModal("##mbombform")) {
        ImGui::TextUnformatted(formModify ? "장비 재고 수정" : "장비 재고 추가");
        ImGui::Separator();
        formRow("탄약 종류", [&]() {
            if (formModify && editIndex >= 0) {
                ImGui::TextUnformatted(fKind);
            } else if (ImGui::BeginCombo("##fkind", fKind)) {
                for (const char* k : kAmmoKinds) {
                    if (ImGui::Selectable(k, BufStr(fKind) == k))
                        CopyBuf(fKind, sizeof(fKind), k);
                }
                ImGui::EndCombo();
            }
        });
        const char* unitLabels[] = { "HQ", "1st Co", "2nd Co", "3rd Co" };
        for (int u = 0; u < 4; ++u) {
            formRow(unitLabels[u], [&]() {
                ImGui::PushID(u);
                ImGui::InputText("##fcnt", fCounts[u], sizeof(fCounts[u]));
                ImGui::PopID();
            });
        }
        ImGui::Spacing();
        modalButtons("저장", 1, [&]() { CommitBombForm(); });
        if (modal != MBombForm) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    } else if (modal == MBombForm) {
        modal = MNone;
    }

    // Insa form
    if (modal == MInsaForm && beginModal("##minsaform")) {
        ImGui::TextUnformatted(formModify ? "인사 정보 수정" : "인사 정보 추가");
        ImGui::Separator();
        formRow("성명", [&]() { ImGui::InputText("##iname", fName, sizeof(fName)); });
        formRow("계급", [&]() {
            if (ImGui::BeginCombo("##irank", fRank)) {
                for (const char* r : kRanks)
                    if (ImGui::Selectable(r, BufStr(fRank) == r))
                        CopyBuf(fRank, sizeof(fRank), r);
                ImGui::EndCombo();
            }
        });
        formRow("군번", [&]() {
            if (!formModify) ImGui::InputText("##iserial", fSerial, sizeof(fSerial));
            else ImGui::TextUnformatted(baseSerial_.c_str());
        });
        formRow("부대", [&]() { ImGui::InputText("##iunit", fUnit, sizeof(fUnit)); });
        formRow("생년월일", [&]() { ImGui::InputText("##ibirth", fBirth, sizeof(fBirth)); });
        formRow("입대일", [&]() { ImGui::InputText("##ienlist", fEnlist, sizeof(fEnlist)); });
        formRow("특기", [&]() { ImGui::InputText("##ispec", fSpecialty, sizeof(fSpecialty)); });
        ImGui::Spacing();
        modalButtons("저장", 1, [&]() { CommitInsaForm(); });
        if (modal != MInsaForm) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    } else if (modal == MInsaForm) {
        modal = MNone;
    }

    // Password
    if (modal == MPassword && beginModal("##mpass")) {
        ImGui::TextUnformatted("인사 관리 잠금 해제");
        ImGui::Separator();
        ImGui::TextUnformatted("비밀번호를 입력하세요");
        ImGui::SetNextItemWidth(popW - jk::text::ScaleUiPxF(32.0f));
        if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
        const bool enterPass = ImGui::InputText(
            "##pass", fPassword, sizeof(fPassword),
            ImGuiInputTextFlags_Password | ImGuiInputTextFlags_EnterReturnsTrue);
        ImGui::Spacing();
        auto submitPass = [&]() {
            if (BufStr(fPassword) == kStubPassword) {
                insaUnlocked = true;
                screen = Insa;
                modal = MNone;
                persons.Load();
            } else {
                modal = MNone;
                fPassword[0] = '\0';
                ShowMessage("Error", "Incorrect password.");
            }
        };
        if (enterPass) submitPass();
        modalButtons("확인", 1, submitPass);
        if (modal != MPassword) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    } else if (modal == MPassword) {
        modal = MNone;
    }

    // Search
    if (modal == MSearch && beginModal("##msearch")) {
        ImGui::TextUnformatted("인원 검색");
        ImGui::Separator();
        ImGui::TextUnformatted("성명");
        ImGui::SetNextItemWidth(popW - jk::text::ScaleUiPxF(32.0f));
        if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
        const bool enterSearch = ImGui::InputText(
            "##fsearch", fSearch, sizeof(fSearch),
            ImGuiInputTextFlags_EnterReturnsTrue);
        ImGui::Spacing();
        auto submitSearch = [&]() {
            const int idx = persons.FindIndexByName(BufStr(fSearch));
            if (idx < 0) {
                modal = MNone;
                ShowMessage("Personnel",
                            std::string("Not found: ") + BufStr(fSearch));
            } else {
                insaSel = idx;
                modal = MNone;
                SetStatus(std::string("선택: ") + BufStr(fSearch),
                          ui::BannerKind::Info);
            }
        };
        if (enterSearch) submitSearch();
        modalButtons("검색", 1, submitSearch);
        if (modal != MSearch) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    } else if (modal == MSearch) {
        modal = MNone;
    }

    // Unit change
    if (modal == MUnit && beginModal("##munit")) {
        ImGui::TextUnformatted("부대 변경");
        ImGui::Separator();
        for (const char* u : kUnits) {
            if (ui::Chip(u, budae == u)) budae = u;
            ImGui::SameLine();
        }
        ImGui::NewLine();
        ImGui::Spacing();
        modalButtons("확인", 1, [&]() {
            modal = MNone;
            SetStatus("현재 부대: " + budae, ui::BannerKind::Ok);
        });
        if (modal != MUnit) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    } else if (modal == MUnit) {
        modal = MNone;
    }

    // File select
    if (modal == MFile && beginModal("##mfile")) {
        ImGui::TextUnformatted("파일 선택");
        ImGui::Separator();
        ImGui::TextUnformatted("경로");
        ImGui::SetNextItemWidth(popW - jk::text::ScaleUiPxF(32.0f));
        ImGui::InputText("##fpath", fPath, sizeof(fPath));
        ImGui::Spacing();
        modalButtons("확인", 1, [&]() {
            const std::string p = fPath;
            modal = MNone;
            ShowMessage("File Select", p);
        });
        if (modal != MFile) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    } else if (modal == MFile) {
        modal = MNone;
    }

    // Totals / Message / Confirm
    auto genericModal = [&](const char* id, Modal match, const char* title,
                            const std::string& body, const char* okLabel,
                            int okKind, const std::function<void()>& onOk) {
        if (modal == match && beginModal(id)) {
            ImGui::TextUnformatted(title);
            ImGui::Separator();
            ImGui::TextUnformatted(body.c_str());
            ImGui::Spacing();
            modalButtons(okLabel, okKind, onOk);
            if (modal != match) ImGui::CloseCurrentPopup();
            ImGui::EndPopup();
        } else if (modal == match) {
            modal = MNone;
        }
    };

    if (modal == MTotalsEq24) {
        int n = 0, a = 0, b = 0, c = 0;
        eq24.CountTotals(n, a, b, c);
        char buf[192];
        std::snprintf(buf, sizeof(buf),
                      "레코드 %d\nA 합계 %d · B 합계 %d · C 합계 %d", n, a, b, c);
        genericModal("##mtot24", MTotalsEq24, "2.4G 장비 합계", buf, "닫기", 1,
                     [&]() { modal = MNone; });
    } else if (modal == MTotalsBomb) {
        int tot[4] = { 0, 0, 0, 0 };
        bomb.UnitTotals(tot);
        char buf[192];
        std::snprintf(buf, sizeof(buf),
                      "종류 %zu\nHQ %d · 1st Co %d · 2nd Co %d · 3rd Co %d",
                      bomb.stocks.size(), tot[0], tot[1], tot[2], tot[3]);
        genericModal("##mtotbomb", MTotalsBomb, "장비 합계", buf, "닫기", 1,
                     [&]() { modal = MNone; });
    } else if (modal == MTotalsInsa) {
        int o = 0, nc = 0, e = 0;
        persons.RankCounts(o, nc, e);
        char buf[192];
        std::snprintf(buf, sizeof(buf),
                      "총 %zu명\nOfficer %d · NCO %d · Enlisted %d",
                      persons.persons.size(), o, nc, e);
        genericModal("##mtotinsa", MTotalsInsa, "인사 합계", buf, "닫기", 1,
                     [&]() { modal = MNone; });
    } else if (modal == MMessage) {
        genericModal("##mmsg", MMessage, msgTitle_.c_str(), msgBody_, "확인", 1,
                     [&]() { modal = MNone; });
    } else if (modal == MConfirmEq24) {
        genericModal("##mceq24", MConfirmEq24, "2.4G 장비 삭제",
                     "선택한 레코드를 삭제할까요?", "삭제", 2, [&]() {
                         const int idx = SelectedEq24KindIndex();
                         if (idx >= 0) {
                             eq24.DeleteKind(static_cast<size_t>(idx));
                             eq24.Save();
                             eq24Sel = -1;
                         }
                         modal = MNone;
                         SetStatus("삭제했습니다", ui::BannerKind::Ok);
                     });
    } else if (modal == MConfirmBomb) {
        genericModal("##mcbomb", MConfirmBomb, "장비 재고 삭제",
                     "선택한 레코드를 삭제할까요?", "삭제", 2, [&]() {
                         if (bombSel >= 0 &&
                             bombSel < static_cast<int>(bomb.stocks.size())) {
                             bomb.DeleteRecord(static_cast<size_t>(bombSel));
                             bomb.Save();
                             bombSel = -1;
                         }
                         modal = MNone;
                         SetStatus("삭제했습니다", ui::BannerKind::Ok);
                     });
    } else if (modal == MConfirmInsa) {
        genericModal("##mcinsa", MConfirmInsa, "인원 삭제",
                     "선택한 인원을 삭제할까요?", "삭제", 2, [&]() {
                         if (insaSel >= 0 &&
                             insaSel < static_cast<int>(persons.persons.size())) {
                             persons.DeleteRecord(static_cast<size_t>(insaSel));
                             persons.Save();
                             insaSel = -1;
                         }
                         modal = MNone;
                         SetStatus("삭제했습니다", ui::BannerKind::Ok);
                     });
    }

    ImGui::PopStyleColor(1);
    ImGui::PopStyleVar(1);
    ImGui::End();
    ImGui::PopStyleVar(2);
}

ClientJangoApp::ClientJangoApp() : impl_(std::make_unique<Impl>()) {}
ClientJangoApp::~ClientJangoApp() = default;

void ClientJangoApp::OnInit() {
    impl_->app = this;
    impl_->eq24.Load();
    impl_->bomb.Load();
    impl_->persons.Load();
    auto main = std::make_unique<JKWindow>("잔고");
    main->SetWindowRect(JKRect{ 0, 0, jk::text::ScaleUiPx(1280),
                                   jk::text::ScaleUiPx(680) });
    main->SetAttrFlags(WA_CHROMELESS);
    SetMainWindow(std::move(main));

    ImGui::CreateContext();
    jk::theme::ApplyImGuiTheme();
    ImGui::GetIO().IniFilename = nullptr;
    (void)jk::text::AddImGuiKoreanFont(ImGui::GetIO().Fonts);
}

void ClientJangoApp::OnClose() {
    if (impl_) {
        impl_->eq24.Save();
        impl_->bomb.Save();
        impl_->persons.Save();
    }
    if (impl_->imguiReady_) {
        ImGui_ImplJKWindow_Shutdown();
        ImGui::DestroyContext();
        impl_->imguiReady_ = false;
    }
}

void ClientJangoApp::OnThemeChanged() {
    jk::theme::ApplyImGuiTheme();
    impl_->frameDirty_ = true;
}

void ClientJangoApp::OnDisplayScaleChanged() { impl_->frameDirty_ = true; }

bool ClientJangoApp::PreProcessMessage(const JKEvent& ev) {
    ImGui_ImplJKWindow_ProcessJKEvent(ev);
    impl_->frameDirty_ = true;
    return true;
}

bool ClientJangoApp::IsFrameDirty() const { return impl_->frameDirty_; }

void ClientJangoApp::OnFrameCommitted() { impl_->frameDirty_ = false; }

void ClientJangoApp::RenderOverlay(SDL_Renderer* renderer, int w, int h) {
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
