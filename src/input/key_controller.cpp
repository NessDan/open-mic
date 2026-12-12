#include "openmic/key_controller.h"

namespace openmic {

struct KeyController::Impl {
  SendKeyFn send_key_fn;
  bool dry_run = false;
  bool muted = false;
  bool transmitting = false;
  bool cough_muted = false;
  bool chat_paused = false;
  bool focused_is_target = false;
  bool capturing_key = false;
};

KeyController::KeyController(SendKeyFn send_key_fn, bool dry_run)
    : impl_(std::make_unique<Impl>()) {
  impl_->send_key_fn = std::move(send_key_fn);
  impl_->dry_run = dry_run;
}

KeyController::~KeyController() { force_release_ptt(); }

void KeyController::apply_config(const AppConfig& /*cfg*/) {}

bool KeyController::start_hooks() { return !impl_->dry_run; }

void KeyController::stop_hooks() {}

void KeyController::set_callbacks(MuteToggleCallback /*on_mute_toggle*/,
                                  PttStateCallback /*on_ptt_state*/,
                                  FocusChangeCallback /*on_focus_change*/) {}

void KeyController::set_voice_active(bool /*active*/, uint64_t /*now_ms*/) {}

void KeyController::set_muted(bool muted, bool /*fire_callback*/) { impl_->muted = muted; }

void KeyController::toggle_muted(bool fire_callback) { set_muted(!impl_->muted, fire_callback); }

bool KeyController::is_muted() const { return impl_->muted; }

bool KeyController::is_transmitting() const { return impl_->transmitting; }

bool KeyController::is_cough_muted() const { return impl_->cough_muted; }

bool KeyController::is_chat_paused() const { return impl_->chat_paused; }

bool KeyController::is_target_focused() const { return impl_->focused_is_target; }

void KeyController::set_focused_exe_for_test(const std::wstring& /*exe_name*/) {}

bool KeyController::handle_key_event(const KeyEventInput& /*ev*/) { return false; }

void KeyController::begin_key_capture(KeyCaptureCallback /*cb*/) { impl_->capturing_key = true; }

void KeyController::cancel_key_capture() { impl_->capturing_key = false; }

bool KeyController::is_capturing_key() const { return impl_->capturing_key; }

void KeyController::trigger_bind_helper_countdown(int /*seconds*/,
                                                  std::function<void(int remaining)> /*on_tick*/,
                                                  std::function<void()> /*on_done*/) {}

void KeyController::trigger_add_focused_game_countdown(
    int /*seconds*/, std::function<void(int remaining)> /*on_tick*/,
    std::function<void(const std::wstring& exe_name)> /*on_done*/) {}

void KeyController::force_release_ptt() {
  if (impl_) {
    impl_->transmitting = false;
  }
}

bool KeyController::exe_matches_target_list(const std::wstring& /*exe_name*/,
                                            const std::vector<std::wstring>& /*targets*/) {
  return false;
}

void KeyController::send_os_key(uint32_t /*vk*/, bool /*down*/) {}

}  // namespace openmic
