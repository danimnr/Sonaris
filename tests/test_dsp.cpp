// Behaviour checks for the DSP layer. Exit code = number of failures.
#include <cmath>
#include <cstdio>
#include <vector>

#include "../src/dsp/effects.h"
#include "../src/dsp/fifo.h"

using namespace sonaris::dsp;

namespace {

constexpr float kRate = 48000;
int failures = 0;

void Check(bool ok, const char* what) {
    std::printf("%s %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) ++failures;
}

std::vector<float> Sine(float freq, float amp, size_t n) {
    std::vector<float> v(n);
    for (size_t i = 0; i < n; ++i) v[i] = amp * std::sin(6.2831853f * freq * i / kRate);
    return v;
}

void Process(std::vector<float>& v, const Params& params) {
    Chain chain;
    chain.Prepare(kRate);
    for (size_t i = 0; i < v.size(); i += 480) chain.Process(v.data() + i, std::min<size_t>(480, v.size() - i), params);
}

// Frequency of the strongest DFT bin over the last second (1 Hz resolution).
int Dominant(const std::vector<float>& v) {
    int best = 0;
    double bestPower = 0;
    const size_t start = v.size() - 48000;
    for (int f = 100; f <= 1000; ++f) {
        double re = 0, im = 0;
        for (size_t i = 0; i < 48000; ++i) {
            const double a = 6.283185307179586 * f * i / 48000.0;
            re += v[start + i] * std::cos(a);
            im += v[start + i] * std::sin(a);
        }
        if (const double p = re * re + im * im; p > bestPower) bestPower = p, best = f;
    }
    return best;
}

float Peak(const std::vector<float>& v, size_t from = 0) {
    float peak = 0;
    for (size_t i = from; i < v.size(); ++i) peak = std::max(peak, std::fabs(v[i]));
    return peak;
}

}  // namespace

int main() {
    {
        Params p;
        p.gate = false;
        auto in = Sine(440, 0.5f, 4800), out = in;
        Process(out, p);
        Check(in == out, "Original leaves the signal untouched");
    }
    for (const auto& [effect, semitones] : {std::pair{Effect::Deep, -5.f}, std::pair{Effect::High, 5.f}}) {
        Params p;
        p.gate = false;
        p.effect = static_cast<int>(effect);
        p.value[static_cast<int>(effect)][0] = semitones;
        auto out = Sine(440, 0.5f, 96000);
        Process(out, p);
        const float expected = 440 * std::exp2(semitones / 12);
        // The crossfading heads add sidebands every 1/window, so allow that much error.
        Check(std::fabs(Dominant(out) - expected) <= 26, semitones < 0 ? "Grave lowers the pitch" : "Agudo raises the pitch");
    }
    {
        Params p;
        p.gateDb = -30;
        auto quiet = Sine(300, 0.005f, 48000);
        Process(quiet, p);
        Check(Peak(quiet) < 1e-4f, "Gate silences noise below the threshold");
        auto loud = Sine(300, 0.5f, 48000);
        Process(loud, p);
        Check(Peak(loud, 4800) > 0.45f, "Gate lets speech through");
    }
    for (int e = 0; e < kEffectCount; ++e) {
        Params p;
        p.effect = e;
        for (int i = 0; i < Spec(e).paramCount; ++i) p.value[e][i] = Spec(e).params[i].max;
        auto out = Sine(220, 1.0f, 96000);
        Process(out, p);
        bool finite = true;
        for (float s : out) finite &= std::isfinite(s);
        char what[64];
        std::snprintf(what, sizeof what, "%ls stays within full scale", Spec(e).name);
        Check(finite && Peak(out) <= 1.0f, what);
    }
    {
        Params p;
        p.gate = false;
        p.effect = static_cast<int>(Effect::Echo);
        std::vector<float> v(48000, 0.f);
        v[2000] = 0.8f;  // after the 20 ms effect crossfade
        Process(v, p);
        const size_t at = 2000 + static_cast<size_t>(0.22f * kRate);
        Check(std::fabs(v[at]) > 0.3f || std::fabs(v[at + 1]) > 0.3f, "Eco repeats after the configured delay");
    }
    // Two clocks 0.1 % apart for two minutes: no underruns, bounded latency.
    for (const double drift : {1.001, 0.999}) {
        DriftFifo fifo;
        fifo.Prepare(48000, 48000, 1200);  // one capture period plus 1.5 render periods
        std::vector<float> in(480, 0.1f), out(480);
        double produced = 0;
        double worst = 0;
        for (int block = 0; block < 12000; ++block) {
            produced += 480 * drift;
            while (produced >= 480) fifo.Push(in.data(), 480), produced -= 480;
            fifo.Pull(out.data(), 480);
            if (block > 100) worst = std::max(worst, fifo.Fill());
        }
        Check(fifo.Underruns() == 0 && worst < 2400, drift > 1 ? "Fifo absorbs a fast microphone" : "Fifo absorbs a slow microphone");
    }
    {
        DriftFifo fifo;
        fifo.Prepare(44100, 48000, 900);
        auto in = Sine(440, 0.5f, 441);
        std::vector<float> out(480), all;
        double phase = 0;
        for (int block = 0; block < 300; ++block) {
            for (float& s : in) s = 0.5f * static_cast<float>(std::sin(phase)), phase += 6.283185307179586 * 440 / 44100;
            fifo.Push(in.data(), in.size());
            fifo.Pull(out.data(), out.size());
            all.insert(all.end(), out.begin(), out.end());
        }
        Check(std::abs(Dominant(all) - 440) <= 3, "Fifo keeps the pitch when resampling 44.1 to 48 kHz");
    }
    return failures;
}
