#include "openmic/sound_fx.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <audioclient.h>
#include <avrt.h>
#include <endpointvolume.h>
#include <mmdeviceapi.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace openmic {
namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kTwoPi = 2.0 * kPi;
constexpr uint32_t kDefaultSampleRate = CueStreamMixer::kSampleRate;
constexpr size_t kCueCount = 4;
constexpr size_t kMaxCustomWavBytes = size_t{8} * 1024 * 1024;
constexpr REFERENCE_TIME kWasapiBufferDurationHns = 300000;  // 30 ms shared buffer

constexpr GUID kSubformatIeeeFloat = {
    0x00000003u, 0x0000u, 0x0010u, {0x80u, 0x00u, 0x00u, 0xAAu, 0x00u, 0x38u, 0x9Bu, 0x71u}};
constexpr GUID kSubformatPcm = {
    0x00000001u, 0x0000u, 0x0010u, {0x80u, 0x00u, 0x00u, 0xAAu, 0x00u, 0x38u, 0x9Bu, 0x71u}};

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

bool is_primary_cue(CueType cue) { return cue == CueType::Unmute || cue == CueType::Mute; }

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

class RenderNotificationClient final : public IMMNotificationClient {
 public:
  explicit RenderNotificationClient(HANDLE reroute_event) : reroute_event_(reroute_event) {}

  ULONG STDMETHODCALLTYPE AddRef() override {
    return static_cast<ULONG>(ref_count_.fetch_add(1, std::memory_order_relaxed) + 1);
  }

  ULONG STDMETHODCALLTYPE Release() override {
    const LONG next = ref_count_.fetch_sub(1, std::memory_order_acq_rel) - 1;
    if (next == 0) {
      delete this;
    }
    return static_cast<ULONG>(next);
  }

  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
    if (ppv == nullptr) {
      return E_POINTER;
    }
    if (riid == IID_IUnknown || riid == __uuidof(IMMNotificationClient)) {
      *ppv = static_cast<IMMNotificationClient*>(this);
      AddRef();
      return S_OK;
    }
    *ppv = nullptr;
    return E_NOINTERFACE;
  }

  HRESULT STDMETHODCALLTYPE OnDeviceStateChanged(LPCWSTR /*pwstrDeviceId*/,
                                                 DWORD /*dwNewState*/) override {
    signal_reroute();
    return S_OK;
  }

  HRESULT STDMETHODCALLTYPE OnDeviceAdded(LPCWSTR /*pwstrDeviceId*/) override {
    signal_reroute();
    return S_OK;
  }

  HRESULT STDMETHODCALLTYPE OnDeviceRemoved(LPCWSTR /*pwstrDeviceId*/) override {
    signal_reroute();
    return S_OK;
  }

  HRESULT STDMETHODCALLTYPE OnDefaultDeviceChanged(EDataFlow flow, ERole role,
                                                   LPCWSTR /*pwstrDefaultDeviceId*/) override {
    if (flow == eRender && (role == eConsole || role == eMultimedia)) {
      signal_reroute();
    }
    return S_OK;
  }

  HRESULT STDMETHODCALLTYPE OnPropertyValueChanged(LPCWSTR /*pwstrDeviceId*/,
                                                   const PROPERTYKEY /*key*/) override {
    return S_OK;
  }

 private:
  void signal_reroute() const {
    if (reroute_event_ != nullptr) {
      SetEvent(reroute_event_);
    }
  }

  std::atomic<LONG> ref_count_{1};
  HANDLE reroute_event_ = nullptr;
};

struct RenderFormatInfo {
  uint32_t sample_rate = kDefaultSampleRate;
  uint16_t channels = 2;
  bool is_float32 = true;
  bool is_pcm16 = false;
};

bool inspect_mix_format(const WAVEFORMATEX* wf, RenderFormatInfo& out) {
  if (wf == nullptr || wf->nSamplesPerSec == 0 || wf->nChannels == 0) {
    return false;
  }
  out.sample_rate = wf->nSamplesPerSec;
  out.channels = wf->nChannels;
  out.is_float32 = false;
  out.is_pcm16 = false;

  if (wf->wFormatTag == WAVE_FORMAT_IEEE_FLOAT && wf->wBitsPerSample == 32) {
    out.is_float32 = true;
    return true;
  }
  if (wf->wFormatTag == WAVE_FORMAT_PCM && wf->wBitsPerSample == 16) {
    out.is_pcm16 = true;
    return true;
  }
  if (wf->wFormatTag == WAVE_FORMAT_EXTENSIBLE && wf->cbSize >= 22) {
    const auto* ext = reinterpret_cast<const WAVEFORMATEXTENSIBLE*>(wf);
    if (std::memcmp(&ext->SubFormat, &kSubformatIeeeFloat, sizeof(GUID)) == 0 &&
        wf->wBitsPerSample == 32) {
      out.is_float32 = true;
      return true;
    }
    if (std::memcmp(&ext->SubFormat, &kSubformatPcm, sizeof(GUID)) == 0 &&
        wf->wBitsPerSample == 16) {
      out.is_pcm16 = true;
      return true;
    }
  }
  return false;
}

}  // namespace

// ============================================================================
// CueStreamMixer
// ============================================================================

bool CueStreamMixer::trigger(CueType cue, const float* stereo_interleaved, size_t frame_count,
                             bool stream_was_cold, bool endpoint_already_active) {
  if (stereo_interleaved == nullptr || frame_count == 0) {
    return false;
  }

  const bool incoming_primary = is_primary_cue(cue);
  // Never let a short PTT open/close micro-pip cancel an active Mute/Unmute chime.
  if (!incoming_primary && is_playing_primary_cue()) {
    return false;
  }

  active_cue_.assign(stereo_interleaved, stereo_interleaved + frame_count * 2u);
  cue_frames_ = frame_count;
  cue_cursor_ = 0;
  active_is_primary_ = incoming_primary;
  active_ = true;

  if (stream_was_cold) {
    primer_remaining_ = endpoint_already_active ? kActiveEndpointPrimerFrames : kColdPrimerFrames;
    primer_pos_ = 0;
    xfade_remaining_ = 0;
    xfade_total_ = 0;
  } else {
    primer_remaining_ = 0;
    primer_pos_ = 0;
    xfade_from_l_ = last_l_;
    xfade_from_r_ = last_r_;
    xfade_total_ = std::min(kCrossfadeFrames, frame_count);
    xfade_remaining_ = xfade_total_;
  }

  warm_hold_remaining_ = kWarmHoldFrames;
  warm_hold_pos_ = 0;
  return true;
}

void CueStreamMixer::set_keep_warm(bool keep_warm) {
  keep_warm_ = keep_warm;
  if (keep_warm_) {
    active_ = true;
    if (warm_hold_remaining_ < kWarmHoldFrames) {
      warm_hold_remaining_ = kWarmHoldFrames;
    }
  } else {
    if (active_ && primer_remaining_ == 0 && cue_cursor_ >= cue_frames_) {
      warm_hold_remaining_ = std::min<size_t>(warm_hold_remaining_, kTailZeroDrainFrames + 960u);
    }
  }
}

bool CueStreamMixer::is_playing_primary_cue() const {
  return active_ && active_is_primary_ && (primer_remaining_ > 0 || cue_cursor_ < cue_frames_);
}

void CueStreamMixer::reset() {
  active_cue_.clear();
  cue_frames_ = 0;
  cue_cursor_ = 0;
  active_is_primary_ = false;
  active_ = false;
  keep_warm_ = false;
  primer_remaining_ = 0;
  primer_pos_ = 0;
  xfade_remaining_ = 0;
  xfade_total_ = 0;
  xfade_from_l_ = 0.0f;
  xfade_from_r_ = 0.0f;
  warm_hold_remaining_ = 0;
  warm_hold_pos_ = 0;
  last_l_ = 0.0f;
  last_r_ = 0.0f;
}

bool CueStreamMixer::render(float* out_stereo, size_t frame_count) {
  if (out_stereo == nullptr || frame_count == 0) {
    return active_;
  }

  constexpr size_t kPrimerFadeFrames = 48;  // 1 ms smooth envelope
  constexpr size_t kKeepAliveFadeOutFrames = 480;
  constexpr double kPrimerFreqHz = 20.0;
  constexpr double kPrimerAmp = 2.5e-4;  // -72 dBFS sub-audible wake carrier
  constexpr double kKeepAliveFreqHz = 18.0;
  constexpr double kKeepAliveAmp = 1.5e-4;  // -76.5 dBFS sub-audible warm-hold carrier

  for (size_t i = 0; i < frame_count; ++i) {
    float out_l = 0.0f;
    float out_r = 0.0f;

    if (primer_remaining_ > 0) {
      const double t = static_cast<double>(primer_pos_) / static_cast<double>(kSampleRate);
      double env = 1.0;
      if (primer_pos_ < kPrimerFadeFrames) {
        env = 0.5 * (1.0 - std::cos(kPi * static_cast<double>(primer_pos_) / kPrimerFadeFrames));
      } else if (primer_remaining_ <= kPrimerFadeFrames) {
        env =
            0.5 *
            (1.0 - std::cos(kPi * static_cast<double>(primer_remaining_ - 1) / kPrimerFadeFrames));
      }
      const float sample =
          static_cast<float>(kPrimerAmp * env * std::sin(kTwoPi * kPrimerFreqHz * t));
      out_l = sample;
      out_r = sample;
      ++primer_pos_;
      --primer_remaining_;
    } else if (cue_cursor_ < cue_frames_) {
      out_l = active_cue_[cue_cursor_ * 2u];
      out_r = active_cue_[cue_cursor_ * 2u + 1u];
      if (xfade_remaining_ > 0 && xfade_total_ > 0) {
        const size_t done = xfade_total_ - xfade_remaining_;
        const float alpha = static_cast<float>(done + 1) / static_cast<float>(xfade_total_);
        const float inv = 1.0f - alpha;
        out_l = xfade_from_l_ * inv + out_l * alpha;
        out_r = xfade_from_r_ * inv + out_r * alpha;
        --xfade_remaining_;
      }
      ++cue_cursor_;
      if (cue_cursor_ >= cue_frames_) {
        active_is_primary_ = false;
      }
    } else if (warm_hold_remaining_ > 0) {
      active_is_primary_ = false;
      if (keep_warm_) {
        warm_hold_remaining_ = kWarmHoldFrames;
      }
      if (warm_hold_remaining_ > kTailZeroDrainFrames) {
        const size_t until_drain = warm_hold_remaining_ - kTailZeroDrainFrames;
        double env = 1.0;
        if (warm_hold_pos_ < kPrimerFadeFrames) {
          env =
              0.5 * (1.0 - std::cos(kPi * static_cast<double>(warm_hold_pos_) / kPrimerFadeFrames));
        } else if (!keep_warm_ && until_drain <= kKeepAliveFadeOutFrames) {
          env = 0.5 * (1.0 - std::cos(kPi * static_cast<double>(until_drain - 1) /
                                      kKeepAliveFadeOutFrames));
        }
        const double t = static_cast<double>(warm_hold_pos_) / static_cast<double>(kSampleRate);
        const float s =
            static_cast<float>(kKeepAliveAmp * env * std::sin(kTwoPi * kKeepAliveFreqHz * t));
        out_l = s;
        out_r = s;
        ++warm_hold_pos_;
      } else {
        out_l = 0.0f;
        out_r = 0.0f;
      }
      if (!keep_warm_) {
        --warm_hold_remaining_;
        if (warm_hold_remaining_ == 0) {
          active_ = false;
        }
      }
    } else {
      active_ = false;
    }

    out_stereo[i * 2u] = out_l;
    out_stereo[i * 2u + 1u] = out_r;
    last_l_ = out_l;
    last_r_ = out_r;
  }

  return active_;
}

// ============================================================================
// SoundPlayer::Impl (Pre-Initialized Event-Driven WASAPI Render Engine)
// ============================================================================

struct SoundPlayer::Impl {
  mutable std::mutex mutex;
  bool dry_run = false;
  int volume_pct = 75;
  bool ptt_click_enabled = false;
  std::array<std::vector<uint8_t>, kCueCount> buffers;
  std::array<std::vector<float>, kCueCount> float_cues;

  // Pending trigger, Studio keep-warm, and idle standby handoff to render thread.
  bool has_pending_cue = false;
  bool keep_warm = false;
  bool standby = false;
  CueType pending_cue = CueType::Unmute;
  std::vector<float> pending_samples;

  HANDLE stop_event = nullptr;
  HANDLE wake_event = nullptr;
  HANDLE reroute_event = nullptr;
  HANDLE audio_ready_event = nullptr;
  std::thread render_thread;

  void start_render_thread() {
    stop_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    wake_event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    reroute_event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    audio_ready_event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (stop_event == nullptr || wake_event == nullptr || reroute_event == nullptr ||
        audio_ready_event == nullptr) {
      cleanup_events();
      return;
    }
    render_thread = std::thread([this]() { render_loop(); });
  }

  void stop_render_thread() {
    if (stop_event != nullptr) {
      SetEvent(stop_event);
    }
    if (render_thread.joinable()) {
      render_thread.join();
    }
    cleanup_events();
  }

  void cleanup_events() {
    auto close = [](HANDLE& h) {
      if (h != nullptr) {
        CloseHandle(h);
        h = nullptr;
      }
    };
    close(audio_ready_event);
    close(reroute_event);
    close(wake_event);
    close(stop_event);
  }

  void render_loop() {
    const HRESULT hr_co = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    const bool need_uninit = SUCCEEDED(hr_co);

    DWORD mmcss_task = 0;
    HANDLE mmcss_handle = AvSetMmThreadCharacteristicsW(L"Audio", &mmcss_task);

    IMMDeviceEnumerator* enumerator = nullptr;
    RenderNotificationClient* notify_client = nullptr;
    IMMDevice* device = nullptr;
    IAudioClient* audio_client = nullptr;
    IAudioRenderClient* render_client = nullptr;
    IAudioMeterInformation* endpoint_meter = nullptr;
    UINT32 buffer_frames = 0;
    RenderFormatInfo fmt_info{};
    bool stream_started = false;

    CueStreamMixer mixer;
    std::vector<float> stereo_scratch;
    stereo_scratch.reserve(4096);

    auto release_client = [&]() {
      if (audio_client != nullptr && stream_started) {
        audio_client->Stop();
        audio_client->Reset();
      }
      stream_started = false;
      buffer_frames = 0;
      if (endpoint_meter != nullptr) {
        endpoint_meter->Release();
        endpoint_meter = nullptr;
      }
      if (render_client != nullptr) {
        render_client->Release();
        render_client = nullptr;
      }
      if (audio_client != nullptr) {
        audio_client->Release();
        audio_client = nullptr;
      }
      if (device != nullptr) {
        device->Release();
        device = nullptr;
      }
    };

    auto open_client = [&]() -> bool {
      release_client();
      if (enumerator == nullptr) {
        return false;
      }

      HRESULT hr = enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &device);
      if (FAILED(hr) || device == nullptr) {
        return false;
      }

      hr = device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                            reinterpret_cast<void**>(&audio_client));
      if (FAILED(hr) || audio_client == nullptr) {
        release_client();
        return false;
      }

      // Preferred path: 48 kHz stereo float32 with WASAPI's built-in AUTOCONVERTPCM
      // resampler/matrix mixer (handles 44.1/48/96 kHz and 2.0/5.1/7.1 Nahimic/Surround endpoints
      // seamlessly).
      WAVEFORMATEX desired{};
      desired.wFormatTag = WAVE_FORMAT_IEEE_FLOAT;
      desired.nChannels = 2;
      desired.nSamplesPerSec = kDefaultSampleRate;
      desired.wBitsPerSample = 32;
      desired.nBlockAlign = 8;
      desired.nAvgBytesPerSec = kDefaultSampleRate * 8u;

      const DWORD auto_flags = AUDCLNT_STREAMFLAGS_EVENTCALLBACK |
                               AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM |
                               AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;
      hr = audio_client->Initialize(AUDCLNT_SHAREMODE_SHARED, auto_flags, kWasapiBufferDurationHns,
                                    0, &desired, nullptr);
      if (SUCCEEDED(hr)) {
        fmt_info = {kDefaultSampleRate, 2, true, false};
      } else {
        // Fallback: open directly in endpoint's native mix format.
        WAVEFORMATEX* mix_fmt = nullptr;
        hr = audio_client->GetMixFormat(&mix_fmt);
        if (SUCCEEDED(hr) && mix_fmt != nullptr && inspect_mix_format(mix_fmt, fmt_info)) {
          hr = audio_client->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_EVENTCALLBACK,
                                        kWasapiBufferDurationHns, 0, mix_fmt, nullptr);
        } else {
          hr = E_FAIL;
        }
        if (mix_fmt != nullptr) {
          CoTaskMemFree(mix_fmt);
        }
      }

      if (FAILED(hr)) {
        release_client();
        return false;
      }

      hr = audio_client->SetEventHandle(audio_ready_event);
      if (FAILED(hr)) {
        release_client();
        return false;
      }
      hr = audio_client->GetBufferSize(&buffer_frames);
      if (FAILED(hr) || buffer_frames == 0) {
        release_client();
        return false;
      }
      hr = audio_client->GetService(__uuidof(IAudioRenderClient),
                                    reinterpret_cast<void**>(&render_client));
      if (FAILED(hr) || render_client == nullptr) {
        release_client();
        return false;
      }
      // Best-effort peak meter activation to distinguish an already-active DAC (in-game)
      // from a cold/D3-sleeping endpoint (silent desktop).
      if (FAILED(device->Activate(__uuidof(IAudioMeterInformation), CLSCTX_ALL, nullptr,
                                  reinterpret_cast<void**>(&endpoint_meter)))) {
        endpoint_meter = nullptr;
      }
      return true;
    };

    auto pump_frames = [&](UINT32 frames_to_write, bool& out_keep_running) -> HRESULT {
      if (frames_to_write == 0 || render_client == nullptr) {
        out_keep_running = mixer.is_active();
        return S_OK;
      }

      BYTE* dst = nullptr;
      HRESULT hr = render_client->GetBuffer(frames_to_write, &dst);
      if (FAILED(hr) || dst == nullptr) {
        return hr;
      }

      if (fmt_info.sample_rate == kDefaultSampleRate) {
        stereo_scratch.resize(static_cast<size_t>(frames_to_write) * 2u);
        out_keep_running = mixer.render(stereo_scratch.data(), frames_to_write);

        if (fmt_info.is_float32) {
          auto* out_f = reinterpret_cast<float*>(dst);
          if (fmt_info.channels == 2) {
            std::memcpy(out_f, stereo_scratch.data(),
                        static_cast<size_t>(frames_to_write) * 2u * sizeof(float));
          } else {
            for (UINT32 i = 0; i < frames_to_write; ++i) {
              const float l = stereo_scratch[static_cast<size_t>(i) * 2u];
              const float r = stereo_scratch[static_cast<size_t>(i) * 2u + 1u];
              float* frame = out_f + static_cast<size_t>(i) * fmt_info.channels;
              frame[0] = l;
              if (fmt_info.channels >= 2) {
                frame[1] = r;
              }
              for (uint16_t ch = 2; ch < fmt_info.channels; ++ch) {
                frame[ch] = 0.0f;
              }
            }
          }
        } else if (fmt_info.is_pcm16) {
          auto* out_i = reinterpret_cast<int16_t*>(dst);
          for (UINT32 i = 0; i < frames_to_write; ++i) {
            const float l = std::clamp(stereo_scratch[static_cast<size_t>(i) * 2u], -1.0f, 1.0f);
            const float r =
                std::clamp(stereo_scratch[static_cast<size_t>(i) * 2u + 1u], -1.0f, 1.0f);
            int16_t* frame = out_i + static_cast<size_t>(i) * fmt_info.channels;
            frame[0] = static_cast<int16_t>(std::lround(l * 32767.0f));
            if (fmt_info.channels >= 2) {
              frame[1] = static_cast<int16_t>(std::lround(r * 32767.0f));
            }
            for (uint16_t ch = 2; ch < fmt_info.channels; ++ch) {
              frame[ch] = 0;
            }
          }
        }
      } else {
        // Fallback linear rate conversion when AUTOCONVERTPCM was unavailable.
        const double ratio =
            static_cast<double>(kDefaultSampleRate) / static_cast<double>(fmt_info.sample_rate);
        const size_t src_frames =
            std::max<size_t>(1, static_cast<size_t>(std::ceil(frames_to_write * ratio)));
        stereo_scratch.resize(src_frames * 2u);
        out_keep_running = mixer.render(stereo_scratch.data(), src_frames);

        for (UINT32 i = 0; i < frames_to_write; ++i) {
          const double pos = static_cast<double>(i) * ratio;
          const size_t i0 = std::min(static_cast<size_t>(pos), src_frames - 1);
          const size_t i1 = std::min(i0 + 1, src_frames - 1);
          const float frac = static_cast<float>(pos - static_cast<double>(i0));
          const float l = stereo_scratch[i0 * 2u] * (1.0f - frac) + stereo_scratch[i1 * 2u] * frac;
          const float r =
              stereo_scratch[i0 * 2u + 1u] * (1.0f - frac) + stereo_scratch[i1 * 2u + 1u] * frac;
          if (fmt_info.is_float32) {
            float* frame =
                reinterpret_cast<float*>(dst) + static_cast<size_t>(i) * fmt_info.channels;
            frame[0] = l;
            if (fmt_info.channels >= 2) frame[1] = r;
            for (uint16_t ch = 2; ch < fmt_info.channels; ++ch) frame[ch] = 0.0f;
          } else if (fmt_info.is_pcm16) {
            int16_t* frame =
                reinterpret_cast<int16_t*>(dst) + static_cast<size_t>(i) * fmt_info.channels;
            frame[0] = static_cast<int16_t>(std::lround(std::clamp(l, -1.0f, 1.0f) * 32767.0f));
            if (fmt_info.channels >= 2) {
              frame[1] = static_cast<int16_t>(std::lround(std::clamp(r, -1.0f, 1.0f) * 32767.0f));
            }
            for (uint16_t ch = 2; ch < fmt_info.channels; ++ch) frame[ch] = 0;
          }
        }
      }

      return render_client->ReleaseBuffer(frames_to_write, 0);
    };

    auto consume_pending_cue = [&](CueType& out_cue, std::vector<float>& out_samples) -> bool {
      std::lock_guard<std::mutex> lock(mutex);
      if (!has_pending_cue) {
        return false;
      }
      out_cue = pending_cue;
      out_samples = std::move(pending_samples);
      pending_samples.clear();
      has_pending_cue = false;
      return !out_samples.empty();
    };

    auto read_keep_warm = [&]() -> bool {
      std::lock_guard<std::mutex> lock(mutex);
      return keep_warm;
    };

    auto read_standby = [&]() -> bool {
      std::lock_guard<std::mutex> lock(mutex);
      return standby;
    };

    auto is_endpoint_already_playing = [&]() -> bool {
      if (endpoint_meter == nullptr) {
        return false;
      }
      float peak = 0.0f;
      if (SUCCEEDED(endpoint_meter->GetPeakValue(&peak))) {
        return peak > 1.0e-5f;
      }
      return false;
    };

    if (SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                   __uuidof(IMMDeviceEnumerator),
                                   reinterpret_cast<void**>(&enumerator))) &&
        enumerator != nullptr) {
      notify_client = new RenderNotificationClient(reroute_event);
      enumerator->RegisterEndpointNotificationCallback(notify_client);
      // Pre-initialize the default render endpoint unless starting directly in standby:
      // eliminates cold APO/session setup latency while holding zero OS sleep locks.
      if (!read_standby()) {
        open_client();
      }
    }

    auto start_stream_once = [&]() -> HRESULT {
      bool keep = true;
      HRESULT hr = pump_frames(buffer_frames, keep);
      if (SUCCEEDED(hr)) {
        hr = audio_client->Start();
      }
      return hr;
    };

    std::vector<float> trigger_samples;
    for (;;) {
      if (!stream_started) {
        HANDLE wait_handles[3] = {stop_event, wake_event, reroute_event};
        const DWORD w = WaitForMultipleObjects(3, wait_handles, FALSE, INFINITE);
        if (w == WAIT_OBJECT_0) {
          break;
        }
        if (w == WAIT_OBJECT_0 + 2) {
          if (read_standby() && !read_keep_warm()) {
            release_client();
            continue;
          }
          open_client();
          if (!read_keep_warm()) {
            continue;
          }
        } else if (w != WAIT_OBJECT_0 + 1) {
          break;
        }

        const bool want_warm = read_keep_warm();
        const bool in_standby = read_standby();
        CueType cue = CueType::Unmute;
        const bool have_cue = consume_pending_cue(cue, trigger_samples);
        if (!have_cue && !want_warm) {
          mixer.set_keep_warm(false);
          if (in_standby) {
            release_client();
          } else if (audio_client == nullptr) {
            open_client();
          }
          continue;
        }
        if (audio_client == nullptr && !open_client()) {
          continue;
        }

        mixer.set_keep_warm(want_warm);
        bool endpoint_active = false;
        if (have_cue) {
          endpoint_active = is_endpoint_already_playing();
          if (!mixer.trigger(cue, trigger_samples.data(), trigger_samples.size() / 2u,
                             /*stream_was_cold=*/true, endpoint_active)) {
            if (!want_warm) {
              continue;
            }
          }
        }

        HRESULT hr = start_stream_once();
        if (hr == AUDCLNT_E_DEVICE_INVALIDATED || hr == AUDCLNT_E_SERVICE_NOT_RUNNING) {
          if (open_client()) {
            mixer.reset();
            mixer.set_keep_warm(want_warm);
            if (have_cue) {
              endpoint_active = is_endpoint_already_playing();
              mixer.trigger(cue, trigger_samples.data(), trigger_samples.size() / 2u,
                            /*stream_was_cold=*/true, endpoint_active);
            }
            hr = start_stream_once();
          }
        }
        if (SUCCEEDED(hr)) {
          stream_started = true;
        } else {
          mixer.reset();
        }
      } else {
        HANDLE wait_handles[4] = {stop_event, wake_event, reroute_event, audio_ready_event};
        const DWORD w = WaitForMultipleObjects(4, wait_handles, FALSE, 100);
        if (w == WAIT_OBJECT_0) {
          break;
        }
        if (w == WAIT_OBJECT_0 + 2) {
          const bool want_warm = read_keep_warm();
          mixer.set_keep_warm(want_warm);
          const bool was_active = mixer.is_active();
          if (!was_active && !want_warm && read_standby()) {
            release_client();
            continue;
          }
          if (open_client() && was_active) {
            if (SUCCEEDED(start_stream_once())) {
              stream_started = true;
            }
          }
          continue;
        }
        if (w == WAIT_OBJECT_0 + 1) {
          mixer.set_keep_warm(read_keep_warm());
          CueType cue = CueType::Unmute;
          if (consume_pending_cue(cue, trigger_samples)) {
            mixer.trigger(cue, trigger_samples.data(), trigger_samples.size() / 2u,
                          /*stream_was_cold=*/false);
          }
        }

        if (audio_client == nullptr) {
          stream_started = false;
          mixer.reset();
          continue;
        }

        UINT32 padding = 0;
        HRESULT hr = audio_client->GetCurrentPadding(&padding);
        if (hr == AUDCLNT_E_DEVICE_INVALIDATED || hr == AUDCLNT_E_SERVICE_NOT_RUNNING) {
          open_client();
          mixer.reset();
          continue;
        }
        if (FAILED(hr)) {
          continue;
        }

        bool keep_running = mixer.is_active();
        if (padding < buffer_frames) {
          hr = pump_frames(buffer_frames - padding, keep_running);
          if (hr == AUDCLNT_E_DEVICE_INVALIDATED || hr == AUDCLNT_E_SERVICE_NOT_RUNNING) {
            open_client();
            mixer.reset();
            continue;
          }
        }

        if (!keep_running) {
          audio_client->Stop();
          audio_client->Reset();
          stream_started = false;
          if (read_standby() && !read_keep_warm()) {
            release_client();
          }
        }
      }
    }

    release_client();
    if (enumerator != nullptr) {
      if (notify_client != nullptr) {
        enumerator->UnregisterEndpointNotificationCallback(notify_client);
      }
      enumerator->Release();
      enumerator = nullptr;
    }
    if (notify_client != nullptr) {
      notify_client->Release();
      notify_client = nullptr;
    }
    if (mmcss_handle != nullptr) {
      AvRevertMmThreadCharacteristics(mmcss_handle);
    }
    if (need_uninit) {
      CoUninitialize();
    }
  }
};

// ============================================================================
// SoundPlayer
// ============================================================================

SoundPlayer::SoundPlayer(bool dry_run, bool initial_standby) : impl_(std::make_unique<Impl>()) {
  impl_->dry_run = dry_run;
  impl_->standby = initial_standby;
  configure(75, false);
  if (!dry_run) {
    impl_->start_render_thread();
  }
}

SoundPlayer::~SoundPlayer() {
  if (impl_ && !impl_->dry_run) {
    impl_->stop_render_thread();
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

  std::array<std::vector<float>, kCueCount> next_floats;
  for (size_t i = 0; i < kCueCount; ++i) {
    next_floats[i] = wav_bytes_to_float_stereo_48k(next_buffers[i]);
  }

  std::lock_guard<std::mutex> lock(impl_->mutex);
  impl_->volume_pct = clamped_vol;
  impl_->ptt_click_enabled = ptt_click_enabled;
  impl_->buffers = std::move(next_buffers);
  impl_->float_cues = std::move(next_floats);
}

void SoundPlayer::set_keep_warm(bool keep_warm) {
  HANDLE wake = nullptr;
  {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    if (impl_->keep_warm == keep_warm) {
      return;
    }
    impl_->keep_warm = keep_warm;
    if (impl_->dry_run) {
      return;
    }
    wake = impl_->wake_event;
  }

  if (wake != nullptr) {
    SetEvent(wake);
  }
}

void SoundPlayer::set_standby(bool standby) {
  HANDLE wake = nullptr;
  {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    if (impl_->standby == standby) {
      return;
    }
    impl_->standby = standby;
    if (impl_->dry_run) {
      return;
    }
    wake = impl_->wake_event;
  }

  if (wake != nullptr) {
    SetEvent(wake);
  }
}

bool SoundPlayer::is_standby() const {
  std::lock_guard<std::mutex> lock(impl_->mutex);
  return impl_->standby;
}

void SoundPlayer::play(CueType cue) {
  HANDLE wake = nullptr;
  {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    if (impl_->dry_run || impl_->volume_pct <= 0) {
      return;
    }
    if ((cue == CueType::PttOpen || cue == CueType::PttClose) && !impl_->ptt_click_enabled) {
      return;
    }

    const auto& pcm = impl_->float_cues[cue_index(cue)];
    if (pcm.empty()) {
      return;
    }

    // Do not let a queued PTT click overwrite an unconsumed Mute/Unmute cue.
    if (impl_->has_pending_cue && is_primary_cue(impl_->pending_cue) && !is_primary_cue(cue)) {
      return;
    }

    impl_->pending_cue = cue;
    impl_->pending_samples = pcm;
    impl_->has_pending_cue = true;
    wake = impl_->wake_event;
  }

  if (wake != nullptr) {
    SetEvent(wake);
  }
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
  mono.reserve(static_cast<size_t>(sample_rate / 4));

  switch (cue) {
    case CueType::Unmute:
      // Ascending two-note warm chime: C5 (523.25 Hz, 62 ms) -> 10 ms gap -> G5 (783.99 Hz, 92 ms)
      append_tone_segment(mono, sample_rate, 523.25, 62.0, 0.62, 0.18, 4.5, 8.5, 5.0);
      append_silence_segment(mono, sample_rate, 10.0);
      append_tone_segment(mono, sample_rate, 783.99, 92.0, 0.68, 0.18, 4.5, 9.5, 8.0);
      break;

    case CueType::Mute:
      // Descending two-note warm tone: D#5 (622.25 Hz, 64 ms) -> 10 ms gap -> F#4 (369.99 Hz, 98
      // ms)
      append_tone_segment(mono, sample_rate, 622.25, 64.0, 0.58, 0.12, 5.0, 8.0, 5.0);
      append_silence_segment(mono, sample_rate, 10.0);
      append_tone_segment(mono, sample_rate, 369.99, 98.0, 0.64, 0.10, 5.0, 8.5, 9.0);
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
    write_u16_le(wav, out_off, raw);
    write_u16_le(wav, out_off + 2, raw);
    out_off += 4;
  }

  return wav;
}

std::vector<float> SoundPlayer::wav_bytes_to_float_stereo_48k(const std::vector<uint8_t>& wav) {
  if (!validate_wav_header(wav)) {
    return {};
  }

  uint32_t src_rate = kDefaultSampleRate;
  size_t data_start = 0;
  size_t data_size = 0;

  size_t pos = 12;
  while (pos + 8 <= wav.size()) {
    const uint32_t chunk_size = read_u32_le(wav, pos + 4);
    const size_t chunk_end = pos + 8u + chunk_size;
    if (chunk_end > wav.size()) {
      return {};
    }
    if (fourcc_equals(wav, pos, "fmt ")) {
      src_rate = read_u32_le(wav, pos + 12);
    } else if (fourcc_equals(wav, pos, "data")) {
      data_start = pos + 8;
      data_size = chunk_size;
    }
    pos = chunk_end + (chunk_size & 1u);
  }

  if (data_size == 0 || src_rate == 0) {
    return {};
  }

  const size_t src_frames = data_size / 4u;  // 16-bit stereo = 4 bytes/frame
  std::vector<float> src(src_frames * 2u);
  for (size_t i = 0; i < src_frames; ++i) {
    const size_t off = data_start + i * 4u;
    const auto l = static_cast<int16_t>(read_u16_le(wav, off));
    const auto r = static_cast<int16_t>(read_u16_le(wav, off + 2u));
    src[i * 2u] = static_cast<float>(l) / 32768.0f;
    src[i * 2u + 1u] = static_cast<float>(r) / 32768.0f;
  }

  if (src_rate == kDefaultSampleRate) {
    return src;
  }

  // Linear resample custom WAV to 48 kHz stereo float32.
  const double ratio = static_cast<double>(src_rate) / static_cast<double>(kDefaultSampleRate);
  const size_t dst_frames = std::max<size_t>(
      1, static_cast<size_t>(std::llround(static_cast<double>(src_frames) / ratio)));
  std::vector<float> dst(dst_frames * 2u);
  for (size_t i = 0; i < dst_frames; ++i) {
    const double s_pos = static_cast<double>(i) * ratio;
    const size_t i0 = std::min(static_cast<size_t>(s_pos), src_frames - 1);
    const size_t i1 = std::min(i0 + 1, src_frames - 1);
    const float frac = static_cast<float>(s_pos - static_cast<double>(i0));
    dst[i * 2u] = src[i0 * 2u] * (1.0f - frac) + src[i1 * 2u] * frac;
    dst[i * 2u + 1u] = src[i0 * 2u + 1u] * (1.0f - frac) + src[i1 * 2u + 1u] * frac;
  }
  return dst;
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
