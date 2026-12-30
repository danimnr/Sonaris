#include <unknwn.h>
#include <windows.h>

#include <DispatcherQueue.h>
#include <psapi.h>
#include <shellapi.h>
#include <tlhelp32.h>
#include <winrt/Windows.System.h>

#include <cstdio>
#include <memory>
#include <string>

#include "../audio/devices.h"
#include "../audio/engine.h"
#include "../audio/sidetone.h"
#include "../ui/window.h"
#include "resource.h"
#include "settings.h"

using namespace sonaris;

namespace {

constexpr wchar_t kControllerClass[] = L"SonarisController";
constexpr UINT kAudioStatus = WM_APP + 1, kDevicesChanged = WM_APP + 2, kTray = WM_APP + 3, kShow = WM_APP + 4,
               kMinimize = WM_APP + 5;
constexpr UINT kRetryTimer = 1, kDeviceTimer = 2;
constexpr int kHotkeyMonitor = 100, kHotkeyModulator = 101;  // voices use 0..kEffectCount-1
constexpr UINT kMenuOpen = 1, kMenuMonitor = 2, kMenuModulator = 3, kMenuQuit = 4;

// Lives in a hidden window so tray, hotkeys and audio survive without the UI.
class App {
public:
    Settings settings;
    audio::Engine engine{settings.params, settings.live};
    audio::DeviceWatcher watcher;
    ui::Host host{settings,
                  engine,
                  [this](bool on) { SetMonitor(on); },
                  [this](bool on) { SetModulator(on); },
                  [this] { ApplyAudio(); },
                  [this] { Changed(); },
                  [this] { PostMessageW(hwnd, WM_CLOSE, 0, 0); },
                  [this] { PostMessageW(hwnd, kMinimize, 0, 0); },
                  [this] { ConfirmSpeakers(); },
                  [this] { InstallCable(); },
                  [this] { VolumeChanged(); },
                  [this](bool capturing) { capturing ? UnregisterHotkeys() : RegisterHotkeys(); },
                  {}};
    std::unique_ptr<ui::Window> window;
    HWND hwnd = nullptr;
    UINT taskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");
    std::wstring micInUse, outputInUse;

    void Start() {
        settings.Load();
        // Resuming the monitor into speakers that were never accepted would risk feedback.
        if (settings.monitorOn && !SafeOutput()) settings.monitorOn = false;
        AddTrayIcon();
        RegisterHotkeys();
        watcher.Start(hwnd, kDevicesChanged);
        ApplyAudio();
        ShowWindowUi();
    }

    void Shutdown() {
        window.reset();
        watcher.Stop();
        engine.Stop();
        if (host.hardwareSidetone) audio::Sidetone::Set(0);
        UnregisterHotkeys();
        settings.Save();
        NOTIFYICONDATAW icon{sizeof icon, hwnd, 1};
        Shell_NotifyIconW(NIM_DELETE, &icon);
    }

    // ---- audio ------------------------------------------------------------

    // Hearing yourself unprocessed on a supported headset is done by the headset itself:
    // no added delay and no audio stream of ours.
    bool UseHeadsetSidetone() const {
        if (!settings.monitorOn || (settings.modulatorOn && settings.live.monitorModified)) return false;
        const auto output = audio::ResolveDevice(eRender, settings.outputId);
        const auto mic = audio::ResolveDevice(eCapture, settings.micId);
        return audio::Sidetone::Supports(output.name, mic.name);
    }

    int SidetoneLevel() const { return static_cast<int>(settings.live.volume.load() * 100 + 0.5f); }

    void ApplyAudio() {
        const bool wasHardware = host.hardwareSidetone;
        host.hardwareSidetone = UseHeadsetSidetone() && audio::Sidetone::Set(SidetoneLevel());
        if (wasHardware && !host.hardwareSidetone) audio::Sidetone::Set(0);
        // Say why there is delay: a supported headset is connected but another mic is selected.
        const auto headset = audio::ResolveDevice(eRender, settings.outputId).name;
        host.wrongMic = settings.monitorOn && !host.hardwareSidetone && !settings.live.monitorModified &&
                        audio::Sidetone::Supports(headset, headset) &&
                        !audio::Sidetone::Supports(headset, audio::ResolveDevice(eCapture, settings.micId).name);

        auto config = settings.AudioConfig();
        config.monitor = config.monitor && !host.hardwareSidetone;
        config.holdMic = host.hardwareSidetone;
        micInUse = config.monitor || config.modulator || config.holdMic
                       ? audio::ResolveDevice(eCapture, settings.micId).id
                       : L"";
        outputInUse = settings.monitorOn ? audio::ResolveDevice(eRender, settings.outputId).id : L"";
        engine.Apply(config, hwnd, kAudioStatus);
    }

    void VolumeChanged() {
        if (host.hardwareSidetone) audio::Sidetone::Set(SidetoneLevel());
    }

    bool SafeOutput() const {
        const auto output = audio::ResolveDevice(eRender, settings.outputId);
        if (output.headphones || output.id == settings.speakersAccepted) return true;
        // Some headsets report themselves as speakers; a recognised one is safe.
        return audio::Sidetone::Supports(output.name, output.name);
    }

    void SetMonitor(bool on) {
        if (on && !SafeOutput()) {
            ShowWindowUi();
            window->AskSpeakers(audio::ResolveDevice(eRender, settings.outputId).name);
            return;
        }
        settings.monitorOn = on;
        ApplyAudio();
        Changed();
    }

    void ConfirmSpeakers() {
        settings.speakersAccepted = audio::ResolveDevice(eRender, settings.outputId).id;
        SetMonitor(true);
    }

    void SetModulator(bool on) {
        settings.modulatorOn = on;
        ApplyAudio();
        RegisterHotkeys();  // the voice hotkeys only exist while the modulator is on
        Changed();
    }

    void InstallCable() {
        wchar_t path[MAX_PATH] = {};
        GetModuleFileNameW(nullptr, path, MAX_PATH);
        std::wstring folder = path;
        folder = folder.substr(0, folder.find_last_of(L'\\')) + L"\\vbcable";
        const std::wstring setup = folder + L"\\VBCABLE_Setup_x64.exe";
        if (GetFileAttributesW(setup.c_str()) != INVALID_FILE_ATTRIBUTES)
            ShellExecuteW(hwnd, L"runas", setup.c_str(), nullptr, folder.c_str(), SW_SHOWNORMAL);
        else
            ShellExecuteW(hwnd, L"open", L"https://vb-cable.com", nullptr, nullptr, SW_SHOWNORMAL);
    }

    // Only restart audio when the devices it uses actually changed.
    void DevicesChanged() {
        const auto output = settings.monitorOn ? audio::ResolveDevice(eRender, settings.outputId).id : L"";
        // Headphones unplugged: do not fall back to speakers on our own.
        if (settings.monitorOn && output != outputInUse && !SafeOutput()) {
            settings.monitorOn = false;
            ApplyAudio();
            settings.Save();
        } else {
            const auto mic = audio::ResolveDevice(eCapture, settings.micId).id;
            const bool moved = (engine.running() && mic != micInUse) || output != outputInUse;
            // A headset forgets its sidetone level when power cycled, so always resend it.
            ApplyAudio();
            if (engine.running() && (moved || engine.status() != audio::Status::Running ||
                                     engine.monitorState() == audio::OutputState::Failed ||
                                     (settings.modulatorOn && engine.cableState() != audio::OutputState::Running)))
                engine.Restart();
        }
        if (window) window->Refresh();
    }

    // ---- UI -----------------------------------------------------------------

    void Changed() {
        settings.Save();
        if (window) window->Refresh();
    }

    void ShowWindowUi() {
        if (!window) window = std::make_unique<ui::Window>(host);
        window->Show();
    }

    void Minimize() {
        window.reset();
        TrayHint();
    }

    void AddTrayIcon() {
        NOTIFYICONDATAW icon{sizeof icon, hwnd, 1};
        icon.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP | NIF_SHOWTIP;
        icon.uCallbackMessage = kTray;
        icon.hIcon = static_cast<HICON>(LoadImageW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(IDI_SONARIS), IMAGE_ICON,
                                                   GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON),
                                                   LR_SHARED));
        wcscpy_s(icon.szTip, L"Sonaris");
        Shell_NotifyIconW(NIM_ADD, &icon);
    }

    void TrayHint() {
        if (settings.trayHintShown) return;
        settings.trayHintShown = true;
        NOTIFYICONDATAW icon{sizeof icon, hwnd, 1};
        icon.uFlags = NIF_INFO;
        wcscpy_s(icon.szInfoTitle, L"Sonaris está en la bandeja");
        wcscpy_s(icon.szInfo, L"Clic derecho en el icono para activar, desactivar o salir.");
        Shell_NotifyIconW(NIM_MODIFY, &icon);
        settings.Save();
    }

    void UnregisterHotkeys() {
        for (int i = 0; i < dsp::kEffectCount; ++i) UnregisterHotKey(hwnd, i);
        UnregisterHotKey(hwnd, kHotkeyMonitor);
        UnregisterHotKey(hwnd, kHotkeyModulator);
    }

    void RegisterHotkeys() {
        UnregisterHotkeys();
        std::wstring failed;
        const auto add = [&](int id, Hotkey hotkey) {
            if (hotkey.key && !RegisterHotKey(hwnd, id, hotkey.modifiers | MOD_NOREPEAT, hotkey.key))
                failed += L" " + HotkeyName(hotkey);
        };
        add(kHotkeyMonitor, settings.monitorHotkey);
        add(kHotkeyModulator, settings.modulatorHotkey);
        if (settings.modulatorOn)
            for (int i = 0; i < dsp::kEffectCount; ++i) add(i, {MOD_CONTROL | MOD_ALT, static_cast<UINT>(VK_F1 + i)});
        host.hotkeyWarning = failed.empty() ? L"" : L"Atajos ocupados por otra app:" + failed;
    }

    void TrayMenu() {
        const HMENU menu = CreatePopupMenu();
        AppendMenuW(menu, MF_STRING, kMenuOpen, L"Abrir Sonaris");
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(menu, MF_STRING | (settings.monitorOn ? MF_CHECKED : 0), kMenuMonitor, L"Monitorización");
        AppendMenuW(menu, MF_STRING | (settings.modulatorOn ? MF_CHECKED : 0), kMenuModulator, L"Modulador de voz");
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(menu, MF_STRING, kMenuQuit, L"Cerrar Sonaris");
        SetMenuDefaultItem(menu, kMenuOpen, FALSE);
        POINT at{};
        GetCursorPos(&at);
        SetForegroundWindow(hwnd);
        const UINT chosen = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, at.x, at.y, 0, hwnd, nullptr);
        DestroyMenu(menu);
        if (chosen == kMenuOpen) ShowWindowUi();
        if (chosen == kMenuMonitor) SetMonitor(!settings.monitorOn);
        if (chosen == kMenuModulator) SetModulator(!settings.modulatorOn);
        if (chosen == kMenuQuit) DestroyWindow(hwnd);
    }

    LRESULT Message(UINT message, WPARAM wParam, LPARAM lParam) {
        if (message == taskbarCreated) {
            AddTrayIcon();
            return 0;
        }
        switch (message) {
            case kAudioStatus:
                // Permission changes and busy devices raise no notification, so retry.
                if (engine.status() == audio::Status::Failed || engine.monitorState() == audio::OutputState::Failed)
                    SetTimer(hwnd, kRetryTimer, 2000, nullptr);
                else if (engine.status() == audio::Status::MicDenied)
                    SetTimer(hwnd, kRetryTimer, 5000, nullptr);
                if (window) window->Refresh();
                return 0;
            case kDevicesChanged: SetTimer(hwnd, kDeviceTimer, 500, nullptr); return 0;
            case WM_TIMER:
                KillTimer(hwnd, wParam);
                if (wParam == kRetryTimer) engine.Restart();
                if (wParam == kDeviceTimer) DevicesChanged();
                return 0;
            case WM_HOTKEY:
                if (wParam == kHotkeyMonitor) SetMonitor(!settings.monitorOn);
                else if (wParam == kHotkeyModulator) SetModulator(!settings.modulatorOn);
                else {
                    settings.params.effect = static_cast<int>(wParam);
                    Changed();
                }
                return 0;
            case kTray:
                if (LOWORD(lParam) == WM_LBUTTONUP) ShowWindowUi();
                if (LOWORD(lParam) == WM_RBUTTONUP) TrayMenu();
                return 0;
            case kShow: ShowWindowUi(); return 0;
            case kMinimize: Minimize(); return 0;
            case WM_POWERBROADCAST:
                if (wParam == PBT_APMRESUMEAUTOMATIC) SetTimer(hwnd, kRetryTimer, 1500, nullptr);
                return TRUE;
            case WM_QUERYENDSESSION: settings.Save(); return TRUE;
            case WM_CLOSE: DestroyWindow(hwnd); return 0;
            case WM_DESTROY:
                Shutdown();
                PostQuitMessage(0);
                return 0;
        }
        return DefWindowProcW(hwnd, message, wParam, lParam);
    }

    static LRESULT CALLBACK Proc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
        if (message == WM_NCCREATE) {
            auto app = static_cast<App*>(reinterpret_cast<CREATESTRUCTW*>(lParam)->lpCreateParams);
            app->hwnd = hwnd;
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(app));
        }
        auto app = reinterpret_cast<App*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        return app ? app->Message(message, wParam, lParam) : DefWindowProcW(hwnd, message, wParam, lParam);
    }
};

// ---- diagnostics --------------------------------------------------------------

int ThreadCount() {
    const HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    THREADENTRY32 entry{sizeof entry};
    int count = 0;
    for (BOOL more = Thread32First(snapshot, &entry); more; more = Thread32Next(snapshot, &entry))
        if (entry.th32OwnerProcessID == GetCurrentProcessId()) ++count;
    CloseHandle(snapshot);
    return count;
}

double CpuSeconds() {
    FILETIME created, exited, kernel, user;
    GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user);
    const auto value = [](FILETIME t) {
        return (static_cast<uint64_t>(t.dwHighDateTime) << 32 | t.dwLowDateTime) / 1e7;
    };
    return value(kernel) + value(user);
}

// Runs the engine without UI, with the monitor muted, and writes what happened.
int Diagnose(const std::wstring& path, int seconds, const std::wstring& mode, int latency) {
    dsp::Params params;
    params.effect = static_cast<int>(dsp::Effect::Deep);
    audio::Live live;
    live.volume = 0;
    audio::Engine engine(params, live);
    audio::Config config;
    config.monitor = mode == L"monitor" || mode == L"both";
    config.modulator = mode == L"modulator" || mode == L"both";
    config.latency = static_cast<audio::Latency>(latency);
    engine.Apply(config, nullptr, 0);

    Sleep(2000);  // exclude start-up from the CPU figure
    const double before = CpuSeconds();
    Sleep(seconds * 1000);
    const double cpu = (CpuSeconds() - before) / seconds * 100;
    PROCESS_MEMORY_COUNTERS_EX memory{sizeof memory};
    GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&memory), sizeof memory);

    FILE* file = nullptr;
    if (_wfopen_s(&file, path.c_str(), L"w") != 0 || !file) return 2;
    static constexpr const char* status[] = {"Stopped", "Starting", "Running", "NoMic", "MicDenied", "Failed"};
    static constexpr const char* output[] = {"Off", "Running", "Missing", "Failed"};
    const auto& s = engine.stats();
    std::fprintf(file,
                 "mode=%ls latency=%d seconds=%d\nstatus=%s monitor=%s cable=%s\ncpu_one_core_percent=%.2f\n"
                 "private_bytes_MB=%.1f\nworking_set_MB=%.1f\nthreads=%d\ncapture rate=%u period=%u buffer=%u "
                 "lowLatency=%d raw=%d glitches=%u frames=%llu\n",
                 mode.c_str(), latency, seconds, status[static_cast<int>(engine.status())],
                 output[static_cast<int>(engine.monitorState())], output[static_cast<int>(engine.cableState())], cpu,
                 memory.PrivateUsage / 1048576.0, memory.WorkingSetSize / 1048576.0, ThreadCount(),
                 s.captureRate.load(), s.capturePeriod.load(), s.captureBuffer.load(), s.lowLatency ? 1 : 0,
                 s.raw ? 1 : 0, s.glitches.load(), static_cast<unsigned long long>(s.captured.load()));
    for (const auto* o : {&s.monitor, &s.cable})
        std::fprintf(file, "%s rate=%u period=%u buffer=%u queued=%u underruns=%u overruns=%u frames=%llu\n",
                     o == &s.monitor ? "monitor" : "cable", o->rate.load(), o->period.load(), o->buffer.load(),
                     o->queued.load(), o->underruns.load(), o->overruns.load(),
                     static_cast<unsigned long long>(o->frames.load()));
    std::fprintf(file, "captureDelayMs=%.1f monitorDeviceDelayMs=%.1f\n", s.captureDelayUs / 1000.0,
                 s.monitor.deviceDelayUs / 1000.0);
    std::fclose(file);
    engine.Stop();
    return 0;
}

}  // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int) {
    winrt::init_apartment(winrt::apartment_type::single_threaded);

    int argc = 0;
    wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    const std::wstring command = argc > 1 ? argv[1] : L"";
    if (command == L"--diagnose" && argc > 2)
        return Diagnose(argv[2], argc > 3 ? _wtoi(argv[3]) : 8, argc > 4 ? argv[4] : L"monitor",
                        argc > 5 ? _wtoi(argv[5]) : 0);
    // Diagnostic: report the headset's sidetone level and optionally change it.
    if (command == L"--sidetone" && argc > 2) {
        FILE* file = nullptr;
        if (_wfopen_s(&file, argv[2], L"w") != 0 || !file) return 2;
        std::fprintf(file, "before=%d\n", audio::Sidetone::Get());
        if (argc > 3) std::fprintf(file, "accepted=%d\n", audio::Sidetone::Set(_wtoi(argv[3])) ? 1 : 0);
        std::fprintf(file, "after=%d\n", audio::Sidetone::Get());
        std::fclose(file);
        return 0;
    }
    if (command == L"--quit") {
        if (const HWND running = FindWindowW(kControllerClass, nullptr)) PostMessageW(running, WM_CLOSE, 0, 0);
        return 0;
    }

    const HANDLE mutex = CreateMutexW(nullptr, TRUE, L"Local\\SonarisSingleInstance");
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        if (const HWND running = FindWindowW(kControllerClass, nullptr)) {
            DWORD process = 0;
            GetWindowThreadProcessId(running, &process);
            AllowSetForegroundWindow(process);
            PostMessageW(running, kShow, 0, 0);
        }
        return 0;
    }

    // Composition needs a dispatcher queue on the UI thread.
    ABI::Windows::System::IDispatcherQueueController* controller = nullptr;
    const DispatcherQueueOptions options{sizeof options, DQTYPE_THREAD_CURRENT, DQTAT_COM_NONE};
    winrt::check_hresult(CreateDispatcherQueueController(options, &controller));

    auto app = std::make_unique<App>();
    WNDCLASSW wc{};
    wc.lpfnWndProc = App::Proc;
    wc.hInstance = instance;
    wc.lpszClassName = kControllerClass;
    RegisterClassW(&wc);
    // A real (hidden) top-level window, so it receives TaskbarCreated and power broadcasts.
    CreateWindowExW(0, kControllerClass, L"Sonaris", WS_OVERLAPPED, 0, 0, 0, 0, nullptr, nullptr, instance, app.get());
    app->Start();

    MSG message;
    while (GetMessageW(&message, nullptr, 0, 0) > 0) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
    controller->Release();
    CloseHandle(mutex);
    return 0;
}
