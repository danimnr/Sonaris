#pragma once
#include <mmdeviceapi.h>
#include <windows.h>
#include <winrt/base.h>

#include <string>
#include <vector>

namespace sonaris::audio {

struct Device {
    std::wstring id, name;
};

std::vector<Device> ListDevices(EDataFlow flow);
std::wstring DefaultDeviceId(EDataFlow flow);
bool IsCableName(const std::wstring& name);
// Playback end of VB-CABLE; empty id when it is not installed.
Device FindCableInput();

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
