#include "engine.h"

#include <audioclient.h>
#include <avrt.h>
#include <ksmedia.h>
#include <mmreg.h>

#include <algorithm>
#include <cmath>
#include <memory>
#include <vector>

#include "../dsp/fifo.h"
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

HRESULT Open(IMMDeviceEnumerator* enumerator, const std::wstring& id, bool isCapture, Stream& s) {
    winrt::com_ptr<IMMDevice> device;
    HRESULT hr = enumerator->GetDevice(id.c_str(), device.put());
    if (FAILED(hr)) return hr;

    hr = device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, s.client.put_void());
    if (FAILED(hr)) return hr;

    WAVEFORMATEX* raw = nullptr;
    hr = s.client->GetMixFormat(&raw);
    if (FAILED(hr)) return hr;
    const std::unique_ptr<WAVEFORMATEX, CoTaskFree> format(raw);
    if (!SampleFormat(*format, s.sample)) return AUDCLNT_E_UNSUPPORTED_FORMAT;
    s.rate = format->nSamplesPerSec;
    s.channels = format->nChannels;

    // Smallest engine period the driver offers; plain shared mode otherwise.
    bool ready = false;
    if (const auto client3 = s.client.try_as<IAudioClient3>()) {
        UINT32 def = 0, fundamental = 0, min = 0, max = 0;
        if (SUCCEEDED(client3->GetSharedModeEnginePeriod(format.get(), &def, &fundamental, &min, &max)) &&
            SUCCEEDED(client3->InitializeSharedAudioStream(AUDCLNT_STREAMFLAGS_EVENTCALLBACK, min, format.get(),
                                                           nullptr))) {
            s.period = min;
            ready = true;
        }
    }
    if (!ready) {
        s.client = nullptr;
        hr = device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, s.client.put_void());
        if (FAILED(hr)) return hr;
        hr = s.client->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_EVENTCALLBACK, 0, 0, format.get(),
                                  nullptr);
        if (FAILED(hr)) return hr;
        REFERENCE_TIME period = 0;
        s.client->GetDevicePeriod(&period, nullptr);
        s.period = static_cast<UINT32>(period * s.rate / 10'000'000);
    }

    hr = s.client->GetBufferSize(&s.buffer);
    if (FAILED(hr)) return hr;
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

void Spread(const float* mono, const Stream& s, UINT32 frames, float gain, BYTE* data) {
    for (UINT32 n = 0; n < frames; ++n) {
        const float v = std::clamp(mono[n] * gain, -1.f, 1.f);
        for (UINT32 c = 0; c < s.channels; ++c) {
            const size_t i = static_cast<size_t>(n) * s.channels + c;
            const float x = c < 2 ? v : 0.f;  // front pair only on surround devices
            switch (s.sample) {
                case Sample::Float32: reinterpret_cast<float*>(data)[i] = x; break;
                case Sample::Int16: reinterpret_cast<int16_t*>(data)[i] = static_cast<int16_t>(x * 32767.f); break;
                case Sample::Int32: reinterpret_cast<int32_t*>(data)[i] = static_cast<int32_t>(x * 2147483392.f); break;
            }
        }
    }
}

struct Output {
    Stream stream;
    dsp::DriftFifo fifo;

    // Keep about two periods queued in the device: more would only add latency.
    HRESULT Feed(std::vector<float>& scratch, float gain, std::atomic<uint64_t>& counter) {
        UINT32 padding = 0;
        HRESULT hr = stream.client->GetCurrentPadding(&padding);
        if (FAILED(hr)) return hr;
        const UINT32 goal = std::min(stream.buffer, stream.period * 2);
        if (padding >= goal) return S_OK;
        const UINT32 frames = std::min<UINT32>(goal - padding, static_cast<UINT32>(scratch.size()));
        BYTE* data = nullptr;
        hr = stream.render->GetBuffer(frames, &data);
        if (FAILED(hr)) return hr;
        fifo.Pull(scratch.data(), frames);
        Spread(scratch.data(), stream, frames, gain, data);
        counter += frames;
        return stream.render->ReleaseBuffer(frames, 0);
    }
};

}  // namespace

void Engine::Start(const Config& config, HWND window, UINT message) {
    Stop();
    window_ = window;
    message_ = message;
    stats_.captured = stats_.renderedCable = stats_.renderedMonitor = 0;
    stats_.underruns = 0;
    stop_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    Report(Status::Starting);
    thread_ = std::thread(&Engine::Run, this, config);
}

void Engine::Stop() {
    if (thread_.joinable()) {
        SetEvent(stop_);
        thread_.join();
    }
    if (stop_) CloseHandle(stop_);
    stop_ = nullptr;
    status_ = Status::Stopped;
}

void Engine::Report(Status status) {
    status_ = status;
    if (window_) PostMessageW(window_, message_, 0, 0);
}

void Engine::Run(Config config) {
    winrt::init_apartment(winrt::apartment_type::multi_threaded);
    DWORD task = 0;
    const HANDLE mmcss = AvSetMmThreadCharacteristicsW(L"Pro Audio", &task);
    {
        const auto enumerator =
            winrt::try_create_instance<IMMDeviceEnumerator>(__uuidof(MMDeviceEnumerator), CLSCTX_ALL);

        // Never capture from the cable itself and never monitor into it: both would loop.
        const auto pick = [](EDataFlow flow, const std::wstring& wanted) -> std::wstring {
            const auto devices = ListDevices(flow);
            const auto usable = [&](const std::wstring& id) {
                return std::any_of(devices.begin(), devices.end(),
                                   [&](const Device& d) { return d.id == id && !IsCableName(d.name); });
            };
            if (usable(wanted)) return wanted;
            if (const auto def = DefaultDeviceId(flow); usable(def)) return def;
            for (const auto& d : devices)
                if (!IsCableName(d.name)) return d.id;
            return {};
        };

        Stream mic;
        std::unique_ptr<Output> cable, monitor;

        const HRESULT micResult = [&] {
            const auto id = pick(eCapture, config.micId);
            return !enumerator || id.empty() ? HRESULT_FROM_WIN32(ERROR_NOT_FOUND)
                                             : Open(enumerator.get(), id, true, mic);
        }();

        if (FAILED(micResult)) {
            Report(micResult == E_ACCESSDENIED                            ? Status::MicDenied
                   : micResult == HRESULT_FROM_WIN32(ERROR_NOT_FOUND) ? Status::NoMic
                                                                      : Status::Failed);
        } else {
            stats_.captureRate = mic.rate;
            stats_.capturePeriod = mic.period;

            const auto openOutput = [&](const std::wstring& id) {
                auto out = std::make_unique<Output>();
                if (id.empty() || FAILED(Open(enumerator.get(), id, false, out->stream))) return std::unique_ptr<Output>();
                const double renderPeriod = static_cast<double>(out->stream.period) * mic.rate / out->stream.rate;
                out->fifo.Prepare(mic.rate, out->stream.rate,
                                  static_cast<size_t>(mic.period + renderPeriod * 1.5));
                return out;
            };
            cable = openOutput(FindCableInput().id);
            if (config.monitor) monitor = openOutput(pick(eRender, config.monitorId));
            if (cable) stats_.renderPeriod = cable->stream.period;
            else if (monitor) stats_.renderPeriod = monitor->stream.period;

            auto chain = std::make_unique<dsp::Chain>();
            chain->Prepare(static_cast<float>(mic.rate));
            std::vector<float> in(mic.buffer);
            UINT32 largest = 0;
            if (cable) largest = cable->stream.buffer;
            if (monitor) largest = std::max(largest, monitor->stream.buffer);
            std::vector<float> scratch(std::max<UINT32>(largest, 1));

            HANDLE events[4] = {stop_, mic.event};
            DWORD count = 2;
            Output* outputs[2] = {cable.get(), monitor.get()};
            HRESULT hr = S_OK;
            for (Output* out : outputs) {
                if (!out) continue;
                events[count++] = out->stream.event;
                if (SUCCEEDED(hr)) hr = out->stream.client->Start();
            }
            if (SUCCEEDED(hr)) hr = mic.client->Start();
            if (SUCCEEDED(hr)) Report(cable ? Status::Running : Status::NoCable);

            float peak = 0;
            while (SUCCEEDED(hr)) {
                const DWORD wait = WaitForMultipleObjects(count, events, FALSE, 2000);
                if (wait == WAIT_OBJECT_0) break;
                if (wait == WAIT_FAILED) {
                    hr = E_FAIL;
                    break;
                }

                // Hot path: no allocations, locks or I/O below.
                UINT32 packet = 0;
                while (SUCCEEDED(hr = mic.capture->GetNextPacketSize(&packet)) && packet > 0) {
                    BYTE* data = nullptr;
                    UINT32 frames = 0;
                    DWORD flags = 0;
                    if (FAILED(hr = mic.capture->GetBuffer(&data, &frames, &flags, nullptr, nullptr))) break;
                    const UINT32 n = std::min<UINT32>(frames, static_cast<UINT32>(in.size()));
                    if (flags & AUDCLNT_BUFFERFLAGS_SILENT) std::fill_n(in.data(), n, 0.f);
                    else Downmix(data, mic, n, in.data());
                    mic.capture->ReleaseBuffer(frames);

                    chain->Process(in.data(), n, params_);
                    for (UINT32 i = 0; i < n; ++i) peak = std::max(peak, std::fabs(in[i]));
                    for (Output* out : outputs)
                        if (out) out->fifo.Push(in.data(), n);
                    stats_.captured += n;
                }
                if (peak > level_.load(std::memory_order_relaxed)) level_ = peak;
                peak = 0;

                if (SUCCEEDED(hr) && cable) hr = cable->Feed(scratch, 1.f, stats_.renderedCable);
                if (SUCCEEDED(hr) && monitor) hr = monitor->Feed(scratch, monitorGain_, stats_.renderedMonitor);
                stats_.underruns = (cable ? cable->fifo.Underruns() : 0) + (monitor ? monitor->fifo.Underruns() : 0);
            }
            if (FAILED(hr)) Report(hr == E_ACCESSDENIED ? Status::MicDenied : Status::Failed);
        }
    }
    if (mmcss) AvRevertMmThreadCharacteristics(mmcss);
    winrt::uninit_apartment();
}

}  // namespace sonaris::audio
