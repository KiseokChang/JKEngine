#ifndef JKEVENT_H
#define JKEVENT_H

#include <JKTypes.h>
#include <stdint.h>

namespace jk {

enum class JKEventType : uint16_t {
    None,
    Quit,
    MouseMove,
    MouseDown,
    MouseUp,
    MouseWheel,
    KeyDown,
    KeyUp,
    Char,
    TextEditing,
    // Server-polled OS IME conversion-mode change (option = JKPlatform::ImeMode).
    // 한/영 key never reaches SDL (docs/61 §16) — the state change is the signal.
    ImeChanged,
    // Low-level hook observed a physical 한/영 toggle key (docs/61 §16.1).
    ImeToggle,
    // Low-level hook observed a physical 한자 키 (LANG2/VK_HANJA, docs/66 —
    // O1 한자 변환 진입). The OS IME swallows this key too (docs/61:313).
    // option unused.
    ImeHanja,
    Paint,
    Timer,
    Command,
    SizeChanged,
    DpiChanged,
    // Shell protocol (docs/28): the server pushed a new window-list snapshot
    // to this shell client. Fetch it with JKClientSurface::GetWindowList.
    WindowListChanged,
    // Agent channel (M2a): the server pushed an AgentReply or AgentEvent on
    // the window connection. Pull with PollAgentReply / DrainAgentEvents.
    AgentReply,
    User,
    // Media index (스펙 2026-11-28-media-index-gallery-design §4.4): 서버가
    // MediaReply/MediaEvent/MediaThumbReady를 밀어 넣었다. 각각
    // PollMediaReply / DrainMediaEvents / PollMediaThumbReady로 가져온다.
    // append-only — User 뒤에 붙여 기존 값의 번호를 바꾸지 않는다(docs/65).
    MediaReply,
    MediaThumbReady
};

struct JKEvent {
    JKEventType type = JKEventType::None;
    uint32_t    targetId = 0;   // Target window/control composite id (legacy; prefer winId+controlId).
    uint32_t    winId = 0;      // Target window id.
    uint16_t    controlId = 0;  // Target control id within the window.
    int32_t     x = 0;
    int32_t     y = 0;
    int32_t     dx = 0;
    int32_t     dy = 0;
    uint32_t    keyCode = 0;
    uint32_t    detail = 0;
    uint32_t    option = 0;
    int32_t     editStart = 0;
    int32_t     editLength = 0;
    char        text[64] = {};
};

JKEvent TranslateSDLEvent(const SDL_Event& sdl);

} // namespace jk

#endif // JKEVENT_H
