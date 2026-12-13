#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "openmic/types.h"

namespace openmic {

struct AppConfig {
  VadMode vad_mode = VadMode::SmartVoice;
  float open_threshold_db = -36.0f;
  float close_threshold_db = -42.0f;
  int hold_ms = 280;
  int attack_confirm_ms = 15;
  int max_hold_sec = 30;

  std::wstring audio_device_id;
  ChannelMode channel_mode = ChannelMode::AutoMax;

  uint32_t ptt_vk = VK_F13;  // 0x7C
  uint32_t mute_vk = 'V';
  uint32_t cough_mute_vk = 0;
  bool swallow_mute_key = true;
  bool chat_guard_enter = true;

  FocusScope focus_scope = FocusScope::TargetGamesOnly;
  std::vector<std::wstring> target_games = {
      L"project8.exe",
      L"deadlock.exe",
      L"cs2.exe",
      L"overwatch.exe",
      L"valorant-win64-shipping.exe",
      L"r5apex.exe",
      L"marvel-win64-shipping.exe",
  };

  int cue_volume_pct = 75;
  bool ptt_click_cue = false;
  std::wstring custom_mute_wav;
  std::wstring custom_unmute_wav;

  HudMode hud_mode = HudMode::MutedOnly;
  HudCorner hud_corner = HudCorner::TopRight;

  bool start_minimized = false;
  bool launch_at_startup = false;
  bool close_to_tray = false;

  bool operator==(const AppConfig&) const = default;
};

void clamp_config(AppConfig& cfg);

std::string serialize_config_ini(const AppConfig& cfg);
AppConfig parse_config_ini(std::string_view ini_text);

std::wstring resolve_config_path();
AppConfig load_config_file(const std::wstring& path);
bool save_config_file(const std::wstring& path, const AppConfig& cfg);

bool set_windows_startup_enabled(bool enabled, const std::wstring& exe_path);
bool is_windows_startup_enabled();

std::string vk_to_display_name(uint32_t vk);
uint32_t display_name_to_vk(std::string_view name);
bool is_printable_vk(uint32_t vk);

std::wstring utf8_to_wide(std::string_view utf8);
std::string wide_to_utf8(std::wstring_view wide);

}  // namespace openmic
