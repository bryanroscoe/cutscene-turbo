#pragma once
#include <limits.h>
#include <math.h>
#include <stdint.h>
#include <string.h>
#include <memory>
#include <vector>
#include <algorithm>
#include "maximum.h"
#include "sonic.h"
#include "signalsmith-stretch.h"
#include "bungee/Stream.h"

// Pluggable real-time multi-channel pitch-preserving audio time-stretcher.
// Maximum uses linked waveform overlap-add. Bungee (default) and Signalsmith
// use spectral processing. All three skip inactive surround channels.
enum class AudioDspMode { Off = 0, Sonic = 1, Signalsmith = 2, Bungee = 3, Maximum = 4 };

class AudioStretcher {
public:
    static constexpr int kMaxChannels = 16;
    static constexpr int kBungeeMaxChunk = 4096;

    AudioStretcher() = default;
    ~AudioStretcher() { Destroy(); }

    AudioStretcher(const AudioStretcher&) = delete;
    AudioStretcher& operator=(const AudioStretcher&) = delete;

    bool Init(AudioDspMode mode, int sampleRate, int channels) {
        Destroy();
        if (mode == AudioDspMode::Off) return false;
        if (sampleRate < 8000 || sampleRate > 192000) return false;
        if (channels < 1 || channels > kMaxChannels) return false;

        m_mode = mode;
        m_sampleRate = sampleRate;
        m_channels = channels;
        m_speed = 1.0;
        m_inAcc = 0.0;
        m_backlogInFrames = 0.0;
        m_activeMask = 0;
        m_activeList.clear();
        m_signalsmithReady = false;
        m_bungeeReady = false;

        if (m_mode == AudioDspMode::Maximum) {
            m_maximum.Init(sampleRate, channels);
            m_activeList.reserve(channels);
            if (channels <= 2) {
                for (int c = 0; c < channels; ++c) m_activeList.push_back(c);
            }
            return true;
        }

        if (m_mode == AudioDspMode::Sonic) {
            m_sonic = sonicCreateStream(sampleRate, channels);
            if (!m_sonic) return false;
            sonicSetQuality(m_sonic, 1);
            sonicSetSpeed(m_sonic, 1.0f);
            m_sonicInScratch.resize((size_t)4096 * (size_t)channels);
            m_pullScratch.resize((size_t)4096 * (size_t)channels);
            return true;
        }

        if (m_mode == AudioDspMode::Signalsmith || m_mode == AudioDspMode::Bungee) {
            m_inPlanar.resize((size_t)channels);
            m_outPlanar.resize((size_t)channels);
            for (int c = 0; c < channels; ++c) {
                m_inPlanar[(size_t)c].resize(4096, 0.0f);
                m_outPlanar[(size_t)c].resize(4096, 0.0f);
            }
            m_inPtrs.resize((size_t)channels);
            m_constInPtrs.resize((size_t)channels);
            m_outPtrs.resize((size_t)channels);

            if (channels <= 2) {
                for (int c = 0; c < channels; ++c) {
                    m_activeMask |= (1U << c);
                    m_activeList.push_back(c);
                }
                if (m_mode == AudioDspMode::Bungee) ConfigureBungee(channels);
                else ConfigureSignalsmith(channels);
            }
            return true;
        }
        return false;
    }

    void Destroy() {
        if (m_sonic) {
            sonicDestroyStream(m_sonic);
            m_sonic = nullptr;
        }
        m_bungeeStream.reset();
        m_bungeeStretcher.reset();
        m_mode = AudioDspMode::Off;
        m_backlogInFrames = 0.0;
        m_inAcc = 0.0;
        m_activeMask = 0;
        m_activeList.clear();
        m_signalsmithReady = false;
        m_bungeeReady = false;
    }

    void SetTempo(double speed) {
        if (speed < 1.0) speed = 1.0;
        if (speed > 4.0) speed = 4.0;
        m_speed = speed;
        if (m_mode == AudioDspMode::Sonic && m_sonic) {
            sonicSetSpeed(m_sonic, (float)speed);
        }
    }

    void Reset() {
        m_inAcc = 0.0;
        m_backlogInFrames = 0.0;
        if (m_mode == AudioDspMode::Maximum) {
            m_maximum.Reset();
            if (m_channels > 2) {
                m_activeList.clear();
                m_activeMask = 0;
            }
        } else if (m_mode == AudioDspMode::Sonic && m_sonic) {
            sonicDestroyStream(m_sonic);
            m_sonic = sonicCreateStream(m_sampleRate, m_channels);
            if (m_sonic) {
                sonicSetQuality(m_sonic, 1);
                sonicSetSpeed(m_sonic, (float)m_speed);
            }
        } else if (m_mode == AudioDspMode::Signalsmith && m_signalsmithReady) {
            m_signalsmith.reset();
        } else if (m_mode == AudioDspMode::Bungee && m_bungeeReady && !m_activeList.empty()) {
            ConfigureBungee((int)m_activeList.size());
        }
    }

    // Push `numFrames` interleaved float frames and append any produced output
    // frames into `outInterleaved`. Returns number of output frames appended.
    int Process(const float* inInterleaved, int numFrames, std::vector<float>& outInterleaved) {
        if (numFrames <= 0 || !inInterleaved) return 0;

        if (m_mode == AudioDspMode::Maximum) {
            DetectActiveChannels(inInterleaved, numFrames);
            int n = m_maximum.Process(inInterleaved, numFrames, m_speed, m_activeList, outInterleaved);
            m_backlogInFrames = m_maximum.Backlog();
            return n;
        }

        if (m_mode == AudioDspMode::Sonic) {
            if (!m_sonic) return 0;
            sonicSetSpeed(m_sonic, (float)m_speed);
            // H2 fix: sonic converts float -> int16 via (*samples * 32767.0f) with no clamp,
            // so hot game float mixes (>1.0) wrap and click. Scale by 0.5 (+6 dB headroom)
            // and clamp to [-1, 1] before writing, then scale back by 2.0 on read.
            size_t inSamples = (size_t)numFrames * (size_t)m_channels;
            if (m_sonicInScratch.size() < inSamples) m_sonicInScratch.resize(inSamples);
            for (size_t i = 0; i < inSamples; ++i) {
                float v = inInterleaved[i] * 0.5f * AnalysisWeight((int)(i % (size_t)m_channels));
                if (v > 1.0f) v = 1.0f;
                else if (v < -1.0f) v = -1.0f;
                m_sonicInScratch[i] = v;
            }
            if (!sonicWriteFloatToStream(m_sonic, m_sonicInScratch.data(), numFrames))
                return 0;
            int totalGot = 0;
            for (;;) {
                int avail = sonicSamplesAvailable(m_sonic);
                if (avail <= 0) break;
                int want = avail > 4096 ? 4096 : avail;
                int got = sonicReadFloatFromStream(m_sonic, m_pullScratch.data(), want);
                if (got <= 0) break;
                size_t oldSz = outInterleaved.size();
                size_t addSz = (size_t)got * (size_t)m_channels;
                outInterleaved.resize(oldSz + addSz);
                float* dst = outInterleaved.data() + oldSz;
                for (size_t i = 0; i < addSz; ++i) dst[i] = m_pullScratch[i] * 2.0f / AnalysisWeight((int)(i % (size_t)m_channels));
                totalGot += got;
            }
            m_backlogInFrames += (double)numFrames - (double)totalGot * m_speed;
            if (m_backlogInFrames < 0.0) m_backlogInFrames = 0.0;
            return totalGot;
        }

        if (m_mode == AudioDspMode::Bungee) {
            DetectActiveChannels(inInterleaved, numFrames);

            int activeN = (int)m_activeList.size();
            if (activeN == 0 || !m_bungeeReady || !m_bungeeStream) {
                m_inAcc += (double)numFrames / m_speed;
                int outFrames = (int)floor(m_inAcc);
                if (outFrames < 1) outFrames = 1;
                if (outFrames > numFrames) outFrames = numFrames;
                m_inAcc -= (double)outFrames;
                outInterleaved.resize(outInterleaved.size() + (size_t)outFrames * (size_t)m_channels, 0.0f);
                m_backlogInFrames = 0.0;
                return outFrames;
            }

            // Bungee counts input frames in an int. Past 2^31 it reads out of bounds.
            if (m_bungeeStream->inputPosition() > m_bungeeRestartFrame) ConfigureBungee(activeN);

            int totalOut = 0;
            int offset = 0;
            while (offset < numFrames) {
                int chunk = std::min(numFrames - offset, kBungeeMaxChunk);
                double outReq = (double)chunk / m_speed;
                int maxOut = (int)ceil(outReq) + 16;

                for (int k = 0; k < activeN; ++k) {
                    if ((int)m_inPlanar[(size_t)k].size() < chunk)
                        m_inPlanar[(size_t)k].resize((size_t)chunk);
                    if ((int)m_outPlanar[(size_t)k].size() < maxOut)
                        m_outPlanar[(size_t)k].resize((size_t)maxOut);
                    m_constInPtrs[(size_t)k] = m_inPlanar[(size_t)k].data();
                    m_outPtrs[(size_t)k] = m_outPlanar[(size_t)k].data();
                }
                for (int i = 0; i < chunk; ++i) {
                    const float* src = inInterleaved + (size_t)(offset + i) * (size_t)m_channels;
                    for (int k = 0; k < activeN; ++k)
                        m_inPlanar[(size_t)k][(size_t)i] = src[m_activeList[(size_t)k]] * AnalysisWeight(m_activeList[(size_t)k]);
                }

                int got = m_bungeeStream->process(m_constInPtrs.data(), m_outPtrs.data(), chunk, outReq, 1.0);
                if (got > 0) {
                    size_t oldSz = outInterleaved.size();
                    size_t addSz = (size_t)got * (size_t)m_channels;
                    outInterleaved.resize(oldSz + addSz, 0.0f);
                    float* dst = outInterleaved.data() + oldSz;
                    if (activeN < m_channels) {
                        memset(dst, 0, addSz * sizeof(float));
                    }
                    for (int i = 0; i < got; ++i) {
                        float* f = dst + (size_t)i * (size_t)m_channels;
                        for (int k = 0; k < activeN; ++k)
                            f[m_activeList[(size_t)k]] = m_outPlanar[(size_t)k][(size_t)i] / AnalysisWeight(m_activeList[(size_t)k]);
                    }
                    totalOut += got;
                }
                offset += chunk;
            }

            double lat = m_bungeeStream->latency();
            if (isfinite(lat) && lat >= 0.0) {
                m_backlogInFrames = lat;
            }
            return totalOut;
        }

        if (m_mode == AudioDspMode::Signalsmith) {
            m_inAcc += (double)numFrames / m_speed;
            int outFrames = (int)floor(m_inAcc);
            if (outFrames < 1) outFrames = 1;
            if (outFrames > numFrames) outFrames = numFrames;
            m_inAcc -= (double)outFrames;

            DetectActiveChannels(inInterleaved, numFrames);

            size_t oldSz = outInterleaved.size();
            size_t addSz = (size_t)outFrames * (size_t)m_channels;
            outInterleaved.resize(oldSz + addSz, 0.0f);
            float* dst = outInterleaved.data() + oldSz;

            int activeN = (int)m_activeList.size();
            if (activeN == 0 || !m_signalsmithReady) {
                m_backlogInFrames = 0.0;
                return outFrames;
            }

            for (int k = 0; k < activeN; ++k) {
                if ((int)m_inPlanar[(size_t)k].size() < numFrames)
                    m_inPlanar[(size_t)k].resize((size_t)numFrames);
                if ((int)m_outPlanar[(size_t)k].size() < outFrames)
                    m_outPlanar[(size_t)k].resize((size_t)outFrames);
                m_inPtrs[(size_t)k] = m_inPlanar[(size_t)k].data();
                m_outPtrs[(size_t)k] = m_outPlanar[(size_t)k].data();
            }
            for (int i = 0; i < numFrames; ++i) {
                const float* src = inInterleaved + (size_t)i * (size_t)m_channels;
                for (int k = 0; k < activeN; ++k)
                    m_inPlanar[(size_t)k][(size_t)i] = src[m_activeList[(size_t)k]];
            }

            m_signalsmith.process(m_inPtrs.data(), numFrames, m_outPtrs.data(), outFrames);

            if (activeN < m_channels) {
                memset(dst, 0, addSz * sizeof(float));
            }
            for (int i = 0; i < outFrames; ++i) {
                float* f = dst + (size_t)i * (size_t)m_channels;
                for (int k = 0; k < activeN; ++k)
                    f[m_activeList[(size_t)k]] = m_outPlanar[(size_t)k][(size_t)i];
            }
            m_backlogInFrames = (double)m_signalsmith.inputLatency() + (double)m_signalsmith.outputLatency() * m_speed;
            return outFrames;
        }

        return 0;
    }

    // Flush buffered tail audio (used on turbo OFF so dialogue crossfades cleanly
    // instead of hard-cutting). Appends up to `maxFrames` interleaved float frames.
    int Flush(std::vector<float>& outInterleaved, int maxFrames) {
        if (maxFrames <= 0) return 0;

        if (m_mode == AudioDspMode::Maximum) {
            int n = m_maximum.Flush(outInterleaved, maxFrames, m_speed, m_activeList);
            m_backlogInFrames = m_maximum.Backlog();
            return n;
        }

        if (m_mode == AudioDspMode::Sonic) {
            if (!m_sonic) return 0;
            sonicFlushStream(m_sonic);
            int totalGot = 0;
            while (totalGot < maxFrames) {
                int avail = sonicSamplesAvailable(m_sonic);
                if (avail <= 0) break;
                int want = std::min(avail, std::min(4096, maxFrames - totalGot));
                int got = sonicReadFloatFromStream(m_sonic, m_pullScratch.data(), want);
                if (got <= 0) break;
                size_t oldSz = outInterleaved.size();
                size_t addSz = (size_t)got * (size_t)m_channels;
                outInterleaved.resize(oldSz + addSz);
                float* dst = outInterleaved.data() + oldSz;
                for (size_t i = 0; i < addSz; ++i) dst[i] = m_pullScratch[i] * 2.0f / AnalysisWeight((int)(i % (size_t)m_channels));
                totalGot += got;
            }
            m_backlogInFrames = 0.0;
            return totalGot;
        }

        if (m_mode == AudioDspMode::Bungee) {
            int activeN = (int)m_activeList.size();
            if (activeN == 0 || !m_bungeeReady || !m_bungeeStream) return 0;
            int outReq = std::min(maxFrames, kBungeeMaxChunk / 4);
            int inZero = std::max(1, std::min(kBungeeMaxChunk, (int)ceil((double)outReq * m_speed)));
            for (int k = 0; k < activeN; ++k) {
                if ((int)m_outPlanar[(size_t)k].size() < outReq + 16)
                    m_outPlanar[(size_t)k].resize((size_t)(outReq + 16));
                m_outPtrs[(size_t)k] = m_outPlanar[(size_t)k].data();
            }
            int got = m_bungeeStream->process(nullptr, m_outPtrs.data(), inZero, (double)outReq, 1.0);
            if (got <= 0) return 0;
            size_t oldSz = outInterleaved.size();
            size_t addSz = (size_t)got * (size_t)m_channels;
            outInterleaved.resize(oldSz + addSz, 0.0f);
            float* dst = outInterleaved.data() + oldSz;
            if (activeN < m_channels) {
                memset(dst, 0, addSz * sizeof(float));
            }
            for (int i = 0; i < got; ++i) {
                float* f = dst + (size_t)i * (size_t)m_channels;
                for (int k = 0; k < activeN; ++k)
                    f[m_activeList[(size_t)k]] = m_outPlanar[(size_t)k][(size_t)i] / AnalysisWeight(m_activeList[(size_t)k]);
            }
            m_backlogInFrames = 0.0;
            return got;
        }

        if (m_mode == AudioDspMode::Signalsmith) {
            int activeN = (int)m_activeList.size();
            if (activeN == 0 || !m_signalsmithReady) return 0;
            int lat = m_signalsmith.outputLatency();
            int outFrames = std::min(maxFrames, lat > 0 ? lat : maxFrames);
            if (outFrames <= 0) return 0;
            for (int k = 0; k < activeN; ++k) {
                if ((int)m_outPlanar[(size_t)k].size() < outFrames)
                    m_outPlanar[(size_t)k].resize((size_t)outFrames);
                m_outPtrs[(size_t)k] = m_outPlanar[(size_t)k].data();
            }
            m_signalsmith.flush(m_outPtrs.data(), outFrames, (float)m_speed);
            size_t oldSz = outInterleaved.size();
            size_t addSz = (size_t)outFrames * (size_t)m_channels;
            outInterleaved.resize(oldSz + addSz, 0.0f);
            float* dst = outInterleaved.data() + oldSz;
            if (activeN < m_channels) {
                memset(dst, 0, addSz * sizeof(float));
            }
            for (int i = 0; i < outFrames; ++i) {
                float* f = dst + (size_t)i * (size_t)m_channels;
                for (int k = 0; k < activeN; ++k)
                    f[m_activeList[(size_t)k]] = m_outPlanar[(size_t)k][(size_t)i];
            }
            m_backlogInFrames = 0.0;
            return outFrames;
        }

        return 0;
    }

    // Approximate unread input frames currently buffered inside the DSP engine.
    double EstimatedInputBacklogFrames() const { return m_backlogInFrames; }
    int Channels() const { return m_channels; }
    int ActiveChannels() const {
        return (m_mode == AudioDspMode::Maximum || m_mode == AudioDspMode::Signalsmith || m_mode == AudioDspMode::Bungee)
            ? (int)m_activeList.size()
            : m_channels;
    }
    int SampleRate() const { return m_sampleRate; }
    AudioDspMode Mode() const { return m_mode; }
    void SetBungeeRestartFrame(int frame) { m_bungeeRestartFrame = frame; }

private:
    void DetectActiveChannels(const float* inInterleaved, int numFrames) {
        if (m_channels > 2 && m_activeList.size() < (size_t)m_channels) {
            uint32_t newMask = m_activeMask;
            for (int i = 0; i < numFrames; i += (m_mode == AudioDspMode::Maximum ? 1 : 2)) {
                const float* row = inInterleaved + (size_t)i * (size_t)m_channels;
                for (int c = 0; c < m_channels; ++c) {
                    if (!(newMask & (1U << c)) && fabsf(row[c]) > 1e-6f) {
                        newMask |= (1U << c);
                    }
                }
            }
            if (newMask != m_activeMask) {
                m_activeMask = newMask;
                m_activeList.clear();
                for (int c = 0; c < m_channels; ++c) {
                    if (m_activeMask & (1U << c)) m_activeList.push_back(c);
                }
                if (m_mode == AudioDspMode::Bungee) ConfigureBungee((int)m_activeList.size());
                else if (m_mode == AudioDspMode::Signalsmith) ConfigureSignalsmith((int)m_activeList.size());
            }
        }
    }

    void ConfigureBungee(int activeChannels) {
        m_bungeeStream.reset();
        m_bungeeStretcher.reset();
        Bungee::SampleRates rates{m_sampleRate, m_sampleRate};
        // log2SynthesisHopAdjust=0 -> 4096-pt PFFFT @ 48kHz (~10.7ms synthesis hop),
        // preserving full bass/orchestral harmonic purity (31.8 dB SNR) + crisp transients.
        m_bungeeStretcher = std::make_unique<Bungee::Stretcher<Bungee::Basic>>(rates, activeChannels, 0);
        m_bungeeStream = std::make_unique<Bungee::Stream<Bungee::Basic>>(*m_bungeeStretcher, kBungeeMaxChunk, activeChannels);
        m_bungeeReady = true;
    }

    void ConfigureSignalsmith(int activeChannels) {
        // 80ms / 20ms (4x overlap) keeps Kaiser bandwidth=4.0 (clean harmonic separation
        // without the 8-bin main-lobe widening caused by 8x bandwidth).
        int block = (m_sampleRate * 8) / 100;
        int interval = (m_sampleRate * 2) / 100;
        if (block < 512) block = 512;
        if (interval < 128) interval = 128;
        m_signalsmith.configure(activeChannels, block, interval, true);
        m_signalsmith.setTransposeFactor(1.0f);
        m_signalsmithReady = true;
    }

    AudioDspMode m_mode = AudioDspMode::Off;
    int m_sampleRate = 48000;
    int m_channels = 2;
    double m_speed = 1.0;
    double m_inAcc = 0.0;
    double m_backlogInFrames = 0.0;

    MaximumStretcher m_maximum;
    sonicStream m_sonic = nullptr;
    std::vector<float> m_sonicInScratch;
    std::vector<float> m_pullScratch;

    signalsmith::stretch::SignalsmithStretch<float> m_signalsmith;
    bool m_signalsmithReady = false;

    std::unique_ptr<Bungee::Stretcher<Bungee::Basic>> m_bungeeStretcher;
    std::unique_ptr<Bungee::Stream<Bungee::Basic>> m_bungeeStream;
    bool m_bungeeReady = false;
    int m_bungeeRestartFrame = INT_MAX - (1 << 24);

    uint32_t m_activeMask = 0;
    std::vector<int> m_activeList;
    std::vector<std::vector<float>> m_inPlanar;
    std::vector<std::vector<float>> m_outPlanar;
    std::vector<float*> m_inPtrs;
    std::vector<const float*> m_constInPtrs;
    std::vector<float*> m_outPtrs;
};
