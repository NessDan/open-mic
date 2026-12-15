#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <set>
#include <string>
#include <vector>

#include "openmic/ui_renderer.h"
#include "test_macros.h"

namespace {

using namespace openmic;

constexpr std::array<ControlId, 25> kAllInteractiveControls = {
    ControlId::MuteToggleBtn,        ControlId::AutoCalibrateBtn,  ControlId::OpenThresholdSlider,
    ControlId::CloseThresholdSlider, ControlId::VadModeToggle,     ControlId::HoldMsSlider,
    ControlId::ClickFilterSlider,    ControlId::DeviceCycleBtn,    ControlId::ChannelCycleBtn,
    ControlId::PttKeyBindBtn,        ControlId::PttF13Btn,         ControlId::BindInGameBtn,
    ControlId::MuteKeyBindBtn,       ControlId::SameAsPttBtn,      ControlId::SwallowKeyToggle,
    ControlId::ChatGuardToggle,      ControlId::FocusScopeToggle,  ControlId::AddFocusedGameBtn,
    ControlId::CueVolumeSlider,      ControlId::TestSoundBtn,      ControlId::PttClickCueToggle,
    ControlId::HudModeCycleBtn,      ControlId::HudCornerCycleBtn, ControlId::CloseToTrayToggle,
    ControlId::StartupToggle,
};

constexpr std::array<TooltipTarget, 34> kAllTooltipTargets = {
    TooltipTarget::MuteToggleBtn,
    TooltipTarget::AutoCalibrateBtn,
    TooltipTarget::OpenThresholdSlider,
    TooltipTarget::CloseThresholdSlider,
    TooltipTarget::VadModeToggle,
    TooltipTarget::HoldMsSlider,
    TooltipTarget::ClickFilterSlider,
    TooltipTarget::DeviceCycleBtn,
    TooltipTarget::ChannelCycleBtn,
    TooltipTarget::PttKeyBindBtn,
    TooltipTarget::PttF13Btn,
    TooltipTarget::BindInGameBtn,
    TooltipTarget::MuteKeyBindBtn,
    TooltipTarget::SameAsPttBtn,
    TooltipTarget::SwallowKeyToggle,
    TooltipTarget::ChatGuardToggle,
    TooltipTarget::FocusScopeToggle,
    TooltipTarget::AddFocusedGameBtn,
    TooltipTarget::CueVolumeSlider,
    TooltipTarget::TestSoundBtn,
    TooltipTarget::PttClickCueToggle,
    TooltipTarget::HudModeCycleBtn,
    TooltipTarget::HudCornerCycleBtn,
    TooltipTarget::CloseToTrayToggle,
    TooltipTarget::StartupToggle,
    TooltipTarget::HeaderStatePill,
    TooltipTarget::HeaderScopeReadout,
    TooltipTarget::ClickFilteredBadge,
    TooltipTarget::VoiceConfidenceBadge,
    TooltipTarget::NoiseFloorBadge,
    TooltipTarget::CurrentDbReadout,
    TooltipTarget::OscilloscopePlot,
    TooltipTarget::LevelMeterStrip,
    TooltipTarget::ActiveTargetsBox,
};

bool rects_overlap(const RectF& a, const RectF& b) {
  return (a.x < b.x + b.w) && (a.x + a.w > b.x) && (a.y < b.y + b.h) && (a.y + a.h > b.y);
}

std::wstring make_temp_png_path(const wchar_t* tag) {
  wchar_t temp_dir[MAX_PATH]{};
  const DWORD len = GetTempPathW(MAX_PATH, temp_dir);
  if (len == 0 || len >= MAX_PATH) {
    return L"openmic_test_ui_fallback.png";
  }
  wchar_t file_buf[MAX_PATH]{};
  std::swprintf(file_buf, MAX_PATH, L"%lsopenmic_test_ui_%lu_%ls.png", temp_dir,
                static_cast<unsigned long>(GetCurrentProcessId()), tag);
  return file_buf;
}

std::wstring get_preview_dir_from_env() {
  wchar_t buf[1024]{};
  const DWORD n = GetEnvironmentVariableW(L"OPENMIC_UI_PREVIEW_DIR", buf, 1024);
  if (n == 0 || n >= 1024) return {};
  return std::wstring(buf, n);
}

bool verify_png_file_header(const std::wstring& path) {
  FILE* fp = nullptr;
  if (_wfopen_s(&fp, path.c_str(), L"rb") != 0 || fp == nullptr) {
    return false;
  }
  unsigned char sig[8]{};
  const size_t read_bytes = std::fread(sig, 1, sizeof(sig), fp);
  std::fseek(fp, 0, SEEK_END);
  const long file_size = std::ftell(fp);
  std::fclose(fp);

  constexpr unsigned char kPngSig[8] = {0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A};
  return read_bytes == 8 && file_size > 256 && std::memcmp(sig, kPngSig, 8) == 0;
}

UiViewModel make_base_viewmodel() {
  UiViewModel vm;
  vm.config.vad_mode = VadMode::SmartVoice;
  vm.config.open_threshold_db = -36.0f;
  vm.config.close_threshold_db = -42.0f;
  vm.config.hold_ms = 280;
  vm.config.attack_confirm_ms = 15;
  vm.config.channel_mode = ChannelMode::LeftCh1;
  vm.config.ptt_vk = VK_F13;
  vm.config.mute_vk = 'V';
  vm.config.swallow_mute_key = true;
  vm.config.chat_guard_enter = true;
  vm.config.focus_scope = FocusScope::TargetGamesOnly;
  vm.config.cue_volume_pct = 75;
  vm.config.ptt_click_cue = false;
  vm.config.hud_mode = HudMode::MutedOnly;
  vm.config.hud_corner = HudCorner::TopRight;
  vm.config.launch_at_startup = true;
  vm.device_connected = true;
  vm.active_device_name = L"Shure MV7 XLR (Focusrite Scarlett 2i2 USB)";
  vm.focused_exe_name = L"project8.exe";
  vm.noise_floor_db = -56.0f;
  return vm;
}

UiViewModel make_listening_vm() {
  UiViewModel vm = make_base_viewmodel();
  vm.current_db = -51.4f;
  vm.peak_db = -39.0f;
  vm.voice_confidence = 0.12f;
  vm.transmitting = false;
  vm.muted = false;
  vm.click_rejected = true;  // Show amber CLICK FILTERED flash after keycap click.
  vm.waveform_write_idx = 0;

  for (size_t i = 0; i < SharedTelemetry::kWaveformSize; ++i) {
    const float t = static_cast<float>(i);
    float db = -55.0f + 2.2f * std::sin(t * 0.17f) + 1.1f * std::cos(t * 0.43f);
    // Simulate a brief mechanical keyboard transient spike cleanly rejected by click filter.
    if (i == 196 || i == 197) {
      db = -27.5f;
    } else if (i == 198) {
      db = -41.0f;
    }
    vm.waveform_db[i] = db;
  }
  return vm;
}

UiViewModel make_transmitting_vm() {
  UiViewModel vm = make_base_viewmodel();
  vm.current_db = -21.8f;
  vm.peak_db = -14.0f;
  vm.voice_confidence = 0.94f;
  vm.transmitting = true;
  vm.muted = false;
  vm.click_rejected = false;
  vm.status_toast = L"Voice detected — holding F13 in project8.exe";
  vm.waveform_write_idx = 40;

  for (size_t i = 0; i < SharedTelemetry::kWaveformSize; ++i) {
    const size_t ring_i = (vm.waveform_write_idx + i) % SharedTelemetry::kWaveformSize;
    const float u = static_cast<float>(i) / static_cast<float>(SharedTelemetry::kWaveformSize);
    float db = -55.0f + 1.6f * std::sin(u * 40.0f);
    if (u > 0.42f) {
      const float env = std::sin((u - 0.42f) / 0.58f * 3.14159f);
      const float speech = -22.0f + 7.5f * std::sin(u * 68.0f) + 3.5f * std::cos(u * 117.0f);
      db = -54.0f + (speech - (-54.0f)) * std::clamp(env * 1.45f, 0.0f, 1.0f);
    }
    vm.waveform_db[ring_i] = std::clamp(db, -60.0f, -4.0f);
  }
  return vm;
}

UiViewModel make_muted_vm() {
  UiViewModel vm = make_base_viewmodel();
  vm.current_db = -31.2f;
  vm.peak_db = -26.0f;
  vm.voice_confidence = 0.78f;
  vm.transmitting = false;
  vm.muted = true;
  vm.status_toast = L"Microphone muted — press V to resume";
  vm.waveform_write_idx = 12;

  for (size_t i = 0; i < SharedTelemetry::kWaveformSize; ++i) {
    const size_t ring_i = (vm.waveform_write_idx + i) % SharedTelemetry::kWaveformSize;
    const float t = static_cast<float>(i);
    const float burst =
        (i > 110 && i < 190) ? 18.0f * std::sin((t - 110.0f) / 80.0f * 3.14159f) : 0.0f;
    vm.waveform_db[ring_i] =
        std::clamp(-54.0f + burst + 3.2f * std::sin(t * 0.51f), -60.0f, -12.0f);
  }
  return vm;
}

void verify_studio_state(UiRenderer& renderer, const UiViewModel& vm, const wchar_t* tag,
                         const std::wstring& preview_dir) {
  DibSurface surface;
  TEST_ASSERT(surface.create(UiRenderer::kLogicalWidth, UiRenderer::kLogicalHeight));
  TEST_ASSERT(surface.valid());
  TEST_ASSERT(surface.width == 680);
  TEST_ASSERT(surface.height == 760);

  std::vector<UiHitRegion> regions;
  renderer.render_studio(surface, vm, 1.0f, &regions);

  // 1. Every pixel must be opaque (0xFF alpha) and image must have varied non-blank colors.
  const size_t total_px = static_cast<size_t>(surface.width) * static_cast<size_t>(surface.height);
  size_t non_opaque_count = 0;
  std::set<uint32_t> sample_colors;
  for (size_t i = 0; i < total_px; ++i) {
    const uint32_t px = surface.pixels[i];
    if ((px >> 24) != 0xFFu) {
      ++non_opaque_count;
    }
    if ((i % 257u) == 0u) {
      sample_colors.insert(px & 0x00FFFFFFu);
    }
  }
  TEST_ASSERT_MSG(non_opaque_count == 0, "Studio DIB pixels must all have alpha 0xFF");
  TEST_ASSERT_MSG(sample_colors.size() >= 12, "Studio DIB must be non-blank with distinct tones");

  // 2. All 25 interactive ControlIds emitted exactly once, within bounds, zero overlap.
  TEST_ASSERT_MSG(regions.size() == kAllInteractiveControls.size(),
                  "Expected exactly 25 interactive control hit regions");

  std::set<int> seen_ids;
  for (const auto& r : regions) {
    TEST_ASSERT(r.id != ControlId::None);
    TEST_ASSERT(seen_ids.insert(static_cast<int>(r.id)).second);
    TEST_ASSERT(r.bounds.w > 0.0f && r.bounds.h > 0.0f);
    TEST_ASSERT(r.bounds.x >= 0.0f && r.bounds.y >= 0.0f);
    TEST_ASSERT(r.bounds.x + r.bounds.w <= static_cast<float>(UiRenderer::kLogicalWidth));
    TEST_ASSERT(r.bounds.y + r.bounds.h <= static_cast<float>(UiRenderer::kLogicalHeight));
  }
  for (ControlId expected : kAllInteractiveControls) {
    TEST_ASSERT(seen_ids.count(static_cast<int>(expected)) == 1);
  }

  // Zero pairwise overlap among all 24 hit regions.
  for (size_t i = 0; i < regions.size(); ++i) {
    for (size_t j = i + 1; j < regions.size(); ++j) {
      TEST_ASSERT_MSG(!rects_overlap(regions[i].bounds, regions[j].bounds),
                      "Interactive control hit regions must not overlap");
    }
  }

  // 3. hit_test accuracy at center of every control and empty margin.
  for (const auto& r : regions) {
    const float cx = r.bounds.x + r.bounds.w * 0.5f;
    const float cy = r.bounds.y + r.bounds.h * 0.5f;
    TEST_ASSERT(UiRenderer::hit_test(regions, cx, cy) == r.id);
  }
  TEST_ASSERT(UiRenderer::hit_test(regions, 2.0f, 2.0f) == ControlId::None);
  TEST_ASSERT(UiRenderer::hit_test(regions, 678.0f, 758.0f) == ControlId::None);

  // 4. PNG export verification in %TEMP% (and cleanup).
  const std::wstring temp_png = make_temp_png_path(tag);
  TEST_ASSERT(UiRenderer::save_dib_to_png(surface, temp_png));
  TEST_ASSERT(verify_png_file_header(temp_png));
  DeleteFileW(temp_png.c_str());

  // Optional visual inspection export when OPENMIC_UI_PREVIEW_DIR is set.
  if (!preview_dir.empty()) {
    const std::wstring preview_path = preview_dir + L"\\studio_" + tag + L".png";
    TEST_ASSERT(UiRenderer::save_dib_to_png(surface, preview_path));
  }
}

void verify_hud_pill(UiRenderer& renderer, bool muted, bool transmitting, const wchar_t* tag,
                     const std::wstring& preview_dir, bool export_preview) {
  DibSurface pill;
  TEST_ASSERT(pill.create(164, 36));
  renderer.render_hud_pill(pill, muted, transmitting, 1.0f);

  const int w = pill.width;
  const int h = pill.height;

  // Outer corners must be completely transparent (alpha == 0x00).
  TEST_ASSERT((pill.pixels[0] >> 24) == 0x00u);
  TEST_ASSERT((pill.pixels[static_cast<size_t>(w - 1)] >> 24) == 0x00u);
  TEST_ASSERT((pill.pixels[static_cast<size_t>(h - 1) * w] >> 24) == 0x00u);
  TEST_ASSERT((pill.pixels[static_cast<size_t>(h - 1) * w + (w - 1)] >> 24) == 0x00u);

  // Interior pixels must be visible and every pixel must obey premultiplied alpha invariant.
  size_t opaque_interior_pixels = 0;
  size_t text_or_dot_full_alpha = 0;
  size_t premul_violations = 0;
  const size_t total = static_cast<size_t>(w) * static_cast<size_t>(h);
  for (size_t i = 0; i < total; ++i) {
    const uint32_t px = pill.pixels[i];
    const uint32_t a = (px >> 24) & 0xFFu;
    const uint32_t r = (px >> 16) & 0xFFu;
    const uint32_t g = (px >> 8) & 0xFFu;
    const uint32_t b = px & 0xFFu;
    if (r > a || g > a || b > a) {
      ++premul_violations;
    }
    if (a >= 0xE0u && (r > 0 || g > 0 || b > 0)) {
      ++opaque_interior_pixels;
    }
    if (a == 0xFFu) {
      ++text_or_dot_full_alpha;
    }
  }
  TEST_ASSERT_MSG(premul_violations == 0, "HUD pill must use valid premultiplied ARGB");
  TEST_ASSERT_MSG(opaque_interior_pixels > 2500, "HUD pill must have visible interior fill");
  TEST_ASSERT_MSG(text_or_dot_full_alpha > 40, "HUD pill must have crisp full-alpha dot/text");

  // Automated 1:1 vertical glyph-ink optical centering check on MIC MUTED HUD pill (<= 2 px).
  if (muted && !transmitting) {
    int ink_min_y = h;
    int ink_max_y = -1;
    for (int y = 4; y <= h - 5; ++y) {
      const uint32_t* row = pill.pixels + static_cast<size_t>(y) * static_cast<size_t>(w);
      for (int x = 32; x <= w - 8; ++x) {
        const uint32_t g = (row[x] >> 8) & 0xFFu;
        if (g >= 0x40u) {
          ink_min_y = std::min(ink_min_y, y);
          ink_max_y = std::max(ink_max_y, y);
        }
      }
    }
    TEST_ASSERT_MSG(ink_max_y >= ink_min_y && (ink_max_y - ink_min_y + 1) >= 6,
                    "MIC MUTED HUD pill must render visible glyph ink");
    const int pad_top = ink_min_y;
    const int pad_bottom = (h - 1) - ink_max_y;
    TEST_ASSERT_MSG(std::abs(pad_top - pad_bottom) <= 2,
                    "MIC MUTED HUD pill text must be vertically centered within <= 2 px");
  }

  const std::wstring temp_png = make_temp_png_path(tag);
  TEST_ASSERT(UiRenderer::save_dib_to_png(pill, temp_png));
  TEST_ASSERT(verify_png_file_header(temp_png));
  DeleteFileW(temp_png.c_str());

  if (export_preview && !preview_dir.empty()) {
    const std::wstring preview_path = preview_dir + L"\\hud_" + tag + L".png";
    TEST_ASSERT(UiRenderer::save_dib_to_png(pill, preview_path));
  }
}

}  // namespace

void run_ui_render_tests() {
  TEST_ASSERT(UiRenderer::kLogicalWidth == 680);
  TEST_ASSERT(UiRenderer::kLogicalHeight == 760);

  // DibSurface edge cases & move semantics.
  {
    DibSurface invalid;
    TEST_ASSERT(!invalid.create(0, 100));
    TEST_ASSERT(!invalid.create(100, -5));
    TEST_ASSERT(!invalid.valid());

    DibSurface s1;
    TEST_ASSERT(s1.create(64, 32));
    TEST_ASSERT(s1.valid());
    DibSurface s2 = std::move(s1);
    TEST_ASSERT(!s1.valid());
    TEST_ASSERT(s2.valid() && s2.width == 64 && s2.height == 32);
    s2.destroy();
    TEST_ASSERT(!s2.valid());
  }

  UiRenderer renderer;
  const std::wstring preview_dir = get_preview_dir_from_env();

  // Render and verify 3 primary Studio states.
  verify_studio_state(renderer, make_listening_vm(), L"listening", preview_dir);
  verify_studio_state(renderer, make_transmitting_vm(), L"transmitting", preview_dir);
  verify_studio_state(renderer, make_muted_vm(), L"muted", preview_dir);

  // Verify special interactive states (calibrating + key capture + countdowns + global scope).
  {
    UiViewModel special = make_base_viewmodel();
    special.calibrating = true;
    special.calibration_progress = 0.65f;
    special.capturing_ptt_key = true;
    special.bind_countdown_sec = 2;
    special.add_game_countdown_sec = 1;
    special.config.focus_scope = FocusScope::Global;
    special.config.vad_mode = VadMode::RawDbGate;
    special.hovered_control = ControlId::OpenThresholdSlider;

    DibSurface surface;
    TEST_ASSERT(surface.create(680, 760));
    std::vector<UiHitRegion> regions;
    renderer.render_studio(surface, special, 1.0f, &regions);
    TEST_ASSERT(regions.size() == kAllInteractiveControls.size());
  }

  // Render and verify HUD pill states.
  verify_hud_pill(renderer, true, false, L"muted", preview_dir, true);
  verify_hud_pill(renderer, false, true, L"transmitting", preview_dir, false);
  verify_hud_pill(renderer, false, false, L"listening", preview_dir, false);

  // Verify tooltips across all 33 interactive + passive elements, edge clamping, hiding, and
  // automated glyph-ink centering symmetry (<= 2 px drift).
  {
    for (TooltipTarget t : kAllTooltipTargets) {
      const TooltipCopy copy = UiRenderer::tooltip_copy_for(t);
      TEST_ASSERT(copy.title != nullptr && std::wcslen(copy.title) >= 4);
      TEST_ASSERT(copy.body != nullptr && std::wcslen(copy.body) >= 20);
    }
    for (ControlId id : kAllInteractiveControls) {
      TEST_ASSERT(UiRenderer::control_to_tooltip(id) != TooltipTarget::None);
    }

    // 1. All 33 tooltip regions emitted when click_rejected == true (32 when false), zero overlap.
    DibSurface base_surf;
    TEST_ASSERT(base_surf.create(UiRenderer::kLogicalWidth, UiRenderer::kLogicalHeight));
    UiViewModel base_vm = make_listening_vm();
    base_vm.hovered_control = ControlId::None;
    base_vm.hovered_tooltip = TooltipTarget::None;

    std::vector<UiHitRegion> hit_regions;
    std::vector<UiTooltipRegion> tip_regions;
    renderer.render_studio(base_surf, base_vm, 1.0f, &hit_regions, &tip_regions);
    TEST_ASSERT_MSG(tip_regions.size() == kAllTooltipTargets.size(),
                    "Expected 34 tooltip regions when ClickFilteredBadge is visible");

    std::set<int> seen_tips;
    for (const auto& tr : tip_regions) {
      TEST_ASSERT(tr.target != TooltipTarget::None);
      TEST_ASSERT(seen_tips.insert(static_cast<int>(tr.target)).second);
      TEST_ASSERT(tr.bounds.w > 0.0f && tr.bounds.h > 0.0f);
      TEST_ASSERT(tr.bounds.x >= 0.0f && tr.bounds.y >= 0.0f);
      TEST_ASSERT(tr.bounds.x + tr.bounds.w <= static_cast<float>(UiRenderer::kLogicalWidth));
      TEST_ASSERT(tr.bounds.y + tr.bounds.h <= static_cast<float>(UiRenderer::kLogicalHeight));
      const float cx = tr.bounds.x + tr.bounds.w * 0.5f;
      const float cy = tr.bounds.y + tr.bounds.h * 0.5f;
      TEST_ASSERT(UiRenderer::hit_test_tooltip(tip_regions, cx, cy) == tr.target);
    }
    for (size_t i = 0; i < tip_regions.size(); ++i) {
      for (size_t j = i + 1; j < tip_regions.size(); ++j) {
        TEST_ASSERT_MSG(!rects_overlap(tip_regions[i].bounds, tip_regions[j].bounds),
                        "Tooltip hit regions must not overlap");
      }
    }

    // Without ClickFilteredBadge -> 32 tooltip regions.
    UiViewModel no_click_vm = base_vm;
    no_click_vm.click_rejected = false;
    std::vector<UiTooltipRegion> tip_regions_32;
    renderer.render_studio(base_surf, no_click_vm, 1.0f, nullptr, &tip_regions_32);
    TEST_ASSERT(tip_regions_32.size() == kAllTooltipTargets.size() - 1);

    // Re-render baseline for pixel diff checks.
    renderer.render_studio(base_surf, base_vm, 1.0f);

    // 2. Hidden states must match baseline pixel-for-pixel.
    DibSurface test_surf;
    TEST_ASSERT(test_surf.create(UiRenderer::kLogicalWidth, UiRenderer::kLogicalHeight));
    const size_t byte_count =
        static_cast<size_t>(base_surf.width) * static_cast<size_t>(base_surf.height) * 4u;

    {
      UiViewModel zero_alpha_vm = base_vm;
      zero_alpha_vm.hovered_tooltip = TooltipTarget::SwallowKeyToggle;
      zero_alpha_vm.tooltip_opacity = 0.0f;
      renderer.render_studio(test_surf, zero_alpha_vm, 1.0f);
      TEST_ASSERT(std::memcmp(base_surf.pixels, test_surf.pixels, byte_count) == 0);
    }
    {
      UiViewModel dragging_vm = base_vm;
      dragging_vm.hovered_tooltip = TooltipTarget::SwallowKeyToggle;
      dragging_vm.active_drag_control = ControlId::OpenThresholdSlider;
      dragging_vm.tooltip_opacity = 1.0f;
      renderer.render_studio(test_surf, dragging_vm, 1.0f);
      // With drag active, SwallowKeyToggle's tooltip region above row 2 must stay clean.
      UiViewModel drag_no_tip = dragging_vm;
      drag_no_tip.hovered_tooltip = TooltipTarget::None;
      DibSurface drag_ref;
      TEST_ASSERT(drag_ref.create(UiRenderer::kLogicalWidth, UiRenderer::kLogicalHeight));
      renderer.render_studio(drag_ref, drag_no_tip, 1.0f);
      TEST_ASSERT(std::memcmp(drag_ref.pixels, test_surf.pixels, byte_count) == 0);
    }

    // 3. Render tooltip over top-edge (MuteToggleBtn -> flips below), right-edge (ChatGuardToggle),
    // bottom-edge (StartupToggle), passive badge (VoiceConfidenceBadge), and SwallowKeyToggle.
    const std::array<TooltipTarget, 5> kEdgeTargets = {
        TooltipTarget::MuteToggleBtn,    TooltipTarget::ChatGuardToggle,
        TooltipTarget::StartupToggle,    TooltipTarget::VoiceConfidenceBadge,
        TooltipTarget::SwallowKeyToggle,
    };
    for (TooltipTarget target : kEdgeTargets) {
      UiViewModel tip_vm = base_vm;
      tip_vm.hovered_tooltip = target;
      tip_vm.tooltip_opacity = 1.0f;
      renderer.render_studio(test_surf, tip_vm, 1.0f);

      size_t changed_px = 0;
      size_t non_opaque = 0;
      const size_t total = static_cast<size_t>(test_surf.width) * test_surf.height;
      for (size_t i = 0; i < total; ++i) {
        if ((test_surf.pixels[i] >> 24) != 0xFFu) ++non_opaque;
        if (test_surf.pixels[i] != base_surf.pixels[i]) ++changed_px;
      }
      TEST_ASSERT_MSG(non_opaque == 0, "Tooltip render must keep all studio pixels opaque 0xFF");
      TEST_ASSERT_MSG(changed_px > 2500, "Rendered tooltip popover must visibly paint card pixels");
    }

    // 4. Automated Optical Centering / Ink-Symmetry Check on SwallowKeyToggle tooltip card:
    // Locate the exact tooltip border box (rgb(0x56, 0x56, 0x50)) and verify rendered text ink
    // inside the card has symmetric top/bottom and left/right padding within <= 2 px!
    {
      UiViewModel tip_vm = base_vm;
      tip_vm.hovered_tooltip = TooltipTarget::SwallowKeyToggle;
      tip_vm.tooltip_opacity = 1.0f;
      renderer.render_studio(test_surf, tip_vm, 1.0f);

      const uint32_t kBorderColor = 0xFF565650u;
      int card_min_x = test_surf.width;
      int card_max_x = -1;
      int card_min_y = test_surf.height;
      int card_max_y = -1;
      // Find contiguous horizontal border runs (width >= 100 px) to exclude the tiny caret tip.
      for (int y = 0; y < test_surf.height; ++y) {
        const uint32_t* row = test_surf.pixels + static_cast<size_t>(y) * test_surf.width;
        const uint32_t* brow = base_surf.pixels + static_cast<size_t>(y) * base_surf.width;
        int run_start = -1;
        int run_len = 0;
        for (int x = 0; x < test_surf.width; ++x) {
          if (row[x] == kBorderColor && row[x] != brow[x]) {
            if (run_start < 0) run_start = x;
            ++run_len;
          } else {
            if (run_len >= 100) {
              card_min_y = std::min(card_min_y, y);
              card_max_y = std::max(card_max_y, y);
            }
            run_start = -1;
            run_len = 0;
          }
        }
      }
      for (int x = 0; x < test_surf.width; ++x) {
        int vrun = 0;
        for (int y = card_min_y; y <= card_max_y && y < test_surf.height; ++y) {
          const uint32_t px = test_surf.pixels[static_cast<size_t>(y) * test_surf.width + x];
          const uint32_t bpx = base_surf.pixels[static_cast<size_t>(y) * base_surf.width + x];
          if (px == kBorderColor && px != bpx) {
            ++vrun;
          }
        }
        if (vrun >= 20) {
          card_min_x = std::min(card_min_x, x);
          card_max_x = std::max(card_max_x, x);
        }
      }

      TEST_ASSERT(card_max_x - card_min_x > 160);
      TEST_ASSERT(card_max_y - card_min_y > 30);

      // Scan strictly inside the 1px border for bright text ink (any RGB channel >= 0x60).
      int ink_min_x = card_max_x;
      int ink_max_x = card_min_x;
      int ink_min_y = card_max_y;
      int ink_max_y = card_min_y;
      for (int y = card_min_y + 2; y <= card_max_y - 2; ++y) {
        const uint32_t* row = test_surf.pixels + static_cast<size_t>(y) * test_surf.width;
        for (int x = card_min_x + 2; x <= card_max_x - 2; ++x) {
          const uint32_t r = (row[x] >> 16) & 0xFFu;
          const uint32_t g = (row[x] >> 8) & 0xFFu;
          const uint32_t b = row[x] & 0xFFu;
          if (r >= 0x60u || g >= 0x60u || b >= 0x60u) {
            ink_min_x = std::min(ink_min_x, x);
            ink_max_x = std::max(ink_max_x, x);
            ink_min_y = std::min(ink_min_y, y);
            ink_max_y = std::max(ink_max_y, y);
          }
        }
      }

      const int pad_top = ink_min_y - card_min_y;
      const int pad_bottom = card_max_y - ink_max_y;
      const int pad_left = ink_min_x - card_min_x;
      const int pad_right = card_max_x - ink_max_x;
      TEST_ASSERT(pad_top >= 7 && pad_bottom >= 7);
      TEST_ASSERT(pad_left >= 10 && pad_right >= 10);
      TEST_ASSERT_MSG(std::abs(pad_top - pad_bottom) <= 2,
                      "Tooltip vertical ink padding must stay symmetric within <= 2 px");
      TEST_ASSERT_MSG(std::abs(pad_left - pad_right) <= 2,
                      "Tooltip horizontal ink padding must stay symmetric within <= 2 px");
    }

    // 4b. Automated 1:1 optical vertical centering check on Studio buttons (PttF13Btn,
    // TestSoundBtn).
    {
      auto verify_button_vertical_centering = [&](ControlId target_id) {
        RectF bounds{};
        bool found = false;
        for (const auto& hr : hit_regions) {
          if (hr.id == target_id) {
            bounds = hr.bounds;
            found = true;
            break;
          }
        }
        TEST_ASSERT(found);
        const int bx0 = static_cast<int>(std::lround(bounds.x));
        const int by0 = static_cast<int>(std::lround(bounds.y));
        const int bx1 = static_cast<int>(std::lround(bounds.x + bounds.w)) - 1;
        const int by1 = static_cast<int>(std::lround(bounds.y + bounds.h)) - 1;

        int ink_min_y = by1 + 1;
        int ink_max_y = by0 - 1;
        for (int y = by0 + 2; y <= by1 - 2; ++y) {
          const uint32_t* row =
              base_surf.pixels + static_cast<size_t>(y) * static_cast<size_t>(base_surf.width);
          for (int x = bx0 + 2; x <= bx1 - 2; ++x) {
            const uint32_t r = (row[x] >> 16) & 0xFFu;
            if (r >= 0x70u) {
              ink_min_y = std::min(ink_min_y, y);
              ink_max_y = std::max(ink_max_y, y);
            }
          }
        }
        TEST_ASSERT_MSG(ink_max_y >= ink_min_y && (ink_max_y - ink_min_y + 1) >= 6,
                        "Studio button must render visible glyph ink");
        const int pad_top = ink_min_y - by0;
        const int pad_bottom = by1 - ink_max_y;
        TEST_ASSERT_MSG(std::abs(pad_top - pad_bottom) <= 2,
                        "Studio button text must be vertically centered within <= 2 px");
      };

      verify_button_vertical_centering(ControlId::PttF13Btn);
      verify_button_vertical_centering(ControlId::TestSoundBtn);
    }

    // Verify release_caches cleanly frees internal scratch buffers without breaking future renders.
    renderer.release_caches();
    renderer.render_studio(test_surf, base_vm, 1.0f);
    TEST_ASSERT(std::memcmp(base_surf.pixels, test_surf.pixels, byte_count) == 0);

    // 5. Verify cached partial-band rendering is pixel-for-pixel identical to uncached rendering,
    // and that hover/tooltip/config changes cleanly invalidate the static chrome cache.
    {
      UiRenderer cached_renderer;
      DibSurface cached_surf;
      DibSurface ref_surf;
      TEST_ASSERT(cached_surf.create(UiRenderer::kLogicalWidth, UiRenderer::kLogicalHeight));
      TEST_ASSERT(ref_surf.create(UiRenderer::kLogicalWidth, UiRenderer::kLogicalHeight));

      // Frame 1: warm static chrome cache.
      UiViewModel vm1 = make_listening_vm();
      vm1.click_rejected = false;
      std::vector<UiHitRegion> cached_hits;
      std::vector<UiTooltipRegion> cached_tips;
      cached_renderer.render_studio(cached_surf, vm1, 1.0f, &cached_hits, &cached_tips);

      // Frame 2 on the SAME surface: only dynamic scope telemetry changes -> partial-band blit.
      UiViewModel vm2 = vm1;
      vm2.current_db = -33.7f;
      vm2.peak_db = -24.5f;
      vm2.noise_floor_db = -58.2f;
      vm2.voice_confidence = 0.67f;
      vm2.click_rejected = true;
      vm2.waveform_write_idx = 31;
      for (size_t i = 0; i < SharedTelemetry::kWaveformSize; ++i) {
        vm2.waveform_db[i] = -52.0f + 16.0f * std::sin(static_cast<float>(i) * 0.23f);
      }
      cached_renderer.render_studio(cached_surf, vm2, 1.0f, &cached_hits, &cached_tips);

      UiRenderer fresh_renderer_2;
      std::vector<UiHitRegion> ref_hits;
      std::vector<UiTooltipRegion> ref_tips;
      fresh_renderer_2.render_studio(ref_surf, vm2, 1.0f, &ref_hits, &ref_tips);
      TEST_ASSERT_MSG(std::memcmp(cached_surf.pixels, ref_surf.pixels, byte_count) == 0,
                      "Cached partial-band studio render must match fresh uncached render exactly");
      TEST_ASSERT(cached_hits.size() == ref_hits.size());
      TEST_ASSERT(cached_tips.size() == ref_tips.size());

      // Frame 3: toggle hovered_control -> static chrome must rebuild cleanly.
      UiViewModel vm3 = vm2;
      vm3.hovered_control = ControlId::SwallowKeyToggle;
      cached_renderer.render_studio(cached_surf, vm3, 1.0f);
      UiRenderer fresh_renderer_3;
      fresh_renderer_3.render_studio(ref_surf, vm3, 1.0f);
      TEST_ASSERT_MSG(std::memcmp(cached_surf.pixels, ref_surf.pixels, byte_count) == 0,
                      "Hover state change must invalidate static chrome cache cleanly");

      // Frame 4: show tooltip then update live scope underneath to hit cached tooltip_card_scratch.
      UiViewModel vm4 = vm3;
      vm4.hovered_tooltip = TooltipTarget::SwallowKeyToggle;
      vm4.tooltip_opacity = 1.0f;
      cached_renderer.render_studio(cached_surf, vm4, 1.0f);
      UiRenderer fresh_renderer_4;
      fresh_renderer_4.render_studio(ref_surf, vm4, 1.0f);
      TEST_ASSERT_MSG(std::memcmp(cached_surf.pixels, ref_surf.pixels, byte_count) == 0,
                      "Tooltip overlay render on cached surface must match fresh render");

      UiViewModel vm4b = vm4;
      vm4b.current_db = -27.4f;
      vm4b.peak_db = -19.0f;
      vm4b.waveform_write_idx = 47;
      cached_renderer.render_studio(cached_surf, vm4b, 1.0f);
      UiRenderer fresh_renderer_4b;
      fresh_renderer_4b.render_studio(ref_surf, vm4b, 1.0f);
      TEST_ASSERT_MSG(
          std::memcmp(cached_surf.pixels, ref_surf.pixels, byte_count) == 0,
          "Cached tooltip card reuse over live telemetry update must match fresh render");

      UiViewModel vm5 = vm2;
      vm5.hovered_control = ControlId::None;
      vm5.hovered_tooltip = TooltipTarget::None;
      vm5.tooltip_opacity = 0.0f;
      vm5.config.swallow_mute_key = !vm2.config.swallow_mute_key;
      vm5.config.open_threshold_db = -30.0f;
      cached_renderer.render_studio(cached_surf, vm5, 1.0f);
      UiRenderer fresh_renderer_5;
      fresh_renderer_5.render_studio(ref_surf, vm5, 1.0f);
      TEST_ASSERT_MSG(
          std::memcmp(cached_surf.pixels, ref_surf.pixels, byte_count) == 0,
          "Hiding tooltip and changing config must invalidate and restore full frame cleanly");
    }

    // 7. Fullscreen auto-detect scope rendering (armed on desktop + active fullscreen game)
    // and static-chrome cache invalidation when focused_fullscreen transitions.
    {
      DibSurface fs_armed;
      DibSurface fs_active;
      DibSurface fs_ref;
      TEST_ASSERT(fs_armed.create(UiRenderer::kLogicalWidth, UiRenderer::kLogicalHeight));
      TEST_ASSERT(fs_active.create(UiRenderer::kLogicalWidth, UiRenderer::kLogicalHeight));
      TEST_ASSERT(fs_ref.create(UiRenderer::kLogicalWidth, UiRenderer::kLogicalHeight));

      UiRenderer fs_renderer;
      UiViewModel armed_vm = make_listening_vm();
      armed_vm.config.focus_scope = FocusScope::Fullscreen;
      armed_vm.focused_fullscreen = false;
      armed_vm.focused_exe_name = L"explorer.exe";

      std::vector<UiHitRegion> regions_armed;
      std::vector<UiTooltipRegion> tips_armed;
      fs_renderer.render_studio(fs_armed, armed_vm, 1.0f, &regions_armed, &tips_armed);
      TEST_ASSERT(regions_armed.size() == kAllInteractiveControls.size());
      TEST_ASSERT(tips_armed.size() == kAllTooltipTargets.size());

      const size_t total_px =
          static_cast<size_t>(fs_armed.width) * static_cast<size_t>(fs_armed.height);
      for (size_t i = 0; i < total_px; ++i) {
        TEST_ASSERT((fs_armed.pixels[i] >> 24) == 0xFFu);
      }

      UiViewModel active_vm = armed_vm;
      active_vm.focused_fullscreen = true;
      active_vm.focused_exe_name = L"helldivers2.exe";

      std::vector<UiHitRegion> regions_active;
      std::vector<UiTooltipRegion> tips_active;
      fs_renderer.render_studio(fs_active, active_vm, 1.0f, &regions_active, &tips_active);
      TEST_ASSERT(regions_active.size() == kAllInteractiveControls.size());
      TEST_ASSERT(tips_active.size() == kAllTooltipTargets.size());
      for (size_t i = 0; i < total_px; ++i) {
        TEST_ASSERT((fs_active.pixels[i] >> 24) == 0xFFu);
      }

      UiRenderer fresh_fs;
      fresh_fs.render_studio(fs_ref, active_vm, 1.0f);
      TEST_ASSERT_MSG(
          std::memcmp(fs_active.pixels, fs_ref.pixels, byte_count) == 0,
          "Transitioning focused_fullscreen must invalidate static chrome cache cleanly");
      TEST_ASSERT_MSG(std::memcmp(fs_armed.pixels, fs_active.pixels, byte_count) != 0,
                      "Fullscreen armed and fullscreen active views must visually differ");
    }
  }
}
