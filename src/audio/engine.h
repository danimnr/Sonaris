#pragma once
#include <windows.h>

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>

#include "../dsp/effects.h"

namespace sonaris::audio {

enum class Status : int { Stopped, Starting, Running, NoMic, MicDenied, Failed };
enum class OutputState : int { Off, Running, Missing, Failed };
enum class Latency : int { Auto, Minimum, Balanced, Stable };

struct Config {
    bool monitor = false;    // hear yourself
    bool modulator = false;  // effects into VB-CABLE
    // Capture without playing anything: headsets only return their sidetone while the mic is in use.
    bool holdMic = false;
    std::wstring micId, outputId;  // empty: Windows default
    Latency latency = Latency::Auto;
};

// Read by the audio thread on every packet.
struct Live {
    std::atomic<float> volume{0.5f};          // monitor gain, 0..1
    std::atomic<bool> monitorModified{false};  // monitor the processed voice (needs the modulator)
};

struct OutputStats {
    std::atomic<uint32_t> rate{0}, channels{0}, period{0}, buffer{0}, queued{0}, underruns{0}, overruns{0};
    std::atomic<uint32_t> deviceDelayUs{0};  // written but not yet played, from the device clock
    std::atomic<uint64_t> frames{0};
};

struct Stats {
    std::atomic<uint32_t> captureRate{0}, captureChannels{0}, capturePeriod{0}, captureBuffer{0}, glitches{0};
    std::atomic<uint64_t> captured{0};
    std::atomic<uint32_t> captureDelayUs{0};  // age of a packet when we read it, from its timestamp
    std::atomic<bool> lowLatency{false}, raw{false};
    OutputStats monitor, cable;
};

// One thread, one microphone capture, up to two independent outputs. Nothing is opened
// while both features are off.
class Engine {
public:
    Engine(const dsp::Params& params, const Live& live) : params_(params), live_(live) {}
    ~Engine() { Stop(); }

    // Starts, reconfigures or stops as needed. `message` is posted to `window` on status changes.
    void Apply(const Config& config, HWND window, UINT message);
    // Reopens every device, for hot-plug and resume.
    void Restart();
    void Stop();

    bool running() const { return thread_.joinable(); }
    Status status() const { return status_; }
    OutputState monitorState() const { return monitorState_; }
    OutputState cableState() const { return cableState_; }
    float TakeLevel() { return level_.exchange(0.f); }
    const Stats& stats() const { return stats_; }

private:
    void Run();
    void Report(Status status);

    const dsp::Params& params_;
    const Live& live_;
    std::thread thread_;
    HANDLE stop_ = nullptr, changed_ = nullptr;
    std::mutex mutex_;  // guards config_ and reopen_; never taken per packet
    Config config_;
    bool reopen_ = false;
    HWND window_ = nullptr;
    UINT message_ = 0;
    std::atomic<Status> status_{Status::Stopped};
    std::atomic<OutputState> monitorState_{OutputState::Off}, cableState_{OutputState::Off};
    std::atomic<float> level_{0.f};
    Stats stats_;
};

}  // namespace sonaris::audio
