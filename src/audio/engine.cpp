#include "engine.h"

#include <audioclient.h>
#include <avrt.h>
#include <ksmedia.h>
#include <mmreg.h>

#include <algorithm>
#include <cmath>
#include <memory>
#include <vector>

#include "../dsp/pacer.h"
#include "devices.h"

namespace sonaris::audio {
namespace {

enum class Sample { Float32, Int16, Int32 };

struct CoTaskFree {
    void operator()(void* p) const { CoTaskMemFree(p); }
};

struct Stream {
    winrt::com_ptr<IAudioClient> client;
    winrt::com_ptr<IAudioCaptureClient> capture;
    winrt::com_ptr<IAudioRenderClient> render;
    HANDLE event = nullptr;
    Sample sample = Sample::Float32;
    UINT32 rate = 0, channels = 0, period = 0, buffer = 0;
    bool lowLatency = false, raw = false;

    Stream() = default;
    Stream(const Stream&) = delete;
    ~Stream() {
        if (client) client->Stop();
        if (event) CloseHandle(event);
    }
};

bool SampleFormat(const WAVEFORMATEX& f, Sample& out) {
    WORD tag = f.wFormatTag;
    if (tag == WAVE_FORMAT_EXTENSIBLE) {
        const auto& ext = reinterpret_cast<const WAVEFORMATEXTENSIBLE&>(f);
        tag = ext.SubFormat == KSDATAFORMAT_SUBTYPE_IEEE_FLOAT ? WAVE_FORMAT_IEEE_FLOAT : WAVE_FORMAT_PCM;
    }
    if (tag == WAVE_FORMAT_IEEE_FLOAT && f.wBitsPerSample == 32) return out = Sample::Float32, true;
    if (tag == WAVE_FORMAT_PCM && f.wBitsPerSample == 16) return out = Sample::Int16, true;
    if (tag == WAVE_FORMAT_PCM && f.wBitsPerSample == 32) return out = Sample::Int32, true;
    return false;
}

HRESULT Activate(IMMDevice* device, bool raw, Stream& s) {
    s.client = nullptr;
    s.raw = false;
    const HRESULT hr = device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, s.client.put_void());
    if (FAILED(hr) || !raw) return hr;
    // Raw mode skips the driver's processing objects and the delay they add; not all offer it.
    if (const auto client2 = s.client.try_as<IAudioClient2>()) {
        AudioClientProperties properties{sizeof properties, FALSE, AudioCategory_Other, AUDCLNT_STREAMOPTIONS_RAW};
        s.raw = SUCCEEDED(client2->SetClientProperties(&properties));
    }
    return hr;
}

HRESULT Open(IMMDeviceEnumerator* enumerator, const std::wstring& id, bool isCapture, Latency latency, Stream& s) {
    winrt::com_ptr<IMMDevice> device;
    HRESULT hr = enumerator->GetDevice(id.c_str(), device.put());
    if (FAILED(hr)) return hr;

    const bool raw = latency == Latency::Auto || latency == Latency::Minimum;
    hr = Activate(device.get(), raw, s);
    if (FAILED(hr)) return hr;

    WAVEFORMATEX* mix = nullptr;
    hr = s.client->GetMixFormat(&mix);
    if (FAILED(hr)) return hr;
    const std::unique_ptr<WAVEFORMATEX, CoTaskFree> format(mix);
    if (!SampleFormat(*format, s.sample)) return AUDCLNT_E_UNSUPPORTED_FORMAT;
    s.rate = format->nSamplesPerSec;
    s.channels = format->nChannels;

    bool ready = false;
    if (latency != Latency::Stable) {
        if (const auto client3 = s.client.try_as<IAudioClient3>()) {
            UINT32 def = 0, fundamental = 0, min = 0, max = 0;
            if (SUCCEEDED(client3->GetSharedModeEnginePeriod(format.get(), &def, &fundamental, &min, &max))) {
                const UINT32 period = latency == Latency::Balanced ? def : min;
                // Its buffer is only about two periods, which drops samples on output. Worth it
                // there only when it actually buys a shorter period.
                const bool worthIt = isCapture || period < def;
                if (worthIt && SUCCEEDED(client3->InitializeSharedAudioStream(AUDCLNT_STREAMFLAGS_EVENTCALLBACK, period,
                                                                              format.get(), nullptr))) {
                    s.period = period;
                    s.lowLatency = ready = true;
                }
            }
        }
    }
    if (!ready) {
        // Plain shared mode; a failed client cannot be initialised twice.
        hr = Activate(device.get(), raw, s);
        if (FAILED(hr)) return hr;
        // Capacity, not latency: the pacer decides how much is actually queued.
        const REFERENCE_TIME duration = latency == Latency::Stable ? 1'000'000 : isCapture ? 0 : 400'000;
        hr = s.client->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_EVENTCALLBACK, duration, 0,
                                  format.get(), nullptr);
        if (FAILED(hr)) return hr;
        REFERENCE_TIME period = 0;
        s.client->GetDevicePeriod(&period, nullptr);
        s.period = static_cast<UINT32>(period * s.rate / 10'000'000);
    }

    hr = s.client->GetBufferSize(&s.buffer);
    if (FAILED(hr)) return hr;
    // Event mode requires a handle on render streams too, even though only capture is waited on.
    s.event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    hr = s.client->SetEventHandle(s.event);
    if (FAILED(hr)) return hr;
    return isCapture ? s.client->GetService(__uuidof(IAudioCaptureClient), s.capture.put_void())
                     : s.client->GetService(__uuidof(IAudioRenderClient), s.render.put_void());
}

void Downmix(const BYTE* data, const Stream& s, UINT32 frames, float* out) {
    const float scale = 1.f / static_cast<float>(s.channels);
    for (UINT32 n = 0; n < frames; ++n) {
        float sum = 0;
        for (UINT32 c = 0; c < s.channels; ++c) {
            const size_t i = static_cast<size_t>(n) * s.channels + c;
            switch (s.sample) {
                case Sample::Float32: sum += reinterpret_cast<const float*>(data)[i]; break;
                case Sample::Int16: sum += reinterpret_cast<const int16_t*>(data)[i] / 32768.f; break;
                case Sample::Int32: sum += reinterpret_cast<const int32_t*>(data)[i] / 2147483648.f; break;
            }
        }
        out[n] = sum * scale;
    }
}

// Writes mono to the front pair, ramping the gain across the block to avoid clicks.
void Spread(const float* mono, const Stream& s, UINT32 frames, float from, float to, BYTE* data) {
    const float step = (to - from) / static_cast<float>(frames);
    float gain = from;
    for (UINT32 n = 0; n < frames; ++n) {
        gain += step;
        const float v = std::clamp(mono[n] * gain, -1.f, 1.f);
        for (UINT32 c = 0; c < s.channels; ++c) {
            const size_t i = static_cast<size_t>(n) * s.channels + c;
            const float x = c < 2 ? v : 0.f;
            switch (s.sample) {
                case Sample::Float32: reinterpret_cast<float*>(data)[i] = x; break;
                case Sample::Int16: reinterpret_cast<int16_t*>(data)[i] = static_cast<int16_t>(x * 32767.f); break;
                case Sample::Int32: reinterpret_cast<int32_t*>(data)[i] = static_cast<int32_t>(x * 2147483392.f); break;
            }
        }
    }
}

// Current time on the clock WASAPI stamps packets with, in 100 ns units.
int64_t Now() {
    static const int64_t frequency = [] {
        LARGE_INTEGER f;
        QueryPerformanceFrequency(&f);
        return f.QuadPart;
    }();
    LARGE_INTEGER c;
    QueryPerformanceCounter(&c);
    return c.QuadPart / frequency * 10'000'000 + c.QuadPart % frequency * 10'000'000 / frequency;
}

struct Output {
    Stream stream;
    dsp::Pacer pacer;
    std::vector<float> scratch;
    float gain = 0;  // starts silent and fades in
    winrt::com_ptr<IAudioClock> clock;
    UINT64 clockFrequency = 0, written = 0;

    HRESULT Write(const float* mono, size_t frames, float target, OutputStats& stats) {
        UINT32 queued = 0;
        HRESULT hr = stream.client->GetCurrentPadding(&queued);
        if (FAILED(hr)) return hr;
        const size_t n = pacer.Process(mono, frames, queued, scratch.data(), stream.buffer - queued);
        stats.queued = queued;
        stats.underruns = pacer.underruns();
        stats.overruns = pacer.overruns();
        if (n == 0) return S_OK;
        BYTE* data = nullptr;
        hr = stream.render->GetBuffer(static_cast<UINT32>(n), &data);
        if (FAILED(hr)) return hr;
        const float next = gain + std::clamp(target - gain, -0.34f, 0.34f);  // full swing in 3 packets
        Spread(scratch.data(), stream, static_cast<UINT32>(n), gain, next, data);
        gain = next;
        stats.frames += n;
        written += n;
        hr = stream.render->ReleaseBuffer(static_cast<UINT32>(n), 0);
        // How far behind our last sample the device really is, by its own clock.
        UINT64 position = 0, at = 0;
        if (clock && clockFrequency && SUCCEEDED(clock->GetPosition(&position, &at)) && position > 0) {
            const double behind = static_cast<double>(written) / stream.rate -
                                  static_cast<double>(position) / clockFrequency -
                                  static_cast<double>(Now() - static_cast<int64_t>(at)) / 1e7;
            stats.deviceDelayUs = static_cast<uint32_t>(std::max(0.0, behind) * 1e6);
        }
        return hr;
    }
};

std::unique_ptr<Output> OpenOutput(IMMDeviceEnumerator* enumerator, const std::wstring& id, const Stream& mic,
                                   Latency latency, OutputStats& stats) {
    auto out = std::make_unique<Output>();
    if (id.empty() || FAILED(Open(enumerator, id, false, latency, out->stream))) return nullptr;
    Stream& s = out->stream;

    const auto ms = [&](double value) { return static_cast<uint32_t>(value * s.rate / 1000); };
    dsp::Pacer::Setup setup;
    setup.inRate = mic.rate;
    setup.outRate = s.rate;
    setup.capturePeriod = mic.period;
    setup.renderPeriod = s.period;
    setup.margin = ms(latency == Latency::Auto ? 3 : latency == Latency::Minimum ? 1.5
                      : latency == Latency::Balanced ? 8 : 25);
    setup.maxMargin = std::max(setup.margin, ms(latency == Latency::Stable ? 40 : 20));
    setup.adaptive = latency != Latency::Minimum;
    out->pacer.Prepare(setup, mic.buffer);
    out->scratch.resize(s.buffer);

    stats.rate = s.rate;
    stats.channels = s.channels;
    stats.period = s.period;
    stats.buffer = s.buffer;
    stats.queued = stats.underruns = stats.overruns = 0;
    stats.frames = 0;
    s.client->GetService(__uuidof(IAudioClock), out->clock.put_void());
    if (out->clock) out->clock->GetFrequency(&out->clockFrequency);
    return FAILED(s.client->Start()) ? nullptr : std::move(out);
}

}  // namespace

void Engine::Apply(const Config& config, HWND window, UINT message) {
    if (!config.monitor && !config.modulator && !config.holdMic) {
        Stop();
        return;
    }
    {
        const std::lock_guard lock(mutex_);
        config_ = config;
    }
    window_ = window;
    message_ = message;
    if (thread_.joinable()) {
        SetEvent(changed_);
        return;
    }
    stop_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    changed_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    Report(Status::Starting);
    thread_ = std::thread(&Engine::Run, this);
}

void Engine::Restart() {
    if (!thread_.joinable()) return;
    {
        const std::lock_guard lock(mutex_);
        reopen_ = true;
    }
    SetEvent(changed_);
}

void Engine::Stop() {
    if (thread_.joinable()) {
        SetEvent(stop_);
        thread_.join();
    }
    if (stop_) CloseHandle(stop_);
    if (changed_) CloseHandle(changed_);
    stop_ = changed_ = nullptr;
    status_ = Status::Stopped;
    monitorState_ = cableState_ = OutputState::Off;
    level_ = 0;
}

void Engine::Report(Status status) {
    status_ = status;
    if (window_) PostMessageW(window_, message_, 0, 0);
}

void Engine::Run() {
    winrt::init_apartment(winrt::apartment_type::multi_threaded);
    DWORD task = 0;
    const HANDLE mmcss = AvSetMmThreadCharacteristicsW(L"Pro Audio", &task);
    if (mmcss) AvSetMmThreadPriority(mmcss, AVRT_PRIORITY_CRITICAL);
    {
        const auto enumerator =
            winrt::try_create_instance<IMMDeviceEnumerator>(__uuidof(MMDeviceEnumerator), CLSCTX_ALL);

        Config active;
        std::unique_ptr<Stream> mic;
        std::unique_ptr<Output> monitor, cable;
        std::unique_ptr<dsp::Chain> chain;  // only exists while the modulator is on
        std::vector<float> dry, wet;
        bool dirty = true, reopen = true;

        // Device work happens here, between packets, and only when asked for.
        const auto reconfigure = [&] {
            Config next;
            {
                const std::lock_guard lock(mutex_);
                next = config_;
                reopen |= reopen_;
                reopen_ = false;
            }
            if (next.micId != active.micId || next.latency != active.latency) reopen = true;
            if (reopen) {
                monitor.reset();
                cable.reset();
                mic.reset();
                stats_.captured = 0;
                stats_.glitches = 0;
            }
            if (next.outputId != active.outputId) monitor.reset();
            active = next;
            reopen = false;
            if (!enumerator) return Report(Status::Failed);

            if (!mic) {
                const auto device = ResolveDevice(eCapture, active.micId);
                auto stream = std::make_unique<Stream>();
                const HRESULT hr = device.id.empty()
                                       ? HRESULT_FROM_WIN32(ERROR_NOT_FOUND)
                                       : Open(enumerator.get(), device.id, true, active.latency, *stream);
                const HRESULT started = SUCCEEDED(hr) ? stream->client->Start() : hr;
                if (FAILED(started)) {
                    monitorState_ = cableState_ = OutputState::Off;
                    return Report(started == E_ACCESSDENIED                            ? Status::MicDenied
                                  : started == HRESULT_FROM_WIN32(ERROR_NOT_FOUND) ? Status::NoMic
                                                                                    : Status::Failed);
                }
                mic = std::move(stream);
                stats_.captureRate = mic->rate;
                stats_.captureChannels = mic->channels;
                stats_.capturePeriod = mic->period;
                stats_.captureBuffer = mic->buffer;
                stats_.lowLatency = mic->lowLatency;
                stats_.raw = mic->raw;
                dry.assign(mic->buffer, 0.f);
                wet.assign(mic->buffer, 0.f);
                chain.reset();
            }

            if (!active.monitor) monitor.reset();
            if (active.monitor && !monitor) {
                monitor = OpenOutput(enumerator.get(), ResolveDevice(eRender, active.outputId).id, *mic,
                                     active.latency, stats_.monitor);
            }
            monitorState_ = !active.monitor ? OutputState::Off : monitor ? OutputState::Running : OutputState::Failed;

            if (!active.modulator) {
                cable.reset();
                chain.reset();
                cableState_ = OutputState::Off;
            } else {
                if (!chain) {
                    chain = std::make_unique<dsp::Chain>();
                    chain->Prepare(static_cast<float>(mic->rate));
                }
                bool missing = false;
                if (!cable) {
                    const auto device = FindCableInput();
                    missing = device.id.empty();
                    cable = OpenOutput(enumerator.get(), device.id, *mic, active.latency, stats_.cable);
                }
                cableState_ = cable     ? OutputState::Running
                              : missing ? OutputState::Missing
                                        : OutputState::Failed;
            }
            Report(Status::Running);
        };

        float peak = 0;
        for (;;) {
            if (dirty) {
                reconfigure();
                dirty = false;
            }
            HANDLE events[3] = {stop_, changed_, mic ? mic->event : nullptr};
            const DWORD wait = WaitForMultipleObjects(mic ? 3 : 2, events, FALSE, mic ? 2000 : INFINITE);
            if (wait == WAIT_OBJECT_0 || wait == WAIT_FAILED) break;
            if (wait == WAIT_OBJECT_0 + 1) {
                dirty = true;
                continue;
            }
            if (!mic) continue;

            // Hot path: no allocations, locks or I/O below.
            HRESULT hr = wait == WAIT_TIMEOUT ? E_FAIL : S_OK;  // a silent capture stream is dead
            UINT32 packet = 0;
            while (SUCCEEDED(hr) && SUCCEEDED(hr = mic->capture->GetNextPacketSize(&packet)) && packet > 0) {
                BYTE* data = nullptr;
                UINT32 frames = 0;
                DWORD flags = 0;
                UINT64 captureTime = 0;  // QPC time of the first frame, in 100 ns units
                if (FAILED(hr = mic->capture->GetBuffer(&data, &frames, &flags, nullptr, &captureTime))) break;
                stats_.captureDelayUs = static_cast<uint32_t>(std::max<int64_t>(0, Now() - static_cast<int64_t>(captureTime)) / 10);
                const UINT32 n = std::min<UINT32>(frames, static_cast<UINT32>(dry.size()));
                if (flags & AUDCLNT_BUFFERFLAGS_DATA_DISCONTINUITY && stats_.captured > 0) ++stats_.glitches;
                if (flags & AUDCLNT_BUFFERFLAGS_SILENT) std::fill_n(dry.data(), n, 0.f);
                else Downmix(data, *mic, n, dry.data());
                mic->capture->ReleaseBuffer(frames);
                for (UINT32 i = 0; i < n; ++i) peak = std::max(peak, std::fabs(dry[i]));
                stats_.captured += n;

                const float volume = live_.volume.load(std::memory_order_relaxed);
                const bool modified = chain && live_.monitorModified.load(std::memory_order_relaxed);
                // The untouched voice goes out first, so effects can never delay it.
                if (monitor && !modified && FAILED(monitor->Write(dry.data(), n, volume, stats_.monitor))) {
                    monitor.reset();
                    monitorState_ = OutputState::Failed;
                    Report(Status::Running);
                }
                if (chain) {
                    std::copy_n(dry.data(), n, wet.data());
                    chain->Process(wet.data(), n, params_);
                    if (monitor && modified && FAILED(monitor->Write(wet.data(), n, volume, stats_.monitor))) {
                        monitor.reset();
                        monitorState_ = OutputState::Failed;
                        Report(Status::Running);
                    }
                    if (cable && FAILED(cable->Write(wet.data(), n, 1.f, stats_.cable))) {
                        cable.reset();
                        cableState_ = OutputState::Failed;
                        Report(Status::Running);
                    }
                }
            }
            if (peak > level_.load(std::memory_order_relaxed)) level_ = peak;
            peak = 0;
            if (FAILED(hr)) {
                monitor.reset();
                cable.reset();
                mic.reset();
                monitorState_ = cableState_ = OutputState::Off;
                Report(hr == E_ACCESSDENIED ? Status::MicDenied : Status::Failed);
            }
        }
    }
    if (mmcss) AvRevertMmThreadCharacteristics(mmcss);
    winrt::uninit_apartment();
}

}  // namespace sonaris::audio
