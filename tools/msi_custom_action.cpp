#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <msi.h>

namespace {

constexpr wchar_t kQuitAppEventName[] = L"Local\\OpenMic_Quit_Event";
constexpr wchar_t kInstanceMutexName[] = L"Local\\OpenMic_Instance_Mutex";
constexpr wchar_t kStartupRunKey[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
constexpr wchar_t kStartupValueName[] = L"OpenMic";

}  // namespace

extern "C" UINT __stdcall QuitOpenMic(MSIHANDLE /*hInstall*/) {
  HANDLE ev = OpenEventW(EVENT_MODIFY_STATE, FALSE, kQuitAppEventName);
  if (ev != nullptr) {
    SetEvent(ev);
    CloseHandle(ev);

    // Wait briefly for the running instance to release its mutex and unlock open-mic.exe.
    for (int i = 0; i < 30; ++i) {
      Sleep(50);
      HANDLE mtx = OpenMutexW(SYNCHRONIZE, FALSE, kInstanceMutexName);
      if (mtx == nullptr) {
        break;
      }
      CloseHandle(mtx);
    }
  }
  return ERROR_SUCCESS;
}

extern "C" UINT __stdcall CleanupStartupRunKey(MSIHANDLE /*hInstall*/) {
  HKEY hkey = nullptr;
  if (RegOpenKeyExW(HKEY_CURRENT_USER, kStartupRunKey, 0, KEY_SET_VALUE, &hkey) == ERROR_SUCCESS) {
    RegDeleteValueW(hkey, kStartupValueName);
    RegCloseKey(hkey);
  }
  return ERROR_SUCCESS;
}
