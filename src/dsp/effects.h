#pragma once
#include <array>
#include <atomic>
#include <cstddef>
#include <vector>

namespace sonaris::dsp {

enum class Effect : int { Original, Deep, High, Robot, Radio, Echo, Count };
inline constexpr int kEffectCount = static_cast<int>(Effect::Count);
inline constexpr int kMaxParams = 2;

struct ParamSpec {
    const wchar_t* name;
    const wchar_t* unit;
    float min, max, def, step;
};

struct EffectSpec {
    const wchar_t* name;
    const wchar_t* description;
    int paramCount;
    ParamSpec params[kMaxParams];
};

const EffectSpec& Spec(int effect);

// Written by the UI thread, read by the audio thread.
struct Params {
    std::atomic<int> effect{0};
    std::atomic<bool> enabled{true};
    std::atomic<bool> gate{true};
    std::atomic<float> gateDb{-45.f};
    std::array<std::array<std::atomic<float>, kMaxParams>, kEffectCount> value{};

    Params() {
        for (int e = 0; e < kEffectCount; ++e)
            for (int p = 0; p < Spec(e).paramCount; ++p) value[e][p] = Spec(e).params[p].def;
    }
};

// Delay-line pitch shifter: two read heads half a window apart, crossfaded.
class PitchShifter {
public:
    void Prepare(float sampleRate);
    void Reset();
    float Process(float in, float ratio);

private:
    std::vector<float> buf_;
    size_t write_ = 0;
    float window_ = 0, phase_ = 0;
};

struct Biquad {
    float b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0, z1 = 0, z2 = 0;
    void HighPass(float sampleRate, float freq);
    void LowPass(float sampleRate, float freq);
    float Process(float x) {
        const float y = b0 * x + z1;
        z1 = b1 * x - a1 * y + z2;
        z2 = b2 * x - a2 * y;
        return y;
    }
    void Reset() { z1 = z2 = 0; }
};

// Mono voice chain: gate -> effect -> limiter. Allocates only in Prepare().
class Chain {
public:
    void Prepare(float sampleRate);
    void Process(float* data, size_t frames, const Params& params);

private:
    float Run(int effect, float x, const float* p);
    void Reset(int effect);

    float rate_ = 48000;
    int current_ = 0, previous_ = 0;
    float fade_ = 1;

    float envelope_ = 0, gateGain_ = 0;
    size_t gateHold_ = 0;

    PitchShifter deep_, high_;
    float oscPhase_ = 0;
    std::vector<float> comb_, echo_;
    size_t combPos_ = 0, echoPos_ = 0;
    Biquad hp1_, hp2_, lp1_, lp2_;
    float echoDelay_ = 0;
};

}  // namespace sonaris::dsp
