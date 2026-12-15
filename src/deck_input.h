#pragma once
// Edge-triggered keyboard action queue with dropped-KeyRelease recovery.
// Safe under Steam Deck Gamescope/XWayland and Windows WH_KEYBOARD_LL.
enum class TurboAction { None, Toggle, Faster, Slower, ToggleAudio };

struct TurboInput {
    bool held[256] = {};
    bool repeating[256] = {};
    unsigned firstDownMs[256] = {};
    TurboAction actions[256] = {};
    unsigned read = 0, write = 0, overflow = 0;

    void ClearHeld() {
        for (int i = 0; i < 256; ++i) {
            held[i] = false;
            repeating[i] = false;
        }
    }

    void Push(TurboAction action) {
        if (write - read == 256) { ++overflow; return; }
        actions[(write++) % 256] = action;
    }

    void Key(unsigned key, bool down, bool focused,
             unsigned toggleKey, unsigned fasterKey,
             unsigned slowerKey, unsigned audioToggleKey,
             unsigned eventMs = 0, unsigned repeatGuardMs = 200) {
        if (key >= 256) return;
        bool rising = false;
        if (down) {
            if (!held[key]) {
                held[key] = true;
                repeating[key] = false;
                firstDownMs[key] = eventMs;
                rising = true;
            } else {
                unsigned elapsed = eventMs - firstDownMs[key];
                if (!repeating[key] && repeatGuardMs > 0 && elapsed < repeatGuardMs) {
                    firstDownMs[key] = eventMs;
                    rising = true;
                } else {
                    repeating[key] = true;
                }
            }
        } else {
            held[key] = false;
            repeating[key] = false;
        }
        if (!rising || !focused) return;
        if (key == toggleKey) Push(TurboAction::Toggle);
        else if (key == fasterKey) Push(TurboAction::Faster);
        else if (key == slowerKey) Push(TurboAction::Slower);
        else if (key == audioToggleKey) Push(TurboAction::ToggleAudio);
    }

    TurboAction Pop() { return read == write ? TurboAction::None : actions[(read++) % 256]; }
};
