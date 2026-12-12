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

constexpr std::array<ControlId, 24> kAllInteractiveControls = {
    ControlId::MuteToggleBtn,        ControlId::AutoCalibrateBtn,  ControlId::OpenThresholdSlider,
    ControlId::CloseThresholdSlider, ControlId::VadModeToggle,     ControlId::HoldMsSlider,
    ControlId::ClickFilterSlider,    ControlId::DeviceCycleBtn,    ControlId::ChannelCycleBtn,
    ControlId::PttKeyBindBtn,        ControlId::PttF13Btn,         ControlId::BindInGameBtn,
    ControlId::MuteKeyBindBtn,       ControlId::SameAsPttBtn,      ControlId::SwallowKeyToggle,
    ControlId::ChatGuardToggle,      ControlId::FocusScopeToggle,  ControlId::AddFocusedGameBtn,
    ControlId::CueVolumeSlider,      ControlId::TestSoundBtn,      ControlId::PttClickCueToggle,
    ControlId::HudModeCycleBtn,      ControlId::HudCornerCycleBtn, ControlId::StartupToggle,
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

  // 2. All 24 interactive ControlIds emitted exactly once, within bounds, zero overlap.
  TEST_ASSERT_MSG(regions.size() == kAllInteractiveControls.size(),
                  "Expected exactly 24 interactive control hit regions");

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
}
