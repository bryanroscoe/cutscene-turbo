#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdint.h>
#include <vector>
#include <chrono>
#include <algorithm>

#include "deck_input.h"
#include "stretcher.h"
#include "wasapi_controller.h"

static constexpr double kPi = 3.14159265358979323846;

// Autocorrelation fundamental pitch estimator on channel 0 (80..480 Hz @ 48 kHz)
static double EstimateF0(const std::vector<float>& x, int ch, int sr) {
    int n = (int)x.size() / ch;
    int start = n / 4;
    int len = std::min(4096, n - start - 600);
    if (len < 512) return 0.0;
    int bestLag = 0;
    double bestCorr = -1e30;
    for (int lag = 100; lag <= 500; ++lag) {
        double dot = 0, e1 = 0, e2 = 0;
        for (int i = 0; i < len; ++i) {
            double a = x[(size_t)(start + i) * ch];
            double b = x[(size_t)(start + i + lag) * ch];
            dot += a * b; e1 += a * a; e2 += b * b;
        }
        double c = dot / sqrt(e1 * e2 + 1e-12);
        if (c > bestCorr) { bestCorr = c; bestLag = lag; }
    }
    return bestLag > 0 ? (double)sr / (double)bestLag : 0.0;
}

static void TestInputQueue() {
    TurboInput in;
    const unsigned F1 = 0x70, F2 = 0x71, F3 = 0x72, F4 = 0x73;
    unsigned t = 1000;
    for (int i = 0; i < 30; ++i) {
        in.Key(F1, true, true, F1, F2, F3, F4, t, 200); t += 35;
        in.Key(F1, false, true, F1, F2, F3, F4, t, 200); t += 35;
    }
    int toggles = 0;
    while (in.Pop() == TurboAction::Toggle) ++toggles;
    assert(toggles == 30);

    // Dropped KeyRelease followed by quick tap (<200ms) recovers
    in.Key(F1, true, true, F1, F2, F3, F4, 5000, 200);
    in.Key(F1, true, true, F1, F2, F3, F4, 5080, 200);
    in.Key(F1, false, true, F1, F2, F3, F4, 5120, 200);
    assert(in.Pop() == TurboAction::Toggle);
    assert(in.Pop() == TurboAction::Toggle);
    assert(in.Pop() == TurboAction::None);

    // Held-key OS auto-repeat (>=200ms, then 33ms repeats) must NOT double-fire
    in.Key(F1, true, true, F1, F2, F3, F4, 10000, 200);
    in.Key(F1, true, true, F1, F2, F3, F4, 10250, 200);
    in.Key(F1, true, true, F1, F2, F3, F4, 10283, 200);
    in.Key(F1, true, true, F1, F2, F3, F4, 10316, 200);
    in.Key(F1, false, true, F1, F2, F3, F4, 10400, 200);
    assert(in.Pop() == TurboAction::Toggle);
    assert(in.Pop() == TurboAction::None);
    printf("[PASS] TestInputQueue\n");
}

static void TestDspBackend(AudioDspMode mode, const char* name) {
    const int sr = 48000;
    const int ch = 2;
    const double f0 = 160.0; // Voice fundamental (300 samples/period)
    const int totalIn = sr * 2; // 2 seconds

    std::vector<float> src((size_t)totalIn * ch);
    for (int i = 0; i < totalIn; ++i) {
        double t = (double)i / sr;
        float v = 0.45f * (float)sin(2 * kPi * f0 * t)
                + 0.25f * (float)sin(2 * kPi * 2 * f0 * t + 0.4)
                + 0.12f * (float)sin(2 * kPi * 3 * f0 * t + 0.8);
        src[(size_t)i * ch + 0] = v;
        src[(size_t)i * ch + 1] = v;
    }

    double speeds[] = { 1.5, 2.0, 2.5 };
    for (double spd : speeds) {
        AudioStretcher st;
        assert(st.Init(mode, sr, ch));
        st.SetTempo(spd);
        std::vector<float> out;
        auto t0 = std::chrono::steady_clock::now();
        for (int pos = 0; pos < totalIn; pos += 480) {
            int n = std::min(480, totalIn - pos);
            st.Process(src.data() + (size_t)pos * ch, n, out);
        }
        auto t1 = std::chrono::steady_clock::now();
        double ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
        int outFrames = (int)out.size() / ch;
        double ratio = (double)totalIn / (double)outFrames;
        double estF0 = EstimateF0(out, ch, sr);
        bool finiteOk = true;
        for (float v : out) if (!isfinite(v)) { finiteOk = false; break; }
        assert(finiteOk);
        printf("  DSP %-11s @ %.1fx: outFrames=%d ratio=%.3fx estF0=%.1fHz cpu=%.2fms (%.2f%% RT)\n",
               name, spd, outFrames, ratio, estF0, ms, ms / 20.0);
        assert(fabs(ratio - spd) < 0.12);
        assert(fabs(estF0 - f0) < 6.0);
    }
    printf("[PASS] TestDspBackend(%s)\n", name);
}

// ============================================================================
// Exact Proton 11 winepulse.drv Simulator
// Models:
//   - bufferFrames = 1440 (30 ms), periodFrames = 480 (10 ms)
//   - Each 10 ms tick drains exactly min(480, heldFrames) and fires event once.
//   - Tracks Wine underruns (heldFrames == 0 on tick).
//   - Supports injecting AUDCLNT_E_DEVICE_INVALIDATED (-2004287484 = 0x88890004).
// ============================================================================
struct MockWinePulse {
    static constexpr int32_t kDeviceInvalidated = (int32_t)0x88890004;
    uint32_t bufFrames = 1440;
    uint32_t periodFrames = 480;
    uint32_t channels = 2;
    uint32_t heldFrames = 960; // initial 20 ms prefill
    uint64_t clockWrittenFrames = 960;
    uint32_t underruns = 0;
    bool invalidated = false;
    bool eventSignaled = false;
    std::vector<float> hwOut;
    std::vector<float> stageBuf;

    int32_t GetPadding(uint32_t* outPad) {
        if (invalidated) return kDeviceInvalidated;
        *outPad = heldFrames;
        return 0;
    }

    int32_t GetBuffer(uint32_t req, float** outPtr) {
        if (invalidated) return kDeviceInvalidated;
        assert(req <= bufFrames - heldFrames);
        stageBuf.assign((size_t)req * channels, 0.0f);
        *outPtr = stageBuf.data();
        return 0;
    }

    int32_t ReleaseBuffer(uint32_t commit, uint32_t flags) {
        (void)flags;
        // Note: like winepulse.drv, ReleaseBuffer does not fail on invalidated unless explicitly tested
        heldFrames += commit;
        clockWrittenFrames += commit;
        hwOut.insert(hwOut.end(), stageBuf.begin(), stageBuf.begin() + (size_t)commit * channels);
        return 0;
    }

    uint64_t GetClockPositionBytes() const {
        uint64_t played = clockWrittenFrames > heldFrames ? (clockWrittenFrames - heldFrames) : 0;
        return played * (uint64_t)channels * sizeof(float);
    }

    void Tick10ms() {
        if (heldFrames < periodFrames) {
            ++underruns;
            heldFrames = 0;
        } else {
            heldFrames -= periodFrames;
        }
        eventSignaled = true;
    }
};

// Test 1: 1.0x exact bit-identical passthrough (null test)
static void TestNullPassthrough1x() {
    MockWinePulse dev;
    dev.channels = 2;
    WasapiStreamController ctrl;
    assert(ctrl.Init(48000, 2, SampleFormat::Float32, 8, 1440, 480, AudioDspMode::Sonic));
    ctrl.hasEvent = true;

    std::vector<float> expected;
    uint64_t nowMs = 0;
    for (int tick = 0; tick < 50; ++tick) {
        dev.Tick10ms();
        nowMs += 10;
        float* ptr = nullptr;
        assert(dev.GetBuffer(480, &ptr) == 0);
        ctrl.OnGetBuffer(480, ptr);
        for (int i = 0; i < 480 * 2; ++i) {
            float v = (float)sin((double)(tick * 480 + i / 2) * 0.03);
            ptr[i] = v;
            expected.push_back(v);
        }
        int32_t hr = ctrl.OnReleaseBuffer(480, 0, 1.0, nowMs,
            [&](uint32_t c, uint32_t f) { return dev.ReleaseBuffer(c, f); },
            [&](uint32_t* p) { return dev.GetPadding(p); },
            [&]() { dev.eventSignaled = true; });
        assert(hr == 0);
    }
    assert(dev.underruns == 0);
    assert(ctrl.extraWakesSent.load() == 0);
    assert(dev.hwOut.size() == expected.size());
    for (size_t i = 0; i < expected.size(); ++i) {
        assert(dev.hwOut[i] == expected[i]); // Bit-exact!
    }
    printf("[PASS] TestNullPassthrough1x (bit-identical, 0 extra wakes)\n");
}

// Test 2: CRI Atom Class (b) fixed-period EVENTCALLBACK writer (480 frames/wake, never checks padding)
static void TestCriFixedPeriodEventStream(AudioDspMode mode, const char* name, double speed) {
    MockWinePulse dev;
    dev.channels = 12; // Exact FFRS 12ch 7.1.4 layout!
    WasapiStreamController ctrl;
    assert(ctrl.Init(48000, 12, SampleFormat::Float32, 48, 1440, 480, mode));
    ctrl.hasEvent = true;

    uint64_t sampleIdx = 0;
    uint64_t nowMs = 0;
    uint64_t appFrames = 0;
    uint64_t devFrames = 0;
    // Warm up 5 ticks at 1.0x
    for (int tick = 0; tick < 5; ++tick) {
        dev.Tick10ms(); nowMs += 10;
        float* ptr = nullptr;
        assert(dev.GetBuffer(480, &ptr) == 0);
        ctrl.OnGetBuffer(480, ptr);
        for (int i = 0; i < 480; ++i) {
            float v = 0.4f * (float)sin(2 * kPi * 150.0 * (double)(sampleIdx++) / 48000.0);
            for (int c = 0; c < 12; ++c) ptr[i * 12 + c] = v;
        }
        assert(ctrl.OnReleaseBuffer(480, 0, 1.0, nowMs,
            [&](uint32_t c, uint32_t f) { return dev.ReleaseBuffer(c, f); },
            [&](uint32_t* p) { return dev.GetPadding(p); },
            [&]() { dev.eventSignaled = true; }) == 0);
    }

    uint64_t appStart = ctrl.appFramesWritten.load();
    uint64_t devStart = ctrl.devFramesCommitted.load();
    uint32_t urStart = dev.underruns;

    // Run 150 ticks (1.5 real seconds) at target speed!
    for (int tick = 0; tick < 150; ++tick) {
        dev.Tick10ms();
        nowMs += 10;
        // CRI wakes as long as eventSignaled is true (auto-reset event)
        int guard = 0;
        while (dev.eventSignaled && ++guard < 20) {
            dev.eventSignaled = false;
            float* ptr = nullptr;
            // CRI always requests 480 frames without checking padding!
            assert(dev.GetBuffer(480, &ptr) == 0);
            ctrl.OnGetBuffer(480, ptr);
            for (int i = 0; i < 480; ++i) {
                float v = 0.4f * (float)sin(2 * kPi * 150.0 * (double)(sampleIdx++) / 48000.0);
                for (int c = 0; c < 12; ++c) ptr[i * 12 + c] = v;
            }
            int32_t hr = ctrl.OnReleaseBuffer(480, 0, speed, nowMs,
                [&](uint32_t c, uint32_t f) { return dev.ReleaseBuffer(c, f); },
                [&](uint32_t* p) { return dev.GetPadding(p); },
                [&]() { dev.eventSignaled = true; });
            assert(hr == 0);
        }
    }

    appFrames = ctrl.appFramesWritten.load() - appStart;
    devFrames = ctrl.devFramesCommitted.load() - devStart;
    double ratio = (double)appFrames / (double)devFrames;
    printf("  CRI 12ch (%-11s) @ %.1fx: app=%llu dev=%llu ratio=%.3fx wakes=%u underruns=%u\n",
           name, speed, (unsigned long long)appFrames, (unsigned long long)devFrames,
           ratio, ctrl.extraWakesSent.load(), dev.underruns - urStart);
    assert(dev.underruns - urStart == 0);
    assert(fabs(ratio - speed) < 0.12);
    printf("[PASS] TestCriFixedPeriodEventStream(%s, %.1fx)\n", name, speed);
}

// Test 3: Class (a) padding-checked writer (Unreal / Wwise style: writes free = buf - pad)
static void TestPaddingCheckedStream() {
    MockWinePulse dev;
    dev.channels = 2;
    WasapiStreamController ctrl;
    assert(ctrl.Init(48000, 2, SampleFormat::Float32, 8, 1440, 480, AudioDspMode::Sonic));
    ctrl.hasEvent = true;

    uint64_t sampleIdx = 0, nowMs = 0;
    for (int tick = 0; tick < 120; ++tick) {
        dev.Tick10ms(); nowMs += 10;
        int guard = 0;
        while (dev.eventSignaled && ++guard < 20) {
            dev.eventSignaled = false;
            uint32_t pad = 0;
            assert(dev.GetPadding(&pad) == 0);
            uint32_t freeFrames = dev.bufFrames - pad;
            if (freeFrames == 0) break;
            float* ptr = nullptr;
            assert(dev.GetBuffer(freeFrames, &ptr) == 0);
            ctrl.OnGetBuffer(freeFrames, ptr);
            for (uint32_t i = 0; i < freeFrames; ++i) {
                float v = 0.4f * (float)sin(2 * kPi * 160.0 * (double)(sampleIdx++) / 48000.0);
                ptr[i * 2] = v; ptr[i * 2 + 1] = v;
            }
            assert(ctrl.OnReleaseBuffer(freeFrames, 0, 2.0, nowMs,
                [&](uint32_t c, uint32_t f) { return dev.ReleaseBuffer(c, f); },
                [&](uint32_t* p) { return dev.GetPadding(p); },
                [&]() { dev.eventSignaled = true; }) == 0);
        }
    }
    double ratio = (double)ctrl.appFramesWritten.load() / (double)ctrl.devFramesCommitted.load();
    printf("  Padding-checked 2ch @ 2.0x: ratio=%.3fx underruns=%u\n", ratio, dev.underruns);
    assert(dev.underruns == 0);
    assert(fabs(ratio - 2.0) < 0.12);
    printf("[PASS] TestPaddingCheckedStream\n");
}

// Test 4: Sleep/Resume & AUDCLNT_E_DEVICE_INVALIDATED error propagation (no swallowing, no SetEvent after error)
static void TestDeviceInvalidationAndRecovery() {
    MockWinePulse dev;
    dev.channels = 2;
    WasapiStreamController ctrl;
    assert(ctrl.Init(48000, 2, SampleFormat::Float32, 8, 1440, 480, AudioDspMode::Sonic));
    ctrl.hasEvent = true;

    // Run 10 ticks at 2.0x
    uint64_t nowMs = 0;
    for (int tick = 0; tick < 10; ++tick) {
        dev.Tick10ms(); nowMs += 10;
        dev.eventSignaled = false;
        float* ptr = nullptr;
        assert(dev.GetBuffer(480, &ptr) == 0);
        ctrl.OnGetBuffer(480, ptr);
        assert(ctrl.OnReleaseBuffer(480, 0, 2.0, nowMs,
            [&](uint32_t c, uint32_t f) { return dev.ReleaseBuffer(c, f); },
            [&](uint32_t* p) { return dev.GetPadding(p); },
            [&]() { dev.eventSignaled = true; }) == 0);
    }

    // Simulate sleep/resume device invalidation!
    dev.invalidated = true;
    bool signaledAfterError = false;
    std::vector<float> dummyBuf(480 * 2, 0.1f);
    ctrl.OnGetBuffer(480, dummyBuf.data());
    int32_t hr = ctrl.OnReleaseBuffer(480, 0, 2.0, nowMs + 50000,
        [&](uint32_t c, uint32_t f) { return dev.ReleaseBuffer(c, f); },
        [&](uint32_t* p) { return dev.GetPadding(p); }, // returns DEVICE_INVALIDATED
        [&]() { signaledAfterError = true; });
    assert(hr == 0); // ReleaseBuffer succeeded, padding returned DEVICE_INVALIDATED
    assert(!signaledAfterError);
    assert(ctrl.state == WasapiStreamController::State::Bypass);
    assert(ctrl.deviceErrorEvents.load() >= 1);

    // Also test direct ReleaseBuffer failure propagation
    ctrl.state = WasapiStreamController::State::Active;
    ctrl.OnGetBuffer(480, dummyBuf.data());
    int32_t hr2 = ctrl.OnReleaseBuffer(480, 0, 2.0, nowMs + 50010,
        [&](uint32_t, uint32_t) -> int32_t { return MockWinePulse::kDeviceInvalidated; },
        [&](uint32_t* p) { return dev.GetPadding(p); },
        [&]() { signaledAfterError = true; });
    assert(hr2 == MockWinePulse::kDeviceInvalidated);
    assert(!signaledAfterError);
    assert(ctrl.state == WasapiStreamController::State::Bypass);
    printf("[PASS] TestDeviceInvalidationAndRecovery\n");
}

// Test 5: IAudioClock::GetPosition monotonic byte-unit translation across 1.0x -> 2.0x -> 1.0x -> Reset
static void TestClockTranslation() {
    MockWinePulse dev;
    dev.channels = 2;
    const uint64_t freqBytesPerSec = 48000ULL * 2ULL * sizeof(float); // 384000 bytes/sec
    WasapiStreamController ctrl;
    assert(ctrl.Init(48000, 2, SampleFormat::Float32, 8, 1440, 480, AudioDspMode::Sonic));
    ctrl.hasEvent = true;

    uint64_t prevPos = 0, nowMs = 0, sampleIdx = 0;
    for (int tick = 0; tick < 90; ++tick) {
        double spd = (tick < 20) ? 1.0 : (tick < 60 ? 2.0 : 1.0);
        dev.Tick10ms(); nowMs += 10;
        int guard = 0;
        while (dev.eventSignaled && ++guard < 20) {
            dev.eventSignaled = false;
            float* ptr = nullptr;
            if (dev.bufFrames - dev.heldFrames < 480) break;
            assert(dev.GetBuffer(480, &ptr) == 0);
            ctrl.OnGetBuffer(480, ptr);
            for (int i = 0; i < 480; ++i) {
                float v = 0.3f * (float)sin(2 * kPi * 150.0 * (double)(sampleIdx++) / 48000.0);
                ptr[i * 2] = v; ptr[i * 2 + 1] = v;
            }
            assert(ctrl.OnReleaseBuffer(480, 0, spd, nowMs,
                [&](uint32_t c, uint32_t f) { return dev.ReleaseBuffer(c, f); },
                [&](uint32_t* p) { return dev.GetPadding(p); },
                [&]() { dev.eventSignaled = true; }) == 0);
        }
        uint64_t rawBytes = dev.GetClockPositionBytes();
        uint64_t mappedBytes = ctrl.TranslateClockPosition(rawBytes, freqBytesPerSec);
        assert(mappedBytes >= prevPos); // Strictly monotonic across 1x -> 2x -> 1x!
        prevPos = mappedBytes;
    }
    // Mapped position should be strictly ahead of raw device position because of the 2x segment
    assert(prevPos > dev.GetClockPositionBytes());
    // Reset zeroes clock map
    ctrl.OnReset();
    assert(!ctrl.everStretched);
    assert(ctrl.TranslateClockPosition(12345, freqBytesPerSec) == 12345);
    printf("[PASS] TestClockTranslation (monotonic byte units + Reset)\n");
}

int main() {
    TestInputQueue();
    TestDspBackend(AudioDspMode::Sonic, "sonic");
    TestDspBackend(AudioDspMode::Signalsmith, "signalsmith");
    TestNullPassthrough1x();
    TestCriFixedPeriodEventStream(AudioDspMode::Sonic, "sonic", 1.5);
    TestCriFixedPeriodEventStream(AudioDspMode::Sonic, "sonic", 2.0);
    TestCriFixedPeriodEventStream(AudioDspMode::Signalsmith, "signalsmith", 1.5);
    TestCriFixedPeriodEventStream(AudioDspMode::Signalsmith, "signalsmith", 2.0);
    TestPaddingCheckedStream();
    TestDeviceInvalidationAndRecovery();
    TestClockTranslation();
    printf("\nALL CUTSCENE-TURBO TESTS PASSED!\n");
    return 0;
}
