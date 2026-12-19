// jkchat — Desktop Agent chat window (spec §6.2, chat MVP).
//
// Deliberately OUTSIDE the JKWindow/SDL system (user constraint — a plain
// Win32 process keeps the door open for STT later). It is a control-only
// client on the window-server pipe: the M1 JKAgentClient stack does the
// talking, so MCP/agentctl/this window are all faces of the same API.
//
// UI: read-only transcript + input + Send, plus an inline approval strip
// ([허용][거부]) that appears while an "ask"-gated request is pending.
// Slash commands mirror the palette's set; everything goes out with the
// non-blocking SendQuery (an ask-gated close parks server-side — the UI must
// stay alive to answer it) and the 400 ms ping round-trip flushes replies.
#include <agent/JKAgentClient.h>
#include <agent/JKAgentJson.h>
#include <agent/JKLlmEngine.h>
#include <text/JKTextConv.h>  // jk::text UTF-8↔UTF-16 공용 변환 (I4 공용화)

// Non-portable by design: Win32 GUI app (docs/31) — not a stage-1 target
// (docs/68 W8 as-built). The include here is the app's windowing plumbing.
#include <windows.h>

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

// The LLM engine lives in jkcore now (JKLlmEngine — extracted for jkbridge);
// this file keeps only the Win32 face of it: callbacks that PostMessage the
// same WM_APP_* events the worker used to post directly.
using LlmTurnResult = jk::agent::LlmTurnResult;

// ---------------------------------------------------------------------------
// UTF-8 <-> UTF-16 (source is UTF-8; the Win32 W API wants UTF-16 — and unlike
// the ImGui stack, the default GUI font renders hangul).
// I4 공용화: 수기 복각(static Utf8ToWide/WideToUtf8, CP_UTF8 + 0 flags = 원문
// WCTM과 동일 계약)을 jk::text로 소각 — 이 파일은 호출만 남긴다. 단
// Utf8ToUtf16은 MB_ERR_INVALID_CHARS fail-closed (jk::text 공용 계약) —
// 입력은 엔진 산출 UTF-8(유효 규약)이라 관측 차이 없음.
// ---------------------------------------------------------------------------

// ---------------------------------------------------------------------------
// Control ids and shared state.
// ---------------------------------------------------------------------------
static const int IDC_LOG = 103;
static const int IDC_PROMPT = 106;
static const int IDC_INPUT = 101;
static const int IDC_SEND = 102;
static const int IDC_ALLOW = 104;
static const int IDC_DENY = 105;

static const int kTimerPump = 1;
static const UINT kPumpMs = 400;

static jk::agent::JKAgentClient g_agent;
static HWND g_hMain = nullptr;
static HWND g_hLog = nullptr, g_hInput = nullptr, g_hSend = nullptr,
            g_hPrompt = nullptr, g_hAllow = nullptr, g_hDeny = nullptr;
static HFONT g_font = nullptr;
static WNDPROC g_origInputProc = nullptr;

// queryId → transcript label, so replies land next to their commands.
static std::vector<std::pair<uint32_t, std::string>> g_pendingSends;

// The approval currently on the strip (0 = none).
static uint32_t g_approvalRequest = 0;

// Token streaming (docs/31 §6): a "[LLM] " transcript line is currently open
// (first delta logged, more fragments appending raw).
static bool g_streamLineOpen = false;

// /close and /restore take a pre_undo snapshot first; the destructive tool
// fires only when the save reply lands (spec §9 undo, palette model).
static uint32_t g_undoSaveQueryId = 0;
static std::string g_afterUndoClose;    // target id waiting for the snapshot
static std::string g_afterUndoRestore;  // layout name waiting for the snapshot

static void Log(const std::wstring& line) {
    if (!g_hLog) return;
    // Append at the end and scroll to it.
    const int len = GetWindowTextLengthW(g_hLog);
    SendMessageW(g_hLog, EM_SETSEL, len, len);
    const std::wstring chunk = (len == 0) ? L"" : L"\r\n";
    SendMessageW(g_hLog, EM_REPLACESEL, FALSE,
                 reinterpret_cast<LPARAM>(chunk.c_str()));
    SendMessageW(g_hLog, EM_REPLACESEL, FALSE,
                 reinterpret_cast<LPARAM>(line.c_str()));
    SendMessageW(g_hLog, EM_SCROLLCARET, 0, 0);
}

static void Log(const std::string& utf8) { Log(jk::text::Utf8ToUtf16(utf8)); }

// Append without a leading newline — token-stream fragments keep typing into
// the same transcript line.
static void LogRaw(const std::wstring& chunk) {
    if (!g_hLog) return;
    const int len = GetWindowTextLengthW(g_hLog);
    SendMessageW(g_hLog, EM_SETSEL, len, len);
    SendMessageW(g_hLog, EM_REPLACESEL, FALSE,
                 reinterpret_cast<LPARAM>(chunk.c_str()));
    SendMessageW(g_hLog, EM_SCROLLCARET, 0, 0);
}

// 승인 스트립 큐 (docs/53 §9 잔여 — 단일 슬롯은 후발 요청이 선행 요청을
// 덮어썼고, 파킹된 선행 요청은 시간초과까지 보이지 않았다). 스트립 1개를
// 큐로 순환: 점유 중엔 대기, resolved되면 다음 요청이 스트립에 오른다.
struct ApprovalUi {
    uint32_t request;
    std::wstring text;
};
static std::vector<ApprovalUi> g_approvalQueue;

static void ShowApprovalText(const std::wstring& text) {
    SetWindowTextW(g_hPrompt, text.c_str());
    ShowWindow(g_hPrompt, SW_SHOWNORMAL);
    ShowWindow(g_hAllow, SW_SHOWNORMAL);
    ShowWindow(g_hDeny, SW_SHOWNORMAL);
    EnableWindow(g_hAllow, TRUE);
    EnableWindow(g_hDeny, TRUE);
}

// approval_request 수신 경유점: 스트립이 비었으면 즉시 표시, 아니면 대기 큐.
static void EnqueueApproval(uint32_t request, const std::wstring& text) {
    if (g_approvalRequest == 0) {
        g_approvalRequest = request;
        ShowApprovalText(text);
    } else {
        g_approvalQueue.push_back({request, text});
        Log(L"[대기] 승인 요청 #" + std::to_wstring(request) +
            L" — 현재 승인 처리 후 표시");
    }
}

static void ShowApproval(const std::string& title, uint32_t targetId,
                         uint32_t request) {
    wchar_t buf[512];
    _snwprintf_s(buf, _TRUNCATE, L"[%s #%u] 창을 닫을까요?", jk::text::Utf8ToUtf16(title).c_str(),
                 targetId);
    EnqueueApproval(request, buf);
}

// Script trust prompt (docs/37 spec): same strip, different copy. The
// fingerprint shows as "sha256:"+8 hex — enough to eyeball against
// /trust output, full value in the transcript log.
static void ShowTrustApproval(const std::string& name, const std::string& origin,
                              const std::string& fingerprint, uint32_t request) {
    const std::string fp8 =
        fingerprint.size() > 15 ? fingerprint.substr(0, 15) : fingerprint;
    wchar_t buf[512];
    _snwprintf_s(buf, _TRUNCATE,
                 L"[신뢰 요청] %s (%s) 해시 %s… 승인할까요?",
                 jk::text::Utf8ToUtf16(name).c_str(), jk::text::Utf8ToUtf16(origin).c_str(),
                 jk::text::Utf8ToUtf16(fp8).c_str());
    EnqueueApproval(request, buf);
}

static void HideApproval() {
    g_approvalRequest = 0;
    ShowWindow(g_hPrompt, SW_HIDE);
    ShowWindow(g_hAllow, SW_HIDE);
    ShowWindow(g_hDeny, SW_HIDE);
}

// 파일 허브 (스펙 2026-09-18-file-hub): files_access 전용 문구 — close_window
// 재용은 승인 대상을 기만적으로 표기한다(opus 리뷰 MAJOR-1). title = 경로.
static void ShowFilesApproval(const std::string& tool, const std::string& path,
                              uint32_t request) {
    wchar_t buf[512];
    _snwprintf_s(buf, _TRUNCATE, L"[파일 요청] %s → %s 승인할까요?",
                 jk::text::Utf8ToUtf16(tool).c_str(), jk::text::Utf8ToUtf16(path).c_str());
    EnqueueApproval(request, buf);
}

// 매니저 권한 변경 (스펙 §2.2): 동일 스트립, 다른 문구. approve 도구는
// kind 불문 공용이라 서버 변경 없이 허용/거부가 해소한다.
static void ShowPermissionApproval(const std::string& targetTool,
                                   const std::string& decision,
                                   uint32_t request) {
    wchar_t buf[512];
    _snwprintf_s(buf, _TRUNCATE, L"[권한 변경] %s → %s 승인할까요?",
                 jk::text::Utf8ToUtf16(targetTool).c_str(),
                 jk::text::Utf8ToUtf16(decision).c_str());
    EnqueueApproval(request, buf);
}

// 매니저 신뢰 해지 (스펙 §2.3): 지문은 15자 절단 표시(ShowTrustApproval 선례).
static void ShowTrustRevokeApproval(const std::string& name,
                                    const std::string& fingerprint,
                                    uint32_t request) {
    const std::string fp8 =
        fingerprint.size() > 15 ? fingerprint.substr(0, 15) : fingerprint;
    wchar_t buf[512];
    _snwprintf_s(buf, _TRUNCATE, L"[신뢰 해지] %s (%s…) 승인할까요?",
                 jk::text::Utf8ToUtf16(name).c_str(), jk::text::Utf8ToUtf16(fp8).c_str());
    EnqueueApproval(request, buf);
}

// Send one tool request (non-blocking) and remember its label so the reply
// can be attributed when the ping pump flushes it back.
static void SendTool(const std::string& tool, const std::string& args,
                     const std::string& label) {
    const uint32_t id = g_agent.SendQuery(tool, args);
    if (id == 0) {
        Log(L"[!] 서버에 연결되어 있지 않습니다");
        return;
    }
    g_pendingSends.emplace_back(id, label);
}

// --- slash commands (mirror the palette set) -------------------------------
static void Submit();  // forward: the LLM path logs before parsing

// --- LLM turn (claude headless — JKLlmEngine in jkcore) ---------------------
static const UINT WM_APP_LLM_DONE = WM_APP + 1;
// Token streaming (docs/31 §6): lparam = heap std::wstring* (UTF-16, owned
// and freed by the UI thread).
static const UINT WM_APP_LLM_DELTA = WM_APP + 2;
static std::string g_sessionId;  // claude session continuity (--resume) —
                                 // the consumer's state (JKLlmEngine contract)
static jk::agent::JKLlmEngine g_llm;

// JKLlmEngine callbacks fire on the WORKER thread — PostMessage is the
// thread hop to the UI thread, exactly what the pre-extraction LlmThread did.
static void OnLlmDelta(const std::string& utf8, void*) {
    PostMessageW(g_hMain, WM_APP_LLM_DELTA, 0,
                 reinterpret_cast<LPARAM>(new std::wstring(jk::text::Utf8ToUtf16(utf8))));
}

static void OnLlmDone(LlmTurnResult&& r, void*) {
    PostMessageW(g_hMain, WM_APP_LLM_DONE, 0,
                 reinterpret_cast<LPARAM>(new LlmTurnResult(std::move(r))));
}

static void StartLlmTurn(const std::string& prompt) {
    if (!g_llm.StartTurn(prompt, g_sessionId, OnLlmDelta, OnLlmDone, nullptr)) {
        Log(L"[!] LLM이 이미 실행 중입니다");
        return;
    }
    Log(L"… LLM 실행 중 (claude 헤드리스)");
}

static void Submit() {
    wchar_t buf[512] = {};
    GetWindowTextW(g_hInput, buf, 512);
    SetWindowTextW(g_hInput, L"");
    const std::string line = jk::text::Utf16ToUtf8(buf);
    if (line.empty()) return;
    Log(L"> " + jk::text::Utf8ToUtf16(line));

    if (line[0] != '/') {
        StartLlmTurn(line);  // natural language → claude headless
        return;
    }

    const size_t space = line.find(' ');
    const std::string cmd = line.substr(1, space == std::string::npos
                                             ? std::string::npos
                                             : space - 1);
    const std::string arg = (space == std::string::npos)
                                ? std::string()
                                : line.substr(space + 1);

    if (cmd == "help") {
        Log(L"자연어 입력 → LLM(claude 헤드리스) 위임 / 슬래시: 결정적 커맨드");
        Log(L"/list /launch <app> /close <id> /chat /notify /shot /triggers /trust");
        Log(L"/trigger <name> on|off /events /theme dark|light|classic /save <name> /restore <name>");
        Log(L"/undo /new");
    } else if (cmd == "new") {
        g_sessionId.clear();
        Log(L"새 LLM 세션");
    } else if (cmd == "list") {
        SendTool("list_windows", "{}", "list");
    } else if (cmd == "launch") {
        if (arg.empty()) { Log(L"사용법: /launch <app>"); return; }
        SendTool("launch_app", "{\"app\":\"" + arg + "\"}", "launch " + arg);
    } else if (cmd == "theme") {
        // P3 hot-swap (docs/52): /theme dark|light|classic.
        if (arg != "dark" && arg != "light" && arg != "classic") {
            Log(L"사용법: /theme dark|light|classic");
            return;
        }
        SendTool("theme_set", "{\"preset\":\"" + arg + "\"}", "theme " + arg);
    } else if (cmd == "close") {
        if (arg.empty()) { Log(L"사용법: /close <id>"); return; }
        // Parked close needs the UI alive — non-blocking by design. The
        // pre_undo snapshot precedes it (palette state machine, 1-deep).
        g_afterUndoClose = arg;
        g_undoSaveQueryId = g_agent.SendQuery("save_layout", "{\"name\":\"pre_undo\"}");
        if (g_undoSaveQueryId == 0) {
            Log(L"[!] 서버에 연결되어 있지 않습니다");
            g_afterUndoClose.clear();
            return;
        }
        g_pendingSends.push_back({g_undoSaveQueryId, "save pre_undo"});
    } else if (cmd == "save") {
        if (arg.empty()) { Log(L"사용법: /save <name>"); return; }
        SendTool("save_layout", "{\"name\":\"" + arg + "\"}", "save " + arg);
    } else if (cmd == "restore") {
        if (arg.empty()) { Log(L"사용법: /restore <name>"); return; }
        g_afterUndoRestore = arg;
        g_undoSaveQueryId = g_agent.SendQuery("save_layout", "{\"name\":\"pre_undo\"}");
        if (g_undoSaveQueryId == 0) {
            Log(L"[!] 서버에 연결되어 있지 않습니다");
            g_afterUndoRestore.clear();
            return;
        }
        g_pendingSends.push_back({g_undoSaveQueryId, "save pre_undo"});
    } else if (cmd == "undo") {
        SendTool("restore_layout", "{\"name\":\"pre_undo\"}", "undo");
    } else if (cmd == "notify") {
        // Palette parity (docs/33): open/toggle the notification center.
        SendTool("open_notify", "{}", "notify");
    } else if (cmd == "shot") {
        // Palette parity (docs/35): open the screenshot viewer.
        SendTool("launch_app", "{\"app\":\"shot\"}", "shot");
    } else if (cmd == "triggers") {
        // Palette parity (docs/34): list trigger bundles + flags.
        SendTool("trigger_list", "{}", "triggers");
    } else if (cmd == "trigger") {
        // /trigger <name> on|off — toggle one trigger bundle (docs/34).
        const size_t sp2 = arg.find(' ');
        if (sp2 == std::string::npos) {
            Log(L"사용법: /trigger <name> on|off");
        } else {
            const std::string name = arg.substr(0, sp2);
            const std::string mode = arg.substr(sp2 + 1);
            if (name.empty() || name.find('"') != std::string::npos ||
                (mode != "on" && mode != "off")) {
                Log(L"사용법: /trigger <name> on|off");
            } else {
                SendTool("trigger_toggle",
                         "{\"name\":\"" + name + "\",\"on\":" +
                             (mode == "on" ? "1" : "0") + "}",
                         "trigger " + name + " " + mode);
            }
        }
    } else if (cmd == "chat") {
        // Palette parity (docs/31): spawn another chat window (inline
        // approval surface).
        SendTool("launch_chat", "{}", "chat");
    } else if (cmd == "events") {
        // Structured event catalog (docs/32).
        SendTool("events_list", "{}", "events");
    } else if (cmd == "trust") {
        // Script trust store (docs/37, palette parity).
        SendTool("trust_list", "{}", "trust");
    } else {
        Log(L"알 수 없는 커맨드 — /help 참고");
    }
}

static void HandleEvent(const jk::agent::AgentEvent& ev) {
    if (ev.topic == "agent.approval_request") {
        jk::agent::AgentJson e(ev.json);
        std::string kind;
        int request = 0;
        e.GetInt("request", request);
        e.GetStr("kind", kind);
        if (kind == "trust_request") {
            std::string name, origin, fp;
            e.GetStr("name", name);
            e.GetStr("origin", origin);
            e.GetStr("fingerprint", fp);
            ShowTrustApproval(name, origin, fp, static_cast<uint32_t>(request));
            Log("[신뢰 요청] " + name + " (" + origin + ") — 해시 " +
                (fp.size() > 15 ? fp.substr(0, 15) : fp) + "…");
        } else if (kind == "permission_set") {
            std::string targetTool, decision;
            e.GetStr("target_tool", targetTool);
            e.GetStr("decision", decision);
            ShowPermissionApproval(targetTool, decision,
                                   static_cast<uint32_t>(request));
            Log("[권한 변경] " + targetTool + " → " + decision);
        } else if (kind == "capture_allow") {
            // 설정 허브 (스펙 2026-09-18-settings-hub §2.2): 캡처 허용 스위치
            // 키별 Ask — 승인 시 캡처 도구 2종을 함께 쓴다(서버 해소).
            std::string decision;
            e.GetStr("decision", decision);
            // opus 리뷰 MINOR-5: 승인 시 capture_window+capture_region 둘 다
            // 기록되므로 라벨도 쌍으로 정직하게.
            ShowPermissionApproval("capture_window/region", decision,
                                   static_cast<uint32_t>(request));
            Log("[캡처 허용] capture_window/region → " + decision);
        } else if (kind == "trust_revoke") {
            std::string name, fp;
            e.GetStr("name", name);
            e.GetStr("fingerprint", fp);
            ShowTrustRevokeApproval(name, fp, static_cast<uint32_t>(request));
            Log("[신뢰 해지] " + name);
        } else if (kind == "files_access") {
            // 파일 허브 (스펙 2026-09-18-file-hub §2.2): 에이전트 파일 접근
            // ask 파킹 — 승인 시 서버가 원 요청을 재실행한다(deny 재검사).
            // title = 요청 경로, tool = files_list|files_read.
            std::string tool, title;
            e.GetStr("tool", tool);
            e.GetStr("title", title);
            ShowFilesApproval(tool, title, static_cast<uint32_t>(request));
            Log("[파일 요청] " + tool + " → " + title);
        } else if (kind == "orch_run") {
            // [2026-12-19] orch_run 승인 파킹 — title = "runId — cmd1 ; cmd2".
            // 승인 시 서버가 워커 스레드로 파이프라인을 실행한다(지연 응답).
            std::string title;
            e.GetStr("title", title);
            wchar_t buf[512];
            _snwprintf_s(buf, _TRUNCATE, L"[오케스트레이션] %s 실행할까요?",
                         jk::text::Utf8ToUtf16(title).c_str());
            EnqueueApproval(static_cast<uint32_t>(request), buf);
            Log("[오케스트레이션] " + title);
        } else if (kind == "app_tool") {
            // 앱 도구 허브 (스펙 2026-09-19-app-tool-hub §5 2단): 대상 창을
            // 정직하게 표기 — close_window 재용은 기만적이다(docs/56 레슨).
            // target이 오면 "[<app> 창 #<windowId>] <tool> 실행할까요?",
            // 부재(구버전 서버)는 name 문구 유지 — 하위호환.
            // 의미 커서 (스펙 2026-09-22-semantic-cursor §8, fix round 1):
            // 파킹 name은 서버가 확정한 배너 진실원 — 커서 선언 앱의 act는
            // "<app>.<kind> at (r,c)"(승인자가 행위+칸을 본다), 무선언 앱은
            // 기존 "<app>.<tool>". 있으면 name 선호, 부재만 target 폴백.
            std::string name;
            e.GetStr("name", name);
            if (!name.empty()) {
                wchar_t buf[512];
                _snwprintf_s(buf, _TRUNCATE, L"[앱 도구] %s 실행할까요?",
                             jk::text::Utf8ToUtf16(name).c_str());
                EnqueueApproval(static_cast<uint32_t>(request), buf);
                Log("[앱 도구] " + name);
            } else {
                std::string app, tool;
                int windowId = 0;
                if (e.GetObjStr("target", "app", app) &&
                    e.GetObjStr("target", "tool", tool) &&
                    e.GetObjInt("target", "windowId", windowId) &&
                    windowId > 0) {
                    wchar_t buf[512];
                    _snwprintf_s(buf, _TRUNCATE, L"[%s 창 #%u] %s 실행할까요?",
                                 jk::text::Utf8ToUtf16(app).c_str(), windowId,
                                 jk::text::Utf8ToUtf16(tool).c_str());
                    EnqueueApproval(static_cast<uint32_t>(request), buf);
                    Log("[앱 도구] " + app + "." + tool + " → 창 #" +
                        std::to_string(windowId));
                } else {
                    wchar_t buf[512];
                    _snwprintf_s(buf, _TRUNCATE, L"[앱 도구] %s 실행할까요?",
                                 jk::text::Utf8ToUtf16(name).c_str());
                    EnqueueApproval(static_cast<uint32_t>(request), buf);
                    Log("[앱 도구] " + name);
                }
            }
        } else {
            std::string title;
            int target = 0;
            e.GetInt("target_id", target);
            e.GetStr("title", title);
            ShowApproval(title, static_cast<uint32_t>(target),
                         static_cast<uint32_t>(request));
            Log("[승인 요청] close_window → " + title + " (#" +
                std::to_string(target) + ")");
        }
    } else if (ev.topic == "agent.approval_resolved") {
        jk::agent::AgentJson e(ev.json);
        std::string decision;
        int request = 0;
        e.GetInt("request", request);
        e.GetStr("decision", decision);
        if (g_approvalRequest == static_cast<uint32_t>(request)) {
            // 프론트 해소 — 큐의 다음 요청이 스트립에 오르거나 숨김.
            // approval_timeout도 decision=timeout의 approval_resolved로 온다
            // (서버 만료 스캔), 타임아웃된 프론트도 자동 순환한다.
            if (!g_approvalQueue.empty()) {
                ApprovalUi next = g_approvalQueue.front();
                g_approvalQueue.erase(g_approvalQueue.begin());
                g_approvalRequest = next.request;
                ShowApprovalText(next.text);
            } else {
                HideApproval();
            }
        } else {
            // 다른 표면(다른 채팅창)이 해소한 대기 항목 — 큐에서 제거.
            for (auto it = g_approvalQueue.begin(); it != g_approvalQueue.end();
                 ++it) {
                if (it->request == static_cast<uint32_t>(request)) {
                    g_approvalQueue.erase(it);
                    break;
                }
            }
        }
        Log("[승인] request " + std::to_string(request) + " → " + decision);
    } else if (ev.topic == "agent.notify") {
        // M2b: trigger hosts broadcast desktop.notify here (envelope
        // {"topic","data":{title,body},"ts"}). 알림 센터 앱은 이후 §7 후속.
        jk::agent::AgentJson e(ev.json);
        std::string title, body;
        e.GetObjStr("data", "title", title);
        e.GetObjStr("data", "body", body);
        Log("[알림] " + (title.empty() ? std::string("(무제)") : title) +
            (body.empty() ? "" : " — " + body));
    } else if (ev.topic.rfind("window.", 0) == 0) {
        Log("[" + ev.topic + "] " + ev.json);
    }
}

// The pump: a ping round-trip flushes parked replies into the queue, then
// drain replies and events. Blocking ping is a few ms (M1 RunAgentEvents
// pattern) — acceptable on the UI thread.
static void Pump() {
    if (!g_agent.IsConnected()) {
        if (g_agent.Connect()) {
            g_agent.SubscribeEvents(true);
            Log(L"[연결됨] 윈도우 서버");
        }
        return;
    }
    std::string pong;
    g_agent.Query("ping", "{}", pong);
    if (!g_agent.IsConnected()) {
        Log(L"[!] 윈도우 서버 연결 끊김");
        return;
    }

    std::string json;
    for (auto it = g_pendingSends.begin(); it != g_pendingSends.end();) {
        if (g_agent.PollReply(it->first, json)) {
            Log("[" + it->second + "] " + json);
            if (it->first == g_undoSaveQueryId) {
                g_undoSaveQueryId = 0;
                if (json.find("\"ok\":true") != std::string::npos) {
                    if (!g_afterUndoClose.empty()) {
                        SendTool("close_window", "{\"id\":" + g_afterUndoClose + "}",
                                 "close " + g_afterUndoClose);
                        g_afterUndoClose.clear();
                    } else if (!g_afterUndoRestore.empty()) {
                        SendTool("restore_layout",
                                 "{\"name\":\"" + g_afterUndoRestore + "\"}",
                                 "restore " + g_afterUndoRestore);
                        g_afterUndoRestore.clear();
                    }
                } else {
                    g_afterUndoClose.clear();
                    g_afterUndoRestore.clear();
                    Log(L"[!] 스냅샷 실패 — 파괴적 커맨드 취소");
                }
            }
            it = g_pendingSends.erase(it);
        } else {
            ++it;
        }
    }

    std::vector<jk::agent::AgentEvent> events;
    g_agent.PollEvents(events);
    for (const auto& ev : events) HandleEvent(ev);
}

// --- input edit subclass: Enter submits ------------------------------------
static LRESULT CALLBACK InputProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_KEYDOWN && w == VK_RETURN) {
        Submit();
        return 0;
    }
    return CallWindowProcW(g_origInputProc, h, m, w, l);
}

static void Decision(const std::string& decision) {
    if (g_approvalRequest == 0) return;
    SendTool("approve",
             "{\"request\":" + std::to_string(g_approvalRequest) +
                 ",\"decision\":\"" + decision + "\"}",
             "approve " + decision);
    // One decision per request — the strip re-arms on approval_resolved.
    EnableWindow(g_hAllow, FALSE);
    EnableWindow(g_hDeny, FALSE);
}

static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM w, LPARAM l) {
    switch (msg) {
        case WM_CREATE: {
            if (!g_agent.Connect()) {
                // The pump timer retries until the server shows up.
                Log(L"[!] 윈도우 서버에 연결할 수 없음 — 재시도 중");
            }
            g_agent.SubscribeEvents(true);

            g_font = static_cast<HFONT>(GetStockObject(DEFAULT_GUI_FONT));

            g_hLog = CreateWindowExW(
                WS_EX_CLIENTEDGE, L"EDIT", L"",
                WS_CHILD | WS_VISIBLE | WS_VSCROLL | ES_MULTILINE |
                    ES_AUTOVSCROLL | ES_READONLY,
                0, 0, 0, 0, hwnd, reinterpret_cast<HMENU>(IDC_LOG), nullptr,
                nullptr);
            g_hPrompt = CreateWindowW(L"STATIC", L"", WS_CHILD,
                                      0, 0, 0, 0, hwnd,
                                      reinterpret_cast<HMENU>(IDC_PROMPT),
                                      nullptr, nullptr);
            g_hAllow = CreateWindowW(L"BUTTON", L"허용",
                                     WS_CHILD | BS_PUSHBUTTON, 0, 0, 0, 0,
                                     hwnd,
                                     reinterpret_cast<HMENU>(IDC_ALLOW),
                                     nullptr, nullptr);
            g_hDeny = CreateWindowW(L"BUTTON", L"거부",
                                    WS_CHILD | BS_PUSHBUTTON, 0, 0, 0, 0,
                                    hwnd,
                                    reinterpret_cast<HMENU>(IDC_DENY),
                                    nullptr, nullptr);
            g_hInput = CreateWindowExW(
                WS_EX_CLIENTEDGE, L"EDIT", L"",
                WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL, 0, 0, 0, 0, hwnd,
                reinterpret_cast<HMENU>(IDC_INPUT), nullptr, nullptr);
            g_hSend = CreateWindowW(L"BUTTON", L"보내기",
                                    WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
                                    0, 0, 0, 0, hwnd,
                                    reinterpret_cast<HMENU>(IDC_SEND),
                                    nullptr, nullptr);

            HWND ctrls[] = {g_hLog, g_hPrompt, g_hAllow, g_hDeny, g_hInput,
                            g_hSend};
            for (HWND c : ctrls) SendMessageW(c, WM_SETFONT,
                                              reinterpret_cast<WPARAM>(g_font),
                                              TRUE);
            g_origInputProc = reinterpret_cast<WNDPROC>(
                SetWindowLongPtrW(g_hInput, GWLP_WNDPROC,
                                  reinterpret_cast<LONG_PTR>(InputProc)));
            HideApproval();
            SetTimer(hwnd, kTimerPump, kPumpMs, nullptr);
            Log(L"에이전트 채팅 — /help 로 커맨드 보기");
            return 0;
        }
        case WM_SIZE: {
            const int w = LOWORD(l), h = HIWORD(l);
            const int rowH = 32;       // input row
            const int apprH = 40;      // approval strip
            const int logH = h - rowH - apprH - 16;
            MoveWindow(g_hLog, 4, 4, w - 8, logH > 0 ? logH : 40, TRUE);
            MoveWindow(g_hPrompt, 8, h - rowH - apprH - 4, w - 220, 24, TRUE);
            MoveWindow(g_hAllow, w - 200, h - rowH - apprH - 8, 96, 30, TRUE);
            MoveWindow(g_hDeny, w - 100, h - rowH - apprH - 8, 96, 30, TRUE);
            MoveWindow(g_hInput, 4, h - rowH - 4, w - 108, rowH - 8, TRUE);
            MoveWindow(g_hSend, w - 100, h - rowH - 4, 96, rowH - 8, TRUE);
            return 0;
        }
        case WM_TIMER:
            Pump();
            return 0;
        case WM_APP_LLM_DELTA: {
            // Live token (docs/31 §6): first fragment opens the "[LLM] " line,
            // the rest keep appending to it.
            std::wstring* frag = reinterpret_cast<std::wstring*>(l);
            if (!frag) return 0;
            if (!g_streamLineOpen) {
                Log(L"[LLM] ");
                g_streamLineOpen = true;
            }
            LogRaw(*frag);
            delete frag;
            return 0;
        }
        case WM_APP_LLM_DONE: {
            LlmTurnResult* r = reinterpret_cast<LlmTurnResult*>(l);
            if (g_streamLineOpen) {
                LogRaw(L"\r\n");
                g_streamLineOpen = false;
            }
            if (!r->ok || r->result.empty()) {
                Log(L"[!] LLM 응답 파싱 실패 — 엔진/모델 설정(state\\chat.json) 확인");
            } else if (r->streamed) {
                // The text already typed itself in — just close the turn out.
                Log(L"[LLM 완료]");
            } else {
                Log(jk::text::Utf8ToUtf16(r->result));
            }
            if (!r->sessionId.empty()) g_sessionId = r->sessionId;
            delete r;
            return 0;
        }
        case WM_COMMAND: {
            switch (LOWORD(w)) {
                case IDC_SEND: Submit(); return 0;
                case IDC_ALLOW:
                    Decision("allow");
                    return 0;
                case IDC_DENY:
                    Decision("deny");
                    return 0;
                default: return 0;
            }
        }
        case WM_DESTROY:
            KillTimer(hwnd, kTimerPump);
            PostQuitMessage(0);
            return 0;
        default:
            return DefWindowProcW(hwnd, msg, w, l);
    }
}

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE, LPWSTR, int nCmdShow) {
    WNDCLASSEXW wc = {};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hInst;
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
    wc.lpszClassName = L"JKAgentChat";
    RegisterClassExW(&wc);

    RECT r = {0, 0, 560, 480};
    AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE);
    HWND hwnd = CreateWindowW(wc.lpszClassName, L"Agent Chat",
                              WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT,
                              r.right - r.left, r.bottom - r.top, nullptr,
                              nullptr, hInst, nullptr);
    ShowWindow(hwnd, nCmdShow);
    g_hMain = hwnd;
    UpdateWindow(hwnd);

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return 0;
}