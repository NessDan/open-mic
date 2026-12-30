#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace openmic {

enum class CueType : int {
  Unmute = 0,
  Mute = 1,
  PttOpen = 2,
  PttClose = 3,
};

// Deterministic 48 kHz stereo float32 cue mixer with cold-wake hardware primer,
// warm click-free crossfade, primary-cue priority, Studio keep-warm, and bounded tail drain.
class CueStreamMixer {
 public:
  static constexpr uint32_t kSampleRate = 48000;
  static constexpr size_t kColdPrimerFrames = 9600;           // 200 ms @ 48 kHz (full D3->D0 wake)
  static constexpr size_t kActiveEndpointPrimerFrames = 720;  // 15 ms @ 48 kHz (active DAC)
  static constexpr size_t kCrossfadeFrames = 120;             // 2.5 ms @ 48 kHz
  static constexpr size_t kWarmHoldFrames = 240000;           // 5.0 s @ 48 kHz
  static constexpr size_t kTailZeroDrainFrames = 9600;        // 200 ms pure silence drain

  bool trigger(CueType cue, const float* stereo_interleaved, size_t frame_count,
               bool stream_was_cold, bool endpoint_already_active = false);
  // Writes `frame_count` stereo pairs (2 * frame_count floats).
  // Returns true while the stream should stay running; false once fully drained.
  bool render(float* out_stereo, size_t frame_count);

  void set_keep_warm(bool keep_warm);
  bool is_keep_warm() const { return keep_warm_; }
  bool is_active() const { return active_; }
  bool is_playing_primary_cue() const;
  void reset();

 private:
  std::vector<float> active_cue_;
  size_t cue_frames_ = 0;
  size_t cue_cursor_ = 0;
  bool active_is_primary_ = false;
  bool active_ = false;
  bool keep_warm_ = false;

  size_t primer_remaining_ = 0;
  size_t primer_pos_ = 0;

  size_t xfade_remaining_ = 0;
  size_t xfade_total_ = 0;
  float xfade_from_l_ = 0.0f;
  float xfade_from_r_ = 0.0f;

  size_t warm_hold_remaining_ = 0;
  size_t warm_hold_pos_ = 0;

  float last_l_ = 0.0f;
  float last_r_ = 0.0f;
};

class SoundPlayer {
 public:
  explicit SoundPlayer(bool dry_run = false, bool initial_standby = false);
  ~SoundPlayer();

  SoundPlayer(const SoundPlayer&) = delete;
  SoundPlayer& operator=(const SoundPlayer&) = delete;

  void configure(int volume_pct, bool ptt_click_enabled, const std::wstring& custom_mute_wav = L"",
                 const std::wstring& custom_unmute_wav = L"");
  void set_keep_warm(bool keep_warm);
  void set_standby(bool standby);
  bool is_standby() const;
  void play(CueType cue);
  bool is_dry_run() const;
  const std::vector<uint8_t>& wav_bytes(CueType cue) const;

  static std::vector<uint8_t> synthesize_cue_wav(CueType cue, int volume_pct,
                                                 uint32_t sample_rate = 48000);
  static std::vector<float> wav_bytes_to_float_stereo_48k(const std::vector<uint8_t>& wav);
  static bool validate_wav_header(const std::vector<uint8_t>& data);

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace openmic
