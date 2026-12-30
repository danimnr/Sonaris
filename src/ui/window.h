#pragma once
#include <windows.h>

#include <functional>
#include <memory>
#include <string>

#include "../app/settings.h"
#include "../audio/devices.h"
#include "../audio/engine.h"

namespace sonaris::ui {

// What the window needs from the application.
struct Host {
    Settings& settings;
    audio::Engine& engine;
    std::function<void(bool)> setMonitor, setModulator;
    std::function<void()> applyAudio;  // devices or latency changed
    std::function<void()> changed;     // persist and refresh
    std::function<void()> exit;        // close completely
    std::function<void()> minimized;   // send to the tray
    std::function<void()> confirmSpeakers;
    std::function<void()> installCable;
    std::function<void()> volumeChanged;
    std::function<void(bool)> captureHotkey;  // suspends global hotkeys while one is being typed
    std::wstring hotkeyWarning;
    bool hardwareSidetone = false;  // the headset itself is returning the voice
    bool wrongMic = false;          // it could, if its own microphone were selected
};

// The visible window. Destroyed when sent to the tray, which releases the compositor,
// every GPU surface and all visual timers.
class Window {
public:
    explicit Window(Host& host);
    ~Window();
    void Show();
    // Re-reads application state into the visuals.
    void Refresh();
    // Asks before monitoring into something that is not headphones.
    void AskSpeakers(std::wstring const& device);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace sonaris::ui
