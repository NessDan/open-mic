#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "openmic/types.h"

namespace openmic {

using AudioFrameCallback =
    std::function<void(const float* mono_samples, size_t count, uint32_t sample_rate)>;
using DeviceStatusCallback = std::function<void(bool connected, const std::wstring& device_name)>;

class WasapiCapture {
 public:
  WasapiCapture();
  ~WasapiCapture();

  WasapiCapture(const WasapiCapture&) = delete;
  WasapiCapture& operator=(const WasapiCapture&) = delete;

  bool start(const std::wstring& device_id, ChannelMode channel_mode, AudioFrameCallback on_frame,
             DeviceStatusCallback on_status);
  void stop();
  void set_device(const std::wstring& device_id, ChannelMode channel_mode);
  void set_channel_mode(ChannelMode mode);
  bool is_running() const;

  static std::vector<AudioDeviceInfo> enumerate_capture_devices();

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace openmic
