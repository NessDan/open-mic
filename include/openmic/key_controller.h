#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "openmic/config.h"
#include "openmic/types.h"

namespace openmic {

inline constexpr ULONG_PTR kOpenMicInjectedTag = 0x4F4D4943;

using SendKeyFn = std::function<void(uint32_t vk, bool down)>;
using MuteToggleCallback = std::function<void(bool now_muted)>;
using PttStateCallback = std::function<void(bool now_transmitting)>;
using FocusChangeCallback = std::function<void(bool is_target, const std::wstring& exe_name)>;
using KeyCaptureCallback = std::function<void(uint32_t vk)>;

struct KeyEventInput {
  uint32_t vk = 0;
  bool is_down = false;
  bool is_injected = false;
  ULONG_PTR extra_info = 0;
  uint64_t now_ms = 0;
};

struct FullscreenCandidateInfo {
  bool is_visible = false;
  bool is_minimized = false;
  bool is_desktop_or_shell = false;
  bool has_caption = false;
  bool is_maximized = false;
  bool d3d_exclusive_fullscreen = false;
  RECT client_screen_rect{};
  RECT monitor_rect{};
  std::wstring class_name;
  std::wstring exe_name;
};

class KeyController {
 public:
  explicit KeyController(SendKeyFn send_key_fn = nullptr, bool dry_run = false);
  ~KeyController();

  KeyController(const KeyController&) = delete;
  KeyController& operator=(const KeyController&) = delete;

  void apply_config(const AppConfig& cfg);
  bool start_hooks();
  void stop_hooks();

  void set_callbacks(MuteToggleCallback on_mute_toggle, PttStateCallback on_ptt_state,
                     FocusChangeCallback on_focus_change);

  void set_voice_active(bool active, uint64_t now_ms = 0);

  void set_muted(bool muted, bool fire_callback = true);
  void toggle_muted(bool fire_callback = true);
  bool is_muted() const;
  bool is_transmitting() const;
  bool is_cough_muted() const;
  bool is_chat_paused() const;
  bool is_target_focused() const;
  bool is_fullscreen_focused() const;
  bool is_scope_active() const;
  bool is_game_session_active() const;
  bool is_focused_excluded_desktop_app() const;
  bool is_keyboard_hook_desired() const;
  bool is_mouse_hook_desired() const;

  void refresh_foreground_window();
  void set_focused_exe_for_test(const std::wstring& exe_name);
  void set_focused_window_for_test(const std::wstring& exe_name, bool is_fullscreen);
  void clear_latched_game_for_test();

  bool handle_key_event(const KeyEventInput& ev);

  void begin_key_capture(KeyCaptureCallback cb);
  void cancel_key_capture();
  bool is_capturing_key() const;

  void trigger_bind_helper_countdown(int seconds, std::function<void(int remaining)> on_tick,
                                     std::function<void()> on_done);
  void trigger_add_focused_game_countdown(
      int seconds, std::function<void(int remaining)> on_tick,
      std::function<void(const std::wstring& exe_name)> on_done);

  void force_release_ptt();

  static bool exe_matches_target_list(const std::wstring& exe_name,
                                      const std::vector<std::wstring>& targets);
  static bool is_fullscreen_game_candidate(const FullscreenCandidateInfo& info);
  static void send_os_key(uint32_t vk, bool down);

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace openmic
