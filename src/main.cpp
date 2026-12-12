#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include "openmic/app_window.h"
#include "openmic/audio_capture.h"
#include "openmic/config.h"
#include "openmic/hud_overlay.h"
#include "openmic/key_controller.h"
#include "openmic/sound_fx.h"
#include "openmic/vad.h"

int WINAPI wWinMain(HINSTANCE /*hInstance*/, HINSTANCE /*hPrevInstance*/, PWSTR /*lpCmdLine*/,
                    int /*nCmdShow*/) {
  return 0;
}
