// File hub client (specs/2026-09-18-file-hub). ClientNotesApp pattern:
// request/response polling, no event subscription (files_audit rows come in
// on manual refresh — receipts are the single audit source). The browser and
// preview run on this app's own window connection, which the server's
// files gate treats as the user source (no approval — the user's own files).
#include <apps/ClientFilesApp.h>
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

// ts(epoch 초) → "mm-dd hh:mm" (notes 선례).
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

std::string FmtSize(long long bytes) {
    char buf[32];
    if (bytes >= 1024 * 1024) {
        std::snprintf(buf, sizeof(buf), "%.1f MB",
                      static_cast<double>(bytes) / (1024.0 * 1024.0));
    } else if (bytes >= 1024) {
        std::snprintf(buf, sizeof(buf), "%.1f KB",
                      static_cast<double>(bytes) / 1024.0);
    } else {
        std::snprintf(buf, sizeof(buf), "%lld B", bytes);
    }
    return buf;
}
} // namespace

ClientFilesApp::~ClientFilesApp() = default;

void ClientFilesApp::OnInit() {
    auto main = std::make_unique<SetRoot>("Files");
    main->SetWindowRect(JKRect{ 0, 0, jk::text::ScaleUiPx(860),
                                   jk::text::ScaleUiPx(560) });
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
    // 10-foot/터치: 더블탭 간격은 마우스보다 길다 — ListRow의 열기(더블클릭)
    // 인식 창을 0.60s로 넓힌다(ImGui 기본 0.30s — 폰 더블탭이 놓치기 쉽다).
    io.MouseDoubleClickTime = 0.60f;
    // 초기 경로: C 드라이브 루트(스펙 §2.3 — 절대 경로 필수).
    // [2026-11-25 감사] 초기 경로가 Windows "C:\" 하드코딩이라 폰에서는 빈 목록
    // 이었다 → 플랫폼별 기본 루트(Android=/sdcard, 그 외=C:\).
#if defined(__ANDROID__)
    const char* kRoot = "/sdcard";
#else
    const char* kRoot = "C:\\";
#endif
    std::snprintf(pathBuf_, sizeof(pathBuf_), "%s", kRoot);
    SendQuery("files_list",
              std::string("{\"path\":\"") + EscapeJson(kRoot) + "\"}",
              Query::List);
    SendQuery("files_audit", "{}", Query::Audit);
}

void ClientFilesApp::OnClose() {
    if (imguiReady_) {
        ImGui_ImplJKWindow_Shutdown();
        ImGui::DestroyContext();
        imguiReady_ = false;
    }
}

void ClientFilesApp::OnThemeChanged() {
    if (imguiReady_) jk::theme::ApplyImGuiTheme();   // docs/52 hot-swap
}

bool ClientFilesApp::PreProcessMessage(const JKEvent& ev) {
    ImGui_ImplJKWindow_ProcessJKEvent(ev);
    // #89 T2 — Timer 무조건 더티 관용구(agentmgr 선례) 삭제: 타이머 틱은
    // 활동이 아니다(T1 게이트 재계약)이고 파일 허브는 정적 UI다. 남는 렌더
    // 원 = 입력·테마(게이트 활동)+에이전트 응답 수령(OnIdle 폴백 — 목록
    // 변경 틱만 더티).
    return true;
}

void ClientFilesApp::OnFrameCommitted() { frameDirty_ = false; }

void ClientFilesApp::SendQuery(const char* tool, const std::string& args,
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

void ClientFilesApp::PollReplies() {
    jk::client::JKClientSurface* surface = Surface();
    if (!surface) return;
    jk::client::AgentReply reply;
    while (surface->PollAgentReply(reply)) {
        Query kind = Query::List;
        bool found = false;
        for (auto it = pending_.begin(); it != pending_.end(); ++it) {
            if (it->first == reply.queryId) {
                kind = it->second.kind;
                pending_.erase(it);
                found = true;
                break;
            }
        }
        if (found) {
            ApplyReply(kind, reply.json);
            frameDirty_ = true;   // #89 T2 — 수령한 응답 = 이번 틱 내용 변화
        }
    }
}

std::string ClientFilesApp::JoinPath(const std::string& name) const {
    std::string p = pathBuf_;
    // 구분자 정규화: 끝이 구분자가 아니면 붙인다(서버는 두 형식 다 수용).
    if (!p.empty() && p.back() != '\\' && p.back() != '/') p += '\\';
    return p + name;
}

void ClientFilesApp::ApplyReply(Query kind, const std::string& json) {
    jk::agent::AgentJson r(json);
    if (kind == Query::List) {
        entries_.clear();
        selectedRow_ = -1;   // 새 목록 = 이전 행 선택 무효(ListRow 계약)
        listCapped_ = false;
        if (!r.ok()) {
            // bad_path/not_found — status줄로 표면화(목록은 유지).
            status_ = "[!] " + json;
            return;
        }
        int cnt = 0;
        if (r.GetArraySize("entries", cnt)) {
            for (int i = 0; i < cnt; ++i) {
                FileEntryUi e;
                int szInt = 0, mtInt = 0;
                r.GetArrStr("entries", i, "name", e.name);
                std::string kindStr;
                r.GetArrStr("entries", i, "kind", kindStr);
                e.dir = (kindStr == "dir");
                r.GetArrInt("entries", i, "size", szInt);
                r.GetArrInt("entries", i, "mtime", mtInt);
                e.size = szInt;
                e.mtime = mtInt;
                entries_.push_back(e);
            }
        }
        int cappedInt = 0;
        if (r.GetInt("capped", cappedInt)) listCapped_ = (cappedInt == 1);
        return;
    }
    if (kind == Query::Read) {
        prevText_.clear();
        prevBinary_ = false;
        prevTrunc_ = false;
        prevSize_ = 0;
        if (!r.ok()) {
            // 실패 시 이전 미리보기를 통째로 비운다(opus 리뷰 NIT-8 —
            // prevName_만 남으면 헤더가 옛 이름 + "0 B"을 보여준다).
            prevName_.clear();
            status_ = "[!] " + json;
            return;
        }
        // 응답 계약: binary/truncated/size는 int 직렬화 — GetInt로 읽는다.
        int binInt = 0, truncInt = 0, sizeInt = 0;
        r.GetStr("text", prevText_);
        r.GetInt("binary", binInt);
        r.GetInt("truncated", truncInt);
        r.GetInt("size", sizeInt);
        prevBinary_ = (binInt == 1);
        prevTrunc_ = (truncInt == 1);
        prevSize_ = sizeInt;
        return;
    }
    // Query::Audit — files_audit 봉투 {ok,rows:[...]}.
    audit_.clear();
    if (!r.ok()) { status_ = "[!] " + json; return; }
    int cnt = 0;
    if (r.GetArraySize("rows", cnt)) {
        for (int i = 0; i < cnt; ++i) {
            FileAuditRowUi row;
            int tsInt = 0, okInt = 0;
            r.GetArrStr("rows", i, "tool", row.tool);
            r.GetArrStr("rows", i, "path", row.path);
            r.GetArrInt("rows", i, "ts", tsInt);
            r.GetArrInt("rows", i, "ok", okInt);
            row.ts = tsInt;
            row.ok = (okInt == 1);
            audit_.push_back(row);
        }
    }
}

void ClientFilesApp::OnIdle() {
    // #89 T2 — 응답 폴백의 렌더 분리: 수령이 렌더 프레임에만 일어나면
    // 정적 화면(무렌더)에서 답신을 영원히 못 받는다 — 매 이터레이션 폴백,
    // 수령분의 목록·상태가 UI 내용을 바꿀 때만 더티.
    PollReplies();
}

void ClientFilesApp::RenderOverlay(SDL_Renderer* renderer, int w, int h) {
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

void ClientFilesApp::BuildUi(int w, int h) {
    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(ImVec2((float)w, (float)h));
    // Begin-false여도 End()는 반드시 호출(imgui.h 계약 — docs/53 §9 잔여).
    const bool open = ImGui::Begin("files", nullptr,
                                   ImGuiWindowFlags_NoDecoration |
                                       ImGuiWindowFlags_NoMove);
    ImGui::End();
    if (!open) return;

    // 서버 크롬이 상단 밴드를 먹는다(레슨 8) — 패널은 밴드+여백 6부터
    // (T3 fix r1: 고정 30 → 밴드 산식 진실원; s=1.0 등호 30). 감사 패널은
    // 하단 24px 상태줄 위(140px) — 브라우저/미리보기 영역은 그 사이.
    const float top = static_cast<float>(jk::text::AppContentTopOffset());
    // [2026-12-19 docs/130 §7] 고정 픽셀 폭·높이 = 화면 배율 연동(미설정 1.0).
    const float bottomPanel = jk::text::ScaleUiPxF(130.0f);
    const float statusH = jk::text::ScaleUiPxF(24.0f);
    const float bodyH = (float)h - top - bottomPanel - statusH;
    const int leftW = jk::text::ScaleUiPx(360);

    ImGui::SetNextWindowPos(ImVec2(0, top));
    ImGui::SetNextWindowSize(ImVec2((float)w, bodyH));
    ImGui::Begin("##filesbody", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove);
    BuildBrowser(leftW);
    ImGui::SameLine();
    BuildPreview();
    ImGui::End();

    BuildAuditPanel(w, h);

    // 하단 상태줄.
    if (!status_.empty()) {
        ImGui::SetNextWindowPos(ImVec2(0, (float)h - statusH));
        ImGui::SetNextWindowSize(ImVec2((float)w, statusH));
        if (ImGui::Begin("##filestatus", nullptr,
                         ImGuiWindowFlags_NoDecoration |
                             ImGuiWindowFlags_NoMove)) {
            ImGui::TextUnformatted(status_.c_str());
        }
        ImGui::End();
    }
}

void ClientFilesApp::BuildBrowser(int leftW) {
    ImGui::BeginGroup();

    // 경로 이동은 한 곳으로 모은다 — 버튼/Enter/행 열기/빈 상태 버튼이 같은
    // 선택 초기화(selectedRow_ = -1)와 재조회를 공유한다.
    auto listPath = [this](const std::string& path) {
        std::snprintf(pathBuf_, sizeof(pathBuf_), "%s", path.c_str());
        selectedRow_ = -1;
        SendQuery("files_list",
                  "{\"path\":\"" + EscapeJson(path) + "\"}", Query::List);
    };
    auto parentOf = [](std::string p) {
        // 뒤에서 첫 구분자 제거 — "C:\" 루트면 유지.
        while (!p.empty() && (p.back() == '\\' || p.back() == '/')) {
            p.pop_back();   // 끝 구분자 1회 제거
            break;
        }
        const size_t slash = p.find_last_of("\\/");
        if (slash == std::string::npos || slash < 2) {
            char root[8];
            std::snprintf(root, sizeof(root), "%c:\\", p.empty() ? 'C' : p[0]);
            return std::string(root);
        }
        return p.substr(0, slash) + "\\";
    };
    auto goUp = [&]() { listPath(parentOf(std::string(pathBuf_))); };
    auto openEntry = [&](const FileEntryUi& e) {
        const std::string child = JoinPath(e.name);
        if (e.dir) {
            listPath(child);
        } else {
            SendQuery("files_read",
                      "{\"path\":\"" + EscapeJson(child) + "\"}",
                      Query::Read);
            prevName_ = e.name;
        }
    };

    const bool goEnter = ImGui::InputText("##path", pathBuf_,
                                          sizeof(pathBuf_)) &&
                          ImGui::IsItemFocused() &&
                          ImGui::IsKeyPressed(ImGuiKey_Enter);
    ImGui::SameLine();
    const bool upClicked = ImGui::Button(koreanFont_ ? "상위" : "up");
    ImGui::SameLine();
    const bool goClicked = ImGui::Button(koreanFont_ ? "이동" : "go");
    if (goEnter || goClicked) listPath(std::string(pathBuf_));
    if (upClicked) goUp();

    if (ImGui::BeginChild("filelist",
                          ImVec2((float)leftW, -ImGui::GetFrameHeightWithSpacing() * 2),
                          ImGuiChildFlags_Borders)) {
        if (selectedRow_ >= static_cast<int>(entries_.size())) selectedRow_ = -1;
        for (size_t i = 0; i < entries_.size(); ++i) {
            const FileEntryUi& e = entries_[i];
            ImGui::PushID(static_cast<int>(i));
            // 행 클릭 = 선택, 더블클릭 = 열기(docs/120 §5 ListRow 계약).
            const std::string sub =
                e.dir ? (koreanFont_ ? "폴더" : "folder")
                      : FmtSize(e.size) + (koreanFont_ ? " · 파일" : " · file");
            const bool clicked = jk::ui::ListRow(
                e.name.c_str(), sub.c_str(),
                static_cast<int>(i) == selectedRow_);
            if (clicked) selectedRow_ = static_cast<int>(i);
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip("%s%s", e.dir ? "dir" : "file",
                                  e.dir ? "" : (std::string(" ") +
                                                FmtSize(e.size)).c_str());
            }
            if (ImGui::IsItemHovered() &&
                ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
                openEntry(e);
            ImGui::PopID();
        }
        if (entries_.empty()) {
            // 빈 상태 = 이유와 행동을 말한다 — 부품이 버튼 클릭을 돌려준다.
            const bool goUpClicked = jk::ui::EmptyState(
                koreanFont_ ? "폴더가 비어 있습니다"
                            : "This folder is empty",
                koreanFont_ ? "다른 폴더를 선택하거나 경로를 입력하세요"
                            : "Pick another folder or type a path",
                koreanFont_ ? "상위로" : "up");
            if (goUpClicked) goUp();
        }
        if (listCapped_ && !entries_.empty()) {
            jk::ui::SecondaryText(koreanFont_
                ? "…512행 상한 (상위 디렉터리로 탐색)"
                : "…512-row cap");
        }
    }
    ImGui::EndChild();
    ImGui::SameLine();
    if (ImGui::Button(koreanFont_ ? "새로고침" : "refresh")) {
        listPath(std::string(pathBuf_));
    }
    ImGui::EndGroup();
}

void ClientFilesApp::BuildPreview() {
    // 헤더: 이름 + size(+이진/잘림 배지). 이진/잘림은 응답 계약(0/1 문자열).
    std::string header;
    if (prevName_.empty()) {
        header = koreanFont_ ? "(파일 미리보기 없음)" : "(no preview)";
    } else {
        header = prevName_;
        if (prevBinary_) {
            header += koreanFont_ ? " · 이진 파일" : " · binary";
        } else {
            header += " · " + FmtSize(prevSize_);
            if (prevTrunc_) {
                header += koreanFont_ ? " (잘림)" : " (truncated)";
            }
        }
    }
    ImGui::BeginGroup();
    ImGui::TextUnformatted(header.c_str());
    if (ImGui::BeginChild("preview", ImVec2(0, -ImGui::GetFrameHeightWithSpacing() * 2),
                          ImGuiChildFlags_Borders)) {
        if (!prevName_.empty() && !prevBinary_) {
            ImGui::TextWrapped("%s", prevText_.c_str());
        } else if (!prevName_.empty()) {
            jk::ui::SecondaryText(koreanFont_
                ? "(이진 파일 — 미리보기 없음)"
                : "(binary — no preview)");
        }
    }
    ImGui::EndChild();
    ImGui::EndGroup();
}

void ClientFilesApp::BuildAuditPanel(int w, int h) {
    // 하단 패널: 에이전트 파일 접근 최근 행(files_audit) — 수동 새로고침
    // (스펙 §2.3 — 폴링 없음; receipts가 단일 감사원).
    const float auditH = jk::text::ScaleUiPxF(154.0f);
    const float statusH = jk::text::ScaleUiPxF(24.0f);
    ImGui::SetNextWindowPos(ImVec2(0, (float)h - auditH - statusH));
    ImGui::SetNextWindowSize(ImVec2((float)w, auditH));
    ImGui::Begin("##fileaudit", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove);
    ImGui::TextUnformatted(koreanFont_ ? "에이전트 파일 접근 (최근)" :
                                         "agent file access (recent)");
    ImGui::SameLine();
    if (ImGui::SmallButton(koreanFont_ ? "새로고침" : "refresh")) {
        SendQuery("files_audit", "{}", Query::Audit);
    }
    if (ImGui::BeginChild("auditlist",
                          ImVec2(0, 0), ImGuiChildFlags_None)) {
        for (size_t i = 0; i < audit_.size(); ++i) {
            const FileAuditRowUi& row = audit_[i];
            ImGui::PushID(static_cast<int>(i));   // opus 리뷰 NIT-8 — ts*31 해시는
                                                  // int 오버플로(UB) + 동초 충돌
            const std::string line =
                FmtStamp(row.ts) + "  " +
                (row.tool == "files_list"
                     ? "list"
                     : row.tool == "files_read" ? "read" : "audit") +
                "  " + row.path + (row.ok ? "" : koreanFont_ ? "  [거부]" : "  [denied]");
            ImGui::TextUnformatted(line.c_str());
            ImGui::PopID();
        }
        if (audit_.empty()) {
            jk::ui::SecondaryText(koreanFont_
                ? "(에이전트 접근 기록 없음)"
                : "(no agent access yet)");
        }
    }
    ImGui::EndChild();
    ImGui::End();
}

} // namespace jk