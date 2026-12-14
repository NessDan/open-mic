# AGENTS.md

## Overview
OpenMic is an ultra-lightweight native Windows C++20 Win32 tray and studio utility (`< 10 MB` RAM in tray, `< 0.2%` CPU) built for competitive gamers (Deadlock, CS2, Overwatch, Valorant, etc.). It detects speech with a smart click-filtering DSP VAD to hold the in-game Push-to-Talk key automatically, while supporting instant physical-key mute toggles and synthesized audio cues.

## Stack & Layout
- **Toolchain**: Native C++20 Win32, `CMake` + MSVC Visual Studio 2022 (`x64`), zero third-party dependencies.
- `include/openmic/` — shared headers and module contracts (`types.h`, `config.h`, `vad.h`, `audio_capture.h`, `key_controller.h`, `sound_fx.h`, `ui_renderer.h`, `hud_overlay.h`, `app_window.h`).
- `src/` — module implementations:
  - `src/config/` — INI config serialization, startup registry, VK name mapping.
  - `src/vad/` — zero-allocation DSP voice activity detection and auto-calibration.
  - `src/audio/` — WASAPI capture and device enumeration.
  - `src/input/` — low-level keyboard/mouse hooks, focus tracking, PTT & mute controller.
  - `src/sound/` — synthesized PCM WAV audio cues and playback.
  - `src/ui/` — GDI/DIB studio UI renderer, HUD overlay pill, tray & main window.
  - `src/main.cpp` — WinMain entry point, single-instance IPC, CLI modes (`--minimized`, `--toggle-mute`, `--self-test`, `--render-preview`), and module wiring.
- `resources/` — DPI-aware manifest (`PerMonitorV2`), multi-size `.ico`, and Win32 resource/version script.
- `tools/` — native Windows Installer SDK MSI builder (`make_msi.cpp`) and CustomAction DLL (`msi_custom_action.cpp`).
- `scripts/` — MSI build helper (`build-msi.ps1`) and public GitHub + WinGet publisher (`publish-public-and-winget.ps1`).
- `tests/` — fast unit and headless rendering tests registered with CTest.

## Build & Test
```powershell
cmake -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
.\build\Release\open-mic.exe --self-test | Out-String
.\scripts\build-msi.ps1
```

## Conventions
- Fix root causes rather than adding bandaid retries or compensating workarounds.
- Keep tests fast, deterministic, quiet, and dry-run: never invoke real `SendInput` or `PlaySoundW` in automated tests.
- Keep the audio callback path strictly zero-allocation and lock-free.
- Preserve minimal resource usage (static `/MT` single-file exe with zero VC++ Redist deps, `< 3 MB` tray RAM, `~0.016%` VAD 1-core CPU).
- Keep all code `/W4` warning-free under MSVC and formatted cleanly with `.clang-format`.
- In Windows source files, keep `#include <windows.h>` separated by a blank line above other Win32 SDK headers so `clang-format` never sorts them before `<windows.h>`.

## Status

For work that runs past one sitting, keep `NOW.md` current so another session or another AI (Claude, Codex, Antigravity) can pick up at any moment. Rewrite it rather than appending to it: when a piece of work finishes, before a long run, and when usage is running low. Keep it to about 20 lines: the goal, the branch, what's done, what's next and open questions. In private repos, commit it with the work it describes; in public repos, exclude it locally via `.git/info/exclude` so scratchpad notes stay out of public history. Skip it for tasks that finish in one sitting.
