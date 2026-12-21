#ifndef JKWINDOWSERVER_H
#define JKWINDOWSERVER_H

#include <server/JKClientConnection.h>
#include <desktop/JKDesktopShell.h>   // ShellHost 중첩형 — 멤버 원존(리사이즈 훅)
#include <server/JKCompositor.h>
#include <server/JKSemanticCursor.h>
#include <agent/JKAgentJson.h>
#include <JKAudioCommand.h>
#include <JKTypes.h>
#include <SDL.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <ctime>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

// [P1 — docs/108 2단계] 허브 경계 모듈(AgentWindowRef·ResolveAgentWindowTarget·IWindowServerServices).
#include <server/JKServerServices.h>
#include <server/JKAppIntents.h>  // intents 필터(docs/131 R3)

namespace jk {

class JKMessageBus;
class JKAudioThread;
class HangulManager;
class JKTextAtlas;
class JKResourceCache;
class JKSDLRenderBackend;
struct LoadedImage;


namespace server {

// 서버 미디어 서비스 (스펙 2026-11-28-media-index-gallery-design §4.4, Task 7).
// 전체 정의는 server/JKMediaService.h — 여기서는 unique_ptr 멤버의 전방선언만
// (소멸자는 TU 밖 정의라 완전형 불필요).
class MediaService;

// M2 chat: what the server-side permission gate says about a tool.
// Ask = park the query until the chat window's inline approval resolves it.
enum class AgentDecision { Allow, Ask, Deny };

// close_window/focus_window 타깃 해소 (채팅 F1 — docs/80 §4 귀속 백로그 착지,
// plan 2026-10-08-chat-close-fix): 폰 브라우저 "닫아줘"가 argless
// window_not_found로 사망한 실측(2026-10-08)의 수리. 해소는 **target 선정
// 단계 전용** — AgentToolAllowed 권한 행렬(ask 파킹 포함)보다 앞서 창을
// 고를 뿐 게이트는 그대로 통과한다(우회 금지 계약).
//   hasId  = args.id 지정 → 기존 id 계약 그대로(목록에 있으면 그 id)
//   app    = args.app 지명(라우터가 Close.app/Focus.app을 이미 해소) → 창
//            제목 매칭 — 대소문자 무시 정확 일치 우선, 없으면 부분 일치
//            (notify의 "key (N)" 배지 제목 선례를 흡수한다). 첫 매치 승계.
//   둘 다 없음(채팅 얼굴 "닫아줘") → 서버가 추적하는 포커스 창
//            (focusedClientId_ — list_windows focused:true의 근거).
// 수불가(매칭 0)는 0을 돌려 호출부가 window_not_found로 정직 회신한다 —
// 거짓 성공 없음. 순수 로직(창 목록 스냅샷만 먹는다)이라 selftest가 서버
// 프로세스 없이 직접 단정한다(selftest 1n-14.. 승계).
// [P1 — docs/108 2단계] AgentWindowRef·ResolveAgentWindowTarget·창 표면 인터페이스 =
// server/JKServerServices.h로 이동(허브 경계 모듈). 포함 승계로 기존 콜사이트 무변경.

// 사용 저널 (#113 T1 — 스펙 2026-10-26-use-review-cycle-design D1·D2):
// 에이전트 도구 호출 1건당 append-only JSONL 1행 —
// <dir>/use_journal.jsonl 의 `{"ts":<ms>,"tool":"...","arg":"...","ok":bool,
// "err":"..."}`. arg는 소스 시점에 128자 상한 절단(D2 — 다중 바이트 UTF-8
// 경계 역행 포함). 절대 블로킹 없는 쓰기 실패 무시(D1 — fopen/쓰기 실패 =
// 조용한 스킵, 도구 응답 무영향 — 반환값 없음이 계약) · append마다 flush
// (크래시 안전 저널) · 읽기 경로 신설 없음(D5 — 수확 probe가 파일 직독),
// 회전 = v1 비-목표(사이즈 상한 없음 원장행). 락은 전용 소형 뮤텍스
// (함수 내부 static — events_list/read_receipts의 clientsMutex_와 분리,
// 경합 원존). HandleAgentQuery 말미 훅이 도구 20종+ 전부를 이 한 곳에서
// 흡수한다(DRY — 접점 1곳). 순수 자유 함수라 selftest 2w가 서버 프로세스
// 없이 직접 단정한다(ResolveAgentWindowTarget 선례).
void UseJournalAppend(const char* dir, long long tsMs,
                      const std::string& tool, const std::string& arg,
                      bool ok, const std::string& err);

// 창 번호 오버레이 (#118 T1 — 스펙 2026-10-27-window-overlay-design D1·D2·D5):
// 구두 창 지시의 v1 표지 — 보이는 창의 제목 표시줄 좌측에 번호 배지(1..N).
// 아래 4 부품은 스폰 불요 순수·결정 부품(brief 계약 — selftest 3a가 서버
// 프로세스 없이 직접 단정, ResolveAgentWindowTarget 선례); 렌더·타이머의
// 시행체(DrawWindowNumberBadges·HandleAgentQuery 분기)는 이 계약만 소비한다.
// 순서 원존 = list_windows 등호(클라 연결 순회 순서 — 결정론, D1). 창 내부
// 요소 그리드·클릭 수취는 v1 비-목표(D1·스펙 §3 — 배지는 표지만, 이벤트
// 통과 투명).
struct OverlayBadgeTarget {
    uint32_t id = 0;
    bool visible = true;   // 레이어 가시(최소화 = 제목줄이 화면에 없음 — 배지 없음)
};
// 배지 순서 산출(D1): 입력(호출자가 list_windows와 동일 필터·순서로 만든
// 스냅샷)의 가시 항목만 입력 순서대로 — 결과의 i번째가 배지 번호 i+1. 숨긴
// 창은 배지가 없어 번호를 소모하지 않는다(보이는 창 1..N 재부여 — "창 N"
// 화법의 배지-답 등호). 순수·결정.
std::vector<uint32_t> OverlayBadgeOrder(
    const std::vector<OverlayBadgeTarget>& targets);

// "창 3" 화법의 번호→창 판정 (#118 T2 — 스펙 D3 + D4 도구 원존
// focus_window 재용 — 순수·결정): targets(호출자가 배지 렌더 패스와 동일
// 필터·순서로 만든 스냅샷)에 OverlayBadgeOrder를 재용해 1기반 배지 숫자 num
// (1..N)의 창 id를 낸다. 반환 0 = 범위 밖·num<=0 — 호출부(focus_window 분기)
// 가 window_not_found로 정직 회신한다(D5 — 가짜 ok·stub 금지 원존 —
// overlay_numbers의 no_window와 같은 계열). num=0은 ChatRouter의 파싱 부품
// 에서도 "화법 아님"으로 갈라 먹는다(2y-⑲ — 파서와 서버의 이중 가드).
uint32_t OverlayBadgeWindowForNumber(
    const std::vector<OverlayBadgeTarget>& targets, int num);

// 10분 자동 소멸 타이머 원존(D2 — VAD 없는 v1의 안전 타임아웃). startMs는
// SDL_GetTicks 원 — 부호 없는 차분 판정(Run 루프 lastCompositeMs의 랩 규약
// 승계 — 49.7일 포위에서도 경과 판정은 유효). 이중 켬 = 시작틱 갱신(D5
// idempotent — 남은 시간을 다시 10분으로, 상태 2비트는 불변 — 갱신이 곧
// 유일한 켬 결과).
struct OverlayNumbersState {
    bool on = false;
    Uint32 startMs = 0;    // 이번 활성 구간의 시작 틱(갱신 시 now로 교체)
};
inline constexpr Uint32 kOverlayNumbersTimeoutMs = 600000;  // 10분 (D2)
// 켬(D3 — "창 번호 보여줘"): 이미 켬이어도 시작틱을 now로 교체(D5 — 이중
// 켬 = 갱신). 꺼짐 상태에서도 같은 산식(시작 = 지금).
void OverlayNumbersTurnOn(OverlayNumbersState& s, Uint32 nowMs);
// 소멸 판정(D2): 켬 상태에서 경과 >= 타임아웃. 상태 해제·전체 프레젠트 같은
// 소멸 시행은 호출부(컴포지트 패스) 소관 — 이 함수는 판정만 한다. 순수.
bool OverlayNumbersExpired(const OverlayNumbersState& s, Uint32 nowMs,
                           Uint32 timeoutMs = kOverlayNumbersTimeoutMs);
// overlay_numbers args 판정(brief — on 부재 = 켬·0 = 끔): onArg는 0/1만 유효.
// 반환 false = bad_args(정직 회신 승계). *wantsOn = 끝낼 상태. 순수.
bool OverlayNumbersOnArg(bool hasOn, int onArg, bool& wantsOn);

// 클라 모듈 접미 — 플랜 E가 앱 모듈을 posix에 .so로 빌드했다(buildwsl
// 실측 20종, jkapp_taskbar.so 포함), win32는 .dll(dllimport 계약 유지).
// 스폰 전 "모듈 있나" 프로브(launch_app 핸들러·taskbar 자동스폰, JKWindow
// Server.cpp)의 관측 동일성(존재 bool)은 그대로 — 접미만 플랫폼 값
// (플랜 G3 자동스폰, G2 posix dlopen 로더가 이 접미를 소비).
#ifdef _WIN32
inline const char* AppModuleSuffix() { return ".dll"; }
#else
inline const char* AppModuleSuffix() { return ".so"; }
#endif

// Single-display window server.
// Owns the SDL window and renderer, accepts clients over a named pipe,
// creates shared-memory surfaces for them, and composites the surfaces to
// the screen on the server main thread.
class JKWindowServer : public IWindowServerServices {
public:
    JKWindowServer();
    ~JKWindowServer();

    bool Init(const std::string& title, int width, int height);

    // Single-instance guard only (no acceptor). Call BEFORE Init: the guard
    // must refuse a second server before Init's heavy work (app scan, icon
    // decode) runs — measured 2026-09-20 (docs/59 §11): a refused instance
    // printed 26 installs + launcher icon loads before tripping. Acquired
    // guard is kept via jk::fs::InstanceLock adapter (TU-static slot,
    // plan D) — serverGuardMutex_ only marks ownership for StartAcceptor.
    // takeover (2026-09-24 사용자 지시 "직접"): 보유자가 jkwinserver.exe면
    // 거부 대신 직접 종료하고 인수한다(기본 ON — 서버 기동 = 새 서버 요청).
    // jkdesktop.exe 보유자는 클라/앱과 이미지명이 같아 겨냥하지 않는다 —
    // 그 경우에만 보유자 PID + taskkill 명령 힌트를 stderr로 알려준다.
    bool TryAcquireSingleInstanceGuard(const std::string& pipeName,
                                       bool takeover = true);

    // Start the background acceptor thread. Must be called before Run().
    // Returns false when the single-instance guard trips (another server
    // already owns the pipe) — the acceptor is not started in that case.
    // Acquires the guard itself only if TryAcquireSingleInstanceGuard was
    // not called earlier (main paths always call it before Init).
    bool StartAcceptor(const std::string& pipeName);

    // Run the server main loop. This thread owns the SDL renderer and must
    // be the one that calls Init/StartAcceptor.
    void Run();

    // Signal the server to stop and unblock the acceptor thread if necessary.
    void Stop();

    // P1 ③: which exe hosts client modules (SpawnClient builds its command
    // line from this). The server exe name and the client host name are
    // different concerns — jkwinserver.exe spawns jkdesktop.exe clients.
    void SetClientHostExe(const std::string& exeName) { clientHostExe_ = exeName; }

private:
    void AcceptorLoop();
    void ProcessPendingClients();
    void ProcessPendingMessages();
    void ProcessClientMessage(JKClientConnection& client, const ipc::Message& msg);
    // Desktop Agent API (spec §3): route one AgentQuery to its tool and send
    // the AgentReply. Called with clientsMutex_ held (ProcessPendingMessages).
    void HandleAgentQuery(JKClientConnection& client, uint32_t queryId,
                          const std::string& json);
    // Push one desktop event JSON to subscribed clients (control-only agent
    // connections plus any window client that opted in).
    // Callers hold clientsMutex_.
    void PushAgentEvent(const char* topic, uint32_t id,
                        const std::string& title, uint32_t pid);
    // Push a fully-formed agent event JSON (topic included) to subscribers.
    // Server-loop-thread only: call sites either hold clientsMutex_
    // (ProcessPendingMessages / HandleAgentQuery / CleanupDisconnectedClients)
    // or run on the SDL event path where clients_ is only mutated by this
    // same thread (TryChromeGrab chrome events, e.g. docs/39 maximize).
    void PushAgentEventJson(const std::string& json);
    // docs/39: window.maximized / window.restored envelope — id/title at top
    // level like the PushAgentEvent sites, minus pid (no process change).
    void PushMaximizeEvent(const char* topic, JKClientConnection& client);
    // M2a server-side permission gate: close_window is denied by default;
    // <exeDir>\permissions.json (the same file the broker reads) is the
    // approval act — it gates any connected face, not just the broker.
    // M2 chat: "ask" values become AgentDecision::Ask (inline approval).
    AgentDecision AgentToolAllowed(const std::string& tool) const;
    // 등록 수신(검증+저장+ack+agent.app_tools_changed)과 결과 상관관계 회수.
    // clientsMutex_ 보유 경로에서만 호출 — 헬퍼는 락을 잡지 않는다(레슨 35).
    // (InflightAppTool 정의는 §4.1 멤버 블록 — 매개변수 자리는 전방선언만
    //  요구한다. 멤버 블록이 클래스 뒤쪽이라 여기서 이름이 아직 없다.)
    struct InflightAppTool;
    struct AppToolManifest;   // §4.1 멤버 블록 — 전방선언(멤버 블록이 클래스
                              // 뒤쪽이라, InflightAppTool 선례)
    void HandleToolRegister(JKClientConnection& client, const std::string& json);
    void HandleToolResult(JKClientConnection& client, const ipc::Message& msg);
    // app_tool 3단 키 게이트: app_tool.<app>.<tool> > app_tool.<app> >
    // app_tool. 키 부재 폴백 = dflt (기본 Allow, 스펙 §0 결정 3 — 의미 커서
    // act는 ask 기본으로 호출한다).
    AgentDecision AppToolAllowed(const std::string& app, const std::string& tool,
                                 AgentDecision dflt = AgentDecision::Allow) const;
    void ReplyAppToolError(const InflightAppTool& inf, const char* err);
    // 의미 커서 (스펙 2026-09-22-semantic-cursor §3): 앱 도구 릴레이에서 커서
    // 선언 앱의 합성 도구를 인터셉트한다 — move는 플랫폼 동기 구현(JKSemanticCursor
    // 상태 갱신+에코), read는 앱 snapshot 중계를 시작하고 HandleToolResult가
    // 커서 헤더를 조립해 회송한다(composeCursorRead). act는 인터셉트해 서버
    // 측 사전 검증(kind가 선언 enum 밖/인자 누락 = bad_args, 격자 밖 =
    // bad_grid — 앱 도달 전)만 하고 false를 돌려 기존 릴레이로 간다(게이트
    // ask 기본+파킹; 유효 요청은 kind/row/col 원문 패스스루). true = 이
    // 호출의 응답 책임을
    // 가져갔다(reply 확정 또는 replied=false). clientsMutex_ 보유 경로 전용.
    bool HandleCursorAppTool(JKClientConnection& client, uint32_t queryId,
                             const std::string& app,
                             const std::string& toolName,
                             const std::string& argsRaw, std::string& reply,
                             bool& replied);
    // 커서 read 조립: 커서 헤더 + 앱 snapshot 원문. connId 매니페스트가 커서
    // 선언을 잃었으면 빈 문자열(호출부가 기존 전송 형태로 폴백). snapshot
    // 실패/타임아웃은 ok=false + 명시 에러 — 커서 필드는 항상 실린다
    // (부분 성공 위장 금지 — 코디네이터 룰링).
    std::string ComposeCursorRead(uint32_t connId, uint32_t windowId, bool ok,
                                  const std::string& snapshot,
                                  const char* transportErr);
    struct PendingApproval;   // § 멤버 블록 — CursorActStale 매개변수 자리의
                              // 전방선언(InflightAppTool 선례)
    // 의미 커서 (스펙 2026-09-22-semantic-cursor §3): 승인 시점 재선언
    // 재검증 — 파킹 시 고정한 셀 rect를 최신 선언으로 재산출해 비교한다.
    // 선언 소실(앱이 cursor 블록을 뺀 재등록)/격자 밖/rect 불일치 = true
    // (거부). 선언 불변 = rect 항등(무변경 통과). clientsMutex_ 보유 경로
    // 전용(승인 resolve — HandleAgentQuery 호출사슬, 락을 잡지 않는다).
    bool CursorActStale(const AppToolManifest& m, const PendingApproval& p) const;
    // 파킹 플러드 상한 (docs/56 §2b 백로그): 요청자별 미해결 승인 수가 상한에
    // 도달했는가 — 초과 요청은 파킹하지 않고 approval_overflow로 거부한다
    // (에이전트가 승인 스트립을 도배하는 노출 봉쇄; 파킹 종류 전체 공유).
    // clientsMutex_ 보유 경로 전용 — 락을 잡지 않는다(레슨 35).
    bool ApprovalParkingFull(uint32_t requesterId) const;
    void PublishAppToolsChanged();
    // Alt+Space (spec §6.2): focus the palette if one is open, else spawn it.
    void TogglePalette();
    // Generalized title-match toggle core (docs/33): focus-or-spawn any
    // client by its surface title; app is the SpawnClient argument when not
    // open. Caller holds clientsMutex_ (AgentQuery hot path precondition) —
    // returns true when an existing client was focused.
    bool ToggleClientByTitleUnsafe(const char* title, const char* app);
    // <exeDir>/state directory for agent-created files (layout snapshots).
    // Created on first use; returns the path.
    std::string StateDir() const;
    // [P1 — docs/108 2단계] IWindowServerServices 구현(동작 무변 — 기존 메버 위임).
    std::vector<AgentWindowRef> AgentWindowSnapshot() override;
    std::string StateRoot() const override { return StateDir(); }
    bool SpawnAgentClient(const char* appName, bool fromJkx) override {
        return SpawnClient(appName, fromJkx);
    }
    // docs/35 capture_window 본문 추출 + 스펙 2026-09-19-app-tool-hub §5 3단:
    // connId(=레이어 id = 창 클라의 windowId) 레이어를 RGBA32로 읽어 path에
    // PNG 기록. 레이어 부재/픽셀 부재/쓰기 실패 모두 false — capture_window는
    // 자체 사전 검사로 window_not_found 문구를 유지하고, app_tool 파킹은
    // 실패를 썸네일 생략으로 처리한다(비치명).
    bool CaptureLayerToPng(uint32_t connId, const std::string& path);
    // Shell protocol (docs/28): build a full window-list snapshot from the
    // client table and send it to the shell client.
    void PushWindowList();         // takes clientsMutex_
    void PushWindowListUnsafe();   // caller already holds clientsMutex_
    // Dock the shell layer to the bottom edge (full desktop width, work-area
    // reserve). Pass the shell connection, or nullptr to look it up.
    void DockShellClient(JKClientConnection* shell);
    JKClientConnection* FindShellClient();  // takes clientsMutex_
    void HandleSDLEvent(const SDL_Event& ev);
    void SendInputEvent(JKClientConnection& client, const ipc::InputEventPayload& payload);
    // Window chrome (title-bar move / close button / border resize).
    // HandleChromeGrab applies an in-progress grab and consumes the event;
    // TryChromeGrab starts a grab (or performs a close click) on MouseDown.
    bool HandleChromeGrab(const SDL_Event& ev, int mx, int my, float scale);
    // `clicks` is the SDL button event's repeat count — 2 means a title-bar
    // double-click, which toggles maximize instead of starting a move grab.
    bool TryChromeGrab(int mx, int my, float scale, int clicks);
    void CommitChromeResize(JKClientConnection& client, uint32_t layerId,
                            int width, int height, int dispW, int dispH);
    // Maximize/restore (docs/39): toggle from the chrome button or the title
    // double-click. RestoreFromMaximize is the shared core — also used to
    // un-maximize before a Move/Resize grab starts on a maximized layer
    // (drag-restore). Returns false (no-op) when the layer is not maximized.
    void ToggleMaximize(JKClientConnection& client, JKCompositorLayer& layer);
    bool RestoreFromMaximize(JKClientConnection& client, JKCompositorLayer& layer);
    // vplayer 전체화면(스펙 2026-09-17 vplayer-fullscreen-osd §2.1):
    // maximize 형제 — preFsRects_가 상태의 단일 소유, SetFullscreen은 그리기
    // 경로 거울. on=false = RestoreFullscreen(저장 rect 복원 + exit 이벤트).
    void ToggleFullscreen(JKClientConnection& client, JKCompositorLayer& layer,
                          bool on);
    bool RestoreFullscreen(JKClientConnection& client, JKCompositorLayer& layer);
    // Directional system cursors for chrome resize feedback.
    enum class CursorShape { Arrow = 0, SizeWE, SizeNS, SizeNWSE, SizeNESW };
    // Chrome hover feedback: show a directional system cursor over resize
    // hotspots (↔ / ↕ / corner diagonals), arrow everywhere else.
    void UpdateChromeHoverCursor(int mx, int my, float scale);
    void SetChromeCursor(CursorShape shape);
    static CursorShape ChromeCursorFromEdges(bool left, bool right, bool top, bool bottom);
    void FocusClient(uint32_t surfaceId);
    // [2026-12-21 docs/131 R1 후속] 서버 소유 시스템 대화상자 모달 배치 —
    // 요청자 창 위 중앙·최상단 포커스 + 모달 동안 요청자 입력 차단.
    void PlaceSystemDialogModal(JKClientConnection& dialog);
    bool SystemDialogModalActive() const {
        return pendingSystemDialog_.requesterConnId != 0;
    }
    // 키/텍스트/휠 라우팅 대상 — 모달 중 요청자로 향하는 입력은 대화상자로
    // 승계(대화상자 미접속 = 0 → 입력 무시).
    uint32_t FocusTargetId() const {
        if (pendingSystemDialog_.requesterConnId != 0 &&
            focusedClientId_ == pendingSystemDialog_.requesterConnId)
            return pendingSystemDialog_.dialogConnId;
        return focusedClientId_;
    }
    JKClientConnection* HitTestClient(int32_t x, int32_t y);
    JKClientConnection* FindClientById(uint32_t surfaceId);
    void Composite();
    // capture_region (docs/35): draw the frame without presenting so the
    // pixels can be read back (requester's layer hidden by the caller).
    void Composite(bool present);
    // 승인 대상 시각화 (스펙 2026-09-19-app-tool-hub §5 1단): 파킹된 승인의
    // 대상 창 위 호박색 링 + 상단 배너. 컴포지터의 오버레이 훅으로 호출된다 —
    // DrawCloseOverlay와 같은 컴포지트 패스, 레이어 루프 후 최상위 단계.
    void DrawApprovalHighlights(float outputScale);
    // 의미 커서 셀 하이라이트 (스펙 2026-09-22-semantic-cursor §5, Task 3):
    // 2계층 — 커서 셀(지속, 액센트 테두리: 최신 선언+커서 상태를 매 프레임
    // 산출) + 승인 대상 셀(파킹 시, 고정 rect에 기존 호박 3중 링). 같은
    // 컴포지트 패스의 오버레이 훅에서 DrawApprovalHighlights와 짝을 이룬다
    // (커서 계층은 승인 파킹과 무관하게 그려야 하므로 별개 함수).
    void DrawSemanticCursorCells(float outputScale);
    // 창 번호 오버레이 배지 (#118 T1 — 스펙 2026-10-27-window-overlay-design
    // D1·D2·D5): 보이는 창의 제목 표시줄 좌측에 반투명 검은 바탕+흰 숫자 배지
    // (1..N — 순서는 같은 패스에서 clients_ 순회 스냅샷 → OverlayBadgeOrder).
    // 같은 컴포지트 패스의 오버레이 훅에서 DrawApprovalHighlights 뒤에
    // 불린다(배지가 기존 오버레이 전부 위 — z 최상단, brief 계약). 표지만
    // (그리기만 — 클릭은 그대로 통과, D2 비-목표). 위치는 매 프레임
    // layer rect에서 재계산(상태 없음 — 창 이동에 배지가 따라가는 원존,
    // DrawSemanticCursorCells의 window_move 추종 선례).
    void DrawWindowNumberBadges(float outputScale);
    // [2026-12-22 타이틀 바 재설계] 서버 소유 창 크롬 — 타이틀 밴드 배경·창 제목
    // 텍스트·닫기/최대화/최소화 버튼을 레이어 복사 직후에 그린다(컴포지터의
    // 레이어 크롬 훅). 호버 상태(chromeHoverLayerId_/chromeHoverButton_)는 서버가
    // UpdateChromeHover에서 판정한다.
    void DrawWindowChrome(const JKCompositorLayer& layer, float outputScale);
    // 창 제목 텍스트 캐시(레이어 id별 1장, 제목·테마색 변화 시 재래스터).
    SDL_Texture* ChromeTitleTexture(const JKCompositorLayer& layer,
                                    SDL_Color color, int& w, int& h);
    // (T2) 이번 오버레이 훅이 실제로 그렸는지의 표지 — 훅 람다가 두 그리기
    // 함수 호출 사이에서 지우고, 그리기 함수가 실제 픽셀을 찍을 때 세운다.
    // 훅이 그린 프레임은 사다리의 보수적 전체 프레젠트(스펙 결정 2)로 간다.
    // 스레드 규약: 서버 루프 스레드 전용(preMaxRects_ 동일 — 락 없음).
    bool overlayDrewThisFrame_ = false;
    // 배너 텍스트를 크롬 타이틀과 동일한 비트맵 글리프 경로(Utf8ToKssm → JKDC
    // 한글/영문 폰트)로 한 번 레스터라이즈해 캐시한다(성공만 캐시 — 실패는
    // null 엔트리로 기록해 매 프레임 재시도를 막는다). w/h는 글리프 픽셀 크기.
    // 3인자형은 키를 내부 조립; 4인자형(T3 re-review M4, park-batch)은 draw
    // 패스가 사전조립한 캐시 키를 소비해 프레임당 키 조립 1회를 만든다 — 키의
    // 단일 진실원은 BannerCacheKey(JKWindowServer.cpp).
    SDL_Texture* ApprovalBannerTexture(const std::string& bannerUtf8,
                                       int& w, int& h);
    SDL_Texture* ApprovalBannerTexture(const std::string& bannerUtf8,
                                       const std::string& cacheKey,
                                       int& w, int& h);
    // 위 두 함수의 지연 초기화 몸통 추출 (T1 — 배지가 같은 폰트 자원을 쓴다).
    // approvalFont_(비트맵 폴백)+bannerAtlas_(벡터 글리프)+bannerCache_를 첫
    // 소비자가 한 번만 만든다 — 실패(폰트 부재·Init 실패)는 경고 1회+비트맵
    // 폴백 유지 기존 규약 그대로. 서버 루프 스레드 전용(bannerBackend_ 규약).
    void EnsureBannerFont();
    // 창 번호 배지 숫자 텍스처 (T1): 번호 문자열("1".."N")을 EnsureBannerFont의
    // 같은 글리프 경로(docs/63 폴백 원존)로 반투명 검은 바탕 위 흰 글자로
    // 1회 래스터라이즈해 캐시한다. 승인 배너와 캐시 맵·색(흰 글자)이 다르므로
    // 별개 캐시 — approvalBannerTexs_의 "그 프레임에 쓴 키만 남긴다" 규약을
    // DrawWindowNumberBadges의 매 호출 수거로 승계(꺼진 프레임 = 전부 폐기).
    SDL_Texture* BadgeNumberTexture(const std::string& numUtf8, int& w, int& h);
    void CleanupDisconnectedClients();
    void UnblockAcceptor();
    void InitAudio();
    void PostAudioCommand(const AudioCommand& cmd);
    void UpdateOutputBounds();

    // Returns false when nothing was spawned (throttle skip or CreateProcess
    // failure) — file_open uses this to resolve its parked query at once.
    bool SpawnClient(const char* appName, bool fromJkx = false);
    // launch_app 중복 스폰 방지(2026-12-07): 같은 앱 키로 스폰한 살아 있는
    // 클라가 있으면 최소화 복원+포커스하고 true. clientsMutex_ 보유 경로 전용
    // (HandleAgentQuery 핫 패스 — 자체 락 금지, 레슨 35).
    bool FocusExistingAppClientUnsafe(const std::string& app);
    // Launch an arbitrary exe from the server's directory (chat MVP: jkchat).
    // Same 500ms throttle as SpawnClient; throttleKey defaults to exeName.
    bool SpawnProcess(const char* exeName, const std::string& args,
                      const char* throttleKey = nullptr);
    // 콘솔 앱 스폰 (P4 SDK §3/§5): 터미널 위에 cmd — cwd는 앱 폴더. 런처 셀
    // (ShellHost.spawnConsole)과 run_console_app 도구가 공유한다.
    void SpawnConsoleApp(const std::string& cmd, const std::string& cwd,
                         const std::string& name);

    // Decode a decoded RGBA image into a blended SDL texture — exposed to the
    // desktop shell through ShellHost.makeTexture (spec D7: the shell never
    // includes jkserver headers, so texture creation stays a host service).
    SDL_Texture* TextureFromRGBA(const jk::LoadedImage& img, const char* label);

    SDL_Window* window_ = nullptr;
    SDL_Renderer* renderer_ = nullptr;

    // IME conversion-mode polling (docs/61 §16): the 한/영 toggle key is
    // swallowed by the OS IME and never reaches SDL, so the server watches
    // the conversion state itself and pushes ImeChanged to the focus client.
    // -1 = first observation (baseline only, no broadcast).
    int      lastImeMode_ = -1;
    uint32_t lastImePoll_ = 0;

    std::unique_ptr<JKMessageBus> messageBus_;
    std::unique_ptr<JKAudioThread> audioThread_;
    std::unique_ptr<JKCompositor> compositor_;
    // 미디어 인덱스 서비스 (스펙 2026-11-28-media-index-gallery-design §4.4,
    // Task 7) — StartAcceptor에서 Start(StateDir()), Stop에서 Stop. 쿼리/
    // 변경/썸네일 요청은 ProcessClientMessage, 썸네일 완료 송신은 Run 루프.
    std::unique_ptr<MediaService> media_;

    // 미디어 구독/썸네일 요청 연결 (clientsMutex_ 보유 경로 전용):
    //  - mediaEventSubscribers_ = MediaEventSubscribe를 true로 보낸 연결 id.
    //  - mediaThumbClients_     = MediaThumbWanted를 보낸 연결 id — 완료
    //    썸네일은 이 연결들에만 송신한다(다른 앱에 무관 트래픽 금지).
    std::set<uint32_t> mediaEventSubscribers_;
    std::set<uint32_t> mediaThumbClients_;
    // 주기 재조정 스탬프(ms) — 구독자가 존재할 때만 10분 간격으로 전진한다
    // (스펙 §4.5, Task 9). 구독자가 없으면 매 이터레이션 현재로 밀어 일시정지.
    uint32_t lastMediaReconcileMs_ = 0;

    std::string pipeName_;
    std::atomic<bool> running_{false};
    std::thread acceptorThread_;
    // Single-instance guard (2026-09-20): session-local named mutex acquired
    // in StartAcceptor, held for the process lifetime. void* avoids
    // <windows.h> in the header (spawnedClients_ 선례).
    void* serverGuardMutex_ = nullptr;

    std::mutex clientsMutex_;
    std::vector<std::unique_ptr<JKClientConnection>> clients_;
    std::vector<std::unique_ptr<JKClientConnection>> pendingCleanup_;

    std::mutex pendingClientsMutex_;
    std::vector<std::unique_ptr<JKClientConnection>> pendingClients_;

    uint32_t nextSurfaceId_ = 1;
    uint32_t focusedClientId_ = 0;
    // 마지막으로 이벤트를 push한 포커스 id — 무변화 재push 스팸 봉쇄 +
    // 스폰 인테이크(focus 테이블 미등록 시점)의 push 없이 세팅된 포커스도
    // 첫 명시 포커스에서 1회 push 보장.
    uint32_t lastFocusedPushed_ = 0;

    // Pending approval (M2 chat): an "ask"-gated AgentQuery parked until the
    // chat window (any agent-event subscriber) resolves it with the approve
    // tool, or until it expires. Connections are stored by id — pointers
    // would dangle if the requester disconnects while the approval is open.
    struct PendingApproval {
        uint32_t requestId = 0;
        uint32_t queryId = 0;      // AgentQuery to complete on resolution
        uint32_t requesterId = 0;  // requesting connection's id
        uint32_t targetId = 0;     // window the request would touch
                                   // (trust_request: 0 — no target window)
        time_t expiresAt = 0;
        // Script trust model (docs/37 spec): one pipeline, several kinds.
        std::string kind = "close_window";  // "close_window" | "trust_request"
                                            // | "run_console_app" (P4 SDK)
                                            // | "files_access" (file hub)
                                            // | "send_input" (정복 사다리)
        std::string name;          // trust_request: script display name
                                   // run_console_app: 콘솔 앱 이름 (P4 SDK)
        std::string origin;        // trust_request: "dev" | "package"
        std::string fingerprint;   // trust_request: "sha256:<64hex>"
        // 매니저 권한 (specs/2026-09-16-agent-manager §2.2): permission_set의
        // 대상 도구와 결정 — kind 전용 페이로드(name 재용용 금지).
        std::string permTool;      // permission_set: 대상 도구
        std::string permDecision;  // permission_set: "allow"|"ask"|"deny"
        // 파일 허브 (specs/2026-09-18-file-hub §2.2): files_access의 재실행
        // 원본 — 도구/경로/읽기 상한. 승인 시점에 FilesPermRaw deny 재검사 +
        // 재실행(파킹 대기 중 파일값이 바뀌면 최신 게이트가 강제 —
        // run_console_app의 승인 시점 재조회 선례).
        std::string filesTool;     // files_access: "files_list"|"files_read"
                                   // |"files_audit" (opus 리뷰 MINOR-3 파킹)
        std::string filesPath;
        int filesMaxBytes = 0;     // files_read 전용 (0 = 기본 64KiB)
        int filesLimit = 0;        // files_audit 전용 (0 = 기본 50)
        // 앱 도구 허브 (스펙 2026-09-19-app-tool-hub §4.3): app_tool의
        // 파킹-응답형 원본 — files_access의 재실행형과 달리 승인 시점에
        // AgentToolCall 중계를 시작하고 그때 10s 타이머가 켜진다(§9 시퀀싱:
        // 타이머는 resolve 후 시작 — 승인 대기로 tool_timeout 오발 방지).
        std::string appToolApp;      // app_tool: 앱 네임스페이스
        std::string appToolTool;     // app_tool: 도구 이름
        std::string appToolArgs;     // app_tool: args 원문 JSON (패스스루)
        uint32_t appToolConnId = 0;  // app_tool: 중계 대상 연결 id — 승인
                                     // 시점에 연결 생존 재확인(run_console_app
                                     // 승인 시점 재조회 선례)
        // 앱 정복 사다리 (스펙 2026-09-21-conquest-ladder §3.1): send_input의
        // 재실행 원본 — args 원문 JSON. 승인 시점에 BuildSendInputOp로 재조립해
        // ExecuteSendInputOp를 다시 태운다(files_access의 파킹-재실행 선례,
        // app_toolArgs의 원문-보관 선례).
        std::string sendArgs;        // send_input: args 원문 JSON (패스스루)
        // [2026-12-21 docs/131 R2/R3] app_call/app_open 승인 파킹 원본 —
        // 승인 시점에 대상 앱 도구로 재중계한다(relay 재실행, app_tool 선례).
        std::string appCallSrc;      // 호출자 앱 키(또는 "agent")
        std::string appCallDst;      // 대상 앱 키
        std::string appCallTool;     // 대상 도구명
        std::string appCallArgs;     // 대상 도구 args 원문 JSON
        // [2026-12-21 docs/131 R3] 폰 플랫폼 브리지 승인 원본(app_open ask).
        std::string appOpenUri;
        std::string appOpenMime;
        std::string appOpenOp;
        // 의미 커서 (스펙 2026-09-22-semantic-cursor §3): 커서 선언 앱의 act
        // 파킹 — 파킹 시점에 최신 선언으로 셀 rect를 고정한다(배너 문구
        // "<app>.<kind> at (r,c)"와 승인 하이라이트의 진실원). 승인 시점에
        // 재선언으로 격자/기하가 바뀌면 CursorActStale 재검증에서 거부한다 —
        // 배너가 보여준 칸과 다른 칸을 때리는 승인 봉쇄(files_access의 승인
        // 시점 재검증 선례). act 파킹만 설정(semCell=false = 기존 app_tool;
        // reset류 위치 무의미 kind는 링/배너 좌표 생략 — semKind는 여전히
        // 설정돼 재검증·커서 리셋은 유효).
        bool semCell = false;      // act 파킹 셀 링/좌표 표기 여부
        std::string semKind;       // act kind (비어 있으면 커서 act 아님)
        int semRow = 0, semCol = 0;
        int semRectX = 0, semRectY = 0;  // 셀 rect (client 좌표 — 스펙 §2 좌표계)
        int semRectW = 0, semRectH = 0;  // cellW/cellH (rect 크기 진실원)
        // [2026-12-19] orch_run 파킹 원본 (docs/125 §6 이월 소각) — 승인 시점에
        // 워커 스레드로 파이프라인을 실행한다(서버 루프 밖 — 지연 응답 큐).
        std::string orchRunId;
        std::string orchSpec;      // spec 원문 JSON (승인 시점 재파스·지문 판정)
        bool orchParallel = false; // Levels 동시 실행 옵션 (docs/125 §8)
    };
    std::vector<PendingApproval> pendingApprovals_;
    uint32_t nextApprovalId_ = 1;

    // [2026-12-19] 지연 응답 큐 — 워커 스레드(orch_run)가 서버 루프 밖에서
    // 만든 AgentReply. 서버 루프(ProcessPendingMessages, clientsMutex_ 보유)가
    // 비워 요청자 연결로 회송한다. 연결은 id로 저장(포인터 금지 — 레슨 33).
    struct DeferredReply {
        uint32_t requesterId = 0;
        uint32_t queryId = 0;
        int ok = 0;
        std::string json;
    };
    void QueueDeferredReply(uint32_t requesterId, uint32_t queryId, int ok,
                            std::string json);   // 스레드 안전
    void FlushDeferredRepliesUnsafe();           // clientsMutex_ 보유 경로
    // orch_run 워커 — 승인(또는 allow) 시점에 스레드 시작, 완료 후 지연 응답.
    // Stop()이 orchCancel_을 켜고 join한다(명령 트리 킬 → 워커 종료).
    void StartOrchRun(uint32_t requesterId, uint32_t queryId,
                      std::string runId, std::string specJson,
                      bool parallel = false);
    struct OrchWorker {
        std::thread thread;
        std::shared_ptr<std::atomic<bool>> done;
    };
    std::mutex deferredMutex_;
    std::vector<DeferredReply> deferredReplies_;
    std::mutex orchWorkersMutex_;
    std::vector<OrchWorker> orchWorkers_;
    std::shared_ptr<std::atomic<bool>> orchCancel_ =
        std::make_shared<std::atomic<bool>>(false);

    // 앱 정복 사다리 (스펙 2026-09-21-conquest-ladder §3.1): send_input의
    // 실행 원본 — 도구 경로와 승인 재실행 경로(approve)가 같은 구조를
    // 소비한다(files_access의 파킹-재실행 선례).
    struct SendInputOp {
        std::string op;              // "click"|"key"|"type"|"wheel"
        uint32_t target = 0;         // window id (셸 제외)
        int32_t x = 0, y = 0;        // click: 논리 데스크톱 좌표
        int32_t dx = 0, dy = 0;      // wheel: 델타
        uint32_t key = 0;            // key: SDL keycode
        uint32_t mods = 0;           // key: SDL mod
        uint32_t button = 1;         // click: 마우스 버튼
        uint32_t clicks = 1;         // click: 클릭 수
        std::string text;            // type: UTF-8 (63B 단위 분할 발송)
        std::string action = "tap";  // key: "tap"|"down"|"up"
    };
    // 도구 인자 → SendInputOp. 빈 문자열=성공, 아니면 error 키
    // (bad_op/bad_target/bad_key/bad_text/bad_action).
    static std::string BuildSendInputOp(
        const jk::agent::AgentJson& args, SendInputOp* out);
    // SendInputOp 실행. 빈 문자열=성공, 아니면 error 키
    // (window_not_found/bad_target(셸)). Task 2의 승인 재실행이 이 시그니처를
    // 그대로 소비한다.
    std::string ExecuteSendInputOp(const SendInputOp& op);

    // 파일 열기 대화상자 (filedlg 설계 specs/2026-09-13-file-dialog §1b):
    // file_open이 채우는 1슬롯 파라미터 — file_dialog_params가 기동 직후
    // 파라미터를 꺼내 가고(paramsTaken), file_open_result가 파킹 쿼리 해소에
    // 쓴다. requesterConnId+requesterId 상관관계는 파라미터 소진 후에도
    // 결과 회수까지 살아 있어야 한다 (다이얼로그 수명 = 슬롯 수명).
    // pendingSnapSpawnerConnId_/overlaySpawner_의 conn-id 페어링 선례를
    // 도구화한 것 (snap의 하드코딩 타이틀 페어링 일반화).
    struct PendingFileDialog {
        uint32_t requesterConnId = 0;  // 0 = 빈 슬롯 (대화상자 미기동/종료)
        uint32_t dialogConnId = 0;     // file_dialog_params를 수락한 다이얼로그
                                       // 연결 — 모달 가드 진실원 (스펙 §5).
                                       // requesterConnId와 역할 구분:
                                       // requester=file_open 호출자(요청자),
                                       // dialog=파라미터를 꺼내 간 다이얼로그.
        uint32_t requestId = 0;        // 파킹된 pendingApprovals_ 항목 id
        bool paramsTaken = false;      // file_dialog_params가 이미 꺼냈는가
        bool waitAsync = false;        // file_open args.wait:"event" 모드
                                       // (스펙 §6 결정 5) — 해소/만료를
                                       // file.open_result 이벤트로 통지하고
                                       // 요청자 AgentReply는 생략 (이중
                                       // 전달 금지). 기본 "reply" = 현행.
        std::string filter;            // 선택 필드 — 없으면 빈 문자열
        std::string start;
        std::string title;
    };
    PendingFileDialog pendingFileDialog_;

    // [2026-12-21 docs/131 R1] 서버 소유 시스템 대화상자(단일 슬롯) —
    // `system_dialog` 도구가 요청자를 파킹하고 서버가 별도 창(모듈 sysdlg)을
    // 스폰·소유한다. 결과는 sysdlg의 `system_dialog_result`가 원 요청자
    // queryId로 회송. 만료/창 닫힘 = 회수 스캔(ProcessPendingMessages).
    struct PendingSystemDialog {
        uint32_t requesterConnId = 0;  // 0 = 빈 슬롯
        uint32_t requesterQueryId = 0;
        uint32_t dialogConnId = 0;     // params를 수락한 다이얼로그 연결
        uint32_t requestId = 0;
        bool paramsTaken = false;
        time_t expiresAt = 0;
        std::string title;
        std::string message;
        std::vector<std::string> buttons;
    };
    PendingSystemDialog pendingSystemDialog_;
    uint32_t nextDialogRequestId_ = 1;
    // 호출자 연결의 앱 키(스폰 pid 맵 + posix /proc 보완) — docs/131 R2 감사·
    // 권한 키 해석용. clientsMutex_ 보유 경로에서 호출(내부 spawnAppMutex_).
    std::string ClientAppKeyUnsafe(const JKClientConnection& c);

    // 앱 도구 허브 (스펙 2026-09-19-app-tool-hub §4.1): 연결이 선언한 도구
    // 매니페스트 — 연결 수명에 묶임(CleanupDisconnectedClients에서 소멸).
    struct AppToolDef {
        std::string name;        // ^[a-z][a-z0-9_]{0,31}$
        std::string description; // ≤512B
        std::string inputSchema; // 원문 JSON ≤2KiB (MCP inputSchema 그대로)
    };
    struct AppToolManifest {
        uint32_t connId = 0;
        std::string app;         // ^[a-z][a-z0-9_]{0,15}$
        uint32_t windowId = 0;   // 창 클라만(= connId), 제어 연결 0
        std::string title;       // 카탈로그 표기용
        bool modal = false;      // 쿼리-수명 모달(filedlg) — app_tool 중계 시
                                 // 슬롯 소유 재검증 (스펙 §4)
        std::vector<AppToolDef> tools;
        // [2026-12-21 docs/131 R3] 암시 라우팅 필터(app_open 매칭) — 앱이
        // AgentToolRegister의 선택 intents 블록으로 선언. 부재 = 미선언.
        std::vector<AppIntentFilter> intents;
        // 의미 커서 (스펙 2026-09-22-semantic-cursor §2): AgentToolRegister의
        // 선택 cursor 블록 — 부재 = valid=false (미선언 앱, 기존 동작 불변).
        // 매니페스트와 동일 수명(연결 닫힘에 소멸 — 허브 자동 제거 룰 편승).
        struct CursorDecl {
            bool valid = false;
            int originX = 0, originY = 0;  // (0,0)칸의 client 좌표
            int cellW = 0, cellH = 0;
            int rows = 0, cols = 0;
            std::vector<std::string> actKinds;  // tools/list enum (≤32)
        };
        CursorDecl cursor;
        // 플랫폼 소유 커서 상태 — 초기 (0,0) 좌상단(코디네이터 룰링), 재선언
        // (upsert)마다 리셋. appToolManifests_ 동일 규약 — 서버 루프 스레드
        // 전용, 락 없음.
        JKSemanticCursor cursorState;
    };
    // 중계 대기 중인 도구 호출 — 앱의 AgentToolResult를 기다린다(10s 만료).
    struct InflightAppTool {
        uint32_t reqId = 0;
        uint32_t queryId = 0;         // 완료할 AgentQuery
        uint32_t requesterConnId = 0; // 레슨 33: id로 저장 — 포인터 금지
        uint32_t targetConnId = 0;
        uint32_t windowId = 0;
        time_t expiresAt = 0;
        // 의미 커서 read (스펙 2026-09-22-semantic-cursor §3): 앱 snapshot
        // 결과를 그대로 회송하지 않고 커서 헤더로 조립한다.
        bool composeCursorRead = false;
        // MINOR-3 — reset act가 ok로 끝나면 커서를 정의 전이(좌상단 (0,0))
        // 으로 리셋(스펙 §4 — 플랫폼이 커서 상태를 소유). 승인 해소 경로(
        // semCell 파킹)와 즉시 allow 경로 모두에서 설정.
        bool resetCursorOnOk = false;
        // 폰 실전 (2026-09-27, docs/64 §8): act가 ok로 끝나면 커서를 acted
        // 칸으로 이동 — "거기"가 마지막 행위 칸을 자연히 가리킨다. reset류는
        // 정의 전이(resetCursorOnOk 분기). 앱 에러(bad_state 등)는 커서 불변.
        bool semAct = false;
        int semRow = 0, semCol = 0;
    };
    std::map<uint32_t, AppToolManifest> appToolManifests_;  // connId → 매니페스트
    std::map<uint32_t, InflightAppTool> inflightAppTools_;  // reqId → 중계
    uint32_t nextToolReqId_ = 1;

    // publish_event connection rate budget (docs/38 spec §4) — fixed window.
    // Accessed only on the clientsMutex_-held HandleAgentQuery path (lesson
    // 35: no helper takes the lock — this member must stay lock-free there).
    struct PublishBudget {
        uint64_t windowStartMs = 0;
        int count = 0;
        bool logged = false;  // one log line per window per connection
    };
    std::map<uint64_t, PublishBudget> publishBudgets_;

    // docs/35: when a client launches the capture overlay (launch_app snap),
    // remember the requester so the overlay's capture_region can hide the
    // spawner's layer too — the shot viewer that opened the overlay would
    // otherwise appear in its own screenshot. Pending is consumed when the
    // overlay connection registers; stale entries are harmless (connection
    // ids are monotonic, dead ids resolve to no layer).
    uint32_t pendingSnapSpawnerConnId_ = 0;
    std::unordered_map<uint32_t, uint32_t> overlaySpawner_;

    // docs/32: per-topic runtime stats for the events_list catalog — fired
    // count and last fire timestamp (epoch ms), keyed by topic. Updated in
    // PushAgentEventJson (single server-loop thread).
    struct TopicStat {
        uint64_t fired = 0;
        long long lastTs = 0;
    };
    std::unordered_map<std::string, TopicStat> topicStats_;

    // Server-side mouse capture (Win32 SetCapture equivalent): the surface id
    // that received the last MouseDown and has not seen its MouseUp yet.
    // While set, MouseMove/MouseUp are routed to this client even when the
    // cursor leaves the surface, so client-side drags survive outside bounds.
    uint32_t capturedClientId_ = 0;

    // Server-side window chrome grab: title-bar move and border resize on
    // client layers. Only the layer id is stored (layer pointers die on
    // RemoveLayer), so grab handlers re-resolve the layer each event.
    enum class ChromeGrab { None, Move, Resize };
    ChromeGrab chromeGrab_ = ChromeGrab::None;
    uint32_t chromeGrabClient_ = 0;
    uint32_t chromeGrabLayerId_ = 0;
    // Move grab: mouse offset from the layer origin (logical points).
    int chromeGrabDX_ = 0;
    int chromeGrabDY_ = 0;
    // Move grab: fractional grab point inside the surface (lx/w, ly/h) —
    // kept so a deferred drag-restore (docs/39) can re-anchor the restored
    // window under the cursor.
    float chromeGrabFX_ = 0.0f;
    float chromeGrabFY_ = 0.0f;

    // 닫기(X) 버튼 호버 레이어 (I4 원장 컴포지터 복제 봉합): 0 = 호버 없음.
    // 판정은 서버 몫(TryChromeGrab 존 1과 동일 존 산식)이고 컴포지터는
    // 칠하는 것만 — 전이 시에만 Composite() 1회.
    uint32_t chromeHoverLayerId_ = 0;
    int chromeHoverButton_ = 0;  // 0=none 1=close 2=maximize 3=minimize
    void UpdateChromeHover(int mx, int my, float scale);
    // 시스템 대화상자(모달)에는 최소화 버튼을 그리지 않는다 — 숨기면 요청자가
    // 모달에 막힌 채 회수 불가가 되기 때문(작업표시줄에도 노출되지 않음).
    bool ChromeMinimizeAllowed(uint32_t layerId) const {
        return pendingSystemDialog_.dialogConnId == 0 ||
               pendingSystemDialog_.dialogConnId != layerId;
    }
    // Grab-start mouse position (logical points) — the deferred drag-restore
    // fires only past kResizeHotspot of accumulated motion from here, so a
    // hand's ~1px jitter between a double-click's clicks stays a click.
    int chromeGrabStartX_ = 0;
    int chromeGrabStartY_ = 0;
    // Deferred drag-restore (docs/39 fix 1): the surface id whose grab is
    // running on a maximized layer. Restore fires on the first motion BEYOND
    // the kResizeHotspot drag threshold (not at mousedown), so a double-click
    // — zero-motion or jittered — still reaches zone 1c while maximized and
    // toggles exactly once. Cleared at grab start (re-armed per grab), on
    // mouse-up, and when the grabbed layer vanishes.
    uint32_t chromeRestorePendingId_ = 0;
    // Resize grab: layer origin and DISPLAY size at grab time (logical
    // points; a fit-scaled surface is displayed smaller than its pixels).
    int chromeResizeX_ = 0;
    int chromeResizeY_ = 0;
    int chromeResizeW_ = 0;
    int chromeResizeH_ = 0;
    bool chromeEdgeLeft_ = false;
    bool chromeEdgeRight_ = false;
    bool chromeEdgeBottom_ = false;
    bool chromeEdgeTop_ = false;
    // Directional system cursors for chrome resize feedback, indexed by
    // CursorShape; built once in Init, freed with SDL in the destructor.
    SDL_Cursor* chromeCursors_[5] = {};
    CursorShape cursorShape_ = CursorShape::Arrow;

    // Maximize/restore (docs/39): pre-maximize rect per layer. Presence in
    // the map = currently maximized. Accessed only on the server loop thread
    // (SDL event handling + CleanupDisconnectedClients) — no lock of its own,
    // like the other chrome grab state above.
    struct MaxState { int x, y, surfW, surfH, dispW, dispH; };
    std::map<uint32_t, MaxState> preMaxRects_;
    // vplayer 전체화면(스펙 §2.1): preMaxRects_와 별개 맕 — maximize 글리프/
    // 재발행 경로와 얽히지 않게 하려는 룰링(형제 상태는 별도 소유). 같은
    // 스레드 접근 규약(preMaxRects_와 동일 — 락 없음).
    std::map<uint32_t, MaxState> preFsRects_;

    // docs/39 §8: last logical desktop size seen by UpdateOutputBounds, so a
    // SIZE_CHANGED can be told apart from a MOVED/DISPLAY_CHANGED (only a
    // real size change re-issues maximized layers). -1 = not seeded yet (the
    // first Init call only records the initial size).
    int lastDesktopW_ = -1;
    int lastDesktopH_ = -1;

    // [tmp] #96 입력 릴레이 분절 계측 (관측 전용 — Iron Law: 원인 확정 전 수리
    // 없음 승계): 입력 관문 3층(X11 종착 사건 → 서버 릴레이 → 클라 수취)을
    // 사건별로 갈라 센다. 소각 관문은 Run()의 [cpustat] 1초 창([input] 행
    // 인쇄) — 서버 [input] sent vs 클라 [cpustat] input 대차로 "서버 Send 이전
    // vs 클라 수취" 유실을 분절한다. 계측이 늘어난 자리: docs/78 [cpustat]
    // [tmp] 계열 원문 수형(JK_CPU_TRACE 게이트 — 평시 0비용 평가).
    struct InputGateCounters {
        long sdlMotion = 0, sdlBtnDown = 0, sdlBtnUp = 0, sdlWheel = 0;
        long sdlKeyDown = 0, sdlKeyUp = 0, sdlChar = 0, sdlTextEdit = 0;
        long sentMotion = 0, sentBtnDown = 0, sentBtnUp = 0, sentWheel = 0;
        long sentKeyDown = 0, sentKeyUp = 0, sentChar = 0;
        long btnNoClient = 0;   // 버튼 사건이 어떤 클라에도 릴레이되지 않고 귀환
        long keyNoClient = 0;   // 키/Char 사건의 포커스 클라 부재 귀환
    };
    InputGateCounters traceInputs_;

    // 설정 허브 KV (스펙 2026-09-18-settings-hub §2.2): state/settings.json의
    // 런타임 미러 — 부팅 로드(LoadSettingsKv), settings_set 쓰기.
    bool audioMasterMute_ = false;
    int audioMasterVolume_ = 80;      // 0..100
    int receiptRetentionDays_ = 0;    // 0 = 무기한(현재 관행 — 0은 set 불가)
    // text.font_path (docs/63 §4): 데스크탑 벡터 폰트 경로 — 기동 시
    // LoadSettingsKv가 채우고(settings.json "text"."font_path", 상한 300자),
    // settings_set이 쓴다. 적용 시점은 재시작(아틀라스는 Init에서 합성 —
    // JKTextAtlas::ResolveDesktopFontPath가 파일 원독).
    std::string textFontPath_;
    // text.font_fallback (docs/63 §6 2단계): 보조 폰트 체인 경로 — 빈 문자열 =
    // 미설정(체인 없음). text_font_path와 동일 수명(재시작 적용, 상한 300자).
    std::string textFontFallback_;
    // text.font_scale (docs/63 §6 Task 3): 셀 확대 배율(옵트인, 1.0–3.0) —
    // 문자열 float로 보관(에코 원본 보존). 기본 "1.0" = 비트맵 셀 픽셀동일.
    // 적용 시점은 재시작(CellMetrics()가 기동 시 settings.json을 직독).
    std::string textFontScale_ = "1.0";

    // In-process privileged shell (P1 ③): owns the launcher grid + desktop
    // background. Wired in Init, torn down in the destructor.
    std::unique_ptr<desktop::JKDesktopShell> shell_;
    desktop::JKDesktopShell::ShellHost shellHost_;   // 리사이즈 훅 재용(2026-11-03 스펙 §3)

    // 승인 배너 텍스처 캐시 (스펙 2026-09-19-app-tool-hub §5 1단): 컴포지트가
    // ~1kHz(Run 루프 SDL_Delay(1))로 도니 매 프레임마다 글리프를 DrawPixel로
    // 찍을 수 없다 — 배너 문자열당 한 번 레스터라이즈한 SDL 텍스처를 문자열
    // 키로 캐시하고, 그 프레임에 쓰인 키만 남긴다(해소 = 캐시 폐기, 별도 타이머
    // 없음). 서버 루프 스레드 전용(preMaxRects_ 동일 규약 — 락 없음).
    struct ApprovalBannerTex {
        SDL_Texture* tex = nullptr;
        int w = 0;
        int h = 0;
    };
    std::map<std::string, ApprovalBannerTex> approvalBannerTexs_;
    // 배너 래스터에 쓰는 비트맵 폰트 — 클라와 동일 HangulManager(assets/fonts
    // 의 hangul/english.fnt, SDL_GetBasePath 해석). 지연 생성(첫 배너 시점).
    std::unique_ptr<HangulManager> approvalFont_;
    // 승인 배너 벡터 글리프 (docs/63 Task 6): approvalFont_와 동일 지연 초기화
    // (서버 루프 스레드 전용 — 위 approvalBannerTexs_ 규약, 락 없음). KSSM 고정
    // fg(34,20,4) 단일이라 캐시 키는 글자당 1개. Init 실패 시 atlas는 살아 있되
    // IsLoaded()==false — SetTextAtlas 미장착으로 비트맵 폴백(재시도·로그 반복
    // 없음, 클라 크롬의 "Init 실패 = 비트맵 유지" 규약 동일).
    std::unique_ptr<JKTextAtlas> bannerAtlas_;
    // 배너 전용 글리프 텍스처 캐시. JKResourceCache의 등록 경로
    // (CreateImageFromRGBA — JKTextAtlas::EnsureGlyph의 유일 등록 길)와 소멸자
    // 플러시가 모두 캐시 소유 backend_에 의존한다 — nullptr이면 등록 자체가
    // 막혀 벡터 경로가 조용히 죽는다. 서버에는 JKApplication의 렌더 스레드
    // 백엔드 같은 영구 백엔드가 없어 renderer_ 위의 bannerBackend_를 준다.
    // 배너는 렌더 타깃에 동기 그리므로(렌더 스레드 플러시 캐댄스 없음) 업로드는
    // DrawGlyph의 즉시 FlushUploads 폴백(JKDC.cpp)이 처리한다.
    std::unique_ptr<JKResourceCache> bannerCache_;
    // renderer_ 위의 서버 측 영구 렌더 백엔드 — bannerCache_의 등록/플러시
    // 소유자. Init에서 renderer_ 생성 직후 채우고, Stop()에서 renderer_ 소멸
    // 전에 폐기한다(승인 배너 텍스처와 동일 소유 순서).
    std::unique_ptr<JKSDLRenderBackend> bannerBackend_;

    // 창 번호 오버레이 (#118 T1): 오버레이 활성 상태(2비트+시작틱 — Overlay
    // NumbersState, D2 10분 소멸/D5 갱신) + 배지 숫자 텍스처 캐시. approval
    // BannerTexs_와 동일 규약 승계 — 서버 루프 스레드 전용(락 없음 — Handle
    // AgentQuery 오버레이 훅 양쪽이 같은 스레드), 이번 프레임에 쓴 키만 남기는
    // 매 호출 수거(꺼짐 = 즉시 전부 해제).
    OverlayNumbersState overlayNumbers_;
    std::map<std::string, ApprovalBannerTex> badgeNumTexs_;
    // [2026-12-22] 창 크롬 제목 텍스트 캐시(레이어 id별) — ApprovalBannerTex
    // 규약과 별개 소유(제목·테마색·셀 메트릭이 바뀔 때만 재래스터).
    struct ChromeTitleTex {
        std::string title;
        SDL_Color color{0, 0, 0, 255};
        int engW = 0, cellH = 0, hanW = 0;
        SDL_Texture* tex = nullptr;
        int w = 0;
        int h = 0;
    };
    std::map<uint32_t, ChromeTitleTex> chromeTitleTexs_;

    // Throttle launcher icon double-clicks / rapid spawns to one per app per
    // 500 ms. Stores the last spawn time keyed by app name.
    std::unordered_map<std::string, std::chrono::steady_clock::time_point> lastSpawnTimes_;

    // client host subcommand target — "jkdesktop.exe" on win32, "jkdesktop"
    // on posix (both single-arg subcommand style).
#ifdef _WIN32
    std::string clientHostExe_ = "jkdesktop.exe";
#else
    std::string clientHostExe_ = "jkdesktop";   // posix build: same ELF, no .exe
#endif

    // Child process handles kept from SpawnProcess, keyed by pid, so a
    // disconnecting client can be classified as crashed (non-zero exit) vs
    // graceful (M2b app.crashed detection). void* avoids <windows.h>.
    std::unordered_map<unsigned long, void*> spawnedClients_;
    // 스폰 pid → SpawnProcess throttleKey(=앱 키). launch_app이 같은 앱의
    // 기존 창을 찾는 근거 — win32는 pid 일치, posix/Android는 Hello pid가
    // /bin/sh 자식일 수 있어 /proc/<pid>/cmdline의 --client/--jkx 인자도 본다.
    std::mutex spawnAppMutex_;
    std::unordered_map<unsigned long, std::string> spawnedAppByPid_;

    // 좀비 reaping 스윕 (docs/78 TX5 관측 — 죽은 클라 ppid=서버 defunct
    // 잔존) 게이트용: 마지막 스윕 시각. posix 전용 스윕 — win32는 프로세스
    // 핸들이 닫히면 커널이 사망 자원을 정리하므로 좀비라는 개념 자체가 없다.
    std::chrono::steady_clock::time_point lastReapSweep_ =
        std::chrono::steady_clock::time_point::min();

    // posix 자식 회수 스윕 — 주기마다 spawnedClients_의 모든 핸들에
    // GetExitCode(WNOHANG reap 내장)를 시도해 죽은 자식을 회수한다:
    // ① disconnect 정리 시 자식이 아직 살아 있으면 CloseHandleLike의 일발
    //   WNOHANG은 "아직 살아 있음"을 보고 지나가고, 이후 자식이 죽어도
    //   아무도 reap하지 않는다(defunct 잔존 — TX5 폰 관측).
    // ② 표 pid와 clients_의 Pid()가 어긋난 스폰(스폰 경유의 /bin/sh pid와
    //   클라 자체 pid 불일치 등)은 어디서도 회수 사각지대라 맵이 누수된다.
    // GetExitCode가 WNOHANG을 내장해 있으므로 살아 있는 자식에도 비용 0.
    void ReapSpawnedChildren();

    // 활동 게이트 (docs/78 CPU 소등 — 서버 Run 루프): 클라 메시지 1건 수필마다
    // 증가(ProcessClientMessage 선두). 클라 커밋·리사이즈·에이전트 등 서버측
    // 화면이 바뀔 수 있는 모든 원인은 여기로 흘러온다 — Run 루프는 이 티커
    // 변화+SDL 이벤트 때만 Composite하고, idle에선 1s 폴백 1회만.
    uint64_t workTick_ = 0;
};

} // namespace server
} // namespace jk

#endif // JKWINDOWSERVER_H
