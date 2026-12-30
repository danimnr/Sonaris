#include "devices.h"

#include <functiondiscoverykeys_devpkey.h>

namespace sonaris::audio {
namespace {

winrt::com_ptr<IMMDeviceEnumerator> Enumerator() {
    return winrt::try_create_instance<IMMDeviceEnumerator>(__uuidof(MMDeviceEnumerator), CLSCTX_ALL);
}

std::wstring IdOf(IMMDevice* device) {
    LPWSTR raw = nullptr;
    if (FAILED(device->GetId(&raw))) return {};
    std::wstring id = raw;
    CoTaskMemFree(raw);
    return id;
}

std::wstring NameOf(IMMDevice* device) {
    winrt::com_ptr<IPropertyStore> store;
    if (FAILED(device->OpenPropertyStore(STGM_READ, store.put()))) return {};
    PROPVARIANT value;
    PropVariantInit(&value);
    std::wstring name;
    if (SUCCEEDED(store->GetValue(PKEY_Device_FriendlyName, &value)) && value.vt == VT_LPWSTR) name = value.pwszVal;
    PropVariantClear(&value);
    return name;
}

bool IsHeadphones(IMMDevice* device) {
    winrt::com_ptr<IPropertyStore> store;
    if (FAILED(device->OpenPropertyStore(STGM_READ, store.put()))) return false;
    PROPVARIANT value;
    PropVariantInit(&value);
    // PKEY_AudioEndpoint_FormFactor, spelled out because no import library defines it.
    static constexpr PROPERTYKEY kFormFactor{
        {0x1da5d803, 0xd492, 0x4edd, {0x8c, 0x23, 0xe0, 0xc0, 0xff, 0xee, 0x7f, 0x0e}}, 0};
    const bool result = SUCCEEDED(store->GetValue(kFormFactor, &value)) && value.vt == VT_UI4 &&
                        (value.ulVal == Headphones || value.ulVal == Headset);
    PropVariantClear(&value);
    return result;
}

struct Notifications : winrt::implements<Notifications, IMMNotificationClient> {
    HWND window;
    UINT message;
    Notifications(HWND w, UINT m) : window(w), message(m) {}

    HRESULT Notify() {
        PostMessageW(window, message, 0, 0);
        return S_OK;
    }
    HRESULT __stdcall OnDeviceStateChanged(LPCWSTR, DWORD) noexcept override { return Notify(); }
    HRESULT __stdcall OnDeviceAdded(LPCWSTR) noexcept override { return Notify(); }
    HRESULT __stdcall OnDeviceRemoved(LPCWSTR) noexcept override { return Notify(); }
    HRESULT __stdcall OnDefaultDeviceChanged(EDataFlow, ERole role, LPCWSTR) noexcept override {
        return role == eConsole ? Notify() : S_OK;
    }
    HRESULT __stdcall OnPropertyValueChanged(LPCWSTR, const PROPERTYKEY) noexcept override { return S_OK; }
};

}  // namespace

std::vector<Device> ListDevices(EDataFlow flow) {
    std::vector<Device> result;
    const auto enumerator = Enumerator();
    winrt::com_ptr<IMMDeviceCollection> collection;
    if (!enumerator || FAILED(enumerator->EnumAudioEndpoints(flow, DEVICE_STATE_ACTIVE, collection.put())))
        return result;
    UINT count = 0;
    collection->GetCount(&count);
    for (UINT i = 0; i < count; ++i) {
        winrt::com_ptr<IMMDevice> device;
        if (SUCCEEDED(collection->Item(i, device.put())))
            result.push_back({IdOf(device.get()), NameOf(device.get()), IsHeadphones(device.get())});
    }
    return result;
}

std::wstring DefaultDeviceId(EDataFlow flow) {
    const auto enumerator = Enumerator();
    winrt::com_ptr<IMMDevice> device;
    if (!enumerator || FAILED(enumerator->GetDefaultAudioEndpoint(flow, eConsole, device.put()))) return {};
    return IdOf(device.get());
}

bool IsCableName(const std::wstring& name) { return name.find(L"VB-Audio Virtual Cable") != std::wstring::npos; }

Device FindCableInput() {
    for (auto& device : ListDevices(eRender))
        if (IsCableName(device.name) && device.name.starts_with(L"CABLE Input")) return device;
    return {};
}

Device ResolveDevice(EDataFlow flow, const std::wstring& wanted) {
    const auto devices = ListDevices(flow);
    const auto usable = [&](const std::wstring& id) -> const Device* {
        for (const auto& d : devices)
            if (d.id == id && !IsCableName(d.name)) return &d;
        return nullptr;
    };
    if (const auto found = usable(wanted)) return *found;
    if (const auto found = usable(DefaultDeviceId(flow))) return *found;
    for (const auto& d : devices)
        if (!IsCableName(d.name)) return d;
    return {};
}

void DeviceWatcher::Start(HWND window, UINT message) {
    enumerator_ = Enumerator();
    if (!enumerator_) return;
    client_ = winrt::make<Notifications>(window, message);
    enumerator_->RegisterEndpointNotificationCallback(client_.get());
}

void DeviceWatcher::Stop() {
    if (enumerator_ && client_) enumerator_->UnregisterEndpointNotificationCallback(client_.get());
    client_ = nullptr;
    enumerator_ = nullptr;
}

}  // namespace sonaris::audio
