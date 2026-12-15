#pragma once

#include <memory>

#include "openmic/types.h"

namespace openmic {

class HudOverlay {
 public:
  HudOverlay();
  ~HudOverlay();

  HudOverlay(const HudOverlay&) = delete;
  HudOverlay& operator=(const HudOverlay&) = delete;

  bool create(HINSTANCE hinst);
  void destroy();
  void update(HudMode mode, HudCorner corner, bool muted, bool transmitting,
              bool scope_active = true);
  bool is_visible() const;

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace openmic
