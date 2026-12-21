// src/JKImguiHooks.cpp — ImGui 리바인드/배율 훅 레지스트리(계약:
// include/JKImguiRebind.h).
#include <JKImguiRebind.h>

#include <atomic>

namespace jk {
namespace imgui_hooks {
namespace {

std::atomic<RebindFn>& RebindSlot() {
    static std::atomic<RebindFn> slot{nullptr};
    return slot;
}
std::atomic<ScaleFn>& ScaleSlot() {
    static std::atomic<ScaleFn> slot{nullptr};
    return slot;
}
std::atomic<PendingInputFn>& PendingSlot() {
    static std::atomic<PendingInputFn> slot{nullptr};
    return slot;
}

}  // namespace

void Register(RebindFn rebind, ScaleFn scale) {
    RebindSlot().store(rebind, std::memory_order_release);
    ScaleSlot().store(scale, std::memory_order_release);
}

void RebindRenderer(SDL_Renderer* renderer) {
    if (RebindFn fn = RebindSlot().load(std::memory_order_acquire)) fn(renderer);
}

void ApplyDisplayScale(float scale) {
    if (ScaleFn fn = ScaleSlot().load(std::memory_order_acquire)) fn(scale);
}

void RegisterPendingInput(PendingInputFn fn) {
    PendingSlot().store(fn, std::memory_order_release);
}

bool HasPendingInput() {
    if (PendingInputFn fn = PendingSlot().load(std::memory_order_acquire))
        return fn();
    return false;
}

namespace {
std::vector<ImGuiFontSpec>& FontSpecs() {
    static std::vector<ImGuiFontSpec> specs;
    return specs;
}
}  // namespace

void RegisterImGuiFont(float basePx, const void* ranges, bool custom) {
    std::vector<ImGuiFontSpec>& specs = FontSpecs();
    for (const ImGuiFontSpec& s : specs) {
        if (s.basePx == basePx && s.ranges == ranges && s.custom == custom)
            return;  // 중복(재등록·리플레이) 무시
    }
    ImGuiFontSpec spec;
    spec.basePx = basePx;
    spec.ranges = ranges;
    spec.custom = custom;
    specs.push_back(spec);
}

const std::vector<ImGuiFontSpec>& ImGuiFontSpecs() { return FontSpecs(); }

void ClearImGuiFontSpecs() { FontSpecs().clear(); }

}  // namespace imgui_hooks
}  // namespace jk
