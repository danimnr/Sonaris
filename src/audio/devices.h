#pragma once
#include <mmdeviceapi.h>
#include <windows.h>
#include <winrt/base.h>

#include <string>
#include <vector>

namespace sonaris::audio {

struct Device {
    std::wstring id, name;
    bool headphones = false;  // headphones or headset: monitoring into it cannot feed back
};

std::vector<Device> ListDevices(EDataFlow flow);
std::wstring DefaultDeviceId(EDataFlow flow);
bool IsCableName(const std::wstring& name);
// Playback end of VB-CABLE; empty id when it is not installed.
Device FindCableInput();
// The wanted device if usable, else the Windows default, else any. Never the cable.
Device ResolveDevice(EDataFlow flow, const std::wstring& wanted);

// Posts `message` to `window` whenever the set of audio devices changes.
class DeviceWatcher {
public:
    void Start(HWND window, UINT message);
    void Stop();

private:
    winrt::com_ptr<IMMDeviceEnumerator> enumerator_;
    winrt::com_ptr<IMMNotificationClient> client_;
};

}  // namespace sonaris::audio
