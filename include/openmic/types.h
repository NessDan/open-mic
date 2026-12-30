#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string>

namespace openmic {

enum class VadMode : int {
  SmartVoice = 0,
  RawDbGate = 1,
};

enum class ChannelMode : int {
  AutoMax = 0,
  LeftCh1 = 1,
  RightCh2 = 2,
};

enum class FocusScope : int {
  Global = 0,
  TargetGamesOnly = 1,
  Fullscreen = 2,
};

enum class HudMode : int {
  Off = 0,
  MutedOnly = 1,
  Always = 2,
};

enum class HudCorner : int {
  TopLeft = 0,
  TopRight = 1,
  BottomLeft = 2,
  BottomRight = 3,
};

struct AudioDeviceInfo {
  std::wstring id;
  std::wstring friendly_name;
  bool is_default = false;
};

struct SharedTelemetry {
  static constexpr size_t kWaveformSize = 240;

  std::atomic<float> current_db{-96.0f};
  std::atomic<float> peak_db{-96.0f};
  std::atomic<float> noise_floor_db{-72.0f};
  std::atomic<float> voice_confidence{0.0f};
  std::atomic<bool> transmitting{false};
  std::atomic<bool> muted{false};
  std::atomic<bool> cough_muted{false};
  std::atomic<bool> chat_paused{false};
  std::atomic<bool> calibrating{false};
  std::atomic<float> calibration_progress{0.0f};
  std::atomic<uint64_t> click_rejected_until_ms{0};
  std::atomic<bool> device_connected{false};
  std::atomic<bool> mic_standby{false};
  std::atomic<bool> scope_active{false};
  std::atomic<bool> focused_fullscreen{false};
  std::atomic<int> bind_countdown_sec{0};
  std::atomic<int> add_game_countdown_sec{0};

  std::array<std::atomic<float>, kWaveformSize> waveform_db;
  std::atomic<uint32_t> waveform_write_idx{0};

  SharedTelemetry() {
    for (auto& sample : waveform_db) {
      sample.store(-96.0f, std::memory_order_relaxed);
    }
  }

  SharedTelemetry(const SharedTelemetry&) = delete;
  SharedTelemetry& operator=(const SharedTelemetry&) = delete;

  void push_waveform_sample(float db) noexcept {
    const uint32_t idx =
        waveform_write_idx.load(std::memory_order_relaxed) % static_cast<uint32_t>(kWaveformSize);
    waveform_db[idx].store(db, std::memory_order_relaxed);
    waveform_write_idx.store((idx + 1u) % static_cast<uint32_t>(kWaveformSize),
                             std::memory_order_release);
  }

  void copy_waveform(std::array<float, kWaveformSize>& out_samples,
                     uint32_t& out_write_idx) const noexcept {
    out_write_idx =
        waveform_write_idx.load(std::memory_order_acquire) % static_cast<uint32_t>(kWaveformSize);
    for (size_t i = 0; i < kWaveformSize; ++i) {
      out_samples[i] = waveform_db[i].load(std::memory_order_relaxed);
    }
  }

  void reset_live_meters() noexcept {
    current_db.store(-96.0f, std::memory_order_relaxed);
    peak_db.store(-96.0f, std::memory_order_relaxed);
    voice_confidence.store(0.0f, std::memory_order_relaxed);
    calibrating.store(false, std::memory_order_relaxed);
    calibration_progress.store(0.0f, std::memory_order_relaxed);
    click_rejected_until_ms.store(0, std::memory_order_relaxed);
    device_connected.store(false, std::memory_order_release);
    for (auto& sample : waveform_db) {
      sample.store(-96.0f, std::memory_order_relaxed);
    }
    waveform_write_idx.store(0, std::memory_order_release);
  }

  void set_active_device_name(const std::wstring& name) {
    AcquireSRWLockExclusive(&string_lock_);
    active_device_name_ = name;
    ReleaseSRWLockExclusive(&string_lock_);
  }

  std::wstring get_active_device_name() const {
    AcquireSRWLockShared(&string_lock_);
    std::wstring copy = active_device_name_;
    ReleaseSRWLockShared(&string_lock_);
    return copy;
  }

  void set_focused_exe_name(const std::wstring& name) {
    AcquireSRWLockExclusive(&string_lock_);
    focused_exe_name_ = name;
    ReleaseSRWLockExclusive(&string_lock_);
  }

  std::wstring get_focused_exe_name() const {
    AcquireSRWLockShared(&string_lock_);
    std::wstring copy = focused_exe_name_;
    ReleaseSRWLockShared(&string_lock_);
    return copy;
  }

 private:
  mutable SRWLOCK string_lock_ = SRWLOCK_INIT;
  std::wstring active_device_name_;
  std::wstring focused_exe_name_;
};

}  // namespace openmic
