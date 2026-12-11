#include <JKApplication.h>
#include <JKAudioThread.h>
#include <JKEvent.h>
#include <JKSDLAudioBackend.h>
#include <JKRenderThread.h>
#include <JKSDLRenderBackend.h>
#include <JKRenderCommandList.h>
#include <JKPlatform.h>
#include <JKSoundManager.h>
#include <JKTextAtlas.h>
#include <JKTimerThread.h>
#include <fs/JKFs.h>
#include <theme/JKTheme.h>
#include <chrono>
#include <cstdio>
#include <cstring>

namespace jk {

JKApplication* g_currentJKApp = nullptr;

JKApplicationHost* g_jkAppHost = nullptr;

JKApplication::JKApplication() : dc_(nullptr) {
    g_currentJKApp = this;
    g_jkAppHost = this;
    windowManager_ = std::make_unique<JKWindowManager>();
    messageBus_ = std::make_unique<JKMessageBus>();
}

JKApplication::~JKApplication() {
    Close();
    if (g_currentJKApp == this) g_currentJKApp = nullptr;
    if (g_jkAppHost == this) g_jkAppHost = nullptr;
}

bool JKApplication::Init(const std::string& title, int width, int height) {
    // 마우스 검증 로그 (마우스 수술 실측용): 하드코딩 C:\temp_jkwin_verify\
    // mouse.log 소각 (docs/68 W5) — exe-dir 기반 state\mouse_verify.log로.
    // 개방은 Win32 전용 (리눅스 3단계 유니폼화): 멤버/GetMouseLog()/소비부는
    // 무조건 컴파일되고 비-Win32에서는 mouseLog_가 nullptr로 남아 소비 무동작.
    // 원문 동작 계약 보존: state 디렉터리가 없으면 fopen이 실패하고 로그는
    // 조용히 건너뛴다(원문도 디렉터리 선존재 가정 + 실패 조용히 무시).
#ifdef _WIN32
    std::string mouseLogDir = jk::fs::GetExecutablePath();
    const size_t mouseCut = mouseLogDir.find_last_of("\\/");
    if (mouseCut != std::string::npos) mouseLogDir.resize(mouseCut + 1);
    mouseLog_ = std::fopen((mouseLogDir + "state\\mouse_verify.log").c_str(), "w");
#endif

    if (SDL_Init(SDL_INIT_VIDEO) < 0) {
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "JKENGINE Error",
            (std::string("SDL video init failed: ") + SDL_GetError()).c_str(), nullptr);
        return false;
    }

    // SDL drops the first click that activates an unfocused window by default
    // (focus-clickthrough). Single-process apps run without the window server
    // (which sets this hint at JKWindowServer.cpp), so without it the first
    // click on a toolbar button was silently swallowed — the user had to click
    // twice after switching away and back.
    SDL_SetHint(SDL_HINT_MOUSE_FOCUS_CLICKTHROUGH, "1");

    // Render thread owns the SDL window and renderer.
    renderThread_ = std::make_unique<JKRenderThread>();
    if (!renderThread_->Init(title, width, height)) {
        SDL_Quit();
        return false;
    }

    // Audio thread owns SDL_mixer and initializes its own SDL audio subsystem.
    audioThread_ = std::make_unique<JKAudioThread>();
    audioThread_->Start(messageBus_.get(), std::make_unique<SDLAudioBackend>());

    // Route JKSoundManager calls through the audio thread.
    {
        AudioCommand initCmd;
        initCmd.type = AudioCommand::Type::Init;
        PostAudioCommand(initCmd);

        auto& soundManager = JKSoundManager::GetInstance();
        soundManager.SetCommandMode(true);
        soundManager.Init();
    }

    // Launch the render thread. It will create the SDL window and renderer on
    // its own thread so that all SDL_Window/SDL_Renderer API calls stay on one
    // thread. WaitInit() blocks until creation is complete.
    renderThread_->Start(messageBus_.get());
    if (!renderThread_->WaitInit()) {
        std::fprintf(stderr, "JKApplication::Init: render thread failed to create window.\n");
        SDL_Quit();
        return false;
    }
    sdlWindow_ = renderThread_->GetWindow();

    // Initial logical size comes from the render thread's created window.
    renderThread_->GetLogicalSize(logicalWidth_, logicalHeight_);

    // Compute the initial DPI scale so the first mouse events are translated
    // with the correct scale factor.
    {
        int physW = 0, physH = 0;
        if (renderThread_->GetBackend()) {
            renderThread_->GetBackend()->GetOutputSize(physW, physH);
        }
        std::lock_guard<std::mutex> lock(stateMutex_);
        if (logicalWidth_ > 0 && logicalHeight_ > 0 && physW > 0 && physH > 0) {
            scaleX_ = physW / static_cast<float>(logicalWidth_);
            scaleY_ = physH / static_cast<float>(logicalHeight_);
        }
    }

    // Resource cache needs a render backend; use the render thread's backend.
    dc_ = JKDC(renderThread_->GetBackend());
    resourceCache_ = std::make_unique<jk::JKResourceCache>(renderThread_->GetBackend());
    renderThread_->SetResourceCache(resourceCache_.get());

    SDL_StartTextInput();

    hangulManager_ = std::make_unique<HangulManager>();
    if (hangulManager_->CreationError) {
        std::fprintf(stderr,
            "Warning: HangulManager font files missing; using built-in ASCII font.\n");
    }
    dc_.SetHangulManager(hangulManager_.get());
    HanMan = hangulManager_.get();
    resourceCache_->RegisterFont("default", hangulManager_.get());

    // 데스크탑 벡터 폰트 (docs/63 §2): 관문 교체 — 실패 시 비트맵 경로 그대로.
    // ResolveDesktopFontPath가 state\settings.json의 text.font_path 오버라이드를
    // 직접 읽으므로 서버 KV(textFontPath_)를 여기로 파이프할 필요가 없다.
    textAtlas_ = std::make_unique<JKTextAtlas>();
    // 셀 메트릭 진실원 (docs/63 §6 text.font_scale) — 기본은 DefaultFontScale
    // (Win 1.0 = {8,16,16} 픽셀동일 승계, posix 1.5 = {12,24,24} — 스펙
    // 2026-10-09-phone-text-scale). 설정 반영은 재시작 옵트인.
    const jk::text::CellMetrics m = jk::text::GetCellMetrics();
    const std::string fontPath = jk::text::ResolveDesktopFontPath();
    if (!fontPath.empty() && textAtlas_->Init(fontPath, m.engW, m.cellH, m.hanW)) {
        dc_.SetTextAtlas(textAtlas_.get(), resourceCache_.get());
        // 보조 폰트 체인 (docs/63 §6 2단계): 미설정(빈)이면 체인 없음 — 1차만.
        // Init 실패는 경고 1줄, 체인 없이 계속(치명 아님).
        const std::string fbPath = jk::text::ResolveDesktopFallbackPath();
        if (!fbPath.empty() && !textAtlas_->InitFallback(fbPath)) {
            std::fprintf(stderr,
                "Warning: fallback font init failed (%s); glyph chain "
                "disabled.\n",
                fbPath.c_str());
        }
    } else if (fontPath.empty()) {
        std::fprintf(stderr,
            "Warning: no vector font configured (text.font_path empty); "
            "staying on bitmap glyphs.\n");
    } else {
        std::fprintf(stderr,
            "Warning: vector font init failed (%s); staying on bitmap glyphs.\n",
            fontPath.c_str());
    }

    if (!mainWindow_) {
        mainWindow_ = std::make_unique<JKWindow>(title);
    }

    // Start the timer thread before OnInit() so apps can configure timers
    // during initialization. Events posted before the main loop starts are
    // simply drained once Run() begins.
    timerThread_ = std::make_unique<JKTimerThread>();
    timerThread_->Start(messageBus_.get());

    OnInit();

    // In single-window mode mainWindow fills the logical window size.
    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        mainWindow_->SetWindowRect(JKRect{ 0, 0, logicalWidth_, logicalHeight_ });
    }

    windowManager_->SetMainWindow(mainWindow_.get());
    windowManager_->SetInputWindow(mainWindow_.get());

    mainWindow_->Init();
    mainWindow_->Setup();
    mainWindow_->Open();
    mainWindow_->FocusFirstChild();

    running_ = true;
    return true;
}

void JKApplication::Close() {
    running_ = false;

    if (timerThread_) {
        timerThread_->Stop();
        timerThread_.reset();
    }

    if (audioThread_) {
        AudioCommand cmd;
        cmd.type = AudioCommand::Type::Quit;
        PostAudioCommand(cmd);
        audioThread_->Stop();
        audioThread_.reset();
    }

    if (renderThread_) {
        renderThread_->Stop();
        renderThread_.reset();
    }

    OnClose();
    if (mainWindow_) {
        mainWindow_->Close();
    }

    hangulManager_.reset();
    HanMan = nullptr;
    textAtlas_.reset();
    resourceCache_.reset();

    SDL_Quit();
    running_ = false;
}

int JKApplication::Run() {
    if (!running_ || !sdlWindow_ || !mainWindow_) {
        return 1;
    }

    // The render thread owns SDL and pumps events; this thread only drains
    // the translated input/timer events from the bus and composes frames.
    while (running_) {
        // Drain timer channel.
        JKMessageBus::Payload timerPayload;
        while (messageBus_->Pop(JKMessageBus::Channel::Timer, timerPayload)) {
            if (!ProcessOneEvent(timerPayload.event)) {
                running_ = false;
                break;
            }
        }
        if (!running_) break;

        // Drain input channel. SizeChanged/DpiChanged come from the render
        // thread and must be applied immediately: during a cross-monitor move
        // the logical size and physical scale can change and hit-testing / the
        // main-window rectangle must stay in sync with SDL. A 200ms debounce
        // here left a stale rectangle that broke mouse input and redrawing.
        JKMessageBus::Payload inputPayload;
        while (messageBus_->Pop(JKMessageBus::Channel::Input, inputPayload)) {
            const auto evType = inputPayload.event.type;
            if (evType == JKEventType::SizeChanged || evType == JKEventType::DpiChanged) {
                // Apply immediately; no debounce for the state used by input.
                if (!ProcessOneEvent(inputPayload.event)) {
                    running_ = false;
                    break;
                }
                continue;
            }
            if (!ProcessOneEvent(inputPayload.event)) {
                running_ = false;
                break;
            }
        }
        if (!running_) break;

        // Cleanup closed child windows.
        if (mainWindow_) {
            mainWindow_->RemoveClosedChildren();
        }

        // P3 theme hot-swap (docs/52): same 500ms poll as the client host.
        // In the server process the theme_set tool already swapped in-place;
        // this covers manual theme.json edits between restarts.
        {
            static auto s_themeLast = std::chrono::steady_clock::now();
            const auto now = std::chrono::steady_clock::now();
            if (now - s_themeLast >= std::chrono::milliseconds(500)) {
                s_themeLast = now;
                if (jk::theme::PollPresetFile()) {
                    if (mainWindow_) mainWindow_->ApplyTheme();
                    OnThemeChanged();
                }
            }
        }

        // [2026-12-12] 화면 배율 라이브 — 재시작 없이 셀 메트릭/크롬 갱신.
        // 이 루프(서버·단일 프로세스 앱)는 ImGui가 없어 폰트 훅 불요 — 다음
        // 그리기부터 GetCellMetrics가 새 배율을 낸다.
        {
            static auto s_displayLast = std::chrono::steady_clock::now();
            const auto now = std::chrono::steady_clock::now();
            if (now - s_displayLast >= std::chrono::milliseconds(500)) {
                s_displayLast = now;
                if (jk::text::PollDisplayScaleFile()) {
                    if (mainWindow_) mainWindow_->Invalidate();
                    OnDisplayScaleChanged();
                }
            }
        }

        // Compose scene and send to render thread.
        ComposeScene();

        SDL_Delay(1);
    }

    return 0;
}

bool JKApplication::ProcessOneEvent(const JKEvent& ev) {
    if (ev.type == JKEventType::Quit) {
        return false;
    }

    if (ev.type == JKEventType::SizeChanged) {
        // Ignore zero-size events; they occasionally appear during window
        // creation or rapid monitor changes and would collapse hit-testing.
        if (ev.x <= 0 || ev.y <= 0) {
            if (mouseLog_) {
                std::fprintf(mouseLog_,
                    "[SizeChanged] ignored zero/bogus size %dx%d\n", ev.x, ev.y);
                std::fflush(mouseLog_);
            }
            return true;
        }
        // Update shared logical size used by input translation.
        {
            std::lock_guard<std::mutex> lock(stateMutex_);
            logicalWidth_ = ev.x;
            logicalHeight_ = ev.y;
        }
        // Keep the main window aligned with the SDL window's logical size so
        // the desktop background and child windows fill the output correctly
        // after a cross-monitor move or resize.
        if (mainWindow_) {
            mainWindow_->SetWindowRect(JKRect{ 0, 0, ev.x, ev.y });
            mainWindow_->Invalidate();
        }
        if (mouseLog_) {
            std::fprintf(mouseLog_,
                "[SizeChanged] logical=%dx%d mainRect=(%d,%d %dx%d)\n",
                ev.x, ev.y,
                mainWindow_ ? mainWindow_->GetRect().x : 0,
                mainWindow_ ? mainWindow_->GetRect().y : 0,
                mainWindow_ ? mainWindow_->GetRect().w : 0,
                mainWindow_ ? mainWindow_->GetRect().h : 0);
            std::fflush(mouseLog_);
        }
    }

    if (ev.type == JKEventType::DpiChanged) {
        // The render thread reports the physical output size. Recompute the
        // logical-to-physical scale used by mouse coordinate translation.
        std::lock_guard<std::mutex> lock(stateMutex_);
        if (logicalWidth_ > 0 && logicalHeight_ > 0) {
            scaleX_ = ev.x / static_cast<float>(logicalWidth_);
            scaleY_ = ev.y / static_cast<float>(logicalHeight_);
        }
        letterboxX_ = 0;
        letterboxY_ = 0;
        if (mouseLog_) {
            std::fprintf(mouseLog_,
                "[DpiChanged] physical=%dx%d logical=%dx%d scale=(%.3f,%.3f)\n",
                ev.x, ev.y, logicalWidth_, logicalHeight_, scaleX_, scaleY_);
            std::fflush(mouseLog_);
        }
    }

    if (!PreProcessMessage(ev)) {
        return false;
    }

    JKEvent routedEv = ev;
    ApplyInputRouting(routedEv);

    if (routedEv.type == JKEventType::KeyDown && routedEv.keyCode == SDLK_TAB) {
        JKWindow* active = windowManager_->GetKeyboardTargetWindow();
        bool shift = (SDL_GetModState() & KMOD_SHIFT) != 0;
        if (active) {
            if (shift) active->FocusPrevChild();
            else       active->FocusNextChild();
        }
        return true;
    }

    RouteMessage(routedEv);
    return true;
}

void JKApplication::SetMainWindow(std::unique_ptr<JKWindow> window) {
    mainWindow_ = std::move(window);
}

JKWindow* JKApplication::GetMainWindow() const {
    return mainWindow_.get();
}

void JKApplication::SetModalWindow(JKWindow* window) {
    windowManager_->SetModalWindow(window);
}

JKWindow* JKApplication::GetModalWindow() const {
    return windowManager_ ? windowManager_->GetModalWindow() : nullptr;
}

void JKApplication::SetCapture(JKControl* control) {
    windowManager_->SetCapture(control);
}

void JKApplication::ReleaseCapture() {
    windowManager_->ReleaseCapture();
}

JKControl* JKApplication::GetCapture() const {
    return windowManager_ ? windowManager_->GetCapture() : nullptr;
}

void JKApplication::SetInputWindow(JKWindow* window) {
    windowManager_->SetInputWindow(window);
}

JKWindow* JKApplication::GetInputWindow() const {
    return windowManager_ ? windowManager_->GetInputWindow() : nullptr;
}

void JKApplication::SetTimerInterval(uint32_t ms) {
    legacyTimerInterval_ = ms;
    if (timerThread_) {
        if (ms == 0) {
            timerThread_->ClearLegacyTimer();
        } else {
            timerThread_->SetLegacyTimer(
                mainWindow_ ? mainWindow_->GetWinId() : 0, ms);
        }
    }
}

uint64_t JKApplication::AddTimer(uint32_t winId, uint32_t intervalMs, bool repeat) {
    if (timerThread_) {
        return timerThread_->AddTimer(winId, intervalMs, repeat);
    }
    return 0;
}

void JKApplication::RemoveTimer(uint64_t handle) {
    if (timerThread_) timerThread_->RemoveTimer(handle);
}

void JKApplication::RemoveTimersForWindow(uint32_t winId) {
    if (timerThread_) timerThread_->RemoveTimersForWindow(winId);
}

void JKApplication::PostAudioCommand(const AudioCommand& cmd) {
    if (!messageBus_) return;
    std::vector<uint8_t> data(sizeof(AudioCommand));
    std::memcpy(data.data(), &cmd, sizeof(AudioCommand));
    messageBus_->Push(JKMessageBus::Channel::Audio,
        JKMessageBus::Payload(static_cast<uint32_t>(cmd.type), std::move(data)));
}

JKControl* JKApplication::FindControlById(uint32_t winId) {
    return windowManager_->FindControlById(winId);
}

JKControl* JKApplication::FindControlByControlId(uint16_t controlId) {
    return windowManager_->FindControlByControlId(controlId);
}

JKWindow* JKApplication::FindWindowById(uint32_t winId) {
    return windowManager_->FindWindowById(winId);
}

void JKApplication::OnInit() {
}

void JKApplication::OnClose() {
}

void JKApplication::ComposeScene() {
    if (!mainWindow_ || !renderThread_ || !messageBus_) {
        return;
    }

    // Capture the window hierarchy into a serialized render command list on the
    // application thread. The render thread will replay these commands on the
    // real SDL backend.
    auto cmdList = std::make_unique<JKRenderCommandList>();
    JKDC dc(cmdList.get());
    dc.SetHangulManager(hangulManager_.get());
    // 결선 수리 (T2 — 클라 ComposeScene과 동형 죽은 배선: 스펙 2026-10-09-
    // phone-text-scale, T1 원장 §결선 지점 1·컨트롤러 룰링 둘 다 수리): 실제
    // 그리기 dc는 이 지역 인스턴스 — Init의 dc_.SetTextAtlas(:138)는 그리기에
    // 쓰이지 않는 죽은 배선이었다. 같은 가드로 결선. flush는 렌더 스레드가
    // replay 전에 한다(JKRenderThread) — EnsureGlyph가 compose 중 만든 pending
    // 은 다음 프레임에 실사용: 첫 프레임 blit은 조용한 no-op, 프레임 2부터 벡터
    // (컨트롤러 룰링: 1프레임 ≤16ms 블랭크 글리프 수용 — fail-safe 자기 수복).
    if (textAtlas_ && textAtlas_->IsLoaded() && resourceCache_) {
        dc.SetTextAtlas(textAtlas_.get(), resourceCache_.get());
    }

    // Desktop background.
    dc.SetColor(jk::theme::current().appClearBg.r,
                jk::theme::current().appClearBg.g,
                jk::theme::current().appClearBg.b, 255);
    dc.Clear();

    // Paint the main window tree and any modal window on top.
    mainWindow_->PaintWindow(dc);
    mainWindow_->PaintClient(dc);

    JKWindow* modal = GetModalWindow();
    if (modal) {
        modal->PaintWindow(dc);
        modal->PaintClient(dc);
    }

    // We are doing a full-frame capture, so discard accumulated dirty regions
    // to keep the vector from growing unbounded.
    mainWindow_->ClearDirtyRects();
    if (modal) {
        modal->ClearDirtyRects();
    }

    auto sceneData = cmdList->Serialize();
    messageBus_->Push(JKMessageBus::Channel::Render,
        JKMessageBus::Payload(1, std::move(sceneData)));
}

bool JKApplication::PreProcessMessage(const JKEvent& ev) {
    (void)ev;
    return true;
}

void JKApplication::RouteMessage(const JKEvent& ev) {
    JKWindow* targetWindow = mainWindow_.get();
    JKControl* targetControl = nullptr;

    JKWindow* modal = windowManager_->GetModalWindow();
    if (modal) {
        targetWindow = modal;
    } else if (ev.winId != 0) {
        targetWindow = windowManager_->FindWindowById(ev.winId);
        if (!targetWindow) targetWindow = mainWindow_.get();
    } else if (ev.targetId != 0) {
        targetControl = windowManager_->FindControlById(ev.targetId);
        if (!targetControl) {
            targetWindow = windowManager_->FindWindowById(ev.targetId);
            if (!targetWindow) targetWindow = mainWindow_.get();
        }
    }

    if (targetControl) {
        targetControl->RespondMessage(ev);
        return;
    }

    if (ev.controlId != 0 && targetWindow) {
        targetControl = targetWindow->FindControlByControlId(ev.controlId);
        if (targetControl) {
            targetControl->RespondMessage(ev);
            return;
        }
    }

    if (targetWindow) {
        targetWindow->RespondMessage(ev);
    }
}

void JKApplication::ApplyInputRouting(JKEvent& ev) {
    if (!mainWindow_ || !windowManager_) {
        return;
    }

    if (ev.type == JKEventType::MouseMove ||
        ev.type == JKEventType::MouseDown ||
        ev.type == JKEventType::MouseUp) {
        JKControl* capture = windowManager_->GetCapture();
        if (capture &&
            (ev.type == JKEventType::MouseMove || ev.type == JKEventType::MouseUp)) {
            ev.targetId = capture->GetWinId();
            ev.winId = ev.targetId;
            ev.controlId = capture->GetControlId();
            return;
        }

        if (ev.type == JKEventType::MouseDown && capture) {
            windowManager_->ReleaseCapture();
        }

        JKWindow* active = windowManager_->GetMouseTargetWindow();
        if (active) {
            JKControl* target = active->HitTest(ev.x, ev.y);
            ev.targetId = target ? target->GetWinId() : active->GetWinId();
            ev.winId = ev.targetId;
            ev.controlId = target ? target->GetControlId() : 0;

            if (mouseLog_) {
                std::fprintf(mouseLog_,
                    "[Route] type=%d logical=(%d,%d) target=%u ctrl=%u active='%s'\n",
                    static_cast<int>(ev.type), ev.x, ev.y,
                    ev.targetId, ev.controlId,
                    active->GetTitle().c_str());
                std::fflush(mouseLog_);
            }
        }
    } else if (ev.type == JKEventType::KeyDown ||
               ev.type == JKEventType::KeyUp ||
               ev.type == JKEventType::Char ||
               ev.type == JKEventType::TextEditing) {
        JKWindow* active = windowManager_->GetKeyboardTargetWindow();
        if (active) {
            ev.targetId = active->GetWinId();
            ev.winId = ev.targetId;
        }
    }
}

void JKApplication::SetLogicalSize(int w, int h) {
    std::lock_guard<std::mutex> lock(stateMutex_);
    logicalWidth_ = w;
    logicalHeight_ = h;
}

void JKApplication::GetLogicalSize(int& w, int& h) const {
    std::lock_guard<std::mutex> lock(stateMutex_);
    w = logicalWidth_;
    h = logicalHeight_;
}

void JKApplication::GetScale(float& sx, float& sy) const {
    std::lock_guard<std::mutex> lock(stateMutex_);
    sx = scaleX_;
    sy = scaleY_;
}

void JKApplication::GetLetterbox(int& x, int& y) const {
    std::lock_guard<std::mutex> lock(stateMutex_);
    x = letterboxX_;
    y = letterboxY_;
}

} // namespace jk
