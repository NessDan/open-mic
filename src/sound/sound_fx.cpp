#include "openmic/sound_fx.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
// clang-format off
#include <windows.h>
#include <mmsystem.h>
// clang-format on

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

namespace openmic {
namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kTwoPi = 2.0 * kPi;
constexpr uint32_t kDefaultSampleRate = 48000;
constexpr size_t kCueCount = 4;
constexpr size_t kMaxCustomWavBytes = size_t{8} * 1024 * 1024;

size_t cue_index(CueType cue) {
  switch (cue) {
    case CueType::Unmute:
      return 0;
    case CueType::Mute:
      return 1;
    case CueType::PttOpen:
      return 2;
    case CueType::PttClose:
      return 3;
    default:
      return 0;
  }
}

void write_u16_le(std::vector<uint8_t>& buf, size_t offset, uint16_t val) {
  buf[offset] = static_cast<uint8_t>(val & 0xFFu);
  buf[offset + 1] = static_cast<uint8_t>((val >> 8) & 0xFFu);
}

void write_u32_le(std::vector<uint8_t>& buf, size_t offset, uint32_t val) {
  buf[offset] = static_cast<uint8_t>(val & 0xFFu);
  buf[offset + 1] = static_cast<uint8_t>((val >> 8) & 0xFFu);
  buf[offset + 2] = static_cast<uint8_t>((val >> 16) & 0xFFu);
  buf[offset + 3] = static_cast<uint8_t>((val >> 24) & 0xFFu);
}

uint16_t read_u16_le(const std::vector<uint8_t>& buf, size_t offset) {
  return static_cast<uint16_t>(static_cast<uint16_t>(buf[offset]) |
                               (static_cast<uint16_t>(buf[offset + 1]) << 8));
}

uint32_t read_u32_le(const std::vector<uint8_t>& buf, size_t offset) {
  return static_cast<uint32_t>(buf[offset]) | (static_cast<uint32_t>(buf[offset + 1]) << 8) |
         (static_cast<uint32_t>(buf[offset + 2]) << 16) |
         (static_cast<uint32_t>(buf[offset + 3]) << 24);
}

bool fourcc_equals(const std::vector<uint8_t>& buf, size_t offset, const char (&tag)[5]) {
  return buf[offset] == static_cast<uint8_t>(tag[0]) &&
         buf[offset + 1] == static_cast<uint8_t>(tag[1]) &&
         buf[offset + 2] == static_cast<uint8_t>(tag[2]) &&
         buf[offset + 3] == static_cast<uint8_t>(tag[3]);
}

void append_tone_segment(std::vector<double>& mono, uint32_t sample_rate, double freq_hz,
                         double duration_ms, double amplitude, double harmonic2_ratio,
                         double fade_in_ms, double decay_rate, double fade_out_ms) {
  const size_t num_samples =
      std::max<size_t>(1, static_cast<size_t>(std::llround((duration_ms / 1000.0) * sample_rate)));
  const double duration_s = static_cast<double>(num_samples) / static_cast<double>(sample_rate);
  const double fade_in_s = std::min(fade_in_ms / 1000.0, duration_s * 0.5);
  const double fade_out_s = std::min(fade_out_ms / 1000.0, duration_s * 0.5);
  const double norm = 1.0 + std::abs(harmonic2_ratio);

  const size_t start = mono.size();
  mono.resize(start + num_samples, 0.0);

  for (size_t i = 0; i < num_samples; ++i) {
    const double t = static_cast<double>(i) / static_cast<double>(sample_rate);

    double env = 1.0;
    if (fade_in_s > 0.0 && t < fade_in_s) {
      env *= 0.5 * (1.0 - std::cos(kPi * (t / fade_in_s)));
    }
    if (decay_rate > 0.0) {
      const double decay_t = (t > fade_in_s) ? (t - fade_in_s) : 0.0;
      env *= std::exp(-decay_rate * decay_t);
    }
    const double remaining = duration_s - t;
    if (fade_out_s > 0.0 && remaining < fade_out_s) {
      env *= 0.5 * (1.0 - std::cos(kPi * (remaining / fade_out_s)));
    }

    const double phase = kTwoPi * freq_hz * t;
    const double wave = (std::sin(phase) + harmonic2_ratio * std::sin(2.0 * phase)) / norm;
    mono[start + i] = amplitude * env * wave;
  }
}

void append_silence_segment(std::vector<double>& mono, uint32_t sample_rate, double duration_ms) {
  const size_t num_samples =
      static_cast<size_t>(std::llround((duration_ms / 1000.0) * sample_rate));
  mono.insert(mono.end(), num_samples, 0.0);
}

std::vector<uint8_t> load_custom_wav_file(const std::wstring& path, int volume_pct) {
  if (path.empty()) {
    return {};
  }

  HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                            OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (file == INVALID_HANDLE_VALUE) {
    return {};
  }

  LARGE_INTEGER size{};
  if (!GetFileSizeEx(file, &size) || size.QuadPart < 44 ||
      static_cast<uint64_t>(size.QuadPart) > kMaxCustomWavBytes) {
    CloseHandle(file);
    return {};
  }

  std::vector<uint8_t> bytes(static_cast<size_t>(size.QuadPart));
  size_t total_read = 0;
  while (total_read < bytes.size()) {
    const DWORD to_read = static_cast<DWORD>(bytes.size() - total_read);
    DWORD chunk = 0;
    if (!ReadFile(file, bytes.data() + total_read, to_read, &chunk, nullptr) || chunk == 0) {
      break;
    }
    total_read += chunk;
  }
  CloseHandle(file);
  bytes.resize(total_read);

  if (!SoundPlayer::validate_wav_header(bytes)) {
    return {};
  }

  const int clamped_vol = std::clamp(volume_pct, 0, 100);
  if (clamped_vol < 100) {
    const double gain = static_cast<double>(clamped_vol) / 100.0;
    size_t pos = 12;
    while (pos + 8 <= bytes.size()) {
      const uint32_t chunk_size = read_u32_le(bytes, pos + 4);
      if (fourcc_equals(bytes, pos, "data")) {
        const size_t data_start = pos + 8;
        const size_t data_end = std::min(bytes.size(), data_start + chunk_size);
        for (size_t off = data_start; off + 2 <= data_end; off += 2) {
          const auto raw = static_cast<int16_t>(read_u16_le(bytes, off));
          const long scaled = std::lround(static_cast<double>(raw) * gain);
          const auto clamped = static_cast<int16_t>(std::clamp<long>(scaled, -32768L, 32767L));
          write_u16_le(bytes, off, static_cast<uint16_t>(clamped));
        }
        break;
      }
      pos += 8u + chunk_size + (chunk_size & 1u);
    }
  }

  return bytes;
}

}  // namespace

struct SoundPlayer::Impl {
  mutable std::mutex mutex;
  bool dry_run = false;
  int volume_pct = 75;
  bool ptt_click_enabled = false;
  std::array<std::vector<uint8_t>, kCueCount> buffers;
};

SoundPlayer::SoundPlayer(bool dry_run) : impl_(std::make_unique<Impl>()) {
  impl_->dry_run = dry_run;
  configure(75, false);
}

SoundPlayer::~SoundPlayer() {
  if (impl_ && !impl_->dry_run) {
    PlaySoundW(nullptr, nullptr, 0);
  }
}

void SoundPlayer::configure(int volume_pct, bool ptt_click_enabled,
                            const std::wstring& custom_mute_wav,
                            const std::wstring& custom_unmute_wav) {
  const int clamped_vol = std::clamp(volume_pct, 0, 100);

  std::array<std::vector<uint8_t>, kCueCount> next_buffers;
  next_buffers[cue_index(CueType::Unmute)] = load_custom_wav_file(custom_unmute_wav, clamped_vol);
  if (next_buffers[cue_index(CueType::Unmute)].empty()) {
    next_buffers[cue_index(CueType::Unmute)] =
        synthesize_cue_wav(CueType::Unmute, clamped_vol, kDefaultSampleRate);
  }

  next_buffers[cue_index(CueType::Mute)] = load_custom_wav_file(custom_mute_wav, clamped_vol);
  if (next_buffers[cue_index(CueType::Mute)].empty()) {
    next_buffers[cue_index(CueType::Mute)] =
        synthesize_cue_wav(CueType::Mute, clamped_vol, kDefaultSampleRate);
  }

  next_buffers[cue_index(CueType::PttOpen)] =
      synthesize_cue_wav(CueType::PttOpen, clamped_vol, kDefaultSampleRate);
  next_buffers[cue_index(CueType::PttClose)] =
      synthesize_cue_wav(CueType::PttClose, clamped_vol, kDefaultSampleRate);

  std::lock_guard<std::mutex> lock(impl_->mutex);
  if (!impl_->dry_run) {
    // Stop any async in-flight SND_MEMORY playback before replacing backing buffers.
    PlaySoundW(nullptr, nullptr, 0);
  }
  impl_->volume_pct = clamped_vol;
  impl_->ptt_click_enabled = ptt_click_enabled;
  impl_->buffers = std::move(next_buffers);
}

void SoundPlayer::play(CueType cue) {
  std::lock_guard<std::mutex> lock(impl_->mutex);
  if (impl_->dry_run || impl_->volume_pct <= 0) {
    return;
  }
  if ((cue == CueType::PttOpen || cue == CueType::PttClose) && !impl_->ptt_click_enabled) {
    return;
  }

  const auto& buf = impl_->buffers[cue_index(cue)];
  if (buf.empty()) {
    return;
  }

  PlaySoundW(reinterpret_cast<LPCWSTR>(buf.data()), nullptr,
             SND_MEMORY | SND_ASYNC | SND_NODEFAULT);
}

bool SoundPlayer::is_dry_run() const { return impl_->dry_run; }

const std::vector<uint8_t>& SoundPlayer::wav_bytes(CueType cue) const {
  return impl_->buffers[cue_index(cue)];
}

std::vector<uint8_t> SoundPlayer::synthesize_cue_wav(CueType cue, int volume_pct,
                                                     uint32_t sample_rate) {
  if (sample_rate == 0) {
    sample_rate = kDefaultSampleRate;
  }
  const int clamped_vol = std::clamp(volume_pct, 0, 100);
  const double master_gain = static_cast<double>(clamped_vol) / 100.0;

  std::vector<double> mono;
  mono.reserve(static_cast<size_t>(sample_rate / 6));

  switch (cue) {
    case CueType::Unmute:
      // Ascending two-note warm chime: C5 (523.25 Hz, 42 ms) -> 6 ms gap -> G5 (783.99 Hz, 58 ms)
      append_tone_segment(mono, sample_rate, 523.25, 42.0, 0.56, 0.18, 4.0, 16.0, 4.0);
      append_silence_segment(mono, sample_rate, 6.0);
      append_tone_segment(mono, sample_rate, 783.99, 58.0, 0.60, 0.18, 4.0, 20.0, 5.0);
      break;

    case CueType::Mute:
      // Descending two-note warm tone: D#5 (622.25 Hz, 45 ms) -> 6 ms gap -> F#4 (369.99 Hz, 65 ms)
      append_tone_segment(mono, sample_rate, 622.25, 45.0, 0.50, 0.10, 5.0, 15.0, 5.0);
      append_silence_segment(mono, sample_rate, 6.0);
      append_tone_segment(mono, sample_rate, 369.99, 65.0, 0.52, 0.08, 5.0, 18.0, 6.0);
      break;

    case CueType::PttOpen:
      // Soft 14 ms 880 Hz micro-pip at 0.28x amplitude
      append_tone_segment(mono, sample_rate, 880.0, 14.0, 0.28, 0.0, 2.5, 24.0, 3.5);
      break;

    case CueType::PttClose:
      // Soft 14 ms 560 Hz micro-pip at 0.24x amplitude
      append_tone_segment(mono, sample_rate, 560.0, 14.0, 0.24, 0.0, 2.5, 24.0, 3.5);
      break;
  }

  constexpr uint16_t kNumChannels = 2;
  constexpr uint16_t kBitsPerSample = 16;
  constexpr uint16_t kBlockAlign = kNumChannels * (kBitsPerSample / 8);
  const uint32_t byte_rate = sample_rate * kBlockAlign;
  const uint32_t data_bytes = static_cast<uint32_t>(mono.size() * kBlockAlign);
  const uint32_t riff_size = 36u + data_bytes;

  std::vector<uint8_t> wav(44u + data_bytes, 0u);
  std::memcpy(wav.data() + 0, "RIFF", 4);
  write_u32_le(wav, 4, riff_size);
  std::memcpy(wav.data() + 8, "WAVE", 4);
  std::memcpy(wav.data() + 12, "fmt ", 4);
  write_u32_le(wav, 16, 16u);
  write_u16_le(wav, 20, 1u);  // PCM
  write_u16_le(wav, 22, kNumChannels);
  write_u32_le(wav, 24, sample_rate);
  write_u32_le(wav, 28, byte_rate);
  write_u16_le(wav, 32, kBlockAlign);
  write_u16_le(wav, 34, kBitsPerSample);
  std::memcpy(wav.data() + 36, "data", 4);
  write_u32_le(wav, 40, data_bytes);

  size_t out_off = 44u;
  for (double sample : mono) {
    const double scaled = std::clamp(sample * master_gain, -1.0, 1.0);
    const auto pcm = static_cast<int16_t>(std::lround(scaled * 32767.0));
    const auto raw = static_cast<uint16_t>(pcm);
    // Stereo L & R channels
    write_u16_le(wav, out_off, raw);
    write_u16_le(wav, out_off + 2, raw);
    out_off += 4;
  }

  return wav;
}

bool SoundPlayer::validate_wav_header(const std::vector<uint8_t>& data) {
  if (data.size() < 44) {
    return false;
  }
  if (!fourcc_equals(data, 0, "RIFF") || !fourcc_equals(data, 8, "WAVE")) {
    return false;
  }

  const uint32_t riff_size = read_u32_le(data, 4);
  if (static_cast<uint64_t>(riff_size) + 8u != data.size()) {
    return false;
  }

  bool found_fmt = false;
  bool found_data = false;
  uint16_t block_align = 0;

  size_t pos = 12;
  while (pos + 8 <= data.size()) {
    const uint32_t chunk_size = read_u32_le(data, pos + 4);
    const uint64_t chunk_end = static_cast<uint64_t>(pos) + 8u + static_cast<uint64_t>(chunk_size);
    if (chunk_end > data.size()) {
      return false;
    }

    if (fourcc_equals(data, pos, "fmt ")) {
      if (found_fmt || chunk_size < 16) {
        return false;
      }
      const uint16_t audio_format = read_u16_le(data, pos + 8);
      const uint16_t num_channels = read_u16_le(data, pos + 10);
      const uint32_t sample_rate = read_u32_le(data, pos + 12);
      const uint32_t byte_rate = read_u32_le(data, pos + 16);
      block_align = read_u16_le(data, pos + 20);
      const uint16_t bits_per_sample = read_u16_le(data, pos + 22);

      if (audio_format != 1 || num_channels != 2 || sample_rate == 0 || bits_per_sample != 16) {
        return false;
      }
      const uint16_t expected_block_align =
          static_cast<uint16_t>(num_channels * (bits_per_sample / 8));
      if (block_align != expected_block_align) {
        return false;
      }
      if (byte_rate != sample_rate * static_cast<uint32_t>(block_align)) {
        return false;
      }
      found_fmt = true;
    } else if (fourcc_equals(data, pos, "data")) {
      if (!found_fmt || found_data || chunk_size == 0 || block_align == 0 ||
          (chunk_size % block_align) != 0) {
        return false;
      }
      found_data = true;
    }

    pos = static_cast<size_t>(chunk_end);
    if ((chunk_size & 1u) != 0 && pos < data.size()) {
      ++pos;
    }
  }

  return found_fmt && found_data && pos == data.size();
}

}  // namespace openmic
