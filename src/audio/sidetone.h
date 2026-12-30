#pragma once
#include <string>

namespace sonaris::audio {

// Hardware sidetone: the headset mixes its own microphone into its earcups, so nothing
// travels to the PC and back. Supported: Logitech G633, G635, G733, G933 and G935.
// Protocol as documented by the HeadsetControl project.
class Sidetone {
public:
    // True when `outputName` and `micName` are both a connected supported headset: its hardware
    // can only return its own microphone.
    static bool Supports(const std::wstring& outputName, const std::wstring& micName);
    // Level 0..100. Returns false if the headset did not accept it.
    static bool Set(int level);
    // Current level, or -1 if it cannot be read (headset off).
    static int Get();
};

}  // namespace sonaris::audio
