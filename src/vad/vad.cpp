#include "openmic/vad.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace openmic {
namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr float kMinDb = -96.0f;
constexpr float kMaxDb = 0.0f;
constexpr float kNoiseFloorMinDb = -85.0f;
constexpr float kNoiseFloorMaxDb = -25.0f;
constexpr float kDenormalThreshold = 1e-20f;
constexpr float kVoiceConfidenceThreshold = 0.38f;
constexpr float kMaxVoiceCrestFactor = 5.0f;
constexpr float kMaxHoldResetSilenceMs = 150.0f;

inline float clamp_f(float value, float lo, float hi) noexcept {
  return value < lo ? lo : (value > hi ? hi : value);
}

inline float flush_denormal(float value) noexcept {
  return (std::fabs(value) < kDenormalThreshold || !std::isfinite(value)) ? 0.0f : value;
}

inline float sanitize_float(float raw_x) noexcept {
  uint32_t bits = 0;
  std::memcpy(&bits, &raw_x, sizeof(bits));
  return ((bits & 0x7F800000u) != 0x7F800000u) ? raw_x : 0.0f;
}

inline float linear_to_db(float amplitude) noexcept {
  const float safe_amp = amplitude > 1e-5f ? amplitude : 1e-5f;
  return clamp_f(20.0f * std::log10(safe_amp), kMinDb, kMaxDb);
}

inline float one_pole_alpha(double cutoff_hz, double sample_rate) noexcept {
  const double clamped_fc = std::min(cutoff_hz, 0.45 * sample_rate);
  const double alpha = 1.0 - std::exp(-2.0 * kPi * clamped_fc / sample_rate);
  return clamp_f(static_cast<float>(alpha), 0.0f, 1.0f);
}

inline float scale_alpha_for_frame(float base_alpha_10ms, float frame_ms) noexcept {
  if (frame_ms <= 0.0f) {
    return 0.0f;
  }
  const double scaled = 1.0 - std::pow(1.0 - static_cast<double>(base_alpha_10ms),
                                       static_cast<double>(frame_ms) / 10.0);
  return clamp_f(static_cast<float>(scaled), 0.0f, 1.0f);
}

}  // namespace

VadProcessor::VadProcessor() = default;

void VadProcessor::set_params(const VadParams& params) { params_ = params; }

VadParams VadProcessor::params() const { return params_; }

void VadProcessor::reset() {
  hpf_z1_ = 0.0f;
  hpf_z2_ = 0.0f;
  lp_state_ = 0.0f;
  mid_lp_state_ = 0.0f;
  prev_filtered_sample_ = 0.0f;
  prev_rms_db_ = kMinDb;
  noise_floor_db_ = -65.0f;
  noise_floor_initialized_ = false;
  cached_alpha_frame_ms_ = -1.0f;
  cached_alpha_down_ = 0.05f;
  cached_alpha_up_ = 0.0008f;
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
  return clamp_f(cal_elapsed_ms_ / cal_target_ms_, 0.0f, 1.0f);
}

std::optional<CalibrationResult> VadProcessor::consume_calibration_result() {
  auto result = cal_result_;
  cal_result_.reset();
  return result;
}

VadFrameResult VadProcessor::process(const float* mono_samples, size_t count,
                                     uint32_t sample_rate) {
  VadFrameResult result;
  result.noise_floor_db = noise_floor_db_;
  result.voice_confidence = smooth_confidence_;
  result.gate_open = gate_open_;

  if (mono_samples == nullptr || count == 0 || sample_rate == 0) {
    return result;
  }

  // Recompute IIR filter coefficients only when the sample rate changes.
  if (sample_rate != last_sample_rate_) {
    const double fs = static_cast<double>(sample_rate);
    const double fc = std::min(80.0, 0.45 * fs);
    const double omega = 2.0 * kPi * fc / fs;
    const double cos_w = std::cos(omega);
    const double sin_w = std::sin(omega);
    const double q = 0.70710678118654752440;  // 1 / sqrt(2) Butterworth Q
    const double alpha = sin_w / (2.0 * q);

    const double b0 = (1.0 + cos_w) * 0.5;
    const double b1 = -(1.0 + cos_w);
    const double b2 = (1.0 + cos_w) * 0.5;
    const double a0 = 1.0 + alpha;
    const double a1 = -2.0 * cos_w;
    const double a2 = 1.0 - alpha;

    hpf_b0_ = static_cast<float>(b0 / a0);
    hpf_b1_ = static_cast<float>(b1 / a0);
    hpf_b2_ = static_cast<float>(b2 / a0);
    hpf_a1_ = static_cast<float>(a1 / a0);
    hpf_a2_ = static_cast<float>(a2 / a0);

    lp_alpha_ = one_pole_alpha(3200.0, fs);
    mid_lp_alpha_ = one_pole_alpha(1200.0, fs);

    hpf_z1_ = 0.0f;
    hpf_z2_ = 0.0f;
    lp_state_ = 0.0f;
    mid_lp_state_ = 0.0f;
    prev_filtered_sample_ = 0.0f;
    last_sample_rate_ = sample_rate;
  }

  const float frame_ms = 1000.0f * static_cast<float>(count) / static_cast<float>(sample_rate);
  if (std::fabs(frame_ms - cached_alpha_frame_ms_) > 1e-4f) {
    cached_alpha_frame_ms_ = frame_ms;
    cached_alpha_down_ = scale_alpha_for_frame(0.05f, frame_ms);
    cached_alpha_up_ = scale_alpha_for_frame(0.0008f, frame_ms);
  }
  if (click_reject_cooldown_ms_ > 0.0f) {
    click_reject_cooldown_ms_ = std::max(0.0f, click_reject_cooldown_ms_ - frame_ms);
  }

  // Zero-allocation single-pass DSP feature extraction.
  float raw_sum_sq = 0.0f;
  float sum_sq = 0.0f;
  float low_band_energy = 0.0f;
  float high_band_energy = 0.0f;
  float core_band_energy = 0.0f;
  float peak = 0.0f;
  uint32_t zero_crossings = 0;

  // Fast-path digital silence once IIR filter states have settled to zero.
  bool all_zero_settled = false;
  if (std::fabs(hpf_z1_) + std::fabs(hpf_z2_) + std::fabs(lp_state_) + std::fabs(mid_lp_state_) +
          std::fabs(prev_filtered_sample_) <
      1e-12f) {
    all_zero_settled = true;
    for (size_t i = 0; i < count; ++i) {
      if (mono_samples[i] != 0.0f) {
        all_zero_settled = false;
        break;
      }
    }
  }

  if (!all_zero_settled) {
    float z1 = hpf_z1_;
    float z2 = hpf_z2_;
    float lp = lp_state_;
    float mid_lp = mid_lp_state_;
    float prev_y = prev_filtered_sample_;

    const float b0 = hpf_b0_;
    const float b1 = hpf_b1_;
    const float b2 = hpf_b2_;
    const float a1 = hpf_a1_;
    const float a2 = hpf_a2_;
    const float lp_a = lp_alpha_;
    const float mid_a = mid_lp_alpha_;

    for (size_t i = 0; i < count; ++i) {
      const float x = sanitize_float(mono_samples[i]);
      raw_sum_sq += x * x;

      // 80 Hz 2nd-order Butterworth High-Pass Biquad (Direct Form II Transposed).
      const float y = b0 * x + z1;
      z1 = b1 * x - a1 * y + z2;
      z2 = b2 * x - a2 * y;

      const float abs_y = std::fabs(y);
      if (abs_y > peak) {
        peak = abs_y;
      }
      sum_sq += y * y;

      // 1-pole LP band split at 3200 Hz (vocal formants vs HF clicks) and 1200 Hz (vocal core).
      lp += lp_a * (y - lp);
      const float high = y - lp;
      low_band_energy += lp * lp;
      high_band_energy += high * high;

      mid_lp += mid_a * (y - mid_lp);
      core_band_energy += mid_lp * mid_lp;

      if ((abs_y > 1e-5f || std::fabs(prev_y) > 1e-5f) && ((y >= 0.0f) != (prev_y >= 0.0f))) {
        ++zero_crossings;
      }
      prev_y = y;
    }

    hpf_z1_ = flush_denormal(z1);
    hpf_z2_ = flush_denormal(z2);
    lp_state_ = flush_denormal(lp);
    mid_lp_state_ = flush_denormal(mid_lp);
    prev_filtered_sample_ = flush_denormal(prev_y);
  } else {
    hpf_z1_ = 0.0f;
    hpf_z2_ = 0.0f;
    lp_state_ = 0.0f;
    mid_lp_state_ = 0.0f;
    prev_filtered_sample_ = 0.0f;
  }

  const float inv_count = 1.0f / static_cast<float>(count);
  const float raw_rms = std::sqrt(raw_sum_sq * inv_count);
  const float raw_rms_db = linear_to_db(raw_rms);
  const float rms = std::sqrt(sum_sq * inv_count);
  const float rms_db = linear_to_db(rms);
  const float peak_db = linear_to_db(peak);
  const float crest_factor = peak / (rms + 1e-6f);
  // A unity-passband Butterworth HPF has |H| <= 1, so raw_rms_db < rms_db only occurs during
  // filter ring-down after an abrupt drop to silence. Using min(rms_db, raw_rms_db) avoids
  // miscounting HPF discharge as ongoing speech while still ignoring DC/sub-80 Hz rumble.
  const float silence_level_db = std::min(rms_db, raw_rms_db);

  // Initialize adaptive noise floor on first non-loud frame so startup speech isn't absorbed.
  const float open_th = params_.open_threshold_db;
  const float close_th = std::min(params_.close_threshold_db, open_th);
  const float clamped_rms_for_floor = clamp_f(rms_db, kNoiseFloorMinDb, kNoiseFloorMaxDb);

  if (!noise_floor_initialized_) {
    if (rms_db < open_th - 3.0f) {
      noise_floor_db_ = clamped_rms_for_floor;
      noise_floor_initialized_ = true;
    } else if (clamped_rms_for_floor < noise_floor_db_) {
      noise_floor_db_ = clamped_rms_for_floor;
    }
  }

  // Compute voice confidence (0.0 .. 1.0) from vocal band ratio, crest factor, ZCR, and SNR.
  const float total_band_energy = low_band_energy + high_band_energy + 1e-12f;
  const float vocal_ratio = low_band_energy / total_band_energy;
  const float core_ratio = core_band_energy / total_band_energy;
  const float frame_sec = static_cast<float>(count) / static_cast<float>(sample_rate);
  const float zcr_hz =
      (frame_sec > 0.0f) ? (0.5f * static_cast<float>(zero_crossings) / frame_sec) : 0.0f;

  const float vocal_score = clamp_f((vocal_ratio - 0.30f) / 0.45f, 0.0f, 1.0f);
  const float core_score = clamp_f((core_ratio - 0.08f) / 0.32f, 0.0f, 1.0f);
  const float zcr_score =
      (zcr_hz <= 2600.0f) ? 1.0f : clamp_f(1.0f - (zcr_hz - 2600.0f) / 3000.0f, 0.0f, 1.0f);
  const float spectral_score = vocal_score * (0.60f + 0.20f * core_score + 0.20f * zcr_score);

  float crest_score = 1.0f;
  if (crest_factor > 3.6f) {
    if (crest_factor <= 4.5f) {
      crest_score = 1.0f - 0.35f * ((crest_factor - 3.6f) / 0.9f);
    } else {
      crest_score = clamp_f(0.65f - 0.65f * ((crest_factor - 4.5f) / 1.0f), 0.0f, 0.65f);
    }
  }

  const float snr_db = rms_db - noise_floor_db_;
  const float snr_score = clamp_f((snr_db - 2.0f) / 12.0f, 0.0f, 1.0f);

  float raw_confidence = 0.0f;
  if (rms_db > -90.0f) {
    raw_confidence =
        clamp_f(spectral_score * crest_score * (0.25f + 0.75f * snr_score), 0.0f, 1.0f);
  }

  if (raw_confidence >= smooth_confidence_) {
    smooth_confidence_ = 0.75f * raw_confidence + 0.25f * smooth_confidence_;
  } else {
    smooth_confidence_ = 0.85f * raw_confidence + 0.15f * smooth_confidence_;
  }
  if (crest_factor >= 4.5f || vocal_score < 0.08f || raw_confidence < kVoiceConfidenceThreshold) {
    smooth_confidence_ = std::min(smooth_confidence_, raw_confidence);
  }

  // Update adaptive noise floor: fast downward tracking, very slow upward when closed & steady.
  if (noise_floor_initialized_) {
    if (clamped_rms_for_floor < noise_floor_db_) {
      noise_floor_db_ += cached_alpha_down_ * (clamped_rms_for_floor - noise_floor_db_);
    } else if (!gate_open_) {
      const bool loud_or_transient = (rms_db >= open_th) || (peak_db >= open_th + 3.0f) ||
                                     (crest_factor >= 4.5f) || ((rms_db - prev_rms_db_) > 6.0f);
      if (!loud_or_transient) {
        noise_floor_db_ += cached_alpha_up_ * (clamped_rms_for_floor - noise_floor_db_);
      }
    }
    noise_floor_db_ = clamp_f(noise_floor_db_, kNoiseFloorMinDb, kNoiseFloorMaxDb);
  }

  // 3-second zero-allocation auto-calibration.
  if (calibrating_) {
    cal_samples_[cal_sample_count_ % kMaxCalSamples] = rms_db;
    ++cal_sample_count_;
    cal_elapsed_ms_ += frame_ms;

    // Keep gate safely closed during ambient calibration.
    gate_open_ = false;
    onset_ms_ = 0.0f;
    hold_remaining_ms_ = 0.0f;
    open_duration_ms_ = 0.0f;

    if (cal_elapsed_ms_ + 1e-3f >= cal_target_ms_) {
      const size_t n = std::min(cal_sample_count_, kMaxCalSamples);
      std::array<float, kMaxCalSamples> sorted{};
      std::copy_n(cal_samples_.begin(), n, sorted.begin());
      std::sort(sorted.begin(), sorted.begin() + static_cast<std::ptrdiff_t>(n));

      const size_t p95_idx =
          (n > 1)
              ? std::min(n - 1, static_cast<size_t>(std::lround(0.95 * static_cast<double>(n - 1))))
              : 0;
      const float p95_db = (n > 0) ? sorted[p95_idx] : -60.0f;
      const float calibrated_open = clamp_f(p95_db + 8.0f, -52.0f, -14.0f);
      const float calibrated_close = calibrated_open - 6.0f;

      CalibrationResult cal_res;
      cal_res.completed = true;
      cal_res.ambient_p95_db = p95_db;
      cal_res.open_threshold_db = calibrated_open;
      cal_res.close_threshold_db = calibrated_close;
      cal_result_ = cal_res;

      params_.open_threshold_db = calibrated_open;
      params_.close_threshold_db = calibrated_close;
      calibrating_ = false;
    }

    prev_rms_db_ = rms_db;
    result.rms_db = rms_db;
    result.peak_db = peak_db;
    result.noise_floor_db = noise_floor_db_;
    result.voice_confidence = smooth_confidence_;
    result.voice_detected = false;
    result.gate_open = false;
    result.click_rejected = false;
    return result;
  }

  // Gate state machine: Smart onset, dual-threshold hysteresis, hold tail, and max-hold watchdog.
  const float hold_ms = static_cast<float>(std::max(0, params_.hold_ms));
  const float attack_ms = static_cast<float>(std::max(0, params_.attack_confirm_ms));
  const float max_hold_ms =
      (params_.max_hold_sec > 0) ? static_cast<float>(params_.max_hold_sec) * 1000.0f : 0.0f;

  bool voice_detected = false;
  bool click_rejected = false;

  if (max_hold_tripped_) {
    gate_open_ = false;
    onset_ms_ = 0.0f;
    hold_remaining_ms_ = 0.0f;
    open_duration_ms_ = 0.0f;
    if (silence_level_db < close_th) {
      silence_duration_ms_ += frame_ms;
      if (silence_duration_ms_ + 1e-3f >= kMaxHoldResetSilenceMs) {
        max_hold_tripped_ = false;
        silence_duration_ms_ = 0.0f;
      }
    } else {
      silence_duration_ms_ = 0.0f;
    }
  } else if (!gate_open_) {
    open_duration_ms_ = 0.0f;
    if (silence_level_db < close_th) {
      silence_duration_ms_ += frame_ms;
    } else {
      silence_duration_ms_ = 0.0f;
    }

    const bool loud_energy = (rms_db >= open_th) || (peak_db >= open_th + 3.0f);

    if (params_.mode == VadMode::RawDbGate) {
      voice_detected = loud_energy;
      if (loud_energy) {
        gate_open_ = true;
        hold_remaining_ms_ = hold_ms;
        open_duration_ms_ = frame_ms;
        onset_ms_ = 0.0f;
      }
    } else {
      const bool vocal_onset = (rms_db >= open_th) &&
                               (raw_confidence >= kVoiceConfidenceThreshold) &&
                               (smooth_confidence_ >= kVoiceConfidenceThreshold) &&
                               (crest_factor < kMaxVoiceCrestFactor);
      if (vocal_onset) {
        voice_detected = true;
        onset_ms_ += frame_ms;
        if (onset_ms_ + 1e-3f >= attack_ms) {
          gate_open_ = true;
          hold_remaining_ms_ = hold_ms;
          open_duration_ms_ = frame_ms;
          onset_ms_ = 0.0f;
        }
      } else {
        const bool aborted_short_burst = (onset_ms_ > 0.0f);
        onset_ms_ = 0.0f;
        voice_detected = false;
        if (loud_energy || aborted_short_burst) {
          click_rejected = true;
          click_reject_cooldown_ms_ = 120.0f;
        }
      }
    }
  } else {
    // Gate is currently open: hold via close_threshold_db hysteresis and hold tail.
    open_duration_ms_ += frame_ms;
    if (rms_db >= close_th) {
      voice_detected = true;
      hold_remaining_ms_ = hold_ms;
      silence_duration_ms_ = 0.0f;
    } else {
      voice_detected = false;
      hold_remaining_ms_ -= frame_ms;
      silence_duration_ms_ += frame_ms;
      if (hold_remaining_ms_ <= 1e-3f) {
        gate_open_ = false;
        hold_remaining_ms_ = 0.0f;
        open_duration_ms_ = 0.0f;
        onset_ms_ = 0.0f;
      }
    }

    if (gate_open_ && max_hold_ms > 0.0f && open_duration_ms_ > max_hold_ms) {
      max_hold_tripped_ = true;
      gate_open_ = false;
      hold_remaining_ms_ = 0.0f;
      open_duration_ms_ = 0.0f;
      onset_ms_ = 0.0f;
      silence_duration_ms_ = 0.0f;
    }
  }

  prev_rms_db_ = rms_db;

  result.rms_db = rms_db;
  result.peak_db = peak_db;
  result.noise_floor_db = noise_floor_db_;
  result.voice_confidence = smooth_confidence_;
  result.voice_detected = voice_detected;
  result.gate_open = gate_open_;
  result.click_rejected = click_rejected;
  return result;
}

}  // namespace openmic
