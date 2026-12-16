# cutscene-turbo

Cross-game **Windows + Steam Deck (Proton)** cutscene & dialogue turbo mod (`version.dll` proxy) with lockstep pitch-preserving real-time audio time-stretching.

Designed for single-player JRPGs (*Final Fantasy*, *Persona*, *Dragon Quest*, *Octopath*, *Trails*, Unreal Engine 4/5, CRI Atom, Wwise, FMOD, Square Enix `.sab`/`.mab`, and general Windows games). Stays 100% inert if anti-cheat (`EasyAntiCheat`, `BattlEye`, `Vanguard`) is detected.

## Architecture Highlights
- **Single drop-in `version.dll` proxy** — works identically on **native Windows 10/11** and **Steam Deck / Proton** (zero external PNG assets; self-contained GDI+ vector speed pill HUD).
- **Zero-pump-thread, in-place WASAPI hook (`src/wasapi_hook.h` + `src/wasapi_controller.h`):**
  - At `1.0×` (turbo OFF): literal passthrough — zero background audio thread, zero swapped event handles, zero COM `AddRef`/`Release` wrapping, zero error swallowing. Sleep/resume, Bluetooth headphones, and audio sink hot-plug recover natively.
  - At `> 1.0×` (turbo ON): stretches audio in-place inside `IAudioRenderClient::ReleaseBuffer`, keeps `GetCurrentPadding` native, uses a padding-driven extra wake (with duplicated event handle & per-period cap) for fixed-period `EVENTCALLBACK` streams (like CRI Atom / FAudio under Proton `winepulse.drv`), and translates `IAudioClock::GetPosition` / `IAudioClock2::GetDevicePosition` monotonically in byte units so pre-rendered video cutscenes stay in lockstep.
- **Pluggable pitch-preserving DSP (`src/stretcher.h`):**
  - `signalsmith` (default, MIT): polyphonic STFT phase vocoder (`presetDefault`, 120 ms / 30 ms, `splitComputation`), cleanest on orchestral game music + voiced dialogue together.
  - `sonic` (Apache-2.0): ~25 ms latency, <1% CPU, speech-oriented TD-PSOLA (sinusoidal overlap-add).
  - `off`: skips WASAPI hook installation completely.
- **Gamescope-safe controls & HUD (`src/deck_input.h` + `src/hud.h`):**
  - Single always-mapped layered HUD window with constant `SourceConstantAlpha=255` (swaps between speed pill and all-zero-alpha blank DIB so Gamescope/XWayland never drops `KeyRelease` events).
  - Timestamp repeat-guard recovery against dropped `KeyRelease` events; status-file I/O runs off the `WH_KEYBOARD_LL` thread with atomic rename.

## Controls (configurable in `cutscene_turbo.ini`)
- **F1 / Steam Deck L4:** Toggle turbo ON/OFF
- **F2 / Steam Deck R4:** Faster (`+0.25×`, up to `4.0×`)
- **F3 / Steam Deck R5:** Slower (`-0.25×`, down to `1.25×`)
- **F4 / Steam Deck L5:** Toggle audio speed-up ON/OFF live (cyan badge = audio sped up, amber badge = native `1.0×` audio)

## Installation
### Windows (PC)
Copy `version.dll` (and optionally `cutscene_turbo.ini`) next to the game's main `.exe` (for Unreal games, next to `*-Win64-Shipping.exe`), or run:
```powershell
.\windows\install.ps1 -GameDir "C:\Path\To\Game\Binaries\Win64"
```

### Steam Deck (SteamOS / Proton)
Copy `version.dll`, `cutscene_turbo.ini`, and `bin/speedmod-run` to `/home/deck/.local/share/cutscene-turbo/`, then set any game's Steam Launch Options to:
```bash
/home/deck/.local/share/cutscene-turbo/bin/speedmod-run %command%
```
Works on stock Proton, Proton Experimental, and GE-Proton without forking Proton.

## Building & Testing
```bash
# Run native C++ unit & mock-winepulse simulator tests
c++ -O2 -Wall -Wextra -std=c++17 -Isrc -Ithird_party/sonic -Ithird_party/signalsmith-stretch \
  tests/test_suite.cpp third_party/sonic/sonic.c -o /tmp/cutscene-turbo-tests && /tmp/cutscene-turbo-tests

# Cross-compile Windows x64 version.dll with Zig 0.15.2
./build.sh
```
