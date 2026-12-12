#include "openmic/vad.h"

namespace openmic {

VadProcessor::VadProcessor() = default;

void VadProcessor::set_params(const VadParams& params) { params_ = params; }

VadParams VadProcessor::params() const { return params_; }

void VadProcessor::reset() {
  hpf_z1_ = 0.0f;
  hpf_z2_ = 0.0f;
  lp_state_ = 0.0f;
  mid_lp_state_ = 0.0f;
  prev_filtered_sample_ = 0.0f;
  prev_rms_db_ = -96.0f;
  noise_floor_db_ = -65.0f;
  noise_floor_initialized_ = false;
  gate_open_ = false;
  max_hold_tripped_ = false;
  onset_ms_ = 0.0f;
  hold_remaining_ms_ = 0.0f;
  open_duration_ms_ = 0.0f;
  silence_duration_ms_ = 0.0f;
  smooth_confidence_ = 0.0f;
  click_reject_cooldown_ms_ = 0.0f;
  calibrating_ = false;
  cal_elapsed_ms_ = 0.0f;
  cal_sample_count_ = 0;
  cal_result_.reset();
}

void VadProcessor::begin_calibration(int duration_ms) {
  calibrating_ = true;
  cal_target_ms_ = static_cast<float>(duration_ms > 0 ? duration_ms : 3000);
  cal_elapsed_ms_ = 0.0f;
  cal_sample_count_ = 0;
  cal_result_.reset();
}

bool VadProcessor::is_calibrating() const { return calibrating_; }

float VadProcessor::calibration_progress() const {
  if (!calibrating_ || cal_target_ms_ <= 0.0f) {
    return 0.0f;
  }
  const float p = cal_elapsed_ms_ / cal_target_ms_;
  return p > 1.0f ? 1.0f : (p < 0.0f ? 0.0f : p);
}

std::optional<CalibrationResult> VadProcessor::consume_calibration_result() {
  auto result = cal_result_;
  cal_result_.reset();
  return result;
}

VadFrameResult VadProcessor::process(const float* /*mono_samples*/, size_t /*count*/,
                                     uint32_t /*sample_rate*/) {
  return {};
}

}  // namespace openmic
