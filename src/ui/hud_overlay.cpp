#include "openmic/hud_overlay.h"

#include <algorithm>
#include <cmath>

#include "openmic/ui_renderer.h"

namespace openmic {
namespace {

constexpr wchar_t kHudClassName[] = L"OpenMicHudOverlayClass";
constexpr int kLogicalPillWidth = 164;
constexpr int kLogicalPillHeight = 36;
constexpr int kLogicalEdgeInset = 20;

float query_window_dpi_scale(HWND hwnd) {
  UINT dpi = 96;
  if (hwnd != nullptr) {
    dpi = GetDpiForWindow(hwnd);
  }
  if (dpi == 0) {
    dpi = 96;
  }
  return std::clamp(static_cast<float>(dpi) / 96.0f, 0.75f, 4.0f);
}

LRESULT CALLBACK hud_wnd_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) {
  switch (msg) {
    case WM_NCHITTEST:
      return HTTRANSPARENT;
    case WM_MOUSEACTIVATE:
      return MA_NOACTIVATE;
    case WM_ERASEBKGND:
      return 1;
    default:
      return DefWindowProcW(hwnd, msg, wparam, lparam);
  }
}

}  // namespace

struct HudOverlay::Impl {
  HINSTANCE hinst = nullptr;
  HWND hwnd = nullptr;
  UiRenderer renderer;
  DibSurface surface;

  bool visible = false;
  bool has_painted = false;
  HudMode last_mode = HudMode::Off;
  HudCorner last_corner = HudCorner::TopRight;
  bool last_muted = false;
  bool last_transmitting = false;
  float last_dpi_scale = 1.0f;
  RECT last_work_area{};
};

HudOverlay::HudOverlay() : impl_(std::make_unique<Impl>()) {}

HudOverlay::~HudOverlay() { destroy(); }

bool HudOverlay::create(HINSTANCE hinst) {
  if (!impl_) return false;
  destroy();

  impl_->hinst = (hinst != nullptr) ? hinst : GetModuleHandleW(nullptr);

  WNDCLASSEXW wc{};
  wc.cbSize = sizeof(WNDCLASSEXW);
  if (!GetClassInfoExW(impl_->hinst, kHudClassName, &wc)) {
    wc = {};
    wc.cbSize = sizeof(WNDCLASSEXW);
    wc.lpfnWndProc = hud_wnd_proc;
    wc.hInstance = impl_->hinst;
    wc.lpszClassName = kHudClassName;
    if (RegisterClassExW(&wc) == 0 && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
      return false;
    }
  }

  constexpr DWORD kExStyle =
      WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE;
  impl_->hwnd = CreateWindowExW(kExStyle, kHudClassName, L"OpenMic HUD", WS_POPUP, 0, 0, 1, 1,
                                nullptr, nullptr, impl_->hinst, nullptr);
  if (impl_->hwnd == nullptr) {
    return false;
  }

  impl_->visible = false;
  impl_->has_painted = false;
  return true;
}

void HudOverlay::destroy() {
  if (!impl_) return;
  if (impl_->hwnd != nullptr) {
    DestroyWindow(impl_->hwnd);
    impl_->hwnd = nullptr;
  }
  impl_->surface.destroy();
  impl_->visible = false;
  impl_->has_painted = false;
}

void HudOverlay::update(HudMode mode, HudCorner corner, bool muted, bool transmitting,
                        bool scope_active) {
  if (!impl_ || impl_->hwnd == nullptr) return;

  bool should_show = false;
  if (scope_active) {
    switch (mode) {
      case HudMode::Off:
        should_show = false;
        break;
      case HudMode::MutedOnly:
        should_show = muted;
        break;
      case HudMode::Always:
        should_show = true;
        break;
    }
  }

  if (!should_show) {
    if (impl_->visible) {
      ShowWindow(impl_->hwnd, SW_HIDE);
      impl_->visible = false;
      impl_->surface.destroy();
      impl_->has_painted = false;
    }
    impl_->last_mode = mode;
    impl_->last_corner = corner;
    impl_->last_muted = muted;
    impl_->last_transmitting = transmitting;
    return;
  }

  const float dpi_scale = query_window_dpi_scale(impl_->hwnd);
  RECT work{};
  if (!SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0)) {
    work = {0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN)};
  }

  const bool work_changed =
      (work.left != impl_->last_work_area.left || work.top != impl_->last_work_area.top ||
       work.right != impl_->last_work_area.right || work.bottom != impl_->last_work_area.bottom);
  const bool dpi_changed = std::fabs(dpi_scale - impl_->last_dpi_scale) > 0.01f;
  const bool visual_changed = !impl_->has_painted || (muted != impl_->last_muted) ||
                              (transmitting != impl_->last_transmitting) || dpi_changed;
  const bool pos_changed =
      !impl_->visible || (corner != impl_->last_corner) || work_changed || dpi_changed;

  if (!visual_changed && !pos_changed && impl_->visible) {
    impl_->last_mode = mode;
    return;
  }

  const int phys_w = std::max(1, static_cast<int>(std::lround(kLogicalPillWidth * dpi_scale)));
  const int phys_h = std::max(1, static_cast<int>(std::lround(kLogicalPillHeight * dpi_scale)));
  const int inset = std::max(4, static_cast<int>(std::lround(kLogicalEdgeInset * dpi_scale)));

  if (visual_changed || !impl_->surface.valid() || impl_->surface.width != phys_w ||
      impl_->surface.height != phys_h) {
    if (!impl_->surface.create(phys_w, phys_h)) {
      return;
    }
    impl_->renderer.render_hud_pill(impl_->surface, muted, transmitting, dpi_scale);
  }

  POINT pt_dst{};
  switch (corner) {
    case HudCorner::TopLeft:
      pt_dst.x = work.left + inset;
      pt_dst.y = work.top + inset;
      break;
    case HudCorner::TopRight:
      pt_dst.x = work.right - phys_w - inset;
      pt_dst.y = work.top + inset;
      break;
    case HudCorner::BottomLeft:
      pt_dst.x = work.left + inset;
      pt_dst.y = work.bottom - phys_h - inset;
      break;
    case HudCorner::BottomRight:
      pt_dst.x = work.right - phys_w - inset;
      pt_dst.y = work.bottom - phys_h - inset;
      break;
  }

  SIZE sz{phys_w, phys_h};
  POINT pt_src{0, 0};
  BLENDFUNCTION blend{};
  blend.BlendOp = AC_SRC_OVER;
  blend.BlendFlags = 0;
  blend.SourceConstantAlpha = 255;
  blend.AlphaFormat = AC_SRC_ALPHA;

  if (UpdateLayeredWindow(impl_->hwnd, nullptr, &pt_dst, &sz, impl_->surface.dc, &pt_src, 0, &blend,
                          ULW_ALPHA)) {
    SetWindowPos(impl_->hwnd, HWND_TOPMOST, pt_dst.x, pt_dst.y, phys_w, phys_h,
                 SWP_NOACTIVATE | SWP_SHOWWINDOW);
    impl_->visible = true;
    impl_->has_painted = true;
    impl_->last_mode = mode;
    impl_->last_corner = corner;
    impl_->last_muted = muted;
    impl_->last_transmitting = transmitting;
    impl_->last_dpi_scale = dpi_scale;
    impl_->last_work_area = work;
  }
}

bool HudOverlay::is_visible() const { return impl_ && impl_->visible; }

}  // namespace openmic
