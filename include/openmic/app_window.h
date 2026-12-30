#pragma once

#include <functional>
#include <memory>
#include <string>

#include "openmic/config.h"
#include "openmic/types.h"

namespace openmic {

struct AppCallbacks {
  std::function<void(const AppConfig&)> on_config_changed;
  std::function<void()> on_toggle_mute;
  std::function<void()> on_start_calibrate;
  std::function<void()> on_test_sound;
  std::function<void()> on_bind_ptt_key;
  std::function<void()> on_bind_mute_key;
  std::function<void()> on_bind_in_game;
  std::function<void()> on_add_focused_game;
  std::function<void()> on_cycle_device;
  std::function<void(bool visible)> on_studio_visibility_changed;
  std::function<void()> on_quit;
};

class AppWindow {
 public:
  AppWindow();
  ~AppWindow();

  AppWindow(const AppWindow&) = delete;
  AppWindow& operator=(const AppWindow&) = delete;

  bool create(HINSTANCE hinst, const AppConfig& initial_cfg, SharedTelemetry& telemetry,
              AppCallbacks callbacks, bool start_minimized);
  void show_studio();
  void hide_studio_to_tray();
  void update_tray_state(bool muted, bool transmitting, bool standby = false);
  void sync_config(const AppConfig& cfg);
  void set_status_toast(const std::wstring& msg);
  void notify_key_capture_state(bool ptt, bool mute);
  HWND hwnd() const;
  void destroy();

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace openmic
