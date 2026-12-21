// Notes hub client (specs/2026-09-18-notes-hub). ClientAgentMgrApp pattern:
// request/response polling, no event subscription (agent notes reach the
// user through the notification center — the server broadcasts agent.notify).
// Two tabs: 코멘트 (margin comments, newest-first, optional window link) and
// 백로그 (대기/진행/완료 board).
#include <apps/ClientNotesApp.h>
#include <text/JKImGuiFont.h>  // ImGui 한글 폰트 정본
#include <json/JKJson.h>  // JSON 이스케이프 정본(docs/106 §2-5)
#include <ui/JKUIKit.h>   // 보조 텍스트 등 공용 부품(docs/120)

#include <agent/JKAgentJson.h>
#include <imgui_impl_jkwindow.h>
#include <port/JKCrtShim.h>
#include "theme/JKThemeImGui.h"
#include <JKTextAtlas.h>
#include <JKWindow.h>
#include <SDL.h>

#include <algorithm>
#include <cstdio>
#include <ctime>

namespace jk {
namespace {
// Root window paints the dark clear color (palette/notify/agentmgr idiom).
class SetRoot : public JKWindow {
public:
    explicit SetRoot(const std::string& title) : JKWindow(title) {}
    void OnPaintClient(JKDC& dc) override {
        const JKRect client = GetClientRect();
        const auto& t = jk::theme::current();
        dc.SetColor(t.appClearBg.r, t.appClearBg.g, t.appClearBg.b, 255);
        dc.FillRect(client);
    }
};

std::string EscapeJson(const std::string& in) {
    // [docs/106 §2-5 통합] 구현 = json/JKJson.cpp (EscapeStrict)
    return jk::json::EscapeStrict(in);
}

// ts(epoch 초) → "mm-dd hh:mm". notes_read 응답은 초 단위(서버 절단).
std::string FmtStamp(long long ts) {
    if (ts <= 0) return "";
    const std::time_t t = static_cast<std::time_t>(ts);
    std::tm lt{};
    if (jk::crt::LocaltimeS(&lt, &t) != 0) return "";
    char buf[24];
    std::snprintf(buf, sizeof(buf), "%02d-%02d %02d:%02d",
                  lt.tm_mon + 1, lt.tm_mday, lt.tm_hour, lt.tm_min);
    return buf;
}
} // namespace

ClientNotesApp::~ClientNotesApp() = default;

void ClientNotesApp::OnInit() {
    auto main = std::make_unique<SetRoot>("Notes");
    main->SetWindowRect(JKRect{ 0, 0, jk::text::ScaleUiPx(760),
                                   jk::text::ScaleUiPx(520) });
    main->SetAttrFlags(WA_CHROMELESS);
    SetMainWindow(std::move(main));

    SetTimerInterval(16);   // 틱 = 배송 채널(#89 T1/T2 — 활동·더티 아님)

    ImGui::CreateContext();
    jk::theme::ApplyImGuiTheme();
    ImGui::GetIO().IniFilename = nullptr;
    ImGuiIO& io = ImGui::GetIO();
    // 한국어 폰트 리졸러 계약(docs/63 §4.1) 승계 — 빈 해석은 커스텀 폰트
    // 스킵(내장 기본 글리프; 하드코딩 malgun은 리눅스 AddFont assert 사망).
    koreanFont_ = jk::text::AddImGuiKoreanFont(io.Fonts);
    SendQuery("notes_read", "{}", Query::Read);
    SendQuery("list_windows", "{}", Query::Windows);
}

void ClientNotesApp::OnClose() {
    if (imguiReady_) {
        ImGui_ImplJKWindow_Shutdown();
        ImGui::DestroyContext();
        imguiReady_ = false;
    }
}

void ClientNotesApp::OnThemeChanged() {
    if (imguiReady_) jk::theme::ApplyImGuiTheme();   // docs/52 hot-swap
}

bool ClientNotesApp::PreProcessMessage(const JKEvent& ev) {
    ImGui_ImplJKWindow_ProcessJKEvent(ev);
    // #89 T2 — Timer 무조건 더티 관용구 삭제: 타이머 틱은 활동이 아니다
    // (T1 게이트 재계약)이고 노트 허브는 정적 UI다. 남는 렌더 원 = 입력·
    // 테마(게이트 활동)+에이전트 응답 수령(OnIdle 폴백 — 상태/목록 변경
    // 틱만 더티). 텍스트 커서 블링크의 무입력 정지는 수용(스펙 결정 ③).
    return true;
}

void ClientNotesApp::OnFrameCommitted() { frameDirty_ = false; }

void ClientNotesApp::SendQuery(const char* tool, const std::string& args,
                               Query kind) {
    jk::client::JKClientSurface* surface = Surface();
    if (!surface || !surface->IsConnected()) {
        status_ = koreanFont_ ? "[!] 서버에 연결되어 있지 않습니다"
                              : "[!] not connected";
        return;
    }
    const std::string json =
        "{\"tool\":\"" + std::string(tool) + "\",\"args\":" + args + "}";
    const uint32_t id = nextQueryId_++;
    if (!surface->SendAgentQuery(id, json)) {
        status_ = "[!] send failed";
        return;
    }
    pending_.emplace_back(id, PendingQuery{ kind });
}

void ClientNotesApp::ConfirmDelete(long long id) {
    jk::client::JKClientSurface* surface = Surface();
    if (!surface || !surface->IsConnected()) {
        status_ = koreanFont_ ? "[!] 서버에 연결되어 있지 않습니다"
                              : "[!] not connected";
        return;
    }
    const uint32_t qid = nextQueryId_++;
    if (!surface->SendSystemDialogAsync(
            qid, koreanFont_ ? "삭제 확인" : "Confirm delete",
            koreanFont_ ? "이 항목을 삭제할까요? 되돌릴 수 없습니다."
                        : "Delete this item? This cannot be undone.",
            koreanFont_ ? "[\"삭제\",\"취소\"]" : "[\"Delete\",\"Cancel\"]")) {
        status_ = "[!] send failed";
        return;
    }
    pending_.emplace_back(qid, PendingQuery{ Query::Dialog, id });
}

void ClientNotesApp::PollReplies() {
    jk::client::JKClientSurface* surface = Surface();
    if (!surface) return;
    jk::client::AgentReply reply;
    while (surface->PollAgentReply(reply)) {
        Query kind = Query::Read;
        long long targetId = 0;
        bool found = false;
        for (auto it = pending_.begin(); it != pending_.end(); ++it) {
            if (it->first == reply.queryId) {
                kind = it->second.kind;
                targetId = it->second.targetId;
                pending_.erase(it);
                found = true;
                break;
            }
        }
        if (found) {
            ApplyReply(kind, reply.json, targetId);
            frameDirty_ = true;   // #89 T2 — 수령한 응답 = 이번 틱 내용 변화
        }
    }
}

void ClientNotesApp::ApplyReply(Query kind, const std::string& json,
                                long long targetId) {
    jk::agent::AgentJson r(json);
    if (kind == Query::Dialog) {
        if (!r.ok() || targetId == 0) {
            status_ = "[!] " + json;   // dialog_busy/closed/denied
            return;
        }
        int choice = -1;
        r.GetInt("choice", choice);
        if (choice == 0) {
            const std::string args =
                "{\"op\":\"del\",\"id\":" + std::to_string(targetId) + "}";
            SendQuery("notes_write", args, Query::Write);
        } else {
            status_ = koreanFont_ ? "삭제를 취소했습니다" : "delete cancelled";
        }
        return;
    }
    if (kind == Query::Write) {
        if (r.ok()) {
            status_ = koreanFont_ ? "완료" : "done";
            SendQuery("notes_read", "{}", Query::Read);   // 자기 쓰기 반영
        } else {
            status_ = "[!] " + json;   // bad_op/bad_text/bad_state/...
        }
        return;
    }
    if (kind == Query::Windows) {
        windows_.clear();
        if (!r.ok()) { status_ = "[!] " + json; return; }
        int cnt = 0;
        if (r.GetArraySize("windows", cnt)) {
            for (int i = 0; i < cnt; ++i) {
                int idInt = 0;
                std::string title;
                r.GetArrInt("windows", i, "id", idInt);
                r.GetArrStr("windows", i, "title", title);
                windows_.emplace_back(static_cast<uint32_t>(idInt), title);
            }
        }
        if (winSel_ > static_cast<int>(windows_.size())) winSel_ = 0;
        return;
    }
    // Query::Read — notes_read 봉투 {ok,notes:[...],backlog:[...]}.
    notes_.clear();
    items_.clear();
    if (!r.ok()) { status_ = "[!] " + json; return; }
    int cnt = 0;
    if (r.GetArraySize("notes", cnt)) {
        for (int i = 0; i < cnt; ++i) {
            NoteRowUi row;
            int idInt = 0, winInt = 0, tsInt = 0;
            r.GetArrInt("notes", i, "id", idInt);
            r.GetArrStr("notes", i, "text", row.text);
            r.GetArrInt("notes", i, "win", winInt);
            r.GetArrInt("notes", i, "ts", tsInt);
            r.GetArrStr("notes", i, "src", row.src);
            row.id = idInt;
            row.win = winInt;
            row.ts = tsInt;
            notes_.push_back(row);
        }
    }
    if (r.GetArraySize("backlog", cnt)) {
        for (int i = 0; i < cnt; ++i) {
            NoteItemUi row;
            int idInt = 0, stInt = 0, tsInt = 0;
            r.GetArrInt("backlog", i, "id", idInt);
            r.GetArrStr("backlog", i, "title", row.title);
            r.GetArrInt("backlog", i, "state", stInt);
            r.GetArrInt("backlog", i, "ts", tsInt);
            r.GetArrStr("backlog", i, "src", row.src);
            row.id = idInt;
            row.state = stInt;
            row.ts = tsInt;
            items_.push_back(row);
        }
    }
}

void ClientNotesApp::OnIdle() {
    // #89 T2 — 응답 폴백의 렌더 분리(응답 도착 시 더티 — 수령 즉시 렌더).
    PollReplies();
    // [2026-11-24 감사] 창 피커 목록이 시작 시 1회만 조회돼 새 창이 안 보였다 —
    // 5초마다 list_windows 재조회(응답 수령 시 목록 갱신). 가벼운 단발 질의.
    const uint64_t now = static_cast<uint64_t>(SDL_GetTicks());
    if (now - lastWinPollMs_ >= 5000) {
        lastWinPollMs_ = now;
        SendQuery("list_windows", "{}", Query::Windows);
    }
}

void ClientNotesApp::RenderOverlay(SDL_Renderer* renderer, int w, int h) {
    if (!imguiReady_) {
        if (!ImGui_ImplJKWindow_Init(renderer)) return;
        imguiReady_ = true;
    }

    ImGui_ImplJKWindow_NewFrame(1.0f / 60.0f, w, h);
    ImGui::NewFrame();
    BuildUi(w, h);
    ImGui::Render();
    ImGui_ImplJKWindow_RenderDrawData(ImGui::GetDrawData(), renderer);
}

void ClientNotesApp::BuildUi(int w, int h) {
    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(ImVec2((float)w, (float)h));
    // Begin-false여도 End()는 반드시 호출(imgui.h 계약 — docs/53 §9 잔여).
    const bool open = ImGui::Begin("notes", nullptr,
                                   ImGuiWindowFlags_NoDecoration |
                                       ImGuiWindowFlags_NoMove);
    ImGui::End();
    if (!open) return;

    // 서버 크롬이 상단 밴드를 먹는다(레슨 8) — 탭바는 밴드+여백 6부터
    // (T3 fix r1: 고정 topY 30 → 밴드 산식 진실원; s=1.0 등호 30).
    const float topY = static_cast<float>(jk::text::AppContentTopOffset());
    ImGui::SetNextWindowPos(ImVec2(0, topY));
    ImGui::SetNextWindowSize(ImVec2((float)w, (float)h - topY));
    // Begin-false여도 End()는 반드시 호출(imgui.h 계약 — docs/53 §9 잔여).
    ImGui::Begin("##notetabs", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove);
    if (ImGui::BeginTabBar("notetabs")) {
        if (ImGui::BeginTabItem(koreanFont_ ? "코멘트" : "Comments")) {
            tab_ = 0;
            BuildCommentsTab();
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem(koreanFont_ ? "백로그" : "Backlog")) {
            tab_ = 1;
            BuildBacklogTab();
            ImGui::EndTabItem();
        }
        ImGui::EndTabBar();
    }
    ImGui::End();

    // 하단 상태줄.
    if (!status_.empty()) {
        const float statusH = jk::text::ScaleUiPxF(24.0f);
        ImGui::SetNextWindowPos(ImVec2(0, (float)h - statusH));
        ImGui::SetNextWindowSize(ImVec2((float)w, statusH));
        if (ImGui::Begin("##notestatus", nullptr,
                         ImGuiWindowFlags_NoDecoration |
                             ImGuiWindowFlags_NoMove)) {
            ImGui::TextUnformatted(status_.c_str());
        }
        ImGui::End();
    }
}

void ClientNotesApp::BuildCommentsTab() {
    // 목록(최신순 — 파일 순서의 역순 표시) + 행별 삭제.
    if (ImGui::BeginChild("notelist", ImVec2(0, -ImGui::GetFrameHeightWithSpacing() * 2),
                          ImGuiChildFlags_Borders)) {
        for (size_t i = notes_.size(); i > 0; --i) {
            const NoteRowUi& r = notes_[i - 1];
            ImGui::PushID(static_cast<int>(r.id));
            const std::string srcBadge =
                r.src == "agent" ? (koreanFont_ ? "[에이전트]" : "[agent]")
                                 : (koreanFont_ ? "[사용자]" : "[user]");
            std::string link;
            if (r.win > 0) {
                for (const auto& wd : windows_) {
                    if (wd.first == static_cast<uint32_t>(r.win)) {
                        link = " @" + wd.second;
                        break;
                    }
                }
                if (link.empty()) {
                    // 창 소멸 — 링크는 남긴다(스펙 §2.3: 역참조는 읽기 시점).
                    link = koreanFont_ ? " @닫힌창#" : " @closed#";
                    link += std::to_string(r.win);
                }
            }
            const std::string header = srcBadge + link + " · " +
                                       FmtStamp(r.ts);
            // 리터럴 파랑은 금지(docs/120 §3) — 감사 행 머리도 본문 토큰.
            ImGui::TextUnformatted(header.c_str());
            ImGui::TextWrapped("%s", r.text.c_str());
            ImGui::SameLine();
            const float right = ImGui::GetWindowWidth() - 30.0f;
            if (ImGui::GetCursorPosX() < right) ImGui::SetCursorPosX(right);
            // [2026-12-21 docs/131 R1] 삭제 확인 = 서버 소유 시스템 대화상자.
            if (ImGui::SmallButton(koreanFont_ ? "삭제" : "del"))
                ConfirmDelete(r.id);
            ImGui::Separator();
            ImGui::PopID();
        }
        if (notes_.empty()) {
            jk::ui::SecondaryText(koreanFont_
                ? "(비어 있음 — 아래에 코멘트를 남겨보세요)"
                : "(empty — add a comment below)");
        }
    }
    ImGui::EndChild();

    // 하단: 창 피커 + 입력 + 추가. Enter로 확정.
    // [2026-12-21 사용자 "최대화하면 화면 날아감" 수형] ImGui 기본 항목 폭은
    // 창 폭의 65% — 넓은 창에서 콤보가 한 줄을 먹고 입력/버튼이 화면 밖으로
    // 밀려났다. 콤보는 고정 폭, 입력은 남은 폭 계산으로 버튼이 항상 보이게.
    const char* preview = winSel_ == 0
        ? (koreanFont_ ? "범용" : "general")
        : (winSel_ <= static_cast<int>(windows_.size())
               ? windows_[winSel_ - 1].second.c_str() : "??");
    ImGui::SetNextItemWidth(jk::text::ScaleUiPxF(150.0f));
    if (ImGui::BeginCombo("##winpicker", preview)) {
        if (ImGui::Selectable(koreanFont_ ? "범용" : "general",
                              winSel_ == 0)) {
            winSel_ = 0;
        }
        for (size_t i = 0; i < windows_.size(); ++i) {
            const bool sel = winSel_ == static_cast<int>(i) + 1;
            if (ImGui::Selectable(windows_[i].second.c_str(), sel)) {
                winSel_ = static_cast<int>(i) + 1;
            }
        }
        ImGui::EndCombo();
    }
    ImGui::SameLine();
    const char* addLabel = koreanFont_ ? "추가" : "add";
    const char* refreshLabel = koreanFont_ ? "새로고침" : "refresh";
    const float spacing = ImGui::GetStyle().ItemSpacing.x;
    const float padX = ImGui::GetStyle().FramePadding.x * 2.0f;
    const float buttonW =
        ImGui::CalcTextSize(addLabel).x + padX +
        ImGui::CalcTextSize(refreshLabel).x + padX + spacing * 2.0f;
    const float inputW = std::max(
        ImGui::CalcTextSize("MMMMMMMM").x,
        ImGui::GetContentRegionAvail().x - buttonW);
    ImGui::SetNextItemWidth(inputW);
    const bool commentEnter = ImGui::InputText("##comment", commentBuf_,
                                               sizeof(commentBuf_)) &&
                               ImGui::IsItemFocused() &&
                               ImGui::IsKeyPressed(ImGuiKey_Enter);
    ImGui::SameLine();
    const bool addClicked = ImGui::Button(addLabel);
    if ((commentEnter || addClicked) && commentBuf_[0] != '\0') {
        const std::string text = commentBuf_;
        const int win = winSel_ > 0 && winSel_ <= static_cast<int>(windows_.size())
            ? static_cast<int>(windows_[winSel_ - 1].first) : 0;
        const std::string args =
            "{\"op\":\"add_note\",\"text\":\"" + EscapeJson(text) +
            "\",\"win\":" + std::to_string(win) + "}";
        SendQuery("notes_write", args, Query::Write);
        commentBuf_[0] = '\0';
        winSel_ = 0;
    }
    // 수동 새로고침(백로그 탭과 패리티 — 에이전트 노트는 폴링 없음).
    ImGui::SameLine();
    if (ImGui::Button(refreshLabel)) {
        SendQuery("notes_read", "{}", Query::Read);
    }
}

void ClientNotesApp::BuildBacklogTab() {
    // 3열 보드(대기0/진행1/완료2) — 카드 + 좌우 이동 + 삭제.
    const char* cols[3] = {
        koreanFont_ ? "대기" : "todo",
        koreanFont_ ? "진행" : "doing",
        koreanFont_ ? "완료" : "done" };
    const float colW = ImGui::GetWindowContentRegionMax().x / 3.0f;
    for (int c = 0; c < 3; ++c) {
        if (c) ImGui::SameLine();
        ImGui::BeginGroup();
        ImGui::TextUnformatted(cols[c]);
        ImGui::BeginChild(std::string("bcol" + std::to_string(c)).c_str(),
                          ImVec2(colW - 8, -ImGui::GetFrameHeightWithSpacing() * 2),
                          ImGuiChildFlags_Borders);
        for (const NoteItemUi& it : items_) {
            if (it.state != c) continue;
            ImGui::PushID(static_cast<int>(it.id));
            const std::string srcBadge =
                it.src == "agent" ? (koreanFont_ ? "[에이전트]" : "[agent]")
                                  : (koreanFont_ ? "[사용자]" : "[user]");
            ImGui::TextWrapped("%s", it.title.c_str());
            jk::ui::SecondaryText(srcBadge.c_str());
            if (c > 0) {
                if (ImGui::SmallButton("<")) {
                    const std::string args =
                        "{\"op\":\"move_item\",\"id\":" +
                        std::to_string(it.id) +
                        ",\"state\":" + std::to_string(c - 1) + "}";
                    SendQuery("notes_write", args, Query::Write);
                }
                ImGui::SameLine();
            }
            if (c < 2) {
                if (ImGui::SmallButton(">")) {
                    const std::string args =
                        "{\"op\":\"move_item\",\"id\":" +
                        std::to_string(it.id) +
                        ",\"state\":" + std::to_string(c + 1) + "}";
                    SendQuery("notes_write", args, Query::Write);
                }
                ImGui::SameLine();
            }
            if (ImGui::SmallButton(koreanFont_ ? "삭제" : "del"))
                ConfirmDelete(it.id);
            ImGui::PopID();
            ImGui::Separator();
        }
        ImGui::EndChild();
        ImGui::EndGroup();
    }
    // 하단 추가 입력 — 대기(0)로 들어간다. [2026-12-21] 넓은 창에서도 입력과
    // 버튼이 함께 보이도록 남은 폭을 계산해 배분한다(코멘트 탭 수형과 동일).
    const char* addLabel = koreanFont_ ? "추가" : "add";
    const char* refreshLabel = koreanFont_ ? "새로고침" : "refresh";
    const float spacing = ImGui::GetStyle().ItemSpacing.x;
    const float padX = ImGui::GetStyle().FramePadding.x * 2.0f;
    const float buttonW =
        ImGui::CalcTextSize(addLabel).x + padX +
        ImGui::CalcTextSize(refreshLabel).x + padX + spacing * 2.0f;
    const float inputW = std::max(
        ImGui::CalcTextSize("MMMMMMMM").x,
        ImGui::GetContentRegionAvail().x - buttonW);
    ImGui::SetNextItemWidth(inputW);
    const bool backlogEnter = ImGui::InputText("##backlog", backlogBuf_,
                                               sizeof(backlogBuf_)) &&
                               ImGui::IsItemFocused() &&
                               ImGui::IsKeyPressed(ImGuiKey_Enter);
    ImGui::SameLine();
    const bool addClicked = ImGui::Button(addLabel);
    if ((backlogEnter || addClicked) && backlogBuf_[0] != '\0') {
        const std::string args =
            "{\"op\":\"add_item\",\"text\":\"" +
            EscapeJson(std::string(backlogBuf_)) + "\"}";
        SendQuery("notes_write", args, Query::Write);
        backlogBuf_[0] = '\0';
    }
    // 수동 새로고침(스펙 §3 — 폴링 없음).
    ImGui::SameLine();
    if (ImGui::Button(refreshLabel)) {
        SendQuery("notes_read", "{}", Query::Read);
    }
}

} // namespace jk