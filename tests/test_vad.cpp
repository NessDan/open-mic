#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <vector>

#include "openmic/audio_capture.h"
#include "openmic/vad.h"
#include "test_macros.h"

namespace {

constexpr uint32_t kSampleRate = 48000;
constexpr size_t kFrame10Ms = 480;
constexpr double kTwoPi = 6.28318530717958647692;

// Deterministic xorshift32 PRNG for reproducible white/fan noise without global rand() state.
class FastRng {
 public:
  explicit FastRng(uint32_t seed = 0x12345678u) : state_(seed) {}

  float next_bipolar() noexcept {
    uint32_t x = state_;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    state_ = x;
    return (static_cast<float>(x & 0x00FFFFFFu) / 8388608.0f) - 1.0f;
  }

 private:
  uint32_t state_;
};

float db_to_linear(float db) { return std::pow(10.0f, db / 20.0f); }

void fill_silence(std::array<float, kFrame10Ms>& buf) { buf.fill(0.0f); }

// Generates deterministic white/fan noise scaled to exact target RMS dBFS.
void fill_noise_db(std::array<float, kFrame10Ms>& buf, float target_rms_db, FastRng& rng) {
  double sum_sq = 0.0;
  for (float& s : buf) {
    s = rng.next_bipolar();
    sum_sq += static_cast<double>(s) * static_cast<double>(s);
  }
  const float current_rms = static_cast<float>(std::sqrt(sum_sq / static_cast<double>(buf.size())));
  const float scale = db_to_linear(target_rms_db) / (current_rms + 1e-12f);
  for (float& s : buf) {
    s *= scale;
  }
}

// Generates a 180 Hz + 540 Hz + 1200 Hz vocal harmonic blend scaled to target RMS dBFS.
void fill_speech_frame(std::array<float, kFrame10Ms>& buf, float target_rms_db,
                       uint64_t& sample_cursor) {
  double sum_sq = 0.0;
  for (size_t i = 0; i < buf.size(); ++i) {
    const double t = static_cast<double>(sample_cursor++) / static_cast<double>(kSampleRate);
    const double s = 0.55 * std::sin(kTwoPi * 180.0 * t) + 0.30 * std::sin(kTwoPi * 540.0 * t) +
                     0.15 * std::sin(kTwoPi * 1200.0 * t);
    buf[i] = static_cast<float>(s);
    sum_sq += s * s;
  }
  const float current_rms = static_cast<float>(std::sqrt(sum_sq / static_cast<double>(buf.size())));
  const float scale = db_to_linear(target_rms_db) / (current_rms + 1e-12f);
  for (float& s : buf) {
    s *= scale;
  }
}

// Generates an 8 ms mechanical keyboard switch click (5-9 kHz high-crest spike) inside a 10 ms
// frame, scaled so the frame RMS hits target_rms_db (e.g., -18 dBFS).
void fill_keyboard_click_frame(std::array<float, kFrame10Ms>& buf, float target_rms_db,
                               FastRng& rng) {
  constexpr size_t kBurstSamples = 384;  // 8 ms at 48 kHz
  buf.fill(0.0f);

  double sum_sq = 0.0;
  for (size_t i = 0; i < kBurstSamples; ++i) {
    const double t = static_cast<double>(i) / static_cast<double>(kSampleRate);
    // Sharp tactile impulse envelope -> high crest factor (> 5.0) + 5-9 kHz switch resonance.
    const double env = std::exp(-t / 0.00055);
    const double hf = 0.45 * std::sin(kTwoPi * 5600.0 * t) + 0.35 * std::sin(kTwoPi * 7400.0 * t) +
                      0.20 * std::sin(kTwoPi * 8800.0 * t) +
                      0.15 * static_cast<double>(rng.next_bipolar());
    const float sample = static_cast<float>(env * hf);
    buf[i] = sample;
    sum_sq += static_cast<double>(sample) * static_cast<double>(sample);
  }

  const float current_rms = static_cast<float>(std::sqrt(sum_sq / static_cast<double>(buf.size())));
  const float scale = db_to_linear(target_rms_db) / (current_rms + 1e-12f);
  for (float& s : buf) {
    s *= scale;
  }
}

void test_silence_and_steady_fan_noise() {
  openmic::VadProcessor vad;
  std::array<float, kFrame10Ms> frame{};

  // 1. Pure silence (1 second).
  fill_silence(frame);
  openmic::VadFrameResult last{};
  for (int i = 0; i < 100; ++i) {
    last = vad.process(frame.data(), frame.size(), kSampleRate);
    TEST_ASSERT(!last.gate_open);
    TEST_ASSERT(!last.click_rejected);
  }
  TEST_ASSERT(last.rms_db <= -90.0f);
  TEST_ASSERT_NEAR(last.noise_floor_db, -85.0f, 1.0f);

  // 2. Steady -55 dBFS fan/white noise (1.5 seconds).
  vad.reset();
  FastRng rng(0xCAFEBABEu);
  for (int i = 0; i < 150; ++i) {
    fill_noise_db(frame, -55.0f, rng);
    last = vad.process(frame.data(), frame.size(), kSampleRate);
    TEST_ASSERT_MSG(!last.gate_open, "Steady -55 dBFS noise must never open the VAD gate");
  }
  TEST_ASSERT_NEAR(last.noise_floor_db, -55.0f, 2.5f);

  // 3. Fast downward noise-floor tracking when fan shuts off (-55 -> -75 dBFS).
  for (int i = 0; i < 80; ++i) {
    fill_noise_db(frame, -75.0f, rng);
    last = vad.process(frame.data(), frame.size(), kSampleRate);
    TEST_ASSERT(!last.gate_open);
  }
  TEST_ASSERT_MSG(last.noise_floor_db < -70.0f,
                  "Noise floor should track downward quickly toward quiet room floor");
}

void test_mechanical_keyboard_100wpm_rejection() {
  openmic::VadProcessor vad;
  openmic::VadParams params;
  params.mode = openmic::VadMode::SmartVoice;
  params.open_threshold_db = -36.0f;
  params.close_threshold_db = -42.0f;
  params.hold_ms = 280;
  params.attack_confirm_ms = 15;
  vad.set_params(params);

  FastRng rng(0x9E3779B9u);
  std::array<float, kFrame10Ms> frame{};

  // Warm up noise floor with -65 dBFS quiet room tone (200 ms).
  for (int i = 0; i < 20; ++i) {
    fill_noise_db(frame, -65.0f, rng);
    const auto res = vad.process(frame.data(), frame.size(), kSampleRate);
    TEST_ASSERT(!res.gate_open);
  }

  // Simulate 100 WPM typing: 8 ms click burst at -18 dBFS every 90 ms (9 frames), 20 keystrokes.
  int gate_open_frames = 0;
  int click_rejected_frames = 0;
  for (int keystroke = 0; keystroke < 20; ++keystroke) {
    fill_keyboard_click_frame(frame, -18.0f, rng);
    const auto click_res = vad.process(frame.data(), frame.size(), kSampleRate);
    if (click_res.gate_open) {
      ++gate_open_frames;
    }
    if (click_res.click_rejected) {
      ++click_rejected_frames;
    }

    // 80 ms of quiet ambient between clicks (90 ms total period).
    for (int quiet = 0; quiet < 8; ++quiet) {
      fill_noise_db(frame, -65.0f, rng);
      const auto quiet_res = vad.process(frame.data(), frame.size(), kSampleRate);
      if (quiet_res.gate_open) {
        ++gate_open_frames;
      }
    }
  }

  TEST_ASSERT_MSG(gate_open_frames == 0,
                  "100 WPM mechanical keyboard clicks must be 100% rejected in SmartVoice mode");
  TEST_ASSERT_MSG(click_rejected_frames == 20,
                  "Every loud mechanical click should assert click_rejected");
}

void test_human_speech_onset_hold_and_hysteresis() {
  openmic::VadProcessor vad;
  openmic::VadParams params;
  params.mode = openmic::VadMode::SmartVoice;
  params.open_threshold_db = -36.0f;
  params.close_threshold_db = -42.0f;
  params.hold_ms = 280;
  params.attack_confirm_ms = 15;
  vad.set_params(params);

  FastRng rng(0xA5A5A5A5u);
  std::array<float, kFrame10Ms> frame{};

  // Warm up with -65 dBFS room noise (200 ms).
  for (int i = 0; i < 20; ++i) {
    fill_noise_db(frame, -65.0f, rng);
    TEST_ASSERT(!vad.process(frame.data(), frame.size(), kSampleRate).gate_open);
  }

  // Feed simulated human speech (180 + 540 + 1200 Hz at -28 dBFS) -> must open within <= 20 ms.
  uint64_t cursor = 0;
  int first_open_ms = -1;
  bool any_false_click_reject = false;
  for (int i = 0; i < 10; ++i) {
    fill_speech_frame(frame, -28.0f, cursor);
    const auto res = vad.process(frame.data(), frame.size(), kSampleRate);
    if (res.click_rejected) {
      any_false_click_reject = true;
    }
    if (res.gate_open && first_open_ms < 0) {
      first_open_ms = (i + 1) * 10;
    }
    if (i >= 1) {
      TEST_ASSERT(res.voice_confidence >= 0.38f);
      TEST_ASSERT(res.gate_open);
    }
  }
  TEST_ASSERT_MSG(first_open_ms > 0 && first_open_ms <= 20,
                  "Human speech must open VAD within <= 20 ms");
  TEST_ASSERT_MSG(!any_false_click_reject,
                  "Continuous human speech onset should not flash click_rejected");

  // Bridge a 150 ms inter-word silence gap via hold_ms (280 ms).
  fill_silence(frame);
  for (int i = 0; i < 15; ++i) {
    const auto res = vad.process(frame.data(), frame.size(), kSampleRate);
    TEST_ASSERT_MSG(res.gate_open, "Gate must stay open across 150 ms inter-word silence gap");
  }

  // Trailing quiet speech at -40 dBFS (below -36 open, above -42 close) must keep gate open via
  // dual-threshold hysteresis and refresh hold_ms.
  for (int i = 0; i < 40; ++i) {
    fill_speech_frame(frame, -40.0f, cursor);
    const auto res = vad.process(frame.data(), frame.size(), kSampleRate);
    TEST_ASSERT_MSG(res.gate_open,
                    "Gate must stay open on -40 dBFS trailing speech via hysteresis");
  }

  // Feed silence: should stay open during hold_ms (280 ms), then close cleanly.
  fill_silence(frame);
  int closed_at_ms = -1;
  for (int i = 0; i < 40; ++i) {
    const auto res = vad.process(frame.data(), frame.size(), kSampleRate);
    if (!res.gate_open && closed_at_ms < 0) {
      closed_at_ms = (i + 1) * 10;
    }
  }
  TEST_ASSERT_MSG(closed_at_ms >= 270 && closed_at_ms <= 300,
                  "Gate must close cleanly after hold_ms elapses");
}

void test_raw_db_gate_opens_immediately() {
  openmic::VadProcessor vad;
  openmic::VadParams params;
  params.mode = openmic::VadMode::RawDbGate;
  params.open_threshold_db = -36.0f;
  params.close_threshold_db = -42.0f;
  params.hold_ms = 200;
  vad.set_params(params);

  FastRng rng(0x13579BDFu);
  std::array<float, kFrame10Ms> frame{};
  fill_keyboard_click_frame(frame, -18.0f, rng);

  const auto res = vad.process(frame.data(), frame.size(), kSampleRate);
  TEST_ASSERT_MSG(res.gate_open, "RawDbGate must open immediately on loud transients");
  TEST_ASSERT(!res.click_rejected);
}

void test_max_hold_watchdog_and_recovery() {
  openmic::VadProcessor vad;
  openmic::VadParams params;
  params.mode = openmic::VadMode::SmartVoice;
  params.open_threshold_db = -36.0f;
  params.close_threshold_db = -42.0f;
  params.hold_ms = 280;
  params.attack_confirm_ms = 15;
  params.max_hold_sec = 2;
  vad.set_params(params);

  std::array<float, kFrame10Ms> frame{};
  uint64_t cursor = 0;

  // Feed continuous speech for 2.5 seconds -> opens, then trips watchdog after 2.0 seconds.
  bool ever_opened = false;
  bool tripped = false;
  for (int i = 0; i < 250; ++i) {
    fill_speech_frame(frame, -28.0f, cursor);
    const auto res = vad.process(frame.data(), frame.size(), kSampleRate);
    if (res.gate_open) {
      ever_opened = true;
    } else if (ever_opened) {
      tripped = true;
    }
  }
  TEST_ASSERT(ever_opened);
  TEST_ASSERT_MSG(tripped, "max_hold_sec watchdog must force gate closed after 2 seconds");

  // While loud speech continues, watchdog must keep gate closed.
  for (int i = 0; i < 30; ++i) {
    fill_speech_frame(frame, -28.0f, cursor);
    TEST_ASSERT(!vad.process(frame.data(), frame.size(), kSampleRate).gate_open);
  }

  // Short silence (< 150 ms) must NOT prematurely reset the watchdog.
  fill_silence(frame);
  for (int i = 0; i < 10; ++i) {
    TEST_ASSERT(!vad.process(frame.data(), frame.size(), kSampleRate).gate_open);
  }
  for (int i = 0; i < 5; ++i) {
    fill_speech_frame(frame, -28.0f, cursor);
    TEST_ASSERT_MSG(!vad.process(frame.data(), frame.size(), kSampleRate).gate_open,
                    "Watchdog must stay tripped when silence is shorter than 150 ms");
  }

  // Feed 150 ms silence to reset the watchdog.
  fill_silence(frame);
  for (int i = 0; i < 15; ++i) {
    TEST_ASSERT(!vad.process(frame.data(), frame.size(), kSampleRate).gate_open);
  }

  // Speech resumes -> must recover and open within <= 20 ms.
  bool recovered = false;
  for (int i = 0; i < 2; ++i) {
    fill_speech_frame(frame, -28.0f, cursor);
    if (vad.process(frame.data(), frame.size(), kSampleRate).gate_open) {
      recovered = true;
      break;
    }
  }
  TEST_ASSERT_MSG(recovered,
                  "VAD must recover cleanly after 150 ms silence following watchdog trip");
}

void test_auto_calibration() {
  openmic::VadProcessor vad;
  TEST_ASSERT(!vad.is_calibrating());
  TEST_ASSERT_NEAR(vad.calibration_progress(), 0.0f, 1e-5f);
  TEST_ASSERT(!vad.consume_calibration_result().has_value());

  vad.begin_calibration(3000);
  TEST_ASSERT(vad.is_calibrating());

  FastRng rng(0x2468ACE0u);
  std::array<float, kFrame10Ms> frame{};

  // First 1.5 seconds of -50 dBFS ambient noise.
  for (int i = 0; i < 150; ++i) {
    fill_noise_db(frame, -50.0f, rng);
    const auto res = vad.process(frame.data(), frame.size(), kSampleRate);
    TEST_ASSERT(!res.gate_open);
  }
  TEST_ASSERT(vad.is_calibrating());
  TEST_ASSERT_NEAR(vad.calibration_progress(), 0.5f, 0.02f);
  TEST_ASSERT(!vad.consume_calibration_result().has_value());

  // Remaining 1.5 seconds -> calibration completes.
  for (int i = 0; i < 150; ++i) {
    fill_noise_db(frame, -50.0f, rng);
    vad.process(frame.data(), frame.size(), kSampleRate);
  }
  TEST_ASSERT(!vad.is_calibrating());

  const auto cal = vad.consume_calibration_result();
  TEST_ASSERT(cal.has_value());
  if (cal.has_value()) {
    TEST_ASSERT(cal->completed);
    TEST_ASSERT_NEAR(cal->ambient_p95_db, -50.0f, 1.5f);
    TEST_ASSERT_NEAR(cal->open_threshold_db, cal->ambient_p95_db + 8.0f, 0.05f);
    TEST_ASSERT_NEAR(cal->open_threshold_db, -42.0f, 1.5f);
    TEST_ASSERT_NEAR(cal->close_threshold_db, cal->open_threshold_db - 6.0f, 1e-4f);
  }
  TEST_ASSERT(!vad.consume_calibration_result().has_value());

  // Verify clamping at quiet (-80 dBFS -> -52 dBFS) and loud (-10 dBFS -> -14 dBFS) extremes.
  vad.begin_calibration(500);
  for (int i = 0; i < 50; ++i) {
    fill_noise_db(frame, -80.0f, rng);
    vad.process(frame.data(), frame.size(), kSampleRate);
  }
  const auto quiet_cal = vad.consume_calibration_result();
  TEST_ASSERT(quiet_cal.has_value());
  if (quiet_cal.has_value()) {
    TEST_ASSERT_NEAR(quiet_cal->open_threshold_db, -52.0f, 1e-4f);
    TEST_ASSERT_NEAR(quiet_cal->close_threshold_db, -58.0f, 1e-4f);
  }

  vad.begin_calibration(500);
  for (int i = 0; i < 50; ++i) {
    fill_noise_db(frame, -10.0f, rng);
    vad.process(frame.data(), frame.size(), kSampleRate);
  }
  const auto loud_cal = vad.consume_calibration_result();
  TEST_ASSERT(loud_cal.has_value());
  if (loud_cal.has_value()) {
    TEST_ASSERT_NEAR(loud_cal->open_threshold_db, -14.0f, 1e-4f);
    TEST_ASSERT_NEAR(loud_cal->close_threshold_db, -20.0f, 1e-4f);
  }
}

void test_edge_cases_and_device_enumeration() {
  openmic::VadProcessor vad;

  // Null/zero-length/zero-sample-rate safety.
  const auto empty_res = vad.process(nullptr, 0, kSampleRate);
  TEST_ASSERT(!empty_res.gate_open);

  // NaN sample resilience + sample rate change handling (44.1 kHz -> 48 kHz -> 16 kHz).
  std::array<float, kFrame10Ms> nan_frame{};
  nan_frame.fill(std::numeric_limits<float>::quiet_NaN());
  const auto nan_res = vad.process(nan_frame.data(), nan_frame.size(), 44100);
  TEST_ASSERT(std::isfinite(nan_res.rms_db));
  TEST_ASSERT(std::isfinite(nan_res.noise_floor_db));
  TEST_ASSERT(!nan_res.gate_open);

  std::array<float, 160> frame_16k{};
  frame_16k.fill(0.0f);
  const auto res_16k = vad.process(frame_16k.data(), frame_16k.size(), 16000);
  TEST_ASSERT(std::isfinite(res_16k.rms_db));
  TEST_ASSERT(!res_16k.gate_open);

  // Quiet read-only WASAPI endpoint enumeration check (handles 0 or more devices cleanly).
  const auto devices = openmic::WasapiCapture::enumerate_capture_devices();
  for (const auto& dev : devices) {
    TEST_ASSERT(!dev.id.empty());
    TEST_ASSERT(!dev.friendly_name.empty());
  }
}

}  // namespace

void run_vad_tests() {
  test_silence_and_steady_fan_noise();
  test_mechanical_keyboard_100wpm_rejection();
  test_human_speech_onset_hold_and_hysteresis();
  test_raw_db_gate_opens_immediately();
  test_max_hold_watchdog_and_recovery();
  test_auto_calibration();
  test_edge_cases_and_device_enumeration();
}
