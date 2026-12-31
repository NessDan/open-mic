#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <msi.h>
#include <msiquery.h>
#include <objidl.h>
#include <shellapi.h>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <string_view>
#include <vector>

namespace {

constexpr wchar_t kUpgradeCode[] = L"{3E8F61D0-94B2-4A77-8C15-D4E10F9B2026}";
constexpr wchar_t kProductCodeV100[] = L"{8D4A92E1-6C53-4E9F-9B31-52F0C4A10001}";
constexpr wchar_t kCompMainGuid[] = L"{A19B4C10-5D21-4F43-8E72-1B3C9A700101}";
constexpr wchar_t kCompShortcutGuid[] = L"{A19B4C10-5D21-4F43-8E72-1B3C9A700102}";

// Summary Information Property IDs (Windows Installer standard).
constexpr UINT kPidCodepage = 1;
constexpr UINT kPidTitle = 2;
constexpr UINT kPidSubject = 3;
constexpr UINT kPidAuthor = 4;
constexpr UINT kPidKeywords = 5;
constexpr UINT kPidComments = 6;
constexpr UINT kPidTemplate = 7;
constexpr UINT kPidRevNumber = 9;
constexpr UINT kPidCreateDtm = 12;
constexpr UINT kPidLastSaveDtm = 13;
constexpr UINT kPidPageCount = 14;
constexpr UINT kPidWordCount = 15;
constexpr UINT kPidAppName = 18;
constexpr UINT kPidSecurity = 19;

struct MsiHandleGuard {
  MSIHANDLE handle = 0;
  ~MsiHandleGuard() {
    if (handle != 0) {
      MsiCloseHandle(handle);
    }
  }
  MsiHandleGuard() = default;
  explicit MsiHandleGuard(MSIHANDLE h) : handle(h) {}
  MsiHandleGuard(const MsiHandleGuard&) = delete;
  MsiHandleGuard& operator=(const MsiHandleGuard&) = delete;
};

std::string wide_to_utf8(std::wstring_view w) {
  if (w.empty()) return {};
  const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0,
                                    nullptr, nullptr);
  if (n <= 0) return {};
  std::string out(static_cast<size_t>(n), '\0');
  WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), out.data(), n, nullptr,
                      nullptr);
  return out;
}

uint64_t fnv1a_64(const uint8_t* data, size_t len, uint64_t seed) {
  uint64_t h = seed;
  for (size_t i = 0; i < len; ++i) {
    h ^= static_cast<uint64_t>(data[i]);
    h *= 1099511628211ull;
  }
  return h;
}

std::wstring make_deterministic_guid(const std::string& seed_tag, const uint8_t* extra,
                                     size_t extra_len) {
  uint64_t hi = fnv1a_64(reinterpret_cast<const uint8_t*>(seed_tag.data()), seed_tag.size(),
                         14695981039346656037ull);
  uint64_t lo = fnv1a_64(reinterpret_cast<const uint8_t*>(seed_tag.data()), seed_tag.size(),
                         0x9E3779B97F4A7C15ull);
  if (extra != nullptr && extra_len > 0) {
    hi = fnv1a_64(extra, extra_len, hi);
    lo = fnv1a_64(extra, extra_len, lo ^ 0xA5A5A5A55A5A5A5Aull);
  }
  // Set RFC-4122 version 5 and variant 10xx bits.
  uint8_t b[16]{};
  for (int i = 0; i < 8; ++i) {
    b[i] = static_cast<uint8_t>((hi >> (56 - i * 8)) & 0xFFu);
    b[8 + i] = static_cast<uint8_t>((lo >> (56 - i * 8)) & 0xFFu);
  }
  b[6] = static_cast<uint8_t>((b[6] & 0x0Fu) | 0x50u);
  b[8] = static_cast<uint8_t>((b[8] & 0x3Fu) | 0x80u);

  wchar_t buf[48]{};
  std::swprintf(buf, 48, L"{%02X%02X%02X%02X-%02X%02X-%02X%02X-%02X%02X-%02X%02X%02X%02X%02X%02X}",
                b[0], b[1], b[2], b[3], b[4], b[5], b[6], b[7], b[8], b[9], b[10], b[11], b[12],
                b[13], b[14], b[15]);
  return buf;
}

std::wstring product_code_for_version(const std::wstring& version) {
  if (version == L"1.0.0") {
    return kProductCodeV100;
  }
  const std::string tag = "NessDan.OpenMic.Product:" + wide_to_utf8(version);
  return make_deterministic_guid(tag, nullptr, 0);
}

bool exec_sql(MSIHANDLE db, const wchar_t* sql) {
  MsiHandleGuard view;
  UINT rc = MsiDatabaseOpenViewW(db, sql, &view.handle);
  if (rc != ERROR_SUCCESS) {
    std::wcerr << L"[make_msi] MsiDatabaseOpenViewW failed (" << rc << L") for SQL:\n  " << sql
               << L"\n";
    return false;
  }
  rc = MsiViewExecute(view.handle, 0);
  if (rc != ERROR_SUCCESS) {
    std::wcerr << L"[make_msi] MsiViewExecute failed (" << rc << L") for SQL:\n  " << sql << L"\n";
    return false;
  }
  return true;
}

bool insert_stream_row(MSIHANDLE db, const wchar_t* select_sql, const wchar_t* key_name,
                       const std::filesystem::path& file_path) {
  MsiHandleGuard view;
  UINT rc = MsiDatabaseOpenViewW(db, select_sql, &view.handle);
  if (rc != ERROR_SUCCESS) {
    std::wcerr << L"[make_msi] Stream OpenView failed (" << rc << L"): " << select_sql << L"\n";
    return false;
  }
  rc = MsiViewExecute(view.handle, 0);
  if (rc != ERROR_SUCCESS) {
    std::wcerr << L"[make_msi] Stream ViewExecute failed (" << rc << L"): " << select_sql << L"\n";
    return false;
  }

  MsiHandleGuard rec(MsiCreateRecord(2));
  if (rec.handle == 0) {
    std::wcerr << L"[make_msi] MsiCreateRecord(2) failed\n";
    return false;
  }
  rc = MsiRecordSetStringW(rec.handle, 1, key_name);
  if (rc != ERROR_SUCCESS) {
    std::wcerr << L"[make_msi] MsiRecordSetStringW failed (" << rc << L") for " << key_name
               << L"\n";
    return false;
  }
  const std::wstring abs_str = std::filesystem::absolute(file_path).wstring();
  rc = MsiRecordSetStreamW(rec.handle, 2, abs_str.c_str());
  if (rc != ERROR_SUCCESS) {
    std::wcerr << L"[make_msi] MsiRecordSetStreamW failed (" << rc << L") for " << abs_str << L"\n";
    return false;
  }
  rc = MsiViewModify(view.handle, MSIMODIFY_INSERT, rec.handle);
  if (rc != ERROR_SUCCESS) {
    std::wcerr << L"[make_msi] MsiViewModify(INSERT) failed (" << rc << L") for " << key_name
               << L"\n";
    return false;
  }
  return true;
}

bool insert_property(MSIHANDLE db, const wchar_t* prop, const std::wstring& val) {
  MsiHandleGuard view;
  UINT rc = MsiDatabaseOpenViewW(db, L"SELECT `Property`, `Value` FROM `Property`", &view.handle);
  if (rc != ERROR_SUCCESS || MsiViewExecute(view.handle, 0) != ERROR_SUCCESS) {
    return false;
  }
  MsiHandleGuard rec(MsiCreateRecord(2));
  MsiRecordSetStringW(rec.handle, 1, prop);
  MsiRecordSetStringW(rec.handle, 2, val.c_str());
  rc = MsiViewModify(view.handle, MSIMODIFY_INSERT, rec.handle);
  if (rc != ERROR_SUCCESS) {
    std::wcerr << L"[make_msi] Failed inserting Property " << prop << L" (rc=" << rc << L")\n";
    return false;
  }
  return true;
}

bool insert_sequence(MSIHANDLE db, const wchar_t* table, const wchar_t* action,
                     const wchar_t* condition, int seq) {
  std::wstring sql = L"SELECT `Action`, `Condition`, `Sequence` FROM `";
  sql += table;
  sql += L"`";
  MsiHandleGuard view;
  UINT rc = MsiDatabaseOpenViewW(db, sql.c_str(), &view.handle);
  if (rc != ERROR_SUCCESS || MsiViewExecute(view.handle, 0) != ERROR_SUCCESS) {
    return false;
  }
  MsiHandleGuard rec(MsiCreateRecord(3));
  MsiRecordSetStringW(rec.handle, 1, action);
  if (condition != nullptr && condition[0] != L'\0') {
    MsiRecordSetStringW(rec.handle, 2, condition);
  }
  MsiRecordSetInteger(rec.handle, 3, seq);
  rc = MsiViewModify(view.handle, MSIMODIFY_INSERT, rec.handle);
  if (rc != ERROR_SUCCESS) {
    std::wcerr << L"[make_msi] Failed inserting " << table << L"." << action << L" (rc=" << rc
               << L")\n";
    return false;
  }
  return true;
}

bool run_makecab(const std::filesystem::path& temp_dir, const std::filesystem::path& exe_path,
                 const std::filesystem::path& license_path,
                 const std::filesystem::path& readme_path, std::filesystem::path& out_cab_path) {
  const std::filesystem::path ddf_path = temp_dir / L"openmic.ddf";
  out_cab_path = temp_dir / L"openmic.cab";

  {
    std::ofstream ddf(ddf_path, std::ios::binary | std::ios::trunc);
    if (!ddf) {
      std::wcerr << L"[make_msi] Failed to open DDF file: " << ddf_path.wstring() << L"\n";
      return false;
    }
    ddf << ".OPTION EXPLICIT\r\n";
    ddf << ".Set CabinetNameTemplate=openmic.cab\r\n";
    ddf << ".Set DiskDirectoryTemplate=" << wide_to_utf8(temp_dir.wstring()) << "\r\n";
    ddf << ".Set Cabinet=on\r\n";
    ddf << ".Set Compress=on\r\n";
    ddf << ".Set CompressionType=MSZIP\r\n";
    ddf << ".Set MaxDiskSize=0\r\n";
    ddf << ".Set InfFileName=NUL\r\n";
    ddf << ".Set RptFileName=NUL\r\n";
    ddf << "\"" << wide_to_utf8(std::filesystem::absolute(exe_path).wstring())
        << "\" OpenMicExe\r\n";
    ddf << "\"" << wide_to_utf8(std::filesystem::absolute(license_path).wstring())
        << "\" LicenseFile\r\n";
    ddf << "\"" << wide_to_utf8(std::filesystem::absolute(readme_path).wstring())
        << "\" ReadmeFile\r\n";
  }

  wchar_t sys_dir[MAX_PATH]{};
  GetSystemDirectoryW(sys_dir, MAX_PATH);
  const std::wstring makecab_exe = std::wstring(sys_dir) + L"\\makecab.exe";
  std::wstring cmd = L"\"" + makecab_exe + L"\" /F \"" + ddf_path.wstring() + L"\"";

  STARTUPINFOW si{};
  si.cb = sizeof(si);
  PROCESS_INFORMATION pi{};
  if (!CreateProcessW(makecab_exe.c_str(), cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
                      nullptr, temp_dir.c_str(), &si, &pi)) {
    std::wcerr << L"[make_msi] CreateProcessW(makecab.exe) failed: " << GetLastError() << L"\n";
    return false;
  }
  WaitForSingleObject(pi.hProcess, 60000);
  DWORD exit_code = 1;
  GetExitCodeProcess(pi.hProcess, &exit_code);
  CloseHandle(pi.hThread);
  CloseHandle(pi.hProcess);

  if (exit_code != 0 || !std::filesystem::exists(out_cab_path)) {
    std::wcerr << L"[make_msi] makecab.exe exited with code " << exit_code << L"\n";
    return false;
  }
  return true;
}

bool read_file_bytes(const std::filesystem::path& path, std::vector<uint8_t>& out) {
  std::ifstream in(path, std::ios::binary | std::ios::ate);
  if (!in) return false;
  const std::streamsize sz = in.tellg();
  if (sz < 0) return false;
  out.resize(static_cast<size_t>(sz));
  in.seekg(0, std::ios::beg);
  return sz == 0 || static_cast<bool>(in.read(reinterpret_cast<char*>(out.data()), sz));
}

bool set_summary_info(MSIHANDLE db, const std::wstring& package_code) {
  MsiHandleGuard sum;
  UINT rc = MsiGetSummaryInformationW(db, nullptr, 20, &sum.handle);
  if (rc != ERROR_SUCCESS) {
    std::wcerr << L"[make_msi] MsiGetSummaryInformationW failed: " << rc << L"\n";
    return false;
  }

  FILETIME now_ft{};
  GetSystemTimeAsFileTime(&now_ft);

  auto set_i2 = [&](UINT pid, INT val) -> bool {
    return MsiSummaryInfoSetPropertyW(sum.handle, pid, VT_I2, val, nullptr, nullptr) ==
           ERROR_SUCCESS;
  };
  auto set_i4 = [&](UINT pid, INT val) -> bool {
    return MsiSummaryInfoSetPropertyW(sum.handle, pid, VT_I4, val, nullptr, nullptr) ==
           ERROR_SUCCESS;
  };
  auto set_str = [&](UINT pid, const wchar_t* s) -> bool {
    return MsiSummaryInfoSetPropertyW(sum.handle, pid, VT_LPSTR, 0, nullptr, s) == ERROR_SUCCESS;
  };
  auto set_ft = [&](UINT pid) -> bool {
    return MsiSummaryInfoSetPropertyW(sum.handle, pid, VT_FILETIME, 0, &now_ft, nullptr) ==
           ERROR_SUCCESS;
  };

  if (!set_i2(kPidCodepage, 1252) || !set_str(kPidTitle, L"Installation Database") ||
      !set_str(kPidSubject, L"OpenMic") || !set_str(kPidAuthor, L"NessDan") ||
      !set_str(kPidKeywords, L"Installer, MSI, OpenMic, Push-to-Talk, VAD") ||
      !set_str(kPidComments, L"OpenMic voice-activated Push-to-Talk utility") ||
      !set_str(kPidTemplate, L"x64;1033") || !set_str(kPidRevNumber, package_code.c_str()) ||
      !set_ft(kPidCreateDtm) || !set_ft(kPidLastSaveDtm) || !set_i4(kPidPageCount, 500) ||
      !set_i4(kPidWordCount, 10) || !set_str(kPidAppName, L"OpenMic MSI Builder") ||
      !set_i4(kPidSecurity, 2)) {
    std::wcerr << L"[make_msi] Failed setting SummaryInformation properties\n";
    return false;
  }

  rc = MsiSummaryInfoPersist(sum.handle);
  if (rc != ERROR_SUCCESS) {
    std::wcerr << L"[make_msi] MsiSummaryInfoPersist failed: " << rc << L"\n";
    return false;
  }
  return true;
}

}  // namespace

int wmain(int argc, wchar_t* argv[]) {
  std::filesystem::path out_msi;
  std::wstring version = L"1.1.0";
  std::filesystem::path exe_path;
  std::filesystem::path license_path;
  std::filesystem::path readme_path;
  std::filesystem::path icon_path;
  std::filesystem::path ca_dll_path;

  for (int i = 1; i < argc; ++i) {
    const std::wstring_view arg(argv[i]);
    auto next = [&]() -> const wchar_t* { return (i + 1 < argc) ? argv[++i] : nullptr; };
    if (arg == L"--out") {
      if (const wchar_t* v = next()) out_msi = v;
    } else if (arg == L"--version") {
      if (const wchar_t* v = next()) version = v;
    } else if (arg == L"--exe") {
      if (const wchar_t* v = next()) exe_path = v;
    } else if (arg == L"--license") {
      if (const wchar_t* v = next()) license_path = v;
    } else if (arg == L"--readme") {
      if (const wchar_t* v = next()) readme_path = v;
    } else if (arg == L"--icon") {
      if (const wchar_t* v = next()) icon_path = v;
    } else if (arg == L"--ca-dll") {
      if (const wchar_t* v = next()) ca_dll_path = v;
    }
  }

  if (out_msi.empty() || exe_path.empty() || license_path.empty() || readme_path.empty() ||
      icon_path.empty() || ca_dll_path.empty()) {
    std::wcerr << L"Usage: openmic_make_msi --out <msi> --version <X.Y.Z> --exe <exe> "
                  L"--license <license> --readme <readme> --icon <ico> --ca-dll <dll>\n";
    return 1;
  }

  for (const auto& req : {exe_path, license_path, readme_path, icon_path, ca_dll_path}) {
    if (!std::filesystem::exists(req)) {
      std::wcerr << L"[make_msi] Missing input file: " << req.wstring() << L"\n";
      return 1;
    }
  }

  std::error_code ec;
  if (out_msi.has_parent_path()) {
    std::filesystem::create_directories(out_msi.parent_path(), ec);
  }
  const std::filesystem::path abs_out_msi = std::filesystem::absolute(out_msi);

  wchar_t temp_root[MAX_PATH]{};
  GetTempPathW(MAX_PATH, temp_root);
  const std::filesystem::path temp_dir =
      std::filesystem::path(temp_root) / (L"openmic_msi_" + std::to_wstring(GetCurrentProcessId()));
  std::filesystem::remove_all(temp_dir, ec);
  std::filesystem::create_directories(temp_dir, ec);

  auto cleanup_temp = [&]() {
    std::error_code rem_ec;
    std::filesystem::remove_all(temp_dir, rem_ec);
  };

  std::filesystem::path cab_path;
  if (!run_makecab(temp_dir, exe_path, license_path, readme_path, cab_path)) {
    cleanup_temp();
    return 1;
  }

  std::vector<uint8_t> cab_bytes;
  if (!read_file_bytes(cab_path, cab_bytes)) {
    std::wcerr << L"[make_msi] Failed to read generated cabinet\n";
    cleanup_temp();
    return 1;
  }

  const std::wstring product_code = product_code_for_version(version);
  const std::wstring package_code = make_deterministic_guid(
      "NessDan.OpenMic.Package:" + wide_to_utf8(version), cab_bytes.data(), cab_bytes.size());

  const uintmax_t exe_size = std::filesystem::file_size(exe_path);
  const uintmax_t lic_size = std::filesystem::file_size(license_path);
  const uintmax_t readme_size = std::filesystem::file_size(readme_path);

  DeleteFileW(abs_out_msi.c_str());

  MsiHandleGuard db;
  UINT rc = MsiOpenDatabaseW(abs_out_msi.c_str(), MSIDBOPEN_CREATEDIRECT, &db.handle);
  if (rc != ERROR_SUCCESS) {
    std::wcerr << L"[make_msi] MsiOpenDatabaseW failed: " << rc << L"\n";
    cleanup_temp();
    return 1;
  }

  const bool schema_ok =
      exec_sql(db.handle,
               L"CREATE TABLE `Property` (`Property` CHAR(72) NOT NULL, `Value` LONGCHAR NOT NULL "
               L"PRIMARY KEY `Property`)") &&
      exec_sql(db.handle,
               L"CREATE TABLE `Directory` (`Directory` CHAR(72) NOT NULL, `Directory_Parent` "
               L"CHAR(72), `DefaultDir` CHAR(255) NOT NULL LOCALIZABLE PRIMARY KEY `Directory`)") &&
      exec_sql(db.handle,
               L"CREATE TABLE `Component` (`Component` CHAR(72) NOT NULL, `ComponentId` CHAR(38), "
               L"`Directory_` CHAR(72) NOT NULL, `Attributes` SHORT NOT NULL, `Condition` "
               L"CHAR(255), `KeyPath` CHAR(72) PRIMARY KEY `Component`)") &&
      exec_sql(db.handle,
               L"CREATE TABLE `Feature` (`Feature` CHAR(38) NOT NULL, `Feature_Parent` CHAR(38), "
               L"`Title` CHAR(64) LOCALIZABLE, `Description` CHAR(255) LOCALIZABLE, `Display` "
               L"SHORT, `Level` SHORT NOT NULL, `Directory_` CHAR(72), `Attributes` SHORT NOT NULL "
               L"PRIMARY KEY `Feature`)") &&
      exec_sql(db.handle,
               L"CREATE TABLE `FeatureComponents` (`Feature_` CHAR(38) NOT NULL, `Component_` "
               L"CHAR(72) NOT NULL PRIMARY KEY `Feature_`, `Component_`)") &&
      exec_sql(db.handle,
               L"CREATE TABLE `File` (`File` CHAR(72) NOT NULL, `Component_` CHAR(72) NOT NULL, "
               L"`FileName` CHAR(255) NOT NULL LOCALIZABLE, `FileSize` LONG NOT NULL, `Version` "
               L"CHAR(72), `Language` CHAR(20), `Attributes` SHORT, `Sequence` SHORT NOT NULL "
               L"PRIMARY KEY `File`)") &&
      exec_sql(db.handle,
               L"CREATE TABLE `Media` (`DiskId` SHORT NOT NULL, `LastSequence` SHORT NOT NULL, "
               L"`DiskPrompt` CHAR(64) LOCALIZABLE, `Cabinet` CHAR(255), `VolumeLabel` CHAR(32), "
               L"`Source` CHAR(72) PRIMARY KEY `DiskId`)") &&
      exec_sql(db.handle,
               L"CREATE TABLE `Icon` (`Name` CHAR(72) NOT NULL, `Data` OBJECT NOT NULL PRIMARY KEY "
               L"`Name`)") &&
      exec_sql(db.handle,
               L"CREATE TABLE `Shortcut` (`Shortcut` CHAR(72) NOT NULL, `Directory_` CHAR(72) NOT "
               L"NULL, `Name` CHAR(128) NOT NULL LOCALIZABLE, `Component_` CHAR(72) NOT NULL, "
               L"`Target` CHAR(72) NOT NULL, `Arguments` CHAR(255), `Description` CHAR(255) "
               L"LOCALIZABLE, `Hotkey` SHORT, `Icon_` CHAR(72), `IconIndex` SHORT, `ShowCmd` "
               L"SHORT, `WkDir` CHAR(72) PRIMARY KEY `Shortcut`)") &&
      exec_sql(db.handle,
               L"CREATE TABLE `Registry` (`Registry` CHAR(72) NOT NULL, `Root` SHORT NOT NULL, "
               L"`Key` CHAR(255) NOT NULL LOCALIZABLE, `Name` CHAR(255) LOCALIZABLE, `Value` "
               L"LONGCHAR LOCALIZABLE, `Component_` CHAR(72) NOT NULL PRIMARY KEY `Registry`)") &&
      exec_sql(db.handle,
               L"CREATE TABLE `Environment` (`Environment` CHAR(72) NOT NULL, `Name` CHAR(255) NOT "
               L"NULL LOCALIZABLE, `Value` CHAR(255) LOCALIZABLE, `Component_` CHAR(72) NOT NULL "
               L"PRIMARY KEY `Environment`)") &&
      exec_sql(db.handle,
               L"CREATE TABLE `RemoveFile` (`FileKey` CHAR(72) NOT NULL, `Component_` CHAR(72) NOT "
               L"NULL, `FileName` CHAR(255) LOCALIZABLE, `DirProperty` CHAR(72) NOT NULL, "
               L"`InstallMode` SHORT NOT NULL PRIMARY KEY `FileKey`)") &&
      exec_sql(db.handle,
               L"CREATE TABLE `Upgrade` (`UpgradeCode` CHAR(38) NOT NULL, `VersionMin` CHAR(20), "
               L"`VersionMax` CHAR(20), `Language` CHAR(255), `Attributes` LONG NOT NULL, `Remove` "
               L"CHAR(255), `ActionProperty` CHAR(72) NOT NULL PRIMARY KEY `UpgradeCode`, "
               L"`VersionMin`, `VersionMax`, `Language`, `Attributes`)") &&
      exec_sql(db.handle,
               L"CREATE TABLE `LaunchCondition` (`Condition` CHAR(255) NOT NULL, `Description` "
               L"CHAR(255) NOT NULL LOCALIZABLE PRIMARY KEY `Condition`)") &&
      exec_sql(db.handle,
               L"CREATE TABLE `Binary` (`Name` CHAR(72) NOT NULL, `Data` OBJECT NOT NULL PRIMARY "
               L"KEY `Name`)") &&
      exec_sql(db.handle,
               L"CREATE TABLE `CustomAction` (`Action` CHAR(72) NOT NULL, `Type` SHORT NOT NULL, "
               L"`Source` CHAR(72), `Target` CHAR(255) PRIMARY KEY `Action`)") &&
      exec_sql(db.handle,
               L"CREATE TABLE `InstallExecuteSequence` (`Action` CHAR(72) NOT NULL, `Condition` "
               L"CHAR(255), `Sequence` SHORT PRIMARY KEY `Action`)") &&
      exec_sql(db.handle,
               L"CREATE TABLE `InstallUISequence` (`Action` CHAR(72) NOT NULL, `Condition` "
               L"CHAR(255), `Sequence` SHORT PRIMARY KEY `Action`)");

  if (!schema_ok) {
    cleanup_temp();
    return 1;
  }

  // 1. Properties
  const bool props_ok =
      insert_property(db.handle, L"ProductCode", product_code) &&
      insert_property(db.handle, L"ProductName", L"OpenMic") &&
      insert_property(db.handle, L"ProductVersion", version) &&
      insert_property(db.handle, L"ProductLanguage", L"1033") &&
      insert_property(db.handle, L"Manufacturer", L"NessDan") &&
      insert_property(db.handle, L"UpgradeCode", kUpgradeCode) &&
      insert_property(db.handle, L"LIMITUI", L"1") &&
      insert_property(db.handle, L"ARPNOMODIFY", L"1") &&
      insert_property(db.handle, L"ARPNOREPAIR", L"1") &&
      insert_property(db.handle, L"ARPPRODUCTICON", L"OpenMicIcon.ico") &&
      insert_property(db.handle, L"ARPHELPLINK", L"https://github.com/NessDan/open-mic/issues") &&
      insert_property(db.handle, L"ARPURLINFOABOUT", L"https://github.com/NessDan/open-mic") &&
      insert_property(
          db.handle, L"ARPCOMMENTS",
          L"Ultra-lightweight voice-activated Push-to-Talk utility for competitive games") &&
      insert_property(db.handle, L"MSIFASTINSTALL", L"7") &&
      insert_property(db.handle, L"MSIRESTARTMANAGERCONTROL", L"Disable") &&
      insert_property(db.handle, L"SecureCustomProperties",
                      L"OLDPRODUCTS;NEWERPRODUCTFOUND;UPGRADINGPRODUCTCODE");

  if (!props_ok) {
    cleanup_temp();
    return 1;
  }

  // 2. Directories, Components, Features
  // Per-version Component GUIDs are required with RemoveExistingProducts sequenced after
  // InstallInitialize (seq 1525) so InstallValidate never disallows upgrading versioned PE files.
  const std::wstring comp_main_guid =
      (version == L"1.0.0") ? std::wstring(kCompMainGuid)
                            : make_deterministic_guid(
                                  "NessDan.OpenMic.CompMain:" + wide_to_utf8(version), nullptr, 0);
  const std::wstring comp_shortcut_guid =
      (version == L"1.0.0")
          ? std::wstring(kCompShortcutGuid)
          : make_deterministic_guid("NessDan.OpenMic.CompShortcut:" + wide_to_utf8(version),
                                    nullptr, 0);

  const std::wstring comp_main_sql =
      std::wstring(
          L"INSERT INTO `Component` (`Component`, `ComponentId`, `Directory_`, `Attributes`, "
          L"`Condition`, `KeyPath`) VALUES ('CompMain', '") +
      comp_main_guid + L"', 'INSTALLDIR', 256, '', 'OpenMicExe')";
  const std::wstring comp_shortcut_sql =
      std::wstring(
          L"INSERT INTO `Component` (`Component`, `ComponentId`, `Directory_`, `Attributes`, "
          L"`Condition`, `KeyPath`) VALUES ('CompShortcut', '") +
      comp_shortcut_guid + L"', 'ProgramMenuFolder', 260, '', 'RegInstallMarker')";

  const std::wstring exe_version = version + L".0";
  const std::wstring file_exe_sql =
      L"INSERT INTO `File` (`File`, `Component_`, `FileName`, `FileSize`, `Version`, `Language`, "
      L"`Attributes`, `Sequence`) VALUES ('OpenMicExe', 'CompMain', 'OPENMIC.EXE|open-mic.exe', " +
      std::to_wstring(exe_size) + L", '" + exe_version + L"', '1033', 16384, 1)";
  const std::wstring file_lic_sql =
      L"INSERT INTO `File` (`File`, `Component_`, `FileName`, `FileSize`, `Version`, `Language`, "
      L"`Attributes`, `Sequence`) VALUES ('LicenseFile', 'CompMain', 'LICENSE', " +
      std::to_wstring(lic_size) + L", '', '', 16384, 2)";
  const std::wstring file_readme_sql =
      L"INSERT INTO `File` (`File`, `Component_`, `FileName`, `FileSize`, `Version`, `Language`, "
      L"`Attributes`, `Sequence`) VALUES ('ReadmeFile', 'CompMain', 'README.MD|README.md', " +
      std::to_wstring(readme_size) + L", '', '', 16384, 3)";

  const std::wstring upgrade_old_sql =
      std::wstring(
          L"INSERT INTO `Upgrade` (`UpgradeCode`, `VersionMin`, `VersionMax`, `Language`, "
          L"`Attributes`, `Remove`, `ActionProperty`) VALUES ('") +
      kUpgradeCode + L"', '0.0.0', '" + version + L"', '', 256, '', 'OLDPRODUCTS')";
  const std::wstring upgrade_new_sql =
      std::wstring(
          L"INSERT INTO `Upgrade` (`UpgradeCode`, `VersionMin`, `VersionMax`, `Language`, "
          L"`Attributes`, `Remove`, `ActionProperty`) VALUES ('") +
      kUpgradeCode + L"', '" + version + L"', '', '', 2, '', 'NEWERPRODUCTFOUND')";

  const bool rows_ok =
      exec_sql(db.handle,
               L"INSERT INTO `Directory` (`Directory`, `Directory_Parent`, `DefaultDir`) VALUES "
               L"('TARGETDIR', '', 'SourceDir')") &&
      exec_sql(db.handle,
               L"INSERT INTO `Directory` (`Directory`, `Directory_Parent`, `DefaultDir`) VALUES "
               L"('LocalAppDataFolder', 'TARGETDIR', '.')") &&
      exec_sql(db.handle,
               L"INSERT INTO `Directory` (`Directory`, `Directory_Parent`, `DefaultDir`) VALUES "
               L"('ProgramsFolderUser', 'LocalAppDataFolder', 'PROGRAMS|Programs')") &&
      exec_sql(db.handle,
               L"INSERT INTO `Directory` (`Directory`, `Directory_Parent`, `DefaultDir`) VALUES "
               L"('INSTALLDIR', 'ProgramsFolderUser', 'OpenMic')") &&
      exec_sql(db.handle,
               L"INSERT INTO `Directory` (`Directory`, `Directory_Parent`, `DefaultDir`) VALUES "
               L"('ProgramMenuFolder', 'TARGETDIR', '.')") &&
      exec_sql(db.handle, comp_main_sql.c_str()) &&
      exec_sql(db.handle, comp_shortcut_sql.c_str()) &&
      exec_sql(db.handle,
               L"INSERT INTO `Feature` (`Feature`, `Feature_Parent`, `Title`, `Description`, "
               L"`Display`, `Level`, `Directory_`, `Attributes`) VALUES ('MainFeature', '', "
               L"'OpenMic', 'OpenMic Studio and Push-to-Talk Engine', 1, 1, 'INSTALLDIR', 0)") &&
      exec_sql(db.handle,
               L"INSERT INTO `FeatureComponents` (`Feature_`, `Component_`) VALUES ('MainFeature', "
               L"'CompMain')") &&
      exec_sql(db.handle,
               L"INSERT INTO `FeatureComponents` (`Feature_`, `Component_`) VALUES ('MainFeature', "
               L"'CompShortcut')") &&
      exec_sql(db.handle, file_exe_sql.c_str()) && exec_sql(db.handle, file_lic_sql.c_str()) &&
      exec_sql(db.handle, file_readme_sql.c_str()) &&
      exec_sql(db.handle,
               L"INSERT INTO `Media` (`DiskId`, `LastSequence`, `DiskPrompt`, `Cabinet`, "
               L"`VolumeLabel`, `Source`) VALUES (1, 3, '', '#openmic.cab', '', '')") &&
      exec_sql(
          db.handle,
          L"INSERT INTO `Shortcut` (`Shortcut`, `Directory_`, `Name`, `Component_`, `Target`, "
          L"`Arguments`, `Description`, `Hotkey`, `Icon_`, `IconIndex`, `ShowCmd`, `WkDir`) VALUES "
          L"('StartMenuShortcut', 'ProgramMenuFolder', 'OPENMIC|OpenMic', 'CompShortcut', "
          L"'[#OpenMicExe]', '', 'Voice-activated Push-to-Talk for competitive games', 0, "
          L"'OpenMicIcon.ico', 0, 1, 'INSTALLDIR')") &&
      exec_sql(db.handle,
               L"INSERT INTO `Registry` (`Registry`, `Root`, `Key`, `Name`, `Value`, `Component_`) "
               L"VALUES ('RegInstallMarker', 1, 'Software\\NessDan\\OpenMic', 'Version', "
               L"'[ProductVersion]', 'CompShortcut')") &&
      exec_sql(db.handle,
               L"INSERT INTO `Environment` (`Environment`, `Name`, `Value`, `Component_`) VALUES "
               L"('EnvUserPath', '=-Path', '[~];[INSTALLDIR]', 'CompMain')") &&
      exec_sql(db.handle,
               L"INSERT INTO `RemoveFile` (`FileKey`, `Component_`, `FileName`, `DirProperty`, "
               L"`InstallMode`) VALUES ('CleanInstallDir', 'CompShortcut', '', 'INSTALLDIR', 2)") &&
      exec_sql(db.handle, upgrade_old_sql.c_str()) &&
      exec_sql(db.handle, upgrade_new_sql.c_str()) &&
      exec_sql(db.handle,
               L"INSERT INTO `LaunchCondition` (`Condition`, `Description`) VALUES ('VersionNT64', "
               L"'OpenMic requires 64-bit Windows 10 or Windows 11.')") &&
      exec_sql(db.handle,
               L"INSERT INTO `LaunchCondition` (`Condition`, `Description`) VALUES ('NOT "
               L"NEWERPRODUCTFOUND', 'A newer version of OpenMic is already installed.')") &&
      exec_sql(db.handle,
               L"INSERT INTO `CustomAction` (`Action`, `Type`, `Source`, `Target`) VALUES "
               L"('QuitRunningOpenMic', 65, 'OpenMicCaDll', 'QuitOpenMic')") &&
      exec_sql(db.handle,
               L"INSERT INTO `CustomAction` (`Action`, `Type`, `Source`, `Target`) VALUES "
               L"('CleanupStartupRegistry', 65, 'OpenMicCaDll', 'CleanupStartupRunKey')");

  if (!rows_ok) {
    cleanup_temp();
    return 1;
  }

  // 3. Embedded binary streams: Cabinet, Icon, CustomAction DLL
  const bool streams_ok = insert_stream_row(db.handle, L"SELECT `Name`, `Data` FROM `_Streams`",
                                            L"openmic.cab", cab_path) &&
                          insert_stream_row(db.handle, L"SELECT `Name`, `Data` FROM `Icon`",
                                            L"OpenMicIcon.ico", icon_path) &&
                          insert_stream_row(db.handle, L"SELECT `Name`, `Data` FROM `Binary`",
                                            L"OpenMicCaDll", ca_dll_path);

  if (!streams_ok) {
    cleanup_temp();
    return 1;
  }

  // 4. InstallExecuteSequence & InstallUISequence
  const bool seq_ok =
      insert_sequence(db.handle, L"InstallExecuteSequence", L"LaunchConditions", nullptr, 100) &&
      insert_sequence(db.handle, L"InstallExecuteSequence", L"FindRelatedProducts", nullptr, 200) &&
      insert_sequence(db.handle, L"InstallExecuteSequence", L"ValidateProductID", nullptr, 700) &&
      insert_sequence(db.handle, L"InstallExecuteSequence", L"CostInitialize", nullptr, 800) &&
      insert_sequence(db.handle, L"InstallExecuteSequence", L"FileCost", nullptr, 900) &&
      insert_sequence(db.handle, L"InstallExecuteSequence", L"CostFinalize", nullptr, 1000) &&
      insert_sequence(db.handle, L"InstallExecuteSequence", L"MigrateFeatureStates", nullptr,
                      1200) &&
      insert_sequence(db.handle, L"InstallExecuteSequence", L"QuitRunningOpenMic", nullptr, 1350) &&
      insert_sequence(db.handle, L"InstallExecuteSequence", L"CleanupStartupRegistry",
                      L"(REMOVE=\"ALL\") AND (NOT UPGRADINGPRODUCTCODE)", 1360) &&
      insert_sequence(db.handle, L"InstallExecuteSequence", L"InstallValidate", nullptr, 1400) &&
      insert_sequence(db.handle, L"InstallExecuteSequence", L"InstallInitialize", nullptr, 1500) &&
      insert_sequence(db.handle, L"InstallExecuteSequence", L"RemoveExistingProducts", nullptr,
                      1525) &&
      insert_sequence(db.handle, L"InstallExecuteSequence", L"ProcessComponents", nullptr, 1600) &&
      insert_sequence(db.handle, L"InstallExecuteSequence", L"UnpublishFeatures", nullptr, 1800) &&
      insert_sequence(db.handle, L"InstallExecuteSequence", L"RemoveRegistryValues", nullptr,
                      2600) &&
      insert_sequence(db.handle, L"InstallExecuteSequence", L"RemoveShortcuts", nullptr, 3200) &&
      insert_sequence(db.handle, L"InstallExecuteSequence", L"RemoveEnvironmentStrings", nullptr,
                      3300) &&
      insert_sequence(db.handle, L"InstallExecuteSequence", L"RemoveFiles", nullptr, 3500) &&
      insert_sequence(db.handle, L"InstallExecuteSequence", L"RemoveFolders", nullptr, 3600) &&
      insert_sequence(db.handle, L"InstallExecuteSequence", L"CreateFolders", nullptr, 3700) &&
      insert_sequence(db.handle, L"InstallExecuteSequence", L"InstallFiles", nullptr, 4000) &&
      insert_sequence(db.handle, L"InstallExecuteSequence", L"CreateShortcuts", nullptr, 4500) &&
      insert_sequence(db.handle, L"InstallExecuteSequence", L"WriteRegistryValues", nullptr,
                      5000) &&
      insert_sequence(db.handle, L"InstallExecuteSequence", L"WriteEnvironmentStrings", nullptr,
                      5200) &&
      insert_sequence(db.handle, L"InstallExecuteSequence", L"RegisterUser", nullptr, 6000) &&
      insert_sequence(db.handle, L"InstallExecuteSequence", L"RegisterProduct", nullptr, 6100) &&
      insert_sequence(db.handle, L"InstallExecuteSequence", L"PublishFeatures", nullptr, 6300) &&
      insert_sequence(db.handle, L"InstallExecuteSequence", L"PublishProduct", nullptr, 6400) &&
      insert_sequence(db.handle, L"InstallExecuteSequence", L"InstallFinalize", nullptr, 6600) &&
      insert_sequence(db.handle, L"InstallUISequence", L"LaunchConditions", nullptr, 100) &&
      insert_sequence(db.handle, L"InstallUISequence", L"FindRelatedProducts", nullptr, 200) &&
      insert_sequence(db.handle, L"InstallUISequence", L"CostInitialize", nullptr, 800) &&
      insert_sequence(db.handle, L"InstallUISequence", L"FileCost", nullptr, 900) &&
      insert_sequence(db.handle, L"InstallUISequence", L"CostFinalize", nullptr, 1000) &&
      insert_sequence(db.handle, L"InstallUISequence", L"MigrateFeatureStates", nullptr, 1200) &&
      insert_sequence(db.handle, L"InstallUISequence", L"ExecuteAction", nullptr, 1300);

  if (!seq_ok) {
    cleanup_temp();
    return 1;
  }

  if (!set_summary_info(db.handle, package_code)) {
    cleanup_temp();
    return 1;
  }

  rc = MsiDatabaseCommit(db.handle);
  if (rc != ERROR_SUCCESS) {
    std::wcerr << L"[make_msi] MsiDatabaseCommit failed: " << rc << L"\n";
    cleanup_temp();
    return 1;
  }

  MsiCloseHandle(db.handle);
  db.handle = 0;
  cleanup_temp();

  std::wcout << L"Built MSI: " << abs_out_msi.wstring() << L"\n";
  std::wcout << L"ProductCode: " << product_code << L"\n";
  std::wcout << L"UpgradeCode: " << kUpgradeCode << L"\n";
  std::wcout << L"PackageCode: " << package_code << L"\n";
  return 0;
}
