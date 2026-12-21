#include <JKWindow.h>
#include <JKApplication.h>
#include <JKChromeMetrics.h>
#include <JKHangulUtil.h>
#include <JKTextAtlas.h>

#include "theme/JKTheme.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace jk {

namespace {

void CollectFocusableControls(JKControl* root, std::vector<JKControl*>& out) {
    if (!root || !root->IsVisible()) return;
    if (root->IsFocusable()) out.push_back(root);
    for (const auto& child : root->GetChildren()) {
        CollectFocusableControls(child.get(), out);
    }
}

// Chrome title for the legacy KSSM bitmap font. Utf8ToKssm returns {} for
// invalid UTF-8 (MultiByteToWideChar MB_ERR_INVALID_CHARS gate) — legacy
// single-process windows may hold already-KSSM titles, and double conversion
// would render an EMPTY title, so an empty conversion of a non-empty input
// falls back to the raw string.
std::string LegacyFontTitle(const std::string& utf8) {
    if (utf8.empty()) return utf8;
    const std::string kssm = jk::Utf8ToKssm(utf8.c_str());
    return kssm.empty() ? utf8 : kssm;
}

} // anonymous namespace

JKWindow::JKWindow() = default;

JKWindow::JKWindow(const std::string& title) : title_(title) {
}

void JKWindow::SetTitle(const std::string& title) {
    title_ = title;
}

const std::string& JKWindow::GetTitle() const {
    return title_;
}

void JKWindow::OnRectChanged(const JKRect& rect) {
    // JKControl::SetRect은 padding을 기반으로 clientRect_를 계산하지만,
    // JKWindow는 테두리/타이틀 크기를 유지한 클라이언트 영역을 직접 계산한다.
    // 셀 메트릭 진실원 (docs/63 §6) — 기본은 DefaultFontScale(Win 1.0 =
    // {8,16,16}, posix 1.5 = {12,24,24}).
    // [docs/109 §3] 크롬 기하 단일원(JKChromeMetrics.h) — 서버 페인트·히트테스트와 같은 상수.
    constexpr int32_t kBorder = jk::chrome::kBorder;
    // 타이틀 밴드 높이 (T3 — 스펙 2026-10-09-phone-text-scale 결정 1): 고정
    // 24 상수 → 셀 메트릭 연동 순수 산식으로 승격. s=1.0에서 정확히 24 등호
    // (Windows 창 타이틀 픽셀동일), posix 기본 1.5(cellH=24)에서는 32 —
    // 1.5 셀 타이틀 글리프가 밴드에 클립되지 않는다(사용자 관측 "밴드가
    // 좁다"의 수리). 서버 크롬 히트테스트 존도 같은 산식을 소비한다
    // (server/JKCompositor.h "MUST stay in sync" 계약).
    const int32_t kTitle = jk::chrome::TitleHeight();
    JKRect client;
    if (HasAttrFlag(WA_CHROMELESS)) {
        // 크롬 없는 창: 클라이언트 영역이 전체 rect.
        client.x = 0;
        client.y = 0;
        client.w = rect.w;
        client.h = rect.h;
    } else {
        client.x = kBorder;
        client.y = kTitle;
        client.w = rect.w - kBorder * 2;
        if (client.w < 0) client.w = 0;
        client.h = rect.h - kTitle - kBorder;
        if (client.h < 0) client.h = 0;
    }
    SetClientRect(client);

    // Dock/Fill layout is handled at the window level so that edge-docked
    // siblings (toolbar, status bar, side panel) reserve space before the
    // DOCK_FILL control claims the remaining area.
    // JKWindow는 자기 자신을 PerformLayout() 대상으로 삼으면
    // JKControl::PerformLayout -> SetRect -> PerformLayout 무한 재귀에 빠진다.
    // 직접 자식들만 재배치한다.
    //
    // Child rects are interpreted relative to this window's CLIENT origin
    // (JKControl::GetScreenRect offsets by parent_->GetScreenClientRect()),
    // so layout rects passed to children must be client-relative {0,0,w,h} —
    // NOT the window-local clientRect_ (whose {kBorder,kTitle} offset would
    // be applied twice).
    const JKRect& clientRect = GetClientRect();
    const JKRect clientSpace{ 0, 0, clientRect.w, clientRect.h };
    JKRect remaining = clientSpace;

    // Pass 1: place edge-docked children and subtract their occupied area.
    for (auto& child : children_) {
        if (!child->IsVisible()) continue;
        const uint32_t dock = child->GetDock();
        if (dock == DOCK_NONE || dock == DOCK_FILL) continue;

        child->PerformLayout(remaining);
        const JKRect& r = child->GetRect();

        if (dock & DOCK_TOP) {
            remaining.y += r.h;
            remaining.h -= r.h;
        }
        if (dock & DOCK_BOTTOM) {
            remaining.h -= r.h;
        }
        if (dock & DOCK_LEFT) {
            remaining.x += r.w;
            remaining.w -= r.w;
        }
        if (dock & DOCK_RIGHT) {
            remaining.w -= r.w;
        }
        if (remaining.w < 0) remaining.w = 0;
        if (remaining.h < 0) remaining.h = 0;
    }

    // Pass 2: fill the remaining area with DOCK_FILL children.
    for (auto& child : children_) {
        if (!child->IsVisible()) continue;
        if (child->GetDock() == DOCK_FILL) {
            child->PerformLayout(remaining);
        }
    }

    // Pass 3: place non-docked children in the original client area.
    for (auto& child : children_) {
        if (!child->IsVisible()) continue;
        if (child->GetDock() == DOCK_NONE) {
            child->PerformLayout(clientSpace);
        }
    }
}

void JKWindow::LayoutChildren() {
    // 자식 배치는 OnRectChanged의 도크 패스가 전담한다 — blanket 재귀는
    // DOCK_FILL 자식에게 전체 클라이언트를 다시 뿌려 도크 배치를 덮어썼다
    // (지뢰찾기 격자가 툴바 밑으로 미끄러진 실측 — docs/64 §8).
}

void JKWindow::SetWindowRect(const JKRect& rect) {
    // SDL 논리 좌표를 그대로 사용: 테두리 2pt, 타이틀 밴드는 셀 메트릭 산식
    // (ChromeTitleBarHeight — s=1.0 등호 24, T3).
    // SDL_RenderSetScale()이 물리 픽셀로 확대/축소한다.
    SetRect(rect);

#ifdef DEBUG
    const JKRect& client = GetClientRect();
    std::printf("[SetWindowRect] title='%s' border=%d titleH=%d "
                "rect=(%d,%d %dx%d) client=(%d,%d %dx%d)\n",
                title_.c_str(),
                static_cast<int>(clientRect_.x),
                static_cast<int>(clientRect_.y),
                rect.x, rect.y, rect.w, rect.h,
                client.x, client.y, client.w, client.h);
#endif
}

void JKWindow::MoveWindow(int32_t dx, int32_t dy) {
    JKRect r = GetRect();
    r.x += dx;
    r.y += dy;
    SetRect(r);  // OnRectChanged hook이 clientRect_를 재계산한다.
}

void JKWindow::MoveTo(int32_t x, int32_t y) {
    JKRect r = GetRect();
    r.x = x;
    r.y = y;
    SetRect(r);  // OnRectChanged hook이 clientRect_를 재계산한다.
}

void JKWindow::ResizeWindow(int32_t dx, int32_t dy) {
    JKRect r = GetRect();
    r.w += dx;
    r.h += dy;
    if (r.w < 64) r.w = 64;
    if (r.h < 48) r.h = 48;
    SetWindowRect(r);
}

JKRect JKWindow::GetFrameStripSurfaceRect() const {
    if (frameStripRect_.IsEmpty()) return JKRect{};
    // 메인 창이 surface를 채우므로 창 로컬 == surface 로컬 — 클라 좌표에
    // clientRect_ 오프셋(kBorder/kTitle)을 더한다 (docs/67 단 2, 상수 미러).
    return JKRect{ clientRect_.x + frameStripRect_.x,
                   clientRect_.y + frameStripRect_.y,
                   frameStripRect_.w, frameStripRect_.h };
}

JKRect JKWindow::FrameStripScreenRect() const {
    if (frameStripRect_.IsEmpty()) return JKRect{};
    const JKRect screen = GetScreenRect();
    return JKRect{ screen.x + clientRect_.x + frameStripRect_.x,
                   screen.y + clientRect_.y + frameStripRect_.y,
                   frameStripRect_.w, frameStripRect_.h };
}

JKWindow::WindowRegion JKWindow::HitTestRegion(int32_t screenX, int32_t screenY) const {
    const JKRect screenRect = GetScreenRect();
    if (!screenRect.Contains(screenX, screenY)) {
        return WindowRegion::None;
    }
    if (HasAttrFlag(WA_CHROMELESS)) {
        return WindowRegion::Client;
    }
    const JKRect screenClient = GetScreenClientRect();
    if (screenClient.Contains(screenX, screenY)) {
        return WindowRegion::Client;
    }
    // 프레임 스트립(docs/67 단 2)은 클라이언트 취급 — 이 안의 클릭은 드래그를
    // 시작하지 않고 자식으로 간다.
    if (FrameStripScreenRect().Contains(screenX, screenY)) {
        return WindowRegion::Client;
    }
    if (screenY < screenRect.y + clientRect_.y) {
        return WindowRegion::TitleBar;
    }
    return WindowRegion::Border;
}

JKControl* JKWindow::HitTest(int32_t x, int32_t y) {
    const JKRect screenClient = GetScreenClientRect();
    // 클라이언트 밖이어도 스트립 안이면 자식을 내려본다(타이틀 바 위젯 —
    // docs/67 단 2).
    const JKRect strip = FrameStripScreenRect();
    if (screenClient.Contains(x, y) || strip.Contains(x, y)) {
        for (auto it = children_.rbegin(); it != children_.rend(); ++it) {
            if (!(*it)->IsVisible()) continue;
            JKControl* found = (*it)->HitTest(x, y);
            if (found) return found;
        }
    }
    return this;
}

JKRect JKWindow::GetScreenClientRect() const {
    const JKRect screen = GetScreenRect();
    return JKRect{ screen.x + clientRect_.x, screen.y + clientRect_.y,
                   clientRect_.w, clientRect_.h };
}

JKRect JKWindow::GetCloseButtonRect() const {
    if (!parent_ || HasAttrFlag(WA_CHROMELESS)) {
        return JKRect{ 0, 0, 0, 0 };
    }
    const JKRect screenRect = GetScreenRect();
    // [2026-12-22] JKChromeMetrics 단일원 — 서버 크롬 버튼과 같은 Box.
    const JKRect box =
        jk::chrome::CloseButtonBox(screenRect.w, jk::chrome::TitleHeight());
    return JKRect{ screenRect.x + box.x, screenRect.y + box.y, box.w, box.h };
}

void JKWindow::PaintClient(JKDC& dc) {
    // JKControl::PaintClient는 screen CLIENT rect로 클립한다 — 음수 y 스트립
    // 자식이 타이틀 바에서 잘린다(docs/67 단 2). 스트립 선언 시에만 클립을 창
    // 전체로 넓힌다. 자식은 각자 자기 rect로 재클립되므로 DOCK_FILL 패널 등
    // 타 자식은 여전히 클라이언트 안에 갇혀 있다 — 영향 확대 없음.
    if (frameStripRect_.IsEmpty() || HasAttrFlag(WA_CHROMELESS) ||
        GetScreenRect().IsEmpty()) {
        JKControl::PaintClient(dc);
        return;
    }
    dc.PushClipRect(GetScreenRect());
    OnPaintClient(dc);
    PaintFocus(dc);
    dc.PopClipRect();
}

void JKWindow::PaintWindow(JKDC& dc) {
    // 크롬 없는 창은 프레임(타이틀/테두리/닫기)을 그리지 않는다.
    // 배경과 자식은 PaintClient 경로가 처리한다.
    if (HasAttrFlag(WA_CHROMELESS)) {
        return;
    }

    const JKRect screenRect = GetScreenRect();

    // 윈도우 프레임(타이틀 바, 테두리)은 윈도우 화면 영역으로 클립한다.
    dc.PushClipRect(screenRect);

    // 타이틀 바 (colors: jk::theme::current() — P2). SDL 논리 높이 clientRect_.y를
    // 사용하며, SDL_RenderSetScale()이 HiDPI 물리 픽셀로 변환한다.
    const auto& t = jk::theme::current();
    JKRect titleBar = screenRect;
    titleBar.h = clientRect_.y;
    dc.SetColor(t.chromeTitleBg.r, t.chromeTitleBg.g, t.chromeTitleBg.b, 255);
    dc.FillRect(titleBar);

    // 닫기 버튼은 부모가 있는 떠 있는 윈도우에만 표시한다.
    const JKRect closeBtn = GetCloseButtonRect();
    const int32_t closeReserve = closeBtn.IsEmpty() ? 0 : closeBtn.w + 4;

    // 타이틀 텍스트 (bitmap font). UTF-8 → KSSM 변환 (이미 KSSM인 레거시
    // 타이틀은 원문 폴백 — LegacyFontTitle 참조).
    if (!title_.empty()) {
        const std::string titleKssm = LegacyFontTitle(title_);
        dc.SetTextColor(t.chromeTitleText.r, t.chromeTitleText.g, t.chromeTitleText.b);
        dc.SetBackColor(t.chromeTitleBg.r, t.chromeTitleBg.g, t.chromeTitleBg.b);
        JKRect textRect = titleBar;
        // 스트립이 있으면 타이틀 텍스트는 스트립 우변 + 8px 여백부터 시작한다
        // (docs/67 단 2 — 캡션에 얹힌 위젯과 겹치지 않게). 없으면 기존 4px
        // 좌측 인셋.
        const JKRect strip = FrameStripScreenRect();
        if (!strip.IsEmpty()) {
            textRect.x = strip.x + strip.w + 12;
        } else {
            textRect.x += 12;
        }
        const int32_t textEnd = screenRect.x + screenRect.w - 12 - closeReserve;
        textRect.w = textEnd - textRect.x;
        if (textRect.w < 0) textRect.w = 0;
        dc.TextOutX(textRect, titleKssm.c_str(), ADJ_YCENTER | ADJ_LEFT, false);
    }

    // 닫기 버튼: 면/윤곽/글리프는 jk::theme::current() (P2). 호버면 면만
    // chromeCloseHover로 (I4 소박 — Win11처럼 X 글리프는 유지).
    // 원장: 컴포지터 오버레이(JKCompositor.cpp:326)는 서버 측 상태라 이
    // 배치 밖 — 클라 호버와 오버레이 싱크는 후속 원장 기록.
    if (!closeBtn.IsEmpty()) {
        const auto& face =
            closeHover_ ? t.chromeCloseHover : t.chromeButtonFace;
        dc.SetColor(face.r, face.g, face.b, 255);
        dc.FillRect(closeBtn);
        dc.SetColor(t.chromeBorder.r, t.chromeBorder.g, t.chromeBorder.b, 255);
        dc.DrawRect(closeBtn);

        const int32_t kPad = std::max<int32_t>(
            5, static_cast<int32_t>(std::lround(closeBtn.w * 0.29)));
        dc.SetColor(t.chromeButtonGlyph.r, t.chromeButtonGlyph.g, t.chromeButtonGlyph.b, 255);
        for (int32_t i = 0; i < 2; ++i) {
            dc.DrawLine(closeBtn.x + kPad + i, closeBtn.y + kPad,
                        closeBtn.x + closeBtn.w - kPad - 1 + i,
                        closeBtn.y + closeBtn.h - kPad - 1);
            dc.DrawLine(closeBtn.x + closeBtn.w - kPad - 1 - i, closeBtn.y + kPad,
                        closeBtn.x + kPad - i,
                        closeBtn.y + closeBtn.h - kPad - 1);
        }
    }

    // 테두리
    dc.SetColor(t.chromeBorder.r, t.chromeBorder.g, t.chromeBorder.b, 255);
    dc.DrawRect(screenRect);

    dc.PopClipRect();
}

void JKWindow::OnPaintClient(JKDC& dc) {
    const JKRect client = GetScreenClientRect();

    // 클라이언트 배경 (P2 단계 2: windowClientBg 토큰 — 단계 1 스왑 금지 해제)
    const auto& t = jk::theme::current();
    dc.SetColor(t.windowClientBg.r, t.windowClientBg.g, t.windowClientBg.b, 255);
    dc.FillRect(client);

    // 자식 컨트롤 그리기. 자식이 JKWindow이면 프레임(PaintWindow)도 함께 그립니다.
    for (auto& child : children_) {
        if (!child->IsVisible()) continue;
        JKWindow* childWin = dynamic_cast<JKWindow*>(child.get());
        if (childWin) {
            childWin->PaintWindow(dc);
        }
        child->PaintClient(dc);
    }
}

void JKWindow::OnClose() {
    JKControl::OnClose();
    if (g_jkAppHost && g_jkAppHost->GetWindowManager()) {
        g_jkAppHost->GetWindowManager()->NotifyWindowClosing(this);
    }
}

namespace {

bool RectContains(const JKRect& outer, const JKRect& inner) {
    return inner.x >= outer.x && inner.y >= outer.y &&
           inner.x + inner.w <= outer.x + outer.w &&
           inner.y + inner.h <= outer.y + outer.h;
}

bool RectIntersects(const JKRect& a, const JKRect& b) {
    return a.x < b.x + b.w && a.x + a.w > b.x &&
           a.y < b.y + b.h && a.y + a.h > b.y;
}

JKRect RectUnion(const JKRect& a, const JKRect& b) {
    const int32_t x1 = (a.x < b.x) ? a.x : b.x;
    const int32_t y1 = (a.y < b.y) ? a.y : b.y;
    const int32_t x2 = (a.x + a.w > b.x + b.w) ? a.x + a.w : b.x + b.w;
    const int32_t y2 = (a.y + a.h > b.y + b.h) ? a.y + a.h : b.y + b.h;
    return JKRect{ x1, y1, x2 - x1, y2 - y1 };
}

} // namespace

void JKWindow::AddDirtyRect(const JKRect& screenRect) {
    if (screenRect.IsEmpty()) return;

    JKRect r = screenRect;

    // If the new rect is already covered by an existing dirty rect, nothing to do.
    for (const auto& d : dirtyRects_) {
        if (RectContains(d, r)) {
            return;
        }
    }

    // Remove existing rects that are completely contained by the new one.
    for (auto it = dirtyRects_.begin(); it != dirtyRects_.end(); ) {
        if (RectContains(r, *it)) {
            it = dirtyRects_.erase(it);
        } else {
            ++it;
        }
    }

    // Repeatedly union with any overlapping rects until no overlaps remain.
    bool merged;
    do {
        merged = false;
        for (auto it = dirtyRects_.begin(); it != dirtyRects_.end(); ) {
            if (RectIntersects(r, *it)) {
                r = RectUnion(r, *it);
                it = dirtyRects_.erase(it);
                merged = true;
            } else {
                ++it;
            }
        }
    } while (merged);

    dirtyRects_.push_back(r);
}

void JKWindow::ClearDirtyRects() {
    dirtyRects_.clear();
}

void JKWindow::FocusFirstChild() {
    std::vector<JKControl*> candidates;
    CollectFocusableControls(this, candidates);
    if (!candidates.empty()) {
        candidates[0]->SetFocus();
    }
}

void JKWindow::FocusNextChild() {
    std::vector<JKControl*> candidates;
    CollectFocusableControls(this, candidates);
    if (candidates.empty()) return;
    size_t idx = 0;
    if (focusChild_) {
        auto it = std::find(candidates.begin(), candidates.end(), focusChild_);
        if (it != candidates.end()) idx = static_cast<size_t>(it - candidates.begin());
    }
    idx = (idx + 1) % candidates.size();
    candidates[idx]->SetFocus();
}

void JKWindow::FocusPrevChild() {
    std::vector<JKControl*> candidates;
    CollectFocusableControls(this, candidates);
    if (candidates.empty()) return;
    size_t idx = 0;
    if (focusChild_) {
        auto it = std::find(candidates.begin(), candidates.end(), focusChild_);
        if (it != candidates.end()) idx = static_cast<size_t>(it - candidates.begin());
    }
    idx = (idx + candidates.size() - 1) % candidates.size();
    candidates[idx]->SetFocus();
}

void JKWindow::SetFocusChild(JKControl* child) {
    focusChild_ = child;
}

void JKWindow::RemoveClosedChildren() {
    // focusChild_가 닫힐(파괴될) 컨트롤(또는 그 조상)을 가리키고 있으면 먼저
    // 떼어낸다. 콤보박스 드롭다운 팝업이 포커스를 가진 채 선택되어 제거되면
    // 다음 Timer 이벤트의 focusChild_->RespondMessage가 해제된 메모리를
    // 참조(UAF)하는 것이 원인이었다.
    for (JKControl* c = focusChild_; c; c = c->GetParent()) {
        if (c->IsCloseRequested()) {
            focusChild_ = nullptr;
            break;
        }
    }
    JKControl::RemoveClosedChildren();
}

void JKWindow::RespondMessage(const JKEvent& ev) {
    // 키/문자 입력은 포커스를 가진 자식 컨트롤로 전달한다. TEXTEDITING(OS IME
    // 조합)과 IME 상태 이벤트(한/영 토글은 OS IME가 키를 삼켜 이 이벤트만이
    // 관측점 — docs/61 §16)도 키 입력과 같은 경로다: 조합 중인 편집 상자가
    // 항상 포커스를 가진다.
    if (ev.type == JKEventType::KeyDown ||
        ev.type == JKEventType::KeyUp ||
        ev.type == JKEventType::Char ||
        ev.type == JKEventType::TextEditing ||
        ev.type == JKEventType::ImeChanged ||
        ev.type == JKEventType::ImeToggle ||
        ev.type == JKEventType::ImeHanja) {
        if (focusChild_) {
            focusChild_->RespondMessage(ev);
            return;
        }
    }

    // 타이머(캐럿 깜박임 등)은 포커스를 가진 자식 컨트롤로 전달한다.
    // 포커스 컨트롤이 없으면 JKControl 기본 동작처럼 모든 자식에게 전파한다.
    if (ev.type == JKEventType::Timer) {
        if (focusChild_) {
            focusChild_->RespondMessage(ev);
        } else {
            JKControl::RespondMessage(ev);
        }
        return;
    }

    // 마우스 휠은 좌표가 없어 히트테스트할 수 없다(docs/61 §2) — 키 입력처럼
    // 포커스 컨트롤로 전달한다(편집 상자 휠 스크롤). 미처리 컨트롤은 무시.
    if (ev.type == JKEventType::MouseWheel) {
        if (focusChild_) {
            focusChild_->RespondMessage(ev);
        }
        return;
    }

    if (ev.type == JKEventType::MouseDown ||
        ev.type == JKEventType::MouseUp ||
        ev.type == JKEventType::MouseMove) {
        if (ev.type == JKEventType::MouseDown) {
            const JKRect closeBtn = GetCloseButtonRect();
            if (!closeBtn.IsEmpty() && closeBtn.Contains(ev.x, ev.y)) {
                RequestClose();
                return;
            }

            WindowRegion region = HitTestRegion(ev.x, ev.y);
            const JKRect sr = GetScreenRect();
#ifdef DEBUG
            std::printf("[MouseDown] target='%s' ev=(%d,%d) screen=(%d,%d %dx%d) region=%d\n",
                        title_.c_str(), ev.x, ev.y, sr.x, sr.y, sr.w, sr.h,
                        static_cast<int>(region));
#endif
            if (region == WindowRegion::TitleBar && HasAttrFlag(WA_TITLEMOVEABLE)) {
                dragging_ = true;
                dragStartMouse_ = JKPoint{ ev.x, ev.y };
                dragStartRect_ = GetRect();
                return;
            } else if (region == WindowRegion::Border && HasAttrFlag(WA_BORDERRESIZABLE)) {
                // 단순화: 우측 하단 모서리에서만 크기 조정 (물리 픽셀 10px 핫스팟).
                const int32_t hotX = 10;
                const int32_t hotY = 10;
                if (ev.x >= sr.x + sr.w - hotX && ev.y >= sr.y + sr.h - hotY) {
                    resizing_ = true;
                    resizeStartMouse_ = JKPoint{ ev.x, ev.y };
                    resizeStartRect_ = GetRect();
                    return;
                }
            }
        }

        // 닫기 버튼 호버 전이 (I4 소박): 이전 상태와 비교해 전이할 때만 더티
        // — MouseMove마다 전체 칠하는 낭비를 막는다. closeBtn은 GetScreenRect
        // 기반 screen 좌표라 AddDirtyRect 좌표계와 같다(페인트도 screen 기준).
        if (ev.type == JKEventType::MouseMove) {
            const JKRect closeBtn = GetCloseButtonRect();
            const bool hover = !closeBtn.IsEmpty() && closeBtn.Contains(ev.x, ev.y);
            if (hover != closeHover_) {
                closeHover_ = hover;
                if (!closeBtn.IsEmpty()) AddDirtyRect(closeBtn);
            }
        }

        // 드래그/리사이즈 중인 동안은 이 윈도우가 직접 처리하고 자식에게 전달하지 않는다.
        if (dragging_ || resizing_) {
            if (ev.type == JKEventType::MouseMove) {
                if (dragging_) {
                    MoveWindow(ev.dx, ev.dy);
                } else if (resizing_) {
                    ResizeWindow(ev.dx, ev.dy);
                }
            } else if (ev.type == JKEventType::MouseUp) {
                dragging_ = false;
                resizing_ = false;
            }
            return;
        }

        // 클라이언트 영역의 자식 컨트롤로 이벤트를 전달한다.
        JKControl* target = HitTest(ev.x, ev.y);
        if (target && target != this) {
            if (ev.type == JKEventType::MouseDown) {
                target->SetFocus();
                if (g_jkAppHost) g_jkAppHost->SetInputWindow(this);
            }
            target->RespondMessage(ev);
        }
    }
}

} // namespace jk
