#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <string>
#include <vector>

#include "openmic/config.h"
#include "test_macros.h"

namespace {

std::wstring get_temp_config_test_path() {
  wchar_t temp_dir[MAX_PATH]{};
  const DWORD len = GetTempPathW(MAX_PATH, temp_dir);
  std::wstring base = (len > 0 && len < MAX_PATH) ? std::wstring(temp_dir, len) : L".\\";
  if (!base.empty() && base.back() != L'\\' && base.back() != L'/') {
    base.push_back(L'\\');
  }
  return base + L"openmic_test_config.ini";
}

void test_defaults_and_clamping() {
  openmic::AppConfig def;
  TEST_ASSERT(def.vad_mode == openmic::VadMode::SmartVoice);
  TEST_ASSERT(def.ptt_vk == VK_F13);
  TEST_ASSERT(def.mute_vk == 'V');
  TEST_ASSERT(def.focus_scope == openmic::FocusScope::Fullscreen);
  TEST_ASSERT(def.target_games.size() == 7);
  TEST_ASSERT(!def.close_to_tray);

  openmic::AppConfig cfg;
  cfg.open_threshold_db = -2.0f;   // clamp -> -6
  cfg.close_threshold_db = -3.0f;  // clamp -> -8 (also <= open - 1)
  cfg.hold_ms = 5;                 // clamp -> 40
  cfg.attack_confirm_ms = 200;     // clamp -> 60
  cfg.max_hold_sec = 2;            // clamp -> 5
  cfg.cue_volume_pct = 250;        // clamp -> 100
  openmic::clamp_config(cfg);

  TEST_ASSERT_NEAR(cfg.open_threshold_db, -6.0f, 1e-5);
  TEST_ASSERT_NEAR(cfg.close_threshold_db, -8.0f, 1e-5);
  TEST_ASSERT(cfg.hold_ms == 40);
  TEST_ASSERT(cfg.attack_confirm_ms == 60);
  TEST_ASSERT(cfg.max_hold_sec == 5);
  TEST_ASSERT(cfg.cue_volume_pct == 100);

  // Test lower bounds + hysteresis enforcement (close <= open - 1.0f) + max_hold_sec == 0.
  cfg.open_threshold_db = -90.0f;   // clamp -> -60
  cfg.close_threshold_db = -55.0f;  // must clamp to <= -61
  cfg.hold_ms = 9999;               // clamp -> 1500
  cfg.attack_confirm_ms = -10;      // clamp -> 0
  cfg.max_hold_sec = 0;             // stays 0 (disabled)
  cfg.cue_volume_pct = -25;         // clamp -> 0
  openmic::clamp_config(cfg);

  TEST_ASSERT_NEAR(cfg.open_threshold_db, -60.0f, 1e-5);
  TEST_ASSERT_NEAR(cfg.close_threshold_db, -61.0f, 1e-5);
  TEST_ASSERT(cfg.hold_ms == 1500);
  TEST_ASSERT(cfg.attack_confirm_ms == 0);
  TEST_ASSERT(cfg.max_hold_sec == 0);
  TEST_ASSERT(cfg.cue_volume_pct == 0);

  cfg.close_threshold_db = -120.0f;  // clamp -> -65
  cfg.max_hold_sec = 300;            // clamp -> 120
  openmic::clamp_config(cfg);
  TEST_ASSERT_NEAR(cfg.close_threshold_db, -65.0f, 1e-5);
  TEST_ASSERT(cfg.max_hold_sec == 120);
}

void test_vk_mapping_and_printable() {
  const std::vector<std::pair<uint32_t, std::string>> cases = {
      {0, "None"},
      {VK_F1, "F1"},
      {VK_F13, "F13"},
      {VK_F24, "F24"},
      {'A', "A"},
      {'V', "V"},
      {'Z', "Z"},
      {'0', "0"},
      {'9', "9"},
      {VK_XBUTTON1, "Mouse4"},
      {VK_XBUTTON2, "Mouse5"},
      {VK_MBUTTON, "MiddleMouse"},
      {VK_CAPITAL, "CapsLock"},
      {VK_TAB, "Tab"},
      {VK_SPACE, "Space"},
      {VK_OEM_3, "Tilde"},
      {VK_LMENU, "LAlt"},
      {VK_RMENU, "RAlt"},
      {VK_LCONTROL, "LCtrl"},
      {VK_RCONTROL, "RCtrl"},
      {VK_LSHIFT, "LShift"},
      {VK_RSHIFT, "RShift"},
      {VK_PAUSE, "Pause"},
      {VK_SCROLL, "ScrollLock"},
      {VK_INSERT, "Insert"},
      {VK_DELETE, "Delete"},
      {VK_HOME, "Home"},
      {VK_END, "End"},
      {VK_PRIOR, "PgUp"},
      {VK_NEXT, "PgDn"},
      {VK_NUMPAD0, "Numpad0"},
      {VK_NUMPAD9, "Numpad9"},
  };

  for (const auto& [vk, expected_name] : cases) {
    const std::string name = openmic::vk_to_display_name(vk);
    TEST_ASSERT(name == expected_name);
    TEST_ASSERT(openmic::display_name_to_vk(name) == vk);
  }

  // Case-insensitive parsing and hex fallback.
  TEST_ASSERT(openmic::display_name_to_vk("f13") == VK_F13);
  TEST_ASSERT(openmic::display_name_to_vk("mouse4") == VK_XBUTTON1);
  TEST_ASSERT(openmic::display_name_to_vk("capslock") == VK_CAPITAL);
  TEST_ASSERT(openmic::display_name_to_vk("tilde") == VK_OEM_3);
  TEST_ASSERT(openmic::display_name_to_vk("v") == 'V');
  TEST_ASSERT(openmic::vk_to_display_name(0xB1) == "VK_0xB1");
  TEST_ASSERT(openmic::display_name_to_vk("VK_0xB1") == 0xB1);

  // Printable checks.
  TEST_ASSERT(openmic::is_printable_vk('A'));
  TEST_ASSERT(openmic::is_printable_vk('V'));
  TEST_ASSERT(openmic::is_printable_vk('Z'));
  TEST_ASSERT(openmic::is_printable_vk('0'));
  TEST_ASSERT(openmic::is_printable_vk('9'));
  TEST_ASSERT(openmic::is_printable_vk(VK_SPACE));
  TEST_ASSERT(openmic::is_printable_vk(VK_OEM_1));
  TEST_ASSERT(openmic::is_printable_vk(VK_OEM_3));
  TEST_ASSERT(openmic::is_printable_vk(VK_OEM_PLUS));
  TEST_ASSERT(openmic::is_printable_vk(VK_OEM_COMMA));
  TEST_ASSERT(openmic::is_printable_vk(VK_OEM_MINUS));
  TEST_ASSERT(openmic::is_printable_vk(VK_OEM_PERIOD));
  TEST_ASSERT(openmic::is_printable_vk(VK_OEM_8));

  TEST_ASSERT(!openmic::is_printable_vk(0));
  TEST_ASSERT(!openmic::is_printable_vk(VK_F13));
  TEST_ASSERT(!openmic::is_printable_vk(VK_F24));
  TEST_ASSERT(!openmic::is_printable_vk(VK_XBUTTON1));
  TEST_ASSERT(!openmic::is_printable_vk(VK_XBUTTON2));
  TEST_ASSERT(!openmic::is_printable_vk(VK_MBUTTON));
  TEST_ASSERT(!openmic::is_printable_vk(VK_RETURN));
  TEST_ASSERT(!openmic::is_printable_vk(VK_ESCAPE));
  TEST_ASSERT(!openmic::is_printable_vk(VK_CAPITAL));
  TEST_ASSERT(!openmic::is_printable_vk(VK_TAB));
}

void test_utf8_and_ini_round_trip() {
  const std::wstring unicode_sample = L"Mic \u00E9\u00F1 \u65E5\u672C\u8A9E.wav";
  const std::string encoded = openmic::wide_to_utf8(unicode_sample);
  TEST_ASSERT(!encoded.empty());
  TEST_ASSERT(openmic::utf8_to_wide(encoded) == unicode_sample);

  openmic::AppConfig cfg;
  cfg.vad_mode = openmic::VadMode::RawDbGate;
  cfg.open_threshold_db = -31.5f;
  cfg.close_threshold_db = -38.25f;
  cfg.hold_ms = 420;
  cfg.attack_confirm_ms = 25;
  cfg.max_hold_sec = 45;
  cfg.audio_device_id = L"{0.0.1.00000000}.{cafebabe-1234-5678-9abc-def012345678}";
  cfg.channel_mode = openmic::ChannelMode::RightCh2;
  cfg.ptt_vk = VK_F24;
  cfg.mute_vk = VK_XBUTTON1;
  cfg.cough_mute_vk = VK_XBUTTON2;
  cfg.swallow_mute_key = false;
  cfg.chat_guard_enter = false;
  cfg.focus_scope = openmic::FocusScope::Global;
  cfg.target_games = {L"deadlock.exe", L"cs2.exe", L"custom_game_\u00E9.exe"};
  cfg.cue_volume_pct = 62;
  cfg.ptt_click_cue = true;
  cfg.custom_mute_wav = L"C:\\Audio\\mute_\u00E9.wav";
  cfg.custom_unmute_wav = L"C:\\Audio\\unmute_\u65E5.wav";
  cfg.hud_mode = openmic::HudMode::Always;
  cfg.hud_corner = openmic::HudCorner::BottomLeft;
  cfg.start_minimized = true;
  cfg.launch_at_startup = true;
  cfg.close_to_tray = true;

  const std::string ini = openmic::serialize_config_ini(cfg);
  TEST_ASSERT(ini.find("[Audio]") != std::string::npos);
  TEST_ASSERT(ini.find("[Keybinds]") != std::string::npos);
  TEST_ASSERT(ini.find("[Focus]") != std::string::npos);
  TEST_ASSERT(ini.find("[Feedback]") != std::string::npos);
  TEST_ASSERT(ini.find("[Window]") != std::string::npos);

  const openmic::AppConfig parsed = openmic::parse_config_ini(ini);
  TEST_ASSERT(parsed == cfg);

  // Fullscreen & TargetGamesOnly focus_scope INI round-trips.
  {
    openmic::AppConfig fs_cfg;
    fs_cfg.focus_scope = openmic::FocusScope::Fullscreen;
    const std::string fs_ini = openmic::serialize_config_ini(fs_cfg);
    TEST_ASSERT(fs_ini.find("focus_scope=fullscreen") != std::string::npos);
    TEST_ASSERT(openmic::parse_config_ini(fs_ini).focus_scope == openmic::FocusScope::Fullscreen);

    openmic::AppConfig tg_cfg;
    tg_cfg.focus_scope = openmic::FocusScope::TargetGamesOnly;
    const std::string tg_ini = openmic::serialize_config_ini(tg_cfg);
    TEST_ASSERT(tg_ini.find("focus_scope=target_games_only") != std::string::npos);
    TEST_ASSERT(openmic::parse_config_ini(tg_ini).focus_scope ==
                openmic::FocusScope::TargetGamesOnly);
  }

  // Comments, unknown keys/sections, and out-of-range clamping during parse.
  const std::string noisy_ini =
      "\xEF\xBB\xBF"
      "; leading comment\n"
      "# hash comment\n"
      "[UnknownSection]\n"
      "bogus=123\n"
      "[Audio]\n"
      "open_threshold_db=-2.0\n"
      "close_threshold_db=-1.0\n"
      "hold_ms=10\n"
      "unknown_audio_key=ignore_me\n"
      "[Focus]\n"
      "target_games=\n";
  const openmic::AppConfig noisy_parsed = openmic::parse_config_ini(noisy_ini);
  TEST_ASSERT_NEAR(noisy_parsed.open_threshold_db, -6.0f, 1e-5);
  TEST_ASSERT_NEAR(noisy_parsed.close_threshold_db, -8.0f, 1e-5);
  TEST_ASSERT(noisy_parsed.hold_ms == 40);
  TEST_ASSERT(noisy_parsed.target_games.empty());
}

void test_atomic_save_and_load() {
  const std::wstring path = get_temp_config_test_path();
  const std::wstring tmp_path = path + L".tmp";
  DeleteFileW(path.c_str());
  DeleteFileW(tmp_path.c_str());

  openmic::AppConfig cfg;
  cfg.open_threshold_db = -33.5f;
  cfg.close_threshold_db = -40.5f;
  cfg.ptt_vk = VK_F14;
  cfg.mute_vk = VK_CAPITAL;
  cfg.cough_mute_vk = VK_OEM_3;
  cfg.cue_volume_pct = 88;
  cfg.target_games = {L"deadlock.exe", L"valorant-win64-shipping.exe"};

  TEST_ASSERT(openmic::save_config_file(path, cfg));
  TEST_ASSERT(GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES);
  TEST_ASSERT(GetFileAttributesW(tmp_path.c_str()) == INVALID_FILE_ATTRIBUTES);

  const openmic::AppConfig loaded = openmic::load_config_file(path);
  TEST_ASSERT(loaded == cfg);

  // Clean up test temp file.
  TEST_ASSERT(DeleteFileW(path.c_str()) != 0);
}

}  // namespace

void run_config_tests() {
  test_defaults_and_clamping();
  test_vk_mapping_and_printable();
  test_utf8_and_ini_round_trip();
  test_atomic_save_and_load();
}
