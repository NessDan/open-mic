#include "openmic/key_controller.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <shellapi.h>

#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cwchar>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace openmic {
namespace {

constexpr uint64_t kChatPauseAutoExpireMs = 15000;
constexpr size_t kDispatchRingCapacity = 256;
constexpr UINT kMsgSyncInputHooks = WM_APP + 42;

bool is_mouse_vk(uint32_t vk) { return vk == VK_XBUTTON1 || vk == VK_XBUTTON2 || vk == VK_MBUTTON; }

std::wstring_view extract_exe_basename(std::wstring_view path_or_name) {
  while (!path_or_name.empty() && (path_or_name.front() == L' ' || path_or_name.front() == L'\t')) {
    path_or_name.remove_prefix(1);
  }
  while (!path_or_name.empty() && (path_or_name.back() == L' ' || path_or_name.back() == L'\t')) {
    path_or_name.remove_suffix(1);
  }
  const size_t slash = path_or_name.find_last_of(L"\\/");
  if (slash != std::wstring_view::npos) {
    path_or_name.remove_prefix(slash + 1);
  }
  return path_or_name;
}

bool vk_matches(uint32_t event_vk, uint32_t bound_vk) {
  if (bound_vk == 0) {
    return false;
  }
  if (event_vk == bound_vk) {
    return true;
  }
  if (bound_vk == VK_SHIFT) {
    return event_vk == VK_LSHIFT || event_vk == VK_RSHIFT;
  }
  if (bound_vk == VK_CONTROL) {
    return event_vk == VK_LCONTROL || event_vk == VK_RCONTROL;
  }
  if (bound_vk == VK_MENU) {
    return event_vk == VK_LMENU || event_vk == VK_RMENU;
  }
  return false;
}

bool is_extended_vk(uint32_t vk) {
  switch (vk) {
    case VK_RMENU:
    case VK_RCONTROL:
    case VK_INSERT:
    case VK_DELETE:
    case VK_HOME:
    case VK_END:
    case VK_PRIOR:
    case VK_NEXT:
    case VK_LEFT:
    case VK_RIGHT:
    case VK_UP:
    case VK_DOWN:
    case VK_NUMLOCK:
    case VK_CANCEL:
    case VK_SNAPSHOT:
    case VK_DIVIDE:
    case VK_LWIN:
    case VK_RWIN:
    case VK_APPS:
      return true;
    default:
      break;
  }
  const UINT scan_ex = MapVirtualKeyW(vk, MAPVK_VK_TO_VSC_EX);
  const UINT prefix = scan_ex & 0xFF00u;
  return prefix == 0xE000u || prefix == 0xE100u;
}

std::wstring query_hwnd_exe_name(HWND hwnd) {
  if (hwnd == nullptr) {
    return {};
  }
  DWORD pid = 0;
  GetWindowThreadProcessId(hwnd, &pid);
  if (pid == 0) {
    return {};
  }

  HANDLE proc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
  if (proc == nullptr) {
    return {};
  }

  std::wstring buf(MAX_PATH, L'\0');
  DWORD len = static_cast<DWORD>(buf.size());
  BOOL ok = QueryFullProcessImageNameW(proc, 0, buf.data(), &len);
  while (!ok && GetLastError() == ERROR_INSUFFICIENT_BUFFER && buf.size() < 32768) {
    buf.resize(buf.size() * 2);
    len = static_cast<DWORD>(buf.size());
    ok = QueryFullProcessImageNameW(proc, 0, buf.data(), &len);
  }
  CloseHandle(proc);

  if (!ok || len == 0) {
    return {};
  }
  buf.resize(len);
  const std::wstring_view base = extract_exe_basename(buf);
  return std::wstring(base);
}

bool equals_ignore_case(std::wstring_view a, const wchar_t* b) {
  const std::wstring tmp(a);
  return _wcsicmp(tmp.c_str(), b) == 0;
}

bool is_shell_or_desktop_class(std::wstring_view cls) {
  static constexpr const wchar_t* kShellClasses[] = {
      L"Progman",
      L"WorkerW",
      L"Shell_TrayWnd",
      L"Shell_SecondaryTrayWnd",
      L"MultitaskingViewFrame",
      L"TaskListThumbnailWnd",
      L"XamlExplorerHostIslandWindow",
      L"ForegroundStaging",
  };
  for (const wchar_t* c : kShellClasses) {
    if (equals_ignore_case(cls, c)) {
      return true;
    }
  }
  return false;
}

bool is_excluded_non_game_exe(std::wstring_view exe_path_or_name) {
  const std::wstring_view base = extract_exe_basename(exe_path_or_name);
  if (base.empty()) {
    return false;
  }
  static constexpr const wchar_t* kNonGameExes[] = {
      L"explorer.exe",
      L"open-mic.exe",
      L"searchhost.exe",
      L"startmenuexperiencehost.exe",
      L"shellexperiencehost.exe",
      L"lockapp.exe",
      L"textinputhost.exe",
      L"applicationframehost.exe",
      L"systemsettings.exe",
      L"gamebar.exe",
      L"gamebarftserver.exe",
      L"widgets.exe",
      L"snippingtool.exe",
      L"screenclippinghost.exe",
      L"taskmgr.exe",
      L"dwm.exe",
      L"csrss.exe",
      L"chrome.exe",
      L"msedge.exe",
      L"firefox.exe",
      L"brave.exe",
      L"opera.exe",
      L"vivaldi.exe",
      L"arc.exe",
      L"discord.exe",
      L"slack.exe",
      L"teams.exe",
      L"ms-teams.exe",
      L"spotify.exe",
      L"vlc.exe",
      L"mpv.exe",
      L"mpc-hc64.exe",
      L"obs64.exe",
      L"steam.exe",
      L"steamwebhelper.exe",
      L"epicgameslauncher.exe",
      L"battle.net.exe",
      L"riotclientux.exe",
      L"nvidia overlay.exe",
      L"nvidia share.exe",
      L"code.exe",
      L"cursor.exe",
      L"antigravity.exe",
      L"windsurf.exe",
      L"zed.exe",
      L"sublime_text.exe",
      L"notepad++.exe",
      L"devenv.exe",
      L"windowsterminal.exe",
      L"powershell.exe",
      L"pwsh.exe",
      L"cmd.exe",
      L"notepad.exe",
  };
  for (const wchar_t* ex : kNonGameExes) {
    if (equals_ignore_case(base, ex)) {
      return true;
    }
  }
  return false;
}

enum class ActionKind : uint8_t {
  None = 0,
  SendKey,
  PttState,
  MuteToggle,
  FocusChange,
  KeyCapture,
  ForegroundHwnd,
  CheckLatchedGame,
};

struct DispatchAction {
  ActionKind kind = ActionKind::None;
  uint32_t vk = 0;
  bool flag = false;
  HWND hwnd = nullptr;
  uint64_t seq = 0;
  std::wstring text;
  KeyCaptureCallback capture_cb;
};

struct ActionBatch {
  static constexpr size_t kMaxInline = 6;
  std::array<DispatchAction, kMaxInline> items{};
  size_t count = 0;

  void push(DispatchAction action) {
    if (count < kMaxInline) {
      items[count++] = std::move(action);
    }
  }

  void push_send_key(uint32_t vk, bool down) {
    DispatchAction a;
    a.kind = ActionKind::SendKey;
    a.vk = vk;
    a.flag = down;
    push(std::move(a));
  }

  void push_ptt_state(bool transmitting) {
    DispatchAction a;
    a.kind = ActionKind::PttState;
    a.flag = transmitting;
    push(std::move(a));
  }

  void push_mute_toggle(bool muted) {
    DispatchAction a;
    a.kind = ActionKind::MuteToggle;
    a.flag = muted;
    push(std::move(a));
  }

  void push_focus_change(bool is_target, std::wstring exe_name) {
    DispatchAction a;
    a.kind = ActionKind::FocusChange;
    a.flag = is_target;
    a.text = std::move(exe_name);
    push(std::move(a));
  }

  void push_key_capture(KeyCaptureCallback cb, uint32_t vk) {
    DispatchAction a;
    a.kind = ActionKind::KeyCapture;
    a.vk = vk;
    a.capture_cb = std::move(cb);
    push(std::move(a));
  }
};

}  // namespace

struct KeyController::Impl {
  SendKeyFn send_key_fn;
  bool dry_run = false;

  // Protected by state_mutex.
  mutable std::mutex state_mutex;
  uint32_t ptt_vk = VK_F13;
  uint32_t mute_vk = 'V';
  uint32_t cough_mute_vk = 0;
  bool swallow_mute_key = true;
  bool chat_guard_enter = true;
  FocusScope focus_scope = FocusScope::Fullscreen;
  std::vector<std::wstring> target_games = AppConfig{}.target_games;

  bool voice_active = false;
  bool muted = false;
  bool transmitting = false;
  uint32_t active_ptt_vk = 0;
  bool cough_muted = false;
  bool chat_paused = false;
  uint64_t chat_pause_start_ms = 0;
  bool focused_is_target = false;
  bool focused_is_fullscreen = false;
  std::wstring focused_exe_name;

  // Active game-process latch (keeps mic & input hooks warm across Alt+Tab until the game exits).
  bool latched_game_active = false;
  DWORD latched_game_pid = 0;
  HWND latched_game_hwnd = nullptr;
  std::wstring latched_game_exe;
  HANDLE latched_game_proc = nullptr;
  HANDLE latched_game_wait = nullptr;
  bool latched_has_sync = false;

  struct DetachedGameHandles {
    HANDLE wait_handle = nullptr;
    HANDLE proc_handle = nullptr;

    void release() noexcept {
      if (wait_handle != nullptr) {
        UnregisterWaitEx(wait_handle, INVALID_HANDLE_VALUE);
        wait_handle = nullptr;
      }
      if (proc_handle != nullptr) {
        CloseHandle(proc_handle);
        proc_handle = nullptr;
      }
    }
  };

  // Cached foreground HWND -> exe basename (accessed on dispatch thread or before start_hooks).
  std::mutex fg_cache_mutex;
  HWND cached_fg_hwnd = nullptr;
  DWORD cached_fg_pid = 0;
  std::wstring cached_fg_exe;

  bool mute_physically_down = false;
  bool swallowed_mute_down = false;

  bool capturing_key = false;
  KeyCaptureCallback capture_cb;

  // Atomic mirrors for lock-free reads, hook fast-reject, and audio-thread fast-path.
  std::atomic<bool> voice_active_atomic{false};
  std::atomic<bool> muted_atomic{false};
  std::atomic<bool> transmitting_atomic{false};
  std::atomic<bool> cough_muted_atomic{false};
  std::atomic<bool> chat_paused_atomic{false};
  std::atomic<uint64_t> chat_pause_start_atomic{0};
  std::atomic<bool> focused_is_target_atomic{false};
  std::atomic<bool> focused_is_fullscreen_atomic{false};
  std::atomic<bool> focused_is_excluded_atomic{true};
  std::atomic<bool> scope_active_atomic{false};
  std::atomic<bool> game_session_active_atomic{false};
  std::atomic<bool> capturing_key_atomic{false};
  std::atomic<uint32_t> mute_vk_atomic{'V'};
  std::atomic<uint32_t> cough_mute_vk_atomic{0};
  std::atomic<bool> chat_guard_armed_atomic{false};
  std::atomic<bool> want_kb_hook_atomic{false};
  std::atomic<bool> want_mouse_hook_atomic{false};

  // Protected by callback_mutex.
  mutable std::mutex callback_mutex;
  MuteToggleCallback on_mute_toggle;
  PttStateCallback on_ptt_state;
  FocusChangeCallback on_focus_change;

  // Async dispatch worker (used only when live hooks are running).
  std::mutex dispatch_mutex;
  std::condition_variable dispatch_cv;
  std::condition_variable dispatch_done_cv;
  std::array<DispatchAction, kDispatchRingCapacity> dispatch_ring{};
  size_t ring_head = 0;
  size_t ring_tail = 0;
  size_t ring_count = 0;
  uint64_t pushed_seq = 0;
  uint64_t processed_seq = 0;
  bool dispatch_stop = false;
  std::atomic<bool> dispatch_running{false};
  std::thread dispatch_thread;
  std::thread::id dispatch_thread_id;

  // Dedicated Win32 LL hook thread.
  std::mutex hook_lifecycle_mutex;
  std::thread hook_thread;
  std::atomic<DWORD> hook_thread_id{0};
  std::atomic<bool> hooks_active{false};

  // Helper countdown threads.
  std::mutex countdown_mutex;
  std::condition_variable countdown_cv;
  bool bind_cancel = false;
  uint64_t bind_gen = 0;
  std::thread bind_thread;
  bool add_game_cancel = false;
  uint64_t add_game_gen = 0;
  std::thread add_game_thread;

  static std::atomic<Impl*> active_hook_instance;

  DetachedGameHandles detach_latched_game_locked() {
    DetachedGameHandles out;
    out.wait_handle = latched_game_wait;
    out.proc_handle = latched_game_proc;
    latched_game_wait = nullptr;
    latched_game_proc = nullptr;
    latched_game_active = false;
    latched_game_pid = 0;
    latched_game_hwnd = nullptr;
    latched_game_exe.clear();
    latched_has_sync = false;
    return out;
  }

  bool is_latched_game_still_alive_locked() const {
    if (!latched_game_active) {
      return false;
    }
    if (dry_run) {
      return true;
    }
    if (latched_game_proc != nullptr) {
      if (latched_has_sync) {
        return WaitForSingleObject(latched_game_proc, 0) == WAIT_TIMEOUT;
      }
      DWORD code = 0;
      return GetExitCodeProcess(latched_game_proc, &code) != FALSE && code == STILL_ACTIVE;
    }
    if (latched_game_hwnd != nullptr) {
      return IsWindow(latched_game_hwnd) != FALSE;
    }
    return false;
  }

  bool is_scope_active_locked() const {
    switch (focus_scope) {
      case FocusScope::Global:
        return true;
      case FocusScope::TargetGamesOnly:
        return focused_is_target;
      case FocusScope::Fullscreen:
        return focused_is_fullscreen || focused_is_target;
    }
    return false;
  }

  bool is_game_session_active_locked() const {
    return (focus_scope == FocusScope::Global) || is_scope_active_locked() || latched_game_active;
  }

  void sync_input_hooks_demand_locked() {
    const bool session_on = is_game_session_active_locked();
    const bool has_kb_bind = (mute_vk != 0 && !is_mouse_vk(mute_vk)) ||
                             (cough_mute_vk != 0 && !is_mouse_vk(cough_mute_vk)) ||
                             (chat_guard_enter && is_printable_vk(ptt_vk));
    const bool has_mouse_bind = is_mouse_vk(mute_vk) || is_mouse_vk(cough_mute_vk);
    const bool want_kb = capturing_key || (session_on && has_kb_bind);
    const bool want_mouse = capturing_key || (session_on && has_mouse_bind);

    if ((!want_kb && !is_mouse_vk(mute_vk)) || (!want_mouse && is_mouse_vk(mute_vk))) {
      mute_physically_down = false;
      swallowed_mute_down = false;
    }

    const bool prev_kb = want_kb_hook_atomic.exchange(want_kb, std::memory_order_acq_rel);
    const bool prev_mouse = want_mouse_hook_atomic.exchange(want_mouse, std::memory_order_acq_rel);
    if (want_kb != prev_kb || want_mouse != prev_mouse) {
      const DWORD tid = hook_thread_id.load(std::memory_order_acquire);
      if (tid != 0) {
        PostThreadMessageW(tid, kMsgSyncInputHooks, 0, 0);
      }
    }
  }

  void sync_scope_atomic_locked() {
    scope_active_atomic.store(is_scope_active_locked(), std::memory_order_release);
    game_session_active_atomic.store(is_game_session_active_locked(), std::memory_order_release);
    sync_input_hooks_demand_locked();
  }

  bool desired_transmit_locked() const {
    return voice_active && !muted && !cough_muted && !chat_paused && is_scope_active_locked() &&
           ptt_vk != 0;
  }

  void expire_chat_pause_if_needed_locked(uint64_t now_ms) {
    if (chat_paused && now_ms > 0 && now_ms >= chat_pause_start_ms &&
        (now_ms - chat_pause_start_ms) >= kChatPauseAutoExpireMs) {
      chat_paused = false;
      chat_pause_start_ms = 0;
      chat_paused_atomic.store(false, std::memory_order_release);
      chat_pause_start_atomic.store(0, std::memory_order_release);
    }
  }

  void reconcile_ptt_locked(ActionBatch& batch) {
    const bool desired = desired_transmit_locked();
    if (desired && !transmitting) {
      transmitting = true;
      active_ptt_vk = ptt_vk;
      transmitting_atomic.store(true, std::memory_order_release);
      batch.push_send_key(active_ptt_vk, true);
      batch.push_ptt_state(true);
    } else if (!desired && transmitting) {
      const uint32_t release_vk = active_ptt_vk;
      transmitting = false;
      active_ptt_vk = 0;
      transmitting_atomic.store(false, std::memory_order_release);
      if (release_vk != 0) {
        batch.push_send_key(release_vk, false);
      }
      batch.push_ptt_state(false);
    }
  }

  void execute_action_now(DispatchAction& action) {
    switch (action.kind) {
      case ActionKind::None:
        break;
      case ActionKind::SendKey:
        if (send_key_fn && action.vk != 0) {
          send_key_fn(action.vk, action.flag);
        }
        break;
      case ActionKind::PttState: {
        PttStateCallback cb;
        {
          std::lock_guard<std::mutex> lock(callback_mutex);
          cb = on_ptt_state;
        }
        if (cb) {
          cb(action.flag);
        }
        break;
      }
      case ActionKind::MuteToggle: {
        MuteToggleCallback cb;
        {
          std::lock_guard<std::mutex> lock(callback_mutex);
          cb = on_mute_toggle;
        }
        if (cb) {
          cb(action.flag);
        }
        break;
      }
      case ActionKind::FocusChange: {
        FocusChangeCallback cb;
        {
          std::lock_guard<std::mutex> lock(callback_mutex);
          cb = on_focus_change;
        }
        if (cb) {
          cb(action.flag, action.text);
        }
        break;
      }
      case ActionKind::KeyCapture:
        if (action.capture_cb) {
          action.capture_cb(action.vk);
        }
        break;
      case ActionKind::ForegroundHwnd: {
        inspect_and_update_foreground_hwnd(action.hwnd, /*force_sync=*/true);
        break;
      }
      case ActionKind::CheckLatchedGame: {
        check_latched_game_exit(/*force_sync=*/true);
        break;
      }
    }
  }

  uint64_t enqueue_single_action(DispatchAction action) {
    std::lock_guard<std::mutex> lock(dispatch_mutex);
    if (!dispatch_running.load(std::memory_order_acquire) || dispatch_stop) {
      return 0;
    }
    if (ring_count == kDispatchRingCapacity) {
      // Ring full: drop oldest non-SendKey entry if possible; otherwise drop oldest.
      ring_head = (ring_head + 1) % kDispatchRingCapacity;
      --ring_count;
    }
    const uint64_t seq = ++pushed_seq;
    action.seq = seq;
    dispatch_ring[ring_tail] = std::move(action);
    ring_tail = (ring_tail + 1) % kDispatchRingCapacity;
    ++ring_count;
    dispatch_cv.notify_one();
    return seq;
  }

  void dispatch_batch(ActionBatch& batch, bool wait_if_async = false) {
    if (batch.count == 0) {
      return;
    }
    if (dry_run || !dispatch_running.load(std::memory_order_acquire)) {
      for (size_t i = 0; i < batch.count; ++i) {
        execute_action_now(batch.items[i]);
      }
      return;
    }

    uint64_t last_seq = 0;
    bool run_sync = false;
    {
      std::lock_guard<std::mutex> lock(dispatch_mutex);
      if (!dispatch_running.load(std::memory_order_acquire) || dispatch_stop) {
        run_sync = true;
      } else {
        for (size_t i = 0; i < batch.count; ++i) {
          if (ring_count == kDispatchRingCapacity) {
            ring_head = (ring_head + 1) % kDispatchRingCapacity;
            --ring_count;
          }
          last_seq = ++pushed_seq;
          batch.items[i].seq = last_seq;
          dispatch_ring[ring_tail] = std::move(batch.items[i]);
          ring_tail = (ring_tail + 1) % kDispatchRingCapacity;
          ++ring_count;
        }
      }
    }

    if (run_sync) {
      for (size_t i = 0; i < batch.count; ++i) {
        execute_action_now(batch.items[i]);
      }
      return;
    }

    dispatch_cv.notify_one();

    if (wait_if_async && last_seq > 0) {
      std::unique_lock<std::mutex> lock(dispatch_mutex);
      if (std::this_thread::get_id() != dispatch_thread_id) {
        dispatch_done_cv.wait(
            lock, [&] { return processed_seq >= last_seq || !dispatch_running.load(); });
      }
    }
  }

  void start_dispatch_thread() {
    {
      std::lock_guard<std::mutex> lock(dispatch_mutex);
      if (dispatch_running.load(std::memory_order_acquire)) {
        return;
      }
      ring_head = 0;
      ring_tail = 0;
      ring_count = 0;
      dispatch_stop = false;
      dispatch_running.store(true, std::memory_order_release);
    }

    dispatch_thread = std::thread([this]() {
      {
        std::lock_guard<std::mutex> lock(dispatch_mutex);
        dispatch_thread_id = std::this_thread::get_id();
      }
      for (;;) {
        DispatchAction action;
        uint64_t item_seq = 0;
        {
          std::unique_lock<std::mutex> lock(dispatch_mutex);
          dispatch_cv.wait(lock, [&] { return ring_count > 0 || dispatch_stop; });
          if (ring_count == 0 && dispatch_stop) {
            break;
          }
          action = std::move(dispatch_ring[ring_head]);
          dispatch_ring[ring_head] = DispatchAction{};
          ring_head = (ring_head + 1) % kDispatchRingCapacity;
          --ring_count;
          item_seq = action.seq;
        }

        execute_action_now(action);

        {
          std::lock_guard<std::mutex> lock(dispatch_mutex);
          if (item_seq > processed_seq) {
            processed_seq = item_seq;
          }
        }
        dispatch_done_cv.notify_all();
      }
      dispatch_running.store(false, std::memory_order_release);
      dispatch_done_cv.notify_all();
    });
  }

  void stop_dispatch_thread() {
    {
      std::lock_guard<std::mutex> lock(dispatch_mutex);
      dispatch_stop = true;
    }
    dispatch_cv.notify_all();
    if (dispatch_thread.joinable()) {
      dispatch_thread.join();
    }
    dispatch_running.store(false, std::memory_order_release);
  }

  static void CALLBACK on_game_process_wait_cb(PVOID ctx, BOOLEAN /*timed_out*/) {
    auto* self = static_cast<Impl*>(ctx);
    if (self != nullptr) {
      DispatchAction action;
      action.kind = ActionKind::CheckLatchedGame;
      self->enqueue_single_action(std::move(action));
    }
  }

  void check_latched_game_exit(bool force_sync) {
    DetachedGameHandles old_handles;
    ActionBatch batch;
    {
      std::lock_guard<std::mutex> lock(state_mutex);
      if (!latched_game_active || is_latched_game_still_alive_locked()) {
        return;
      }
      const bool prev_session = is_game_session_active_locked();
      old_handles = detach_latched_game_locked();
      const bool next_scope = is_scope_active_locked();
      const bool next_session = is_game_session_active_locked();
      sync_scope_atomic_locked();
      if (next_session != prev_session) {
        batch.push_focus_change(next_scope, focused_exe_name);
      }
    }
    old_handles.release();
    if (force_sync) {
      for (size_t i = 0; i < batch.count; ++i) {
        execute_action_now(batch.items[i]);
      }
    } else {
      dispatch_batch(batch);
    }
  }

  void inspect_and_update_foreground_hwnd(HWND hwnd, bool force_sync) {
    if (hwnd == nullptr || !IsWindow(hwnd)) {
      focused_is_excluded_atomic.store(true, std::memory_order_release);
      update_focused_window(L"", /*is_fullscreen=*/false, /*always_notify=*/false, force_sync, 0,
                            nullptr);
      return;
    }

    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);

    std::wstring exe_name;
    {
      std::lock_guard<std::mutex> cache_lock(fg_cache_mutex);
      if (hwnd == cached_fg_hwnd && pid != 0 && pid == cached_fg_pid) {
        exe_name = cached_fg_exe;
      } else {
        exe_name = query_hwnd_exe_name(hwnd);
        cached_fg_hwnd = hwnd;
        cached_fg_pid = pid;
        cached_fg_exe = exe_name;
      }
    }

    const bool is_excluded = is_excluded_non_game_exe(exe_name);
    focused_is_excluded_atomic.store(is_excluded, std::memory_order_release);

    bool is_fullscreen = false;
    if (!is_excluded) {
      FullscreenCandidateInfo info;
      info.is_visible = IsWindowVisible(hwnd) != FALSE;
      info.is_minimized = IsIconic(hwnd) != FALSE;
      info.is_desktop_or_shell = (hwnd == GetDesktopWindow() || hwnd == GetShellWindow());

      wchar_t class_buf[128]{};
      const int cls_len = GetClassNameW(hwnd, class_buf, 128);
      if (cls_len > 0) {
        info.class_name.assign(class_buf, static_cast<size_t>(cls_len));
      }
      info.exe_name = exe_name;

      if (info.is_visible && !info.is_minimized && !info.is_desktop_or_shell) {
        const LONG_PTR style = GetWindowLongPtrW(hwnd, GWL_STYLE);
        info.has_caption = (style & WS_CAPTION) == WS_CAPTION;
        info.is_maximized = (IsZoomed(hwnd) != FALSE) || ((style & WS_MAXIMIZE) != 0);

        RECT cli{};
        if (GetClientRect(hwnd, &cli)) {
          POINT tl{0, 0};
          POINT br{cli.right, cli.bottom};
          if (ClientToScreen(hwnd, &tl) && ClientToScreen(hwnd, &br)) {
            info.client_screen_rect = {tl.x, tl.y, br.x, br.y};
          }
        }

        HMONITOR mon = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
        if (mon != nullptr) {
          MONITORINFO mi{};
          mi.cbSize = sizeof(mi);
          if (GetMonitorInfoW(mon, &mi)) {
            info.monitor_rect = mi.rcMonitor;
          }
        }

        QUERY_USER_NOTIFICATION_STATE quns = QUNS_NOT_PRESENT;
        if (SUCCEEDED(SHQueryUserNotificationState(&quns)) &&
            quns == QUNS_RUNNING_D3D_FULL_SCREEN) {
          info.d3d_exclusive_fullscreen = true;
        }
      }

      is_fullscreen = KeyController::is_fullscreen_game_candidate(info);
    }

    update_focused_window(exe_name, is_fullscreen, /*always_notify=*/false, force_sync, pid, hwnd);
  }

  void update_focused_window(const std::wstring& exe_name, bool is_fullscreen, bool always_notify,
                             bool force_sync, DWORD pid = 0, HWND hwnd = nullptr) {
    DetachedGameHandles old_handles;
    ActionBatch batch;
    {
      std::lock_guard<std::mutex> lock(state_mutex);
      const bool prev_scope = is_scope_active_locked();
      const bool prev_session = is_game_session_active_locked();
      const bool next_is_target = KeyController::exe_matches_target_list(exe_name, target_games);
      const bool changed = (next_is_target != focused_is_target) ||
                           (is_fullscreen != focused_is_fullscreen) ||
                           (exe_name != focused_exe_name);
      focused_exe_name = exe_name;
      focused_is_target = next_is_target;
      focused_is_fullscreen = is_fullscreen;
      focused_is_target_atomic.store(next_is_target, std::memory_order_release);
      focused_is_fullscreen_atomic.store(is_fullscreen, std::memory_order_release);
      const bool next_scope = is_scope_active_locked();

      if (focus_scope != FocusScope::Global && next_scope) {
        if (dry_run) {
          latched_game_active = true;
          latched_game_exe = exe_name;
        } else if (pid != 0) {
          if (latched_game_active && latched_game_pid == pid &&
              is_latched_game_still_alive_locked()) {
            latched_game_hwnd = hwnd;
            latched_game_exe = exe_name;
          } else {
            old_handles = detach_latched_game_locked();
            HANDLE proc = OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
            bool has_sync = true;
            if (proc == nullptr) {
              proc = OpenProcess(SYNCHRONIZE, FALSE, pid);
            }
            if (proc == nullptr) {
              has_sync = false;
              proc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
            }
            bool alive = true;
            if (proc != nullptr) {
              if (has_sync) {
                alive = (WaitForSingleObject(proc, 0) == WAIT_TIMEOUT);
              } else {
                DWORD code = 0;
                alive = (GetExitCodeProcess(proc, &code) != FALSE && code == STILL_ACTIVE);
              }
              if (!alive) {
                CloseHandle(proc);
                proc = nullptr;
              }
            }
            if (alive) {
              latched_game_active = true;
              latched_game_pid = pid;
              latched_game_hwnd = hwnd;
              latched_game_exe = exe_name;
              latched_game_proc = proc;
              latched_has_sync = has_sync && (proc != nullptr);
              if (latched_has_sync) {
                HANDLE wait_h = nullptr;
                if (RegisterWaitForSingleObject(&wait_h, proc, &Impl::on_game_process_wait_cb, this,
                                                INFINITE, WT_EXECUTEONLYONCE) != FALSE) {
                  latched_game_wait = wait_h;
                } else {
                  latched_has_sync = false;
                }
              }
            }
          }
        }
      } else if (!dry_run && latched_game_active && !is_latched_game_still_alive_locked()) {
        old_handles = detach_latched_game_locked();
      }

      const bool next_session = is_game_session_active_locked();
      sync_scope_atomic_locked();
      if (!next_scope && cough_muted) {
        cough_muted = false;
        cough_muted_atomic.store(false, std::memory_order_release);
      }
      reconcile_ptt_locked(batch);
      if (always_notify || changed || (next_scope != prev_scope) ||
          (next_session != prev_session)) {
        batch.push_focus_change(next_scope, exe_name);
      }
    }
    old_handles.release();
    if (force_sync) {
      for (size_t i = 0; i < batch.count; ++i) {
        execute_action_now(batch.items[i]);
      }
    } else {
      dispatch_batch(batch);
    }
  }

  bool handle_key_event_core(const KeyEventInput& ev) {
    // 1. Ignore synthetic / OpenMic-injected events immediately.
    if (ev.is_injected || ev.extra_info == kOpenMicInjectedTag) {
      return false;
    }

    // Lock-free fast-reject for unrelated or out-of-scope keystrokes before touching any mutex.
    if (!capturing_key_atomic.load(std::memory_order_acquire)) {
      const uint32_t mute_vk_fast = mute_vk_atomic.load(std::memory_order_acquire);
      const uint32_t cough_vk_fast = cough_mute_vk_atomic.load(std::memory_order_acquire);
      const bool matches_mute = vk_matches(ev.vk, mute_vk_fast);
      const bool matches_cough = vk_matches(ev.vk, cough_vk_fast);
      const bool matches_chat_guard = ev.is_down && (ev.vk == VK_RETURN || ev.vk == VK_ESCAPE) &&
                                      chat_guard_armed_atomic.load(std::memory_order_acquire);
      if (!matches_mute && !matches_cough && !matches_chat_guard) {
        return false;
      }
      if (ev.is_down && !scope_active_atomic.load(std::memory_order_acquire)) {
        return false;
      }
    }

    const uint64_t effective_now_ms = (!dry_run && ev.now_ms == 0) ? GetTickCount64() : ev.now_ms;

    ActionBatch batch;
    bool swallow = false;

    {
      std::lock_guard<std::mutex> lock(state_mutex);

      // 2. Key capture mode.
      if (capturing_key) {
        if (!ev.is_down) {
          return false;
        }
        capturing_key = false;
        capturing_key_atomic.store(false, std::memory_order_release);
        sync_input_hooks_demand_locked();
        KeyCaptureCallback cb = std::move(capture_cb);
        capture_cb = nullptr;
        if (ev.vk != VK_ESCAPE && cb) {
          batch.push_key_capture(std::move(cb), ev.vk);
        }
        swallow = true;
      } else {
        // 3. Chat-Guard (Enter toggles chat_paused, Escape clears it; never swallow either).
        if (chat_guard_enter && is_printable_vk(ptt_vk) && is_scope_active_locked() && ev.is_down) {
          if (ev.vk == VK_RETURN) {
            expire_chat_pause_if_needed_locked(effective_now_ms);
            chat_paused = !chat_paused;
            chat_paused_atomic.store(chat_paused, std::memory_order_release);
            if (chat_paused) {
              chat_pause_start_ms = effective_now_ms;
              chat_pause_start_atomic.store(effective_now_ms, std::memory_order_release);
            } else {
              chat_pause_start_ms = 0;
              chat_pause_start_atomic.store(0, std::memory_order_release);
            }
            reconcile_ptt_locked(batch);
          } else if (ev.vk == VK_ESCAPE) {
            if (chat_paused) {
              chat_paused = false;
              chat_pause_start_ms = 0;
              chat_paused_atomic.store(false, std::memory_order_release);
              chat_pause_start_atomic.store(0, std::memory_order_release);
              reconcile_ptt_locked(batch);
            }
          }
        }

        // 4. Cough hold-to-mute (gated by focus scope on key-down; key-up always clears).
        if (cough_mute_vk != 0 && vk_matches(ev.vk, cough_mute_vk)) {
          if (ev.is_down) {
            if (is_scope_active_locked() && !cough_muted) {
              cough_muted = true;
              cough_muted_atomic.store(true, std::memory_order_release);
              reconcile_ptt_locked(batch);
            }
          } else {
            if (cough_muted) {
              cough_muted = false;
              cough_muted_atomic.store(false, std::memory_order_release);
              reconcile_ptt_locked(batch);
            }
          }
        }

        // 5. Physical mute toggle (gated by focus scope on key-down; key-up always clears latch).
        if (mute_vk != 0 && vk_matches(ev.vk, mute_vk)) {
          if (!ev.is_down) {
            if (mute_physically_down) {
              swallow = swallowed_mute_down;
              mute_physically_down = false;
              swallowed_mute_down = false;
            }
          } else if (is_scope_active_locked()) {
            if (!mute_physically_down) {
              mute_physically_down = true;
              muted = !muted;
              muted_atomic.store(muted, std::memory_order_release);
              swallowed_mute_down = swallow_mute_key;
              reconcile_ptt_locked(batch);
              batch.push_mute_toggle(muted);
            }
            swallow = swallowed_mute_down;
          }
        }
      }
    }

    dispatch_batch(batch);
    return swallow;
  }

  static LRESULT CALLBACK low_level_keyboard_proc(int nCode, WPARAM wParam, LPARAM lParam) {
    if (nCode >= 0) {
      const bool is_down = (wParam == WM_KEYDOWN || wParam == WM_SYSKEYDOWN);
      const bool is_up = (wParam == WM_KEYUP || wParam == WM_SYSKEYUP);
      if (is_down || is_up) {
        Impl* self = active_hook_instance.load(std::memory_order_acquire);
        if (self != nullptr) {
          const auto* kb = reinterpret_cast<const KBDLLHOOKSTRUCT*>(lParam);
          KeyEventInput ev;
          ev.vk = kb->vkCode;
          ev.is_down = is_down;
          ev.is_injected = (kb->flags & LLKHF_INJECTED) != 0;
          ev.extra_info = kb->dwExtraInfo;
          if (self->handle_key_event_core(ev)) {
            return 1;
          }
        }
      }
    }
    return CallNextHookEx(nullptr, nCode, wParam, lParam);
  }

  static LRESULT CALLBACK low_level_mouse_proc(int nCode, WPARAM wParam, LPARAM lParam) {
    if (nCode >= 0) {
      uint32_t vk = 0;
      bool is_down = false;
      bool handled_msg = false;

      if (wParam == WM_XBUTTONDOWN || wParam == WM_XBUTTONUP) {
        const auto* ms = reinterpret_cast<const MSLLHOOKSTRUCT*>(lParam);
        const WORD xbtn = HIWORD(ms->mouseData);
        if (xbtn == XBUTTON1) {
          vk = VK_XBUTTON1;
          is_down = (wParam == WM_XBUTTONDOWN);
          handled_msg = true;
        } else if (xbtn == XBUTTON2) {
          vk = VK_XBUTTON2;
          is_down = (wParam == WM_XBUTTONDOWN);
          handled_msg = true;
        }
      } else if (wParam == WM_MBUTTONDOWN || wParam == WM_MBUTTONUP) {
        vk = VK_MBUTTON;
        is_down = (wParam == WM_MBUTTONDOWN);
        handled_msg = true;
      }

      if (handled_msg) {
        Impl* self = active_hook_instance.load(std::memory_order_acquire);
        if (self != nullptr) {
          const auto* ms = reinterpret_cast<const MSLLHOOKSTRUCT*>(lParam);
          KeyEventInput ev;
          ev.vk = vk;
          ev.is_down = is_down;
          ev.is_injected = (ms->flags & LLMHF_INJECTED) != 0;
          ev.extra_info = ms->dwExtraInfo;
          if (self->handle_key_event_core(ev)) {
            return 1;
          }
        }
      }
    }
    return CallNextHookEx(nullptr, nCode, wParam, lParam);
  }

  static void CALLBACK win_event_foreground_proc(HWINEVENTHOOK /*hook*/, DWORD event, HWND hwnd,
                                                 LONG /*idObject*/, LONG /*idChild*/,
                                                 DWORD /*eventThread*/, DWORD /*eventTime*/) {
    if (event != EVENT_SYSTEM_FOREGROUND || hwnd == nullptr) {
      return;
    }
    Impl* self = active_hook_instance.load(std::memory_order_acquire);
    if (self != nullptr) {
      DispatchAction action;
      action.kind = ActionKind::ForegroundHwnd;
      action.hwnd = hwnd;
      self->enqueue_single_action(std::move(action));
    }
  }

  void cancel_and_join_countdowns() {
    std::thread bind_to_join;
    std::thread add_to_join;
    {
      std::lock_guard<std::mutex> lock(countdown_mutex);
      bind_cancel = true;
      ++bind_gen;
      add_game_cancel = true;
      ++add_game_gen;
      bind_to_join = std::move(bind_thread);
      add_to_join = std::move(add_game_thread);
    }
    countdown_cv.notify_all();
    if (bind_to_join.joinable()) {
      bind_to_join.join();
    }
    if (add_to_join.joinable()) {
      add_to_join.join();
    }
  }
};

std::atomic<KeyController::Impl*> KeyController::Impl::active_hook_instance{nullptr};

KeyController::KeyController(SendKeyFn send_key_fn, bool dry_run)
    : impl_(std::make_unique<Impl>()) {
  impl_->dry_run = dry_run;
  if (send_key_fn) {
    impl_->send_key_fn = std::move(send_key_fn);
  } else if (dry_run) {
    impl_->send_key_fn = [](uint32_t, bool) {};
  } else {
    impl_->send_key_fn = &KeyController::send_os_key;
  }
}

KeyController::~KeyController() {
  if (impl_) {
    try {
      impl_->cancel_and_join_countdowns();
      stop_hooks();
      force_release_ptt();
    } catch (...) {
    }
  }
}

void KeyController::apply_config(const AppConfig& cfg) {
  Impl::DetachedGameHandles old_handles;
  ActionBatch batch;
  {
    std::lock_guard<std::mutex> lock(impl_->state_mutex);

    const uint32_t old_ptt_vk = impl_->ptt_vk;
    const uint32_t old_mute_vk = impl_->mute_vk;
    const uint32_t old_cough_vk = impl_->cough_mute_vk;

    // If PTT key changed while actively transmitting, release the old key first.
    if (impl_->transmitting && old_ptt_vk != cfg.ptt_vk) {
      const uint32_t release_vk = impl_->active_ptt_vk;
      impl_->transmitting = false;
      impl_->active_ptt_vk = 0;
      impl_->transmitting_atomic.store(false, std::memory_order_release);
      if (release_vk != 0) {
        batch.push_send_key(release_vk, false);
      }
      batch.push_ptt_state(false);
    }

    impl_->ptt_vk = cfg.ptt_vk;
    impl_->mute_vk = cfg.mute_vk;
    impl_->cough_mute_vk = cfg.cough_mute_vk;
    impl_->swallow_mute_key = cfg.swallow_mute_key;
    impl_->chat_guard_enter = cfg.chat_guard_enter;
    impl_->focus_scope = cfg.focus_scope;
    impl_->target_games = cfg.target_games;

    impl_->mute_vk_atomic.store(impl_->mute_vk, std::memory_order_release);
    impl_->cough_mute_vk_atomic.store(impl_->cough_mute_vk, std::memory_order_release);
    impl_->chat_guard_armed_atomic.store(impl_->chat_guard_enter && is_printable_vk(impl_->ptt_vk),
                                         std::memory_order_release);

    if (!impl_->chat_guard_enter || !is_printable_vk(impl_->ptt_vk)) {
      impl_->chat_paused = false;
      impl_->chat_pause_start_ms = 0;
      impl_->chat_paused_atomic.store(false, std::memory_order_release);
      impl_->chat_pause_start_atomic.store(0, std::memory_order_release);
    }
    if (old_cough_vk != impl_->cough_mute_vk) {
      impl_->cough_muted = false;
      impl_->cough_muted_atomic.store(false, std::memory_order_release);
    }
    if (old_mute_vk != impl_->mute_vk) {
      impl_->mute_physically_down = false;
      impl_->swallowed_mute_down = false;
    }

    if (impl_->latched_game_active) {
      if (impl_->focus_scope == FocusScope::Global ||
          (impl_->focus_scope == FocusScope::TargetGamesOnly &&
           !exe_matches_target_list(impl_->latched_game_exe, impl_->target_games))) {
        old_handles = impl_->detach_latched_game_locked();
      }
    }

    impl_->focused_is_target =
        exe_matches_target_list(impl_->focused_exe_name, impl_->target_games);
    impl_->focused_is_target_atomic.store(impl_->focused_is_target, std::memory_order_release);
    impl_->sync_scope_atomic_locked();
    if (!impl_->is_scope_active_locked() && impl_->cough_muted) {
      impl_->cough_muted = false;
      impl_->cough_muted_atomic.store(false, std::memory_order_release);
    }

    impl_->reconcile_ptt_locked(batch);
  }

  old_handles.release();
  impl_->dispatch_batch(batch);
}

bool KeyController::start_hooks() {
  if (impl_->dry_run) {
    return false;
  }

  std::lock_guard<std::mutex> lifecycle_lock(impl_->hook_lifecycle_mutex);
  if (impl_->hooks_active.load(std::memory_order_acquire)) {
    return true;
  }

  Impl* expected = nullptr;
  if (!Impl::active_hook_instance.compare_exchange_strong(expected, impl_.get(),
                                                          std::memory_order_acq_rel)) {
    return false;
  }

  impl_->start_dispatch_thread();

  std::mutex ready_mutex;
  std::condition_variable ready_cv;
  bool ready = false;
  bool installed_ok = false;

  impl_->hook_thread = std::thread([this, &ready_mutex, &ready_cv, &ready, &installed_ok]() {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);

    // Force creation of this thread's message queue before signaling readiness.
    MSG msg{};
    PeekMessageW(&msg, nullptr, WM_USER, WM_USER, PM_NOREMOVE);
    impl_->hook_thread_id.store(GetCurrentThreadId(), std::memory_order_release);

    HINSTANCE mod = GetModuleHandleW(nullptr);
    const bool need_kb = impl_->want_kb_hook_atomic.load(std::memory_order_acquire);
    HHOOK kb_hook = need_kb
                        ? SetWindowsHookExW(WH_KEYBOARD_LL, &Impl::low_level_keyboard_proc, mod, 0)
                        : nullptr;
    const bool need_mouse = impl_->want_mouse_hook_atomic.load(std::memory_order_acquire);
    HHOOK mouse_hook =
        need_mouse ? SetWindowsHookExW(WH_MOUSE_LL, &Impl::low_level_mouse_proc, mod, 0) : nullptr;
    HWINEVENTHOOK win_hook =
        SetWinEventHook(EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND, nullptr,
                        &Impl::win_event_foreground_proc, 0, 0, WINEVENT_OUTOFCONTEXT);

    const bool ok = (win_hook != nullptr && (!need_kb || kb_hook != nullptr) &&
                     (!need_mouse || mouse_hook != nullptr));
    {
      std::lock_guard<std::mutex> lock(ready_mutex);
      installed_ok = ok;
      ready = true;
    }
    ready_cv.notify_one();

    if (ok) {
      // Seed initial foreground window asynchronously on the dispatch thread.
      HWND fg = GetForegroundWindow();
      if (fg != nullptr) {
        DispatchAction seed;
        seed.kind = ActionKind::ForegroundHwnd;
        seed.hwnd = fg;
        impl_->enqueue_single_action(std::move(seed));
      }

      while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (msg.hwnd == nullptr && msg.message == kMsgSyncInputHooks) {
          const bool want_kb = impl_->want_kb_hook_atomic.load(std::memory_order_acquire);
          if (want_kb && kb_hook == nullptr) {
            kb_hook = SetWindowsHookExW(WH_KEYBOARD_LL, &Impl::low_level_keyboard_proc, mod, 0);
          } else if (!want_kb && kb_hook != nullptr) {
            UnhookWindowsHookEx(kb_hook);
            kb_hook = nullptr;
          }
          const bool want_mouse = impl_->want_mouse_hook_atomic.load(std::memory_order_acquire);
          if (want_mouse && mouse_hook == nullptr) {
            mouse_hook = SetWindowsHookExW(WH_MOUSE_LL, &Impl::low_level_mouse_proc, mod, 0);
          } else if (!want_mouse && mouse_hook != nullptr) {
            UnhookWindowsHookEx(mouse_hook);
            mouse_hook = nullptr;
          }
          continue;
        }
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
      }
    }

    if (win_hook != nullptr) {
      UnhookWinEvent(win_hook);
    }
    if (mouse_hook != nullptr) {
      UnhookWindowsHookEx(mouse_hook);
    }
    if (kb_hook != nullptr) {
      UnhookWindowsHookEx(kb_hook);
    }
    impl_->hook_thread_id.store(0, std::memory_order_release);
  });

  {
    std::unique_lock<std::mutex> lock(ready_mutex);
    ready_cv.wait(lock, [&] { return ready; });
  }

  if (!installed_ok) {
    if (impl_->hook_thread.joinable()) {
      impl_->hook_thread.join();
    }
    Impl* current = impl_.get();
    Impl::active_hook_instance.compare_exchange_strong(current, nullptr, std::memory_order_acq_rel);
    impl_->stop_dispatch_thread();
    return false;
  }

  impl_->hooks_active.store(true, std::memory_order_release);
  return true;
}

void KeyController::stop_hooks() {
  std::lock_guard<std::mutex> lifecycle_lock(impl_->hook_lifecycle_mutex);
  if (impl_->hook_thread.joinable()) {
    const DWORD tid = impl_->hook_thread_id.load(std::memory_order_acquire);
    if (tid != 0) {
      PostThreadMessageW(tid, WM_QUIT, 0, 0);
    }
    impl_->hook_thread.join();
  }

  Impl::DetachedGameHandles old_handles;
  {
    std::lock_guard<std::mutex> lock(impl_->state_mutex);
    old_handles = impl_->detach_latched_game_locked();
    impl_->sync_scope_atomic_locked();
  }
  old_handles.release();

  Impl* current = impl_.get();
  Impl::active_hook_instance.compare_exchange_strong(current, nullptr, std::memory_order_acq_rel);
  impl_->hooks_active.store(false, std::memory_order_release);
  impl_->stop_dispatch_thread();
}

void KeyController::set_callbacks(MuteToggleCallback on_mute_toggle, PttStateCallback on_ptt_state,
                                  FocusChangeCallback on_focus_change) {
  std::lock_guard<std::mutex> lock(impl_->callback_mutex);
  impl_->on_mute_toggle = std::move(on_mute_toggle);
  impl_->on_ptt_state = std::move(on_ptt_state);
  impl_->on_focus_change = std::move(on_focus_change);
}

void KeyController::set_voice_active(bool active, uint64_t now_ms) {
  const uint64_t effective_now_ms = (!impl_->dry_run && now_ms == 0) ? GetTickCount64() : now_ms;

  // Lock-free, zero-allocation fast path for steady-state audio callbacks.
  const bool prev_voice = impl_->voice_active_atomic.load(std::memory_order_acquire);
  if (active == prev_voice) {
    if (!impl_->chat_paused_atomic.load(std::memory_order_acquire)) {
      return;
    }
    const uint64_t pause_start = impl_->chat_pause_start_atomic.load(std::memory_order_acquire);
    if (effective_now_ms == 0 || effective_now_ms < pause_start ||
        (effective_now_ms - pause_start) < kChatPauseAutoExpireMs) {
      return;
    }
  }

  ActionBatch batch;
  {
    std::lock_guard<std::mutex> lock(impl_->state_mutex);
    impl_->voice_active = active;
    impl_->voice_active_atomic.store(active, std::memory_order_release);
    impl_->expire_chat_pause_if_needed_locked(effective_now_ms);
    impl_->reconcile_ptt_locked(batch);
  }

  impl_->dispatch_batch(batch);
}

void KeyController::set_muted(bool muted, bool fire_callback) {
  ActionBatch batch;
  {
    std::lock_guard<std::mutex> lock(impl_->state_mutex);
    if (impl_->muted == muted) {
      return;
    }
    impl_->muted = muted;
    impl_->muted_atomic.store(muted, std::memory_order_release);
    impl_->reconcile_ptt_locked(batch);
    if (fire_callback) {
      batch.push_mute_toggle(muted);
    }
  }

  impl_->dispatch_batch(batch);
}

void KeyController::toggle_muted(bool fire_callback) {
  ActionBatch batch;
  {
    std::lock_guard<std::mutex> lock(impl_->state_mutex);
    impl_->muted = !impl_->muted;
    impl_->muted_atomic.store(impl_->muted, std::memory_order_release);
    impl_->reconcile_ptt_locked(batch);
    if (fire_callback) {
      batch.push_mute_toggle(impl_->muted);
    }
  }

  impl_->dispatch_batch(batch);
}

bool KeyController::is_muted() const { return impl_->muted_atomic.load(std::memory_order_acquire); }

bool KeyController::is_transmitting() const {
  return impl_->transmitting_atomic.load(std::memory_order_acquire);
}

bool KeyController::is_cough_muted() const {
  return impl_->cough_muted_atomic.load(std::memory_order_acquire);
}

bool KeyController::is_chat_paused() const {
  return impl_->chat_paused_atomic.load(std::memory_order_acquire);
}

bool KeyController::is_target_focused() const {
  return impl_->focused_is_target_atomic.load(std::memory_order_acquire);
}

bool KeyController::is_fullscreen_focused() const {
  return impl_->focused_is_fullscreen_atomic.load(std::memory_order_acquire);
}

bool KeyController::is_scope_active() const {
  return impl_->scope_active_atomic.load(std::memory_order_acquire);
}

bool KeyController::is_game_session_active() const {
  return impl_->game_session_active_atomic.load(std::memory_order_acquire);
}

bool KeyController::is_focused_excluded_desktop_app() const {
  return impl_->focused_is_excluded_atomic.load(std::memory_order_acquire);
}

bool KeyController::is_keyboard_hook_desired() const {
  return impl_->want_kb_hook_atomic.load(std::memory_order_acquire);
}

bool KeyController::is_mouse_hook_desired() const {
  return impl_->want_mouse_hook_atomic.load(std::memory_order_acquire);
}

void KeyController::refresh_foreground_window() {
  if (impl_->dry_run) {
    return;
  }
  HWND fg = GetForegroundWindow();
  if (impl_->dispatch_running.load(std::memory_order_acquire)) {
    DispatchAction action;
    action.kind = ActionKind::ForegroundHwnd;
    action.hwnd = fg;
    impl_->enqueue_single_action(std::move(action));
  } else {
    impl_->inspect_and_update_foreground_hwnd(fg, /*force_sync=*/false);
  }
}

void KeyController::set_focused_exe_for_test(const std::wstring& exe_name) {
  set_focused_window_for_test(exe_name, /*is_fullscreen=*/false);
}

void KeyController::set_focused_window_for_test(const std::wstring& exe_name, bool is_fullscreen) {
  impl_->focused_is_excluded_atomic.store(is_excluded_non_game_exe(exe_name),
                                          std::memory_order_release);
  impl_->update_focused_window(exe_name, is_fullscreen, /*always_notify=*/true,
                               /*force_sync=*/false);
}

void KeyController::clear_latched_game_for_test() {
  Impl::DetachedGameHandles old_handles;
  ActionBatch batch;
  {
    std::lock_guard<std::mutex> lock(impl_->state_mutex);
    if (!impl_->latched_game_active) {
      return;
    }
    const bool prev_session = impl_->is_game_session_active_locked();
    old_handles = impl_->detach_latched_game_locked();
    const bool next_scope = impl_->is_scope_active_locked();
    const bool next_session = impl_->is_game_session_active_locked();
    impl_->sync_scope_atomic_locked();
    if (next_session != prev_session) {
      batch.push_focus_change(next_scope, impl_->focused_exe_name);
    }
  }
  old_handles.release();
  impl_->dispatch_batch(batch);
}

bool KeyController::handle_key_event(const KeyEventInput& ev) {
  return impl_->handle_key_event_core(ev);
}

void KeyController::begin_key_capture(KeyCaptureCallback cb) {
  std::lock_guard<std::mutex> lock(impl_->state_mutex);
  impl_->capture_cb = std::move(cb);
  impl_->capturing_key = true;
  impl_->capturing_key_atomic.store(true, std::memory_order_release);
  impl_->sync_input_hooks_demand_locked();
}

void KeyController::cancel_key_capture() {
  std::lock_guard<std::mutex> lock(impl_->state_mutex);
  impl_->capture_cb = nullptr;
  impl_->capturing_key = false;
  impl_->capturing_key_atomic.store(false, std::memory_order_release);
  impl_->sync_input_hooks_demand_locked();
}

bool KeyController::is_capturing_key() const {
  return impl_->capturing_key_atomic.load(std::memory_order_acquire);
}

void KeyController::trigger_bind_helper_countdown(int seconds,
                                                  std::function<void(int remaining)> on_tick,
                                                  std::function<void()> on_done) {
  if (impl_->dry_run) {
    for (int rem = seconds; rem > 0; --rem) {
      if (on_tick) {
        on_tick(rem);
      }
    }
    uint32_t vk = 0;
    {
      std::lock_guard<std::mutex> lock(impl_->state_mutex);
      vk = impl_->ptt_vk;
    }
    if (vk != 0 && impl_->send_key_fn) {
      impl_->send_key_fn(vk, true);
      impl_->send_key_fn(vk, false);
    }
    if (on_done) {
      on_done();
    }
    return;
  }

  std::thread prev_thread;
  uint64_t my_gen = 0;
  {
    std::lock_guard<std::mutex> lock(impl_->countdown_mutex);
    impl_->bind_cancel = true;
    my_gen = ++impl_->bind_gen;
    prev_thread = std::move(impl_->bind_thread);
  }
  impl_->countdown_cv.notify_all();
  if (prev_thread.joinable()) {
    prev_thread.join();
  }

  {
    std::lock_guard<std::mutex> lock(impl_->countdown_mutex);
    impl_->bind_cancel = false;
    impl_->bind_thread = std::thread(
        [this, seconds, my_gen, tick = std::move(on_tick), done = std::move(on_done)]() {
          for (int rem = seconds; rem > 0; --rem) {
            {
              std::lock_guard<std::mutex> lock(impl_->countdown_mutex);
              if (impl_->bind_cancel || impl_->bind_gen != my_gen) {
                return;
              }
            }
            if (tick) {
              tick(rem);
            }
            std::unique_lock<std::mutex> lock(impl_->countdown_mutex);
            if (impl_->countdown_cv.wait_for(lock, std::chrono::seconds(1), [&] {
                  return impl_->bind_cancel || impl_->bind_gen != my_gen;
                })) {
              return;
            }
          }

          uint32_t vk = 0;
          {
            std::lock_guard<std::mutex> lock(impl_->state_mutex);
            vk = impl_->ptt_vk;
          }
          if (vk != 0 && impl_->send_key_fn) {
            impl_->send_key_fn(vk, true);
            {
              std::unique_lock<std::mutex> lock(impl_->countdown_mutex);
              impl_->countdown_cv.wait_for(lock, std::chrono::milliseconds(100), [&] {
                return impl_->bind_cancel || impl_->bind_gen != my_gen;
              });
            }
            impl_->send_key_fn(vk, false);
          }

          {
            std::lock_guard<std::mutex> lock(impl_->countdown_mutex);
            if (impl_->bind_cancel || impl_->bind_gen != my_gen) {
              return;
            }
          }
          if (done) {
            done();
          }
        });
  }
}

void KeyController::trigger_add_focused_game_countdown(
    int seconds, std::function<void(int remaining)> on_tick,
    std::function<void(const std::wstring& exe_name)> on_done) {
  if (impl_->dry_run) {
    for (int rem = seconds; rem > 0; --rem) {
      if (on_tick) {
        on_tick(rem);
      }
    }
    std::wstring exe_name;
    {
      std::lock_guard<std::mutex> lock(impl_->state_mutex);
      exe_name = impl_->focused_exe_name;
    }
    if (on_done) {
      on_done(exe_name);
    }
    return;
  }

  std::thread prev_thread;
  uint64_t my_gen = 0;
  {
    std::lock_guard<std::mutex> lock(impl_->countdown_mutex);
    impl_->add_game_cancel = true;
    my_gen = ++impl_->add_game_gen;
    prev_thread = std::move(impl_->add_game_thread);
  }
  impl_->countdown_cv.notify_all();
  if (prev_thread.joinable()) {
    prev_thread.join();
  }

  {
    std::lock_guard<std::mutex> lock(impl_->countdown_mutex);
    impl_->add_game_cancel = false;
    impl_->add_game_thread = std::thread(
        [this, seconds, my_gen, tick = std::move(on_tick), done = std::move(on_done)]() {
          for (int rem = seconds; rem > 0; --rem) {
            {
              std::lock_guard<std::mutex> lock(impl_->countdown_mutex);
              if (impl_->add_game_cancel || impl_->add_game_gen != my_gen) {
                return;
              }
            }
            if (tick) {
              tick(rem);
            }
            std::unique_lock<std::mutex> lock(impl_->countdown_mutex);
            if (impl_->countdown_cv.wait_for(lock, std::chrono::seconds(1), [&] {
                  return impl_->add_game_cancel || impl_->add_game_gen != my_gen;
                })) {
              return;
            }
          }

          {
            std::lock_guard<std::mutex> lock(impl_->countdown_mutex);
            if (impl_->add_game_cancel || impl_->add_game_gen != my_gen) {
              return;
            }
          }

          const std::wstring exe_name = query_hwnd_exe_name(GetForegroundWindow());
          if (done) {
            done(exe_name);
          }
        });
  }
}

void KeyController::force_release_ptt() {
  if (!impl_) {
    return;
  }

  ActionBatch batch;
  {
    std::lock_guard<std::mutex> lock(impl_->state_mutex);
    impl_->voice_active = false;
    impl_->voice_active_atomic.store(false, std::memory_order_release);
    if (impl_->transmitting) {
      const uint32_t release_vk = impl_->active_ptt_vk;
      impl_->transmitting = false;
      impl_->active_ptt_vk = 0;
      impl_->transmitting_atomic.store(false, std::memory_order_release);
      if (release_vk != 0) {
        batch.push_send_key(release_vk, false);
      }
      batch.push_ptt_state(false);
    }
  }

  impl_->dispatch_batch(batch, /*wait_if_async=*/true);
}

bool KeyController::exe_matches_target_list(const std::wstring& exe_name,
                                            const std::vector<std::wstring>& targets) {
  const std::wstring_view base = extract_exe_basename(exe_name);
  if (base.empty()) {
    return false;
  }

  const std::wstring base_str(base);
  for (const auto& target : targets) {
    const std::wstring_view target_base = extract_exe_basename(target);
    if (target_base.empty()) {
      continue;
    }
    const std::wstring target_str(target_base);
    if (_wcsicmp(base_str.c_str(), target_str.c_str()) == 0) {
      return true;
    }
  }
  return false;
}

bool KeyController::is_fullscreen_game_candidate(const FullscreenCandidateInfo& info) {
  if (!info.is_visible || info.is_minimized || info.is_desktop_or_shell) {
    return false;
  }
  if (!info.class_name.empty() && is_shell_or_desktop_class(info.class_name)) {
    return false;
  }
  if (is_excluded_non_game_exe(info.exe_name)) {
    return false;
  }

  if (info.d3d_exclusive_fullscreen && !info.has_caption) {
    return true;
  }

  // Standard maximized desktop windows with a title bar are not borderless games (even when the
  // Windows taskbar is set to auto-hide).
  if (info.has_caption && info.is_maximized) {
    return false;
  }

  const LONG mon_w = info.monitor_rect.right - info.monitor_rect.left;
  const LONG mon_h = info.monitor_rect.bottom - info.monitor_rect.top;
  if (mon_w <= 0 || mon_h <= 0) {
    return false;
  }

  return info.client_screen_rect.left <= info.monitor_rect.left + 1 &&
         info.client_screen_rect.top <= info.monitor_rect.top + 1 &&
         info.client_screen_rect.right >= info.monitor_rect.right - 1 &&
         info.client_screen_rect.bottom >= info.monitor_rect.bottom - 1;
}

void KeyController::send_os_key(uint32_t vk, bool down) {
  if (vk == 0) {
    return;
  }

  INPUT input{};
  if (vk == VK_XBUTTON1 || vk == VK_XBUTTON2) {
    input.type = INPUT_MOUSE;
    input.mi.dwFlags = down ? MOUSEEVENTF_XDOWN : MOUSEEVENTF_XUP;
    input.mi.mouseData = (vk == VK_XBUTTON1) ? XBUTTON1 : XBUTTON2;
    input.mi.dwExtraInfo = kOpenMicInjectedTag;
    SendInput(1, &input, sizeof(INPUT));
    return;
  }

  if (vk == VK_MBUTTON) {
    input.type = INPUT_MOUSE;
    input.mi.dwFlags = down ? MOUSEEVENTF_MIDDLEDOWN : MOUSEEVENTF_MIDDLEUP;
    input.mi.dwExtraInfo = kOpenMicInjectedTag;
    SendInput(1, &input, sizeof(INPUT));
    return;
  }

  input.type = INPUT_KEYBOARD;
  input.ki.wVk = static_cast<WORD>(vk);
  input.ki.wScan = static_cast<WORD>(MapVirtualKeyW(vk, MAPVK_VK_TO_VSC));
  DWORD flags = 0;
  if (is_extended_vk(vk)) {
    flags |= KEYEVENTF_EXTENDEDKEY;
  }
  if (!down) {
    flags |= KEYEVENTF_KEYUP;
  }
  input.ki.dwFlags = flags;
  input.ki.dwExtraInfo = kOpenMicInjectedTag;
  SendInput(1, &input, sizeof(INPUT));
}

}  // namespace openmic
