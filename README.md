# cutscene-turbo

Cross-game **Windows + Steam Deck (Proton)** cutscene & dialogue turbo mod (`version.dll` / `dwmapi.dll` proxy) with lockstep pitch-preserving real-time audio time-stretching.

Designed for single-player JRPGs and story-heavy games (*Final Fantasy*, *Persona*, *Dragon Quest*, *Octopath*, *Trails*, Unreal Engine 4/5, CRI Atom, Wwise, FMOD, Unity, and general Windows games). Automatically stays 100% inert if anti-cheat (`EasyAntiCheat`, `BattlEye`, `Vanguard`) or helper/crash-reporter processes are detected.

## Highlights
- **Dual drop-in proxies (`version.dll` + `dwmapi.dll`):** Works identically on **native Windows 10/11** and **Steam Deck / Proton**. Both `bin/speedmod-run` and `windows/install.ps1` automatically inspect the game's PE import table to pick whichever DLL the game imports (many UE5 Shipping binaries import `dwmapi.dll` instead of `version.dll`).
- **Fine-grained speed control (`0.25×` steps):** Step smoothly from **`1.25×` up to `4.0×`** (`1.5×` default).
- **Live Audio Speed-Up toggle (`F4` / Steam Deck `L5`):** Toggle pitch-preserving audio speed-up ON/OFF at any time without restarting — run exploration at `2×–4×` with untouched native `1.0×` music, then tap `L5`/`F4` to speed up dialogue in cutscenes.
- **Zero-pump-thread, in-place WASAPI hook ([src/wasapi_hook.h](src/wasapi_hook.h) + [src/wasapi_controller.h](src/wasapi_controller.h)):**
  - At `1.0×` (or when audio speed-up is toggled OFF): literal bit-exact passthrough — zero background audio thread, zero swapped event handles, zero error swallowing. Sleep/resume, Bluetooth headphones, and audio sink hot-plug recover natively.
  - At `> 1.0×`: stretches audio in-place inside `IAudioRenderClient::ReleaseBuffer`, leaves `GetCurrentPadding` native, uses a QPC-timed padding-driven extra wake for fixed-period `EVENTCALLBACK` streams (like CRI Atom / FAudio under Proton `winepulse.drv`), and translates `IAudioClock::GetPosition` / `IAudioClock2::GetDevicePosition` monotonically so pre-rendered video cutscenes stay in lockstep.
- **Pluggable pitch-preserving DSP ([src/stretcher.h](src/stretcher.h)):**
  - `bungee` (default, MPL-2.0): 4096-point PFFFT SIMD partial-tracking + transient partial suppression + joint stereo phase vocoder with automatic sparse-channel compaction (skips silent surround channels in 7.1.4 containers; ~0.4% RT CPU, warm bass/orchestral harmonics and minimal high-mid metallic coloration).
  - `signalsmith` (MIT): `80 ms / 20 ms` (`4×` overlap) polyphonic STFT phase vocoder with sparse-channel compaction.
  - `sonic` (Apache-2.0): ~25 ms latency speech TD-PSOLA with sinusoidal overlap-add.
  - `off`: skips WASAPI hook installation completely.
- **Gamescope-safe HUD & input ([src/deck_input.h](src/deck_input.h) + [src/hud.h](src/hud.h)):**
  - Zero-asset GDI+ vector speed pill mapped once per window with constant `SourceConstantAlpha=255` (prevents Gamescope/XWayland from dropping `KeyRelease` events).
  - **Cyan pill + audio bars** = audio speed-up ON · **Amber pill + slashed bars** = audio native `1.0×`.

## Controls (configurable in `cutscene_turbo.ini`)
| Action | Keyboard (Windows) | Suggested Steam Deck Back Paddle |
| --- | --- | --- |
| Toggle game speed-up ON/OFF | `F1` | `L4` |
| Faster (`+0.25×`, max `4.0×`) | `F2` | `R4` |
| Slower (`-0.25×`, min `1.25×`) | `F3` | `R5` |
| Toggle audio speed-up ON/OFF | `F4` | `L5` |

## Installation (Pre-built Releases)

Download the latest release from the [Releases](https://github.com/bryanroscoe/cutscene-turbo/releases) page.

### Steam Deck (SteamOS / Proton)
1. Extract `cutscene-turbo-v0.3.2-deck.tar.gz` into `~/.local/share/`:
   ```bash
   mkdir -p ~/.local/share
   tar -xzf cutscene-turbo-v0.3.2-deck.tar.gz -C ~/.local/share/
   ```
2. In Steam, open any single-player game's **Properties → Launch Options** and set:
   ```bash
   /home/deck/.local/share/cutscene-turbo/bin/speedmod-run %command%
   ```
3. Optional: in Steam Input, bind `L4`→`F1`, `R4`→`F2`, `R5`→`F3`, `L5`→`F4`.
4. Works on stock Proton, Proton Experimental, and GE-Proton without modifying Proton. `speedmod-run` will never overwrite an existing foreign `version.dll`/`dwmapi.dll` (such as Special K or OptiScaler) or a regular user `cutscene_turbo.ini`.

### Windows (PC)
1. Extract `cutscene-turbo-v0.3.2-windows.zip`.
2. Run PowerShell in the extracted folder targeting the game's executable directory (for Unreal games, the folder containing `*-Win64-Shipping.exe`):
   ```powershell
   .\windows\install.ps1 -GameDir "C:\Path\To\Game\Binaries\Win64"
   ```
   Or manually copy `version.dll` (or `dwmapi.dll` for UE5 games that don't import `version.dll`) and `cutscene_turbo.ini` next to the game's `.exe`.
3. To uninstall cleanly:
   ```powershell
   .\windows\install.ps1 -GameDir "C:\Path\To\Game\Binaries\Win64" -Uninstall
   ```

## Building & Testing from Source
```bash
# Run native C++ unit & mock-winepulse simulator tests (27 tests)
cc -O2 -DSONIC_USE_SIN -Ithird_party/sonic -c third_party/sonic/sonic.c -o /tmp/ct_sonic.o
cc -O2 -ffast-math -fno-finite-math-only -Ithird_party/bungee/pffft -c third_party/bungee/pffft/pffft.c -o /tmp/ct_pffft.o
cc -O2 -ffast-math -fno-finite-math-only -Ithird_party/bungee/pffft -c third_party/bungee/pffft/fftpack.c -o /tmp/ct_fftpack.o
c++ -O2 -Wall -Wextra -std=c++20 -fwrapv \
  -DBUNGEE_VISIBILITY= -DBUNGEE_SELF_TEST=0 -DBUNGEE_VERSION='"test"' -DEIGEN_DONT_PARALLELIZE=1 \
  -Isrc -Ithird_party/sonic -Ithird_party/signalsmith-stretch \
  -Ithird_party/bungee -Ithird_party/bungee/eigen -Ithird_party/bungee/pffft \
  tests/test_suite.cpp third_party/bungee/src/*.cpp \
  /tmp/ct_sonic.o /tmp/ct_pffft.o /tmp/ct_fftpack.o -o /tmp/cutscene-turbo-tests -lm \
  && /tmp/cutscene-turbo-tests

# Cross-compile Windows x64 version.dll + dwmapi.dll with Zig 0.15.2
./build.sh
```

## License
- Original `cutscene-turbo` code and releases: **All Rights Reserved** — see [LICENSE](LICENSE).
- Vendored third-party libraries under `third_party/` remain under their respective open-source licenses (BSD-2-Clause, BSD-like/FFTPACKv5, Apache-2.0, MIT, and MPL-2.0) — see [THIRD_PARTY.md](THIRD_PARTY.md).
