// Agent manager client (specs/2026-09-16-agent-manager). ClientNotifyApp
// template (docs/33): 16ms timer frame gate, dark root, malgun font, theme
// re-apply hook. No event subscription — request/response only (palette
// idiom: PollAgentReply drains the window connection's reply queue).
#include <apps/ClientAgentMgrApp.h>
#include <text/JKImGuiFont.h>  // ImGui 한글 폰트 정본
#include <json/JKJson.h>  // JSON 이스케이프 정본(docs/106 §2-5)

#include <agent/JKAgentJson.h>
#include <ui/JKUIKit.h>
#include <imgui_impl_jkwindow.h>
#include "theme/JKThemeImGui.h"
#include <JKTextAtlas.h>
#include <JKWindow.h>
#include <SDL.h>

#include <cstdio>

namespace jk {
namespace {
// Root window paints the dark clear color (palette/notify idiom).
class MgrRoot : public JKWindow {
public:
    explicit MgrRoot(const std::string& title) : JKWindow(title) {}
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
} // namespace

ClientAgentMgrApp::~ClientAgentMgrApp() = default;

void ClientAgentMgrApp::OnInit() {
    auto main = std::make_unique<MgrRoot>("Agent Manager");
    main->SetWindowRect(JKRect{ 0, 0, jk::text::ScaleUiPx(560),
                                   jk::text::ScaleUiPx(640) });
    main->SetAttrFlags(WA_CHROMELESS);
    SetMainWindow(std::move(main));

    SetTimerInterval(16);   // 틱 = 배송 채널(#89 T1/T2 — 활동·더티 아님)

    ImGui::CreateContext();
    jk::theme::ApplyImGuiTheme();
    ImGui::GetIO().IniFilename = nullptr;
    ImGuiIO& io = ImGui::GetIO();
    // 한국어 폰트도 리졸러 계약(docs/63 §4.1) 승계 — 빈 해석은 커스텀 폰트
    // 스킵(내장 기본 글리프 열화; 하드코딩 malgun은 리눅스에서 AddFont 시점
    // assert 사망이 실측됐다).
    koreanFont_ = jk::text::AddImGuiKoreanFont(io.Fonts);
    Refresh(0);   // 첫 탭 데이터
}

void ClientAgentMgrApp::OnClose() {
    if (imguiReady_) {
        ImGui_ImplJKWindow_Shutdown();
        ImGui::DestroyContext();
        imguiReady_ = false;
    }
}

void ClientAgentMgrApp::OnThemeChanged() {
    if (imguiReady_) jk::theme::ApplyImGuiTheme();   // docs/52 hot-swap
}

bool ClientAgentMgrApp::PreProcessMessage(const JKEvent& ev) {
    ImGui_ImplJKWindow_ProcessJKEvent(ev);
    // #89 T2 — Timer 무조건 더티 관용구 삭제: 타이머 틱은 활동이 아니다
    // (T1 게이트 재계약)이고 에이전트 관리자는 정적 UI다. 남는 렌더 원 =
    // 입력·테마(게이트 활동)·응답 수령(OnIdle 폴백 — 수령 틱만 더티).
    return true;
}

void ClientAgentMgrApp::OnFrameCommitted() { frameDirty_ = false; }

void ClientAgentMgrApp::SendQuery(const char* tool, const std::string& args,
                                  Query kind, const std::string& arg) {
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
    pending_.emplace_back(id, PendingQuery{ kind, arg });
}

void ClientAgentMgrApp::ConfirmAction(const std::string& title,
                                      const std::string& message,
                                      const std::string& okLabel, Query kind,
                                      const std::string& arg) {
    // [2026-12-25] 앱 내부 확인 모달 — 별도 서버 창 없이 앱 표면 안에 표시.
    if (confirmOpen_) return;
    confirmTitle_ = title;
    confirmMessage_ = message;
    confirmOk_ = okLabel;
    confirmKind_ = kind;
    confirmArg_ = arg;
    confirmOpen_ = true;
    frameDirty_ = true;
}

void ClientAgentMgrApp::Refresh(int tab) {
    switch (tab) {
        case 0: SendQuery("agent_permissions", "{}", Query::Perms); break;
        case 1: SendQuery("trigger_list", "{}", Query::Triggers); break;
        case 2: SendQuery("trust_list", "{}", Query::Trust); break;
        case 3:
            SendQuery("installed_list", "{}", Query::InstalledApps);
            SendQuery("list_windows", "{}", Query::RunningWindows);
            SendQuery("read_receipts", "{\"limit\":50}", Query::Receipts);
            break;
        default: break;
    }
}

void ClientAgentMgrApp::MergeRunning() {
    // 완화 매칭 (스펙 델타): 타이틀에 앱 이름이 포함되면 실행 중으로 표기.
    for (MgrInstalledRow& row : installed_) {
        row.running = false;
        for (const auto& w : windows_) {
            if (!w.second.empty() &&
                w.second.find(row.name) != std::string::npos) {
                row.running = true;
                break;
            }
        }
    }
}

void ClientAgentMgrApp::PollReplies() {
    jk::client::JKClientSurface* surface = Surface();
    if (!surface) return;
    jk::client::AgentReply reply;
    while (surface->PollAgentReply(reply)) {
        Query kind = Query::Perms;
        std::string arg;
        bool found = false;
        for (auto it = pending_.begin(); it != pending_.end(); ++it) {
            if (it->first == reply.queryId) {
                kind = it->second.kind;
                arg = it->second.arg;
                pending_.erase(it);
                found = true;
                break;
            }
        }
        if (found) {
            ApplyReply(kind, reply.json, arg);
            frameDirty_ = true;   // #89 T2 — 수령한 응답 = 이번 틱 내용 변화
        }
    }
}

void ClientAgentMgrApp::ApplyReply(Query kind, const std::string& json,
                                   const std::string& arg) {
    jk::agent::AgentJson r(json);
    switch (kind) {
        case Query::Perms: {
            perms_.clear();
            if (!r.ok()) { status_ = "[!] " + json; break; }
            int cnt = 0;
            if (r.GetArraySize("perms", cnt)) {
                for (int i = 0; i < cnt; ++i) {
                    MgrPermRow row;
                    r.GetArrStr("perms", i, "tool", row.tool);
                    r.GetArrStr("perms", i, "gate", row.gate);
                    r.GetArrStr("perms", i, "file", row.file);
                    r.GetArrStr("perms", i, "effective", row.effective);
                    r.GetArrStr("perms", i, "default", row.deflt);
                    perms_.push_back(row);
                }
            }
            break;
        }
        case Query::Triggers: {
            // topics 배열은 2레벨 리더의 관심사 밖 — name/enabled만 (파서 계약).
            triggers_.clear();
            if (!r.ok()) { status_ = "[!] " + json; break; }
            int cnt = 0;
            if (r.GetArraySize("triggers", cnt)) {
                for (int i = 0; i < cnt; ++i) {
                    MgrTriggerRow row;
                    r.GetArrStr("triggers", i, "name", row.name);
                    r.GetArrInt("triggers", i, "enabled", row.enabled);
                    triggers_.push_back(row);
                }
            }
            break;
        }
        case Query::Trust: {
            trust_.clear();
            if (!r.ok()) {
                // trust_store_unreadable은 상태줄이 아니라 탭에 에러 박스
                status_ = "";
                trust_.clear();
                trustStoreError_ = json;
                break;
            }
            trustStoreError_.clear();
            int cnt = 0;
            if (r.GetArraySize("records", cnt)) {
                for (int i = 0; i < cnt; ++i) {
                    MgrTrustRow row;
                    r.GetArrStr("records", i, "name", row.name);
                    r.GetArrStr("records", i, "source", row.source);
                    r.GetArrStr("records", i, "fingerprint", row.shortFp);
                    r.GetArrStr("records", i, "fp", row.fp);
                    trust_.push_back(row);
                }
            }
            break;
        }
        case Query::InstalledApps: {
            installed_.clear();
            if (!r.ok()) { status_ = "[!] " + json; break; }
            int cnt = 0;
            if (r.GetArraySize("installed", cnt)) {
                for (int i = 0; i < cnt; ++i) {
                    MgrInstalledRow row;
                    r.GetArrStr("installed", i, "name", row.name);
                    r.GetArrStr("installed", i, "kind", row.kind);
                    installed_.push_back(row);
                }
            }
            MergeRunning();
            break;
        }
        case Query::RunningWindows: {
            windows_.clear();
            if (!r.ok()) { status_ = "[!] " + json; break; }
            int cnt = 0;
            if (r.GetArraySize("windows", cnt)) {
                for (int i = 0; i < cnt; ++i) {
                    int idInt = 0;   // GetArrInt는 int — uint32로 안전 승격
                    std::string title;
                    r.GetArrInt("windows", i, "id", idInt);
                    r.GetArrStr("windows", i, "title", title);
                    windows_.emplace_back(static_cast<uint32_t>(idInt),
                                          title);
                }
            }
            MergeRunning();
            break;
        }
        case Query::Receipts: {
            receipts_.clear();
            if (!r.ok()) { status_ = "[!] " + json; break; }
            int cnt = 0;
            if (r.GetArraySize("rows", cnt)) {
                for (int i = 0; i < cnt; ++i) {
                    MgrReceiptRow row;
                    row.ts = 0;
                    int ts32 = 0;
                    if (r.GetArrInt("rows", i, "ts", ts32)) {
                        row.ts = ts32;   // 표시용 초 단위 절단 허용
                    }
                    r.GetArrStr("rows", i, "tool", row.tool);
                    std::string okRaw;
                    row.ok = r.GetArrStr("rows", i, "ok", okRaw) &&
                             okRaw == "1";
                    receipts_.push_back(row);
                }
            }
            break;
        }
        case Query::Toggle:
            if (r.ok()) Refresh(1);
            else status_ = "[!] " + json;
            break;
        case Query::PermissionSet:
        case Query::TrustRevoke:
            pendingPerm_.clear();
            if (r.ok()) {
                status_ = json.find("restart_needed") != std::string::npos
                    ? (koreanFont_ ? "완료 — jktriggers 재시작 후 적용"
                                   : "done (jktriggers restart needed)")
                    : (koreanFont_ ? "완료" : "done");
                Refresh(tab_);
            } else {
                status_ = "[!] " + json;
            }
            break;
    }
}

void ClientAgentMgrApp::OnIdle() {
    // #89 T2 — 응답 폴백의 렌더 분리(응답 도착 시 더티 — 수령 즉시 렌더).
    PollReplies();
}

void ClientAgentMgrApp::RenderOverlay(SDL_Renderer* renderer, int w, int h) {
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

void ClientAgentMgrApp::BuildUi(int w, int h) {
    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(ImVec2((float)w, (float)h));
    // Begin-false여도 End()는 반드시 호출(imgui.h 계약 — docs/53 §9 잔여).
    const bool open = ImGui::Begin("agentmgr", nullptr,
                                   ImGuiWindowFlags_NoDecoration |
                                       ImGuiWindowFlags_NoMove);
    ImGui::End();
    if (!open) return;

    // 서버 크롬이 상단 밴드를 먹는다(레슨 8) — 탭바는 밴드+여백 6부터
    // (T3 fix r1: 고정 topY 30 → 밴드 산식 진실원; s=1.0 등호 30).
    const float topY = static_cast<float>(jk::text::AppContentTopOffset());
    ImGui::SetNextWindowPos(ImVec2(0, topY));
    ImGui::SetNextWindowSize(ImVec2((float)w, (float)h - topY));
    if (ImGui::Begin("##mgrtabs", nullptr,
                     ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove)) {
        const int prev = tab_;
        if (ImGui::BeginTabBar("mgrtabs")) {
            if (ImGui::BeginTabItem(koreanFont_ ? "권한" : "Perms")) {
                tab_ = 0;
                BuildPermissionsTab();
                ImGui::EndTabItem();
            }
            if (ImGui::BeginTabItem(koreanFont_ ? "트리거" : "Triggers")) {
                tab_ = 1;
                BuildTriggersTab();
                ImGui::EndTabItem();
            }
            if (ImGui::BeginTabItem(koreanFont_ ? "신뢰" : "Trust")) {
                tab_ = 2;
                BuildTrustTab();
                ImGui::EndTabItem();
            }
            if (ImGui::BeginTabItem(koreanFont_ ? "설치/로그" : "Apps")) {
                tab_ = 3;
                BuildInstalledTab();
                ImGui::EndTabItem();
            }
            ImGui::EndTabBar();
        }
        if (tab_ != prev) {   // 탭 진입 시 데이터 리프레시
            status_.clear();
            Refresh(tab_);
        }
        ImGui::Separator();
        if (!status_.empty()) ImGui::TextWrapped("%s", status_.c_str());
        if (confirmOpen_) {
            const int r = jk::ui::ConfirmModal(
                "확인", confirmOpen_, confirmTitle_.c_str(),
                confirmMessage_.c_str(), confirmOk_.c_str(),
                koreanFont_ ? "취소" : "Cancel", true);
            if (r == 1) {
                if (confirmKind_ == Query::PermissionSet) {
                    const size_t sep = confirmArg_.find('|');
                    if (sep != std::string::npos) {
                        const std::string tool = confirmArg_.substr(0, sep);
                        const std::string dec = confirmArg_.substr(sep + 1);
                        pendingPerm_ = tool + " -> " + dec + " " +
                                       (koreanFont_ ? "(승인 대기)"
                                                    : "(await)");
                        SendQuery("permission_set",
                                  std::string("{\"tool\":\"") +
                                      EscapeJson(tool) +
                                      "\",\"decision\":\"" + dec + "\"}",
                                  Query::PermissionSet, tool);
                    }
                } else if (confirmKind_ == Query::TrustRevoke) {
                    SendQuery("trust_revoke",
                              std::string("{\"fingerprint\":\"") +
                                  EscapeJson(confirmArg_) + "\"}",
                              Query::TrustRevoke);
                }
            } else if (r == 2) {
                status_ = koreanFont_ ? "취소했습니다" : "cancelled";
                frameDirty_ = true;
            }
            if (r == 1 || r == 2) {
                confirmArg_.clear();
            }
        }
    }
    ImGui::End();
}

void ClientAgentMgrApp::BuildPermissionsTab() {
    if (ImGui::Button(koreanFont_ ? "새로고침" : "Refresh")) Refresh(0);
    if (!pendingPerm_.empty()) {
        ImGui::SameLine();
        ImGui::TextColored(ImVec4(1.0f, 0.85f, 0.5f, 1.0f), "%s",
                           pendingPerm_.c_str());
    }
    if (ImGui::BeginTable(
            "perms", 5,
            ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg |
                ImGuiTableFlags_Resizable | ImGuiTableFlags_ScrollY,
            ImVec2(0, ImGui::GetContentRegionAvail().y))) {
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn(koreanFont_ ? "도구" : "Tool");
        ImGui::TableSetupColumn("gate");
        ImGui::TableSetupColumn(koreanFont_ ? "파일" : "File");
        ImGui::TableSetupColumn(koreanFont_ ? "기본값" : "Default");
        ImGui::TableSetupColumn(koreanFont_ ? "변경" : "Set");
        ImGui::TableHeadersRow();
        for (const MgrPermRow& row : perms_) {
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            ImGui::TextUnformatted(row.tool.c_str());
            ImGui::TableSetColumnIndex(1);
            ImGui::TextUnformatted(row.gate.c_str());
            ImGui::TableSetColumnIndex(2);
            if (row.file.empty()) ImGui::TextDisabled("-");
            else ImGui::TextUnformatted(row.file.c_str());
            ImGui::TableSetColumnIndex(3);
            ImGui::TextDisabled("%s", row.deflt.c_str());
            ImGui::TableSetColumnIndex(4);
            if (row.gate == std::string("server(fixed)")) {
                ImGui::TextDisabled(koreanFont_ ? "ask 고정" : "fixed ask");
            } else {
                static const char* kDec[3] = { "allow", "ask", "deny" };
                for (int d = 0; d < 3; ++d) {
                    if (row.effective == kDec[d]) continue;
                    ImGui::PushID((row.tool + kDec[d]).c_str());
                    if (ImGui::SmallButton(kDec[d])) {
                        // [2026-12-22 docs/131 R1] 파괴적 조작 확인 = 서버 소유
                        // 시스템 대화상자(2단 버튼 확인 대체).
                        ConfirmAction(
                            koreanFont_ ? "권한 변경 확인" : "Confirm permission",
                            koreanFont_
                                ? (row.tool + " 권한을 " + kDec[d] +
                                   "로 변경할까요?")
                                : (row.tool + " -> " + kDec[d] + " ?"),
                            koreanFont_ ? "변경" : "Change", Query::PermissionSet,
                            row.tool + "|" + kDec[d]);
                    }
                    ImGui::PopID();
                    ImGui::SameLine();
                }
                ImGui::Dummy(ImVec2(0, 0));
            }
        }
        ImGui::EndTable();
    }
}

void ClientAgentMgrApp::BuildTriggersTab() {
    if (ImGui::Button(koreanFont_ ? "새로고침" : "Refresh")) Refresh(1);
    if (triggers_.empty())
        ImGui::TextDisabled(koreanFont_ ? "(트리거 없음)" : "(no triggers)");
    if (ImGui::BeginTable("trigs", 2, ImGuiTableFlags_Borders |
                                         ImGuiTableFlags_RowBg)) {
        ImGui::TableSetupColumn(koreanFont_ ? "이름" : "Name");
        ImGui::TableSetupColumn(koreanFont_ ? "상태" : "State");
        ImGui::TableHeadersRow();
        for (const MgrTriggerRow& row : triggers_) {
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            ImGui::TextUnformatted(row.name.c_str());
            ImGui::TableSetColumnIndex(1);
            ImGui::PushID(("tg" + row.name).c_str());
            if (ImGui::SmallButton(row.enabled
                                       ? (koreanFont_ ? "끄기" : "off")
                                       : (koreanFont_ ? "켜기" : "on"))) {
                SendQuery("trigger_toggle",
                          std::string("{\"name\":\"") +
                              EscapeJson(row.name) + "\",\"on\":" +
                              (row.enabled ? "0" : "1") + "}",
                          Query::Toggle);
            }
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
}

void ClientAgentMgrApp::BuildTrustTab() {
    if (ImGui::Button(koreanFont_ ? "새로고침" : "Refresh")) Refresh(2);
    if (!trustStoreError_.empty()) {
        // state 파일 corrupt/unreadable — 앱이 죽지 않고 에러 박스 (스펙 §5)
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.5f, 0.4f, 1.0f));
        ImGui::TextWrapped("[!] %s", trustStoreError_.c_str());
        ImGui::PopStyleColor();
        return;
    }
    ImGui::TextDisabled(koreanFont_
        ? "해지는 jktriggers 재시작 후 적용된다 (로드 1회 규약)"
        : "revokes apply after jktriggers restart (load-once)");
    if (ImGui::BeginTable("trust", 4, ImGuiTableFlags_Borders |
                                          ImGuiTableFlags_RowBg |
                                          ImGuiTableFlags_ScrollY,
                          ImVec2(0, ImGui::GetContentRegionAvail().y))) {
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn(koreanFont_ ? "이름" : "Name");
        ImGui::TableSetupColumn("source");
        ImGui::TableSetupColumn(koreanFont_ ? "지문" : "Fingerprint");
        ImGui::TableSetupColumn("");
        ImGui::TableHeadersRow();
        for (const MgrTrustRow& row : trust_) {
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            ImGui::TextUnformatted(row.name.c_str());
            ImGui::TableSetColumnIndex(1);
            ImGui::TextUnformatted(row.source.c_str());
            ImGui::TableSetColumnIndex(2);
            ImGui::TextUnformatted(row.shortFp.c_str());
            ImGui::TableSetColumnIndex(3);
            ImGui::PushID(("rv" + row.shortFp).c_str());
            if (ImGui::SmallButton(koreanFont_ ? "해지" : "revoke") &&
                !row.fp.empty()) {
                // [2026-12-22 docs/131 R1] 해지 확인 = 서버 시스템 대화상자.
                ConfirmAction(
                    koreanFont_ ? "신뢰 해지 확인" : "Revoke trust",
                    (koreanFont_ ? (row.name + " 신뢰를 해지할까요?\n" +
                                    row.shortFp)
                                 : (row.name + " revoke trust?\n" +
                                    row.shortFp)),
                    koreanFont_ ? "해지" : "Revoke", Query::TrustRevoke,
                    row.fp);
            }
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
}

void ClientAgentMgrApp::BuildInstalledTab() {
    if (ImGui::Button(koreanFont_ ? "새로고침" : "Refresh")) Refresh(3);
    if (ImGui::BeginTable("inst", 3, ImGuiTableFlags_Borders |
                                         ImGuiTableFlags_RowBg)) {
        ImGui::TableSetupColumn(koreanFont_ ? "이름" : "Name");
        ImGui::TableSetupColumn("kind");
        ImGui::TableSetupColumn(koreanFont_ ? "실행 중" : "Running");
        ImGui::TableHeadersRow();
        for (const MgrInstalledRow& row : installed_) {
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            ImGui::TextUnformatted(row.name.c_str());
            ImGui::TableSetColumnIndex(1);
            ImGui::TextUnformatted(row.kind.c_str());
            ImGui::TableSetColumnIndex(2);
            if (row.running) {
                ImGui::PushStyleColor(ImGuiCol_Text,
                                      ImVec4(0.5f, 1.0f, 0.5f, 1.0f));
                ImGui::TextUnformatted(koreanFont_ ? "예" : "yes");
                ImGui::PopStyleColor();
            } else {
                ImGui::TextDisabled("-");
            }
        }
        ImGui::EndTable();
    }
    ImGui::Separator();
    ImGui::TextUnformatted(koreanFont_ ? "브로커 수행 기록 (receipts)"
                                       : "Broker receipts");
    if (receipts_.empty()) {
        ImGui::TextDisabled(koreanFont_ ? "(기록 없음)" : "(no rows)");
    }
    if (ImGui::BeginTable("rcpts", 3, ImGuiTableFlags_Borders |
                                          ImGuiTableFlags_RowBg |
                                          ImGuiTableFlags_ScrollY,
                          ImVec2(0, ImGui::GetContentRegionAvail().y))) {
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn("ts");
        ImGui::TableSetupColumn("tool");
        ImGui::TableSetupColumn("ok");
        ImGui::TableHeadersRow();
        for (const MgrReceiptRow& row : receipts_) {
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            ImGui::Text("%lld", row.ts);
            ImGui::TableSetColumnIndex(1);
            ImGui::TextUnformatted(row.tool.c_str());
            ImGui::TableSetColumnIndex(2);
            if (row.ok) ImGui::TextUnformatted("true");
            else {
                ImGui::PushStyleColor(ImGuiCol_Text,
                                      ImVec4(1.0f, 0.5f, 0.4f, 1.0f));
                ImGui::TextUnformatted("false");
                ImGui::PopStyleColor();
            }
        }
        ImGui::EndTable();
    }
}

} // namespace jk