#pragma once
#include <windows.h>

#include <atomic>
#include <cstdint>
#include <string>
#include <thread>

#include "../dsp/effects.h"

namespace sonaris::audio {

enum class Status : int { Stopped, Starting, Running, NoCable, NoMic, MicDenied, Failed };

struct Config {
    std::wstring micId;      // empty: system default
    std::wstring monitorId;  // empty: system default
    bool monitor = false;
};

struct Stats {
    std::atomic<uint64_t> captured{0}, renderedCable{0}, renderedMonitor{0};
    std::atomic<uint32_t> underruns{0}, captureRate{0}, capturePeriod{0}, renderPeriod{0};
};

class Engine {
public:
    explicit Engine(const dsp::Params& params) : params_(params) {}
    ~Engine() { Stop(); }

    // `message` is posted to `window` on every status change.
    void Start(const Config& config, HWND window, UINT message);
    void Stop();

    Status status() const { return status_; }
    float TakeLevel() { return level_.exchange(0.f); }
    const Stats& stats() const { return stats_; }
    void SetMonitorGain(float gain) { monitorGain_ = gain; }

private:
    void Run(Config config);
    void Report(Status status);

    const dsp::Params& params_;
    std::thread thread_;
    HANDLE stop_ = nullptr;
    HWND window_ = nullptr;
    UINT message_ = 0;
    std::atomic<Status> status_{Status::Stopped};
    std::atomic<float> level_{0.f};
    std::atomic<float> monitorGain_{1.f};
    Stats stats_;
};

}  // namespace sonaris::audio
