#pragma once
#include <windows.h>

#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "../app/settings.h"
#include "../audio/devices.h"
#include "../audio/engine.h"

namespace sonaris::ui {

// What the window needs from the application.
struct Host {
    Settings& settings;
    audio::Engine& engine;
    bool& listen;
    std::function<void()> restartAudio;
    std::function<void()> changed;  // settings modified: persist and refresh the tray
    std::function<void()> closed;   // user closed the window
    std::wstring hotkeyWarning;
};

// The visible window. Created on demand and destroyed when sent to the tray,
// which releases the compositor and every GPU surface.
class Window {
public:
    explicit Window(Host& host);
    ~Window();
    void Show();
    // Re-reads application state (audio status, effect, enabled) into the visuals.
    void Refresh();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace sonaris::ui
