<div align="center">

# OpenMic

**Ultra-lightweight native Windows voice-activated Push-to-Talk utility for competitive games.**

C++20 Win32 · Zero third-party dependencies · Click-filtering DSP VAD · Instant toggle mute · WASAPI cues · Corner HUD

[![Platform](https://img.shields.io/badge/platform-Windows%20x64-1a1a19?style=flat-square)](https://github.com/NessDan/open-mic/releases)
[![Language](https://img.shields.io/badge/C%2B%2B20-Win32%20Native-2ecc71?style=flat-square)](#build-from-source)
[![License](https://img.shields.io/badge/license-MIT-blue?style=flat-square)](LICENSE)

<br />

<img src="docs/screenshots/studio-transmitting.png" alt="OpenMic Studio transmitting (ON AIR)" width="540" />

</div>

---

OpenMic gives you hands-free voice activation inside games that only offer Push-to-Talk (or whose built-in open-mic lacks click filtering, mute cues, or clean toggle-mute behavior) — built for **Deadlock**, **CS2**, **Overwatch**, **Valorant**, **Apex Legends**, and **Marvel Rivals**.

## Install

### WinGet (Recommended)
```powershell
winget install NessDan.OpenMic
```
Once installed, launch OpenMic from Start / terminal with `open-mic`.

### Windows Installer (MSI)
Download `OpenMic-1.1.0-win-x64.msi` from [GitHub Releases](https://github.com/NessDan/open-mic/releases/latest) and double-click to install per-user (no UAC prompt required; adds **OpenMic** to your Start Menu, adds `open-mic` to `PATH`, and cleanly closes any running instance on upgrade or uninstall). Zero `.NET`, Electron, or VC++ Redistributable runtime required.

---

## Visual Tour

<table>
  <tr>
    <td align="center">
      <img src="docs/screenshots/studio-listening.png" alt="OpenMic Studio listening state" width="280" /><br />
      <sub><strong>Listening (Armed)</strong> — live dB meter, noise floor, and hysteresis gates</sub>
    </td>
    <td align="center">
      <img src="docs/screenshots/studio-muted.png" alt="OpenMic Studio muted state" width="280" /><br />
      <sub><strong>Muted</strong> — instant physical-key mute with visual &amp; audio confirmation</sub>
    </td>
    <td align="center">
      <img src="docs/screenshots/studio-tooltips.png" alt="OpenMic Studio contextual tooltips" width="280" /><br />
      <sub><strong>Contextual Tooltips</strong> — hover any control for plain-English explanations</sub>
    </td>
  </tr>
</table>

<p align="center">
  <img src="docs/screenshots/hud-overlay.png" alt="OpenMic click-through corner HUD pills (MIC MUTED and ON AIR)" width="640" /><br />
  <sub><strong>Click-Through Corner HUD</strong> — translucent premultiplied-ARGB pill (<code>Off</code> / <code>Muted Only</code> / <code>Always</code>) in any screen corner</sub>
</p>

---

## Features

- **Smart Click-Filtering VAD** — Zero-allocation DSP pipeline with an 80 Hz Butterworth high-pass filter, vocal-band vs. high-frequency transient split, crest-factor mechanical keyboard click rejection, dual-threshold hysteresis (`Open` / `Close` dB), hold tail, 30 s max-hold watchdog, and 3-second ambient auto-calibration.
- **Zero-Wake Desktop Standby & On-Demand Hooks** — Automatically sleeps microphone capture (`WasapiCapture`), releases idle audio endpoints, and unhooks both `WH_KEYBOARD_LL` and `WH_MOUSE_LL` when Studio is closed/minimized and no game is running—eliminating the Windows "Microphone in use" taskbar icon and Bluetooth HFP call-mode lock while keeping the mic warm across quick `Alt+Tab`s until your game exits.
- **Fullscreen Auto-Detect & Focus-Scoped HUD/Mute** — Defaults to **Fullscreen** mode: automatically detects any fullscreen or borderless-fullscreen game (plus your **Target Games** list even when windowed, while ignoring the Windows desktop, browsers, Discord, and media players) with zero anti-cheat-unsafe DLL hooks, and automatically hides the corner `MIC MUTED` HUD pill whenever you alt-tab to your desktop. Cycle to **Target Games** (`.exe` list + one-click **Add Game (3s)**) or **Global** (always-on mic) anytime. Supports same-key PTT/Mute intercept, optional mute-key swallowing, printable-key **Chat-Guard** (`Enter` / `Esc`), hold-to-cough-mute, and `atexit`/`WM_ENDSESSION` key-release safety.
- **Pre-Warmed WASAPI Audio Cues** — Event-driven WASAPI capture (`Pro Audio` MMCSS, `AutoMax` / `Left Ch1` / `Right Ch2` XLR-safe channel modes, USB hot-swap recovery) paired with a pre-warmed WASAPI cue mixer for instant 48 kHz stereo synthesized chimes (or custom `.wav` files) with zero first-cue wake delay.
- **Click-Through Corner HUD** — Borderless, hardware-friendly `WS_EX_TRANSPARENT | WS_EX_NOACTIVATE` layered overlay pill that never steals focus or captures clicks, automatically hidden on the Windows desktop when Focus Scope is `Fullscreen` or `Target Games`, and configurable for `Off`, `Muted Only`, or `Always` in any corner.
- **Studio UX** — Dark hardware control panel with a live 30 fps oscilloscope, contextual hover tooltips across every control, **mouse-wheel fine-tuning** on all sliders (`±0.5 dB`, `±10 ms`, `±1 ms`, `±5%`), **right-click reset to default** on sliders and **right-click undo/reset** on Target Games, plus automatic Windows startup path self-healing across upgrades.

---

## Measured Footprint (x64 Release)

| Metric | Measured Value |
| :--- | :--- |
| **Standalone executable** (`open-mic.exe`) | `593.0 KB` (static CRT `/MT`, zero VC++ Redist or external DLLs) |
| **Tray minimized** (CPU / RAM) | `0.00%` CPU · `0.55 MB` Working Set / `2.73 MB` Private |
| **Studio window open** (live 30 fps scope) | `1.87%` 1-core (`0.094%` Task Manager) · `25.26 MB` Working Set / `9.36 MB` Private |
| **VAD DSP CPU** (48 kHz / 10 ms frames) | `1.54 µs/frame` (`0.0154%` of 1 CPU core) |
| **Mouse hook wakeups** (keyboard mute key) | `0/sec` (on-demand `WH_MOUSE_LL`) |
| **Audio callback allocations / locks** | `0` (strictly zero-allocation, lock-free) |

---

## Quick Setup (Deadlock / CS2 / Overwatch / Valorant)

1. Launch `open-mic.exe`. Keep **Game PTT Key** on `F13` (default — invisible to normal typing) and **Mute Toggle Key** on `V` (default, swallowed in-game so `V` toggles mute cleanly).
2. Open your game's voice settings (**Settings → Audio → Push-to-Talk**), click the Push-to-Talk bind slot, then click **Bind in Game (3s)** in OpenMic Studio — OpenMic taps `F13` automatically after the 3-second countdown.
3. Click **Auto-Calibrate (3s)** while silent in your room to measure your ambient noise floor and set open/close thresholds automatically.
4. *(Optional)* Fine-tune any slider with the **mouse wheel**, or **right-click** a slider to snap it back to default. To add another game, click **Add Game (3s)** and alt-tab to the game during the countdown (right-click the Target Games box to undo).
5. Close (`X`) Studio to hide it quietly to the system tray in zero-mic standby (or Minimize (`_`) to keep it accessible in your Windows taskbar). Disable **Close to Tray** if you prefer Close (`X`) to quit OpenMic completely.

---

## CLI Reference

```powershell
open-mic --minimized               # Start directly in the system tray (--tray alias)
open-mic --toggle-mute             # Toggle mute on the running instance via IPC
open-mic --quit                    # Gracefully exit a running instance (--exit alias)
open-mic --version                 # Print version (OpenMic 1.1.0)
open-mic --help                    # Print CLI usage summary
open-mic --self-test               # Run dry-run health, DSP CPU, and RAM benchmark
open-mic --render-preview <dir>    # Export headless Studio and HUD preview PNGs
```

---

## Build from Source

Requires **CMake 3.20+** and **Visual Studio 2022** (`x64` Desktop C++ toolset):

```powershell
cmake -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
.\build\Release\open-mic.exe --self-test | Out-String
.\scripts\build-msi.ps1             # Build dist\OpenMic-1.1.0-win-x64.msi
```

---

## License

Released under the [MIT License](LICENSE) — Copyright (c) 2026 **NessDan**.
