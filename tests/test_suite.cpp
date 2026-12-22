#ifdef NDEBUG
#error "The test suite requires assertions. Compile test_suite.cpp without -DNDEBUG."
#endif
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

    // F4 triggers ToggleAudio (live audio speed-up toggle)
    in.Key(F4, true, true, F1, F2, F3, F4, 11000, 200);
    in.Key(F4, false, true, F1, F2, F3, F4, 11050, 200);
    assert(in.Pop() == TurboAction::ToggleAudio);
    assert(in.Pop() == TurboAction::None);
    printf("[PASS] TestInputQueue\n");
}

static void TestDspBackend(AudioDspMode mode, const char* name, float rightGain = 1.0f) {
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
        src[(size_t)i * ch + 1] = v * rightGain;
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
        double eIn = 0.0, eOut = 0.0;
        for (int i = totalIn / 4; i < (totalIn * 3) / 4; ++i) {
            double v = src[(size_t)i * ch];
            eIn += v * v;
        }
        double rmsIn = sqrt(eIn / (double)(totalIn / 2));
        for (int i = outFrames / 4; i < (outFrames * 3) / 4; ++i) {
            double v = out[(size_t)i * ch];
            eOut += v * v;
        }
        double rmsOut = sqrt(eOut / (double)(outFrames / 2));
        double gainRatio = rmsOut / (rmsIn + 1e-12);
        for (float v : out) if (!isfinite(v)) { finiteOk = false; break; }
        assert(finiteOk);
        printf("  DSP %-11s @ %.1fx: outFrames=%d ratio=%.3fx estF0=%.1fHz gain=%.3f cpu=%.2fms (%.2f%% RT)\n",
               name, spd, outFrames, ratio, estF0, gainRatio, ms, ms / 20.0);
        assert(fabs(ratio - spd) < 0.12);
        assert(fabs(estF0 - f0) < 6.0);
        assert(gainRatio > 0.80 && gainRatio < 1.20);
        for (int i = outFrames / 4; i < (outFrames * 3) / 4; ++i)
            assert(fabs(out[(size_t)i * ch] * rightGain - out[(size_t)i * ch + 1]) < 0.01);
    }
    printf("[PASS] TestDspBackend(%s, right channel x%.2f)\n", name, rightGain);
}

static double ToneRms(const std::vector<float>& x, size_t from) {
    double energy = 0;
    for (size_t i = from; i < x.size(); ++i) energy += x[i] * x[i];
    return sqrt(energy / (double)(x.size() - from));
}

// Bungee's stream restarts before its 32-bit input position can overflow.
static void TestBungeeRestart() {
    AudioStretcher st;
    assert(st.Init(AudioDspMode::Bungee, 48000, 2));
    st.SetTempo(2.0);
    st.SetBungeeRestartFrame(48000);
    std::vector<float> in(480 * 2), out;
    double requested = 0;
    for (int block = 0; block < 180; ++block) {
        for (int i = 0; i < 480; ++i)
            in[2*i] = in[2*i+1] = .4f * (float)sin(2*kPi*160*(block*480+i)/48000);
        st.Process(in.data(), 480, out);
        requested += 240;
        assert(fabs(out.size()/2.0 - requested) < 1.000001);
    }
    // The restart itself costs one short gap while the new stream fills.
    int gaps = 0, silent = 0, longest = 0;
    for (size_t i = 9600; i < out.size(); i += 2) {
        silent = fabs(out[i]) < 1e-3f ? silent + 1 : 0;
        if (silent == 240) ++gaps;
        longest = std::max(longest, silent);
    }
    printf("  Bungee restart: %d gap, %.1f ms\n", gaps, longest / 48.0);
    assert(gaps == 1 && longest < 9600);
    const double rms = ToneRms(out, out.size() - 9600);
    assert(rms > .25 && rms < .32);
    printf("[PASS] TestBungeeRestart\n");
}

// Sparse 12ch surround compaction test (like FFRS 7.1.4 with only L/R active, then Center wakes up)
static void TestSparseSurround(AudioDspMode mode, const char* name) {
    const int sr = 48000, ch = 12;
    AudioStretcher st;
    assert(st.Init(mode, sr, ch));
    st.SetTempo(2.0);
    assert(st.ActiveChannels() == 0);

    // 1) Feed silent 12ch frames -> stays at 0 active channels
    std::vector<float> buf((size_t)480 * ch, 0.0f), out;
    st.Process(buf.data(), 480, out);
    assert(st.ActiveChannels() == 0);

    // 2) Feed stereo L/R only (ch 0, 1) inside 12ch -> compacts to 2 active channels!
    for (int b = 0; b < 20; ++b) {
        std::fill(buf.begin(), buf.end(), 0.0f);
        for (int i = 0; i < 480; ++i) {
            float v = 0.4f * (float)sin(2 * kPi * 160.0 * (double)(b * 480 + i) / sr);
            buf[(size_t)i * ch + 0] = v;
            buf[(size_t)i * ch + 1] = v;
        }
        st.Process(buf.data(), 480, out);
    }
    assert(st.ActiveChannels() == 2);
    // Verify inactive channels remain exact 0.0f
    size_t outFrames = out.size() / ch;
    for (size_t i = 0; i < outFrames; ++i) {
        for (int c = 2; c < ch; ++c) assert(out[i * ch + c] == 0.0f);
    }

    // 3) Wake up Center channel (ch 2) -> expands cleanly to 3 active channels
    for (int b = 0; b < 10; ++b) {
        std::fill(buf.begin(), buf.end(), 0.0f);
        for (int i = 0; i < 480; ++i) {
            float v = 0.4f * (float)sin(2 * kPi * 160.0 * (double)(b * 480 + i) / sr);
            buf[(size_t)i * ch + 0] = v;
            buf[(size_t)i * ch + 1] = v;
            buf[(size_t)i * ch + 2] = v;
        }
        st.Process(buf.data(), 480, out);
    }
    assert(st.ActiveChannels() == 3);
    printf("[PASS] TestSparseSurround(%s) (0 -> 2 -> 3 active channels in 12ch)\n", name);
}

// H2 regression test: hot float mixes (>1.0) into Sonic must NEVER wrap int16 into loud clicks!
static void TestSonicHotFloatNoWrap() {
    const int sr = 48000, ch = 2, totalIn = sr;
    std::vector<float> src((size_t)totalIn * ch);
    for (int i = 0; i < totalIn; ++i) {
        // 1.35f peak sine wave (exceeds 1.0f, simulating loud game mix before OS limiter)
        float v = 1.35f * (float)sin(2 * kPi * 160.0 * (double)i / sr);
        src[(size_t)i * ch + 0] = v;
        src[(size_t)i * ch + 1] = v;
    }
    AudioStretcher st;
    assert(st.Init(AudioDspMode::Sonic, sr, ch));
    st.SetTempo(2.0);
    std::vector<float> out;
    for (int pos = 0; pos < totalIn; pos += 480) {
        st.Process(src.data() + (size_t)pos * ch, std::min(480, totalIn - pos), out);
    }
    int outFrames = (int)out.size() / ch;
    assert(outFrames > sr / 3);
    int hugeJumps = 0;
    float maxJump = 0.0f;
    for (int i = 1; i < outFrames; ++i) {
        float d = fabsf(out[(size_t)i * ch] - out[(size_t)(i - 1) * ch]);
        if (d > maxJump) maxJump = d;
        if (d > 0.25f) ++hugeJumps;
    }
    printf("  H2 Sonic hot-float 1.35f @ 2.0x: outFrames=%d maxJump=%.4f hugeJumps=%d\n",
           outFrames, maxJump, hugeJumps);
    assert(hugeJumps == 0);
    printf("[PASS] TestSonicHotFloatNoWrap (H2)\n");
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
    uint32_t lastCommitFlags = 0;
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
        lastCommitFlags = flags;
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
    uint64_t nowUs = 0;
    for (int tick = 0; tick < 50; ++tick) {
        dev.Tick10ms();
        nowUs += 10000;
        float* ptr = nullptr;
        assert(dev.GetBuffer(480, &ptr) == 0);
        ctrl.OnGetBuffer(480, ptr);
        for (int i = 0; i < 480 * 2; ++i) {
            float v = (float)sin((double)(tick * 480 + i / 2) * 0.03);
            ptr[i] = v;
            expected.push_back(v);
        }
        int32_t hr = ctrl.OnReleaseBuffer(480, 0, 1.0, nowUs,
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
    uint64_t nowUs = 0;
    // Warm up 5 ticks at 1.0x
    for (int tick = 0; tick < 5; ++tick) {
        dev.Tick10ms(); nowUs += 10000;
        float* ptr = nullptr;
        assert(dev.GetBuffer(480, &ptr) == 0);
        ctrl.OnGetBuffer(480, ptr);
        for (int i = 0; i < 480; ++i) {
            float v = 0.4f * (float)sin(2 * kPi * 150.0 * (double)(sampleIdx++) / 48000.0);
            for (int c = 0; c < 12; ++c) ptr[i * 12 + c] = v;
        }
        assert(ctrl.OnReleaseBuffer(480, 0, 1.0, nowUs,
            [&](uint32_t c, uint32_t f) { return dev.ReleaseBuffer(c, f); },
            [&](uint32_t* p) { return dev.GetPadding(p); },
            [&]() { dev.eventSignaled = true; }) == 0);
    }

    uint64_t appStart = ctrl.appFramesWritten.load();
    uint64_t devStart = ctrl.devFramesCommitted.load();
    uint64_t appSteady = 0, devSteady = 0;
    uint32_t urStart = dev.underruns;

    // Run 150 ticks (1.5 real seconds) at target speed!
    for (int tick = 0; tick < 150; ++tick) {
        if (tick == 25) {
            appSteady = ctrl.appFramesWritten.load();
            devSteady = ctrl.devFramesCommitted.load();
        }
        dev.Tick10ms();
        nowUs += 10000;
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
            int32_t hr = ctrl.OnReleaseBuffer(480, 0, speed, nowUs,
                [&](uint32_t c, uint32_t f) { return dev.ReleaseBuffer(c, f); },
                [&](uint32_t* p) { return dev.GetPadding(p); },
                [&]() { dev.eventSignaled = true; });
            assert(hr == 0);
        }
    }

    uint64_t appFrames = ctrl.appFramesWritten.load() - appStart;
    uint64_t devFrames = ctrl.devFramesCommitted.load() - devStart;
    double ratio = (double)appFrames / (double)devFrames;
    double steadyRatio = (double)(ctrl.appFramesWritten.load() - appSteady)
                       / (double)(ctrl.devFramesCommitted.load() - devSteady);
    printf("  CRI 12ch (%-11s) @ %.2fx: app=%llu dev=%llu total=%.3fx steady=%.3fx wakes=%u underruns=%u\n",
           name, speed, (unsigned long long)appFrames, (unsigned long long)devFrames,
           ratio, steadyRatio, ctrl.extraWakesSent.load(), dev.underruns - urStart);
    assert(dev.underruns - urStart == 0);
    assert(fabs(steadyRatio - speed) < 0.08);
    printf("[PASS] TestCriFixedPeriodEventStream(%s, %.2fx)\n", name, speed);
}

// M2 regression test: toggle 1.0x -> 1.5x -> 2.0x -> 1.0x has 0 underruns and NO >15ms silence gap!
static void TestToggleTransitionsZeroDropout(AudioDspMode mode, const char* name) {
    MockWinePulse dev;
    dev.channels = 2;
    WasapiStreamController ctrl;
    assert(ctrl.Init(48000, 2, SampleFormat::Float32, 8, 1440, 480, mode));
    ctrl.hasEvent = true;

    uint64_t sampleIdx = 0, nowUs = 0;
    for (int tick = 0; tick < 120; ++tick) {
        double spd = (tick < 20) ? 1.0 : (tick < 55 ? 1.5 : (tick < 90 ? 2.0 : 1.0));
        dev.Tick10ms(); nowUs += 10000;
        int guard = 0;
        while (dev.eventSignaled && ++guard < 20) {
            dev.eventSignaled = false;
            if (dev.bufFrames - dev.heldFrames < 480) break;
            float* ptr = nullptr;
            assert(dev.GetBuffer(480, &ptr) == 0);
            ctrl.OnGetBuffer(480, ptr);
            for (int i = 0; i < 480; ++i) {
                float v = 0.45f * (float)sin(2 * kPi * 160.0 * (double)(sampleIdx++) / 48000.0);
                ptr[i * 2] = v; ptr[i * 2 + 1] = v;
            }
            assert(ctrl.OnReleaseBuffer(480, 0, spd, nowUs,
                [&](uint32_t c, uint32_t f) { return dev.ReleaseBuffer(c, f); },
                [&](uint32_t* p) { return dev.GetPadding(p); },
                [&]() { dev.eventSignaled = true; }) == 0);
        }
    }
    assert(dev.underruns == 0);

    // Measure longest contiguous run of near-silence in hwOut (must be < 15 ms = 720 frames!)
    size_t outFrames = dev.hwOut.size() / 2;
    size_t maxSilentRun = 0, curSilentRun = 0;
    for (size_t f = 0; f < outFrames; ++f) {
        float mag = std::max(fabsf(dev.hwOut[f * 2]), fabsf(dev.hwOut[f * 2 + 1]));
        if (mag < 1e-4f) {
            ++curSilentRun;
            if (curSilentRun > maxSilentRun) maxSilentRun = curSilentRun;
        } else {
            curSilentRun = 0;
        }
    }
    printf("  M2 Toggle (%-11s) 1->1.5->2->1: frames=%zu maxSilentRun=%zu (%.2fms) underruns=%u\n",
           name, outFrames, maxSilentRun, (double)maxSilentRun / 48.0, dev.underruns);
    assert(maxSilentRun < 720);
    printf("[PASS] TestToggleTransitionsZeroDropout(%s)\n", name);
}

// Low regression test: Center-channel-only dialogue (channel 2 of 12ch) clears SILENT flag
static void TestCenterChannelClearsSilentFlag() {
    MockWinePulse dev;
    dev.channels = 12;
    WasapiStreamController ctrl;
    assert(ctrl.Init(48000, 12, SampleFormat::Float32, 48, 1440, 480, AudioDspMode::Sonic));
    ctrl.hasEvent = false; // polling mode so we test raw energy detection cleanly

    uint64_t sampleIdx = 0, nowUs = 0;
    bool sawClearedSilentFlag = false;
    for (int tick = 0; tick < 20; ++tick) {
        dev.Tick10ms(); nowUs += 10000;
        float* ptr = nullptr;
        if (dev.bufFrames - dev.heldFrames < 480) continue;
        assert(dev.GetBuffer(480, &ptr) == 0);
        ctrl.OnGetBuffer(480, ptr);
        // Zero all 12 channels EXCEPT channel 2 (Center dialogue channel!)
        for (int i = 0; i < 480; ++i) {
            for (int c = 0; c < 12; ++c) ptr[i * 12 + c] = 0.0f;
            ptr[i * 12 + 2] = 0.5f * (float)sin(2 * kPi * 180.0 * (double)(sampleIdx++) / 48000.0);
        }
        // Pass flags=0 on first 10 ticks to fill stretcher, then pass AUDCLNT_BUFFERFLAGS_SILENT (0x2)
        // to ensure stretched output carrying Center-channel audio clears the SILENT flag!
        uint32_t inFlags = (tick >= 10) ? 0x2U : 0x0U;
        assert(ctrl.OnReleaseBuffer(480, inFlags, 1.5, nowUs,
            [&](uint32_t c, uint32_t f) { return dev.ReleaseBuffer(c, f); },
            [&](uint32_t* p) { return dev.GetPadding(p); },
            [&]() {}) == 0);
        if (tick >= 10 && (dev.lastCommitFlags & 0x2U) == 0) {
            sawClearedSilentFlag = true;
        }
    }
    assert(sawClearedSilentFlag);
    printf("[PASS] TestCenterChannelClearsSilentFlag (ch 2 of 12ch)\n");
}

// Test 3: Class (a) padding-checked writer (Unreal / Wwise style: writes free = buf - pad)
static void TestPaddingCheckedStream() {
    MockWinePulse dev;
    dev.channels = 2;
    WasapiStreamController ctrl;
    assert(ctrl.Init(48000, 2, SampleFormat::Float32, 8, 1440, 480, AudioDspMode::Sonic));
    ctrl.hasEvent = true;

    uint64_t sampleIdx = 0, nowUs = 0;
    for (int tick = 0; tick < 120; ++tick) {
        dev.Tick10ms(); nowUs += 10000;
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
            assert(ctrl.OnReleaseBuffer(freeFrames, 0, 2.0, nowUs,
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
    uint64_t nowUs = 0;
    for (int tick = 0; tick < 10; ++tick) {
        dev.Tick10ms(); nowUs += 10000;
        dev.eventSignaled = false;
        float* ptr = nullptr;
        assert(dev.GetBuffer(480, &ptr) == 0);
        ctrl.OnGetBuffer(480, ptr);
        assert(ctrl.OnReleaseBuffer(480, 0, 2.0, nowUs,
            [&](uint32_t c, uint32_t f) { return dev.ReleaseBuffer(c, f); },
            [&](uint32_t* p) { return dev.GetPadding(p); },
            [&]() { dev.eventSignaled = true; }) == 0);
    }

    // Simulate sleep/resume device invalidation!
    dev.invalidated = true;
    bool signaledAfterError = false;
    std::vector<float> dummyBuf(480 * 2, 0.1f);
    ctrl.OnGetBuffer(480, dummyBuf.data());
    int32_t hr = ctrl.OnReleaseBuffer(480, 0, 2.0, nowUs + 50000000,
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
    int32_t hr2 = ctrl.OnReleaseBuffer(480, 0, 2.0, nowUs + 50010000,
        [&](uint32_t, uint32_t) -> int32_t { return MockWinePulse::kDeviceInvalidated; },
        [&](uint32_t* p) { return dev.GetPadding(p); },
        [&]() { signaledAfterError = true; });
    assert(hr2 == MockWinePulse::kDeviceInvalidated);
    assert(!signaledAfterError);
    assert(ctrl.state == WasapiStreamController::State::Bypass);
    printf("[PASS] TestDeviceInvalidationAndRecovery\n");
}

// Test 5: IAudioClock::GetPosition monotonic byte-unit + QPC translation across 1.0x -> 2.0x -> 1.0x -> Reset
static void TestClockTranslation() {
    MockWinePulse dev;
    dev.channels = 2;
    const uint64_t freqBytesPerSec = 48000ULL * 2ULL * sizeof(float); // 384000 bytes/sec
    WasapiStreamController ctrl;
    assert(ctrl.Init(48000, 2, SampleFormat::Float32, 8, 1440, 480, AudioDspMode::Sonic));
    ctrl.hasEvent = true;

    uint64_t prevPos = 0, nowUs = 0, sampleIdx = 0;
    for (int tick = 0; tick < 90; ++tick) {
        double spd = (tick < 20) ? 1.0 : (tick < 60 ? 2.0 : 1.0);
        dev.Tick10ms(); nowUs += 10000;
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
            assert(ctrl.OnReleaseBuffer(480, 0, spd, nowUs,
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

    // QPC 100ns timestamp monotonicity
    assert(ctrl.TranslateClockQpc(100000) == 100000);
    assert(ctrl.TranslateClockQpc(95000) == 100000); // never goes backwards
    assert(ctrl.TranslateClockQpc(120000) == 120000);

    // Reset zeroes clock map and clears cached GetBuffer pointer
    ctrl.OnGetBuffer(480, (void*)0x1234);
    ctrl.OnReset();
    assert(!ctrl.everStretched.load());
    assert(ctrl.lastGetBufPtr == nullptr && ctrl.lastGetBufFrames == 0);
    assert(ctrl.TranslateClockPosition(12345, freqBytesPerSec) == 12345);
    assert(ctrl.TranslateClockQpc(500) == 500);
    printf("[PASS] TestClockTranslation (monotonic byte units + QPC + Reset)\n");
}

// One bad sample from the game must not reach the device or silence the engine.
static void TestNonFiniteInput(AudioDspMode mode, const char* name) {
    MockWinePulse dev;
    WasapiStreamController ctrl;
    assert(ctrl.Init(48000, 2, SampleFormat::Float32, 8, 1440, 480, mode));
    for (int tick = 0; tick < 200; ++tick) {
        dev.Tick10ms();
        float* ptr = nullptr;
        assert(dev.GetBuffer(480, &ptr) == 0);
        ctrl.OnGetBuffer(480, ptr);
        for (int i = 0; i < 480; ++i)
            ptr[2*i] = ptr[2*i+1] = .4f * (float)sin(2*kPi*160*(tick*480+i)/48000);
        if (tick == 50) ptr[10] = NAN;
        if (tick == 60) ptr[11] = INFINITY;
        assert(ctrl.OnReleaseBuffer(480, 0, 1.5, tick * 10000ULL,
            [&](uint32_t c, uint32_t f) { return dev.ReleaseBuffer(c, f); },
            [&](uint32_t* p) { return dev.GetPadding(p); }, []() {}) == 0);
    }
    for (float v : dev.hwOut) assert(std::isfinite(v));
    const double rms = ToneRms(dev.hwOut, dev.hwOut.size() - 9600);
    assert(rms > .25 && rms < .32);
    printf("[PASS] TestNonFiniteInput(%s)\n", name);
}

// Engines start with a backlog when turbo turns on. A game that polls the clock
// between device periods must not see it jump ahead of the audio or step back.
// Quiet audio on a full buffer reaches turbo without the raw priming writes.
static void TestClockAcrossToggles(AudioDspMode mode, const char* name) {
    for (bool quiet : {false, true}) for (double speed : {1.25, 2.0, 4.0}) {
        MockWinePulse dev;
        dev.heldFrames = 0;
        dev.clockWrittenFrames = 0;
        WasapiStreamController ctrl;
        assert(ctrl.Init(48000, 2, SampleFormat::Float32, 8, 1440, 480, mode));
        ctrl.hasEvent = true;
        uint64_t written = 0, previous = 0, nowUs = 0;
        auto write = [&](double targetSpeed) {
            float* ptr = nullptr;
            assert(dev.GetBuffer(480, &ptr) == 0);
            ctrl.OnGetBuffer(480, ptr);
            for (int i = 0; i < 480; ++i, ++written)
                ptr[2*i] = ptr[2*i+1] = quiet ? 0.f : .3f * (float)sin(2*kPi*150*written/48000);
            assert(ctrl.OnReleaseBuffer(480, 0, targetSpeed, nowUs,
                [&](uint32_t c, uint32_t f) { return dev.ReleaseBuffer(c, f); },
                [&](uint32_t* p) { return dev.GetPadding(p); },
                [&]() { dev.eventSignaled = true; }) == 0);
        };
        if (quiet) { write(1.0); write(1.0); }
        for (int tick = 0; tick < 200; ++tick) {
            const bool turbo = (tick >= 50 && tick < 100) || tick >= 150;
            dev.Tick10ms(); nowUs += 10000;
            for (int guard = 0; dev.eventSignaled && guard < 20; ++guard) {
                dev.eventSignaled = false;
                if (dev.bufFrames - dev.heldFrames < 480) break;
                write(turbo ? speed : 1.0);
            }
            const uint64_t played = dev.clockWrittenFrames - dev.heldFrames;
            for (uint32_t ahead = 0; ahead < std::min(dev.heldFrames, 480u); ahead += 96) {
                const uint64_t position = ctrl.TranslateClockPosition(played + ahead, 48000);
                assert(position >= previous && position <= written);
                previous = position;
            }
        }
        // Only the audio still buffered separates the clock from the game's writes.
        assert(written - previous < 24000);

        // Writes the device refuses must not move the clock.
        const uint64_t end = dev.clockWrittenFrames;
        const uint64_t before = ctrl.TranslateClockPosition(end, 48000);
        for (int i = 0; i < 20; ++i) {
            std::vector<float> lost(480 * 2, 0.1f);
            ctrl.OnGetBuffer(480, lost.data());
            ctrl.OnReleaseBuffer(480, 0, speed, nowUs,
                [](uint32_t, uint32_t) { return MockWinePulse::kDeviceInvalidated; },
                [&](uint32_t* p) { return dev.GetPadding(p); }, []() {});
        }
        assert(ctrl.TranslateClockPosition(end, 48000) == before);
    }
    printf("[PASS] TestClockAcrossToggles(%s)\n", name);
}

// A single output clock must survive tiny buffers, wraparound and live speed
// changes. The right channel is inverted to catch independent splice choices.
static void TestMaximumStreaming() {
    for (int sr : {8000, 44100, 48000, 96000, 192000}) {
        AudioStretcher st;
        assert(st.Init(AudioDspMode::Maximum, sr, 2));
        std::vector<float> out, in(5003 * 2);
        double requested = 0;
        int pos = 0;
        for (double speed : {1.75, 4.0, 1.25, 2.75, 1.5}) {
            st.SetTempo(speed);
            for (int n : {1, 2, 3, 479, 997, 5003, 137, 480, 1, 2057}) {
                for (int i = 0; i < n; ++i, ++pos) {
                    in[2*i] = .35f * (float)sin(2*kPi * (145 + 33*sin(5.0*pos/sr)) * pos/sr);
                    in[2*i+1] = -in[2*i];
                }
                const size_t old = out.size();
                int got = st.Process(in.data(), n, out);
                requested += n / speed;
                assert(got >= 0 && out.size() == old + 2 * (size_t)got);
                assert(fabs(out.size()/2.0 - requested) < 1.000001);
                assert(st.EstimatedInputBacklogFrames() >= 0 && st.EstimatedInputBacklogFrames() < sr * .26);
            }
        }
        const size_t old = out.size();
        int flushed = st.Flush(out, 477);
        assert(flushed > 0 && flushed <= 477 && out.size() == old + 2 * (size_t)flushed);
        for (size_t i = 0; i < out.size(); i += 2) {
            assert(std::isfinite(out[i]) && fabs(out[i]) <= .8f);
            assert(fabs(out[i] + out[i+1]) < 1e-5);
        }
        st.Reset();
        out.clear();
        std::fill(in.begin(), in.end(), 0.f);
        st.Process(in.data(), 5003, out);
        for (float v : out) assert(v == 0.f);
    }
    printf("[PASS] TestMaximumStreaming\n");
}

// The waveform path alone detunes sustained polyphonic material. Measure
// energy in the original chord frequencies after the spectral path takes over.
static void TestMaximumChord() {
    constexpr int sr = 48000;
    constexpr int notes[] = {83, 124, 165, 197, 247};
    AudioStretcher st;
    assert(st.Init(AudioDspMode::Maximum, sr, 1));
    st.SetTempo(1.75);
    std::vector<float> in(sr * 3), out;
    for (size_t i = 0; i < in.size(); ++i)
        for (int f : notes) in[i] += .1f * (float)sin(2*kPi*f*i/sr);
    st.Process(in.data(), (int)in.size(), out);
    assert(out.size() > sr + sr/2);
    double energy = 0, harmonic = 0;
    for (int i = 0; i < sr; ++i) energy += std::pow(out[i+sr/2], 2);
    for (int f : notes) {
        double a = 0, b = 0;
        for (int i = 0; i < sr; ++i) {
            a += out[i+sr/2] * sin(2*kPi*f*i/sr);
            b += out[i+sr/2] * cos(2*kPi*f*i/sr);
        }
        harmonic += 2*(a*a+b*b)/sr;
    }
    printf("  Sustained chord: %.2f%% in original notes\n", 100*harmonic/energy);
    assert(energy > sr*.01 && harmonic > .90*energy);
    printf("[PASS] TestMaximumChord\n");
}

static void TestMaximumSurroundTransition() {
    constexpr int ch = 12;
    AudioStretcher st;
    assert(st.Init(AudioDspMode::Maximum, 48000, ch));
    st.SetTempo(1.75);
    std::vector<float> in(480 * ch), out;
    // Start on the rear pair. Waking a lower numbered channel changes the
    // compact layout during a sustained note. No reset or channel exchange.
    for (int block = 0; block < 160; ++block) {
        for (int i = 0; i < 480; ++i) {
            float v = .4f * (float)sin(2*kPi*200*(block*480+i)/48000);
            in[ch*i+8] = v;
            in[ch*i+9] = .5f*v;
            if (block == 80 && i == 1) in[ch*i+2] = .2f;
            else in[ch*i+2] = block > 80 ? .1f * (float)cos(2*kPi*315*(block*480+i)/48000) : 0;
        }
        st.Process(in.data(), 480, out);
        assert(st.ActiveChannels() == (block < 80 ? 2 : 3));
    }
    double center = 0;
    for (size_t i = 0; i < out.size(); i += ch) {
        assert(fabs(out[i+8] - 2*out[i+9]) < 1e-5);
        assert(out[i+0] == 0 && out[i+10] == 0);
        center += out[i+2]*out[i+2];
    }
    assert(center > 1);
    // The 200 Hz waveform used to lose over 5 dB in the first crossfade.
    for (int i = 0; i < 20000; i += 120) {
        double power = 0;
        for (int j = 0; j < 480; ++j) power += std::pow(out[(i+j)*ch+8], 2);
        assert(power/480 > .05 && power/480 < .115);
    }
    st.Reset();
    assert(st.ActiveChannels() == 0);
    printf("[PASS] TestMaximumSurroundTransition\n");
}

int main() {
    TestInputQueue();
    TestMaximumStreaming();
    TestMaximumChord();
    TestMaximumSurroundTransition();
    TestDspBackend(AudioDspMode::Maximum, "maximum");
    TestSparseSurround(AudioDspMode::Maximum, "maximum");
    for (int quarter = 5; quarter <= 16; ++quarter)
        TestCriFixedPeriodEventStream(AudioDspMode::Maximum, "maximum", quarter / 4.0);
    TestToggleTransitionsZeroDropout(AudioDspMode::Maximum, "maximum");
    TestDspBackend(AudioDspMode::Bungee, "bungee");
    TestDspBackend(AudioDspMode::Sonic, "sonic");
    TestDspBackend(AudioDspMode::Signalsmith, "signalsmith");
    for (float rightGain : {-0.6f, -1.0f, -1.667f}) {
        TestDspBackend(AudioDspMode::Maximum, "maximum", rightGain);
        TestDspBackend(AudioDspMode::Bungee, "bungee", rightGain);
        TestDspBackend(AudioDspMode::Signalsmith, "signalsmith", rightGain);
    }
    TestBungeeRestart();
    TestSparseSurround(AudioDspMode::Bungee, "bungee");
    TestSparseSurround(AudioDspMode::Signalsmith, "signalsmith");
    TestSonicHotFloatNoWrap();
    TestNullPassthrough1x();
    TestCriFixedPeriodEventStream(AudioDspMode::Bungee, "bungee", 1.25);
    TestCriFixedPeriodEventStream(AudioDspMode::Bungee, "bungee", 1.5);
    TestCriFixedPeriodEventStream(AudioDspMode::Bungee, "bungee", 1.75);
    TestCriFixedPeriodEventStream(AudioDspMode::Bungee, "bungee", 2.0);
    TestCriFixedPeriodEventStream(AudioDspMode::Bungee, "bungee", 4.0);
    TestCriFixedPeriodEventStream(AudioDspMode::Sonic, "sonic", 1.5);
    TestCriFixedPeriodEventStream(AudioDspMode::Sonic, "sonic", 2.0);
    TestCriFixedPeriodEventStream(AudioDspMode::Sonic, "sonic", 4.0);
    TestCriFixedPeriodEventStream(AudioDspMode::Signalsmith, "signalsmith", 1.25);
    TestCriFixedPeriodEventStream(AudioDspMode::Signalsmith, "signalsmith", 1.5);
    TestCriFixedPeriodEventStream(AudioDspMode::Signalsmith, "signalsmith", 1.75);
    TestCriFixedPeriodEventStream(AudioDspMode::Signalsmith, "signalsmith", 2.0);
    TestToggleTransitionsZeroDropout(AudioDspMode::Bungee, "bungee");
    TestToggleTransitionsZeroDropout(AudioDspMode::Sonic, "sonic");
    TestToggleTransitionsZeroDropout(AudioDspMode::Signalsmith, "signalsmith");
    TestCenterChannelClearsSilentFlag();
    TestPaddingCheckedStream();
    TestDeviceInvalidationAndRecovery();
    TestClockTranslation();
    TestClockAcrossToggles(AudioDspMode::Sonic, "sonic");
    TestClockAcrossToggles(AudioDspMode::Signalsmith, "signalsmith");
    TestClockAcrossToggles(AudioDspMode::Bungee, "bungee");
    TestClockAcrossToggles(AudioDspMode::Maximum, "maximum");
    TestNonFiniteInput(AudioDspMode::Sonic, "sonic");
    TestNonFiniteInput(AudioDspMode::Signalsmith, "signalsmith");
    TestNonFiniteInput(AudioDspMode::Bungee, "bungee");
    TestNonFiniteInput(AudioDspMode::Maximum, "maximum");
    printf("\nALL CUTSCENE-TURBO TESTS PASSED!\n");
    return 0;
}
