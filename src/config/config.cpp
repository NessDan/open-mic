#include "openmic/config.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
// clang-format off
#include <windows.h>
#include <shlobj.h>
// clang-format on

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

namespace openmic {
namespace {

constexpr wchar_t kStartupRunKey[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
constexpr wchar_t kStartupValueName[] = L"OpenMic";
constexpr size_t kMaxConfigFileBytes = size_t{4} * 1024 * 1024;

char to_lower_ascii(char ch) {
  if (ch >= 'A' && ch <= 'Z') {
    return static_cast<char>(ch - 'A' + 'a');
  }
  return ch;
}

std::string_view trim_ascii(std::string_view sv) {
  while (!sv.empty() &&
         (sv.front() == ' ' || sv.front() == '\t' || sv.front() == '\r' || sv.front() == '\n')) {
    sv.remove_prefix(1);
  }
  while (!sv.empty() &&
         (sv.back() == ' ' || sv.back() == '\t' || sv.back() == '\r' || sv.back() == '\n')) {
    sv.remove_suffix(1);
  }
  return sv;
}

bool iequals_ascii(std::string_view a, std::string_view b) {
  if (a.size() != b.size()) {
    return false;
  }
  for (size_t i = 0; i < a.size(); ++i) {
    if (to_lower_ascii(a[i]) != to_lower_ascii(b[i])) {
      return false;
    }
  }
  return true;
}

std::string sanitize_ini_value(std::string_view value) {
  std::string out;
  out.reserve(value.size());
  for (char ch : value) {
    if (ch != '\r' && ch != '\n') {
      out.push_back(ch);
    }
  }
  return out;
}

std::string format_float(float value) {
  if (!std::isfinite(value)) {
    return "0";
  }
  char buf[32]{};
  const auto res = std::to_chars(buf, buf + sizeof(buf), value);
  if (res.ec == std::errc{}) {
    return std::string(buf, static_cast<size_t>(res.ptr - buf));
  }
  const int n = std::snprintf(buf, sizeof(buf), "%.6g", static_cast<double>(value));
  if (n > 0) {
    return std::string(buf, static_cast<size_t>(n));
  }
  return "0";
}

bool parse_float(std::string_view sv, float& out) {
  sv = trim_ascii(sv);
  if (sv.empty()) {
    return false;
  }
  float val = 0.0f;
  const auto res = std::from_chars(sv.data(), sv.data() + sv.size(), val);
  if (res.ec == std::errc{} && res.ptr == sv.data() + sv.size() && std::isfinite(val)) {
    out = val;
    return true;
  }
  return false;
}

bool parse_int(std::string_view sv, int& out) {
  sv = trim_ascii(sv);
  if (sv.empty()) {
    return false;
  }
  int val = 0;
  const auto res = std::from_chars(sv.data(), sv.data() + sv.size(), val);
  if (res.ec == std::errc{} && res.ptr == sv.data() + sv.size()) {
    out = val;
    return true;
  }
  return false;
}

bool parse_bool(std::string_view sv, bool& out) {
  sv = trim_ascii(sv);
  if (iequals_ascii(sv, "true") || sv == "1" || iequals_ascii(sv, "yes") ||
      iequals_ascii(sv, "on")) {
    out = true;
    return true;
  }
  if (iequals_ascii(sv, "false") || sv == "0" || iequals_ascii(sv, "no") ||
      iequals_ascii(sv, "off")) {
    out = false;
    return true;
  }
  return false;
}

const char* vad_mode_to_str(VadMode mode) {
  switch (mode) {
    case VadMode::RawDbGate:
      return "raw_db_gate";
    case VadMode::SmartVoice:
    default:
      return "smart_voice";
  }
}

bool parse_vad_mode(std::string_view sv, VadMode& out) {
  sv = trim_ascii(sv);
  if (iequals_ascii(sv, "smart_voice") || iequals_ascii(sv, "smartvoice") || sv == "0") {
    out = VadMode::SmartVoice;
    return true;
  }
  if (iequals_ascii(sv, "raw_db_gate") || iequals_ascii(sv, "rawdbgate") || sv == "1") {
    out = VadMode::RawDbGate;
    return true;
  }
  return false;
}

const char* channel_mode_to_str(ChannelMode mode) {
  switch (mode) {
    case ChannelMode::LeftCh1:
      return "left_ch1";
    case ChannelMode::RightCh2:
      return "right_ch2";
    case ChannelMode::AutoMax:
    default:
      return "auto_max";
  }
}

bool parse_channel_mode(std::string_view sv, ChannelMode& out) {
  sv = trim_ascii(sv);
  if (iequals_ascii(sv, "auto_max") || iequals_ascii(sv, "automax") || sv == "0") {
    out = ChannelMode::AutoMax;
    return true;
  }
  if (iequals_ascii(sv, "left_ch1") || iequals_ascii(sv, "leftch1") || iequals_ascii(sv, "left") ||
      sv == "1") {
    out = ChannelMode::LeftCh1;
    return true;
  }
  if (iequals_ascii(sv, "right_ch2") || iequals_ascii(sv, "rightch2") ||
      iequals_ascii(sv, "right") || sv == "2") {
    out = ChannelMode::RightCh2;
    return true;
  }
  return false;
}

const char* focus_scope_to_str(FocusScope scope) {
  switch (scope) {
    case FocusScope::Global:
      return "global";
    case FocusScope::TargetGamesOnly:
      return "target_games_only";
    case FocusScope::Fullscreen:
    default:
      return "fullscreen";
  }
}

bool parse_focus_scope(std::string_view sv, FocusScope& out) {
  sv = trim_ascii(sv);
  if (iequals_ascii(sv, "global") || sv == "0") {
    out = FocusScope::Global;
    return true;
  }
  if (iequals_ascii(sv, "target_games_only") || iequals_ascii(sv, "targetgamesonly") || sv == "1") {
    out = FocusScope::TargetGamesOnly;
    return true;
  }
  if (iequals_ascii(sv, "fullscreen") || iequals_ascii(sv, "fullscreen_only") ||
      iequals_ascii(sv, "borderless") || sv == "2") {
    out = FocusScope::Fullscreen;
    return true;
  }
  return false;
}

const char* hud_mode_to_str(HudMode mode) {
  switch (mode) {
    case HudMode::Off:
      return "off";
    case HudMode::Always:
      return "always";
    case HudMode::MutedOnly:
    default:
      return "muted_only";
  }
}

bool parse_hud_mode(std::string_view sv, HudMode& out) {
  sv = trim_ascii(sv);
  if (iequals_ascii(sv, "off") || sv == "0") {
    out = HudMode::Off;
    return true;
  }
  if (iequals_ascii(sv, "muted_only") || iequals_ascii(sv, "mutedonly") || sv == "1") {
    out = HudMode::MutedOnly;
    return true;
  }
  if (iequals_ascii(sv, "always") || sv == "2") {
    out = HudMode::Always;
    return true;
  }
  return false;
}

const char* hud_corner_to_str(HudCorner corner) {
  switch (corner) {
    case HudCorner::TopLeft:
      return "top_left";
    case HudCorner::BottomLeft:
      return "bottom_left";
    case HudCorner::BottomRight:
      return "bottom_right";
    case HudCorner::TopRight:
    default:
      return "top_right";
  }
}

bool parse_hud_corner(std::string_view sv, HudCorner& out) {
  sv = trim_ascii(sv);
  if (iequals_ascii(sv, "top_left") || iequals_ascii(sv, "topleft") || sv == "0") {
    out = HudCorner::TopLeft;
    return true;
  }
  if (iequals_ascii(sv, "top_right") || iequals_ascii(sv, "topright") || sv == "1") {
    out = HudCorner::TopRight;
    return true;
  }
  if (iequals_ascii(sv, "bottom_left") || iequals_ascii(sv, "bottomleft") || sv == "2") {
    out = HudCorner::BottomLeft;
    return true;
  }
  if (iequals_ascii(sv, "bottom_right") || iequals_ascii(sv, "bottomright") || sv == "3") {
    out = HudCorner::BottomRight;
    return true;
  }
  return false;
}

struct NamedVkEntry {
  uint32_t vk;
  const char* name;
};

constexpr NamedVkEntry kNamedVks[] = {
    {0, "None"},
    {VK_XBUTTON1, "Mouse4"},
    {VK_XBUTTON2, "Mouse5"},
    {VK_MBUTTON, "MiddleMouse"},
    {VK_CAPITAL, "CapsLock"},
    {VK_TAB, "Tab"},
    {VK_SPACE, "Space"},
    {VK_OEM_3, "Tilde"},
    {VK_LMENU, "LAlt"},
    {VK_RMENU, "RAlt"},
    {VK_MENU, "Alt"},
    {VK_LCONTROL, "LCtrl"},
    {VK_RCONTROL, "RCtrl"},
    {VK_CONTROL, "Ctrl"},
    {VK_LSHIFT, "LShift"},
    {VK_RSHIFT, "RShift"},
    {VK_SHIFT, "Shift"},
    {VK_PAUSE, "Pause"},
    {VK_SCROLL, "ScrollLock"},
    {VK_INSERT, "Insert"},
    {VK_DELETE, "Delete"},
    {VK_HOME, "Home"},
    {VK_END, "End"},
    {VK_PRIOR, "PgUp"},
    {VK_NEXT, "PgDn"},
    {VK_ESCAPE, "Escape"},
    {VK_RETURN, "Enter"},
};

std::wstring get_current_exe_dir() {
  std::wstring buf(MAX_PATH, L'\0');
  for (;;) {
    const DWORD len = GetModuleFileNameW(nullptr, buf.data(), static_cast<DWORD>(buf.size()));
    if (len == 0) {
      return {};
    }
    if (len < buf.size() - 1) {
      buf.resize(len);
      break;
    }
    if (buf.size() >= 32768) {
      return {};
    }
    buf.resize(buf.size() * 2);
  }
  const size_t slash = buf.find_last_of(L"\\/");
  if (slash == std::wstring::npos) {
    return {};
  }
  return buf.substr(0, slash);
}

std::wstring get_roaming_appdata_dir() {
  const DWORD needed = GetEnvironmentVariableW(L"APPDATA", nullptr, 0);
  if (needed > 1) {
    std::wstring env_val(needed, L'\0');
    const DWORD got = GetEnvironmentVariableW(L"APPDATA", env_val.data(), needed);
    if (got > 0 && got < needed) {
      env_val.resize(got);
      return env_val;
    }
  }

  PWSTR known = nullptr;
  if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_RoamingAppData, 0, nullptr, &known)) &&
      known != nullptr) {
    std::wstring result(known);
    CoTaskMemFree(known);
    return result;
  }
  return {};
}

}  // namespace

void clamp_config(AppConfig& cfg) {
  if (cfg.vad_mode != VadMode::SmartVoice && cfg.vad_mode != VadMode::RawDbGate) {
    cfg.vad_mode = VadMode::SmartVoice;
  }

  if (!std::isfinite(cfg.open_threshold_db)) {
    cfg.open_threshold_db = -36.0f;
  }
  cfg.open_threshold_db = std::clamp(cfg.open_threshold_db, -60.0f, -6.0f);

  if (!std::isfinite(cfg.close_threshold_db)) {
    cfg.close_threshold_db = -42.0f;
  }
  const float max_close = std::min(-8.0f, cfg.open_threshold_db - 1.0f);
  cfg.close_threshold_db = std::clamp(cfg.close_threshold_db, -65.0f, max_close);

  cfg.hold_ms = std::clamp(cfg.hold_ms, 40, 1500);
  cfg.attack_confirm_ms = std::clamp(cfg.attack_confirm_ms, 0, 60);

  if (cfg.max_hold_sec <= 0) {
    cfg.max_hold_sec = 0;
  } else {
    cfg.max_hold_sec = std::clamp(cfg.max_hold_sec, 5, 120);
  }

  if (cfg.channel_mode != ChannelMode::AutoMax && cfg.channel_mode != ChannelMode::LeftCh1 &&
      cfg.channel_mode != ChannelMode::RightCh2) {
    cfg.channel_mode = ChannelMode::AutoMax;
  }

  if (cfg.ptt_vk > 0xFFu) {
    cfg.ptt_vk = 0;
  }
  if (cfg.mute_vk > 0xFFu) {
    cfg.mute_vk = 0;
  }
  if (cfg.cough_mute_vk > 0xFFu) {
    cfg.cough_mute_vk = 0;
  }

  if (cfg.focus_scope != FocusScope::Global && cfg.focus_scope != FocusScope::TargetGamesOnly &&
      cfg.focus_scope != FocusScope::Fullscreen) {
    cfg.focus_scope = FocusScope::Fullscreen;
  }

  cfg.cue_volume_pct = std::clamp(cfg.cue_volume_pct, 0, 100);

  if (cfg.hud_mode != HudMode::Off && cfg.hud_mode != HudMode::MutedOnly &&
      cfg.hud_mode != HudMode::Always) {
    cfg.hud_mode = HudMode::MutedOnly;
  }

  if (cfg.hud_corner != HudCorner::TopLeft && cfg.hud_corner != HudCorner::TopRight &&
      cfg.hud_corner != HudCorner::BottomLeft && cfg.hud_corner != HudCorner::BottomRight) {
    cfg.hud_corner = HudCorner::TopRight;
  }
}

std::string serialize_config_ini(const AppConfig& cfg) {
  std::string out;
  out.reserve(1024);

  out += "; OpenMic configuration\n";
  out += "[Audio]\n";
  out += "vad_mode=" + std::string(vad_mode_to_str(cfg.vad_mode)) + "\n";
  out += "open_threshold_db=" + format_float(cfg.open_threshold_db) + "\n";
  out += "close_threshold_db=" + format_float(cfg.close_threshold_db) + "\n";
  out += "hold_ms=" + std::to_string(cfg.hold_ms) + "\n";
  out += "attack_confirm_ms=" + std::to_string(cfg.attack_confirm_ms) + "\n";
  out += "max_hold_sec=" + std::to_string(cfg.max_hold_sec) + "\n";
  out += "audio_device_id=" + sanitize_ini_value(wide_to_utf8(cfg.audio_device_id)) + "\n";
  out += "channel_mode=" + std::string(channel_mode_to_str(cfg.channel_mode)) + "\n";

  out += "\n[Keybinds]\n";
  out += "ptt_key=" + vk_to_display_name(cfg.ptt_vk) + "\n";
  out += "mute_key=" + vk_to_display_name(cfg.mute_vk) + "\n";
  out += "cough_mute_key=" + vk_to_display_name(cfg.cough_mute_vk) + "\n";
  out += "swallow_mute_key=" + std::string(cfg.swallow_mute_key ? "true" : "false") + "\n";
  out += "chat_guard_enter=" + std::string(cfg.chat_guard_enter ? "true" : "false") + "\n";

  out += "\n[Focus]\n";
  out += "focus_scope=" + std::string(focus_scope_to_str(cfg.focus_scope)) + "\n";
  out += "target_games=";
  for (size_t i = 0; i < cfg.target_games.size(); ++i) {
    if (i > 0) {
      out.push_back(',');
    }
    out += sanitize_ini_value(wide_to_utf8(cfg.target_games[i]));
  }
  out += "\n";

  out += "\n[Feedback]\n";
  out += "cue_volume_pct=" + std::to_string(cfg.cue_volume_pct) + "\n";
  out += "ptt_click_cue=" + std::string(cfg.ptt_click_cue ? "true" : "false") + "\n";
  out += "custom_mute_wav=" + sanitize_ini_value(wide_to_utf8(cfg.custom_mute_wav)) + "\n";
  out += "custom_unmute_wav=" + sanitize_ini_value(wide_to_utf8(cfg.custom_unmute_wav)) + "\n";
  out += "hud_mode=" + std::string(hud_mode_to_str(cfg.hud_mode)) + "\n";
  out += "hud_corner=" + std::string(hud_corner_to_str(cfg.hud_corner)) + "\n";

  out += "\n[Window]\n";
  out += "start_minimized=" + std::string(cfg.start_minimized ? "true" : "false") + "\n";
  out += "launch_at_startup=" + std::string(cfg.launch_at_startup ? "true" : "false") + "\n";
  out += "close_to_tray=" + std::string(cfg.close_to_tray ? "true" : "false") + "\n";

  return out;
}

AppConfig parse_config_ini(std::string_view ini_text) {
  AppConfig cfg;

  if (ini_text.size() >= 3 && static_cast<unsigned char>(ini_text[0]) == 0xEF &&
      static_cast<unsigned char>(ini_text[1]) == 0xBB &&
      static_cast<unsigned char>(ini_text[2]) == 0xBF) {
    ini_text.remove_prefix(3);
  }

  std::string section;
  size_t pos = 0;
  while (pos < ini_text.size()) {
    size_t eol = ini_text.find('\n', pos);
    if (eol == std::string_view::npos) {
      eol = ini_text.size();
    }
    std::string_view line = trim_ascii(ini_text.substr(pos, eol - pos));
    pos = (eol < ini_text.size()) ? (eol + 1) : ini_text.size();

    if (line.empty() || line.front() == ';' || line.front() == '#') {
      continue;
    }

    if (line.front() == '[' && line.back() == ']') {
      std::string_view sec = trim_ascii(line.substr(1, line.size() - 2));
      section.assign(sec.begin(), sec.end());
      continue;
    }

    const size_t eq = line.find('=');
    if (eq == std::string_view::npos) {
      continue;
    }

    const std::string_view key = trim_ascii(line.substr(0, eq));
    const std::string_view val = trim_ascii(line.substr(eq + 1));
    if (key.empty()) {
      continue;
    }

    const bool in_audio = section.empty() || iequals_ascii(section, "Audio");
    const bool in_keybinds = section.empty() || iequals_ascii(section, "Keybinds");
    const bool in_focus = section.empty() || iequals_ascii(section, "Focus");
    const bool in_feedback = section.empty() || iequals_ascii(section, "Feedback");
    const bool in_window = section.empty() || iequals_ascii(section, "Window");

    if (in_audio) {
      if (iequals_ascii(key, "vad_mode")) {
        parse_vad_mode(val, cfg.vad_mode);
        continue;
      }
      if (iequals_ascii(key, "open_threshold_db")) {
        parse_float(val, cfg.open_threshold_db);
        continue;
      }
      if (iequals_ascii(key, "close_threshold_db")) {
        parse_float(val, cfg.close_threshold_db);
        continue;
      }
      if (iequals_ascii(key, "hold_ms")) {
        parse_int(val, cfg.hold_ms);
        continue;
      }
      if (iequals_ascii(key, "attack_confirm_ms")) {
        parse_int(val, cfg.attack_confirm_ms);
        continue;
      }
      if (iequals_ascii(key, "max_hold_sec")) {
        parse_int(val, cfg.max_hold_sec);
        continue;
      }
      if (iequals_ascii(key, "audio_device_id")) {
        cfg.audio_device_id = utf8_to_wide(val);
        continue;
      }
      if (iequals_ascii(key, "channel_mode")) {
        parse_channel_mode(val, cfg.channel_mode);
        continue;
      }
    }

    if (in_keybinds) {
      if (iequals_ascii(key, "ptt_key") || iequals_ascii(key, "ptt_vk")) {
        cfg.ptt_vk = display_name_to_vk(val);
        continue;
      }
      if (iequals_ascii(key, "mute_key") || iequals_ascii(key, "mute_vk")) {
        cfg.mute_vk = display_name_to_vk(val);
        continue;
      }
      if (iequals_ascii(key, "cough_mute_key") || iequals_ascii(key, "cough_mute_vk")) {
        cfg.cough_mute_vk = display_name_to_vk(val);
        continue;
      }
      if (iequals_ascii(key, "swallow_mute_key")) {
        parse_bool(val, cfg.swallow_mute_key);
        continue;
      }
      if (iequals_ascii(key, "chat_guard_enter")) {
        parse_bool(val, cfg.chat_guard_enter);
        continue;
      }
    }

    if (in_focus) {
      if (iequals_ascii(key, "focus_scope")) {
        parse_focus_scope(val, cfg.focus_scope);
        continue;
      }
      if (iequals_ascii(key, "target_games")) {
        cfg.target_games.clear();
        size_t start = 0;
        while (start < val.size()) {
          size_t comma = val.find(',', start);
          if (comma == std::string_view::npos) {
            comma = val.size();
          }
          const std::string_view token = trim_ascii(val.substr(start, comma - start));
          if (!token.empty()) {
            cfg.target_games.push_back(utf8_to_wide(token));
          }
          start = (comma < val.size()) ? (comma + 1) : val.size();
        }
        continue;
      }
    }

    if (in_feedback) {
      if (iequals_ascii(key, "cue_volume_pct")) {
        parse_int(val, cfg.cue_volume_pct);
        continue;
      }
      if (iequals_ascii(key, "ptt_click_cue")) {
        parse_bool(val, cfg.ptt_click_cue);
        continue;
      }
      if (iequals_ascii(key, "custom_mute_wav")) {
        cfg.custom_mute_wav = utf8_to_wide(val);
        continue;
      }
      if (iequals_ascii(key, "custom_unmute_wav")) {
        cfg.custom_unmute_wav = utf8_to_wide(val);
        continue;
      }
      if (iequals_ascii(key, "hud_mode")) {
        parse_hud_mode(val, cfg.hud_mode);
        continue;
      }
      if (iequals_ascii(key, "hud_corner")) {
        parse_hud_corner(val, cfg.hud_corner);
        continue;
      }
    }

    if (in_window) {
      if (iequals_ascii(key, "start_minimized")) {
        parse_bool(val, cfg.start_minimized);
        continue;
      }
      if (iequals_ascii(key, "launch_at_startup")) {
        parse_bool(val, cfg.launch_at_startup);
        continue;
      }
      if (iequals_ascii(key, "close_to_tray")) {
        parse_bool(val, cfg.close_to_tray);
        continue;
      }
    }
  }

  clamp_config(cfg);
  return cfg;
}

std::wstring resolve_config_path() {
  const std::wstring exe_dir = get_current_exe_dir();
  if (!exe_dir.empty()) {
    const std::wstring portable_path = exe_dir + L"\\open-mic.ini";
    const DWORD attrs = GetFileAttributesW(portable_path.c_str());
    if (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) == 0) {
      return portable_path;
    }
  }

  const std::wstring appdata = get_roaming_appdata_dir();
  if (!appdata.empty()) {
    return appdata + L"\\OpenMic\\config.ini";
  }

  if (!exe_dir.empty()) {
    return exe_dir + L"\\open-mic.ini";
  }
  return L"open-mic.ini";
}

AppConfig load_config_file(const std::wstring& path) {
  AppConfig cfg;
  if (path.empty()) {
    clamp_config(cfg);
    return cfg;
  }

  HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                            OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (file == INVALID_HANDLE_VALUE) {
    clamp_config(cfg);
    return cfg;
  }

  LARGE_INTEGER size{};
  if (!GetFileSizeEx(file, &size) || size.QuadPart <= 0 ||
      static_cast<uint64_t>(size.QuadPart) > kMaxConfigFileBytes) {
    CloseHandle(file);
    clamp_config(cfg);
    return cfg;
  }

  std::string content(static_cast<size_t>(size.QuadPart), '\0');
  size_t total_read = 0;
  while (total_read < content.size()) {
    const DWORD to_read = static_cast<DWORD>(content.size() - total_read);
    DWORD chunk = 0;
    if (!ReadFile(file, content.data() + total_read, to_read, &chunk, nullptr) || chunk == 0) {
      break;
    }
    total_read += chunk;
  }
  CloseHandle(file);
  content.resize(total_read);

  return parse_config_ini(content);
}

bool save_config_file(const std::wstring& path, const AppConfig& cfg) {
  if (path.empty()) {
    return false;
  }

  std::error_code ec;
  const std::filesystem::path target_path(path);
  const std::filesystem::path parent = target_path.parent_path();
  if (!parent.empty()) {
    std::filesystem::create_directories(parent, ec);
    if (ec) {
      return false;
    }
  }

  AppConfig clamped = cfg;
  clamp_config(clamped);
  const std::string data = serialize_config_ini(clamped);

  const std::wstring tmp_path = path + L".tmp";
  HANDLE file = CreateFileW(tmp_path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                            FILE_ATTRIBUTE_NORMAL, nullptr);
  if (file == INVALID_HANDLE_VALUE) {
    return false;
  }

  bool write_ok = true;
  size_t total_written = 0;
  while (total_written < data.size()) {
    const DWORD to_write = static_cast<DWORD>(data.size() - total_written);
    DWORD written = 0;
    if (!WriteFile(file, data.data() + total_written, to_write, &written, nullptr) ||
        written == 0) {
      write_ok = false;
      break;
    }
    total_written += written;
  }

  if (write_ok) {
    FlushFileBuffers(file);
  }
  CloseHandle(file);

  if (!write_ok) {
    DeleteFileW(tmp_path.c_str());
    return false;
  }

  if (!MoveFileExW(tmp_path.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING)) {
    DeleteFileW(tmp_path.c_str());
    return false;
  }

  return true;
}

bool set_windows_startup_enabled(bool enabled, const std::wstring& exe_path) {
  if (enabled) {
    if (exe_path.empty()) {
      return false;
    }
    HKEY hkey = nullptr;
    const LONG open_res =
        RegCreateKeyExW(HKEY_CURRENT_USER, kStartupRunKey, 0, nullptr, REG_OPTION_NON_VOLATILE,
                        KEY_SET_VALUE, nullptr, &hkey, nullptr);
    if (open_res != ERROR_SUCCESS) {
      return false;
    }

    const std::wstring value = L"\"" + exe_path + L"\" --minimized";
    const DWORD byte_len = static_cast<DWORD>((value.size() + 1) * sizeof(wchar_t));
    const LONG set_res = RegSetValueExW(hkey, kStartupValueName, 0, REG_SZ,
                                        reinterpret_cast<const BYTE*>(value.c_str()), byte_len);
    RegCloseKey(hkey);
    return set_res == ERROR_SUCCESS;
  }

  HKEY hkey = nullptr;
  const LONG open_res = RegOpenKeyExW(HKEY_CURRENT_USER, kStartupRunKey, 0, KEY_SET_VALUE, &hkey);
  if (open_res == ERROR_FILE_NOT_FOUND) {
    return true;
  }
  if (open_res != ERROR_SUCCESS) {
    return false;
  }

  const LONG del_res = RegDeleteValueW(hkey, kStartupValueName);
  RegCloseKey(hkey);
  return del_res == ERROR_SUCCESS || del_res == ERROR_FILE_NOT_FOUND;
}

bool is_windows_startup_enabled() {
  HKEY hkey = nullptr;
  const LONG open_res = RegOpenKeyExW(HKEY_CURRENT_USER, kStartupRunKey, 0, KEY_QUERY_VALUE, &hkey);
  if (open_res != ERROR_SUCCESS) {
    return false;
  }

  DWORD type = 0;
  DWORD byte_len = 0;
  const LONG query_res =
      RegQueryValueExW(hkey, kStartupValueName, nullptr, &type, nullptr, &byte_len);
  RegCloseKey(hkey);
  return query_res == ERROR_SUCCESS && (type == REG_SZ || type == REG_EXPAND_SZ) &&
         byte_len > sizeof(wchar_t);
}

std::string vk_to_display_name(uint32_t vk) {
  if (vk >= VK_F1 && vk <= VK_F24) {
    return "F" + std::to_string(vk - VK_F1 + 1);
  }
  if (vk >= 'A' && vk <= 'Z') {
    return std::string(1, static_cast<char>(vk));
  }
  if (vk >= '0' && vk <= '9') {
    return std::string(1, static_cast<char>(vk));
  }
  if (vk >= VK_NUMPAD0 && vk <= VK_NUMPAD9) {
    return "Numpad" + std::to_string(vk - VK_NUMPAD0);
  }

  for (const auto& entry : kNamedVks) {
    if (entry.vk == vk) {
      return entry.name;
    }
  }

  char buf[16]{};
  std::snprintf(buf, sizeof(buf), "VK_0x%02X", vk & 0xFFu);
  return std::string(buf);
}

uint32_t display_name_to_vk(std::string_view name) {
  name = trim_ascii(name);
  if (name.empty()) {
    return 0;
  }

  if (name.size() == 1) {
    const char ch = name[0];
    if (ch >= 'a' && ch <= 'z') {
      return static_cast<uint32_t>(ch - 'a' + 'A');
    }
    if ((ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9')) {
      return static_cast<uint32_t>(ch);
    }
  }

  if ((name[0] == 'F' || name[0] == 'f') && name.size() >= 2 && name.size() <= 3) {
    int fn = 0;
    if (parse_int(name.substr(1), fn) && fn >= 1 && fn <= 24) {
      return static_cast<uint32_t>(VK_F1 + fn - 1);
    }
  }

  if (name.size() == 7 && iequals_ascii(name.substr(0, 6), "Numpad") && name[6] >= '0' &&
      name[6] <= '9') {
    return static_cast<uint32_t>(VK_NUMPAD0 + (name[6] - '0'));
  }

  for (const auto& entry : kNamedVks) {
    if (iequals_ascii(name, entry.name)) {
      return entry.vk;
    }
  }

  if (iequals_ascii(name, "PageUp")) {
    return VK_PRIOR;
  }
  if (iequals_ascii(name, "PageDown")) {
    return VK_NEXT;
  }

  std::string_view hex_part;
  if (name.size() > 5 && iequals_ascii(name.substr(0, 5), "VK_0x")) {
    hex_part = name.substr(5);
  } else if (name.size() > 2 && iequals_ascii(name.substr(0, 2), "0x")) {
    hex_part = name.substr(2);
  }
  if (!hex_part.empty()) {
    uint32_t val = 0;
    const auto res = std::from_chars(hex_part.data(), hex_part.data() + hex_part.size(), val, 16);
    if (res.ec == std::errc{} && res.ptr == hex_part.data() + hex_part.size() && val <= 0xFFu) {
      return val;
    }
  }

  return 0;
}

bool is_printable_vk(uint32_t vk) {
  if (vk >= 'A' && vk <= 'Z') {
    return true;
  }
  if (vk >= '0' && vk <= '9') {
    return true;
  }
  if (vk == VK_SPACE) {
    return true;
  }
  switch (vk) {
    case VK_OEM_1:
    case VK_OEM_PLUS:
    case VK_OEM_COMMA:
    case VK_OEM_MINUS:
    case VK_OEM_PERIOD:
    case VK_OEM_2:
    case VK_OEM_3:
    case VK_OEM_4:
    case VK_OEM_5:
    case VK_OEM_6:
    case VK_OEM_7:
    case VK_OEM_8:
      return true;
    default:
      return false;
  }
}

std::wstring utf8_to_wide(std::string_view utf8) {
  if (utf8.empty()) {
    return {};
  }
  const int len =
      MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
  if (len <= 0) {
    return {};
  }
  std::wstring out(static_cast<size_t>(len), L'\0');
  const int written =
      MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), out.data(), len);
  if (written <= 0) {
    return {};
  }
  return out;
}

std::string wide_to_utf8(std::wstring_view wide) {
  if (wide.empty()) {
    return {};
  }
  const int len = WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()),
                                      nullptr, 0, nullptr, nullptr);
  if (len <= 0) {
    return {};
  }
  std::string out(static_cast<size_t>(len), '\0');
  const int written = WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()),
                                          out.data(), len, nullptr, nullptr);
  if (written <= 0) {
    return {};
  }
  return out;
}

}  // namespace openmic
