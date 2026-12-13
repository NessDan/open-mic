#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>

#include "openmic/types.h"

namespace openmic {

struct VadParams {
  VadMode mode = VadMode::SmartVoice;
  float open_threshold_db = -36.0f;
  float close_threshold_db = -42.0f;
  int hold_ms = 280;
  int attack_confirm_ms = 15;
  int max_hold_sec = 30;
};

struct VadFrameResult {
  float rms_db = -96.0f;
  float peak_db = -96.0f;
  float noise_floor_db = -72.0f;
  float voice_confidence = 0.0f;
  bool voice_detected = false;
  bool gate_open = false;
  bool click_rejected = false;
};

struct CalibrationResult {
  bool completed = false;
  float open_threshold_db = -36.0f;
  float close_threshold_db = -42.0f;
  float ambient_p95_db = -60.0f;
};

class VadProcessor {
 public:
  VadProcessor();

  void set_params(const VadParams& params);
  VadParams params() const;
  void reset();

  void begin_calibration(int duration_ms = 3000);
  bool is_calibrating() const;
  float calibration_progress() const;
  std::optional<CalibrationResult> consume_calibration_result();

  VadFrameResult process(const float* mono_samples, size_t count, uint32_t sample_rate);

 private:
  static constexpr size_t kMaxCalSamples = 512;

  VadParams params_{};
  uint32_t last_sample_rate_ = 0;

  // Biquad high-pass filter coefficients and Direct Form II Transposed state.
  float hpf_b0_ = 1.0f;
  float hpf_b1_ = 0.0f;
  float hpf_b2_ = 0.0f;
  float hpf_a1_ = 0.0f;
  float hpf_a2_ = 0.0f;
  float hpf_z1_ = 0.0f;
  float hpf_z2_ = 0.0f;

  // 1-pole low-pass filters for voice-band vs high-frequency click discrimination.
  float lp_alpha_ = 0.0f;
  float lp_state_ = 0.0f;
  float mid_lp_alpha_ = 0.0f;
  float mid_lp_state_ = 0.0f;

  // Frame-to-frame zero-crossing and envelope continuity state.
  float prev_filtered_sample_ = 0.0f;
  float prev_rms_db_ = -96.0f;

  // Adaptive background noise floor estimator.
  float noise_floor_db_ = -65.0f;
  bool noise_floor_initialized_ = false;
  float cached_alpha_frame_ms_ = -1.0f;
  float cached_alpha_down_ = 0.05f;
  float cached_alpha_up_ = 0.0008f;

  // Gate state and timers (milliseconds).
  bool gate_open_ = false;
  bool max_hold_tripped_ = false;
  float onset_ms_ = 0.0f;
  float hold_remaining_ms_ = 0.0f;
  float open_duration_ms_ = 0.0f;
  float silence_duration_ms_ = 0.0f;
  float smooth_confidence_ = 0.0f;
  float click_reject_cooldown_ms_ = 0.0f;

  // Fixed-size zero-allocation ambient calibration buffer.
  bool calibrating_ = false;
  float cal_target_ms_ = 3000.0f;
  float cal_elapsed_ms_ = 0.0f;
  std::array<float, kMaxCalSamples> cal_samples_{};
  size_t cal_sample_count_ = 0;
  std::optional<CalibrationResult> cal_result_;
};

}  // namespace openmic
