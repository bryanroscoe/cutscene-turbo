#pragma once
#include <algorithm>
#include <cmath>
#include <complex>
#include <memory>
#include <vector>
#include "bungee/Bungee.h"
#include "signalsmith-linear/fft.h"

// Bungee and Sonic analyse the plain sum of the channels. Exactly opposite
// channels sum to zero and lose their pitch, so give odd channels (the right
// side of each pair) a smaller share going in and undo it coming out.
inline constexpr float AnalysisWeight(int channel) { return channel & 1 ? 0.6f : 1.0f; }

// Render held notes through Bungee's grain API. At unity pitch it takes an
// eight-hop window and returns one hop, timestamped two requests behind.
// Staying on that same grid lets the waveform path take over on changes.
class SustainedTones {
public:
    int Init(int sampleRate, int channels) {
        rate_ = sampleRate;
        // Ask the library for its synthesis interval at this sample rate.
        Bungee::Stretcher<Bungee::Basic> probe({rate_, rate_}, 1);
        Bungee::Request r{0, 1, 1, true, resampleMode_autoOut};
        probe.next(r);
        hop_ = (int)r.position;
        const int n = 8 * hop_;
        fft_.resize(n);
        window_.resize(n);
        for (int i = 0; i < n; ++i)
            window_[i] = 0.5f - 0.5f * (float)std::cos(6.283185307179586 * i / n);
        input_.resize((size_t)n * channels);
        scratch_.resize(n);
        bins_.resize(n / 2);
        power_.resize(n / 2);
        previous_.resize(n / 2);
        layout_.reserve(channels);
        index_.resize(channels);
        Reset();
        return hop_;
    }

    void Reset() {
        layout_.clear();
        chunk_ = {};
        primed_ = false;
        mixStart_ = mixEnd_ = 0;
        polarity_ = 1;
        powerStart_ = powerEnd_ = 0;
        steady_ = 0;
        std::fill(previous_.begin(), previous_.end(), 0.f);
    }

    // Input is a planar mirrored history. On channel expansion, fade out on
    // the old layout before rebuilding. The waveform path stays continuous.
    void Render(const std::vector<int>& active, const float* history, int stride,
                double position, double speed, bool caughtUp) {
        mixStart_ = mixEnd_;
        powerStart_ = powerEnd_;
        const bool changing = layout_.size() != active.size();
        if (changing && mixStart_ == 0) {
            Reset();
            layout_ = active;
            std::fill(index_.begin(), index_.end(), -1);
            for (int k = 0; k < (int)active.size(); ++k) index_[active[k]] = k;
            engine_ = std::make_unique<Bungee::Stretcher<Bungee::Basic>>(
                Bungee::SampleRates{rate_, rate_}, (int)active.size());
        }

        const int n = 8 * hop_;
        for (int k = 0; k < (int)layout_.size(); ++k) {
            const float* source = history + (size_t)layout_[k] * stride;
            float* weighted = input_.data() + (size_t)k * n;
            const float weight = AnalysisWeight(layout_[k]);
            for (int i = 0; i < n; ++i) weighted[i] = source[i] * weight;
        }
        Bungee::Request r{position, speed, 1, !primed_, resampleMode_autoOut};
        engine_->specifyGrain(r, position - n / 2);
        engine_->analyseGrain(input_.data(), n);
        engine_->synthesiseGrain(chunk_);
        primed_ = true;

        // Require a run of stable spectra. Back off quickly on consonants,
        // percussion and other changes visible in the lookahead window.
        if (caughtUp && !changing && StableSpectrum())
            steady_ = std::min(steady_ + 1, 6);
        else
            steady_ = 0;
        mixEnd_ = steady_ >= 5 ? std::min(1.f, mixStart_ + .25f)
                              : std::max(0.f, mixStart_ - .5f);
    }

    // Estimate the phase relationship once per transition, across the whole
    // layout. Opposing waveforms would cancel halfway through a linear fade.
    void Align(const float* continuation, int stride) {
        if (mixStart_ == mixEnd_ || !chunk_.data || chunk_.frameCount != hop_) return;
        float cross = 0, energy = 0;
        for (int c : layout_) {
            const float* a = continuation + (size_t)c * stride;
            const float* b = chunk_.data + index_[c] * chunk_.channelStride;
            const float gain = 1.f / AnalysisWeight(c);
            for (int i = 0; i < hop_; ++i) {
                const float tonal = b[i] * gain;
                cross += a[i] * tonal;
                energy += a[i] * a[i] + tonal * tonal;
            }
        }
        if (mixStart_ == 0) polarity_ = cross < 0 ? -1.f : 1.f;
        const float similarity = 2.f * cross * polarity_ / (energy + 1e-18f);
        // Changing the gain abruptly partway through a multi-hop fade can
        // click. Start each hop at the previous hop's exact endpoint.
        powerEnd_ = std::clamp(1.f - similarity, 0.f, 1.f);
        if (mixStart_ == 0 || mixStart_ == 1) powerStart_ = powerEnd_;
    }

    float Blend(float waveform, int c, int phase, float fade) const {
        if (!chunk_.data || phase >= chunk_.frameCount || index_[c] < 0) return waveform;
        const float mix = mixStart_ + (mixEnd_ - mixStart_) * fade;
        if (mix == 0) return waveform;
        const float tonal = polarity_ / AnalysisWeight(c) * chunk_.data[index_[c] * chunk_.channelStride + phase];
        if (mix == 1) return tonal;
        const float compensation = powerStart_ + (powerEnd_ - powerStart_) * fade;
        const float power = 1.f - 2.f * compensation * mix * (1.f - mix);
        return (waveform + (tonal - waveform) * mix) / std::sqrt(power);
    }

    void EndHop() { chunk_.data = nullptr; }

private:
    bool StableSpectrum() {
        std::fill(power_.begin(), power_.end(), 0.f);
        for (int k = 0; k < (int)layout_.size(); ++k) {
            const float* x = input_.data() + (size_t)k * window_.size();
            for (size_t i = 0; i < window_.size(); ++i) scratch_[i] = x[i] * window_[i];
            fft_.fft(scratch_.data(), bins_.data());
            for (size_t i = 0; i < bins_.size(); ++i) power_[i] += std::norm(bins_[i]);
        }
        float delta = 0, energy = 0;
        for (size_t i = 0; i < power_.size(); ++i) {
            const float mag = std::sqrt(power_[i]);
            const float diff = mag - previous_[i];
            delta += diff * diff;
            energy += power_[i] + previous_[i] * previous_[i];
            previous_[i] = mag;
        }
        return energy > 1e-10f && delta < .035f * energy;
    }

    bool primed_ = false;
    int rate_ = 0, hop_ = 0, steady_ = 0;
    float polarity_ = 1, powerStart_ = 0, powerEnd_ = 0;
    float mixStart_ = 0, mixEnd_ = 0;
    std::unique_ptr<Bungee::Stretcher<Bungee::Basic>> engine_;
    Bungee::OutputChunk chunk_{};
    std::vector<int> layout_, index_;
    signalsmith::linear::RealFFT<float> fft_;
    std::vector<std::complex<float>> bins_;
    std::vector<float> window_, scratch_, input_, power_, previous_;
};
