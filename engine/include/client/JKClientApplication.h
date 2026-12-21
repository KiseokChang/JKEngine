#ifndef JKCLIENTAPPLICATION_H
#define JKCLIENTAPPLICATION_H

#include <JKWindow.h>
#include <JKMessageBus.h>
#include <JKAudioCommand.h>
#include <JKApplicationHost.h>
#include <JKHangulManager.h>
#include <JKDC.h>
#include <JKRenderBackend.h>
#include <JKSDLRenderBackend.h>
#include <JKResourceCache.h>
#include <JKWindowManager.h>
#include <client/JKClientSurface.h>
#include <SDL.h>
#include <memory>
#include <string>
#include <mutex>
#include <chrono>

namespace jk {

class JKTimerThread;
class JKAudioThread;
class JKTextAtlas;

// 앱별 스톨 단계 진단도 같은 <exeDir>/uistall.log에 남긴다. 평소엔 호출하지
// 않고, 총 overlay 시간이 임계치를 넘을 때만 단계별 분해를 기록한다.
void UiStallReport(const char* fmt, ...);

// Client-side application that renders into a server-managed surface instead of
// owning a visible SDL window. A hidden SDL window + renderer is used locally
// so that JKDC and the resource cache can upload textures and render to an
// off-screen target, whose pixels are then copied to shared memory and
// committed to the window server.
//
// It is a JKApplicationHost (NOT a JKApplication — a client must not own the
// SDL video/audio threads the single-process host owns), so controls and
// shared dialogs reach its services through g_jkAppHost exactly like they
// reach JKApplication in single-process mode.
class JKClientApplication : public JKApplicationHost {
public:
    JKClientApplication();
    virtual ~JKClientApplication();

    // Connect to the server at `pipeName` and request a surface of the given
    // logical size. Returns false if any step fails.
    bool Init(const std::string& title, int width, int height,
              const std::string& pipeName);

    void Close();
    int Run();

    void SetMainWindow(std::unique_ptr<JKWindow> window);
    JKWindow* GetMainWindow() const;

    void SetModalWindow(JKWindow* window);
    JKWindow* GetModalWindow() const;

    // JKApplicationHost: IME composition targets the hidden renderer window.
    SDL_Window* GetSdlWindow() const { return hiddenWindow_; }

    void SetCapture(JKControl* control);
    void ReleaseCapture();
    JKControl* GetCapture() const;

    void SetInputWindow(JKWindow* window);
    JKWindow* GetInputWindow() const;

    JKControl* FindControlById(uint32_t winId);
    JKControl* FindControlByControlId(uint16_t controlId);
    JKWindow*  FindWindowById(uint32_t winId);

    JKResourceCache* GetResourceCache() const { return resourceCache_.get(); }
    JKWindowManager* GetWindowManager() const { return windowManager_.get(); }
    // r30 표면 렌더러 — 클라 앱의 SDL 텍스처 자원이 쓰는 것과 동일한 렌더러
    // [자식 텍스처 렌더기(트레이·라벨) = MiniTextTexture가 이 렌더러로 대상
    // 텍스처를 생성한다].
    SDL_Renderer* GetSurfaceRenderer() const { return hiddenRenderer_; }

    void SetTimerInterval(uint32_t ms);
    uint64_t AddTimer(uint32_t winId, uint32_t intervalMs, bool repeat);
    void RemoveTimer(uint64_t handle);
    void RemoveTimersForWindow(uint32_t winId);

    // Stop the run loop cleanly (Exit buttons in client apps): Run() returns,
    // Close() disconnects the surface and the server removes the layer.
    void RequestQuit() { running_ = false; }

    void PostAudioCommand(const AudioCommand& cmd);

    void SetLogicalSize(int w, int h);
    void GetLogicalSize(int& w, int& h) const;
    void GetScale(float& sx, float& sy) const;
    void GetLetterbox(int& x, int& y) const;

protected:
    // Server-surface handle for privileged client protocols (e.g. the shell
    // role: SendShellRegister / GetWindowList / SendWindowActivate).
    jk::client::JKClientSurface* Surface() { return surface_.get(); }

    virtual void OnInit() {}
    virtual void OnClose() {}
    virtual bool PreProcessMessage(const JKEvent& ev);
    virtual void RouteMessage(const JKEvent& ev);
    virtual void ComposeScene();
    // Overlay hook (docs/23 §5.2-4): called inside RenderAndCommit after the
    // scene replay, while the off-screen target texture is bound at 1:1 scale
    // and before SDL_RenderReadPixels. Default: nothing.
    virtual void RenderOverlay(SDL_Renderer* renderer, int w, int h) { (void)renderer; (void)w; (void)h; }

    // Run-loop hooks (docs/22 §5.3): OnIdle runs every loop iteration before
    // the frame gate — apps pump background sources there (terminal ConPTY).
    // 활동 게이트 (docs/78 폰 실측 CPU 소등 — 계약 변경): Run 루프는 이번
    // 이터레이션에 버스 활동(타이머/입력/에이전트/툴콜/테마)이 있었거나
    // IsFrameDirty()==true 때만 RenderAndCommit한다. 기본값 false — 이벤트
    // 구동 네이티브 앱(태스크바 등)은 idle에서 1fps 폴백(최악 1s 지연 상한)
    // 로 조용한다. 연속 애니메이션 앱은 (a) setInterval 타이머로 activity를
    // 만들거나 (b) IsFrameDirty를 오버라이드한다. 폰 SW 렌더러에서 readback
    // 동기 비용(~14ms)×60fps가 풀코어를 점유했던 원장. OnFrameCommitted runs
    // after a render+commit so apps can clear dirty state.
    virtual void OnIdle() {}
    virtual bool IsFrameDirty() const { return false; }
    virtual void OnFrameCommitted() {}
    // P3 theme hot-swap (docs/52): called after the 500ms theme.json mtime
    // poll detected a preset swap and the widget tree was re-walked
    // (mainWindow_->ApplyTheme() in Run). Base: nothing — ImGui palette
    // snapshots and app-owned caches (terminal SetTheme) re-apply here.
    // The base class does not link imgui, so ImGui apps override and call
    // jk::theme::ApplyImGuiTheme() themselves.
    virtual void OnThemeChanged() {}
    // [2026-12-12] 화면 배율 라이브 변경(settings.json text.font_scale 폴링).
    // ImGui 폰트/스타일 훅은 코어가 약한 심볼로 이미 호출했다 — 앱은 자체
    // 캐시·레이아웃이 있으면 여기서 갱신한다. 기본 무시.
    virtual void OnDisplayScaleChanged() {}
    // 설정 허브(스펙 2026-09-18-settings-hub §2.3): 코어가 에이전트 이벤트의
    // 유일 소비자(단일 펌프 — 이중 드레인 경쟁 봉쇄)이고, 앱은 이 훅으로
    // 받는다. 기본 구현은 무시(이벤트 소실 무해). audio.master는 코어가
    // 직접 JKSoundManager 마스터 게인에 적용하고 훅도 함께 부른다(관심 앱은
    // 니들로 거른다 — vplayer fullscreen 미러).
    virtual void OnAgentEvent(const std::string& /*eventJson*/) {}
    // 앱 도구 허브 (스펙 2026-09-19-app-tool-hub §8.2): 코어 펌프가
    // PollToolCall로 모아 이 훅으로 전달한다(settings-hub §2.3 단일 펌프 이관
    // 선례). resultJson에 결과 객체(실패 시 {"error":...})를 담고 ok를
    // 돌려주면 코어가 SendAgentToolResult까지 처리한다 — 앱은 reqId를
    // 만지지 않는다. 기본 구현은 unsupported 에러.
    virtual bool OnAgentToolCall(const std::string& tool,
                                 const std::string& argsJson,
                                 std::string& resultJson);
    // TAB drives the child focus cycle in most apps; the terminal consumes it
    // as data instead.
    virtual bool WantsTabFocusCycle() const { return true; }
    // ComposeScene clears the surface to opaque grey every frame. Apps that
    // need the desktop to show through their window (the docs/35 rubber-band
    // capture overlay dims the screen with per-pixel alpha) opt out here:
    // the clear becomes (0,0,0,0) and the surface keeps its alpha channel.
    virtual bool WantsTransparentSurface() const { return false; }

private:
    SDL_Window* hiddenWindow_ = nullptr;
    SDL_Renderer* hiddenRenderer_ = nullptr;
    std::unique_ptr<JKSDLRenderBackend> renderBackend_;

    std::unique_ptr<jk::client::JKClientSurface> surface_;

    std::unique_ptr<JKWindow> mainWindow_;
    std::unique_ptr<JKWindowManager> windowManager_;
    std::unique_ptr<JKMessageBus> messageBus_;
    JKDC dc_;
    std::unique_ptr<HangulManager> hangulManager_;
    std::unique_ptr<JKResourceCache> resourceCache_;
    // 데스크탑 벡터 폰트 (docs/63): dc_의 TextOut이 사용. 실패 시 비트맵 경로.
    std::unique_ptr<JKTextAtlas> textAtlas_;
    bool running_ = false;
    // [2026-12-21] 창 크기 변경(최대화/리사이즈) 후 최소 1프레임 강제 렌더 —
    // 새 공유 메모리 표면은 첫 커밋 전까지 비어 있고 Android는 렌더러 재생성
    // 까지 동반한다(사용자 "최대화=빈 화면" 재발 방지 구조선).
    bool forceRender_ = false;

    std::unique_ptr<JKTimerThread> timerThread_;

    mutable std::mutex stateMutex_;
    int logicalWidth_ = 0;
    int logicalHeight_ = 0;
    float scaleX_ = 1.0f;
    float scaleY_ = 1.0f;
    int letterboxX_ = 0;
    int letterboxY_ = 0;

    uint32_t legacyTimerWinId_ = 0;
    uint32_t legacyTimerInterval_ = 0;

    std::vector<uint8_t> pixelBuffer_;
    std::vector<uint8_t> pendingScene_;

    JKRenderBackend::TextureHandle targetTexture_ = JKRenderBackend::InvalidTexture;
    int targetW_ = 0;
    int targetH_ = 0;

    bool CreateHiddenRenderer(const std::string& title, int width, int height);
    void DestroyHiddenRenderer();
    bool ProcessOneEvent(const JKEvent& ev);
    void ApplyInputRouting(JKEvent& ev);
    int DrainTimerChannel();   // 소비 이벤트 수 반환 — 배송 기록(계측)이지 활동 마킹이 아니다 (#89 T1; client/JKActivityGate.h 계약)
    int DrainInputChannel();   // 소비 이벤트 수 반환 — 활동 게이트 (docs/78 CPU 소등)
    void RenderAndCommit();
};

} // namespace jk

#endif // JKCLIENTAPPLICATION_H
