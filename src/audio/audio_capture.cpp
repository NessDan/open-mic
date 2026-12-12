#include "openmic/audio_capture.h"

namespace openmic {

struct WasapiCapture::Impl {
  bool running = false;
};

WasapiCapture::WasapiCapture() : impl_(std::make_unique<Impl>()) {}

WasapiCapture::~WasapiCapture() { stop(); }

bool WasapiCapture::start(const std::wstring& /*device_id*/, ChannelMode /*channel_mode*/,
                          AudioFrameCallback /*on_frame*/, DeviceStatusCallback /*on_status*/) {
  return false;
}

void WasapiCapture::stop() {
  if (impl_) {
    impl_->running = false;
  }
}

void WasapiCapture::set_device(const std::wstring& /*device_id*/, ChannelMode /*channel_mode*/) {}

void WasapiCapture::set_channel_mode(ChannelMode /*mode*/) {}

bool WasapiCapture::is_running() const { return impl_ && impl_->running; }

std::vector<AudioDeviceInfo> WasapiCapture::enumerate_capture_devices() { return {}; }

}  // namespace openmic
