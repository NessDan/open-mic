#include "openmic/config.h"

namespace openmic {

void clamp_config(AppConfig& /*cfg*/) {}

std::string serialize_config_ini(const AppConfig& /*cfg*/) { return {}; }

AppConfig parse_config_ini(std::string_view /*ini_text*/) { return {}; }

std::wstring resolve_config_path() { return L"open-mic.ini"; }

AppConfig load_config_file(const std::wstring& /*path*/) { return {}; }

bool save_config_file(const std::wstring& /*path*/, const AppConfig& /*cfg*/) { return false; }

bool set_windows_startup_enabled(bool /*enabled*/, const std::wstring& /*exe_path*/) {
  return false;
}

bool is_windows_startup_enabled() { return false; }

std::string vk_to_display_name(uint32_t /*vk*/) { return "None"; }

uint32_t display_name_to_vk(std::string_view /*name*/) { return 0; }

bool is_printable_vk(uint32_t /*vk*/) { return false; }

std::wstring utf8_to_wide(std::string_view /*utf8*/) { return {}; }

std::string wide_to_utf8(std::wstring_view /*wide*/) { return {}; }

}  // namespace openmic
