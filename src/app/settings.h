#pragma once
#include <string>

#include "../dsp/effects.h"

namespace sonaris {

// Aura: opaque near-black with violet halos. Mica and Acrylic show the desktop through.
enum class Backdrop : int { Aura, Mica, Acrylic };

struct Settings {
    std::wstring micId, monitorId;
    bool blur = true;
    float blurRadius = 24;  // DIPs
    float tint = 55;        // %
    Backdrop backdrop = Backdrop::Aura;
    bool trayHintShown = false;

    // Effect, gate and per-effect parameters live in `params`, shared with the audio thread.
    dsp::Params params;

    void Load();
    void Save() const;
};

}  // namespace sonaris
