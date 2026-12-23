// include/ui/JKImGuiDrawBackend.h — JKDC/JKVectorFont → ImDrawList 어댑터.
//
// [2026-12-23 docs/116 §18] vfont/vpres 클라 앱을 디자인 시스템 ImGui로
// 옮기기 위한 최소 렌더 백엔드. JKVectorFont는 JKDC의 HLine(=DrawLine)만
// 사용하므로 ImDrawList::AddLine으로 그대로 받는다. 헤더 온리(앱 DLL별 링크
// 계약).
#ifndef JK_UI_IMGUI_DRAW_BACKEND_H
#define JK_UI_IMGUI_DRAW_BACKEND_H

#include <JKRenderBackend.h>
#include <imgui.h>

#include <algorithm>
#include <cstdint>
#include <vector>

namespace jk {
namespace ui {

class ImGuiDrawBackend final : public JKRenderBackend {
public:
    explicit ImGuiDrawBackend(ImDrawList* dl = nullptr) : dl_(dl) {}

    void SetDrawList(ImDrawList* dl) { dl_ = dl; }
    void SetOutputSize(int w, int h) { outW_ = w; outH_ = h; }

    void* GetNativeHandle() const override { return nullptr; }
    void SetScale(float sx, float sy) override { sx_ = sx; sy_ = sy; }
    void GetOutputSize(int& w, int& h) override { w = outW_; h = outH_; }

    void SetDrawColor(uint8_t r, uint8_t g, uint8_t b,
                      uint8_t a = 255) override {
        col_ = IM_COL32(r, g, b, a);
    }
    void Clear() override {}
    void Present() override {}
    void SetClipRect(const JKRect* rect) override {
        (void)rect;
    }

    void DrawRect(const JKRect& rect) override {
        if (!dl_) return;
        dl_->AddRect(P(rect.x, rect.y),
                     P(rect.x + rect.w, rect.y + rect.h), col_);
    }
    void FillRect(const JKRect& rect) override {
        if (!dl_) return;
        dl_->AddRectFilled(P(rect.x, rect.y),
                           P(rect.x + rect.w, rect.y + rect.h), col_);
    }
    void DrawLine(int32_t x1, int32_t y1, int32_t x2, int32_t y2) override {
        if (!dl_) return;
        dl_->AddLine(P(x1, y1), P(x2, y2), col_, 1.0f);
    }
    void DrawPixel(int32_t x, int32_t y) override {
        if (!dl_) return;
        const ImVec2 p = P(x, y);
        dl_->AddRectFilled(p, ImVec2(p.x + sx_, p.y + sy_), col_);
    }
    void DrawPoints(const JKPoint* points, size_t count) override {
        if (!dl_) return;
        for (size_t i = 0; i < count; ++i)
            dl_->AddRectFilled(P(points[i].x, points[i].y),
                               P(points[i].x + 1, points[i].y + 1), col_);
    }
    void DrawPolygon(const std::vector<JKPoint>& points) override {
        if (!dl_ || points.size() < 2) return;
        std::vector<ImVec2> pts;
        pts.reserve(points.size());
        for (const auto& p : points) pts.push_back(P(p.x, p.y));
        dl_->AddPolyline(pts.data(), static_cast<int>(pts.size()), col_,
                         ImDrawFlags_Closed, 1.0f);
    }

    TextureHandle CreateTargetTexture(int w, int h) override {
        (void)w;
        (void)h;
        return InvalidTexture;
    }
    void DestroyTexture(TextureHandle texture) override { (void)texture; }
    void SetRenderTarget(TextureHandle texture) override { (void)texture; }
    void BlitTexture(TextureHandle texture, const JKRect* src,
                     const JKRect& dst, uint8_t alpha = 255) override {
        (void)texture;
        (void)src;
        (void)dst;
        (void)alpha;
    }

private:
    ImVec2 P(int32_t x, int32_t y) const {
        return ImVec2(static_cast<float>(x) * sx_,
                      static_cast<float>(y) * sy_);
    }
    ImDrawList* dl_ = nullptr;
    ImU32 col_ = IM_COL32(255, 255, 255, 255);
    float sx_ = 1.0f;
    float sy_ = 1.0f;
    int outW_ = 0;
    int outH_ = 0;
};

}  // namespace ui
}  // namespace jk

#endif  // JK_UI_IMGUI_DRAW_BACKEND_H
