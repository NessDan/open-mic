#include "openmic/app_window.h"

namespace openmic {

struct AppWindow::Impl {
  HWND hwnd = nullptr;
};

AppWindow::AppWindow() : impl_(std::make_unique<Impl>()) {}

AppWindow::~AppWindow() { destroy(); }

bool AppWindow::create(HINSTANCE /*hinst*/, const AppConfig& /*initial_cfg*/,
                       SharedTelemetry& /*telemetry*/, AppCallbacks /*callbacks*/,
                       bool /*start_minimized*/) {
  return false;
}

void AppWindow::show_studio() {}

void AppWindow::hide_studio_to_tray() {}

void AppWindow::update_tray_state(bool /*muted*/, bool /*transmitting*/) {}

void AppWindow::sync_config(const AppConfig& /*cfg*/) {}

void AppWindow::set_status_toast(const std::wstring& /*msg*/) {}

void AppWindow::notify_key_capture_state(bool /*ptt*/, bool /*mute*/) {}

HWND AppWindow::hwnd() const { return impl_ ? impl_->hwnd : nullptr; }

void AppWindow::destroy() {
  if (impl_) {
    impl_->hwnd = nullptr;
  }
}

}  // namespace openmic
