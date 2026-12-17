#pragma once
#include <algorithm>
#include <cmath>
#include <vector>
#include "sustained.h"

// Streaming waveform-similarity overlap-add (WSOLA) for speed-up only.
// Copy real samples between joins. Choose a single splice for the whole mix
// so that even out-of-phase stereo and a newly active center stay aligned.
class MaximumStretcher {
public:
    void Init(int sampleRate, int channels) {
        channels_ = channels;
        hop_ = tones_.Init(sampleRate, channels);
        stride_ = std::max(1, sampleRate / 24000);
        // 4 hops of lookahead, two 4x request intervals, one search radius,
        // plus two crossfades growing at up to 3 hops each, and rounding.
        capacity_ = 20 * hop_ + 8;
        history_.resize((size_t)channels * 2 * capacity_);
        fade_.resize(hop_);
        for (int i = 0; i < hop_; ++i)
            fade_[i] = 0.5f - 0.5f * (float)std::cos(3.141592653589793 * i / (hop_ - 1));
        Reset();
    }

    void Reset() {
        std::fill(history_.begin(), history_.end(), 0.f);
        write_ = lag_ = oldLag_ = phase_ = 0;
        fraction_ = 0;
        position_ = 0;
        lastCenter_ = previousCenter_ = 0;
        tones_.Reset();
        compensation_ = 0;
    }

    int Process(const float* input, int frames, double speed, const std::vector<int>& active,
                std::vector<float>& out) {
        const size_t start = out.size();
        const double step = 1.0 / speed;
        const int count = (int)std::floor(fraction_ + frames * step + 1e-9);
        out.resize(start + (size_t)count * channels_, 0.f);
        // Count output samples on a fractional clock independent of the chosen
        // splices. Keep the same clock across speed changes and host callbacks.
        int consumed = 0;
        for (int i = 0; i < count; ++i) {
            const int next = std::min(frames, (int)std::ceil((i + 1 - fraction_) * speed - 1e-9));
            Write(input ? input + (size_t)consumed * channels_ : nullptr, next - consumed, active);
            consumed = next;
            if (phase_ == 0) SelectJoin(active, speed);
            Read(out.data() + start + (size_t)i * channels_, active);
        }
        Write(input ? input + (size_t)consumed * channels_ : nullptr, frames - consumed, active);
        fraction_ += frames * step - count;
        return count;
    }

    int Flush(std::vector<float>& out, int limit, double speed, const std::vector<int>& active) {
        // Run the normal synthesis path through the exit fade, even when it
        // spans a hop boundary. Never expose the added silence as a new tail.
        int frames = std::min(lag_, (int)std::ceil((std::min(limit, lag_) - fraction_) * speed));
        if (frames <= 0) return 0;
        const int count = Process(nullptr, frames, speed, active, out);
        Reset();
        return count;
    }

    int Backlog() const { return lag_; }

private:
    // Planar mirrored ring. No allocations or wrap checks inside the search.
    void Write(const float* src, int frames, const std::vector<int>& active) {
        for (int i = 0; i < frames; ++i) {
            for (int c : active) {
                float* p = history_.data() + (size_t)c * 2 * capacity_ + write_;
                const float v = src ? src[(size_t)i * channels_ + c] : 0.f;
                p[0] = p[capacity_] = std::isfinite(v) ? v : 0.f;
            }
            if (++write_ == capacity_) write_ = 0;
        }
        position_ += frames;
        lag_ += frames;
        oldLag_ += frames;
    }

    const float* Window(int c, int lag) const {
        return history_.data() + (size_t)c * 2 * capacity_ + write_ + (write_ < lag ? capacity_ : 0) - lag;
    }

    struct Match {
        float score = -2;
        int lag = 0;
        float compensation = 0;
    };

    void Search(Match& best, int first, int last, int step, const std::vector<int>& active) const {
        for (int candidate = first; candidate <= last; candidate += step) {
            float ab = 0, aa = 0, bb = 0;
            for (int c : active) {
                const float* a = Window(c, oldLag_);
                const float* b = Window(c, candidate);
                for (int i = 0; i < hop_; i += step) {
                    ab += a[i] * b[i];
                    aa += a[i] * a[i];
                    bb += b[i] * b[i];
                }
            }
            // Normalized similarity also penalizes mismatched amplitudes.
            // A timing penalty limits drift on vowels and periodic music.
            const float inv = 1.f / (aa + bb + 1e-18f);
            const float similarity = 2.f * ab * inv;
            const float distance = (float)(candidate - target_) / hop_;
            const float score = similarity - 0.45f * distance * distance;
            if (score > best.score) {
                // Preserve power for uncorrelated sounds, unity gain for
                // identical waveforms. Don't boost a fade to/from silence.
                const float balance = 2.f * std::min(aa, bb) * inv;
                best = {score, candidate, std::clamp(balance - similarity, 0.f, 1.f)};
            }
        }
    }

    void SelectJoin(const std::vector<int>& active, double speed) {
        // Bungee outputs the grain centered two requests ago. Track the
        // actual positions so the paths stay aligned across tempo changes.
        const double center = position_ - 4 * hop_;
        target_ = (int)(position_ - previousCenter_);
        previousCenter_ = lastCenter_;
        lastCenter_ = center;
        if (!active.empty())
            tones_.Render(active, Window(0, 8 * hop_), 2 * capacity_, center, speed, lag_ >= target_ - hop_);

        oldLag_ = lag_;
        compensation_ = 0;
        // Build lookahead by playing the opening samples once at native pitch,
        // without zero padding, replaying the opening, or rewinding a read head.
        if (target_ < 5 * hop_ || lag_ < target_ - hop_) return;
        if (active.empty()) {
            lag_ = std::min(lag_, target_);
            return;
        }
        tones_.Align(Window(0, oldLag_), 2 * capacity_);
        const int first = target_ - hop_;
        const int last = std::min(lag_, target_ + hop_);
        Match coarse;
        Search(coarse, first, last, stride_, active);
        Match fine;
        Search(fine, std::max(first, coarse.lag - stride_), std::min(last, coarse.lag + stride_), 1, active);
        // Even an overflowing correlation must keep the read head bounded.
        lag_ = fine.lag ? fine.lag : last;
        compensation_ = fine.compensation;
    }

    void Read(float* dst, const std::vector<int>& active) {
        const float mix = fade_[phase_];
        const float gain = 1.f / std::sqrt(1.f - 2.f * compensation_ * mix * (1.f - mix));
        for (int c : active) {
            const float a = *Window(c, oldLag_);
            const float b = *Window(c, lag_);
            dst[c] = tones_.Blend((a + mix * (b - a)) * gain, c, phase_, mix);
        }
        --oldLag_;
        --lag_;
        if (++phase_ == hop_) {
            phase_ = 0;
            tones_.EndHop();
            oldLag_ = lag_;
            compensation_ = 0;
        }
    }

    SustainedTones tones_;
    double position_ = 0, previousCenter_ = 0, lastCenter_ = 0;
    int target_ = 0;
    int channels_ = 0, hop_ = 0, stride_ = 0, capacity_ = 0;
    int write_ = 0, lag_ = 0, oldLag_ = 0, phase_ = 0;
    double fraction_ = 0;
    float compensation_ = 0;
    std::vector<float> history_, fade_;
};
