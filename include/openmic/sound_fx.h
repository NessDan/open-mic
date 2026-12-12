#pragma once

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

class SoundPlayer {
 public:
  explicit SoundPlayer(bool dry_run = false);
  ~SoundPlayer();

  SoundPlayer(const SoundPlayer&) = delete;
  SoundPlayer& operator=(const SoundPlayer&) = delete;

  void configure(int volume_pct, bool ptt_click_enabled, const std::wstring& custom_mute_wav = L"",
                 const std::wstring& custom_unmute_wav = L"");
  void play(CueType cue);
  bool is_dry_run() const;
  const std::vector<uint8_t>& wav_bytes(CueType cue) const;

  static std::vector<uint8_t> synthesize_cue_wav(CueType cue, int volume_pct,
                                                 uint32_t sample_rate = 48000);
  static bool validate_wav_header(const std::vector<uint8_t>& data);

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace openmic
