#include "openmic/app_window.h"

#include <dwmapi.h>
#include <shellapi.h>
#include <windowsx.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <cwchar>
#include <vector>

#include "openmic/ui_renderer.h"

namespace openmic {
namespace {

constexpr wchar_t kStudioClassName[] = L"OpenMicStudioWindowClass";
constexpr UINT kMsgTrayIcon = WM_APP + 100;
constexpr UINT kMsgRefreshUi = WM_APP + 101;
constexpr UINT kMsgUpdateTray = WM_APP + 102;
constexpr UINT_PTR kTimerUiRefresh = 1;
constexpr UINT kRefreshIntervalMs = 33;
constexpr uint64_t kToastDurationMs = 4500;
constexpr uint64_t kTooltipDelayMs = 170;
constexpr uint64_t kTooltipWarmWindowMs = 320;
constexpr float kTooltipFadeMs = 140.0f;
constexpr UINT kTrayIconId = 1;

enum MenuCmd : UINT {
  kCmdOpenStudio = 1001,
  kCmdToggleMute = 1002,
  kCmdToggleVad = 1003,
  kCmdToggleScope = 1004,
  kCmdCycleHud = 1005,
  kCmdToggleStartup = 1006,
  kCmdQuit = 1007,
  kCmdToggleCloseToTray = 1008,
};

enum class TrayVisualState {
  Listening = 0,
  Transmitting = 1,
  Muted = 2,
  Standby = 3,
  MutedStandby = 4,
};

inline float clamp01(float v) { return std::clamp(v, 0.0f, 1.0f); }

float query_dpi_scale(HWND hwnd) {
  UINT dpi = (hwnd != nullptr) ? GetDpiForWindow(hwnd) : GetDpiForSystem();
  if (dpi == 0) dpi = 96;
  return std::clamp(static_cast<float>(dpi) / 96.0f, 0.75f, 4.0f);
}

void apply_dark_titlebar_and_corners(HWND hwnd) {
  if (hwnd == nullptr) return;
  const BOOL dark = TRUE;
  constexpr DWORD kAttrImmersiveDarkMode = 20;
  constexpr DWORD kAttrImmersiveDarkModeLegacy = 19;
  if (FAILED(DwmSetWindowAttribute(hwnd, kAttrImmersiveDarkMode, &dark, sizeof(dark)))) {
    DwmSetWindowAttribute(hwnd, kAttrImmersiveDarkModeLegacy, &dark, sizeof(dark));
  }
  constexpr DWORD kAttrWindowCornerPreference = 33;
  const DWORD corner_round = 2;  // DWMWCP_ROUND
  DwmSetWindowAttribute(hwnd, kAttrWindowCornerPreference, &corner_round, sizeof(corner_round));
}

bool is_slider_control(ControlId id) {
  switch (id) {
    case ControlId::OpenThresholdSlider:
    case ControlId::CloseThresholdSlider:
    case ControlId::HoldMsSlider:
    case ControlId::ClickFilterSlider:
    case ControlId::CueVolumeSlider:
      return true;
    default:
      return false;
  }
}

float sdf_capsule(float px, float py, float ax, float ay, float bx, float by, float r) {
  const float pax = px - ax;
  const float pay = py - ay;
  const float bax = bx - ax;
  const float bay = by - ay;
  const float denom = bax * bax + bay * bay;
  const float h = (denom > 1e-6f) ? clamp01((pax * bax + pay * bay) / denom) : 0.0f;
  const float dx = pax - bax * h;
  const float dy = pay - bay * h;
  return std::sqrt(dx * dx + dy * dy) - r;
}

float sdf_rounded_square(float px, float py, float cx, float cy, float half, float r) {
  const float qx = std::fabs(px - cx) - (half - r);
  const float qy = std::fabs(py - cy) - (half - r);
  const float ox = std::max(qx, 0.0f);
  const float oy = std::max(qy, 0.0f);
  return std::sqrt(ox * ox + oy * oy) + std::min(std::max(qx, qy), 0.0f) - r;
}

// Procedural 32x32 ARGB studio microphone HICON via CreateIconIndirect.
HICON create_procedural_tray_icon(TrayVisualState state) {
  constexpr int kSize = 32;

  BITMAPINFO bmi{};
  bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
  bmi.bmiHeader.biWidth = kSize;
  bmi.bmiHeader.biHeight = -kSize;  // top-down
  bmi.bmiHeader.biPlanes = 1;
  bmi.bmiHeader.biBitCount = 32;
  bmi.bmiHeader.biCompression = BI_RGB;

  void* bits = nullptr;
  HDC screen_dc = GetDC(nullptr);
  HBITMAP color_bmp = CreateDIBSection(screen_dc, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
  if (screen_dc != nullptr) {
    ReleaseDC(nullptr, screen_dc);
  }
  if (color_bmp == nullptr || bits == nullptr) {
    if (color_bmp != nullptr) DeleteObject(color_bmp);
    return nullptr;
  }

  auto* pixels = static_cast<uint32_t*>(bits);
  std::memset(pixels, 0,
              static_cast<size_t>(kSize) * static_cast<size_t>(kSize) * sizeof(uint32_t));

  struct Rgba {
    float r, g, b, a;
  };
  auto over = [](Rgba dst, Rgba src) -> Rgba {
    const float sa = clamp01(src.a);
    const float out_a = sa + dst.a * (1.0f - sa);
    if (out_a <= 1e-6f) return {0.0f, 0.0f, 0.0f, 0.0f};
    const float inv = 1.0f - sa;
    return {
        (src.r * sa + dst.r * dst.a * inv) / out_a,
        (src.g * sa + dst.g * dst.a * inv) / out_a,
        (src.b * sa + dst.b * dst.a * inv) / out_a,
        out_a,
    };
  };

  Rgba bg_col{0x1A / 255.0f, 0x1A / 255.0f, 0x19 / 255.0f, 1.0f};
  Rgba ring_col{0x2E / 255.0f, 0xCC / 255.0f, 0x71 / 255.0f, 1.0f};
  Rgba mic_col{0xF5 / 255.0f, 0xF5 / 255.0f, 0xF3 / 255.0f, 1.0f};
  Rgba slash_col{0xE5 / 255.0f, 0x48 / 255.0f, 0x4D / 255.0f, 1.0f};

  if (state == TrayVisualState::Transmitting) {
    bg_col = {0xFF / 255.0f, 0x5C / 255.0f, 0x00 / 255.0f, 1.0f};
    ring_col = {0xFF / 255.0f, 0x8C / 255.0f, 0x42 / 255.0f, 1.0f};
    mic_col = {1.0f, 1.0f, 1.0f, 1.0f};
  } else if (state == TrayVisualState::Muted || state == TrayVisualState::MutedStandby) {
    bg_col = {0x26 / 255.0f, 0x13 / 255.0f, 0x15 / 255.0f, 1.0f};
    ring_col = {0xE5 / 255.0f, 0x48 / 255.0f, 0x4D / 255.0f, 1.0f};
    mic_col = {0xB8 / 255.0f, 0xB4 / 255.0f, 0xB4 / 255.0f, 1.0f};
  } else if (state == TrayVisualState::Standby) {
    bg_col = {0x1A / 255.0f, 0x1A / 255.0f, 0x19 / 255.0f, 1.0f};
    ring_col = {0x5C / 255.0f, 0x63 / 255.0f, 0x60 / 255.0f, 1.0f};
    mic_col = {0xB4 / 255.0f, 0xB4 / 255.0f, 0xAE / 255.0f, 1.0f};
  }

  for (int y = 0; y < kSize; ++y) {
    const float fy = static_cast<float>(y) + 0.5f;
    for (int x = 0; x < kSize; ++x) {
      const float fx = static_cast<float>(x) + 0.5f;
      Rgba px{0.0f, 0.0f, 0.0f, 0.0f};

      // Rounded hardware squircle badge.
      const float d_box = sdf_rounded_square(fx, fy, 16.0f, 16.0f, 14.2f, 6.2f);
      const float outer = clamp01(0.5f - d_box);
      const float inner = clamp01(0.5f - (d_box + 2.1f));
      if (outer > 0.0f) {
        if (inner > 0.0f) {
          px = over(px, {bg_col.r, bg_col.g, bg_col.b, inner});
        }
        const float border = clamp01(outer - inner);
        if (border > 0.0f) {
          px = over(px, {ring_col.r, ring_col.g, ring_col.b, border});
        }
      }

      // Condenser microphone capsule (centered).
      const float d_cap = sdf_capsule(fx, fy, 16.0f, 10.0f, 16.0f, 16.2f, 3.6f);
      if (d_cap < 1.0f) {
        px = over(px, {mic_col.r, mic_col.g, mic_col.b, clamp01(0.5f - d_cap)});
      }

      // U-shaped cradle arc around lower capsule.
      const float arc_dx = fx - 16.0f;
      const float arc_dy = fy - 15.8f;
      const float arc_r = std::sqrt(arc_dx * arc_dx + arc_dy * arc_dy);
      float d_cradle = 100.0f;
      if (fy >= 15.6f) {
        d_cradle = std::fabs(arc_r - 6.0f) - 1.1f;
      } else if (fy >= 13.5f) {
        const float dl =
            std::sqrt((fx - 10.0f) * (fx - 10.0f) + (fy - 15.6f) * (fy - 15.6f)) - 1.1f;
        const float dr =
            std::sqrt((fx - 22.0f) * (fx - 22.0f) + (fy - 15.6f) * (fy - 15.6f)) - 1.1f;
        d_cradle = std::min(dl, dr);
      }
      if (d_cradle < 1.0f) {
        px = over(px, {mic_col.r, mic_col.g, mic_col.b, clamp01(0.5f - d_cradle)});
      }

      // Stem + base stand.
      const float d_stem = sdf_capsule(fx, fy, 16.0f, 21.8f, 16.0f, 25.0f, 1.1f);
      const float d_base = sdf_capsule(fx, fy, 12.2f, 25.2f, 19.8f, 25.2f, 1.1f);
      const float d_stand = std::min(d_stem, d_base);
      if (d_stand < 1.0f) {
        px = over(px, {mic_col.r, mic_col.g, mic_col.b, clamp01(0.5f - d_stand)});
      }

      // Bold crimson diagonal slash when muted.
      if (state == TrayVisualState::Muted || state == TrayVisualState::MutedStandby) {
        const float d_slash_cut = sdf_capsule(fx, fy, 7.2f, 24.8f, 24.8f, 7.2f, 2.7f);
        if (d_slash_cut < 1.0f && outer > 0.0f) {
          px = over(px, {bg_col.r, bg_col.g, bg_col.b, clamp01(0.5f - d_slash_cut) * outer});
        }
        const float d_slash = sdf_capsule(fx, fy, 7.2f, 24.8f, 24.8f, 7.2f, 1.65f);
        if (d_slash < 1.0f) {
          px = over(px, {slash_col.r, slash_col.g, slash_col.b, clamp01(0.5f - d_slash)});
        }
      }

      const uint8_t a8 = static_cast<uint8_t>(std::clamp(px.a * 255.0f + 0.5f, 0.0f, 255.0f));
      const uint8_t r8 = static_cast<uint8_t>(std::clamp(px.r * 255.0f + 0.5f, 0.0f, 255.0f));
      const uint8_t g8 = static_cast<uint8_t>(std::clamp(px.g * 255.0f + 0.5f, 0.0f, 255.0f));
      const uint8_t b8 = static_cast<uint8_t>(std::clamp(px.b * 255.0f + 0.5f, 0.0f, 255.0f));
      pixels[static_cast<size_t>(y) * kSize + x] =
          (static_cast<uint32_t>(a8) << 24) | (static_cast<uint32_t>(r8) << 16) |
          (static_cast<uint32_t>(g8) << 8) | static_cast<uint32_t>(b8);
    }
  }

  HBITMAP mask_bmp = CreateBitmap(kSize, kSize, 1, 1, nullptr);
  HICON icon = nullptr;
  if (mask_bmp != nullptr) {
    ICONINFO ii{};
    ii.fIcon = TRUE;
    ii.hbmMask = mask_bmp;
    ii.hbmColor = color_bmp;
    icon = CreateIconIndirect(&ii);
    DeleteObject(mask_bmp);
  }
  DeleteObject(color_bmp);
  return icon;
}

}  // namespace

struct AppWindow::Impl {
  HINSTANCE hinst = nullptr;
  HWND hwnd = nullptr;
  DWORD ui_thread_id = 0;
  SharedTelemetry* telemetry = nullptr;
  AppCallbacks callbacks{};

  mutable SRWLOCK state_lock = SRWLOCK_INIT;
  AppConfig config{};
  std::wstring status_toast;
  uint64_t toast_expires_ms = 0;
  bool capturing_ptt_key = false;
  bool capturing_mute_key = false;

  UiRenderer renderer;
  DibSurface surface;
  std::vector<UiHitRegion> hit_regions;
  std::vector<UiTooltipRegion> tooltip_regions;
  float dpi_scale = 1.0f;
  bool visible = false;
  bool minimized = false;
  bool studio_active_reported = false;
  bool mouse_tracked = false;
  ControlId hovered_control = ControlId::None;
  ControlId active_drag_control = ControlId::None;
  TooltipTarget hovered_tooltip = TooltipTarget::None;
  uint64_t tooltip_hover_since_ms = 0;
  uint64_t tooltip_last_shown_ms = 0;

  struct FrameDigest {
    bool valid = false;
    uint32_t waveform_idx = 0;
    int current_db_tenths = 0;
    int peak_db_half = 0;
    int noise_floor_int = 0;
    int voice_pct = 0;
    bool transmitting = false;
    bool muted = false;
    bool cough_muted = false;
    bool chat_paused = false;
    bool calibrating = false;
    int cal_progress_milli = 0;
    bool click_rejected = false;
    bool device_connected = false;
    bool focused_fullscreen = false;
    int bind_countdown_sec = 0;
    int add_game_countdown_sec = 0;
    int tooltip_alpha_milli = 0;
    ControlId hovered_control = ControlId::None;
    ControlId active_drag_control = ControlId::None;
    TooltipTarget hovered_tooltip = TooltipTarget::None;
    bool capturing_ptt = false;
    bool capturing_mute = false;
    std::wstring status_toast;
    std::wstring device_name;
    std::wstring focused_exe;
    AppConfig config{};
    int dpi_milli = 0;

    bool static_equals(const FrameDigest& o) const {
      return valid == o.valid && transmitting == o.transmitting && muted == o.muted &&
             cough_muted == o.cough_muted && chat_paused == o.chat_paused &&
             calibrating == o.calibrating && cal_progress_milli == o.cal_progress_milli &&
             click_rejected == o.click_rejected && device_connected == o.device_connected &&
             focused_fullscreen == o.focused_fullscreen &&
             bind_countdown_sec == o.bind_countdown_sec &&
             add_game_countdown_sec == o.add_game_countdown_sec &&
             tooltip_alpha_milli == o.tooltip_alpha_milli && hovered_control == o.hovered_control &&
             active_drag_control == o.active_drag_control && hovered_tooltip == o.hovered_tooltip &&
             capturing_ptt == o.capturing_ptt && capturing_mute == o.capturing_mute &&
             status_toast == o.status_toast && device_name == o.device_name &&
             focused_exe == o.focused_exe && config == o.config && dpi_milli == o.dpi_milli;
    }

    bool operator==(const FrameDigest&) const = default;
  };
  FrameDigest last_frame_digest{};

  HICON icon_listening = nullptr;
  HICON icon_tx = nullptr;
  HICON icon_muted = nullptr;
  HICON icon_standby = nullptr;
  bool tray_added = false;
  TrayVisualState tray_state = TrayVisualState::Listening;
  UINT msg_taskbar_created = 0;

  void free_icons() {
    auto kill = [](HICON& h) {
      if (h != nullptr) {
        DestroyIcon(h);
        h = nullptr;
      }
    };
    kill(icon_listening);
    kill(icon_tx);
    kill(icon_muted);
    kill(icon_standby);
  }

  HICON icon_for_state(TrayVisualState s) const {
    switch (s) {
      case TrayVisualState::Transmitting:
        return icon_tx;
      case TrayVisualState::Muted:
      case TrayVisualState::MutedStandby:
        return icon_muted;
      case TrayVisualState::Standby:
        return icon_standby;
      case TrayVisualState::Listening:
        return icon_listening;
    }
    return icon_listening;
  }

  const wchar_t* tooltip_for_state(TrayVisualState s) const {
    switch (s) {
      case TrayVisualState::Transmitting:
        return L"OpenMic \u2014 Transmitting";
      case TrayVisualState::Muted:
        return L"OpenMic \u2014 Muted";
      case TrayVisualState::Standby:
        return L"OpenMic \u2014 Standby (Mic Off)";
      case TrayVisualState::MutedStandby:
        return L"OpenMic \u2014 Muted (Mic Off)";
      case TrayVisualState::Listening:
        return L"OpenMic \u2014 Listening";
    }
    return L"OpenMic";
  }

  void notify_studio_active_if_changed() {
    const bool now_active = visible && !minimized;
    if (now_active != studio_active_reported) {
      studio_active_reported = now_active;
      if (callbacks.on_studio_visibility_changed) {
        callbacks.on_studio_visibility_changed(now_active);
      }
    }
  }

  void add_or_update_tray(TrayVisualState state, bool force_add) {
    if (hwnd == nullptr) return;
    NOTIFYICONDATAW nid{};
    nid.cbSize = sizeof(NOTIFYICONDATAW);
    nid.hWnd = hwnd;
    nid.uID = kTrayIconId;
    nid.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
    nid.uCallbackMessage = kMsgTrayIcon;
    nid.hIcon = icon_for_state(state);
    wcsncpy_s(nid.szTip, tooltip_for_state(state), _TRUNCATE);

    if (!tray_added || force_add) {
      if (Shell_NotifyIconW(NIM_ADD, &nid)) {
        tray_added = true;
        tray_state = state;
      }
    } else if (state != tray_state) {
      if (Shell_NotifyIconW(NIM_MODIFY, &nid)) {
        tray_state = state;
      }
    }
  }

  void remove_tray() {
    if (!tray_added || hwnd == nullptr) return;
    NOTIFYICONDATAW nid{};
    nid.cbSize = sizeof(NOTIFYICONDATAW);
    nid.hWnd = hwnd;
    nid.uID = kTrayIconId;
    Shell_NotifyIconW(NIM_DELETE, &nid);
    tray_added = false;
  }

  void trim_working_set() {
    SetProcessWorkingSetSize(GetCurrentProcess(), static_cast<SIZE_T>(-1), static_cast<SIZE_T>(-1));
  }

  AppConfig snapshot_config() const {
    AcquireSRWLockShared(&state_lock);
    AppConfig copy = config;
    ReleaseSRWLockShared(&state_lock);
    return copy;
  }

  void commit_config(const AppConfig& next) {
    AppConfig clamped = next;
    clamp_config(clamped);
    // Defensive local clamps so UI invariants hold even before config.cpp clamps run.
    clamped.open_threshold_db = std::clamp(clamped.open_threshold_db, -60.0f, -2.0f);
    clamped.close_threshold_db =
        std::clamp(clamped.close_threshold_db, -66.0f, clamped.open_threshold_db - 2.0f);
    clamped.hold_ms = std::clamp(clamped.hold_ms, 50, 1500);
    clamped.attack_confirm_ms = std::clamp(clamped.attack_confirm_ms, 0, 60);
    clamped.cue_volume_pct = std::clamp(clamped.cue_volume_pct, 0, 100);

    AcquireSRWLockExclusive(&state_lock);
    config = clamped;
    ReleaseSRWLockExclusive(&state_lock);

    if (callbacks.on_config_changed) {
      callbacks.on_config_changed(clamped);
    }
  }

  void set_toast_internal(const std::wstring& msg) {
    AcquireSRWLockExclusive(&state_lock);
    status_toast = msg;
    toast_expires_ms = msg.empty() ? 0 : (GetTickCount64() + kToastDurationMs);
    ReleaseSRWLockExclusive(&state_lock);
  }

  bool find_region(ControlId id, RectF& out) const {
    for (const auto& r : hit_regions) {
      if (r.id == id) {
        out = r.bounds;
        return true;
      }
    }
    return false;
  }

  void render_frame(bool force_full = true) {
    if (!visible || minimized || hwnd == nullptr) return;

    dpi_scale = query_dpi_scale(hwnd);
    const int phys_w =
        std::max(1, static_cast<int>(std::lround(UiRenderer::kLogicalWidth * dpi_scale)));
    const int phys_h =
        std::max(1, static_cast<int>(std::lround(UiRenderer::kLogicalHeight * dpi_scale)));
    const bool surface_recreated =
        !surface.valid() || surface.width != phys_w || surface.height != phys_h;
    if (!surface.create(phys_w, phys_h)) {
      return;
    }

    UiViewModel vm;
    const uint64_t now_ms = GetTickCount64();
    {
      AcquireSRWLockExclusive(&state_lock);
      if (toast_expires_ms != 0 && now_ms >= toast_expires_ms) {
        status_toast.clear();
        toast_expires_ms = 0;
      }
      vm.config = config;
      vm.status_toast = status_toast;
      vm.capturing_ptt_key = capturing_ptt_key;
      vm.capturing_mute_key = capturing_mute_key;
      ReleaseSRWLockExclusive(&state_lock);
    }

    if (telemetry != nullptr) {
      vm.current_db = telemetry->current_db.load(std::memory_order_relaxed);
      vm.peak_db = telemetry->peak_db.load(std::memory_order_relaxed);
      vm.noise_floor_db = telemetry->noise_floor_db.load(std::memory_order_relaxed);
      vm.voice_confidence = telemetry->voice_confidence.load(std::memory_order_relaxed);
      vm.transmitting = telemetry->transmitting.load(std::memory_order_relaxed);
      vm.muted = telemetry->muted.load(std::memory_order_relaxed);
      vm.cough_muted = telemetry->cough_muted.load(std::memory_order_relaxed);
      vm.chat_paused = telemetry->chat_paused.load(std::memory_order_relaxed);
      vm.calibrating = telemetry->calibrating.load(std::memory_order_relaxed);
      vm.calibration_progress = telemetry->calibration_progress.load(std::memory_order_relaxed);
      vm.click_rejected =
          now_ms < telemetry->click_rejected_until_ms.load(std::memory_order_relaxed);
      vm.device_connected = telemetry->device_connected.load(std::memory_order_relaxed);
      vm.focused_fullscreen = telemetry->focused_fullscreen.load(std::memory_order_relaxed);
      vm.bind_countdown_sec = telemetry->bind_countdown_sec.load(std::memory_order_relaxed);
      vm.add_game_countdown_sec = telemetry->add_game_countdown_sec.load(std::memory_order_relaxed);
      vm.waveform_write_idx = telemetry->waveform_write_idx.load(std::memory_order_acquire) %
                              static_cast<uint32_t>(SharedTelemetry::kWaveformSize);
      vm.active_device_name = telemetry->get_active_device_name();
      vm.focused_exe_name = telemetry->get_focused_exe_name();
    }

    vm.hovered_control = hovered_control;
    vm.active_drag_control = active_drag_control;
    vm.hovered_tooltip = hovered_tooltip;

    float tip_opacity = 0.0f;
    if (hovered_tooltip != TooltipTarget::None && active_drag_control == ControlId::None &&
        !vm.capturing_ptt_key && !vm.capturing_mute_key) {
      if (now_ms >= tooltip_hover_since_ms + kTooltipDelayMs) {
        const float elapsed =
            static_cast<float>(now_ms - (tooltip_hover_since_ms + kTooltipDelayMs));
        const float t = clamp01(elapsed / kTooltipFadeMs);
        const float inv = 1.0f - t;
        tip_opacity = 1.0f - inv * inv * inv;  // 140 ms cubic ease-out
        tooltip_last_shown_ms = now_ms;
      }
    }
    vm.tooltip_opacity = tip_opacity;

    FrameDigest digest;
    digest.valid = true;
    digest.waveform_idx = vm.waveform_write_idx;
    digest.current_db_tenths = static_cast<int>(std::lround(vm.current_db * 10.0f));
    digest.peak_db_half = static_cast<int>(std::lround(vm.peak_db * 2.0f));
    digest.noise_floor_int = static_cast<int>(std::lround(vm.noise_floor_db));
    digest.voice_pct =
        static_cast<int>(std::lround(std::clamp(vm.voice_confidence, 0.0f, 1.0f) * 100.0f));
    digest.transmitting = vm.transmitting;
    digest.muted = vm.muted;
    digest.cough_muted = vm.cough_muted;
    digest.chat_paused = vm.chat_paused;
    digest.calibrating = vm.calibrating;
    digest.cal_progress_milli =
        vm.calibrating ? static_cast<int>(std::lround(clamp01(vm.calibration_progress) * 1000.0f))
                       : 0;
    digest.click_rejected = vm.click_rejected;
    digest.device_connected = vm.device_connected;
    digest.focused_fullscreen = vm.focused_fullscreen;
    digest.bind_countdown_sec = vm.bind_countdown_sec;
    digest.add_game_countdown_sec = vm.add_game_countdown_sec;
    digest.tooltip_alpha_milli = static_cast<int>(std::lround(tip_opacity * 1000.0f));
    digest.hovered_control = hovered_control;
    digest.active_drag_control = active_drag_control;
    digest.hovered_tooltip = hovered_tooltip;
    digest.capturing_ptt = vm.capturing_ptt_key;
    digest.capturing_mute = vm.capturing_mute_key;
    digest.status_toast = vm.status_toast;
    digest.device_name = vm.active_device_name;
    digest.focused_exe = vm.focused_exe_name;
    digest.config = vm.config;
    digest.dpi_milli = static_cast<int>(std::lround(dpi_scale * 1000.0f));

    if (!force_full && !surface_recreated && last_frame_digest == digest) {
      return;
    }

    if (telemetry != nullptr) {
      telemetry->copy_waveform(vm.waveform_db, vm.waveform_write_idx);
    }

    const bool scope_only_dirty = !force_full && !surface_recreated && last_frame_digest.valid &&
                                  last_frame_digest.static_equals(digest) &&
                                  digest.tooltip_alpha_milli == 0 && !digest.calibrating;

    last_frame_digest = std::move(digest);

    renderer.render_studio(surface, vm, dpi_scale, &hit_regions, &tooltip_regions);
    if (scope_only_dirty) {
      RECT dirty_rc{
          0,
          std::max(0, static_cast<int>(std::floor(84.0f * dpi_scale))),
          surface.width,
          std::min(surface.height, static_cast<int>(std::ceil(226.0f * dpi_scale))),
      };
      InvalidateRect(hwnd, &dirty_rc, FALSE);
    } else {
      InvalidateRect(hwnd, nullptr, FALSE);
    }
  }

  void apply_slider_drag(ControlId id, float mx) {
    RectF r{};
    if (!find_region(id, r)) return;

    float tx;
    float tw;
    switch (id) {
      case ControlId::OpenThresholdSlider:
      case ControlId::CloseThresholdSlider:
        tx = r.x + 52.0f * dpi_scale;
        tw = 338.0f * dpi_scale;
        break;
      case ControlId::HoldMsSlider:
      case ControlId::ClickFilterSlider:
        tx = r.x + 12.0f * dpi_scale;
        tw = r.w - 24.0f * dpi_scale;
        break;
      case ControlId::CueVolumeSlider:
        tx = r.x + 68.0f * dpi_scale;
        tw = r.w - 122.0f * dpi_scale;
        break;
      default:
        return;
    }

    if (tw <= 1.0f) return;
    const float norm = clamp01((mx - tx) / tw);
    AppConfig cfg = snapshot_config();
    const AppConfig before = cfg;

    switch (id) {
      case ControlId::OpenThresholdSlider: {
        const float raw_db = -60.0f + norm * 60.0f;
        const float snapped = std::round(raw_db * 2.0f) * 0.5f;
        cfg.open_threshold_db = std::clamp(snapped, -58.0f, -4.0f);
        if (cfg.close_threshold_db > cfg.open_threshold_db - 2.0f) {
          cfg.close_threshold_db = std::max(-60.0f, cfg.open_threshold_db - 2.0f);
        }
        break;
      }
      case ControlId::CloseThresholdSlider: {
        const float raw_db = -60.0f + norm * 60.0f;
        const float snapped = std::round(raw_db * 2.0f) * 0.5f;
        cfg.close_threshold_db = std::clamp(snapped, -60.0f, cfg.open_threshold_db - 2.0f);
        break;
      }
      case ControlId::HoldMsSlider: {
        const float raw_ms = 50.0f + norm * (1500.0f - 50.0f);
        cfg.hold_ms = std::clamp(static_cast<int>(std::lround(raw_ms / 10.0f)) * 10, 50, 1500);
        break;
      }
      case ControlId::ClickFilterSlider: {
        cfg.attack_confirm_ms = std::clamp(static_cast<int>(std::lround(norm * 60.0f)), 0, 60);
        break;
      }
      case ControlId::CueVolumeSlider: {
        cfg.cue_volume_pct = std::clamp(static_cast<int>(std::lround(norm * 100.0f)), 0, 100);
        break;
      }
      default:
        return;
    }

    if (!(cfg == before)) {
      commit_config(cfg);
      render_frame();
    }
  }

  void apply_slider_wheel(ControlId id, int notches) {
    if (notches == 0) return;
    AppConfig cfg = snapshot_config();
    const AppConfig before = cfg;

    switch (id) {
      case ControlId::OpenThresholdSlider: {
        const float next =
            std::round((cfg.open_threshold_db + static_cast<float>(notches) * 0.5f) * 2.0f) * 0.5f;
        cfg.open_threshold_db = std::clamp(next, -58.0f, -4.0f);
        if (cfg.close_threshold_db > cfg.open_threshold_db - 2.0f) {
          cfg.close_threshold_db = std::max(-60.0f, cfg.open_threshold_db - 2.0f);
        }
        break;
      }
      case ControlId::CloseThresholdSlider: {
        const float next =
            std::round((cfg.close_threshold_db + static_cast<float>(notches) * 0.5f) * 2.0f) * 0.5f;
        const float max_close = std::max(-60.0f, cfg.open_threshold_db - 2.0f);
        cfg.close_threshold_db = std::clamp(next, -60.0f, max_close);
        break;
      }
      case ControlId::HoldMsSlider:
        cfg.hold_ms = std::clamp(cfg.hold_ms + notches * 10, 50, 1500);
        break;
      case ControlId::ClickFilterSlider:
        cfg.attack_confirm_ms = std::clamp(cfg.attack_confirm_ms + notches, 0, 60);
        break;
      case ControlId::CueVolumeSlider:
        cfg.cue_volume_pct = std::clamp(cfg.cue_volume_pct + notches * 5, 0, 100);
        break;
      default:
        return;
    }

    if (!(cfg == before)) {
      commit_config(cfg);
      render_frame();
    }
  }

  void handle_right_click(float mx, float my) {
    const ControlId hit = UiRenderer::hit_test(hit_regions, mx, my);
    const TooltipTarget tip_hit = UiRenderer::hit_test_tooltip(tooltip_regions, mx, my);
    const AppConfig defaults{};
    AppConfig cfg = snapshot_config();

    switch (hit) {
      case ControlId::OpenThresholdSlider: {
        cfg.open_threshold_db = defaults.open_threshold_db;
        if (cfg.close_threshold_db > cfg.open_threshold_db - 2.0f) {
          cfg.close_threshold_db = std::max(-60.0f, cfg.open_threshold_db - 2.0f);
        }
        commit_config(cfg);
        set_toast_internal(L"Reset Open Threshold to -36.0 dB");
        render_frame();
        return;
      }
      case ControlId::CloseThresholdSlider: {
        const float max_close = std::max(-60.0f, cfg.open_threshold_db - 2.0f);
        cfg.close_threshold_db = std::clamp(defaults.close_threshold_db, -60.0f, max_close);
        commit_config(cfg);
        wchar_t buf[64]{};
        std::swprintf(buf, 64, L"Reset Close Threshold to %.1f dB", cfg.close_threshold_db);
        set_toast_internal(buf);
        render_frame();
        return;
      }
      case ControlId::HoldMsSlider:
        cfg.hold_ms = defaults.hold_ms;
        commit_config(cfg);
        set_toast_internal(L"Reset Hold Tail to 280 ms");
        render_frame();
        return;
      case ControlId::ClickFilterSlider:
        cfg.attack_confirm_ms = defaults.attack_confirm_ms;
        commit_config(cfg);
        set_toast_internal(L"Reset Click Filter to 15 ms");
        render_frame();
        return;
      case ControlId::CueVolumeSlider:
        cfg.cue_volume_pct = defaults.cue_volume_pct;
        commit_config(cfg);
        set_toast_internal(L"Reset Cue Volume to 75%");
        render_frame();
        return;
      default:
        break;
    }

    if (hit == ControlId::AddFocusedGameBtn || tip_hit == TooltipTarget::ActiveTargetsBox) {
      if (cfg.target_games.size() > defaults.target_games.size()) {
        const std::wstring removed = cfg.target_games.back();
        cfg.target_games.pop_back();
        commit_config(cfg);
        set_toast_internal(L"Removed " + removed + L" from Target Games");
        render_frame();
      } else if (cfg.target_games != defaults.target_games) {
        cfg.target_games = defaults.target_games;
        commit_config(cfg);
        set_toast_internal(L"Reset Target Games list to defaults");
        render_frame();
      }
    }
  }

  void handle_control_click(ControlId id) {
    switch (id) {
      case ControlId::MuteToggleBtn:
        if (callbacks.on_toggle_mute) callbacks.on_toggle_mute();
        break;
      case ControlId::AutoCalibrateBtn:
        if (callbacks.on_start_calibrate) callbacks.on_start_calibrate();
        break;
      case ControlId::VadModeToggle: {
        AppConfig cfg = snapshot_config();
        cfg.vad_mode =
            (cfg.vad_mode == VadMode::SmartVoice) ? VadMode::RawDbGate : VadMode::SmartVoice;
        commit_config(cfg);
        break;
      }
      case ControlId::DeviceCycleBtn:
        if (callbacks.on_cycle_device) callbacks.on_cycle_device();
        break;
      case ControlId::ChannelCycleBtn: {
        AppConfig cfg = snapshot_config();
        switch (cfg.channel_mode) {
          case ChannelMode::AutoMax:
            cfg.channel_mode = ChannelMode::LeftCh1;
            break;
          case ChannelMode::LeftCh1:
            cfg.channel_mode = ChannelMode::RightCh2;
            break;
          case ChannelMode::RightCh2:
            cfg.channel_mode = ChannelMode::AutoMax;
            break;
        }
        commit_config(cfg);
        break;
      }
      case ControlId::PttKeyBindBtn:
        if (callbacks.on_bind_ptt_key) callbacks.on_bind_ptt_key();
        break;
      case ControlId::PttF13Btn: {
        AppConfig cfg = snapshot_config();
        cfg.ptt_vk = VK_F13;
        commit_config(cfg);
        set_toast_internal(L"PTT key set to F13");
        break;
      }
      case ControlId::BindInGameBtn:
        if (callbacks.on_bind_in_game) callbacks.on_bind_in_game();
        break;
      case ControlId::MuteKeyBindBtn:
        if (callbacks.on_bind_mute_key) callbacks.on_bind_mute_key();
        break;
      case ControlId::SameAsPttBtn: {
        AppConfig cfg = snapshot_config();
        cfg.mute_vk = cfg.ptt_vk;
        commit_config(cfg);
        set_toast_internal(L"Mute key synced to PTT key");
        break;
      }
      case ControlId::SwallowKeyToggle: {
        AppConfig cfg = snapshot_config();
        cfg.swallow_mute_key = !cfg.swallow_mute_key;
        commit_config(cfg);
        break;
      }
      case ControlId::ChatGuardToggle: {
        AppConfig cfg = snapshot_config();
        cfg.chat_guard_enter = !cfg.chat_guard_enter;
        commit_config(cfg);
        break;
      }
      case ControlId::FocusScopeToggle: {
        AppConfig cfg = snapshot_config();
        switch (cfg.focus_scope) {
          case FocusScope::Fullscreen:
            cfg.focus_scope = FocusScope::TargetGamesOnly;
            break;
          case FocusScope::TargetGamesOnly:
            cfg.focus_scope = FocusScope::Global;
            break;
          case FocusScope::Global:
            cfg.focus_scope = FocusScope::Fullscreen;
            break;
        }
        commit_config(cfg);
        break;
      }
      case ControlId::AddFocusedGameBtn:
        if (callbacks.on_add_focused_game) callbacks.on_add_focused_game();
        break;
      case ControlId::TestSoundBtn:
        if (callbacks.on_test_sound) callbacks.on_test_sound();
        break;
      case ControlId::PttClickCueToggle: {
        AppConfig cfg = snapshot_config();
        cfg.ptt_click_cue = !cfg.ptt_click_cue;
        commit_config(cfg);
        break;
      }
      case ControlId::HudModeCycleBtn: {
        AppConfig cfg = snapshot_config();
        switch (cfg.hud_mode) {
          case HudMode::MutedOnly:
            cfg.hud_mode = HudMode::Always;
            break;
          case HudMode::Always:
            cfg.hud_mode = HudMode::Off;
            break;
          case HudMode::Off:
            cfg.hud_mode = HudMode::MutedOnly;
            break;
        }
        commit_config(cfg);
        break;
      }
      case ControlId::HudCornerCycleBtn: {
        AppConfig cfg = snapshot_config();
        switch (cfg.hud_corner) {
          case HudCorner::TopRight:
            cfg.hud_corner = HudCorner::BottomRight;
            break;
          case HudCorner::BottomRight:
            cfg.hud_corner = HudCorner::BottomLeft;
            break;
          case HudCorner::BottomLeft:
            cfg.hud_corner = HudCorner::TopLeft;
            break;
          case HudCorner::TopLeft:
            cfg.hud_corner = HudCorner::TopRight;
            break;
        }
        commit_config(cfg);
        break;
      }
      case ControlId::CloseToTrayToggle: {
        AppConfig cfg = snapshot_config();
        cfg.close_to_tray = !cfg.close_to_tray;
        commit_config(cfg);
        set_toast_internal(cfg.close_to_tray ? L"Close [X] now hides to system tray"
                                             : L"Close [X] now quits OpenMic");
        break;
      }
      case ControlId::StartupToggle: {
        AppConfig cfg = snapshot_config();
        cfg.launch_at_startup = !cfg.launch_at_startup;
        commit_config(cfg);
        break;
      }
      default:
        break;
    }
    render_frame();
  }

  void show_tray_context_menu() {
    if (hwnd == nullptr) return;
    HMENU menu = CreatePopupMenu();
    if (menu == nullptr) return;

    const AppConfig cfg = snapshot_config();
    const bool muted = (telemetry != nullptr) && telemetry->muted.load(std::memory_order_relaxed);

    AppendMenuW(menu, MF_STRING, kCmdOpenStudio, L"Open Studio");
    SetMenuDefaultItem(menu, kCmdOpenStudio, FALSE);
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kCmdToggleMute, muted ? L"Unmute" : L"Mute");
    AppendMenuW(menu, MF_STRING | (cfg.vad_mode == VadMode::SmartVoice ? MF_CHECKED : MF_UNCHECKED),
                kCmdToggleVad, L"Smart Voice VAD");
    const wchar_t* scope_label = L"Scope: Fullscreen Games";
    if (cfg.focus_scope == FocusScope::TargetGamesOnly) {
      scope_label = L"Scope: Target Games List";
    } else if (cfg.focus_scope == FocusScope::Global) {
      scope_label = L"Scope: Global";
    }
    AppendMenuW(menu,
                MF_STRING | (cfg.focus_scope != FocusScope::Global ? MF_CHECKED : MF_UNCHECKED),
                kCmdToggleScope, scope_label);

    const wchar_t* hud_label = L"HUD: Muted Only";
    if (cfg.hud_mode == HudMode::Always) {
      hud_label = L"HUD: Always";
    } else if (cfg.hud_mode == HudMode::Off) {
      hud_label = L"HUD: Off";
    }
    AppendMenuW(menu, MF_STRING | (cfg.hud_mode != HudMode::Off ? MF_CHECKED : MF_UNCHECKED),
                kCmdCycleHud, hud_label);
    AppendMenuW(menu, MF_STRING | (cfg.close_to_tray ? MF_CHECKED : MF_UNCHECKED),
                kCmdToggleCloseToTray, L"Close [X] to Tray");
    AppendMenuW(menu, MF_STRING | (cfg.launch_at_startup ? MF_CHECKED : MF_UNCHECKED),
                kCmdToggleStartup, L"Start with Windows");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kCmdQuit, L"Quit OpenMic");

    POINT pt{};
    GetCursorPos(&pt);
    SetForegroundWindow(hwnd);
    TrackPopupMenuEx(menu, TPM_RIGHTBUTTON | TPM_LEFTALIGN | TPM_BOTTOMALIGN, pt.x, pt.y, hwnd,
                     nullptr);
    PostMessageW(hwnd, WM_NULL, 0, 0);
    DestroyMenu(menu);
  }

  void show_studio_impl() {
    if (hwnd == nullptr) return;
    dpi_scale = query_dpi_scale(hwnd);
    const int phys_w =
        std::max(1, static_cast<int>(std::lround(UiRenderer::kLogicalWidth * dpi_scale)));
    const int phys_h =
        std::max(1, static_cast<int>(std::lround(UiRenderer::kLogicalHeight * dpi_scale)));
    surface.create(phys_w, phys_h);
    visible = true;
    minimized = false;
    notify_studio_active_if_changed();
    render_frame();
    SetTimer(hwnd, kTimerUiRefresh, kRefreshIntervalMs, nullptr);
    ShowWindow(hwnd, IsIconic(hwnd) ? SW_RESTORE : SW_SHOW);
    SetForegroundWindow(hwnd);
  }

  void hide_to_tray_impl() {
    if (hwnd == nullptr) return;
    KillTimer(hwnd, kTimerUiRefresh);
    ShowWindow(hwnd, SW_HIDE);
    visible = false;
    minimized = false;
    notify_studio_active_if_changed();
    hovered_control = ControlId::None;
    active_drag_control = ControlId::None;
    hovered_tooltip = TooltipTarget::None;
    tooltip_hover_since_ms = 0;
    tooltip_last_shown_ms = 0;
    mouse_tracked = false;
    if (GetCapture() == hwnd) {
      ReleaseCapture();
    }
    surface.destroy();
    hit_regions.clear();
    tooltip_regions.clear();
    last_frame_digest = {};
    renderer.release_caches();
    trim_working_set();
  }

  LRESULT handle_message(UINT msg, WPARAM wparam, LPARAM lparam) {
    if (msg_taskbar_created != 0 && msg == msg_taskbar_created) {
      add_or_update_tray(tray_state, true);
      return 0;
    }

    switch (msg) {
      case WM_ERASEBKGND:
        return 1;

      case WM_TIMER:
        if (wparam == kTimerUiRefresh) {
          render_frame(/*force_full=*/false);
          return 0;
        }
        break;

      case WM_PAINT: {
        PAINTSTRUCT ps{};
        HDC hdc = BeginPaint(hwnd, &ps);
        if (visible && !minimized && surface.valid()) {
          const int x = std::max(0, static_cast<int>(ps.rcPaint.left));
          const int y = std::max(0, static_cast<int>(ps.rcPaint.top));
          const int w = std::min(surface.width, static_cast<int>(ps.rcPaint.right)) - x;
          const int h = std::min(surface.height, static_cast<int>(ps.rcPaint.bottom)) - y;
          if (w > 0 && h > 0) {
            BitBlt(hdc, x, y, w, h, surface.dc, x, y, SRCCOPY);
          }
        } else {
          RECT rc{};
          GetClientRect(hwnd, &rc);
          HBRUSH br = CreateSolidBrush(RGB(0x1A, 0x1A, 0x19));
          FillRect(hdc, &rc, br);
          DeleteObject(br);
        }
        EndPaint(hwnd, &ps);
        return 0;
      }

      case WM_MOUSEMOVE: {
        if (!visible || minimized) return 0;
        if (!mouse_tracked) {
          TRACKMOUSEEVENT tme{};
          tme.cbSize = sizeof(tme);
          tme.dwFlags = TME_LEAVE;
          tme.hwndTrack = hwnd;
          TrackMouseEvent(&tme);
          mouse_tracked = true;
        }
        const float mx = static_cast<float>(GET_X_LPARAM(lparam));
        const float my = static_cast<float>(GET_Y_LPARAM(lparam));
        if (active_drag_control != ControlId::None) {
          apply_slider_drag(active_drag_control, mx);
          return 0;
        }
        const ControlId hit = UiRenderer::hit_test(hit_regions, mx, my);
        const TooltipTarget tip_hit = UiRenderer::hit_test_tooltip(tooltip_regions, mx, my);
        const bool control_changed = (hit != hovered_control);
        const bool tooltip_changed = (tip_hit != hovered_tooltip);
        if (control_changed) {
          hovered_control = hit;
        }
        if (tooltip_changed) {
          const uint64_t now_ms = GetTickCount64();
          const bool warm = (tooltip_last_shown_ms != 0 &&
                             (now_ms - tooltip_last_shown_ms) <= kTooltipWarmWindowMs);
          hovered_tooltip = tip_hit;
          if (tip_hit != TooltipTarget::None) {
            tooltip_hover_since_ms = warm ? (now_ms - kTooltipDelayMs) : now_ms;
          }
        }
        if (control_changed || tooltip_changed) {
          render_frame();
        }
        return 0;
      }

      case WM_MOUSELEAVE:
        mouse_tracked = false;
        if (hovered_control != ControlId::None || hovered_tooltip != TooltipTarget::None) {
          hovered_control = ControlId::None;
          hovered_tooltip = TooltipTarget::None;
          render_frame();
        }
        return 0;

      case WM_SETCURSOR:
        if (LOWORD(lparam) == HTCLIENT) {
          if (active_drag_control != ControlId::None || is_slider_control(hovered_control)) {
            SetCursor(LoadCursorW(nullptr, IDC_SIZEWE));
            return TRUE;
          }
          if (hovered_control != ControlId::None) {
            SetCursor(LoadCursorW(nullptr, IDC_HAND));
            return TRUE;
          }
          SetCursor(LoadCursorW(nullptr, IDC_ARROW));
          return TRUE;
        }
        break;

      case WM_LBUTTONDOWN: {
        if (!visible || minimized) return 0;
        const float mx = static_cast<float>(GET_X_LPARAM(lparam));
        const float my = static_cast<float>(GET_Y_LPARAM(lparam));
        const ControlId hit = UiRenderer::hit_test(hit_regions, mx, my);
        if (hit == ControlId::None) return 0;
        if (is_slider_control(hit)) {
          active_drag_control = hit;
          hovered_control = hit;
          SetCapture(hwnd);
          apply_slider_drag(hit, mx);
        } else {
          handle_control_click(hit);
        }
        return 0;
      }

      case WM_LBUTTONUP:
        if (active_drag_control != ControlId::None) {
          active_drag_control = ControlId::None;
          if (GetCapture() == hwnd) {
            ReleaseCapture();
          }
          render_frame();
          return 0;
        }
        break;

      case WM_RBUTTONDOWN: {
        if (!visible || minimized || active_drag_control != ControlId::None) return 0;
        const float mx = static_cast<float>(GET_X_LPARAM(lparam));
        const float my = static_cast<float>(GET_Y_LPARAM(lparam));
        handle_right_click(mx, my);
        return 0;
      }

      case WM_MOUSEWHEEL: {
        if (!visible || minimized || active_drag_control != ControlId::None) return 0;
        POINT pt{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
        ScreenToClient(hwnd, &pt);
        const ControlId hit =
            UiRenderer::hit_test(hit_regions, static_cast<float>(pt.x), static_cast<float>(pt.y));
        const int notches = GET_WHEEL_DELTA_WPARAM(wparam) / WHEEL_DELTA;
        if (notches != 0 && is_slider_control(hit)) {
          apply_slider_wheel(hit, notches);
        }
        return 0;
      }

      case WM_CAPTURECHANGED:
        if (active_drag_control != ControlId::None) {
          active_drag_control = ControlId::None;
          render_frame();
        }
        return 0;

      case WM_DPICHANGED: {
        const UINT new_dpi = HIWORD(wparam);
        if (new_dpi > 0) {
          dpi_scale = std::clamp(static_cast<float>(new_dpi) / 96.0f, 0.75f, 4.0f);
        }
        const auto* suggested = reinterpret_cast<const RECT*>(lparam);
        if (suggested != nullptr) {
          RECT client{
              0,
              0,
              static_cast<LONG>(std::lround(UiRenderer::kLogicalWidth * dpi_scale)),
              static_cast<LONG>(std::lround(UiRenderer::kLogicalHeight * dpi_scale)),
          };
          const DWORD style = static_cast<DWORD>(GetWindowLongPtrW(hwnd, GWL_STYLE));
          const DWORD ex_style = static_cast<DWORD>(GetWindowLongPtrW(hwnd, GWL_EXSTYLE));
          AdjustWindowRectExForDpi(&client, style, FALSE, ex_style, new_dpi > 0 ? new_dpi : 96u);
          SetWindowPos(hwnd, nullptr, suggested->left, suggested->top, client.right - client.left,
                       client.bottom - client.top, SWP_NOZORDER | SWP_NOACTIVATE);
        }
        if (visible && !minimized) {
          render_frame();
        }
        return 0;
      }

      case WM_SIZE:
        if (wparam == SIZE_MINIMIZED) {
          minimized = true;
          KillTimer(hwnd, kTimerUiRefresh);
          hovered_control = ControlId::None;
          active_drag_control = ControlId::None;
          hovered_tooltip = TooltipTarget::None;
          tooltip_hover_since_ms = 0;
          tooltip_last_shown_ms = 0;
          mouse_tracked = false;
          if (GetCapture() == hwnd) {
            ReleaseCapture();
          }
          surface.destroy();
          hit_regions.clear();
          tooltip_regions.clear();
          last_frame_digest = {};
          renderer.release_caches();
          notify_studio_active_if_changed();
          trim_working_set();
          return 0;
        }
        if ((wparam == SIZE_RESTORED || wparam == SIZE_MAXIMIZED) && visible && minimized) {
          minimized = false;
          notify_studio_active_if_changed();
          dpi_scale = query_dpi_scale(hwnd);
          const int phys_w =
              std::max(1, static_cast<int>(std::lround(UiRenderer::kLogicalWidth * dpi_scale)));
          const int phys_h =
              std::max(1, static_cast<int>(std::lround(UiRenderer::kLogicalHeight * dpi_scale)));
          surface.create(phys_w, phys_h);
          render_frame();
          SetTimer(hwnd, kTimerUiRefresh, kRefreshIntervalMs, nullptr);
          return 0;
        }
        break;

      case WM_CLOSE:
        if (snapshot_config().close_to_tray) {
          hide_to_tray_impl();
        } else if (callbacks.on_quit) {
          callbacks.on_quit();
        } else {
          PostQuitMessage(0);
        }
        return 0;

      case kMsgRefreshUi:
        if (visible && !minimized) {
          render_frame();
        }
        return 0;

      case kMsgUpdateTray: {
        const auto next = static_cast<TrayVisualState>(wparam);
        add_or_update_tray(next, false);
        return 0;
      }

      case kMsgTrayIcon: {
        const UINT event = LOWORD(lparam);
        if (event == WM_LBUTTONUP || event == WM_LBUTTONDBLCLK) {
          show_studio_impl();
        } else if (event == WM_MBUTTONUP) {
          if (callbacks.on_toggle_mute) callbacks.on_toggle_mute();
        } else if (event == WM_RBUTTONUP || event == WM_CONTEXTMENU) {
          show_tray_context_menu();
        }
        return 0;
      }

      case WM_COMMAND: {
        switch (LOWORD(wparam)) {
          case kCmdOpenStudio:
            show_studio_impl();
            return 0;
          case kCmdToggleMute:
            if (callbacks.on_toggle_mute) callbacks.on_toggle_mute();
            return 0;
          case kCmdToggleVad:
            handle_control_click(ControlId::VadModeToggle);
            return 0;
          case kCmdToggleScope:
            handle_control_click(ControlId::FocusScopeToggle);
            return 0;
          case kCmdCycleHud:
            handle_control_click(ControlId::HudModeCycleBtn);
            return 0;
          case kCmdToggleCloseToTray:
            handle_control_click(ControlId::CloseToTrayToggle);
            return 0;
          case kCmdToggleStartup:
            handle_control_click(ControlId::StartupToggle);
            return 0;
          case kCmdQuit:
            if (callbacks.on_quit) {
              callbacks.on_quit();
            } else {
              PostQuitMessage(0);
            }
            return 0;
          default:
            break;
        }
        break;
      }

      default:
        break;
    }
    return DefWindowProcW(hwnd, msg, wparam, lparam);
  }

  static LRESULT CALLBACK static_wnd_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) {
    Impl* self = nullptr;
    if (msg == WM_NCCREATE) {
      auto* cs = reinterpret_cast<CREATESTRUCTW*>(lparam);
      self = static_cast<Impl*>(cs->lpCreateParams);
      SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
      if (self != nullptr) {
        self->hwnd = hwnd;
      }
    } else {
      self = reinterpret_cast<Impl*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    if (self != nullptr) {
      return self->handle_message(msg, wparam, lparam);
    }
    return DefWindowProcW(hwnd, msg, wparam, lparam);
  }
};

AppWindow::AppWindow() : impl_(std::make_unique<Impl>()) {}

AppWindow::~AppWindow() { destroy(); }

bool AppWindow::create(HINSTANCE hinst, const AppConfig& initial_cfg, SharedTelemetry& telemetry,
                       AppCallbacks callbacks, bool start_minimized) {
  if (!impl_) return false;
  destroy();

  impl_->hinst = (hinst != nullptr) ? hinst : GetModuleHandleW(nullptr);
  impl_->telemetry = &telemetry;
  impl_->callbacks = std::move(callbacks);
  impl_->config = initial_cfg;
  impl_->msg_taskbar_created = RegisterWindowMessageW(L"TaskbarCreated");

  impl_->icon_listening = create_procedural_tray_icon(TrayVisualState::Listening);
  impl_->icon_tx = create_procedural_tray_icon(TrayVisualState::Transmitting);
  impl_->icon_muted = create_procedural_tray_icon(TrayVisualState::Muted);
  impl_->icon_standby = create_procedural_tray_icon(TrayVisualState::Standby);

  HICON app_icon_big = static_cast<HICON>(LoadImageW(impl_->hinst, MAKEINTRESOURCEW(101),
                                                     IMAGE_ICON, 0, 0, LR_DEFAULTSIZE | LR_SHARED));
  if (app_icon_big == nullptr) {
    app_icon_big = impl_->icon_listening;
  }
  HICON app_icon_small = static_cast<HICON>(LoadImageW(impl_->hinst, MAKEINTRESOURCEW(101),
                                                       IMAGE_ICON, GetSystemMetrics(SM_CXSMICON),
                                                       GetSystemMetrics(SM_CYSMICON), LR_SHARED));
  if (app_icon_small == nullptr) {
    app_icon_small = impl_->icon_listening;
  }

  WNDCLASSEXW wc{};
  wc.cbSize = sizeof(WNDCLASSEXW);
  if (!GetClassInfoExW(impl_->hinst, kStudioClassName, &wc)) {
    wc = {};
    wc.cbSize = sizeof(WNDCLASSEXW);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = Impl::static_wnd_proc;
    wc.hInstance = impl_->hinst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hIcon = app_icon_big;
    wc.hIconSm = app_icon_small;
    wc.lpszClassName = kStudioClassName;
    if (RegisterClassExW(&wc) == 0 && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
      impl_->free_icons();
      return false;
    }
  }

  const float init_dpi_scale = query_dpi_scale(nullptr);
  const UINT init_dpi = static_cast<UINT>(std::lround(init_dpi_scale * 96.0f));
  constexpr DWORD kStyle = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
  constexpr DWORD kExStyle = WS_EX_APPWINDOW;

  RECT rc{
      0,
      0,
      static_cast<LONG>(std::lround(UiRenderer::kLogicalWidth * init_dpi_scale)),
      static_cast<LONG>(std::lround(UiRenderer::kLogicalHeight * init_dpi_scale)),
  };
  AdjustWindowRectExForDpi(&rc, kStyle, FALSE, kExStyle, init_dpi);
  const int win_w = rc.right - rc.left;
  const int win_h = rc.bottom - rc.top;

  RECT work{};
  if (!SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0)) {
    work = {0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN)};
  }
  const int pos_x = work.left + ((work.right - work.left) - win_w) / 2;
  const int pos_y = work.top + ((work.bottom - work.top) - win_h) / 2;

  HWND hwnd = CreateWindowExW(kExStyle, kStudioClassName, L"OpenMic Studio", kStyle, pos_x, pos_y,
                              win_w, win_h, nullptr, nullptr, impl_->hinst, impl_.get());
  if (hwnd == nullptr) {
    impl_->free_icons();
    return false;
  }

  impl_->hwnd = hwnd;
  impl_->ui_thread_id = GetCurrentThreadId();
  impl_->dpi_scale = query_dpi_scale(hwnd);

  // Re-adjust exact client size if monitor DPI differed from system DPI.
  const UINT win_dpi = static_cast<UINT>(std::lround(impl_->dpi_scale * 96.0f));
  if (win_dpi != init_dpi) {
    RECT rc2{
        0,
        0,
        static_cast<LONG>(std::lround(UiRenderer::kLogicalWidth * impl_->dpi_scale)),
        static_cast<LONG>(std::lround(UiRenderer::kLogicalHeight * impl_->dpi_scale)),
    };
    AdjustWindowRectExForDpi(&rc2, kStyle, FALSE, kExStyle, win_dpi);
    SetWindowPos(hwnd, nullptr, 0, 0, rc2.right - rc2.left, rc2.bottom - rc2.top,
                 SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
  }

  apply_dark_titlebar_and_corners(hwnd);
  if (app_icon_big != nullptr) {
    SendMessageW(hwnd, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(app_icon_big));
  }
  if (app_icon_small != nullptr) {
    SendMessageW(hwnd, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(app_icon_small));
  }

  const bool muted = telemetry.muted.load(std::memory_order_relaxed);
  const bool tx = telemetry.transmitting.load(std::memory_order_relaxed);
  const bool standby = telemetry.mic_standby.load(std::memory_order_relaxed);
  const TrayVisualState init_state =
      muted     ? (standby ? TrayVisualState::MutedStandby : TrayVisualState::Muted)
      : tx      ? TrayVisualState::Transmitting
      : standby ? TrayVisualState::Standby
                : TrayVisualState::Listening;
  impl_->add_or_update_tray(init_state, true);

  if (start_minimized) {
    impl_->hide_to_tray_impl();
  } else {
    impl_->show_studio_impl();
  }
  return true;
}

void AppWindow::show_studio() {
  if (impl_) impl_->show_studio_impl();
}

void AppWindow::hide_studio_to_tray() {
  if (impl_) impl_->hide_to_tray_impl();
}

void AppWindow::update_tray_state(bool muted, bool transmitting, bool standby) {
  if (!impl_ || impl_->hwnd == nullptr) return;
  const TrayVisualState next =
      muted          ? (standby ? TrayVisualState::MutedStandby : TrayVisualState::Muted)
      : transmitting ? TrayVisualState::Transmitting
      : standby      ? TrayVisualState::Standby
                     : TrayVisualState::Listening;
  if (GetCurrentThreadId() == impl_->ui_thread_id) {
    impl_->add_or_update_tray(next, false);
  } else {
    PostMessageW(impl_->hwnd, kMsgUpdateTray, static_cast<WPARAM>(next), 0);
  }
}

void AppWindow::sync_config(const AppConfig& cfg) {
  if (!impl_) return;
  AcquireSRWLockExclusive(&impl_->state_lock);
  impl_->config = cfg;
  ReleaseSRWLockExclusive(&impl_->state_lock);
  if (impl_->hwnd != nullptr) {
    if (GetCurrentThreadId() == impl_->ui_thread_id) {
      if (impl_->visible && !impl_->minimized) impl_->render_frame();
    } else {
      PostMessageW(impl_->hwnd, kMsgRefreshUi, 0, 0);
    }
  }
}

void AppWindow::set_status_toast(const std::wstring& msg) {
  if (!impl_) return;
  impl_->set_toast_internal(msg);
  if (impl_->hwnd != nullptr) {
    if (GetCurrentThreadId() == impl_->ui_thread_id) {
      if (impl_->visible && !impl_->minimized) impl_->render_frame();
    } else {
      PostMessageW(impl_->hwnd, kMsgRefreshUi, 0, 0);
    }
  }
}

void AppWindow::notify_key_capture_state(bool ptt, bool mute) {
  if (!impl_) return;
  AcquireSRWLockExclusive(&impl_->state_lock);
  impl_->capturing_ptt_key = ptt;
  impl_->capturing_mute_key = mute;
  ReleaseSRWLockExclusive(&impl_->state_lock);
  if (impl_->hwnd != nullptr) {
    if (GetCurrentThreadId() == impl_->ui_thread_id) {
      if (impl_->visible && !impl_->minimized) impl_->render_frame();
    } else {
      PostMessageW(impl_->hwnd, kMsgRefreshUi, 0, 0);
    }
  }
}

HWND AppWindow::hwnd() const { return impl_ ? impl_->hwnd : nullptr; }

void AppWindow::destroy() {
  if (!impl_) return;
  impl_->remove_tray();
  if (impl_->hwnd != nullptr) {
    KillTimer(impl_->hwnd, kTimerUiRefresh);
    DestroyWindow(impl_->hwnd);
    impl_->hwnd = nullptr;
  }
  impl_->surface.destroy();
  impl_->hit_regions.clear();
  impl_->tooltip_regions.clear();
  impl_->renderer.release_caches();
  impl_->free_icons();
  impl_->visible = false;
  impl_->minimized = false;
  impl_->notify_studio_active_if_changed();
  impl_->telemetry = nullptr;
}

}  // namespace openmic
