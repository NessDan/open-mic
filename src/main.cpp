#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <psapi.h>
#include <shellapi.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cwctype>
#include <filesystem>
#include <memory>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "openmic/app_window.h"
#include "openmic/audio_capture.h"
#include "openmic/config.h"
#include "openmic/hud_overlay.h"
#include "openmic/key_controller.h"
#include "openmic/sound_fx.h"
#include "openmic/types.h"
#include "openmic/ui_renderer.h"
#include "openmic/vad.h"
#include "openmic/version.h"

namespace openmic {
namespace {

constexpr wchar_t kInstanceMutexName[] = L"Local\\OpenMic_Instance_Mutex";
constexpr wchar_t kShowWindowEventName[] = L"Local\\OpenMic_ShowWindow_Event";
constexpr wchar_t kToggleMuteEventName[] = L"Local\\OpenMic_ToggleMute_Event";
constexpr wchar_t kQuitAppEventName[] = L"Local\\OpenMic_Quit_Event";
constexpr wchar_t kDispatchClassName[] = L"OpenMicDispatchWindowClass";

constexpr UINT kMsgSyncHud = WM_APP + 1;
constexpr UINT kMsgShowStudio = WM_APP + 2;
constexpr UINT kMsgToggleMute = WM_APP + 3;
constexpr UINT kMsgCalibrationDone = WM_APP + 4;
constexpr UINT kMsgKeyCaptured = WM_APP + 5;
constexpr UINT kMsgCaptureCancelledCheck = WM_APP + 6;
constexpr UINT kMsgBindDone = WM_APP + 7;
constexpr UINT kMsgAddGameDone = WM_APP + 8;
constexpr UINT kMsgQuitApp = WM_APP + 9;
constexpr UINT kMsgReconcilePower = WM_APP + 10;
constexpr UINT_PTR kTimerPostBootTrim = 1;
constexpr UINT_PTR kTimerForegroundScopeCheck = 2;
constexpr UINT_PTR kTimerStandbyGrace = 3;
constexpr UINT kStandbyGraceMs = 3000;

constexpr double kPi = 3.14159265358979323846;

std::atomic<KeyController*> g_live_key_controller{nullptr};

void atexit_force_release_ptt() {
  KeyController* keys = g_live_key_controller.load(std::memory_order_acquire);
  if (keys != nullptr) {
    keys->force_release_ptt();
  }
}

void trim_process_working_set() {
  SetProcessWorkingSetSize(GetCurrentProcess(), static_cast<SIZE_T>(-1), static_cast<SIZE_T>(-1));
}

HANDLE acquire_stdout_handle() {
  HANDLE h = GetStdHandle(STD_OUTPUT_HANDLE);
  if (h != nullptr && h != INVALID_HANDLE_VALUE && GetFileType(h) != FILE_TYPE_UNKNOWN) {
    return h;
  }
  if (AttachConsole(ATTACH_PARENT_PROCESS) != FALSE) {
    h = GetStdHandle(STD_OUTPUT_HANDLE);
    if (h != nullptr && h != INVALID_HANDLE_VALUE && GetFileType(h) != FILE_TYPE_UNKNOWN) {
      return h;
    }
    HANDLE con = CreateFileW(L"CONOUT$", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                             OPEN_EXISTING, 0, nullptr);
    if (con != INVALID_HANDLE_VALUE) {
      SetStdHandle(STD_OUTPUT_HANDLE, con);
      return con;
    }
  }
  return INVALID_HANDLE_VALUE;
}

void write_stdout(std::string_view text) {
  HANDLE h = acquire_stdout_handle();
  if (h == INVALID_HANDLE_VALUE || text.empty()) {
    return;
  }
  const char* ptr = text.data();
  size_t remaining = text.size();
  while (remaining > 0) {
    DWORD chunk = static_cast<DWORD>(std::min<size_t>(remaining, 32768));
    DWORD written = 0;
    if (!WriteFile(h, ptr, chunk, &written, nullptr) || written == 0) {
      break;
    }
    ptr += written;
    remaining -= written;
  }
}

std::wstring get_current_exe_path() {
  std::wstring buf(MAX_PATH, L'\0');
  for (;;) {
    const DWORD len = GetModuleFileNameW(nullptr, buf.data(), static_cast<DWORD>(buf.size()));
    if (len == 0) {
      return {};
    }
    if (len < buf.size()) {
      buf.resize(len);
      return buf;
    }
    buf.resize(buf.size() * 2);
  }
}

std::wstring to_lower_copy(std::wstring_view in) {
  std::wstring out(in);
  for (wchar_t& ch : out) {
    ch = static_cast<wchar_t>(std::towlower(ch));
  }
  return out;
}

VadParams vad_params_from_config(const AppConfig& cfg) {
  VadParams vp;
  vp.mode = cfg.vad_mode;
  vp.open_threshold_db = cfg.open_threshold_db;
  vp.close_threshold_db = cfg.close_threshold_db;
  vp.hold_ms = cfg.hold_ms;
  vp.attack_confirm_ms = cfg.attack_confirm_ms;
  vp.max_hold_sec = cfg.max_hold_sec;
  return vp;
}

UiViewModel make_preview_base_vm() {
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
  vm.waveform_write_idx = 0;
  return vm;
}

UiViewModel make_preview_listening_vm() {
  UiViewModel vm = make_preview_base_vm();
  vm.current_db = -51.4f;
  vm.peak_db = -39.0f;
  vm.voice_confidence = 0.14f;
  vm.transmitting = false;
  vm.muted = false;
  vm.click_rejected = true;
  for (size_t i = 0; i < SharedTelemetry::kWaveformSize; ++i) {
    const float t = static_cast<float>(i);
    float db = -55.0f + 2.2f * std::sin(t * 0.17f) + 1.1f * std::cos(t * 0.43f);
    if (i == 196 || i == 197) {
      db = -27.5f;
    } else if (i == 198) {
      db = -41.0f;
    }
    vm.waveform_db[i] = db;
  }
  return vm;
}

UiViewModel make_preview_transmitting_vm() {
  UiViewModel vm = make_preview_base_vm();
  vm.current_db = -21.8f;
  vm.peak_db = -14.2f;
  vm.voice_confidence = 0.94f;
  vm.transmitting = true;
  vm.muted = false;
  for (size_t i = 0; i < SharedTelemetry::kWaveformSize; ++i) {
    const float t = static_cast<float>(i);
    float db = -54.0f;
    if (i > 48 && i < 228) {
      const float env = 0.5f + 0.5f * std::sin(t * 0.085f);
      const float syllable = 0.5f + 0.5f * std::sin(t * 0.34f);
      db = -44.0f + env * 22.0f + syllable * 8.5f;
    } else {
      db = -54.5f + 1.6f * std::sin(t * 0.21f);
    }
    vm.waveform_db[i] = std::clamp(db, -60.0f, -6.0f);
  }
  return vm;
}

UiViewModel make_preview_muted_vm() {
  UiViewModel vm = make_preview_base_vm();
  vm.current_db = -48.5f;
  vm.peak_db = -43.0f;
  vm.voice_confidence = 0.06f;
  vm.transmitting = false;
  vm.muted = true;
  vm.status_toast = L"Mic muted \u2014 press V to unmute";
  for (size_t i = 0; i < SharedTelemetry::kWaveformSize; ++i) {
    const float t = static_cast<float>(i);
    vm.waveform_db[i] = -52.5f + 3.0f * std::sin(t * 0.14f) + 1.4f * std::cos(t * 0.31f);
  }
  return vm;
}

UiViewModel make_preview_tooltip_vm(ControlId control, TooltipTarget tooltip) {
  UiViewModel vm = make_preview_base_vm();
  vm.current_db = -51.4f;
  vm.peak_db = -39.0f;
  vm.voice_confidence = 0.14f;
  vm.click_rejected = true;
  for (size_t i = 0; i < SharedTelemetry::kWaveformSize; ++i) {
    const float t = static_cast<float>(i);
    vm.waveform_db[i] = -55.0f + 2.2f * std::sin(t * 0.17f) + 1.1f * std::cos(t * 0.43f);
  }
  vm.hovered_control = control;
  vm.hovered_tooltip = tooltip;
  vm.tooltip_opacity = 1.0f;
  return vm;
}

void composite_premul_onto_opaque(DibSurface& dst, const DibSurface& src, int dst_x, int dst_y) {
  if (!dst.valid() || !src.valid()) {
    return;
  }
  for (int sy = 0; sy < src.height; ++sy) {
    const int dy = dst_y + sy;
    if (dy < 0 || dy >= dst.height) {
      continue;
    }
    const uint32_t* srow = src.pixels + static_cast<size_t>(sy) * static_cast<size_t>(src.width);
    uint32_t* drow = dst.pixels + static_cast<size_t>(dy) * static_cast<size_t>(dst.width);
    for (int sx = 0; sx < src.width; ++sx) {
      const int dx = dst_x + sx;
      if (dx < 0 || dx >= dst.width) {
        continue;
      }
      const uint32_t spx = srow[sx];
      const uint32_t sa = (spx >> 24) & 0xFFu;
      if (sa == 0u) {
        continue;
      }
      if (sa == 255u) {
        drow[dx] = spx | 0xFF000000u;
        continue;
      }
      const uint32_t dpx = drow[dx];
      const uint32_t inv_a = 255u - sa;
      const uint32_t sr = (spx >> 16) & 0xFFu;
      const uint32_t sg = (spx >> 8) & 0xFFu;
      const uint32_t sb = spx & 0xFFu;
      const uint32_t dr = (dpx >> 16) & 0xFFu;
      const uint32_t dg = (dpx >> 8) & 0xFFu;
      const uint32_t db = dpx & 0xFFu;
      const uint32_t out_r = std::min<uint32_t>(255u, sr + ((dr * inv_a + 127u) / 255u));
      const uint32_t out_g = std::min<uint32_t>(255u, sg + ((dg * inv_a + 127u) / 255u));
      const uint32_t out_b = std::min<uint32_t>(255u, sb + ((db * inv_a + 127u) / 255u));
      drow[dx] = 0xFF000000u | (out_r << 16) | (out_g << 8) | out_b;
    }
  }
}

int run_render_preview(const std::wstring& output_dir) {
  std::error_code ec;
  std::filesystem::path dir(output_dir);
  if (!dir.empty()) {
    std::filesystem::create_directories(dir, ec);
    if (ec) {
      return 1;
    }
  }

  UiRenderer renderer;
  const UiViewModel vm_listening = make_preview_listening_vm();
  const UiViewModel vm_transmitting = make_preview_transmitting_vm();
  const UiViewModel vm_muted = make_preview_muted_vm();
  const UiViewModel vm_tooltip_swallow =
      make_preview_tooltip_vm(ControlId::SwallowKeyToggle, TooltipTarget::SwallowKeyToggle);
  const UiViewModel vm_tooltip_chat_guard =
      make_preview_tooltip_vm(ControlId::ChatGuardToggle, TooltipTarget::ChatGuardToggle);

  // 1.0x Studio previews (680x760).
  {
    DibSurface studio_surface;
    if (!studio_surface.create(UiRenderer::kLogicalWidth, UiRenderer::kLogicalHeight)) {
      return 1;
    }

    renderer.render_studio(studio_surface, vm_listening, 1.0f);
    if (!UiRenderer::save_dib_to_png(studio_surface, (dir / L"studio_listening.png").wstring())) {
      return 1;
    }

    renderer.render_studio(studio_surface, vm_transmitting, 1.0f);
    if (!UiRenderer::save_dib_to_png(studio_surface,
                                     (dir / L"studio_transmitting.png").wstring())) {
      return 1;
    }

    renderer.render_studio(studio_surface, vm_muted, 1.0f);
    if (!UiRenderer::save_dib_to_png(studio_surface, (dir / L"studio_muted.png").wstring())) {
      return 1;
    }

    renderer.render_studio(studio_surface, vm_tooltip_swallow, 1.0f);
    if (!UiRenderer::save_dib_to_png(studio_surface,
                                     (dir / L"studio_tooltip_swallow.png").wstring())) {
      return 1;
    }

    renderer.render_studio(studio_surface, vm_tooltip_chat_guard, 1.0f);
    if (!UiRenderer::save_dib_to_png(studio_surface,
                                     (dir / L"studio_tooltip_chat_guard.png").wstring())) {
      return 1;
    }
  }

  // 1.0x HUD Overlay Pills (164x36 premultiplied ARGB).
  {
    DibSurface hud_surface;
    if (!hud_surface.create(164, 36)) {
      return 1;
    }

    renderer.render_hud_pill(hud_surface, /*muted=*/true, /*transmitting=*/false, 1.0f);
    if (!UiRenderer::save_dib_to_png(hud_surface, (dir / L"hud_muted.png").wstring())) {
      return 1;
    }

    renderer.render_hud_pill(hud_surface, /*muted=*/false, /*transmitting=*/true, 1.0f);
    if (!UiRenderer::save_dib_to_png(hud_surface, (dir / L"hud_transmitting.png").wstring())) {
      return 1;
    }
  }

  // 2.0x HiDPI Studio showcase screenshots (1360x1520).
  {
    DibSurface studio_surface_2x;
    if (!studio_surface_2x.create(UiRenderer::kLogicalWidth * 2, UiRenderer::kLogicalHeight * 2)) {
      return 1;
    }

    renderer.render_studio(studio_surface_2x, vm_transmitting, 2.0f);
    if (!UiRenderer::save_dib_to_png(studio_surface_2x,
                                     (dir / L"studio_transmitting_2x.png").wstring())) {
      return 1;
    }

    renderer.render_studio(studio_surface_2x, vm_listening, 2.0f);
    if (!UiRenderer::save_dib_to_png(studio_surface_2x,
                                     (dir / L"studio_listening_2x.png").wstring())) {
      return 1;
    }

    renderer.render_studio(studio_surface_2x, vm_muted, 2.0f);
    if (!UiRenderer::save_dib_to_png(studio_surface_2x, (dir / L"studio_muted_2x.png").wstring())) {
      return 1;
    }

    renderer.render_studio(studio_surface_2x, vm_tooltip_swallow, 2.0f);
    if (!UiRenderer::save_dib_to_png(studio_surface_2x,
                                     (dir / L"studio_tooltips_2x.png").wstring())) {
      return 1;
    }
  }

  // 2.0x HUD showcase card (760x140 opaque dark hardware card with both 328x72 pills centered).
  {
    constexpr int kCardW = 760;
    constexpr int kCardH = 140;
    constexpr int kPillW = 328;
    constexpr int kPillH = 72;
    constexpr int kPillGap = 36;
    constexpr int kPadX = (kCardW - (kPillW * 2 + kPillGap)) / 2;  // 34 px
    constexpr int kPadY = (kCardH - kPillH) / 2;                   // 34 px
    constexpr uint32_t kCardFill = 0xFF121211u;                    // #121211 opaque BGRA
    constexpr uint32_t kCardBorder = 0xFF2E2E2Eu;                  // #2E2E2E opaque BGRA

    DibSurface hud_card;
    DibSurface hud_pill_2x;
    if (!hud_card.create(kCardW, kCardH) || !hud_pill_2x.create(kPillW, kPillH)) {
      return 1;
    }

    for (int y = 0; y < kCardH; ++y) {
      uint32_t* row = hud_card.pixels + static_cast<size_t>(y) * static_cast<size_t>(kCardW);
      const bool y_edge = (y == 0 || y == kCardH - 1);
      for (int x = 0; x < kCardW; ++x) {
        row[x] = (y_edge || x == 0 || x == kCardW - 1) ? kCardBorder : kCardFill;
      }
    }

    renderer.render_hud_pill(hud_pill_2x, /*muted=*/true, /*transmitting=*/false, 2.0f);
    composite_premul_onto_opaque(hud_card, hud_pill_2x, kPadX, kPadY);

    renderer.render_hud_pill(hud_pill_2x, /*muted=*/false, /*transmitting=*/true, 2.0f);
    composite_premul_onto_opaque(hud_card, hud_pill_2x, kPadX + kPillW + kPillGap, kPadY);

    if (!UiRenderer::save_dib_to_png(hud_card, (dir / L"hud_showcase_2x.png").wstring())) {
      return 1;
    }
  }

  return 0;
}

int run_self_test() {
  constexpr uint32_t kSampleRate = 48000;
  constexpr size_t kFrameSamples = 480;   // 10 ms at 48 kHz
  constexpr size_t kTotalFrames = 10000;  // 100.0 s of simulated audio

  // Pre-generate deterministic frames before starting the benchmark clock.
  std::array<float, kFrameSamples> silence_frame{};
  std::array<float, kFrameSamples> speech_frame{};
  std::array<float, kFrameSamples> click_frame{};

  uint32_t rng = 0x12345678u;
  auto next_unit = [&]() -> float {
    rng = rng * 1664525u + 1013904223u;
    const float u = static_cast<float>((rng >> 8) & 0x00FFFFFFu) / static_cast<float>(0x01000000u);
    return (u * 2.0f) - 1.0f;
  };

  for (size_t i = 0; i < kFrameSamples; ++i) {
    const double t = static_cast<double>(i) / static_cast<double>(kSampleRate);
    // ~-60 dBFS quiet ambient room floor
    silence_frame[i] = 0.0009f * next_unit();
    // ~-26 dBFS rich vocal harmonic blend (180 + 540 + 1200 Hz)
    speech_frame[i] = static_cast<float>(0.045 * std::sin(2.0 * kPi * 180.0 * t) +
                                         0.032 * std::sin(2.0 * kPi * 540.0 * t) +
                                         0.018 * std::sin(2.0 * kPi * 1200.0 * t));
    // Short high-crest high-frequency mechanical switch transient (~2 ms spike inside 10 ms frame)
    if (i >= 40 && i < 136) {
      const double env = std::exp(-static_cast<double>(i - 40) / 14.0);
      click_frame[i] = static_cast<float>(
          0.38 * env *
          (0.65 * std::sin(2.0 * kPi * 6800.0 * t) + 0.35 * std::sin(2.0 * kPi * 9200.0 * t)));
    } else {
      click_frame[i] = silence_frame[i];
    }
  }

  VadProcessor vad;
  VadParams vp;
  vp.mode = VadMode::SmartVoice;
  vp.open_threshold_db = -36.0f;
  vp.close_threshold_db = -42.0f;
  vp.hold_ms = 280;
  vp.attack_confirm_ms = 15;
  vp.max_hold_sec = 30;
  vad.set_params(vp);

  LARGE_INTEGER freq{};
  LARGE_INTEGER t0{};
  LARGE_INTEGER t1{};
  QueryPerformanceFrequency(&freq);
  QueryPerformanceCounter(&t0);

  size_t speech_open_frames = 0;
  size_t click_rejected_frames = 0;
  float sink = 0.0f;
  for (size_t f = 0; f < kTotalFrames; ++f) {
    const size_t phase = f % 100;
    const float* samples = silence_frame.data();
    if (phase == 20) {
      samples = click_frame.data();
    } else if (phase >= 40 && phase < 65) {
      samples = speech_frame.data();
    }
    const VadFrameResult res = vad.process(samples, kFrameSamples, kSampleRate);
    sink += res.rms_db;
    if (res.gate_open) {
      ++speech_open_frames;
    }
    if (res.click_rejected) {
      ++click_rejected_frames;
    }
  }

  QueryPerformanceCounter(&t1);
  (void)sink;

  const double elapsed_sec =
      static_cast<double>(t1.QuadPart - t0.QuadPart) / static_cast<double>(freq.QuadPart);
  const double total_ms = elapsed_sec * 1000.0;
  const double us_per_frame = (elapsed_sec * 1e6) / static_cast<double>(kTotalFrames);
  // Real-time audio duration = 100.0 s (10,000 us per frame)
  const double vad_cpu_pct = (us_per_frame / 10000.0) * 100.0;
  const bool vad_ok = (speech_open_frames > 0) && (click_rejected_frames > 0);

  // Sound WAV synthesis & header validation (strictly dry-run).
  SoundPlayer sound(/*dry_run=*/true);
  sound.configure(75, true);
  int valid_cues = 0;
  const std::array<CueType, 4> cues = {CueType::Unmute, CueType::Mute, CueType::PttOpen,
                                       CueType::PttClose};
  for (CueType cue : cues) {
    if (SoundPlayer::validate_wav_header(sound.wav_bytes(cue))) {
      ++valid_cues;
    }
    sound.play(cue);
  }
  const bool sound_ok = (valid_cues == 4);

  // Config INI round-trip verification.
  AppConfig cfg_in;
  cfg_in.vad_mode = VadMode::SmartVoice;
  cfg_in.open_threshold_db = -33.5f;
  cfg_in.close_threshold_db = -39.5f;
  cfg_in.hold_ms = 320;
  cfg_in.ptt_vk = VK_F14;
  cfg_in.mute_vk = VK_XBUTTON1;
  cfg_in.cue_volume_pct = 60;
  clamp_config(cfg_in);
  const std::string ini_text = serialize_config_ini(cfg_in);
  const AppConfig cfg_out = parse_config_ini(ini_text);
  const bool config_ok =
      (cfg_out.vad_mode == cfg_in.vad_mode) &&
      (std::fabs(cfg_out.open_threshold_db - cfg_in.open_threshold_db) < 0.05f) &&
      (std::fabs(cfg_out.close_threshold_db - cfg_in.close_threshold_db) < 0.05f) &&
      (cfg_out.hold_ms == cfg_in.hold_ms) && (cfg_out.ptt_vk == cfg_in.ptt_vk) &&
      (cfg_out.mute_vk == cfg_in.mute_vk) && (cfg_out.cue_volume_pct == cfg_in.cue_volume_pct);

  // Headless UI render check (then immediately destroy surface and trim working set).
  size_t hit_region_count = 0;
  bool ui_ok = false;
  {
    UiRenderer renderer;
    DibSurface surface;
    if (surface.create(UiRenderer::kLogicalWidth, UiRenderer::kLogicalHeight)) {
      UiViewModel vm = make_preview_base_vm();
      std::vector<UiHitRegion> regions;
      renderer.render_studio(surface, vm, 1.0f, &regions);
      hit_region_count = regions.size();
      ui_ok = surface.valid() && (hit_region_count == 25);
      surface.destroy();
    }
  }

  // Read-only WASAPI device enumeration.
  const auto devices = WasapiCapture::enumerate_capture_devices();

  // Trim cold init pages before measuring steady footprint.
  trim_process_working_set();

  PROCESS_MEMORY_COUNTERS_EX pmc{};
  pmc.cb = sizeof(pmc);
  double working_set_mb = 0.0;
  double private_mb = 0.0;
  if (GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pmc),
                           sizeof(pmc)) != FALSE) {
    working_set_mb = static_cast<double>(pmc.WorkingSetSize) / (1024.0 * 1024.0);
    private_mb = static_cast<double>(pmc.PrivateUsage) / (1024.0 * 1024.0);
  }

  const bool mem_ok = (working_set_mb > 0.0) && (working_set_mb < 15.0);
  const bool cpu_ok = (vad_cpu_pct < 0.5);
  const bool all_ok = vad_ok && sound_ok && config_ok && ui_ok && mem_ok && cpu_ok;

  char report[1024]{};
  std::snprintf(
      report, sizeof(report),
      "OpenMic Self-Test\n"
      "=================\n"
      "VAD benchmark: %zu frames (100.0 s @ %u Hz) in %.2f ms (%.2f us/frame, %.4f%% 1-core CPU)\n"
      "VAD checks:    %s (open_frames=%zu, clicks_rejected=%zu)\n"
      "Sound WAV:     %s (%d/4 cues valid, dry-run)\n"
      "Config INI:    %s (round-trip verified)\n"
      "UI render:     %s (%dx%d DibSurface, %zu hit regions)\n"
      "Audio devices: %zu capture endpoint(s)\n"
      "Memory:        WorkingSet=%.2f MB, Private=%.2f MB\n"
      "Result:        %s\n",
      kTotalFrames, kSampleRate, total_ms, us_per_frame, vad_cpu_pct, vad_ok ? "PASS" : "FAIL",
      speech_open_frames, click_rejected_frames, sound_ok ? "PASS" : "FAIL", valid_cues,
      config_ok ? "PASS" : "FAIL", ui_ok ? "PASS" : "FAIL", UiRenderer::kLogicalWidth,
      UiRenderer::kLogicalHeight, hit_region_count, devices.size(), working_set_mb, private_mb,
      all_ok ? "PASS" : "FAIL");
  write_stdout(report);

  return all_ok ? 0 : 1;
}

enum class CaptureTarget : int {
  None = 0,
  Ptt = 1,
  Mute = 2,
};

struct AppRuntime {
  HINSTANCE hinst = nullptr;
  std::wstring config_path;
  std::wstring exe_path;
  AppConfig config;

  SharedTelemetry telemetry;

  // Audio-thread owned VAD + lock-free handoff flags from UI thread.
  VadProcessor vad;
  SRWLOCK handoff_lock = SRWLOCK_INIT;
  VadParams pending_vad_params{};
  std::atomic<bool> vad_params_dirty{false};
  std::atomic<bool> vad_cal_request{false};
  CalibrationResult pending_cal_result{};
  bool has_pending_cal_result = false;
  std::wstring pending_added_game;

  float wave_accum_ms = 0.0f;
  float wave_peak_db = -96.0f;

  std::atomic<bool> ptt_click_cue_enabled{false};
  std::atomic<int> capture_target{static_cast<int>(CaptureTarget::None)};
  std::atomic<uint64_t> capture_clear_seen_ms{0};

  WasapiCapture audio_capture;
  KeyController key_controller;
  SoundPlayer sound_player;
  HudOverlay hud_overlay;
  AppWindow app_window;

  HWND dispatch_hwnd = nullptr;
  bool runtime_ready = false;
  bool studio_active_on_screen = false;
  bool mic_capturing = false;
  bool standby_grace_armed = false;
  UINT current_fg_poll_ms = 0;

  HANDLE instance_mutex = nullptr;
  HANDLE show_event = nullptr;
  HANDLE toggle_mute_event = nullptr;
  HANDLE quit_event = nullptr;
  HANDLE ipc_stop_event = nullptr;
  std::thread ipc_thread;

  AppRuntime()
      : key_controller(nullptr, /*dry_run=*/false),
        sound_player(/*dry_run=*/false, /*initial_standby=*/true) {}

  void post_dispatch(UINT msg, WPARAM wp = 0, LPARAM lp = 0) const {
    if (dispatch_hwnd != nullptr) {
      PostMessageW(dispatch_hwnd, msg, wp, lp);
    }
  }

  void start_mic_capture_on_ui_thread() {
    if (mic_capturing) {
      return;
    }
    telemetry.mic_standby.store(false, std::memory_order_release);
    mic_capturing = audio_capture.start(
        config.audio_device_id, config.channel_mode,
        [this](const float* samples, size_t count, uint32_t sample_rate) {
          handle_audio_frame(samples, count, sample_rate);
        },
        [this](bool connected, const std::wstring& device_name) {
          telemetry.device_connected.store(connected, std::memory_order_release);
          telemetry.set_active_device_name(device_name);
        });
  }

  void update_foreground_poll_timer() {
    if (dispatch_hwnd == nullptr) {
      return;
    }
    const bool deep_desktop_idle = !mic_capturing && !studio_active_on_screen &&
                                   key_controller.is_focused_excluded_desktop_app();
    const UINT desired_ms = deep_desktop_idle ? 2000u : 500u;
    if (desired_ms == current_fg_poll_ms) {
      return;
    }
    current_fg_poll_ms = desired_ms;
    const ULONG tolerance = deep_desktop_idle ? TIMERV_DEFAULT_COALESCING : 0u;
    if (SetCoalescableTimer(dispatch_hwnd, kTimerForegroundScopeCheck, desired_ms, nullptr,
                            tolerance) == 0) {
      SetTimer(dispatch_hwnd, kTimerForegroundScopeCheck, desired_ms, nullptr);
    }
  }

  void reconcile_power_state_on_ui_thread(bool allow_grace_on_sleep) {
    const bool want_audio = studio_active_on_screen || (config.focus_scope == FocusScope::Global) ||
                            key_controller.is_game_session_active();
    if (want_audio) {
      if (standby_grace_armed && dispatch_hwnd != nullptr) {
        KillTimer(dispatch_hwnd, kTimerStandbyGrace);
        standby_grace_armed = false;
      }
      sound_player.set_standby(false);
      sound_player.set_keep_warm(studio_active_on_screen);
      if (!mic_capturing) {
        start_mic_capture_on_ui_thread();
      } else {
        telemetry.mic_standby.store(false, std::memory_order_release);
      }
      app_window.update_tray_state(telemetry.muted.load(std::memory_order_relaxed),
                                   telemetry.transmitting.load(std::memory_order_relaxed),
                                   /*standby=*/false);
      update_foreground_poll_timer();
      return;
    }

    sound_player.set_keep_warm(false);
    if (mic_capturing) {
      if (allow_grace_on_sleep && dispatch_hwnd != nullptr) {
        if (!standby_grace_armed) {
          SetTimer(dispatch_hwnd, kTimerStandbyGrace, kStandbyGraceMs, nullptr);
          standby_grace_armed = true;
        }
        update_foreground_poll_timer();
        return;
      }
      if (standby_grace_armed && dispatch_hwnd != nullptr) {
        KillTimer(dispatch_hwnd, kTimerStandbyGrace);
        standby_grace_armed = false;
      }
      audio_capture.stop();
      mic_capturing = false;
      key_controller.set_voice_active(false);
      // Audio thread has joined above, so resetting VAD & scratch state is race-free.
      vad_params_dirty.store(false, std::memory_order_relaxed);
      vad_cal_request.store(false, std::memory_order_relaxed);
      vad.reset();
      vad.set_params(vad_params_from_config(config));
      wave_accum_ms = 0.0f;
      wave_peak_db = -96.0f;
      telemetry.reset_live_meters();
      telemetry.mic_standby.store(true, std::memory_order_release);
      sound_player.set_standby(true);
      app_window.update_tray_state(telemetry.muted.load(std::memory_order_relaxed), false,
                                   /*standby=*/true);
      sync_hud_on_ui_thread();
      trim_process_working_set();
    } else {
      telemetry.mic_standby.store(true, std::memory_order_release);
      sound_player.set_standby(true);
      app_window.update_tray_state(telemetry.muted.load(std::memory_order_relaxed), false,
                                   /*standby=*/true);
    }
    update_foreground_poll_timer();
  }

  void sync_hud_on_ui_thread() {
    const bool scope_ok = key_controller.is_scope_active();
    telemetry.scope_active.store(scope_ok, std::memory_order_release);
    telemetry.focused_fullscreen.store(key_controller.is_fullscreen_focused(),
                                       std::memory_order_release);
    hud_overlay.update(config.hud_mode, config.hud_corner,
                       telemetry.muted.load(std::memory_order_acquire),
                       telemetry.transmitting.load(std::memory_order_acquire), scope_ok);
  }

  void apply_new_config_on_ui_thread(const AppConfig& raw_next) {
    AppConfig next = raw_next;
    clamp_config(next);

    const bool device_changed = (next.audio_device_id != config.audio_device_id);
    const bool channel_changed = (next.channel_mode != config.channel_mode);
    const bool sound_changed = (next.cue_volume_pct != config.cue_volume_pct) ||
                               (next.ptt_click_cue != config.ptt_click_cue) ||
                               (next.custom_mute_wav != config.custom_mute_wav) ||
                               (next.custom_unmute_wav != config.custom_unmute_wav);
    const bool startup_changed = (next.launch_at_startup != config.launch_at_startup);

    config = next;
    save_config_file(config_path, config);

    // Hand off updated VAD params to audio thread.
    AcquireSRWLockExclusive(&handoff_lock);
    pending_vad_params = vad_params_from_config(config);
    ReleaseSRWLockExclusive(&handoff_lock);
    vad_params_dirty.store(true, std::memory_order_release);

    if (device_changed) {
      audio_capture.set_device(config.audio_device_id, config.channel_mode);
    } else if (channel_changed) {
      audio_capture.set_channel_mode(config.channel_mode);
    }

    key_controller.apply_config(config);

    ptt_click_cue_enabled.store(config.ptt_click_cue, std::memory_order_release);
    if (sound_changed) {
      sound_player.configure(config.cue_volume_pct, config.ptt_click_cue, config.custom_mute_wav,
                             config.custom_unmute_wav);
    }

    if (startup_changed && !exe_path.empty()) {
      set_windows_startup_enabled(config.launch_at_startup, exe_path);
    }

    sync_hud_on_ui_thread();
    if (runtime_ready) {
      reconcile_power_state_on_ui_thread(/*allow_grace_on_sleep=*/false);
    }
  }

  void handle_audio_frame(const float* samples, size_t count, uint32_t sample_rate) {
    if (vad_params_dirty.exchange(false, std::memory_order_acq_rel)) {
      AcquireSRWLockShared(&handoff_lock);
      const VadParams next_vp = pending_vad_params;
      ReleaseSRWLockShared(&handoff_lock);
      vad.set_params(next_vp);
    }
    if (vad_cal_request.exchange(false, std::memory_order_acq_rel)) {
      vad.begin_calibration(3000);
    }

    const VadFrameResult res = vad.process(samples, count, sample_rate);
    const uint64_t now_ms = GetTickCount64();

    telemetry.current_db.store(res.rms_db, std::memory_order_relaxed);
    telemetry.peak_db.store(res.peak_db, std::memory_order_relaxed);
    telemetry.noise_floor_db.store(res.noise_floor_db, std::memory_order_relaxed);
    telemetry.voice_confidence.store(res.voice_confidence, std::memory_order_relaxed);
    telemetry.calibrating.store(vad.is_calibrating(), std::memory_order_relaxed);
    telemetry.calibration_progress.store(vad.calibration_progress(), std::memory_order_relaxed);
    telemetry.cough_muted.store(key_controller.is_cough_muted(), std::memory_order_relaxed);
    telemetry.chat_paused.store(key_controller.is_chat_paused(), std::memory_order_relaxed);

    if (res.click_rejected) {
      telemetry.click_rejected_until_ms.store(now_ms + 900u, std::memory_order_relaxed);
    }

    const float frame_ms =
        (sample_rate > 0) ? (1000.0f * static_cast<float>(count) / static_cast<float>(sample_rate))
                          : 10.0f;
    wave_accum_ms += frame_ms;
    wave_peak_db = std::max(wave_peak_db, res.rms_db);
    if (wave_accum_ms >= 16.0f) {
      telemetry.push_waveform_sample(wave_peak_db);
      wave_accum_ms = 0.0f;
      wave_peak_db = -96.0f;
    }

    if (auto cal = vad.consume_calibration_result(); cal.has_value() && cal->completed) {
      AcquireSRWLockExclusive(&handoff_lock);
      pending_cal_result = *cal;
      has_pending_cal_result = true;
      ReleaseSRWLockExclusive(&handoff_lock);
      post_dispatch(kMsgCalibrationDone);
    }

    // Detect Escape-cancelled key capture cleanly without racing normal key capture delivery.
    if (capture_target.load(std::memory_order_relaxed) != static_cast<int>(CaptureTarget::None) &&
        !key_controller.is_capturing_key()) {
      const uint64_t first_seen = capture_clear_seen_ms.load(std::memory_order_relaxed);
      if (first_seen == 0) {
        capture_clear_seen_ms.store(now_ms, std::memory_order_relaxed);
      } else if (now_ms >= first_seen + 150u) {
        capture_clear_seen_ms.store(0, std::memory_order_relaxed);
        post_dispatch(kMsgCaptureCancelledCheck);
      }
    } else {
      capture_clear_seen_ms.store(0, std::memory_order_relaxed);
    }

    key_controller.set_voice_active(res.gate_open, now_ms);
  }

  void start_key_capture_on_ui_thread(CaptureTarget target) {
    capture_target.store(static_cast<int>(target), std::memory_order_release);
    capture_clear_seen_ms.store(0, std::memory_order_relaxed);
    app_window.notify_key_capture_state(target == CaptureTarget::Ptt,
                                        target == CaptureTarget::Mute);
    if (target == CaptureTarget::Ptt) {
      app_window.set_status_toast(L"Press any key or mouse button for PTT (Esc to cancel)");
    } else {
      app_window.set_status_toast(L"Press any key or mouse button for Mute Toggle (Esc to cancel)");
    }
    key_controller.begin_key_capture([this, target](uint32_t vk) {
      post_dispatch(kMsgKeyCaptured, static_cast<WPARAM>(target), static_cast<LPARAM>(vk));
    });
  }

  void cycle_audio_device_on_ui_thread() {
    const auto devices = WasapiCapture::enumerate_capture_devices();
    std::vector<std::pair<std::wstring, std::wstring>> choices;
    choices.emplace_back(L"", L"System Default");
    for (const auto& dev : devices) {
      choices.emplace_back(dev.id, dev.friendly_name);
    }

    size_t current_idx = 0;
    for (size_t i = 0; i < choices.size(); ++i) {
      if (choices[i].first == config.audio_device_id) {
        current_idx = i;
        break;
      }
    }
    const size_t next_idx = (current_idx + 1) % choices.size();

    AppConfig next = config;
    next.audio_device_id = choices[next_idx].first;
    apply_new_config_on_ui_thread(next);
    app_window.sync_config(config);
    app_window.set_status_toast(L"Input device: " + choices[next_idx].second);
  }

  LRESULT handle_dispatch_message(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
      case kMsgSyncHud:
        sync_hud_on_ui_thread();
        return 0;

      case kMsgShowStudio:
        app_window.show_studio();
        return 0;

      case kMsgToggleMute:
        key_controller.toggle_muted(/*fire_callback=*/true);
        return 0;

      case kMsgCalibrationDone: {
        CalibrationResult cal{};
        bool ready = false;
        AcquireSRWLockExclusive(&handoff_lock);
        if (has_pending_cal_result) {
          cal = pending_cal_result;
          has_pending_cal_result = false;
          ready = true;
        }
        ReleaseSRWLockExclusive(&handoff_lock);
        if (ready && cal.completed) {
          AppConfig next = config;
          next.open_threshold_db = cal.open_threshold_db;
          next.close_threshold_db = cal.close_threshold_db;
          apply_new_config_on_ui_thread(next);
          app_window.sync_config(config);

          wchar_t toast[128]{};
          std::swprintf(toast, 128, L"Calibrated: Open %.0f dB / Close %.0f dB",
                        config.open_threshold_db, config.close_threshold_db);
          app_window.set_status_toast(toast);
        }
        return 0;
      }

      case kMsgKeyCaptured: {
        const auto target = static_cast<CaptureTarget>(wp);
        const auto vk = static_cast<uint32_t>(lp);
        capture_target.store(static_cast<int>(CaptureTarget::None), std::memory_order_release);
        capture_clear_seen_ms.store(0, std::memory_order_relaxed);
        app_window.notify_key_capture_state(false, false);

        if (vk != 0) {
          AppConfig next = config;
          if (target == CaptureTarget::Ptt) {
            next.ptt_vk = vk;
          } else if (target == CaptureTarget::Mute) {
            next.mute_vk = vk;
          }
          apply_new_config_on_ui_thread(next);
          app_window.sync_config(config);

          const std::wstring key_name = utf8_to_wide(vk_to_display_name(vk));
          if (target == CaptureTarget::Ptt) {
            app_window.set_status_toast(L"Game PTT key set to " + key_name);
          } else {
            app_window.set_status_toast(L"Mute toggle key set to " + key_name);
          }
        }
        return 0;
      }

      case kMsgCaptureCancelledCheck: {
        if (capture_target.load(std::memory_order_acquire) !=
                static_cast<int>(CaptureTarget::None) &&
            !key_controller.is_capturing_key()) {
          capture_target.store(static_cast<int>(CaptureTarget::None), std::memory_order_release);
          app_window.notify_key_capture_state(false, false);
          app_window.set_status_toast(L"Key capture cancelled");
        }
        return 0;
      }

      case kMsgBindDone: {
        const std::wstring key_name = utf8_to_wide(vk_to_display_name(config.ptt_vk));
        app_window.set_status_toast(L"Sent " + key_name + L" to bind in game");
        return 0;
      }

      case kMsgAddGameDone: {
        std::wstring added;
        AcquireSRWLockExclusive(&handoff_lock);
        added = std::move(pending_added_game);
        pending_added_game.clear();
        ReleaseSRWLockExclusive(&handoff_lock);

        const std::wstring lower = to_lower_copy(added);
        if (lower.empty()) {
          app_window.set_status_toast(L"Could not detect focused game executable");
          return 0;
        }

        if (lower == L"open-mic.exe") {
          app_window.set_status_toast(
              L"Stayed on OpenMic Studio \u2014 focus your game window during the 3s countdown");
          return 0;
        }

        if (KeyController::exe_matches_target_list(lower, config.target_games)) {
          app_window.set_status_toast(lower + L" is already in Target Games");
          return 0;
        }

        AppConfig next = config;
        next.target_games.push_back(lower);
        apply_new_config_on_ui_thread(next);
        app_window.sync_config(config);
        app_window.set_status_toast(L"Added " + lower + L" to Target Games");
        return 0;
      }

      case kMsgQuitApp:
        PostQuitMessage(0);
        return 0;

      case kMsgReconcilePower:
        if (runtime_ready) {
          reconcile_power_state_on_ui_thread(wp != 0);
        }
        return 0;

      case WM_TIMER:
        if (wp == kTimerPostBootTrim) {
          KillTimer(hwnd, kTimerPostBootTrim);
          if (app_window.hwnd() == nullptr || IsWindowVisible(app_window.hwnd()) == FALSE) {
            trim_process_working_set();
          }
          return 0;
        }
        if (wp == kTimerForegroundScopeCheck) {
          key_controller.refresh_foreground_window();
          update_foreground_poll_timer();
          return 0;
        }
        if (wp == kTimerStandbyGrace) {
          KillTimer(hwnd, kTimerStandbyGrace);
          standby_grace_armed = false;
          if (runtime_ready) {
            reconcile_power_state_on_ui_thread(/*allow_grace_on_sleep=*/false);
          }
          return 0;
        }
        return DefWindowProcW(hwnd, msg, wp, lp);

      case WM_QUERYENDSESSION:
        return TRUE;

      case WM_ENDSESSION:
        if (wp != 0) {
          key_controller.force_release_ptt();
          PostQuitMessage(0);
        }
        return 0;

      default:
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
  }

  static LRESULT CALLBACK dispatch_wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    AppRuntime* self = nullptr;
    if (msg == WM_NCCREATE) {
      auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
      self = static_cast<AppRuntime*>(cs->lpCreateParams);
      SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    } else {
      self = reinterpret_cast<AppRuntime*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    if (self != nullptr) {
      return self->handle_dispatch_message(hwnd, msg, wp, lp);
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
  }

  bool create_dispatch_window() {
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(WNDCLASSEXW);
    if (!GetClassInfoExW(hinst, kDispatchClassName, &wc)) {
      wc = {};
      wc.cbSize = sizeof(WNDCLASSEXW);
      wc.lpfnWndProc = dispatch_wnd_proc;
      wc.hInstance = hinst;
      wc.lpszClassName = kDispatchClassName;
      if (RegisterClassExW(&wc) == 0 && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        return false;
      }
    }
    // Hidden zero-size WS_POPUP receives both WM_APP posts and WM_ENDSESSION cleanly.
    dispatch_hwnd =
        CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, kDispatchClassName, L"OpenMicDispatch",
                        WS_POPUP, 0, 0, 0, 0, nullptr, nullptr, hinst, this);
    return dispatch_hwnd != nullptr;
  }

  void start_ipc_thread() {
    ipc_thread = std::thread([this]() {
      HANDLE handles[4] = {ipc_stop_event, show_event, toggle_mute_event, quit_event};
      for (;;) {
        const DWORD wait_res = WaitForMultipleObjects(4, handles, FALSE, INFINITE);
        if (wait_res == WAIT_OBJECT_0) {
          break;
        }
        if (wait_res == WAIT_OBJECT_0 + 1) {
          post_dispatch(kMsgShowStudio);
        } else if (wait_res == WAIT_OBJECT_0 + 2) {
          post_dispatch(kMsgToggleMute);
        } else if (wait_res == WAIT_OBJECT_0 + 3) {
          post_dispatch(kMsgQuitApp);
          break;
        } else {
          break;
        }
      }
    });
  }

  void shutdown() {
    if (ipc_stop_event != nullptr) {
      SetEvent(ipc_stop_event);
    }
    if (ipc_thread.joinable()) {
      ipc_thread.join();
    }

    runtime_ready = false;
    audio_capture.stop();
    mic_capturing = false;
    key_controller.force_release_ptt();
    key_controller.stop_hooks();
    g_live_key_controller.store(nullptr, std::memory_order_release);

    sound_player.set_keep_warm(false);
    sound_player.set_standby(true);
    hud_overlay.destroy();
    app_window.destroy();

    if (dispatch_hwnd != nullptr) {
      KillTimer(dispatch_hwnd, kTimerStandbyGrace);
      KillTimer(dispatch_hwnd, kTimerForegroundScopeCheck);
      KillTimer(dispatch_hwnd, kTimerPostBootTrim);
      DestroyWindow(dispatch_hwnd);
      dispatch_hwnd = nullptr;
    }

    if (ipc_stop_event != nullptr) {
      CloseHandle(ipc_stop_event);
      ipc_stop_event = nullptr;
    }
    if (quit_event != nullptr) {
      CloseHandle(quit_event);
      quit_event = nullptr;
    }
    if (toggle_mute_event != nullptr) {
      CloseHandle(toggle_mute_event);
      toggle_mute_event = nullptr;
    }
    if (show_event != nullptr) {
      CloseHandle(show_event);
      show_event = nullptr;
    }
    if (instance_mutex != nullptr) {
      CloseHandle(instance_mutex);
      instance_mutex = nullptr;
    }
  }
};

int run_gui(HINSTANCE hinst, bool cli_minimized) {
  auto runtime = std::make_unique<AppRuntime>();
  runtime->hinst = (hinst != nullptr) ? hinst : GetModuleHandleW(nullptr);

  // Single-instance check.
  runtime->instance_mutex = CreateMutexW(nullptr, FALSE, kInstanceMutexName);
  if (runtime->instance_mutex != nullptr && GetLastError() == ERROR_ALREADY_EXISTS) {
    HANDLE existing_show = OpenEventW(EVENT_MODIFY_STATE, FALSE, kShowWindowEventName);
    if (existing_show != nullptr) {
      SetEvent(existing_show);
      CloseHandle(existing_show);
    }
    CloseHandle(runtime->instance_mutex);
    runtime->instance_mutex = nullptr;
    return 0;
  }

  runtime->show_event = CreateEventW(nullptr, FALSE, FALSE, kShowWindowEventName);
  runtime->toggle_mute_event = CreateEventW(nullptr, FALSE, FALSE, kToggleMuteEventName);
  runtime->quit_event = CreateEventW(nullptr, FALSE, FALSE, kQuitAppEventName);
  runtime->ipc_stop_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);

  if (!runtime->create_dispatch_window()) {
    runtime->shutdown();
    return 1;
  }

  runtime->exe_path = get_current_exe_path();
  runtime->config_path = resolve_config_path();
  runtime->config = load_config_file(runtime->config_path);
  clamp_config(runtime->config);
  runtime->config.launch_at_startup = is_windows_startup_enabled();
  if (runtime->config.launch_at_startup && !runtime->exe_path.empty()) {
    set_windows_startup_enabled(true, runtime->exe_path);
  }

  // Initialize subsystems before starting capture/hooks.
  runtime->vad.set_params(vad_params_from_config(runtime->config));
  runtime->ptt_click_cue_enabled.store(runtime->config.ptt_click_cue, std::memory_order_release);
  runtime->sound_player.configure(runtime->config.cue_volume_pct, runtime->config.ptt_click_cue,
                                  runtime->config.custom_mute_wav,
                                  runtime->config.custom_unmute_wav);
  runtime->key_controller.apply_config(runtime->config);

  g_live_key_controller.store(&runtime->key_controller, std::memory_order_release);
  std::atexit(atexit_force_release_ptt);

  runtime->hud_overlay.create(runtime->hinst);

  AppCallbacks callbacks;
  callbacks.on_config_changed = [rt = runtime.get()](const AppConfig& next) {
    rt->apply_new_config_on_ui_thread(next);
  };
  callbacks.on_toggle_mute = [rt = runtime.get()]() {
    rt->key_controller.toggle_muted(/*fire_callback=*/true);
  };
  callbacks.on_start_calibrate = [rt = runtime.get()]() {
    rt->vad_cal_request.store(true, std::memory_order_release);
    rt->telemetry.calibrating.store(true, std::memory_order_release);
    rt->telemetry.calibration_progress.store(0.0f, std::memory_order_release);
    rt->app_window.set_status_toast(L"Stay quiet for 3 seconds to calibrate ambient noise...");
  };
  callbacks.on_test_sound = [rt = runtime.get()]() {
    const bool muted = rt->telemetry.muted.load(std::memory_order_acquire);
    rt->sound_player.play(muted ? CueType::Mute : CueType::Unmute);
    rt->app_window.set_status_toast(L"Played audio cue preview");
  };
  callbacks.on_bind_ptt_key = [rt = runtime.get()]() {
    rt->start_key_capture_on_ui_thread(CaptureTarget::Ptt);
  };
  callbacks.on_bind_mute_key = [rt = runtime.get()]() {
    rt->start_key_capture_on_ui_thread(CaptureTarget::Mute);
  };
  callbacks.on_bind_in_game = [rt = runtime.get()]() {
    rt->app_window.set_status_toast(L"Switch to your game's Push-to-Talk bind dialog...");
    rt->key_controller.trigger_bind_helper_countdown(
        3,
        [rt](int rem) { rt->telemetry.bind_countdown_sec.store(rem, std::memory_order_release); },
        [rt]() {
          rt->telemetry.bind_countdown_sec.store(0, std::memory_order_release);
          rt->post_dispatch(kMsgBindDone);
        });
  };
  callbacks.on_add_focused_game = [rt = runtime.get()]() {
    rt->app_window.set_status_toast(L"Click your game window within 3 seconds...");
    rt->key_controller.trigger_add_focused_game_countdown(
        3,
        [rt](int rem) {
          rt->telemetry.add_game_countdown_sec.store(rem, std::memory_order_release);
        },
        [rt](const std::wstring& exe_name) {
          rt->telemetry.add_game_countdown_sec.store(0, std::memory_order_release);
          AcquireSRWLockExclusive(&rt->handoff_lock);
          rt->pending_added_game = exe_name;
          ReleaseSRWLockExclusive(&rt->handoff_lock);
          rt->post_dispatch(kMsgAddGameDone);
        });
  };
  callbacks.on_cycle_device = [rt = runtime.get()]() { rt->cycle_audio_device_on_ui_thread(); };
  callbacks.on_studio_visibility_changed = [rt = runtime.get()](bool vis) {
    rt->studio_active_on_screen = vis;
    if (rt->runtime_ready) {
      rt->reconcile_power_state_on_ui_thread(/*allow_grace_on_sleep=*/false);
    }
  };
  callbacks.on_quit = [rt = runtime.get()]() { rt->post_dispatch(kMsgQuitApp); };

  const bool start_minimized = cli_minimized || runtime->config.start_minimized;
  runtime->studio_active_on_screen = !start_minimized;
  runtime->telemetry.mic_standby.store(
      start_minimized && runtime->config.focus_scope != FocusScope::Global,
      std::memory_order_release);
  if (!runtime->app_window.create(runtime->hinst, runtime->config, runtime->telemetry,
                                  std::move(callbacks), start_minimized)) {
    runtime->shutdown();
    return 1;
  }

  runtime->key_controller.set_callbacks(
      [rt = runtime.get()](bool now_muted) {
        rt->telemetry.muted.store(now_muted, std::memory_order_release);
        rt->sound_player.play(now_muted ? CueType::Mute : CueType::Unmute);
        rt->app_window.update_tray_state(now_muted,
                                         rt->telemetry.transmitting.load(std::memory_order_relaxed),
                                         rt->telemetry.mic_standby.load(std::memory_order_relaxed));
        rt->post_dispatch(kMsgSyncHud);
      },
      [rt = runtime.get()](bool now_transmitting) {
        rt->telemetry.transmitting.store(now_transmitting, std::memory_order_release);
        if (rt->ptt_click_cue_enabled.load(std::memory_order_relaxed)) {
          rt->sound_player.play(now_transmitting ? CueType::PttOpen : CueType::PttClose);
        }
        rt->app_window.update_tray_state(rt->telemetry.muted.load(std::memory_order_relaxed),
                                         now_transmitting,
                                         rt->telemetry.mic_standby.load(std::memory_order_relaxed));
        rt->post_dispatch(kMsgSyncHud);
      },
      [rt = runtime.get()](bool scope_ok, const std::wstring& exe_name) {
        rt->telemetry.set_focused_exe_name(exe_name);
        rt->telemetry.scope_active.store(scope_ok, std::memory_order_release);
        rt->telemetry.focused_fullscreen.store(rt->key_controller.is_fullscreen_focused(),
                                               std::memory_order_release);
        rt->post_dispatch(kMsgReconcilePower, 1);
        rt->post_dispatch(kMsgSyncHud);
      });

  // Synchronously inspect the initial foreground window before installing hooks so standby boot
  // avoids installing WH_KEYBOARD_LL or starting WASAPI capture when idle on the desktop.
  runtime->key_controller.refresh_foreground_window();
  runtime->key_controller.start_hooks();
  runtime->runtime_ready = true;
  runtime->sync_hud_on_ui_thread();
  runtime->reconcile_power_state_on_ui_thread(/*allow_grace_on_sleep=*/false);

  runtime->start_ipc_thread();

  if (start_minimized) {
    trim_process_working_set();
    SetTimer(runtime->dispatch_hwnd, kTimerPostBootTrim, 750, nullptr);
  }

  MSG msg{};
  while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
    TranslateMessage(&msg);
    DispatchMessageW(&msg);
  }

  runtime->shutdown();
  return static_cast<int>(msg.wParam);
}

}  // namespace
}  // namespace openmic

int WINAPI wWinMain(HINSTANCE hInstance, HINSTANCE /*hPrevInstance*/, PWSTR /*lpCmdLine*/,
                    int /*nCmdShow*/) {
  int argc = 0;
  LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);

  bool minimized = false;
  bool toggle_mute = false;
  bool quit_app = false;
  bool show_version = false;
  bool show_help = false;
  bool self_test = false;
  bool render_preview = false;
  std::wstring preview_dir;

  if (argv != nullptr) {
    for (int i = 1; i < argc; ++i) {
      const std::wstring_view arg(argv[i]);
      if (arg == L"--minimized" || arg == L"--tray") {
        minimized = true;
      } else if (arg == L"--toggle-mute") {
        toggle_mute = true;
      } else if (arg == L"--quit" || arg == L"--exit") {
        quit_app = true;
      } else if (arg == L"--version" || arg == L"-v") {
        show_version = true;
      } else if (arg == L"--help" || arg == L"-h" || arg == L"/?") {
        show_help = true;
      } else if (arg == L"--self-test") {
        self_test = true;
      } else if (arg == L"--render-preview") {
        render_preview = true;
        if (i + 1 < argc) {
          preview_dir = argv[++i];
        }
      }
    }
    LocalFree(argv);
  }

  if (show_help) {
    const std::string help =
        std::string("OpenMic ") + openmic::kOpenMicVersion +
        " - Voice-Activated Push-to-Talk for Competitive Games\n\n"
        "Usage: open-mic.exe [options]\n\n"
        "Options:\n"
        "  --minimized, --tray       Start hidden in the system tray\n"
        "  --toggle-mute             Toggle mute on the running OpenMic instance\n"
        "  --quit, --exit            Gracefully close any running OpenMic instance\n"
        "  --self-test               Run headless VAD/audio/UI benchmark and exit\n"
        "  --render-preview <dir>    Render Studio & HUD preview PNGs to <dir>\n"
        "  --version, -v             Print version and exit\n"
        "  --help, -h, /?            Show this help message and exit\n";
    openmic::write_stdout(help);
    return 0;
  }

  if (show_version) {
    const std::string ver = std::string("OpenMic ") + openmic::kOpenMicVersion + "\n";
    openmic::write_stdout(ver);
    return 0;
  }

  if (quit_app) {
    HANDLE ev = OpenEventW(EVENT_MODIFY_STATE, FALSE, openmic::kQuitAppEventName);
    if (ev != nullptr) {
      SetEvent(ev);
      CloseHandle(ev);
    }
    return 0;
  }

  if (toggle_mute) {
    HANDLE ev = OpenEventW(EVENT_MODIFY_STATE, FALSE, openmic::kToggleMuteEventName);
    if (ev == nullptr) {
      return 1;
    }
    const BOOL ok = SetEvent(ev);
    CloseHandle(ev);
    return (ok != FALSE) ? 0 : 1;
  }

  if (render_preview) {
    if (preview_dir.empty()) {
      return 1;
    }
    return openmic::run_render_preview(preview_dir);
  }

  if (self_test) {
    return openmic::run_self_test();
  }

  return openmic::run_gui(hInstance, minimized);
}
