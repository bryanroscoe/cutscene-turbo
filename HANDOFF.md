# Steam Deck Install Handoff (cutscene-turbo v0.2.0)

## Context & Current State
- Both repos have been backed up as private GitHub repositories:
  - `https://github.com/bryanroscoe/ff-resonance-deck-turbo` (`main` @ `a3caac9`) — Steam Deck `dwmapi.dll` game-speed mod (`20261203n`, native audio only; old pump-thread WSOLA WASAPI hook from `74a55cd` was removed in `a1a7b8c`).
  - `https://github.com/bryanroscoe/cutscene-turbo` (`main` @ `c35c1a1` + this handoff) — cross-game Windows + Steam Deck (Proton) `version.dll` proxy that replaces the old audio hook with zero-pump-thread in-place WASAPI stretching (`sonic` default for speech, `signalsmith` optional), monotonic `IAudioClock` lockstep translation, Gamescope-safe HUD, and `bin/speedmod-run`.
- `cutscene-turbo` v0.2.0 has NOT been live-tested on the Steam Deck yet; all work so far passed in the native C++ + mock-`winepulse` test suite.

## Verified Build & Test Artifacts
- Native tests (`tests/test_suite.cpp`): **16/16 passed** (Sonic & Signalsmith DSP, hot-float clamp, 1.0x passthrough, 12ch CRI Atom fixed-period event stream at 1.5x/2.0x/4.0x with 0 underruns, toggle transitions, center-channel energy, clock translation).
- `ff-resonance-deck-turbo` (`tests/deck_input_test.cpp`): **passed**.
- Cross-compiled Windows x64 `version.dll` with Zig `0.15.2` (`./build.sh`):
  - Size: 427 KB (`PE32+` x86-64 DLL, all 17 `version.dll` proxy exports verified, zero external MinGW runtime DLL dependencies).
  - SHA-256: `f24caba543f3fdfcb5feb30ff3d2e8c9ecf1fc11e3d31994a18b63c7ca7ee262`
- Packaged Steam Deck bundle (`cutscene-turbo-v0.2.0-deck.tar.gz`):
  - SHA-256: `0ea7133d377ad788c042c8ac267170d23c2e076be7a6e08b4fa81cf64a6484bb`
  - Contains `cutscene-turbo/{version.dll, cutscene_turbo.ini, bin/speedmod-run, README.md, THIRD_PARTY.md}`.
  - Attached to GitHub Release `v0.2.0` on `bryanroscoe/cutscene-turbo` (along with standalone `version.dll`).

## Next Steps for Agent on Personal Mac
1. **Sync local repos (if present on this Mac):**
   - Check `~/Developer/cutscene-turbo` and `~/Developer/ff-resonance-deck-turbo` for any local uncommitted edits or newer commits before touching them.
   - Add `origin` remotes pointing to `https://github.com/bryanroscoe/cutscene-turbo.git` and `https://github.com/bryanroscoe/ff-resonance-deck-turbo.git` if missing, and reconcile with `origin/main`.
2. **Download (or rebuild) the Steam Deck bundle:**
   - Download from the private release:
     ```bash
     gh release download v0.2.0 -R bryanroscoe/cutscene-turbo -p cutscene-turbo-v0.2.0-deck.tar.gz
     shasum -a 256 cutscene-turbo-v0.2.0-deck.tar.gz
     ```
     (Expected: `0ea7133d377ad788c042c8ac267170d23c2e076be7a6e08b4fa81cf64a6484bb` — or rebuild locally with Zig 0.15.2 via `./build.sh`.)
3. **Connect to the Steam Deck via SSH** (using this Mac's saved Deck SSH host/keys) and confirm Final Fantasy Resonance is **closed**.
4. **Install `cutscene-turbo` on the Deck:**
   - Extract `cutscene-turbo-v0.2.0-deck.tar.gz` into `/home/deck/.local/share/` so `/home/deck/.local/share/cutscene-turbo/{version.dll,cutscene_turbo.ini,bin/speedmod-run}` is in place and `bin/speedmod-run` is executable.
5. **Cleanly remove the old `ff-resonance-deck-turbo` `dwmapi.dll` from the game directory:**
   - Do **not** run `dwmapi.dll` and `version.dll` together (both hook QPC and `F1`–`F4`, which would double-scale speed and conflict on hotkeys).
   - Check `/home/deck/.local/share/resonance-turbo/` (and `installed-files.json` if present) and remove only the installed `dwmapi.dll`, `turbo_config.ini`, `turbo_status.ini`, and any `dwmapi` assets from the Final Fantasy Resonance game directory. Keep `/home/deck/.local/share/resonance-turbo/` intact for rollback.
6. **Update Final Fantasy Resonance's Steam Launch Options:**
   - Replace `WINEDLLOVERRIDES="dwmapi=n,b" %command%` with:
     ```bash
     /home/deck/.local/share/cutscene-turbo/bin/speedmod-run %command%
     ```
   - Leave the Steam Input back-paddle bindings intact (`L4/R4/R5/L5 -> F1..F4` already match `cutscene_turbo.ini`).
7. **Live smoke test on Steam Deck:**
   - Verify `speedmod-run` links/copies `version.dll` into the `*-Win64-Shipping.exe` directory without clobbering anything.
   - Test in-game spoken dialogue & cutscenes at `1.5x` (`L5`/`F4`), toggle (`L4`/`F1`), step up/down (`R4`/`R5`), `sonic` vs `signalsmith` quality, and sleep/resume audio recovery.
   - Remove or update `HANDOFF.md` once the Steam Deck install and live verification are complete.
