#pragma once
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace sonaris::dsp {

// Resampling FIFO between two devices with independent clocks.
// The consumption rate is nudged (at most 0.5 %) to hold the fill level at its target.
// Single-threaded: both ends run on the audio thread.
class DriftFifo {
public:
    void Prepare(double inRate, double outRate, size_t targetFrames) {
        base_ = inRate / outRate;
        target_ = std::max<size_t>(targetFrames, 8);
        size_t size = 1;
        while (size < target_ * 8 + 8192) size <<= 1;
        buf_.assign(size, 0.f);
        write_ = 0;
        read_ = 0;
        correction_ = 0;
        drift_ = 0;
        primed_ = false;
        underruns_ = 0;
    }

    void Push(const float* data, size_t frames) {
        const size_t mask = buf_.size() - 1;
        for (size_t i = 0; i < frames; ++i) buf_[write_++ & mask] = data[i];
        // Consumer stalled: drop the oldest audio.
        if (Fill() > static_cast<double>(buf_.size() - 4))
            read_ = static_cast<double>(write_ - target_);
    }

    void Pull(float* out, size_t frames) {
        if (!primed_) {
            if (Fill() < static_cast<double>(target_)) {
                std::fill(out, out + frames, 0.f);
                return;
            }
            primed_ = true;
            read_ = std::max(1.0, static_cast<double>(write_) - static_cast<double>(target_));
        }
        if (Fill() > static_cast<double>(target_ * 4)) read_ = static_cast<double>(write_ - target_);

        // PI control: the integral learns the clock mismatch so the fill settles on the target.
        const double error = (Fill() - static_cast<double>(target_)) / static_cast<double>(target_);
        drift_ = std::clamp(drift_ + error * 0.000003, -0.004, 0.004);
        correction_ += (std::clamp(error * 0.005 + drift_, -0.005, 0.005) - correction_) * 0.05;
        const double step = base_ * (1.0 + correction_);
        const size_t mask = buf_.size() - 1;

        for (size_t n = 0; n < frames; ++n) {
            if (Fill() < 3.0) {
                std::fill(out + n, out + frames, 0.f);
                primed_ = false;
                ++underruns_;
                return;
            }
            const uint64_t i = static_cast<uint64_t>(read_);
            const float t = static_cast<float>(read_ - static_cast<double>(i));
            const float a = buf_[(i - 1) & mask], b = buf_[i & mask];
            const float c = buf_[(i + 1) & mask], d = buf_[(i + 2) & mask];
            // Catmull-Rom interpolation.
            out[n] = b + 0.5f * t * (c - a + t * (2 * a - 5 * b + 4 * c - d + t * (3 * (b - c) + d - a)));
            read_ += step;
        }
    }

    double Fill() const { return static_cast<double>(write_) - read_; }
    uint32_t Underruns() const { return underruns_; }

private:
    std::vector<float> buf_;
    uint64_t write_ = 0;
    double read_ = 0, base_ = 1, correction_ = 0, drift_ = 0;
    size_t target_ = 0;
    uint32_t underruns_ = 0;
    bool primed_ = false;
};

}  // namespace sonaris::dsp
