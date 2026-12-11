#ifndef JKAPPLICATION_H
#define JKAPPLICATION_H

#include <JKWindow.h>
#include <JKMessageBus.h>
#include <JKAudioCommand.h>
#include <JKApplicationHost.h>
#include <JKHangulManager.h>
#include <JKDC.h>
#include <JKRenderBackend.h>
#include <JKResourceCache.h>
#include <JKWindowManager.h>
#include <SDL.h>
#include <memory>
#include <string>
#include <mutex>
#include <chrono>

namespace jk {

class JKRenderThread;
class JKTimerThread;
class JKAudioThread;
class JKTextAtlas;

// Single-process application host. Implements the JKApplicationHost services
// that controls and shared dialogs consume through g_jkAppHost; g_currentJKApp
// remains for the few JKApplication-specific accesses (e.g. the debug mouse
// log) and because main() owns one concrete instance.
class JKApplication : public JKApplicationHost {
public:
    JKApplication();
    virtual ~JKApplication();

    bool Init(const std::string& title, int width, int height);
    void Close();
    int Run();

    void SetMainWindow(std::unique_ptr<JKWindow> window);
    JKWindow* GetMainWindow() const;
    SDL_Window* GetSdlWindow() const { return sdlWindow_; }

    void SetModalWindow(JKWindow* window);
    JKWindow* GetModalWindow() const;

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

    // Legacy single timer interval. Prefer AddTimer/RemoveTimer for per-window
    // or per-control timers. SetTimerInterval configures the implicit global
    // timer (winId 0) for backward compatibility.
    void SetTimerInterval(uint32_t ms);

    // Register a repeating or one-shot timer. Returns a handle that can be passed
    // to RemoveTimer. When fired, a JKEventType::Timer event is posted with the
    // given winId as the target.
    uint64_t AddTimer(uint32_t winId, uint32_t intervalMs, bool repeat);
    void RemoveTimer(uint64_t handle);
    void RemoveTimersForWindow(uint32_t winId);

    // Post an audio command to the audio thread. Used by JKSoundManager.
    void PostAudioCommand(const AudioCommand& cmd);

    // Shared state accessors used by input thread / render thread.
    void SetLogicalSize(int w, int h);
    void GetLogicalSize(int& w, int& h) const;
    void GetScale(float& sx, float& sy) const;
    void GetLetterbox(int& x, int& y) const;

    // Debug mouse verification log (docs/68 W5). Platform-uniform: on
    // non-Windows the log is never opened, so this stays nullptr and every
    // consumer's existing null branch makes it a silent no-op.
    FILE* GetMouseLog() const { return mouseLog_; }

protected:
    virtual void OnInit();
    virtual void OnClose();
    virtual bool PreProcessMessage(const JKEvent& ev);
    virtual void RouteMessage(const JKEvent& ev);

    // Called on the application thread when a scene should be produced and sent
    // to the render thread. In Phase 1 this is a placeholder; Phase 1.5 adds
    // serialized render commands.
    virtual void ComposeScene();

    // P3 theme hot-swap (docs/52): after the 500ms theme.json mtime poll
    // detected a preset swap and mainWindow_->ApplyTheme() re-walked the
    // widget tree. Server-mode apps override for their own snapshots.
    virtual void OnThemeChanged() {}
    // [2026-12-12] 화면 배율 라이브 변경(settings.json text.font_scale 폴링).
    // 레거시 메트릭은 GetCellMetrics가 다음 호출부터 새 값 — 앱 캐시가 있으면
    // 여기서 갱신한다. 기본 무시.
    virtual void OnDisplayScaleChanged() {}

private:
    SDL_Window* sdlWindow_ = nullptr;

    std::unique_ptr<JKWindow> mainWindow_;
    std::unique_ptr<JKWindowManager> windowManager_;
    std::unique_ptr<JKMessageBus> messageBus_;
    JKDC dc_;
    std::unique_ptr<HangulManager> hangulManager_;
    std::unique_ptr<JKResourceCache> resourceCache_;
    // 데스크탑 벡터 폰트 (docs/63): dc_의 TextOut이 사용. 실패 시 비트맵 경로.
    std::unique_ptr<JKTextAtlas> textAtlas_;
    bool running_ = false;

    std::unique_ptr<JKRenderThread> renderThread_;
    std::unique_ptr<JKTimerThread> timerThread_;
    std::unique_ptr<JKAudioThread> audioThread_;

    // Shared mutable state protected by a single mutex.
    mutable std::mutex stateMutex_;
    int logicalWidth_ = 0;
    int logicalHeight_ = 0;
    float scaleX_ = 1.0f;
    float scaleY_ = 1.0f;
    int letterboxX_ = 0;
    int letterboxY_ = 0;

    // Legacy timer state passed to the timer thread.
    uint32_t legacyTimerWinId_ = 0;
    uint32_t legacyTimerInterval_ = 0;

    // Debug mouse verification log. nullptr unless the Win32-only open below
    // succeeded; consumers must null-check (all current ones do).
    FILE* mouseLog_ = nullptr;

    bool ProcessOneEvent(const JKEvent& ev);

    // Resolve mouse capture/hit-test and keyboard focus targets for an input event.
    void ApplyInputRouting(JKEvent& ev);
};

extern JKApplication* g_currentJKApp;

} // namespace jk

#endif // JKAPPLICATION_H
