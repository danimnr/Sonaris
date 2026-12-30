#include <unknwn.h>
#include <windows.h>

#include <DispatcherQueue.h>
#include <avrt.h>
#include <psapi.h>
#include <shellapi.h>
#include <winrt/Windows.System.h>

#include <cstdio>
#include <memory>
#include <string>

#include "../audio/devices.h"
#include "../audio/engine.h"
#include "../ui/window.h"
#include "resource.h"
#include "settings.h"

using namespace sonaris;

namespace {

constexpr wchar_t kControllerClass[] = L"SonarisController";
constexpr UINT kAudioStatus = WM_APP + 1, kDevicesChanged = WM_APP + 2, kTray = WM_APP + 3, kShow = WM_APP + 4;
constexpr UINT kRestartTimer = 1;
constexpr int kHotkeyToggle = 100;
constexpr UINT kMenuOpen = 1, kMenuToggle = 2, kMenuQuit = 3;

// Lives in a hidden window: tray icon, hotkeys and audio survive without a UI.
class App {
public:
    Settings settings;
    audio::Engine engine{settings.params};
    audio::DeviceWatcher watcher;
    bool listen = false;
    ui::Host host{settings, engine, listen, [this] { ScheduleRestart(50); }, [this] { Changed(); },
                  [this] { HideWindow(); }, {}};
    std::unique_ptr<ui::Window> window;
    HWND hwnd = nullptr;
    UINT taskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");

    void Start(bool hidden) {
        settings.Load();
        AddTrayIcon();
        RegisterHotkeys();
        watcher.Start(hwnd, kDevicesChanged);
        StartAudio();
        if (!hidden) ShowWindowUi();
    }

    void Shutdown() {
        window.reset();
        watcher.Stop();
        engine.Stop();
        settings.Save();
        NOTIFYICONDATAW icon{sizeof icon, hwnd, 1};
        Shell_NotifyIconW(NIM_DELETE, &icon);
    }

    void StartAudio() {
        engine.Start({settings.micId, settings.monitorId, listen}, hwnd, kAudioStatus);
    }

    // Debounced: a single device change raises several notifications.
    void ScheduleRestart(UINT ms) { SetTimer(hwnd, kRestartTimer, ms, nullptr); }

    void Changed() {
        settings.Save();
        if (window) window->Refresh();
    }

    void ShowWindowUi() {
        if (!window) window = std::make_unique<ui::Window>(host);
        window->Show();
    }

    void HideWindow() {
        // Destroyed from a posted message: we are inside the window's own procedure.
        PostMessageW(hwnd, WM_APP + 5, 0, 0);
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
        wcscpy_s(icon.szInfoTitle, L"Sonaris sigue funcionando");
        wcscpy_s(icon.szInfo, L"Está en la bandeja. Clic derecho en el icono para salir.");
        Shell_NotifyIconW(NIM_MODIFY, &icon);
        settings.Save();
    }

    // Ctrl+Alt+digit would collide with AltGr on many layouts, so function keys are used.
    void RegisterHotkeys() {
        constexpr UINT modifiers = MOD_CONTROL | MOD_ALT | MOD_NOREPEAT;
        std::wstring failed;
        for (int i = 0; i < dsp::kEffectCount; ++i)
            if (!RegisterHotKey(hwnd, i, modifiers, VK_F1 + i)) failed += L" F" + std::to_wstring(i + 1);
        if (!RegisterHotKey(hwnd, kHotkeyToggle, modifiers, VK_F9)) failed += L" F9";
        if (!failed.empty()) host.hotkeyWarning = L"Atajos Ctrl+Alt ocupados por otra app:" + failed;
    }

    void TrayMenu() {
        const HMENU menu = CreatePopupMenu();
        AppendMenuW(menu, MF_STRING, kMenuOpen, L"Abrir Sonaris");
        AppendMenuW(menu, MF_STRING | (settings.params.enabled ? MF_CHECKED : 0), kMenuToggle, L"Modulación");
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(menu, MF_STRING, kMenuQuit, L"Salir");
        SetMenuDefaultItem(menu, kMenuOpen, FALSE);
        POINT at{};
        GetCursorPos(&at);
        SetForegroundWindow(hwnd);
        const UINT chosen = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, at.x, at.y, 0, hwnd, nullptr);
        DestroyMenu(menu);
        if (chosen == kMenuOpen) ShowWindowUi();
        if (chosen == kMenuToggle) Toggle();
        if (chosen == kMenuQuit) DestroyWindow(hwnd);
    }

    void Toggle() {
        settings.params.enabled = !settings.params.enabled;
        Changed();
    }

    LRESULT Message(UINT message, WPARAM wParam, LPARAM lParam) {
        if (message == taskbarCreated) {
            AddTrayIcon();
            return 0;
        }
        switch (message) {
            case kAudioStatus:
                // A permission change raises no device notification, so poll for both.
                if (engine.status() == audio::Status::Failed) ScheduleRestart(2000);
                if (engine.status() == audio::Status::MicDenied) ScheduleRestart(5000);
                if (window) window->Refresh();
                return 0;
            case kDevicesChanged: ScheduleRestart(500); return 0;
            case WM_TIMER:
                if (wParam == kRestartTimer) {
                    KillTimer(hwnd, kRestartTimer);
                    StartAudio();
                }
                return 0;
            case WM_HOTKEY:
                if (wParam == kHotkeyToggle) {
                    Toggle();
                } else {
                    settings.params.effect = static_cast<int>(wParam);
                    settings.params.enabled = true;
                    Changed();
                }
                return 0;
            case kTray:
                if (LOWORD(lParam) == WM_LBUTTONUP) ShowWindowUi();
                if (LOWORD(lParam) == WM_RBUTTONUP) TrayMenu();
                return 0;
            case kShow: ShowWindowUi(); return 0;
            case WM_APP + 5:
                window.reset();
                TrayHint();
                return 0;
            case WM_POWERBROADCAST:
                if (wParam == PBT_APMRESUMEAUTOMATIC) ScheduleRestart(1500);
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

// Runs the audio path for a while (monitor muted) and writes what happened.
int Diagnose(const std::wstring& path, int seconds) {
    dsp::Params params;
    params.effect = static_cast<int>(dsp::Effect::Deep);
    audio::Engine engine(params);
    engine.SetMonitorGain(0);
    engine.Start({{}, {}, true}, nullptr, 0);
    Sleep(seconds * 1000);
    const auto status = engine.status();
    const auto& s = engine.stats();
    FILE* file = nullptr;
    if (_wfopen_s(&file, path.c_str(), L"w") != 0 || !file) return 2;
    static constexpr const char* names[] = {"Stopped", "Starting", "Running", "NoCable", "NoMic", "MicDenied", "Failed"};
    std::fprintf(file,
                 "status=%s\nseconds=%d\ncaptureRate=%u\ncapturePeriod=%u\nrenderPeriod=%u\ncaptured=%llu\n"
                 "renderedCable=%llu\nrenderedMonitor=%llu\nunderruns=%u\n",
                 names[static_cast<int>(status)], seconds, s.captureRate.load(), s.capturePeriod.load(),
                 s.renderPeriod.load(), static_cast<unsigned long long>(s.captured.load()),
                 static_cast<unsigned long long>(s.renderedCable.load()),
                 static_cast<unsigned long long>(s.renderedMonitor.load()), s.underruns.load());
    std::fclose(file);
    engine.Stop();
    return status == audio::Status::Running || status == audio::Status::NoCable ? 0 : 1;
}

}  // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int) {
    winrt::init_apartment(winrt::apartment_type::single_threaded);

    int argc = 0;
    wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    const std::wstring command = argc > 1 ? argv[1] : L"";
    // Used by the installer to decide whether VB-CABLE has to be installed.
    if (command == L"--check-cable") return audio::FindCableInput().id.empty() ? 1 : 0;
    if (command == L"--diagnose" && argc > 2) return Diagnose(argv[2], argc > 3 ? _wtoi(argv[3]) : 5);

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
    app->Start(command == L"--tray");

    MSG message;
    while (GetMessageW(&message, nullptr, 0, 0) > 0) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
    controller->Release();
    CloseHandle(mutex);
    return 0;
}
