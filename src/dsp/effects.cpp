#include "effects.h"

#include <algorithm>
#include <cmath>

namespace sonaris::dsp {
namespace {

constexpr float kPi = 3.14159265358979f;

constexpr EffectSpec kSpecs[kEffectCount] = {
    {L"Original", L"Tu voz sin cambios", 0, {}},
    {L"Grave", L"Voz profunda", 1, {{L"Tono", L"semitonos", -10, -2, -5, 1}}},
    {L"Agudo", L"Voz aguda", 1, {{L"Tono", L"semitonos", 2, 10, 5, 1}}},
    {L"Robot", L"Metálica y sintética", 2,
     {{L"Frecuencia", L"Hz", 30, 200, 60, 5}, {L"Intensidad", L"%", 0, 100, 80, 5}}},
    {L"Radio", L"Walkie-talkie", 1, {{L"Saturación", L"x", 1, 8, 3, 0.5f}}},
    {L"Eco", L"Repeticiones", 2,
     {{L"Retardo", L"ms", 80, 600, 220, 10}, {L"Repetición", L"%", 0, 75, 35, 5}}},
};

float Coefficient(float ms, float rate) { return 1.f - std::exp(-1.f / (0.001f * ms * rate)); }

}  // namespace

const EffectSpec& Spec(int effect) { return kSpecs[std::clamp(effect, 0, kEffectCount - 1)]; }

void PitchShifter::Prepare(float sampleRate) {
    window_ = 0.04f * sampleRate;
    size_t size = 1;
    while (size < static_cast<size_t>(window_) + 4) size <<= 1;
    buf_.assign(size, 0.f);
    Reset();
}

void PitchShifter::Reset() {
    std::fill(buf_.begin(), buf_.end(), 0.f);
    write_ = 0;
    phase_ = 0;
}

float PitchShifter::Process(float in, float ratio) {
    const size_t mask = buf_.size() - 1;
    buf_[write_ & mask] = in;

    // The delay of each head changes by (1 - ratio) samples per sample.
    phase_ += (1.f - ratio) / window_;
    phase_ -= std::floor(phase_);

    float out = 0;
    for (int head = 0; head < 2; ++head) {
        float p = phase_ + 0.5f * head;
        if (p >= 1.f) p -= 1.f;
        const float delay = p * window_ + 1.f;
        const size_t whole = static_cast<size_t>(delay);
        const float frac = delay - static_cast<float>(whole);
        const float a = buf_[(write_ - whole) & mask];
        const float b = buf_[(write_ - whole - 1) & mask];
        const float s = std::sin(kPi * p);
        out += (a + (b - a) * frac) * s * s;  // the two gains always add up to 1
    }
    ++write_;
    return out;
}

void Biquad::HighPass(float sampleRate, float freq) {
    const float w = 2 * kPi * freq / sampleRate, c = std::cos(w), alpha = std::sin(w) / 1.41421356f;
    const float a0 = 1 + alpha;
    b0 = (1 + c) / 2 / a0;
    b1 = -(1 + c) / a0;
    b2 = b0;
    a1 = -2 * c / a0;
    a2 = (1 - alpha) / a0;
}

void Biquad::LowPass(float sampleRate, float freq) {
    const float w = 2 * kPi * freq / sampleRate, c = std::cos(w), alpha = std::sin(w) / 1.41421356f;
    const float a0 = 1 + alpha;
    b0 = (1 - c) / 2 / a0;
    b1 = (1 - c) / a0;
    b2 = b0;
    a1 = -2 * c / a0;
    a2 = (1 - alpha) / a0;
}

void Chain::Prepare(float sampleRate) {
    rate_ = sampleRate;
    deep_.Prepare(sampleRate);
    high_.Prepare(sampleRate);
    comb_.assign(static_cast<size_t>(0.008f * sampleRate) + 1, 0.f);
    echo_.assign(static_cast<size_t>(0.7f * sampleRate) + 1, 0.f);
    hp1_.HighPass(sampleRate, 400);
    hp2_.HighPass(sampleRate, 400);
    lp1_.LowPass(sampleRate, 3000);
    lp2_.LowPass(sampleRate, 3000);
    for (int e = 0; e < kEffectCount; ++e) Reset(e);
    current_ = previous_ = 0;
    fade_ = 1;
    envelope_ = 0;
    gateGain_ = 0;
    gateHold_ = 0;
    echoDelay_ = 0;
}

void Chain::Reset(int effect) {
    switch (static_cast<Effect>(effect)) {
        case Effect::Deep: deep_.Reset(); break;
        case Effect::High: high_.Reset(); break;
        case Effect::Robot:
            std::fill(comb_.begin(), comb_.end(), 0.f);
            combPos_ = 0;
            oscPhase_ = 0;
            break;
        case Effect::Radio: hp1_.Reset(), hp2_.Reset(), lp1_.Reset(), lp2_.Reset(); break;
        case Effect::Echo:
            std::fill(echo_.begin(), echo_.end(), 0.f);
            echoPos_ = 0;
            echoDelay_ = 0;
            break;
        default: break;
    }
}

float Chain::Run(int effect, float x, const float* p) {
    switch (static_cast<Effect>(effect)) {
        case Effect::Deep: return deep_.Process(x, std::exp2(p[0] / 12.f));
        case Effect::High: return high_.Process(x, std::exp2(p[0] / 12.f));
        case Effect::Robot: {
            const float mix = p[1] / 100.f;
            oscPhase_ += p[0] / rate_;
            oscPhase_ -= std::floor(oscPhase_);
            const float modulated = x * std::sin(2 * kPi * oscPhase_) * 1.4f;
            const float y = x + (modulated - x) * mix;
            const float out = y + comb_[combPos_] * 0.5f * mix;
            comb_[combPos_] = out;
            combPos_ = (combPos_ + 1) % comb_.size();
            return out;
        }
        case Effect::Radio: {
            const float band = lp2_.Process(lp1_.Process(hp2_.Process(hp1_.Process(x))));
            const float driven = band * p[0];
            return driven / (1.f + std::fabs(driven));
        }
        case Effect::Echo: {
            const float target = std::min(p[0] * 0.001f * rate_, static_cast<float>(echo_.size() - 2));
            // Glide towards a new delay time to avoid clicks.
            echoDelay_ = echoDelay_ == 0 ? target : echoDelay_ + (target - echoDelay_) * 0.0005f;
            float read = static_cast<float>(echoPos_) - echoDelay_;
            if (read < 0) read += static_cast<float>(echo_.size());
            const size_t i = static_cast<size_t>(read);
            const float frac = read - static_cast<float>(i);
            const float a = echo_[i % echo_.size()], b = echo_[(i + 1) % echo_.size()];
            const float delayed = a + (b - a) * frac;
            echo_[echoPos_] = x + delayed * (p[1] / 100.f);
            echoPos_ = (echoPos_ + 1) % echo_.size();
            return x + delayed * 0.6f;
        }
        default: return x;
    }
}

void Chain::Process(float* data, size_t frames, const Params& params) {
    const int wanted = params.enabled.load(std::memory_order_relaxed)
                           ? std::clamp(params.effect.load(std::memory_order_relaxed), 0, kEffectCount - 1)
                           : 0;
    if (wanted != current_ && fade_ >= 1) {
        previous_ = current_;
        current_ = wanted;
        fade_ = 0;
        Reset(current_);
    }

    float p[kMaxParams], q[kMaxParams];
    for (int i = 0; i < kMaxParams; ++i) {
        p[i] = params.value[current_][i].load(std::memory_order_relaxed);
        q[i] = params.value[previous_][i].load(std::memory_order_relaxed);
    }

    const bool gate = params.gate.load(std::memory_order_relaxed);
    const float open = std::pow(10.f, params.gateDb.load(std::memory_order_relaxed) / 20.f);
    const float close = open * 0.5f;
    const float envAttack = Coefficient(1, rate_), envRelease = Coefficient(30, rate_);
    const float gainAttack = Coefficient(5, rate_), gainRelease = Coefficient(80, rate_);
    const size_t hold = static_cast<size_t>(0.15f * rate_);
    const float fadeStep = 1.f / (0.02f * rate_);

    for (size_t n = 0; n < frames; ++n) {
        float x = data[n];
        if (gate) {
            const float level = std::fabs(x);
            envelope_ += (level - envelope_) * (level > envelope_ ? envAttack : envRelease);
            if (envelope_ > open) gateHold_ = hold;
            else if (envelope_ < close && gateHold_ > 0) --gateHold_;
            const float target = gateHold_ > 0 ? 1.f : 0.f;
            gateGain_ += (target - gateGain_) * (target > gateGain_ ? gainAttack : gainRelease);
            x *= gateGain_;
        }

        float y = Run(current_, x, p);
        if (fade_ < 1) {
            y = y * fade_ + Run(previous_, x, q) * (1 - fade_);
            fade_ = std::min(1.f, fade_ + fadeStep);
        }

        // Soft knee above 0.9 so the output never clips.
        const float a = std::fabs(y);
        if (a > 0.9f) y = std::copysign(0.9f + 0.1f * std::tanh((a - 0.9f) * 10.f), y);
        data[n] = y;
    }
}

}  // namespace sonaris::dsp
