#include "openmic/hud_overlay.h"

namespace openmic {

struct HudOverlay::Impl {
  bool visible = false;
};

HudOverlay::HudOverlay() : impl_(std::make_unique<Impl>()) {}

HudOverlay::~HudOverlay() { destroy(); }

bool HudOverlay::create(HINSTANCE /*hinst*/) { return false; }

void HudOverlay::destroy() {
  if (impl_) {
    impl_->visible = false;
  }
}

void HudOverlay::update(HudMode /*mode*/, HudCorner /*corner*/, bool /*muted*/,
                        bool /*transmitting*/) {}

bool HudOverlay::is_visible() const { return impl_ && impl_->visible; }

}  // namespace openmic
