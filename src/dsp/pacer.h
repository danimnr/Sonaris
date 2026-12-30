#pragma once
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace sonaris::dsp {

// Turns capture packets into render writes using the device buffer as the only queue,
// so no second FIFO adds latency. Resamples, and nudges the ratio (at most 0.5 %) so the
// queue left before each write stays at a small margin despite two independent clocks.
class Pacer {
public:
    struct Setup {
        double inRate = 48000, outRate = 48000;
        uint32_t capturePeriod = 480;  // input frames
        uint32_t renderPeriod = 480;   // output frames
        uint32_t margin = 144;         // output frames queued ahead of the engine
        uint32_t maxMargin = 960;
        bool adaptive = true;          // grow the margin after an underrun
    };

    // `maxInput` bounds the packet size; no allocation happens after this.
    void Prepare(Setup const& setup, size_t maxInput) {
        setup_ = setup;
        base_ = setup.inRate / setup.outRate;
        margin_ = setup.margin;
        history_.assign(maxInput + kHistory, 0.f);
        pos_ = 1;
        kept_ = kHistory;
        integral_ = correction_ = 0;
        primed_ = false;
        underruns_ = overruns_ = 0;
        ResetWindow();
    }

    // `queued` is the device padding, `space` the free frames. Returns the frames written to `out`,
    // which must hold `space` frames. `in` holds at most `maxInput` frames.
    size_t Process(const float* in, size_t frames, uint32_t queued, float* out, size_t space) {
        size_t written = 0;
        const bool starved = primed_ && queued == 0;
        if (starved) {
            ++underruns_;
            if (setup_.adaptive)
                margin_ = std::min(setup_.maxMargin, margin_ + static_cast<uint32_t>(setup_.outRate * 0.003));
        }
        const uint32_t target = Target();
        if (!primed_ || starved) {
            written = std::min<size_t>(space, target);
            std::fill_n(out, written, 0.f);
            primed_ = true;
            ResetWindow();
        } else if (queued > target + 2 * std::max(setup_.renderPeriod, CaptureOut())) {
            ++overruns_;  // the device stalled: drop this packet to shed latency
            ResetWindow();
            return 0;
        } else {
            Control(queued, frames, target);
        }

        std::copy_n(in, frames, history_.begin() + kept_);
        const size_t total = kept_ + frames;
        const double step = base_ * (1.0 + correction_);
        bool clipped = false;
        while (pos_ + 2 < static_cast<double>(total)) {
            const size_t i = static_cast<size_t>(pos_);
            const float t = static_cast<float>(pos_ - static_cast<double>(i));
            const float a = history_[i - 1], b = history_[i], c = history_[i + 1], d = history_[i + 2];
            if (written < space)
                out[written++] = b + 0.5f * t * (c - a + t * (2 * a - 5 * b + 4 * c - d + t * (3 * (b - c) + d - a)));
            else
                clipped = true;
            pos_ += step;
        }
        if (clipped) ++overruns_;  // counted per event, not per sample
        // Keep the samples the next packet still interpolates from.
        const size_t first = static_cast<size_t>(pos_) - 1;
        const size_t keep = std::min<size_t>(total - first, kHistory);
        std::copy(history_.begin() + (total - keep), history_.begin() + total, history_.begin());
        pos_ -= static_cast<double>(total - keep);
        kept_ = keep;
        return written;
    }

    uint32_t margin() const { return margin_; }
    uint32_t underruns() const { return underruns_; }
    uint32_t overruns() const { return overruns_; }

private:
    static constexpr size_t kHistory = 4;

    uint32_t CaptureOut() const {
        return static_cast<uint32_t>(setup_.capturePeriod * setup_.outRate / setup_.inRate);
    }
    uint32_t Target() const {
        const uint32_t capture = CaptureOut();
        return margin_ + (setup_.renderPeriod > capture ? setup_.renderPeriod - capture : 0);
    }
    void ResetWindow() {
        lowest_ = UINT32_MAX;
        elapsed_ = 0;
    }
    // The queue swings by a whole period with the phase of the two clocks, so steer by its
    // minimum over half a second, with an integral term that learns the clock mismatch.
    void Control(uint32_t queued, size_t frames, uint32_t target) {
        lowest_ = std::min(lowest_, queued);
        elapsed_ += static_cast<double>(frames) / setup_.inRate;
        if (elapsed_ < 0.5) return;
        const double error = (static_cast<double>(lowest_) - target) / setup_.outRate;  // seconds
        integral_ = std::clamp(integral_ + error * elapsed_ / 16.0, -0.004, 0.004);
        correction_ = std::clamp(error / 2.0 + integral_, -0.005, 0.005);
        ResetWindow();
    }

    Setup setup_;
    std::vector<float> history_;
    double base_ = 1, pos_ = 1, integral_ = 0, correction_ = 0, elapsed_ = 0;
    size_t kept_ = kHistory;
    uint32_t margin_ = 0, lowest_ = UINT32_MAX, underruns_ = 0, overruns_ = 0;
    bool primed_ = false;
};

}  // namespace sonaris::dsp
