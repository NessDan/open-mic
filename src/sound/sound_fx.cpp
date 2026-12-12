#include "openmic/sound_fx.h"

namespace openmic {

struct SoundPlayer::Impl {
  bool dry_run = false;
  std::vector<uint8_t> empty_wav;
};

SoundPlayer::SoundPlayer(bool dry_run) : impl_(std::make_unique<Impl>()) {
  impl_->dry_run = dry_run;
}

SoundPlayer::~SoundPlayer() = default;

void SoundPlayer::configure(int /*volume_pct*/, bool /*ptt_click_enabled*/,
                            const std::wstring& /*custom_mute_wav*/,
                            const std::wstring& /*custom_unmute_wav*/) {}

void SoundPlayer::play(CueType /*cue*/) {}

bool SoundPlayer::is_dry_run() const { return impl_->dry_run; }

const std::vector<uint8_t>& SoundPlayer::wav_bytes(CueType /*cue*/) const {
  return impl_->empty_wav;
}

std::vector<uint8_t> SoundPlayer::synthesize_cue_wav(CueType /*cue*/, int /*volume_pct*/,
                                                     uint32_t /*sample_rate*/) {
  return {};
}

bool SoundPlayer::validate_wav_header(const std::vector<uint8_t>& /*data*/) { return false; }

}  // namespace openmic
