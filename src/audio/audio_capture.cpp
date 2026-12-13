#include "openmic/audio_capture.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <audioclient.h>
#include <avrt.h>
#include <mmdeviceapi.h>
#include <mmreg.h>
#include <propidl.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace openmic {
namespace {

// Explicit GUID and PROPERTYKEY constants to avoid ksmedia/propkey linker dependencies.
constexpr GUID kSubformatIeeeFloat = {
    0x00000003, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71}};
constexpr GUID kSubformatPcm = {
    0x00000001, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71}};
constexpr PROPERTYKEY kPkeyDeviceFriendlyName = {
    {0xa45c254e, 0xdf1c, 0x4efd, {0x80, 0x20, 0x67, 0xd1, 0x46, 0xa8, 0x50, 0xe0}}, 14};

constexpr REFERENCE_TIME kCaptureBufferDuration100Ns = 100000;  // 10 ms
constexpr size_t kPreallocatedMonoSamples = 4096;

template <typename T>
class ComPtr {
 public:
  ComPtr() = default;
  ~ComPtr() { reset(); }

  ComPtr(const ComPtr&) = delete;
  ComPtr& operator=(const ComPtr&) = delete;

  ComPtr(ComPtr&& other) noexcept : ptr_(other.ptr_) { other.ptr_ = nullptr; }
  ComPtr& operator=(ComPtr&& other) noexcept {
    if (this != &other) {
      reset();
      ptr_ = other.ptr_;
      other.ptr_ = nullptr;
    }
    return *this;
  }

  void reset(T* new_ptr = nullptr) noexcept {
    if (ptr_ != nullptr) {
      ptr_->Release();
    }
    ptr_ = new_ptr;
  }

  T** put() noexcept {
    reset();
    return &ptr_;
  }

  T* get() const noexcept { return ptr_; }
  T* operator->() const noexcept { return ptr_; }
  explicit operator bool() const noexcept { return ptr_ != nullptr; }

 private:
  T* ptr_ = nullptr;
};

struct CoTaskMemDeleter {
  void operator()(void* ptr) const noexcept {
    if (ptr != nullptr) {
      CoTaskMemFree(ptr);
    }
  }
};

struct ScopedPropVariant {
  PROPVARIANT value{};
  ScopedPropVariant() { PropVariantInit(&value); }
  ~ScopedPropVariant() { PropVariantClear(&value); }
  ScopedPropVariant(const ScopedPropVariant&) = delete;
  ScopedPropVariant& operator=(const ScopedPropVariant&) = delete;
};

struct ScopedHandle {
  HANDLE handle = nullptr;
  ScopedHandle() = default;
  explicit ScopedHandle(HANDLE h) : handle(h) {}
  ~ScopedHandle() { reset(); }
  ScopedHandle(const ScopedHandle&) = delete;
  ScopedHandle& operator=(const ScopedHandle&) = delete;

  void reset(HANDLE new_handle = nullptr) noexcept {
    if (handle != nullptr) {
      CloseHandle(handle);
    }
    handle = new_handle;
  }

  explicit operator bool() const noexcept { return handle != nullptr; }
};

enum class SampleFormat {
  Unsupported,
  Float32,
  Pcm16,
  Pcm24Packed,
  Pcm32,  // Also covers MSB-aligned 24-bit PCM in a 32-bit container.
};

SampleFormat detect_sample_format(const WAVEFORMATEX* wf) noexcept {
  if (wf == nullptr || wf->nChannels == 0 || wf->nSamplesPerSec == 0) {
    return SampleFormat::Unsupported;
  }

  bool is_float = false;
  bool is_pcm = false;

  if (wf->wFormatTag == WAVE_FORMAT_IEEE_FLOAT) {
    is_float = true;
  } else if (wf->wFormatTag == WAVE_FORMAT_PCM) {
    is_pcm = true;
  } else if (wf->wFormatTag == WAVE_FORMAT_EXTENSIBLE &&
             wf->cbSize >= (sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX))) {
    const auto* ext = reinterpret_cast<const WAVEFORMATEXTENSIBLE*>(wf);
    if (IsEqualGUID(ext->SubFormat, kSubformatIeeeFloat)) {
      is_float = true;
    } else if (IsEqualGUID(ext->SubFormat, kSubformatPcm)) {
      is_pcm = true;
    }
  }

  if (is_float && wf->wBitsPerSample == 32) {
    return SampleFormat::Float32;
  }
  if (is_pcm) {
    if (wf->wBitsPerSample == 16) {
      return SampleFormat::Pcm16;
    }
    if (wf->wBitsPerSample == 24 && wf->nBlockAlign == static_cast<WORD>(wf->nChannels * 3)) {
      return SampleFormat::Pcm24Packed;
    }
    if (wf->wBitsPerSample == 32) {
      return SampleFormat::Pcm32;
    }
  }
  return SampleFormat::Unsupported;
}

inline float sanitize_float_sample(float sample) noexcept {
  uint32_t bits = 0;
  std::memcpy(&bits, &sample, sizeof(bits));
  return ((bits & 0x7F800000u) != 0x7F800000u) ? sample : 0.0f;
}

inline float read_sample(const uint8_t* frame_ptr, uint32_t channel, SampleFormat fmt) noexcept {
  switch (fmt) {
    case SampleFormat::Float32: {
      float sample = 0.0f;
      std::memcpy(&sample, frame_ptr + static_cast<size_t>(channel) * 4u, sizeof(sample));
      return sanitize_float_sample(sample);
    }
    case SampleFormat::Pcm16: {
      int16_t raw = 0;
      std::memcpy(&raw, frame_ptr + static_cast<size_t>(channel) * 2u, sizeof(raw));
      return static_cast<float>(raw) * (1.0f / 32768.0f);
    }
    case SampleFormat::Pcm24Packed: {
      const uint8_t* p = frame_ptr + static_cast<size_t>(channel) * 3u;
      const uint32_t u = (static_cast<uint32_t>(p[0]) << 8) | (static_cast<uint32_t>(p[1]) << 16) |
                         (static_cast<uint32_t>(p[2]) << 24);
      const int32_t s = static_cast<int32_t>(u);
      return static_cast<float>(s) * (1.0f / 2147483648.0f);
    }
    case SampleFormat::Pcm32: {
      int32_t raw = 0;
      std::memcpy(&raw, frame_ptr + static_cast<size_t>(channel) * 4u, sizeof(raw));
      return static_cast<float>(raw) * (1.0f / 2147483648.0f);
    }
    case SampleFormat::Unsupported:
    default:
      return 0.0f;
  }
}

void convert_and_downmix(const uint8_t* data, uint32_t frame_count, uint32_t channels,
                         uint32_t block_align, SampleFormat fmt, ChannelMode mode,
                         float* out_mono) noexcept {
  const uint32_t target_channel = (mode == ChannelMode::RightCh2) ? (channels > 1u ? 1u : 0u) : 0u;
  const bool use_auto_max = (mode == ChannelMode::AutoMax && channels > 1u);

  if (fmt == SampleFormat::Float32) {
    if (!use_auto_max) {
      const size_t ch_offset = static_cast<size_t>(target_channel) * 4u;
      const size_t stride = static_cast<size_t>(block_align);
      const uint8_t* src = data + ch_offset;
      for (uint32_t f = 0; f < frame_count; ++f) {
        float sample = 0.0f;
        std::memcpy(&sample, src, sizeof(sample));
        out_mono[f] = sanitize_float_sample(sample);
        src += stride;
      }
      return;
    }
    if (channels == 2u && block_align == 8u) {
      const uint8_t* src = data;
      for (uint32_t f = 0; f < frame_count; ++f) {
        float pair[2] = {0.0f, 0.0f};
        std::memcpy(pair, src, sizeof(pair));
        const float s0 = sanitize_float_sample(pair[0]);
        const float s1 = sanitize_float_sample(pair[1]);
        out_mono[f] = (std::fabs(s1) > std::fabs(s0)) ? s1 : s0;
        src += 8u;
      }
      return;
    }
  } else if (fmt == SampleFormat::Pcm16) {
    constexpr float kInv32768 = 1.0f / 32768.0f;
    if (!use_auto_max) {
      const size_t ch_offset = static_cast<size_t>(target_channel) * 2u;
      const size_t stride = static_cast<size_t>(block_align);
      const uint8_t* src = data + ch_offset;
      for (uint32_t f = 0; f < frame_count; ++f) {
        int16_t raw = 0;
        std::memcpy(&raw, src, sizeof(raw));
        out_mono[f] = static_cast<float>(raw) * kInv32768;
        src += stride;
      }
      return;
    }
    if (channels == 2u && block_align == 4u) {
      const uint8_t* src = data;
      for (uint32_t f = 0; f < frame_count; ++f) {
        int16_t pair[2] = {0, 0};
        std::memcpy(pair, src, sizeof(pair));
        const int32_t a0 = std::abs(static_cast<int32_t>(pair[0]));
        const int32_t a1 = std::abs(static_cast<int32_t>(pair[1]));
        out_mono[f] = static_cast<float>((a1 > a0) ? pair[1] : pair[0]) * kInv32768;
        src += 4u;
      }
      return;
    }
  }

  for (uint32_t f = 0; f < frame_count; ++f) {
    const uint8_t* frame_ptr = data + static_cast<size_t>(f) * static_cast<size_t>(block_align);
    if (use_auto_max) {
      float best = read_sample(frame_ptr, 0u, fmt);
      float best_abs = std::fabs(best);
      for (uint32_t c = 1u; c < channels; ++c) {
        const float candidate = read_sample(frame_ptr, c, fmt);
        const float cand_abs = std::fabs(candidate);
        if (cand_abs > best_abs) {
          best = candidate;
          best_abs = cand_abs;
        }
      }
      out_mono[f] = best;
    } else {
      out_mono[f] = read_sample(frame_ptr, target_channel, fmt);
    }
  }
}

std::wstring query_device_id(IMMDevice* device) {
  if (device == nullptr) {
    return {};
  }
  LPWSTR raw_id = nullptr;
  if (FAILED(device->GetId(&raw_id)) || raw_id == nullptr) {
    return {};
  }
  std::unique_ptr<wchar_t, CoTaskMemDeleter> guard(raw_id);
  return std::wstring(raw_id);
}

std::wstring query_device_friendly_name(IMMDevice* device) {
  if (device == nullptr) {
    return L"Microphone";
  }
  ComPtr<IPropertyStore> store;
  if (SUCCEEDED(device->OpenPropertyStore(STGM_READ, store.put())) && store) {
    ScopedPropVariant prop;
    if (SUCCEEDED(store->GetValue(kPkeyDeviceFriendlyName, &prop.value)) &&
        prop.value.vt == VT_LPWSTR && prop.value.pwszVal != nullptr &&
        prop.value.pwszVal[0] != L'\0') {
      return std::wstring(prop.value.pwszVal);
    }
  }
  return L"Microphone";
}

class DeviceNotificationClient final : public IMMNotificationClient {
 public:
  explicit DeviceNotificationClient(HANDLE reconnect_event) noexcept
      : reconnect_event_(reconnect_event) {}

  void set_tracking_state(bool connected, bool using_default, const std::wstring& active_id,
                          const std::wstring& desired_id) {
    std::lock_guard<std::mutex> lock(state_mutex_);
    connected_ = connected;
    using_default_ = using_default;
    active_id_ = active_id;
    desired_id_ = desired_id;
  }

  // IUnknown
  ULONG STDMETHODCALLTYPE AddRef() override {
    return static_cast<ULONG>(ref_count_.fetch_add(1, std::memory_order_relaxed) + 1);
  }

  ULONG STDMETHODCALLTYPE Release() override {
    const ULONG count = static_cast<ULONG>(ref_count_.fetch_sub(1, std::memory_order_acq_rel) - 1);
    if (count == 0) {
      delete this;
    }
    return count;
  }

  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
    if (ppv == nullptr) {
      return E_POINTER;
    }
    if (riid == __uuidof(IUnknown) || riid == __uuidof(IMMNotificationClient)) {
      *ppv = static_cast<IMMNotificationClient*>(this);
      AddRef();
      return S_OK;
    }
    *ppv = nullptr;
    return E_NOINTERFACE;
  }

  // IMMNotificationClient
  HRESULT STDMETHODCALLTYPE OnDeviceStateChanged(LPCWSTR pwstrDeviceId, DWORD dwNewState) override {
    if (pwstrDeviceId == nullptr) {
      return S_OK;
    }
    bool should_reconnect = false;
    {
      std::lock_guard<std::mutex> lock(state_mutex_);
      const bool matches_active = (!active_id_.empty() && active_id_ == pwstrDeviceId);
      const bool matches_desired = (!desired_id_.empty() && desired_id_ == pwstrDeviceId);
      if (!connected_ && dwNewState == DEVICE_STATE_ACTIVE) {
        should_reconnect = true;
      } else if (matches_active && dwNewState != DEVICE_STATE_ACTIVE) {
        should_reconnect = true;
      } else if (matches_desired && !matches_active && dwNewState == DEVICE_STATE_ACTIVE) {
        should_reconnect = true;
      }
    }
    if (should_reconnect) {
      signal_reconnect();
    }
    return S_OK;
  }

  HRESULT STDMETHODCALLTYPE OnDeviceAdded(LPCWSTR pwstrDeviceId) override {
    bool should_reconnect = false;
    {
      std::lock_guard<std::mutex> lock(state_mutex_);
      if (!connected_) {
        should_reconnect = true;
      } else if (pwstrDeviceId != nullptr && !desired_id_.empty() && desired_id_ == pwstrDeviceId &&
                 active_id_ != desired_id_) {
        should_reconnect = true;
      }
    }
    if (should_reconnect) {
      signal_reconnect();
    }
    return S_OK;
  }

  HRESULT STDMETHODCALLTYPE OnDeviceRemoved(LPCWSTR pwstrDeviceId) override {
    bool should_reconnect = false;
    {
      std::lock_guard<std::mutex> lock(state_mutex_);
      if (!connected_ ||
          (pwstrDeviceId != nullptr && !active_id_.empty() && active_id_ == pwstrDeviceId)) {
        should_reconnect = true;
      }
    }
    if (should_reconnect) {
      signal_reconnect();
    }
    return S_OK;
  }

  HRESULT STDMETHODCALLTYPE OnDefaultDeviceChanged(EDataFlow flow, ERole role,
                                                   LPCWSTR pwstrDefaultDeviceId) override {
    if (flow != eCapture || role != eConsole) {
      return S_OK;
    }
    bool should_reconnect = false;
    {
      std::lock_guard<std::mutex> lock(state_mutex_);
      const std::wstring new_id = (pwstrDefaultDeviceId != nullptr) ? pwstrDefaultDeviceId : L"";
      if (!connected_ || (using_default_ && new_id != active_id_)) {
        should_reconnect = true;
      }
    }
    if (should_reconnect) {
      signal_reconnect();
    }
    return S_OK;
  }

  HRESULT STDMETHODCALLTYPE OnPropertyValueChanged(LPCWSTR /*pwstrDeviceId*/,
                                                   const PROPERTYKEY /*key*/) override {
    return S_OK;
  }

 private:
  void signal_reconnect() noexcept {
    if (reconnect_event_ != nullptr) {
      SetEvent(reconnect_event_);
    }
  }

  std::atomic<ULONG> ref_count_{1};
  HANDLE reconnect_event_ = nullptr;
  std::mutex state_mutex_;
  bool connected_ = false;
  bool using_default_ = true;
  std::wstring active_id_;
  std::wstring desired_id_;
};

}  // namespace

struct WasapiCapture::Impl {
  std::atomic<bool> running{false};
  std::atomic<int> channel_mode{static_cast<int>(ChannelMode::AutoMax)};

  std::mutex device_mutex;
  std::wstring desired_device_id;

  AudioFrameCallback on_frame;
  DeviceStatusCallback on_status;

  ScopedHandle stop_event;
  ScopedHandle reconnect_event;
  ScopedHandle audio_event;
  std::thread capture_thread;

  bool last_status_valid = false;
  bool last_connected = false;
  std::wstring last_device_name;

  void report_status(bool connected, const std::wstring& device_name) {
    if (last_status_valid && last_connected == connected && last_device_name == device_name) {
      return;
    }
    last_status_valid = true;
    last_connected = connected;
    last_device_name = device_name;
    if (on_status) {
      on_status(connected, device_name);
    }
  }

  bool is_stop_requested() const noexcept {
    return stop_event && WaitForSingleObject(stop_event.handle, 0) == WAIT_OBJECT_0;
  }

  bool wait_for_reconnect_or_stop(DWORD timeout_ms) const noexcept {
    HANDLE handles[2] = {stop_event.handle, reconnect_event.handle};
    const DWORD wait_res = WaitForMultipleObjects(2, handles, FALSE, timeout_ms);
    return wait_res == WAIT_OBJECT_0;
  }

  void thread_main() {
    const HRESULT co_hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    const bool com_initialized = SUCCEEDED(co_hr);
    if (!com_initialized && co_hr != RPC_E_CHANGED_MODE) {
      report_status(false, L"Audio Init Failed");
      running.store(false, std::memory_order_release);
      return;
    }

    DWORD mmcss_task_index = 0;
    HANDLE mmcss_handle = AvSetMmThreadCharacteristicsW(L"Pro Audio", &mmcss_task_index);

    ComPtr<IMMDeviceEnumerator> enumerator;
    HRESULT hr =
        CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                         __uuidof(IMMDeviceEnumerator), reinterpret_cast<void**>(enumerator.put()));

    ComPtr<DeviceNotificationClient> notifier;
    bool notifier_registered = false;
    if (SUCCEEDED(hr) && enumerator) {
      notifier.reset(new DeviceNotificationClient(reconnect_event.handle));
      if (SUCCEEDED(enumerator->RegisterEndpointNotificationCallback(notifier.get()))) {
        notifier_registered = true;
      }
    }

    // Reusable capture conversion buffer allocated once outside the packet loop.
    std::vector<float> mono_buffer(kPreallocatedMonoSamples, 0.0f);

    while (!is_stop_requested()) {
      if (!enumerator) {
        report_status(false, L"Audio Unavailable");
        if (wait_for_reconnect_or_stop(1000)) {
          break;
        }
        hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                              __uuidof(IMMDeviceEnumerator),
                              reinterpret_cast<void**>(enumerator.put()));
        if (SUCCEEDED(hr) && enumerator && !notifier_registered) {
          notifier.reset(new DeviceNotificationClient(reconnect_event.handle));
          if (SUCCEEDED(enumerator->RegisterEndpointNotificationCallback(notifier.get()))) {
            notifier_registered = true;
          }
        }
        continue;
      }

      // Reset reconnect signal before snapshotting desired device so concurrent changes aren't
      // lost.
      ResetEvent(reconnect_event.handle);

      std::wstring target_id;
      {
        std::lock_guard<std::mutex> lock(device_mutex);
        target_id = desired_device_id;
      }

      ComPtr<IMMDevice> device;
      bool using_default = target_id.empty();
      if (!target_id.empty()) {
        hr = enumerator->GetDevice(target_id.c_str(), device.put());
        if (SUCCEEDED(hr) && device) {
          DWORD state = 0;
          if (FAILED(device->GetState(&state)) || state != DEVICE_STATE_ACTIVE) {
            device.reset();
          }
        }
      }

      if (!device) {
        using_default = true;
        hr = enumerator->GetDefaultAudioEndpoint(eCapture, eConsole, device.put());
      }

      if (FAILED(hr) || !device) {
        if (notifier) {
          notifier->set_tracking_state(false, using_default, L"", target_id);
        }
        report_status(false, L"No Microphone Detected");
        if (wait_for_reconnect_or_stop(INFINITE)) {
          break;
        }
        continue;
      }

      const std::wstring active_id = query_device_id(device.get());
      const std::wstring friendly_name = query_device_friendly_name(device.get());

      ComPtr<IAudioClient> audio_client;
      hr = device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                            reinterpret_cast<void**>(audio_client.put()));
      if (FAILED(hr) || !audio_client) {
        if (notifier) {
          notifier->set_tracking_state(false, using_default, L"", target_id);
        }
        report_status(false, L"No Microphone Detected");
        if (wait_for_reconnect_or_stop(500)) {
          break;
        }
        continue;
      }

      WAVEFORMATEX* raw_mix_format = nullptr;
      hr = audio_client->GetMixFormat(&raw_mix_format);
      std::unique_ptr<WAVEFORMATEX, CoTaskMemDeleter> mix_format(raw_mix_format);
      if (FAILED(hr) || !mix_format) {
        if (notifier) {
          notifier->set_tracking_state(false, using_default, L"", target_id);
        }
        report_status(false, L"Unsupported Audio Format");
        if (wait_for_reconnect_or_stop(500)) {
          break;
        }
        continue;
      }

      const SampleFormat sample_fmt = detect_sample_format(mix_format.get());
      if (sample_fmt == SampleFormat::Unsupported) {
        if (notifier) {
          notifier->set_tracking_state(false, using_default, L"", target_id);
        }
        report_status(false, L"Unsupported Audio Format");
        if (wait_for_reconnect_or_stop(500)) {
          break;
        }
        continue;
      }

      hr = audio_client->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_EVENTCALLBACK,
                                    kCaptureBufferDuration100Ns, 0, mix_format.get(), nullptr);
      if (FAILED(hr)) {
        // Fallback to engine-default shared-mode buffer size if 10 ms alignment was rejected.
        hr = audio_client->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_EVENTCALLBACK,
                                      0, 0, mix_format.get(), nullptr);
      }
      if (FAILED(hr)) {
        if (notifier) {
          notifier->set_tracking_state(false, using_default, L"", target_id);
        }
        report_status(false, L"Microphone Unavailable");
        if (wait_for_reconnect_or_stop(500)) {
          break;
        }
        continue;
      }

      ResetEvent(audio_event.handle);
      hr = audio_client->SetEventHandle(audio_event.handle);
      if (FAILED(hr)) {
        if (wait_for_reconnect_or_stop(500)) {
          break;
        }
        continue;
      }

      ComPtr<IAudioCaptureClient> capture_client;
      hr = audio_client->GetService(__uuidof(IAudioCaptureClient),
                                    reinterpret_cast<void**>(capture_client.put()));
      if (FAILED(hr) || !capture_client) {
        if (wait_for_reconnect_or_stop(500)) {
          break;
        }
        continue;
      }

      hr = audio_client->Start();
      if (FAILED(hr)) {
        if (wait_for_reconnect_or_stop(500)) {
          break;
        }
        continue;
      }

      if (notifier) {
        notifier->set_tracking_state(true, using_default, active_id, target_id);
      }
      report_status(true, friendly_name);

      const uint32_t sample_rate = mix_format->nSamplesPerSec;
      const uint32_t channels = mix_format->nChannels;
      const uint32_t block_align = mix_format->nBlockAlign;

      HANDLE wait_handles[3] = {stop_event.handle, reconnect_event.handle, audio_event.handle};
      bool stream_broken = false;

      while (!stream_broken) {
        const DWORD wait_res = WaitForMultipleObjects(3, wait_handles, FALSE, 2000);
        if (wait_res == WAIT_OBJECT_0) {
          break;  // Stop requested.
        }
        if (wait_res == WAIT_OBJECT_0 + 1) {
          break;  // Device change or explicit switch requested.
        }
        if (wait_res == WAIT_TIMEOUT) {
          UINT32 pending = 0;
          if (FAILED(capture_client->GetNextPacketSize(&pending))) {
            stream_broken = true;
          }
          continue;
        }
        if (wait_res != WAIT_OBJECT_0 + 2) {
          break;
        }

        UINT32 packet_frames = 0;
        while (true) {
          hr = capture_client->GetNextPacketSize(&packet_frames);
          if (FAILED(hr)) {
            stream_broken = true;
            break;
          }
          if (packet_frames == 0) {
            break;
          }

          BYTE* packet_data = nullptr;
          UINT32 frames_read = 0;
          DWORD buffer_flags = 0;
          hr = capture_client->GetBuffer(&packet_data, &frames_read, &buffer_flags, nullptr,
                                         nullptr);
          if (FAILED(hr)) {
            stream_broken = true;
            break;
          }

          if (frames_read > 0) {
            if (mono_buffer.size() < frames_read) {
              mono_buffer.resize(frames_read);
            }
            if ((buffer_flags & AUDCLNT_BUFFERFLAGS_SILENT) != 0 || packet_data == nullptr) {
              std::fill_n(mono_buffer.data(), frames_read, 0.0f);
            } else {
              const auto mode =
                  static_cast<ChannelMode>(channel_mode.load(std::memory_order_relaxed));
              convert_and_downmix(packet_data, frames_read, channels, block_align, sample_fmt, mode,
                                  mono_buffer.data());
            }

            if (on_frame) {
              on_frame(mono_buffer.data(), static_cast<size_t>(frames_read), sample_rate);
            }
          }

          hr = capture_client->ReleaseBuffer(frames_read);
          if (FAILED(hr)) {
            stream_broken = true;
            break;
          }
        }
      }

      audio_client->Stop();
    }

    if (enumerator && notifier_registered && notifier) {
      enumerator->UnregisterEndpointNotificationCallback(notifier.get());
    }
    notifier.reset();
    enumerator.reset();

    if (mmcss_handle != nullptr) {
      AvRevertMmThreadCharacteristics(mmcss_handle);
    }
    if (com_initialized) {
      CoUninitialize();
    }
    running.store(false, std::memory_order_release);
  }
};

WasapiCapture::WasapiCapture() : impl_(std::make_unique<Impl>()) {}

WasapiCapture::~WasapiCapture() { stop(); }

bool WasapiCapture::start(const std::wstring& device_id, ChannelMode channel_mode,
                          AudioFrameCallback on_frame, DeviceStatusCallback on_status) {
  if (!impl_) {
    return false;
  }
  stop();

  impl_->stop_event.reset(CreateEventW(nullptr, TRUE, FALSE, nullptr));
  impl_->reconnect_event.reset(CreateEventW(nullptr, FALSE, FALSE, nullptr));
  impl_->audio_event.reset(CreateEventW(nullptr, FALSE, FALSE, nullptr));
  if (!impl_->stop_event || !impl_->reconnect_event || !impl_->audio_event) {
    impl_->stop_event.reset();
    impl_->reconnect_event.reset();
    impl_->audio_event.reset();
    return false;
  }

  {
    std::lock_guard<std::mutex> lock(impl_->device_mutex);
    impl_->desired_device_id = device_id;
  }
  impl_->channel_mode.store(static_cast<int>(channel_mode), std::memory_order_relaxed);
  impl_->on_frame = std::move(on_frame);
  impl_->on_status = std::move(on_status);
  impl_->last_status_valid = false;
  impl_->last_connected = false;
  impl_->last_device_name.clear();

  impl_->running.store(true, std::memory_order_release);
  impl_->capture_thread = std::thread(&Impl::thread_main, impl_.get());
  return true;
}

void WasapiCapture::stop() {
  if (!impl_) {
    return;
  }
  if (impl_->stop_event) {
    SetEvent(impl_->stop_event.handle);
  }
  if (impl_->capture_thread.joinable()) {
    impl_->capture_thread.join();
  }
  impl_->running.store(false, std::memory_order_release);
  impl_->stop_event.reset();
  impl_->reconnect_event.reset();
  impl_->audio_event.reset();
  impl_->on_frame = nullptr;
  impl_->on_status = nullptr;
}

void WasapiCapture::set_device(const std::wstring& device_id, ChannelMode channel_mode) {
  if (!impl_) {
    return;
  }
  impl_->channel_mode.store(static_cast<int>(channel_mode), std::memory_order_relaxed);
  {
    std::lock_guard<std::mutex> lock(impl_->device_mutex);
    impl_->desired_device_id = device_id;
  }
  if (impl_->reconnect_event) {
    SetEvent(impl_->reconnect_event.handle);
  }
}

void WasapiCapture::set_channel_mode(ChannelMode mode) {
  if (!impl_) {
    return;
  }
  impl_->channel_mode.store(static_cast<int>(mode), std::memory_order_relaxed);
}

bool WasapiCapture::is_running() const {
  return impl_ && impl_->running.load(std::memory_order_acquire);
}

std::vector<AudioDeviceInfo> WasapiCapture::enumerate_capture_devices() {
  std::vector<AudioDeviceInfo> devices;

  const HRESULT co_hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
  const bool com_initialized = SUCCEEDED(co_hr);
  if (!com_initialized && co_hr != RPC_E_CHANGED_MODE) {
    return devices;
  }

  {
    ComPtr<IMMDeviceEnumerator> enumerator;
    HRESULT hr =
        CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                         __uuidof(IMMDeviceEnumerator), reinterpret_cast<void**>(enumerator.put()));
    if (SUCCEEDED(hr) && enumerator) {
      std::wstring default_id;
      ComPtr<IMMDevice> default_device;
      if (SUCCEEDED(
              enumerator->GetDefaultAudioEndpoint(eCapture, eConsole, default_device.put())) &&
          default_device) {
        default_id = query_device_id(default_device.get());
      }

      ComPtr<IMMDeviceCollection> collection;
      if (SUCCEEDED(
              enumerator->EnumAudioEndpoints(eCapture, DEVICE_STATE_ACTIVE, collection.put())) &&
          collection) {
        UINT count = 0;
        if (SUCCEEDED(collection->GetCount(&count))) {
          devices.reserve(count);
          for (UINT i = 0; i < count; ++i) {
            ComPtr<IMMDevice> dev;
            if (FAILED(collection->Item(i, dev.put())) || !dev) {
              continue;
            }
            AudioDeviceInfo info;
            info.id = query_device_id(dev.get());
            info.friendly_name = query_device_friendly_name(dev.get());
            info.is_default = (!default_id.empty() && info.id == default_id);
            if (!info.id.empty()) {
              devices.push_back(std::move(info));
            }
          }
        }
      }
    }
  }

  if (com_initialized) {
    CoUninitialize();
  }

  std::stable_partition(devices.begin(), devices.end(),
                        [](const AudioDeviceInfo& d) { return d.is_default; });
  return devices;
}

}  // namespace openmic
