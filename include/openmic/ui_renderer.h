#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "openmic/config.h"
#include "openmic/types.h"

namespace openmic {

struct DibSurface {
  HBITMAP bitmap = nullptr;
  HDC dc = nullptr;
  HGDIOBJ old_bitmap = nullptr;
  uint32_t* pixels = nullptr;
  int width = 0;
  int height = 0;

  DibSurface() = default;
  ~DibSurface() { destroy(); }

  DibSurface(const DibSurface&) = delete;
  DibSurface& operator=(const DibSurface&) = delete;

  DibSurface(DibSurface&& other) noexcept
      : bitmap(other.bitmap),
        dc(other.dc),
        old_bitmap(other.old_bitmap),
        pixels(other.pixels),
        width(other.width),
        height(other.height) {
    other.bitmap = nullptr;
    other.dc = nullptr;
    other.old_bitmap = nullptr;
    other.pixels = nullptr;
    other.width = 0;
    other.height = 0;
  }

  DibSurface& operator=(DibSurface&& other) noexcept {
    if (this != &other) {
      destroy();
      bitmap = other.bitmap;
      dc = other.dc;
      old_bitmap = other.old_bitmap;
      pixels = other.pixels;
      width = other.width;
      height = other.height;
      other.bitmap = nullptr;
      other.dc = nullptr;
      other.old_bitmap = nullptr;
      other.pixels = nullptr;
      other.width = 0;
      other.height = 0;
    }
    return *this;
  }

  bool create(int w, int h);
  void destroy();
  bool valid() const {
    return bitmap != nullptr && dc != nullptr && pixels != nullptr && width > 0 && height > 0;
  }
};

enum class ControlId : int {
  None = 0,
  MuteToggleBtn,
  AutoCalibrateBtn,
  OpenThresholdSlider,
  CloseThresholdSlider,
  VadModeToggle,
  HoldMsSlider,
  ClickFilterSlider,
  DeviceCycleBtn,
  ChannelCycleBtn,
  PttKeyBindBtn,
  PttF13Btn,
  BindInGameBtn,
  MuteKeyBindBtn,
  SameAsPttBtn,
  SwallowKeyToggle,
  ChatGuardToggle,
  FocusScopeToggle,
  AddFocusedGameBtn,
  CueVolumeSlider,
  TestSoundBtn,
  PttClickCueToggle,
  HudModeCycleBtn,
  HudCornerCycleBtn,
  CloseToTrayToggle,
  StartupToggle,
};

enum class TooltipTarget : int {
  None = 0,
  // Interactive controls (24)
  MuteToggleBtn,
  AutoCalibrateBtn,
  OpenThresholdSlider,
  CloseThresholdSlider,
  VadModeToggle,
  HoldMsSlider,
  ClickFilterSlider,
  DeviceCycleBtn,
  ChannelCycleBtn,
  PttKeyBindBtn,
  PttF13Btn,
  BindInGameBtn,
  MuteKeyBindBtn,
  SameAsPttBtn,
  SwallowKeyToggle,
  ChatGuardToggle,
  FocusScopeToggle,
  AddFocusedGameBtn,
  CueVolumeSlider,
  TestSoundBtn,
  PttClickCueToggle,
  HudModeCycleBtn,
  HudCornerCycleBtn,
  CloseToTrayToggle,
  StartupToggle,
  // Passive telemetry & status elements (9)
  HeaderStatePill,
  HeaderScopeReadout,
  ClickFilteredBadge,
  VoiceConfidenceBadge,
  NoiseFloorBadge,
  CurrentDbReadout,
  OscilloscopePlot,
  LevelMeterStrip,
  ActiveTargetsBox,
};

struct RectF {
  float x = 0.0f;
  float y = 0.0f;
  float w = 0.0f;
  float h = 0.0f;

  bool contains(float px, float py) const {
    return px >= x && px <= (x + w) && py >= y && py <= (y + h);
  }
};

struct UiHitRegion {
  ControlId id = ControlId::None;
  RectF bounds{};
};

struct UiTooltipRegion {
  TooltipTarget target = TooltipTarget::None;
  RectF bounds{};
};

struct TooltipCopy {
  const wchar_t* title = L"";
  const wchar_t* body = L"";
};

struct UiViewModel {
  AppConfig config{};

  float current_db = -96.0f;
  float peak_db = -96.0f;
  float noise_floor_db = -72.0f;
  float voice_confidence = 0.0f;
  bool transmitting = false;
  bool muted = false;
  bool cough_muted = false;
  bool chat_paused = false;
  bool calibrating = false;
  float calibration_progress = 0.0f;
  bool click_rejected = false;
  bool device_connected = false;
  bool focused_fullscreen = false;
  int bind_countdown_sec = 0;
  int add_game_countdown_sec = 0;

  std::wstring active_device_name;
  std::wstring focused_exe_name;

  std::array<float, SharedTelemetry::kWaveformSize> waveform_db{};
  uint32_t waveform_write_idx = 0;

  ControlId hovered_control = ControlId::None;
  ControlId active_drag_control = ControlId::None;
  TooltipTarget hovered_tooltip = TooltipTarget::None;
  float tooltip_opacity = 1.0f;
  bool capturing_ptt_key = false;
  bool capturing_mute_key = false;
  std::wstring status_toast;

  UiViewModel() { waveform_db.fill(-96.0f); }
};

class UiRenderer {
 public:
  static constexpr int kLogicalWidth = 680;
  static constexpr int kLogicalHeight = 760;

  UiRenderer();
  ~UiRenderer();

  UiRenderer(const UiRenderer&) = delete;
  UiRenderer& operator=(const UiRenderer&) = delete;

  void render_studio(DibSurface& surface, const UiViewModel& vm, float dpi_scale,
                     std::vector<UiHitRegion>* out_regions = nullptr,
                     std::vector<UiTooltipRegion>* out_tooltips = nullptr);
  void render_hud_pill(DibSurface& surface, bool muted, bool transmitting, float dpi_scale);
  void release_caches();

  static ControlId hit_test(const std::vector<UiHitRegion>& regions, float x, float y);
  static TooltipTarget hit_test_tooltip(const std::vector<UiTooltipRegion>& regions, float x,
                                        float y);
  static TooltipTarget control_to_tooltip(ControlId id);
  static TooltipCopy tooltip_copy_for(TooltipTarget target);
  static bool save_dib_to_png(const DibSurface& surface, const std::wstring& path);

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace openmic
