#pragma once
#include <windows.h>

#include <string>

#include "../audio/engine.h"
#include "../dsp/effects.h"

namespace sonaris {

// Aura: opaque near-black with violet halos. Mica and Acrylic show the desktop through.
enum class Backdrop : int { Aura, Mica, Acrylic };

struct Hotkey {
    UINT modifiers = 0, key = 0;  // MOD_* and virtual key
};

std::wstring HotkeyName(Hotkey hotkey);

struct Settings {
    bool monitorOn = false, modulatorOn = false;
    std::wstring micId, outputId;  // empty: follow the Windows default
    std::wstring speakersAccepted;  // output the user confirmed despite not being headphones
    audio::Latency latency = audio::Latency::Auto;
    Hotkey monitorHotkey{MOD_CONTROL | MOD_ALT, VK_F8};
    Hotkey modulatorHotkey{MOD_CONTROL | MOD_ALT, VK_F9};

    bool blur = true;
    float blurRadius = 24;  // DIPs
    float tint = 55;        // %
    Backdrop backdrop = Backdrop::Aura;
    bool trayHintShown = false;

    // Shared with the audio thread.
    dsp::Params params;
    audio::Live live;

    void Load();
    void Save() const;
    audio::Config AudioConfig() const { return {monitorOn, modulatorOn, false, micId, outputId, latency}; }
};

}  // namespace sonaris
