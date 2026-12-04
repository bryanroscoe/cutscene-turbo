#pragma once
#include <stdint.h>
#include <string.h>
#include <math.h>
#include <atomic>
#include <vector>
#include <algorithm>
#include "stretcher.h"

// Portable, zero-pump-thread WASAPI in-place RenderClient stream controller.
//
// Core invariants (verified against Proton 11 winepulse.drv and Windows audiodg):
// 1. At 1.0x (g_any_active == false) and not exiting: literal passthrough (0 copies,
//    0 extra SetEvent calls, 0 error swallowing).
// 2. No background pump thread and no swapped event handles: every real HRESULT
//    (including AUDCLNT_E_DEVICE_INVALIDATED on sleep/resume or sink removal) flows
//    directly back to the game unchanged.
// 3. GetCurrentPadding stays native so a commit can never exceed real free space.
// 4. For fixed-period EVENTCALLBACK streams (like CRI Atom / FAudio) where the host
//    timer fires once per 10 ms period, committing fewer frames (W / speed) leaves
//    padding below target; *only while ACTIVE*, a padding-driven extra wake signals
//    the duplicated event handle (capped per period) until padding reaches target.
// 5. Monotonic IAudioClock position mapping in exact GetFrequency units (bytes in
//    shared mode), protected by a lock-free seqlock.

enum class SampleFormat { Unsupported = 0, Float32 = 1, Int16 = 2, Int32 = 3 };

struct AudioClockPoint {
    uint64_t devFrames;
    uint64_t appFrames;
};

struct WasapiStreamController {
    enum class State { Bypass = 0, Priming = 1, Active = 2 };

    // Stream metadata (set in Initialize)
    uint32_t sampleRate = 48000;
    uint32_t channels = 2;
    uint32_t blockAlign = 8;
    SampleFormat format = SampleFormat::Unsupported;
    uint32_t bufferFrames = 1440;
    uint32_t periodFrames = 480;
    bool hasEvent = false;
    AudioDspMode dspMode = AudioDspMode::Sonic;

    // Runtime state (accessed on the stream's audio thread)
    State state = State::Bypass;
    AudioStretcher stretcher;
    std::vector<float> inScratch;
    std::vector<float> outFifo;
    size_t outFifoReadFrame = 0;
    size_t outFifoTotalFrames = 0;
    std::vector<float> exitTail; // ≤10ms crossfade tail when returning to 1.0x
    uint32_t exitFadeTotal = 0;
    uint32_t exitFadePos = 0;

    uint32_t lastGetBufFrames = 0;
    void* lastGetBufPtr = nullptr;
    uint32_t baselinePadding = 0;
    uint32_t targetPadding = 0;
    double commitAcc = 0.0;
    double lastSpeed = 1.0;

    uint64_t lastPeriodWindowMs = 0;
    uint32_t wakesThisPeriod = 0;
    uint32_t primingCommits = 0;
    uint32_t consecutiveZeroCommits = 0;
    uint32_t starvationCount = 0;
    bool autoBypassed = false;

    // Telemetry
    std::atomic<uint64_t> appFramesWritten{0};
    std::atomic<uint64_t> devFramesCommitted{0};
    std::atomic<uint32_t> extraWakesSent{0};
    std::atomic<uint32_t> autoBypassEvents{0};
    std::atomic<uint32_t> deviceErrorEvents{0};

    // Clock translation ring (seqlock-protected for lock-free GetPosition reads)
    static constexpr size_t kClockRingSize = 16;
    std::atomic<uint32_t> clockSeq{0};
    AudioClockPoint clockRing[kClockRingSize] = {};
    uint32_t clockCount = 0;
    uint32_t clockHead = 0;
    bool everStretched = false;
    mutable std::atomic<uint64_t> lastReportedPosUnits{0};
    uint64_t devCumFrames = 0;
    uint64_t appCumFrames = 0;

    bool Init(uint32_t sr, uint32_t ch, SampleFormat fmt, uint32_t blkAlign,
              uint32_t bufFrames, uint32_t perFrames, AudioDspMode mode) {
        sampleRate = sr;
        channels = ch;
        format = fmt;
        blockAlign = blkAlign;
        bufferFrames = bufFrames > 0 ? bufFrames : 1440;
        periodFrames = perFrames > 0 ? perFrames : (sr / 100);
        if (periodFrames == 0) periodFrames = 480;
        dspMode = mode;

        ResetAll();
        if (format == SampleFormat::Unsupported || dspMode == AudioDspMode::Off)
            return false;
        inScratch.reserve((size_t)4096 * (size_t)channels);
        outFifo.reserve((size_t)8192 * (size_t)channels);
        exitTail.reserve((size_t)periodFrames * (size_t)channels);
        return stretcher.Init(dspMode, (int)sampleRate, (int)channels);
    }

    void ResetAll() {
        state = State::Bypass;
        ClearFifo();
        exitFadeTotal = 0;
        exitFadePos = 0;
        lastGetBufFrames = 0;
        lastGetBufPtr = nullptr;
        baselinePadding = 0;
        targetPadding = ComputeDefaultTarget(periodFrames);
        commitAcc = 0.0;
        lastSpeed = 1.0;
        lastPeriodWindowMs = 0;
        wakesThisPeriod = 0;
        primingCommits = 0;
        consecutiveZeroCommits = 0;
        starvationCount = 0;
        autoBypassed = false;
        devCumFrames = 0;
        appCumFrames = 0;
        everStretched = false;
        lastReportedPosUnits.store(0, std::memory_order_relaxed);
        WriteClockReset();
        if (dspMode != AudioDspMode::Off) stretcher.Reset();
    }

    void OnStop() {
        state = State::Bypass;
        ClearFifo();
        exitFadeTotal = 0;
        exitFadePos = 0;
        commitAcc = 0.0;
        wakesThisPeriod = 0;
        consecutiveZeroCommits = 0;
        if (dspMode != AudioDspMode::Off) stretcher.Reset();
    }

    void OnReset() {
        OnStop();
        devCumFrames = 0;
        appCumFrames = 0;
        everStretched = false;
        autoBypassed = false;
        lastReportedPosUnits.store(0, std::memory_order_relaxed);
        WriteClockReset();
    }

    void OnGetBuffer(uint32_t numFrames, void* ptr) {
        lastGetBufFrames = numFrames;
        lastGetBufPtr = ptr;
    }

    // Core ReleaseBuffer handler.
    // Callbacks:
    //   origRelease(uint32_t commitFrames, uint32_t flags) -> int32_t (HRESULT)
    //   origGetPadding(uint32_t* outPad) -> int32_t (HRESULT)
    //   signalEvent() -> void
    template <typename FnRelease, typename FnPadding, typename FnSignal>
    int32_t OnReleaseBuffer(uint32_t writtenFrames, uint32_t flags,
                            double targetSpeed, uint64_t nowMs,
                            FnRelease&& origRelease,
                            FnPadding&& origGetPadding,
                            FnSignal&& signalEvent) {
        void* buf = lastGetBufPtr;
        uint32_t maxCommit = lastGetBufFrames;
        lastGetBufPtr = nullptr;
        lastGetBufFrames = 0;

        bool wantStretch = (targetSpeed > 1.01) && (dspMode != AudioDspMode::Off)
                        && (format != SampleFormat::Unsupported) && !autoBypassed;

        // Re-arm autoBypass if user toggled back to 1.0x.
        if (targetSpeed <= 1.01 && autoBypassed) {
            autoBypassed = false;
            starvationCount = 0;
        }

        // Fast path: 1.0x passthrough with no pending exit crossfade.
        if (!wantStretch && state == State::Bypass && exitFadePos >= exitFadeTotal) {
            int32_t hr = origRelease(writtenFrames, flags);
            if (hr >= 0 && writtenFrames > 0) {
                appFramesWritten.fetch_add(writtenFrames, std::memory_order_relaxed);
                devFramesCommitted.fetch_add(writtenFrames, std::memory_order_relaxed);
                devCumFrames += writtenFrames;
                appCumFrames += writtenFrames;
                if (everStretched) PublishClockPoint(devCumFrames, appCumFrames);
            }
            return hr;
        }

        // Transition ACTIVE/PRIMING -> BYPASS (user turned turbo OFF).
        if (!wantStretch && state != State::Bypass) {
            PrepareExitTail();
            state = State::Bypass;
            ClearFifo();
            commitAcc = 0.0;
            wakesThisPeriod = 0;
            consecutiveZeroCommits = 0;
            stretcher.Reset();
        }

        // Apply short <=10ms crossfade tail on first passthrough buffer after leaving turbo.
        if (!wantStretch) {
            if (writtenFrames > 0 && buf && !(flags & 0x2U) && exitFadePos < exitFadeTotal) {
                ApplyExitCrossfade(buf, writtenFrames);
            } else {
                exitFadePos = exitFadeTotal;
            }
            int32_t hr = origRelease(writtenFrames, flags);
            if (hr >= 0 && writtenFrames > 0) {
                appFramesWritten.fetch_add(writtenFrames, std::memory_order_relaxed);
                devFramesCommitted.fetch_add(writtenFrames, std::memory_order_relaxed);
                devCumFrames += writtenFrames;
                appCumFrames += writtenFrames;
                if (everStretched) PublishClockPoint(devCumFrames, appCumFrames);
            }
            return hr;
        }

        // Entering stretching from BYPASS.
        if (state == State::Bypass) {
            stretcher.Reset();
            ClearFifo();
            exitFadeTotal = 0;
            exitFadePos = 0;
            commitAcc = 0.0;
            primingCommits = 0;
            consecutiveZeroCommits = 0;
            lastSpeed = targetSpeed;
            uint32_t curPad = 0;
            if (origGetPadding(&curPad) >= 0) {
                baselinePadding = curPad;
            } else {
                baselinePadding = periodFrames * 2;
            }
            targetPadding = ComputeTarget(maxCommit > 0 ? maxCommit : periodFrames);
            state = State::Priming;
            everStretched = true;
        }

        if (writtenFrames == 0 || !buf) {
            return origRelease(writtenFrames, flags);
        }

        if (fabs(lastSpeed - targetSpeed) > 0.005) {
            lastSpeed = targetSpeed;
        }
        stretcher.SetTempo(targetSpeed);

        // Convert incoming game audio to float32 (zeros if SILENT flag set).
        bool inSilent = (flags & 0x2U) != 0;
        size_t inSamples = (size_t)writtenFrames * (size_t)channels;
        if (inScratch.size() < inSamples) inScratch.resize(inSamples);
        if (inSilent) {
            memset(inScratch.data(), 0, inSamples * sizeof(float));
        } else {
            ConvertToFloat(buf, writtenFrames, inScratch.data());
        }

        // Run pitch-preserving time-stretch inline and append to output FIFO.
        int produced = stretcher.Process(inScratch.data(), (int)writtenFrames, outFifo);
        outFifoTotalFrames += (size_t)(produced > 0 ? produced : 0);
        appFramesWritten.fetch_add(writtenFrames, std::memory_order_relaxed);
        appCumFrames += writtenFrames;

        // Compute frames to commit: accumulate W / speed, allow catching up up to maxCommit.
        commitAcc += (double)writtenFrames / targetSpeed;
        uint32_t availOut = (uint32_t)FifoAvailableFrames();
        uint32_t desired = (uint32_t)floor(commitAcc);
        // While catching up after priming, allow committing extra available FIFO frames up to maxCommit.
        if (availOut > desired && availOut > periodFrames / 2 && state == State::Priming) {
            desired = availOut;
        }
        uint32_t commit = desired;
        if (commit > availOut) commit = availOut;
        if (maxCommit > 0 && commit > maxCommit) commit = maxCommit;

        if (commit > 0) {
            commitAcc -= (double)commit;
            if (commitAcc < 0.0) commitAcc = 0.0;
            consecutiveZeroCommits = 0;
            if (state == State::Priming && ++primingCommits >= 2) {
                state = State::Active;
            }
        } else {
            ++consecutiveZeroCommits;
        }

        // Write `commit` frames back into the real WASAPI buffer in-place.
        uint32_t outFlags = flags;
        if (commit > 0) {
            const float* src = outFifo.data() + outFifoReadFrame * (size_t)channels;
            bool nonSilent = HasEnergy(src, commit);
            ConvertFromFloat(src, commit, buf);
            ConsumeFifo(commit);
            if (nonSilent) outFlags &= ~0x2U; // Clear AUDCLNT_BUFFERFLAGS_SILENT when committing real audio.
        }

        // Commit to the real WASAPI render client; NEVER swallow errors!
        int32_t hr = origRelease(commit, outFlags);
        if (hr < 0) {
            deviceErrorEvents.fetch_add(1, std::memory_order_relaxed);
            state = State::Bypass;
            ClearFifo();
            stretcher.Reset();
            return hr;
        }

        devFramesCommitted.fetch_add(commit, std::memory_order_relaxed);
        devCumFrames += commit;

        // Publish monotonic virtual audio position for IAudioClock::GetPosition.
        double backlogApp = stretcher.EstimatedInputBacklogFrames() + (double)FifoAvailableFrames() * targetSpeed;
        uint64_t mappedApp = (appCumFrames > (uint64_t)backlogApp) ? (appCumFrames - (uint64_t)backlogApp) : 0;
        PublishClockPoint(devCumFrames, mappedApp);

        // Runaway / wall-clock-producer protection.
        if (consecutiveZeroCommits > 20) {
            autoBypassed = true;
            autoBypassEvents.fetch_add(1, std::memory_order_relaxed);
            state = State::Bypass;
            ClearFifo();
            stretcher.Reset();
            return hr;
        }

        // Padding-driven extra-wake controller (ONLY while ACTIVE/PRIMING & event-driven).
        if (hasEvent) {
            uint64_t periodMs = (uint64_t)((periodFrames * 1000ULL) / (sampleRate > 0 ? sampleRate : 48000));
            if (periodMs < 4) periodMs = 4;
            if (lastPeriodWindowMs == 0 || (nowMs - lastPeriodWindowMs) >= (periodMs * 3) / 4) {
                lastPeriodWindowMs = nowMs;
                wakesThisPeriod = 0;
            }
            uint32_t baseCap = (uint32_t)ceil(targetSpeed) + 1U;
            uint32_t cap = (state == State::Priming) ? (baseCap * 3U) : baseCap;
            if (wakesThisPeriod < cap) {
                uint32_t pad = 0;
                int32_t phr = origGetPadding(&pad);
                if (phr < 0) {
                    // Do NOT swallow or signal after failure; drop to BYPASS so app recovers on its own call.
                    deviceErrorEvents.fetch_add(1, std::memory_order_relaxed);
                    state = State::Bypass;
                    ClearFifo();
                    stretcher.Reset();
                    return hr;
                }
                if (pad < targetPadding) {
                    signalEvent();
                    ++wakesThisPeriod;
                    extraWakesSent.fetch_add(1, std::memory_order_relaxed);
                }
            }
        }

        return hr;
    }

    // Translate real IAudioClock position (in `frequency` units, e.g. bytes/sec in shared mode)
    // into monotonic virtual game-audio position in the same units.
    uint64_t TranslateClockPosition(uint64_t rawPosUnits, uint64_t frequency) const {
        if (!everStretched || frequency == 0 || sampleRate == 0) return rawPosUnits;

        // Convert raw position from `frequency` units to device frames.
        // Shared mode: frequency == sampleRate * blockAlign (bytes/sec).
        double unitsPerFrame = (double)frequency / (double)sampleRate;
        if (unitsPerFrame <= 0.0) return rawPosUnits;
        double devFrames = (double)rawPosUnits / unitsPerFrame;

        AudioClockPoint pts[kClockRingSize];
        uint32_t count = 0;
        uint32_t head = 0;
        for (int tries = 0; tries < 8; ++tries) {
            uint32_t s1 = clockSeq.load(std::memory_order_acquire);
            if (s1 & 1U) continue;
            count = clockCount;
            head = clockHead;
            memcpy(pts, clockRing, sizeof(pts));
            uint32_t s2 = clockSeq.load(std::memory_order_acquire);
            if (s1 == s2) break;
        }
        if (count == 0) return rawPosUnits;

        // Collect chronological points (oldest -> newest).
        uint32_t oldest = (head + kClockRingSize - count) % kClockRingSize;
        double appFrames = devFrames;
        if (count == 1) {
            const AudioClockPoint& p = pts[oldest];
            appFrames = (double)p.appFrames + (devFrames - (double)p.devFrames);
        } else {
            const AudioClockPoint& newest = pts[(head + kClockRingSize - 1) % kClockRingSize];
            if (devFrames >= (double)newest.devFrames) {
                appFrames = (double)newest.appFrames + (devFrames - (double)newest.devFrames);
            } else {
                bool found = false;
                for (uint32_t i = 0; i + 1 < count; ++i) {
                    const AudioClockPoint& a = pts[(oldest + i) % kClockRingSize];
                    const AudioClockPoint& b = pts[(oldest + i + 1) % kClockRingSize];
                    if (devFrames >= (double)a.devFrames && devFrames <= (double)b.devFrames) {
                        double span = (double)(b.devFrames - a.devFrames);
                        double t = span > 0.0 ? (devFrames - (double)a.devFrames) / span : 0.0;
                        appFrames = (double)a.appFrames + t * (double)(b.appFrames - a.appFrames);
                        found = true;
                        break;
                    }
                }
                if (!found) {
                    const AudioClockPoint& first = pts[oldest];
                    appFrames = (double)first.appFrames + (devFrames - (double)first.devFrames);
                }
            }
        }
        if (appFrames < 0.0) appFrames = 0.0;
        uint64_t mappedUnits = (uint64_t)llround(appFrames * unitsPerFrame);

        // Enforce strict monotonicity across threads via CAS loop.
        uint64_t prev = lastReportedPosUnits.load(std::memory_order_relaxed);
        while (mappedUnits > prev &&
               !lastReportedPosUnits.compare_exchange_weak(prev, mappedUnits, std::memory_order_relaxed)) {
        }
        return mappedUnits > prev ? mappedUnits : prev;
    }

private:
    uint32_t ComputeDefaultTarget(uint32_t writeChunk) const {
        uint32_t maxSafe = (bufferFrames > writeChunk) ? (bufferFrames - writeChunk) : (bufferFrames / 2);
        uint32_t want = periodFrames * 2;
        return want < maxSafe ? want : maxSafe;
    }

    uint32_t ComputeTarget(uint32_t writeChunk) const {
        uint32_t maxSafe = (bufferFrames > writeChunk) ? (bufferFrames - writeChunk) : (bufferFrames / 2);
        uint32_t want = std::max(periodFrames * 2, baselinePadding);
        return want < maxSafe ? want : maxSafe;
    }

    size_t FifoAvailableFrames() const {
        return outFifoTotalFrames > outFifoReadFrame ? (outFifoTotalFrames - outFifoReadFrame) : 0;
    }

    void ClearFifo() {
        outFifo.clear();
        outFifoReadFrame = 0;
        outFifoTotalFrames = 0;
    }

    void ConsumeFifo(uint32_t frames) {
        outFifoReadFrame += frames;
        if (outFifoReadFrame >= outFifoTotalFrames) {
            ClearFifo();
        } else if (outFifoReadFrame >= 2048) {
            size_t rem = outFifoTotalFrames - outFifoReadFrame;
            memmove(outFifo.data(),
                    outFifo.data() + outFifoReadFrame * (size_t)channels,
                    rem * (size_t)channels * sizeof(float));
            outFifo.resize(rem * (size_t)channels);
            outFifoReadFrame = 0;
            outFifoTotalFrames = rem;
        }
    }

    void PrepareExitTail() {
        size_t avail = FifoAvailableFrames();
        uint32_t maxFade = periodFrames < 480 ? periodFrames : 480;
        uint32_t take = (uint32_t)(avail < maxFade ? avail : maxFade);
        exitFadeTotal = take;
        exitFadePos = 0;
        if (take > 0) {
            exitTail.resize((size_t)take * (size_t)channels);
            memcpy(exitTail.data(),
                   outFifo.data() + outFifoReadFrame * (size_t)channels,
                   (size_t)take * (size_t)channels * sizeof(float));
        }
    }

    void ApplyExitCrossfade(void* buf, uint32_t frames) {
        uint32_t rem = exitFadeTotal - exitFadePos;
        uint32_t count = frames < rem ? frames : rem;
        if (count == 0) return;
        size_t samples = (size_t)count * (size_t)channels;
        if (inScratch.size() < samples) inScratch.resize(samples);
        ConvertToFloat(buf, count, inScratch.data());
        for (uint32_t i = 0; i < count; ++i) {
            float t = (float)(exitFadePos + i + 1) / (float)(exitFadeTotal + 1);
            float wNew = t;
            float wOld = 1.0f - t;
            float* dst = inScratch.data() + (size_t)i * (size_t)channels;
            const float* old = exitTail.data() + (size_t)(exitFadePos + i) * (size_t)channels;
            for (uint32_t c = 0; c < channels; ++c)
                dst[c] = old[c] * wOld + dst[c] * wNew;
        }
        ConvertFromFloat(inScratch.data(), count, buf);
        exitFadePos += count;
    }

    void WriteClockReset() {
        uint32_t s = clockSeq.load(std::memory_order_relaxed);
        clockSeq.store(s + 1, std::memory_order_release);
        clockCount = 0;
        clockHead = 0;
        clockSeq.store(s + 2, std::memory_order_release);
    }

    void PublishClockPoint(uint64_t devF, uint64_t appF) {
        uint32_t s = clockSeq.load(std::memory_order_relaxed);
        clockSeq.store(s + 1, std::memory_order_release);
        clockRing[clockHead] = AudioClockPoint{devF, appF};
        clockHead = (clockHead + 1) % kClockRingSize;
        if (clockCount < kClockRingSize) ++clockCount;
        clockSeq.store(s + 2, std::memory_order_release);
    }

    bool HasEnergy(const float* src, uint32_t frames) const {
        size_t n = (size_t)frames * (size_t)channels;
        for (size_t i = 0; i < n; i += 4) {
            if (fabsf(src[i]) > 1e-6f) return true;
        }
        return false;
    }

    void ConvertToFloat(const void* src, uint32_t frames, float* dst) const {
        size_t n = (size_t)frames * (size_t)channels;
        if (format == SampleFormat::Float32) {
            memcpy(dst, src, n * sizeof(float));
        } else if (format == SampleFormat::Int16) {
            const int16_t* s = (const int16_t*)src;
            for (size_t i = 0; i < n; ++i) dst[i] = (float)s[i] * (1.0f / 32768.0f);
        } else if (format == SampleFormat::Int32) {
            const int32_t* s = (const int32_t*)src;
            for (size_t i = 0; i < n; ++i) dst[i] = (float)((double)s[i] * (1.0 / 2147483648.0));
        }
    }

    void ConvertFromFloat(const float* src, uint32_t frames, void* dst) const {
        size_t n = (size_t)frames * (size_t)channels;
        if (format == SampleFormat::Float32) {
            memcpy(dst, src, n * sizeof(float));
        } else if (format == SampleFormat::Int16) {
            int16_t* d = (int16_t*)dst;
            for (size_t i = 0; i < n; ++i) {
                float v = src[i];
                if (v < -1.0f) v = -1.0f;
                if (v > 1.0f) v = 1.0f;
                d[i] = (int16_t)(v * 32767.0f);
            }
        } else if (format == SampleFormat::Int32) {
            int32_t* d = (int32_t*)dst;
            for (size_t i = 0; i < n; ++i) {
                double v = (double)src[i];
                if (v < -1.0) v = -1.0;
                if (v > 1.0) v = 1.0;
                d[i] = (int32_t)(v * 2147483647.0);
            }
        }
    }
};
