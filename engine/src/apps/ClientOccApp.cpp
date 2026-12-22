// ClientOccApp.cpp — OCC(2CAOCC C2) 클라 UI (ImGui 재작성, 2026-12-23).
#include <apps/ClientOccApp.h>

#include <apps/OccUI.h>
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

const char* kTargetTypes[] = { "Armor", "Infantry", "Artillery", "Air" };
const char* kUnitTypes[] = { "Howitzer", "Rocket", "Air" };
const char* kUnitStatus[] = { "Standby", "Firing", "Moving" };
const char* kFireTypes[] = { "Immediate", "Planned" };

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

int TargetTypeIndex(const std::string& type) {
    for (int i = 0; i < 4; ++i)
        if (type == kTargetTypes[i]) return i;
    return 0;
}
int UnitStatusIndex(const std::string& type) {
    for (int i = 0; i < 3; ++i)
        if (type == kUnitStatus[i]) return i;
    return 0;
}

}  // namespace

class ClientOccApp::Impl {
public:
    ClientOccApp* app = nullptr;
    OccDataManager dataMan;
    OccUnitManager unitMan;
    OccFireManager fireMan;
    int timerCounter = 0;
    std::string status_ = "OCC 준비되었습니다";
    ui::BannerKind statusKind_ = ui::BannerKind::Info;

    int targetSel = -1;
    int unitSel = -1;
    int fireSel = -1;

    enum Modal { MNone = 0, MTargetForm, MUnitForm, MFire, MAbout, MMessage,
                 MConfirmTarget, MConfirmUnit };
    Modal modal = MNone;
    bool modalRequested = false;
    bool formModify = false;
    int editIndex = -1;

    char tName[64] = "";
    int tType = 0;
    char tX[32] = "0";
    char tY[32] = "0";

    char uName[64] = "";
    int uType = 0;
    int uStatus = 0;
    char uAmmo[32] = "0";
    char uX[32] = "0";
    char uY[32] = "0";

    int fireUnit = 0;
    int fireTarget = 0;
    int fireType = 0;
    char fireTime[32] = "0";
    std::string msgTitle_;
    std::string msgBody_;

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
    void ClampSelections() {
        if (targetSel >= static_cast<int>(dataMan.targets.size())) targetSel = -1;
        if (unitSel >= static_cast<int>(unitMan.units.size())) unitSel = -1;
        if (fireSel >= static_cast<int>(fireMan.orders.size())) fireSel = -1;
    }

    void PrepareTargetForm(bool modify) {
        formModify = modify;
        editIndex = modify ? targetSel : -1;
        if (modify && targetSel >= 0 &&
            targetSel < static_cast<int>(dataMan.targets.size())) {
            const OccTarget& t = dataMan.targets[static_cast<size_t>(targetSel)];
            CopyBuf(tName, sizeof(tName), t.name);
            tType = TargetTypeIndex(t.type);
            std::snprintf(tX, sizeof(tX), "%d", t.x);
            std::snprintf(tY, sizeof(tY), "%d", t.y);
        } else {
            tName[0] = '\0';
            tType = 0;
            std::snprintf(tX, sizeof(tX), "%d", 1000);
            std::snprintf(tY, sizeof(tY), "%d", 1000);
        }
        OpenModal(MTargetForm);
    }
    void CommitTargetForm() {
        const std::string name = BufStr(tName);
        if (name.empty()) {
            ShowMessage("OCC", "Name is required.");
            return;
        }
        OccTarget t;
        t.name = name;
        t.type = kTargetTypes[std::clamp(tType, 0, 3)];
        t.x = std::clamp(apputil::ParseInt(tX), 0, 2000);
        t.y = std::clamp(apputil::ParseInt(tY), 0, 2000);
        if (formModify && editIndex >= 0) {
            dataMan.UpdateRecord(static_cast<size_t>(editIndex), t);
        } else {
            targetSel = dataMan.AddRecord(t);
        }
        dataMan.Save();
        modal = MNone;
        ClampSelections();
        SetStatus("목표를 저장했습니다", ui::BannerKind::Ok);
    }

    void PrepareUnitForm(bool modify) {
        formModify = modify;
        editIndex = modify ? unitSel : -1;
        if (modify && unitSel >= 0 &&
            unitSel < static_cast<int>(unitMan.units.size())) {
            const OccUnit& u = unitMan.units[static_cast<size_t>(unitSel)];
            CopyBuf(uName, sizeof(uName), u.name);
            int ti = 0;
            for (int i = 0; i < 3; ++i)
                if (u.type == kUnitTypes[i]) ti = i;
            uType = ti;
            uStatus = std::clamp(u.status, 0, 2);
            std::snprintf(uAmmo, sizeof(uAmmo), "%d", u.ammo);
            std::snprintf(uX, sizeof(uX), "%d", u.x);
            std::snprintf(uY, sizeof(uY), "%d", u.y);
        } else {
            uName[0] = '\0';
            uType = 0;
            uStatus = 0;
            std::snprintf(uAmmo, sizeof(uAmmo), "%d", 0);
            std::snprintf(uX, sizeof(uX), "%d", 500);
            std::snprintf(uY, sizeof(uY), "%d", 500);
        }
        OpenModal(MUnitForm);
    }
    void CommitUnitForm() {
        const std::string name = BufStr(uName);
        if (name.empty()) {
            ShowMessage("OCC", "Name is required.");
            return;
        }
        OccUnit u;
        u.name = name;
        u.type = kUnitTypes[std::clamp(uType, 0, 2)];
        u.status = std::clamp(uStatus, 0, 2);
        u.ammo = std::max(0, apputil::ParseInt(uAmmo));
        u.x = std::clamp(apputil::ParseInt(uX), 0, 2000);
        u.y = std::clamp(apputil::ParseInt(uY), 0, 2000);
        if (formModify && editIndex >= 0) {
            unitMan.UpdateUnit(static_cast<size_t>(editIndex), u);
        } else {
            unitSel = unitMan.AddUnit(u);
        }
        unitMan.Save();
        modal = MNone;
        ClampSelections();
        SetStatus("유닛을 저장했습니다", ui::BannerKind::Ok);
    }

    void OpenFireModal() {
        if (unitMan.units.empty() || dataMan.targets.empty()) {
            ShowMessage("OCC", "Add at least one unit and one target first.");
            return;
        }
        fireUnit = 0;
        fireTarget = 0;
        fireType = 0;
        std::snprintf(fireTime, sizeof(fireTime), "%d", 0);
        fireSel = -1;
        OpenModal(MFire);
    }
    void AddFireOrder() {
        if (unitMan.units.empty() || dataMan.targets.empty()) return;
        OccFireOrder o;
        o.unitName = unitMan.units[static_cast<size_t>(
            std::clamp(fireUnit, 0, static_cast<int>(unitMan.units.size()) - 1))].name;
        const int ti = std::clamp(fireTarget, 0,
                                  static_cast<int>(dataMan.targets.size()) - 1);
        o.targetName = dataMan.targets[static_cast<size_t>(ti)].name;
        o.targetType = TargetTypeIndex(dataMan.targets[static_cast<size_t>(ti)].type);
        o.fireType = std::clamp(fireType, 0, 1);
        o.time = std::max(0, apputil::ParseInt(fireTime));
        fireSel = fireMan.AddOrder(o);
        fireMan.Save();
        SetStatus("사격 명령을 추가했습니다", ui::BannerKind::Ok);
    }
    void DeleteFireOrder() {
        if (fireSel < 0 || fireSel >= static_cast<int>(fireMan.orders.size()))
            return;
        fireMan.DeleteOrder(static_cast<size_t>(fireSel));
        fireMan.Save();
        fireSel = -1;
        SetStatus("사격 명령을 삭제했습니다", ui::BannerKind::Ok);
    }

    bool ButtonColors(const char* label, float w, float h, int kind);
    void BuildUi(float w, float h);
};

bool ClientOccApp::Impl::ButtonColors(const char* label, float w, float h,
                                      int kind) {
    const auto& t = jk::theme::current();
    const SDL_Color base = kind == 1   ? t.selectionBg
                           : kind == 2 ? t.chromeCloseHover
                                       : t.widgetFace;
    const SDL_Color fg = kind == 1 || kind == 2 ? t.selectionText : t.widgetText;
    ImGui::PushStyleColor(ImGuiCol_Button, theme::ToImVec4(base));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered,
                          theme::ToImVec4(theme::Lighten(base, 0.10f)));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive,
                          theme::ToImVec4(theme::Lighten(base, -0.10f)));
    ImGui::PushStyleColor(ImGuiCol_Text, theme::ToImVec4(fg));
    const bool clicked = ImGui::Button(label, ImVec2(w, h));
    ImGui::PopStyleColor(4);
    return clicked;
}

void ClientOccApp::Impl::BuildUi(float w, float h) {
    const auto& t = jk::theme::current();
    const float s = jk::text::LiveImGuiScale();
    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(ImVec2(w, h));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    const bool open = ImGui::Begin(
        "##occ", nullptr,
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
    const float margin = jk::text::ScaleUiPxF(12.0f);
    const float gap = jk::text::ScaleUiPxF(8.0f);
    const float rowH = jk::text::ScaleUiPxF(38.0f);
    const float top = std::max(jk::text::ScaleUiPxF(8.0f),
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
        const char* brand = "OCC";
        const float bFs = fs * 1.25f;
        const ImVec2 bs = font->CalcTextSizeA(bFs, FLT_MAX, 0.0f, brand);
        dl->AddText(font, bFs, ImVec2(margin, y1 + (rowH - bs.y) * 0.5f),
                    colText, brand);
        float px = margin + bs.x + gap * 1.5f;
        const std::string pillTxt =
            "목표 " + std::to_string(dataMan.targets.size()) + " · 유닛 " +
            std::to_string(unitMan.units.size()) + " · 명령 " +
            std::to_string(fireMan.orders.size()) + " · T+" +
            std::to_string(timerCounter) + "s";
        const ImVec2 pts = ImGui::CalcTextSize(pillTxt.c_str());
        const float pw = std::min(pts.x + jk::text::ScaleUiPxF(28.0f),
                                  std::max(jk::text::ScaleUiPxF(120.0f),
                                           w * 0.42f));
        dl->AddRectFilled(ImVec2(px, y1), ImVec2(px + pw, y1 + rowH),
                          ui::KitColor(cardFill), rowH * 0.5f);
        dl->AddRect(ImVec2(px, y1), ImVec2(px + pw, y1 + rowH),
                    ui::KitColor(cardBorder), rowH * 0.5f, 0,
                    std::max(1.0f, s));
        dl->AddText(font, fs,
                    ImVec2(px + jk::text::ScaleUiPxF(14.0f),
                           y1 + (rowH - pts.y) * 0.5f),
                    colText, pillTxt.c_str(), nullptr,
                    pw - jk::text::ScaleUiPxF(28.0f));

        const float btnH = rowH;
        const float bw = jk::text::ScaleUiPxF(74.0f);
        const char* labels[] = { "정보", "저장", "사격", "종료" };
        int kinds[] = { 0, 0, 1, 2 };
        float bx = w - margin - (bw + gap * 0.5f) * 4.0f;
        for (int i = 0; i < 4; ++i) {
            ImGui::SetCursorScreenPos(ImVec2(bx, y1));
            if (ButtonColors(labels[i], bw, btnH, kinds[i])) {
                switch (i) {
                    case 0: OpenModal(MAbout); break;
                    case 1:
                        dataMan.Save();
                        unitMan.Save();
                        fireMan.Save();
                        SetStatus("모두 저장했습니다: " + dataMan.fileName,
                                  ui::BannerKind::Ok);
                        break;
                    case 2: OpenFireModal(); break;
                    case 3: app->RequestQuit(); break;
                    default: break;
                }
            }
            bx += bw + gap * 0.5f;
        }
    }

    // ---- 본문: 좌측 두 목록 + 우측 지도 ----
    const float contentY = y1 + rowH + gap * 1.2f;
    const float statusBarH =
        status_.empty() ? 0.0f : jk::text::ScaleUiPxF(36.0f);
    const float contentH = std::max(jk::text::ScaleUiPxF(200.0f),
                                    h - contentY - margin - statusBarH);
    const float leftW = std::min(jk::text::ScaleUiPxF(540.0f),
                                 std::max(jk::text::ScaleUiPxF(300.0f),
                                          w * 0.42f));
    const float listGap = gap;
    const float panelH = (contentH - listGap) * 0.5f;
    const float leftX = margin;
    const float mapX = leftX + leftW + gap;
    const float mapW = std::max(1.0f, w - mapX - margin);

    const float smallBtnH = jk::text::ScaleUiPxF(34.0f);
    auto sectionPanel = [&](float px, float py, float pw, float ph,
                            const char* title, float* outListTop,
                            float* outListH, int addMode, int modifyMode) {
        dl->AddRectFilled(ImVec2(px, py), ImVec2(px + pw, py + ph),
                          ui::KitColor(cardFill), jk::text::ScaleUiPxF(10.0f));
        dl->AddRect(ImVec2(px, py), ImVec2(px + pw, py + ph),
                    ui::KitColor(cardBorder), jk::text::ScaleUiPxF(10.0f), 0,
                    std::max(1.0f, s));
        const float pad = jk::text::ScaleUiPxF(10.0f);
        dl->AddText(ImVec2(px + pad, py + pad), colText, title);
        float bx = px + pw - pad - (jk::text::ScaleUiPxF(58.0f) + gap * 0.5f) *
                                     3.0f;
        const float sbw = jk::text::ScaleUiPxF(58.0f);
        ImGui::SetCursorScreenPos(ImVec2(bx, py + pad * 0.6f));
        if (ButtonColors("추가", sbw, smallBtnH, 1)) {
            if (addMode == 0)
                PrepareTargetForm(false);
            else
                PrepareUnitForm(false);
        }
        bx += sbw + gap * 0.5f;
        ImGui::SetCursorScreenPos(ImVec2(bx, py + pad * 0.6f));
        if (ButtonColors("수정", sbw, smallBtnH, 0)) {
            if (modifyMode == 0) {
                if (targetSel < 0 ||
                    targetSel >= static_cast<int>(dataMan.targets.size()))
                    ShowMessage("OCC", "Select a target first.");
                else
                    PrepareTargetForm(true);
            } else {
                if (unitSel < 0 ||
                    unitSel >= static_cast<int>(unitMan.units.size()))
                    ShowMessage("OCC", "Select a unit first.");
                else
                    PrepareUnitForm(true);
            }
        }
        bx += sbw + gap * 0.5f;
        ImGui::SetCursorScreenPos(ImVec2(bx, py + pad * 0.6f));
        if (ButtonColors("삭제", sbw, smallBtnH, 2)) {
            if (modifyMode == 0) {
                if (targetSel < 0 ||
                    targetSel >= static_cast<int>(dataMan.targets.size()))
                    ShowMessage("OCC", "Select a target first.");
                else
                    OpenModal(MConfirmTarget);
            } else {
                if (unitSel < 0 ||
                    unitSel >= static_cast<int>(unitMan.units.size()))
                    ShowMessage("OCC", "Select a unit first.");
                else
                    OpenModal(MConfirmUnit);
            }
        }
        *outListTop = py + pad + fs + gap;
        *outListH = std::max(jk::text::ScaleUiPxF(40.0f),
                             py + ph - pad - (*outListTop));
    };

    float targetTop = 0.0f, targetListH = 0.0f;
    float unitTop = 0.0f, unitListH = 0.0f;
    // 먼저 지도 패널을 그리고, 좌측 패널 내용은 ImGui 리스트로 채운다.
    // 레이아웃 계산을 위해 헤더 높이만 먼저 구한다.
    sectionPanel(leftX, contentY, leftW, panelH, "목표", &targetTop,
                 &targetListH, 0, 0);
    sectionPanel(leftX, contentY + panelH + listGap, leftW, panelH, "유닛",
                 &unitTop, &unitListH, 1, 1);

    // 좌측 목록(자식 창 스크롤).
    auto listChild = [&](const char* id, float px, float py, float pw,
                         float ph, const std::function<void()>& content) {
        ImGui::SetCursorScreenPos(ImVec2(px, py));
        ImGui::PushStyleColor(ImGuiCol_ChildBg, IM_COL32(0, 0, 0, 0));
        ImGui::BeginChild(id, ImVec2(std::max(1.0f, pw),
                                     std::max(1.0f, ph)),
                          false, ImGuiWindowFlags_NoBackground);
        content();
        ImGui::EndChild();
        ImGui::PopStyleColor(1);
    };
    const float listPad = jk::text::ScaleUiPxF(10.0f);
    const float listW = std::max(1.0f, leftW - listPad * 2.0f);
    auto drawTargetList = [&]() {
        ImDrawList* cdl = ImGui::GetWindowDrawList();
        for (size_t i = 0; i < dataMan.targets.size(); ++i) {
            const OccTarget& tg = dataMan.targets[i];
            ImGui::PushID(static_cast<int>(i));
            const float rh = jk::text::ScaleUiPxF(34.0f);
            const ImVec2 p = ImGui::GetCursorScreenPos();
            const bool sel = static_cast<int>(i) == targetSel;
            if (ImGui::Selectable("##trow", sel, 0, ImVec2(listW, rh))) {
                targetSel = static_cast<int>(i);
                targetSel = std::clamp(targetSel, -1,
                                       static_cast<int>(dataMan.targets.size()) - 1);
                frameDirty_ = true;
            }
            char line[160];
            std::snprintf(line, sizeof(line), "%s  ·  %s  ·  (%d, %d)",
                          tg.name.c_str(), tg.type.c_str(), tg.x, tg.y);
            cdl->AddText(ImVec2(p.x + jk::text::ScaleUiPxF(8.0f),
                                p.y + (rh - fs) * 0.5f),
                         sel ? ui::KitColor(t.selectionText) : colText, line);
            ImGui::PopID();
        }
        if (dataMan.targets.empty()) {
            ui::SecondaryText("목표가 없습니다. 추가 버튼으로 등록하세요.");
        }
    };
    auto drawUnitList = [&]() {
        ImDrawList* cdl = ImGui::GetWindowDrawList();
        for (size_t i = 0; i < unitMan.units.size(); ++i) {
            const OccUnit& u = unitMan.units[i];
            ImGui::PushID(static_cast<int>(i) + 1000);
            const float rh = jk::text::ScaleUiPxF(34.0f);
            const ImVec2 p = ImGui::GetCursorScreenPos();
            const bool sel = static_cast<int>(i) == unitSel;
            if (ImGui::Selectable("##urow", sel, 0, ImVec2(listW, rh))) {
                unitSel = static_cast<int>(i);
                frameDirty_ = true;
            }
            const char* st = kUnitStatus[std::clamp(u.status, 0, 2)];
            char line[160];
            std::snprintf(line, sizeof(line), "%s  ·  %s  ·  %s  ·  탄 %d  ·  (%d, %d)",
                          u.name.c_str(), u.type.c_str(), st, u.ammo, u.x, u.y);
            cdl->AddText(ImVec2(p.x + jk::text::ScaleUiPxF(8.0f),
                                p.y + (rh - fs) * 0.5f),
                         sel ? ui::KitColor(t.selectionText) : colText, line);
            ImGui::PopID();
        }
        if (unitMan.units.empty()) {
            ui::SecondaryText("유닛이 없습니다. 추가 버튼으로 등록하세요.");
        }
    };
    listChild("##targets", leftX + listPad, targetTop, listW, targetListH,
              drawTargetList);
    listChild("##units", leftX + listPad, unitTop, listW, unitListH,
              drawUnitList);

    // ---- 지도 ----
    dl->AddRectFilled(ImVec2(mapX, contentY),
                      ImVec2(mapX + mapW, contentY + contentH),
                      ui::KitColor(cardFill), jk::text::ScaleUiPxF(10.0f));
    dl->AddRect(ImVec2(mapX, contentY), ImVec2(mapX + mapW, contentY + contentH),
                ui::KitColor(cardBorder), jk::text::ScaleUiPxF(10.0f), 0,
                std::max(1.0f, s));
    const float mpad = jk::text::ScaleUiPxF(10.0f);
    const float legendH = jk::text::ScaleUiPxF(30.0f);
    const float mapAreaX = mapX + mpad;
    const float mapAreaY = contentY + mpad;
    const float mapAreaW = std::max(1.0f, mapW - mpad * 2.0f);
    const float mapAreaH =
        std::max(1.0f, contentH - mpad * 2.0f - legendH - gap);
    const SDL_Color mapBg = dark ? MixC(bg, t.selectionBg, 0.08f)
                                 : MixC(bg, t.selectionBg, 0.06f);
    dl->AddRectFilled(ImVec2(mapAreaX, mapAreaY),
                      ImVec2(mapAreaX + mapAreaW, mapAreaY + mapAreaH),
                      ui::KitColor(mapBg), jk::text::ScaleUiPxF(8.0f));
    const SDL_Color gridCol = MixC(mapBg, t.widgetText, 0.16f);
    auto worldX = [&](int wx) {
        return mapAreaX + static_cast<float>(wx) * mapAreaW / 2000.0f;
    };
    auto worldY = [&](int wy) {
        return mapAreaY + static_cast<float>(wy) * mapAreaH / 2000.0f;
    };
    for (int wv = 250; wv < 2000; wv += 250) {
        const float gx = worldX(wv);
        const float gy = worldY(wv);
        dl->AddLine(ImVec2(gx, mapAreaY), ImVec2(gx, mapAreaY + mapAreaH),
                    ui::KitColor(gridCol), 1.0f);
        dl->AddLine(ImVec2(mapAreaX, gy), ImVec2(mapAreaX + mapAreaW, gy),
                    ui::KitColor(gridCol), 1.0f);
        if (wv % 500 == 0) {
            char buf[16];
            std::snprintf(buf, sizeof(buf), "%d", wv);
            dl->AddText(ImVec2(gx + 2.0f, mapAreaY + 2.0f),
                        ui::KitColor(muted), buf);
            dl->AddText(ImVec2(mapAreaX + 2.0f, gy + 2.0f),
                        ui::KitColor(muted), buf);
        }
    }

    auto drawTargetGlyph = [&](float px, float py, int ti, ImU32 col,
                               bool selected) {
        if (selected) {
            dl->AddLine(ImVec2(mapAreaX, py),
                        ImVec2(mapAreaX + mapAreaW, py),
                        ui::KitColor(t.chromeCloseHover, 160), 1.0f);
            dl->AddLine(ImVec2(px, mapAreaY),
                        ImVec2(px, mapAreaY + mapAreaH),
                        ui::KitColor(t.chromeCloseHover, 160), 1.0f);
            dl->AddRect(ImVec2(px - 14.0f, py - 12.0f),
                        ImVec2(px + 14.0f, py + 12.0f),
                        ui::KitColor(t.chromeCloseHover), 0.0f, 0,
                        std::max(1.0f, 2.0f * s));
        }
        if (ti == 3) {
            dl->AddQuad(ImVec2(px, py - 9.0f), ImVec2(px + 10.0f, py),
                        ImVec2(px, py + 9.0f), ImVec2(px - 10.0f, py),
                        col, std::max(1.2f, 1.5f * s));
            return;
        }
        const ImVec2 a(px - 10.0f, py - 7.0f);
        const ImVec2 b(px + 10.0f, py + 7.0f);
        dl->AddRect(a, b, col, 0.0f, 0, std::max(1.2f, 1.5f * s));
        if (ti == 0) {
            dl->AddCircle(ImVec2(px, py), 5.0f, col, 16, std::max(1.0f, s));
        } else if (ti == 1) {
            dl->AddLine(a, b, col, std::max(1.0f, s));
            dl->AddLine(ImVec2(a.x, b.y), ImVec2(b.x, a.y), col,
                        std::max(1.0f, s));
        } else {
            dl->AddCircleFilled(ImVec2(px, py), 3.0f, col);
        }
    };
    auto drawUnitGlyph = [&](float px, float py, ImU32 col, bool selected) {
        if (selected) {
            dl->AddRect(ImVec2(px - 14.0f, py - 12.0f),
                        ImVec2(px + 14.0f, py + 12.0f), col, 0.0f, 0,
                        std::max(1.0f, 2.0f * s));
        }
        const ImU32 fill = ui::KitColor(t.selectionBg);
        dl->AddCircleFilled(ImVec2(px, py), 8.0f, fill, 20);
        dl->AddCircle(ImVec2(px, py), 8.0f, col, 20, std::max(1.0f, s));
    };

    // 목표/유닛 그리기.
    for (size_t i = 0; i < dataMan.targets.size(); ++i) {
        const OccTarget& tg = dataMan.targets[i];
        const float px = worldX(tg.x);
        const float py = worldY(tg.y);
        const bool sel = static_cast<int>(i) == targetSel;
        drawTargetGlyph(px, py, TargetTypeIndex(tg.type), colText, sel);
        dl->AddText(ImVec2(px + 14.0f, py - fs * 0.5f), colText,
                    tg.name.c_str());
    }
    const ImU32 unitText = ui::KitColor(t.widgetText);
    for (size_t i = 0; i < unitMan.units.size(); ++i) {
        const OccUnit& u = unitMan.units[i];
        const float px = worldX(u.x);
        const float py = worldY(u.y);
        const bool sel = static_cast<int>(i) == unitSel;
        drawUnitGlyph(px, py, sel ? ui::KitColor(t.selectionText) : unitText,
                      sel);
        dl->AddText(ImVec2(px + 14.0f, py - fs * 0.5f),
                    ui::KitColor(t.widgetText), u.name.c_str());
    }

    // 지도 클릭 선택.
    ImGui::SetCursorScreenPos(ImVec2(mapAreaX, mapAreaY));
    ImGui::InvisibleButton("##map", ImVec2(mapAreaW, mapAreaH),
                           ImGuiButtonFlags_MouseButtonLeft);
    if (ImGui::IsItemClicked(ImGuiMouseButton_Left)) {
        const ImVec2 mp = ImGui::GetIO().MousePos;
        int picked = -1;
        float best = 18.0f * std::max(1.0f, s);
        for (int i = static_cast<int>(dataMan.targets.size()) - 1; i >= 0; --i) {
            const OccTarget& tg = dataMan.targets[static_cast<size_t>(i)];
            const float dx = mp.x - worldX(tg.x);
            const float dy = mp.y - worldY(tg.y);
            const float d = std::sqrt(dx * dx + dy * dy);
            if (d <= best) {
                best = d;
                picked = i;
            }
        }
        if (picked >= 0) {
            targetSel = picked;
        } else {
            picked = -1;
            best = 18.0f * std::max(1.0f, s);
            for (int i = static_cast<int>(unitMan.units.size()) - 1; i >= 0; --i) {
                const OccUnit& u = unitMan.units[static_cast<size_t>(i)];
                const float dx = mp.x - worldX(u.x);
                const float dy = mp.y - worldY(u.y);
                const float d = std::sqrt(dx * dx + dy * dy);
                if (d <= best) {
                    best = d;
                    picked = i;
                }
            }
            if (picked >= 0) unitSel = picked;
        }
        frameDirty_ = true;
    }

    // 범례.
    {
        const float ly = mapAreaY + mapAreaH + gap;
        float lx = mapAreaX;
        for (int ti = 0; ti < 4; ++ti) {
            drawTargetGlyph(lx + 10.0f, ly + legendH * 0.5f, ti, colText, false);
            dl->AddText(ImVec2(lx + 26.0f, ly + (legendH - fs) * 0.5f),
                        ui::KitColor(muted), kTargetTypes[ti]);
            lx += jk::text::ScaleUiPxF(105.0f);
        }
        drawUnitGlyph(lx + 10.0f, ly + legendH * 0.5f, colText, false);
        dl->AddText(ImVec2(lx + 26.0f, ly + (legendH - fs) * 0.5f),
                    ui::KitColor(muted), "Unit");
    }

    // ---- 모달 ----
    const float popW = std::min(w - margin * 2.0f,
                                jk::text::ScaleUiPxF(560.0f));
    ImGui::SetNextWindowSize(ImVec2(popW, 0.0f));
    auto beginModal = [&]() -> bool {
        if (modalRequested) {
            ImGui::OpenPopup("##occm");
            modalRequested = false;
        }
        const ImGuiWindowFlags flags = ImGuiWindowFlags_NoResize |
                                       ImGuiWindowFlags_NoSavedSettings |
                                       ImGuiWindowFlags_NoTitleBar |
                                       ImGuiWindowFlags_AlwaysAutoResize;
        return ImGui::BeginPopupModal("##occm", nullptr, flags);
    };
    const float btnH = jk::text::ScaleUiPxF(40.0f);
    auto modalButtons = [&](const char* okLabel, int okKind,
                            const std::function<void()>& onOk) {
        const float bw = jk::text::ScaleUiPxF(120.0f);
        if (ButtonColors(okLabel, bw, btnH, okKind)) onOk();
        ImGui::SameLine();
        if (ButtonColors("취소", bw, btnH, 0)) modal = MNone;
        if (modal != MNone) {
            // onOk가 모달을 닫았으면 아래에서 CloseCurrentPopup 처리.
        }
    };
    auto formRow = [&](const char* label, const std::function<void()>& widget) {
        ImGui::PushID(label);
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(label);
        ImGui::SameLine(jk::text::ScaleUiPxF(120.0f));
        ImGui::SetNextItemWidth(popW - jk::text::ScaleUiPxF(170.0f));
        widget();
        ImGui::PopID();
    };

    if (modal != MNone && beginModal()) {
        if (modal == MTargetForm) {
            ImGui::TextUnformatted(formModify ? "목표 수정" : "목표 추가");
            ImGui::Separator();
            formRow("명칭", [&]() {
                ImGui::InputText("##tname", tName, sizeof(tName));
            });
            formRow("유형", [&]() {
                if (ImGui::BeginCombo("##ttype", kTargetTypes[tType])) {
                    for (int i = 0; i < 4; ++i)
                        if (ImGui::Selectable(kTargetTypes[i], tType == i))
                            tType = i;
                    ImGui::EndCombo();
                }
            });
            formRow("X (0..2000)", [&]() {
                ImGui::InputText("##tx", tX, sizeof(tX));
            });
            formRow("Y (0..2000)", [&]() {
                ImGui::InputText("##ty", tY, sizeof(tY));
            });
            ImGui::Spacing();
            modalButtons("저장", 1, [&]() { CommitTargetForm(); });
            if (modal != MTargetForm) ImGui::CloseCurrentPopup();
        } else if (modal == MUnitForm) {
            ImGui::TextUnformatted(formModify ? "유닛 수정" : "유닛 추가");
            ImGui::Separator();
            formRow("명칭", [&]() {
                ImGui::InputText("##uname", uName, sizeof(uName));
            });
            formRow("유형", [&]() {
                if (ImGui::BeginCombo("##utype", kUnitTypes[uType])) {
                    for (int i = 0; i < 3; ++i)
                        if (ImGui::Selectable(kUnitTypes[i], uType == i))
                            uType = i;
                    ImGui::EndCombo();
                }
            });
            formRow("상태", [&]() {
                if (ImGui::BeginCombo("##ustatus", kUnitStatus[uStatus])) {
                    for (int i = 0; i < 3; ++i)
                        if (ImGui::Selectable(kUnitStatus[i], uStatus == i))
                            uStatus = i;
                    ImGui::EndCombo();
                }
            });
            formRow("탄약", [&]() {
                ImGui::InputText("##uammo", uAmmo, sizeof(uAmmo));
            });
            formRow("X (0..2000)", [&]() {
                ImGui::InputText("##ux", uX, sizeof(uX));
            });
            formRow("Y (0..2000)", [&]() {
                ImGui::InputText("##uy", uY, sizeof(uY));
            });
            ImGui::Spacing();
            modalButtons("저장", 1, [&]() { CommitUnitForm(); });
            if (modal != MUnitForm) ImGui::CloseCurrentPopup();
        } else if (modal == MFire) {
            ImGui::TextUnformatted("사격 명령");
            ImGui::Separator();
            const float listH = jk::text::ScaleUiPxF(160.0f);
            const float lw = jk::text::ScaleUiPxF(520.0f);
            ImDrawList* pdl = ImGui::GetWindowDrawList();
            const ImVec2 lp = ImGui::GetCursorScreenPos();
            pdl->AddRectFilled(lp, ImVec2(lp.x + lw, lp.y + listH),
                               ui::KitColor(cardFill), jk::text::ScaleUiPxF(6.0f));
            pdl->AddRect(lp, ImVec2(lp.x + lw, lp.y + listH),
                         ui::KitColor(cardBorder), jk::text::ScaleUiPxF(6.0f));
            for (size_t i = 0; i < fireMan.orders.size(); ++i) {
                const OccFireOrder& o = fireMan.orders[i];
                ImGui::PushID(static_cast<int>(i));
                const float rh = jk::text::ScaleUiPxF(32.0f);
                const ImVec2 p = ImGui::GetCursorScreenPos();
                if (ImGui::Selectable("##orow", static_cast<int>(i) == fireSel,
                                      0, ImVec2(lw, rh))) {
                    fireSel = static_cast<int>(i);
                }
                char line[192];
                const char* ft = kFireTypes[std::clamp(o.fireType, 0, 1)];
                std::snprintf(line, sizeof(line), "%s  ->  %s  ·  %s  ·  %d분",
                              o.unitName.c_str(), o.targetName.c_str(), ft,
                              o.time);
                pdl->AddText(ImVec2(p.x + jk::text::ScaleUiPxF(8.0f),
                                    p.y + (rh - fs) * 0.5f),
                             static_cast<int>(i) == fireSel
                                 ? ui::KitColor(t.selectionText)
                                 : colText,
                             line);
                ImGui::PopID();
            }
            ImGui::SetCursorScreenPos(ImVec2(lp.x, lp.y + listH + gap));
            if (fireMan.orders.empty()) {
                ui::SecondaryText("등록된 사격 명령이 없습니다.");
            }
            formRow("유닛", [&]() {
                const char* cur =
                    unitMan.units[static_cast<size_t>(std::clamp(
                        fireUnit, 0, static_cast<int>(unitMan.units.size()) - 1))].name.c_str();
                if (ImGui::BeginCombo("##fun", cur)) {
                    for (int i = 0; i < static_cast<int>(unitMan.units.size()); ++i)
                        if (ImGui::Selectable(unitMan.units[static_cast<size_t>(i)].name.c_str(),
                                              fireUnit == i))
                            fireUnit = i;
                    ImGui::EndCombo();
                }
            });
            formRow("목표", [&]() {
                const char* cur =
                    dataMan.targets[static_cast<size_t>(std::clamp(
                        fireTarget, 0, static_cast<int>(dataMan.targets.size()) - 1))].name.c_str();
                if (ImGui::BeginCombo("##ftg", cur)) {
                    for (int i = 0; i < static_cast<int>(dataMan.targets.size()); ++i)
                        if (ImGui::Selectable(dataMan.targets[static_cast<size_t>(i)].name.c_str(),
                                              fireTarget == i))
                            fireTarget = i;
                    ImGui::EndCombo();
                }
            });
            formRow("사격 유형", [&]() {
                if (ImGui::BeginCombo("##fty", kFireTypes[fireType])) {
                    for (int i = 0; i < 2; ++i)
                        if (ImGui::Selectable(kFireTypes[i], fireType == i))
                            fireType = i;
                    ImGui::EndCombo();
                }
            });
            formRow("시간 (분)", [&]() {
                ImGui::InputText("##ftime", fireTime, sizeof(fireTime));
            });
            ImGui::Spacing();
            const float bw = jk::text::ScaleUiPxF(120.0f);
            if (ButtonColors("추가", bw, btnH, 1)) AddFireOrder();
            ImGui::SameLine();
            if (ButtonColors("삭제", bw, btnH, 2)) DeleteFireOrder();
            ImGui::SameLine();
            if (ButtonColors("닫기", bw, btnH, 0)) modal = MNone;
            if (modal != MFire) ImGui::CloseCurrentPopup();
        } else if (modal == MAbout) {
            ImGui::TextUnformatted("OCC · 2CAOCC C2");
            ImGui::Separator();
            ImGui::TextUnformatted(
                "목표 · 유닛 · 사격 명령 통합 관리\n"
                "30초 주기 상태 점검 유지\n"
                "원본 WINDBASE/2CAOCC 포트");
            ImGui::Spacing();
            if (ButtonColors("닫기", jk::text::ScaleUiPxF(120.0f), btnH, 1))
                modal = MNone;
            if (modal != MAbout) ImGui::CloseCurrentPopup();
        } else if (modal == MMessage) {
            ImGui::TextUnformatted(msgTitle_.c_str());
            ImGui::Separator();
            ImGui::TextUnformatted(msgBody_.c_str());
            ImGui::Spacing();
            if (ButtonColors("확인", jk::text::ScaleUiPxF(120.0f), btnH, 1))
                modal = MNone;
            if (modal != MMessage) ImGui::CloseCurrentPopup();
        } else if (modal == MConfirmTarget) {
            ImGui::TextUnformatted("목표 삭제");
            ImGui::Separator();
            ImGui::TextUnformatted("선택한 목표를 삭제할까요?");
            ImGui::Spacing();
            modalButtons("삭제", 2, [&]() {
                if (targetSel >= 0 &&
                    targetSel < static_cast<int>(dataMan.targets.size())) {
                    dataMan.DeleteRecord(static_cast<size_t>(targetSel));
                    dataMan.Save();
                    targetSel = -1;
                }
                modal = MNone;
                SetStatus("목표를 삭제했습니다", ui::BannerKind::Ok);
            });
            if (modal != MConfirmTarget) ImGui::CloseCurrentPopup();
        } else if (modal == MConfirmUnit) {
            ImGui::TextUnformatted("유닛 삭제");
            ImGui::Separator();
            ImGui::TextUnformatted("선택한 유닛을 삭제할까요?");
            ImGui::Spacing();
            modalButtons("삭제", 2, [&]() {
                if (unitSel >= 0 &&
                    unitSel < static_cast<int>(unitMan.units.size())) {
                    unitMan.DeleteUnit(static_cast<size_t>(unitSel));
                    unitMan.Save();
                    unitSel = -1;
                }
                modal = MNone;
                SetStatus("유닛을 삭제했습니다", ui::BannerKind::Ok);
            });
            if (modal != MConfirmUnit) ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    } else if (modal != MNone) {
        modal = MNone;
    }

    // 상태 배너(헤더 아래 좌측 상단 오버레이).
    if (!status_.empty()) {
        SDL_Color sbg = t.bannerInfoBg;
        switch (statusKind_) {
            case ui::BannerKind::Ok: sbg = t.bannerOkBg; break;
            case ui::BannerKind::Warn: sbg = t.bannerWarnBg; break;
            case ui::BannerKind::Err: sbg = t.bannerErrBg; break;
            default: break;
        }
        const float bh = jk::text::ScaleUiPxF(28.0f);
        const float bw = std::min(leftW,
                                  ImGui::CalcTextSize(status_.c_str()).x +
                                      jk::text::ScaleUiPxF(24.0f));
        const ImVec2 p(leftX, h - margin - bh);
        dl->AddRectFilled(p, ImVec2(p.x + bw, p.y + bh), ui::KitColor(sbg),
                          jk::text::ScaleUiPxF(6.0f));
        dl->AddText(font, fs * 0.9f,
                    ImVec2(p.x + jk::text::ScaleUiPxF(10.0f),
                           p.y + (bh - fs * 0.9f) * 0.5f),
                    ui::KitColor(t.bannerText), status_.c_str(), nullptr,
                    bw - jk::text::ScaleUiPxF(20.0f));
    }

    ImGui::PopStyleColor(1);
    ImGui::PopStyleVar(1);
    ImGui::End();
    ImGui::PopStyleVar(2);
}

ClientOccApp::ClientOccApp() : impl_(std::make_unique<Impl>()) {}
ClientOccApp::~ClientOccApp() = default;

void ClientOccApp::OnInit() {
    impl_->app = this;
    impl_->dataMan.Load();
    impl_->unitMan.Load();
    impl_->fireMan.Load();
    auto main = std::make_unique<JKWindow>("OCC");
    main->SetWindowRect(JKRect{ 0, 0, jk::text::ScaleUiPx(1280),
                                   jk::text::ScaleUiPx(680) });
    main->SetAttrFlags(WA_CHROMELESS);
    SetMainWindow(std::move(main));
    SetTimerInterval(1000);

    ImGui::CreateContext();
    jk::theme::ApplyImGuiTheme();
    ImGui::GetIO().IniFilename = nullptr;
    (void)jk::text::AddImGuiKoreanFont(ImGui::GetIO().Fonts);
}

void ClientOccApp::OnClose() {
    if (impl_) {
        impl_->dataMan.Save();
        impl_->unitMan.Save();
        impl_->fireMan.Save();
    }
    if (impl_->imguiReady_) {
        ImGui_ImplJKWindow_Shutdown();
        ImGui::DestroyContext();
        impl_->imguiReady_ = false;
    }
}

void ClientOccApp::OnThemeChanged() {
    jk::theme::ApplyImGuiTheme();
    impl_->frameDirty_ = true;
}

void ClientOccApp::OnDisplayScaleChanged() { impl_->frameDirty_ = true; }

bool ClientOccApp::PreProcessMessage(const JKEvent& ev) {
    if (ev.type == JKEventType::Timer) {
        ++impl_->timerCounter;
        if (impl_->timerCounter % 30 == 0) {
            impl_->SetStatus("주기 점검: 목표 계획 정보를 확인하세요. (T+" +
                                 std::to_string(impl_->timerCounter) + "s)",
                             ui::BannerKind::Warn);
        }
        impl_->frameDirty_ = true;
    }
    ImGui_ImplJKWindow_ProcessJKEvent(ev);
    impl_->frameDirty_ = true;
    return true;
}

bool ClientOccApp::IsFrameDirty() const { return impl_->frameDirty_; }

void ClientOccApp::OnFrameCommitted() { impl_->frameDirty_ = false; }

void ClientOccApp::RenderOverlay(SDL_Renderer* renderer, int w, int h) {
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
