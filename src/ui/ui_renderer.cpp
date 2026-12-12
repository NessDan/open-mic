#include "openmic/ui_renderer.h"

namespace openmic {

bool DibSurface::create(int /*w*/, int /*h*/) { return false; }

void DibSurface::destroy() {
  if (dc != nullptr && old_bitmap != nullptr) {
    SelectObject(dc, old_bitmap);
    old_bitmap = nullptr;
  }
  if (bitmap != nullptr) {
    DeleteObject(bitmap);
    bitmap = nullptr;
  }
  if (dc != nullptr) {
    DeleteDC(dc);
    dc = nullptr;
  }
  pixels = nullptr;
  width = 0;
  height = 0;
}

struct UiRenderer::Impl {};

UiRenderer::UiRenderer() : impl_(std::make_unique<Impl>()) {}

UiRenderer::~UiRenderer() = default;

void UiRenderer::render_studio(DibSurface& /*surface*/, const UiViewModel& /*vm*/,
                               float /*dpi_scale*/, std::vector<UiHitRegion>* /*out_regions*/) {}

void UiRenderer::render_hud_pill(DibSurface& /*surface*/, bool /*muted*/, bool /*transmitting*/,
                                 float /*dpi_scale*/) {}

ControlId UiRenderer::hit_test(const std::vector<UiHitRegion>& regions, float x, float y) {
  for (auto it = regions.rbegin(); it != regions.rend(); ++it) {
    if (it->bounds.contains(x, y)) {
      return it->id;
    }
  }
  return ControlId::None;
}

bool UiRenderer::save_dib_to_png(const DibSurface& /*surface*/, const std::wstring& /*path*/) {
  return false;
}

}  // namespace openmic
