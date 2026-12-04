#pragma once
#include <math.h>
#include <stdint.h>
#include <string.h>
#include <vector>
#include <algorithm>
#include "sonic.h"
#include "signalsmith-stretch.h"

// Pluggable real-time multi-channel pitch-preserving audio time-stretcher.
// Two backends:
//   - AudioDspMode::Sonic       (Apache-2.0, ~25ms latency, <1% CPU, crispest podcast dialogue)
//   - AudioDspMode::Signalsmith (MIT, ~80ms latency, smooth polyphonic music + dialogue)
//   - AudioDspMode::Off         (audio untouched)

enum class AudioDspMode { Off = 0, Sonic = 1, Signalsmith = 2 };

class AudioStretcher {
public:
    static constexpr int kMaxChannels = 16;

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

        if (m_mode == AudioDspMode::Sonic) {
            m_sonic = sonicCreateStream(sampleRate, channels);
            if (!m_sonic) return false;
            sonicSetQuality(m_sonic, 1);
            sonicSetSpeed(m_sonic, 1.0f);
            m_pullScratch.resize((size_t)4096 * (size_t)channels);
            return true;
        }

        if (m_mode == AudioDspMode::Signalsmith) {
            // Balanced low-latency config: 80ms block, 20ms hop, split computation
            // to keep per-callback CPU smooth inside 10ms WASAPI audio deadlines.
            int block = (sampleRate * 8) / 100;
            int interval = (sampleRate * 2) / 100;
            if (block < 512) block = 512;
            if (interval < 128) interval = 128;
            m_signalsmith.configure(channels, block, interval, true);
            m_signalsmith.setTransposeFactor(1.0f);
            m_inPlanar.resize((size_t)channels);
            m_outPlanar.resize((size_t)channels);
            for (int c = 0; c < channels; ++c) {
                m_inPlanar[(size_t)c].resize(4096, 0.0f);
                m_outPlanar[(size_t)c].resize(4096, 0.0f);
            }
            m_inPtrs.resize((size_t)channels);
            m_outPtrs.resize((size_t)channels);
            return true;
        }
        return false;
    }

    void Destroy() {
        if (m_sonic) {
            sonicDestroyStream(m_sonic);
            m_sonic = nullptr;
        }
        m_mode = AudioDspMode::Off;
        m_backlogInFrames = 0.0;
        m_inAcc = 0.0;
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
        if (m_mode == AudioDspMode::Sonic && m_sonic) {
            sonicDestroyStream(m_sonic);
            m_sonic = sonicCreateStream(m_sampleRate, m_channels);
            if (m_sonic) {
                sonicSetQuality(m_sonic, 1);
                sonicSetSpeed(m_sonic, (float)m_speed);
            }
        } else if (m_mode == AudioDspMode::Signalsmith) {
            m_signalsmith.reset();
        }
    }

    // Push `numFrames` interleaved float frames and append any produced output
    // frames into `outInterleaved`. Returns number of output frames appended.
    int Process(const float* inInterleaved, int numFrames, std::vector<float>& outInterleaved) {
        if (numFrames <= 0 || !inInterleaved) return 0;

        if (m_mode == AudioDspMode::Sonic) {
            if (!m_sonic) return 0;
            sonicSetSpeed(m_sonic, (float)m_speed);
            if (!sonicWriteFloatToStream(m_sonic, inInterleaved, numFrames))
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
                memcpy(outInterleaved.data() + oldSz, m_pullScratch.data(), addSz * sizeof(float));
                totalGot += got;
            }
            m_backlogInFrames += (double)numFrames - (double)totalGot * m_speed;
            if (m_backlogInFrames < 0.0) m_backlogInFrames = 0.0;
            return totalGot;
        }

        if (m_mode == AudioDspMode::Signalsmith) {
            m_inAcc += (double)numFrames / m_speed;
            int outFrames = (int)floor(m_inAcc);
            if (outFrames < 1) outFrames = 1;
            if (outFrames > numFrames) outFrames = numFrames;
            m_inAcc -= (double)outFrames;

            for (int c = 0; c < m_channels; ++c) {
                if ((int)m_inPlanar[(size_t)c].size() < numFrames)
                    m_inPlanar[(size_t)c].resize((size_t)numFrames);
                if ((int)m_outPlanar[(size_t)c].size() < outFrames)
                    m_outPlanar[(size_t)c].resize((size_t)outFrames);
                m_inPtrs[(size_t)c] = m_inPlanar[(size_t)c].data();
                m_outPtrs[(size_t)c] = m_outPlanar[(size_t)c].data();
            }
            for (int i = 0; i < numFrames; ++i) {
                const float* src = inInterleaved + (size_t)i * (size_t)m_channels;
                for (int c = 0; c < m_channels; ++c)
                    m_inPlanar[(size_t)c][(size_t)i] = src[c];
            }

            m_signalsmith.process(m_inPtrs.data(), numFrames, m_outPtrs.data(), outFrames);

            size_t oldSz = outInterleaved.size();
            outInterleaved.resize(oldSz + (size_t)outFrames * (size_t)m_channels);
            float* dst = outInterleaved.data() + oldSz;
            for (int i = 0; i < outFrames; ++i) {
                float* f = dst + (size_t)i * (size_t)m_channels;
                for (int c = 0; c < m_channels; ++c)
                    f[c] = m_outPlanar[(size_t)c][(size_t)i];
            }
            m_backlogInFrames = (double)(m_signalsmith.inputLatency() + m_signalsmith.outputLatency());
            return outFrames;
        }

        return 0;
    }

    // Approximate unread input frames currently buffered inside the DSP engine.
    double EstimatedInputBacklogFrames() const { return m_backlogInFrames; }
    int Channels() const { return m_channels; }
    int SampleRate() const { return m_sampleRate; }
    AudioDspMode Mode() const { return m_mode; }

private:
    AudioDspMode m_mode = AudioDspMode::Off;
    int m_sampleRate = 48000;
    int m_channels = 2;
    double m_speed = 1.0;
    double m_inAcc = 0.0;
    double m_backlogInFrames = 0.0;

    sonicStream m_sonic = nullptr;
    std::vector<float> m_pullScratch;

    signalsmith::stretch::SignalsmithStretch<float> m_signalsmith;
    std::vector<std::vector<float>> m_inPlanar;
    std::vector<std::vector<float>> m_outPlanar;
    std::vector<float*> m_inPtrs;
    std::vector<float*> m_outPtrs;
};
