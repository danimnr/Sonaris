#include "sidetone.h"

#include <windows.h>

#include <hidsdi.h>
#include <setupapi.h>

#include <algorithm>
#include <cstdint>
#include <vector>

namespace sonaris::audio {
namespace {

constexpr USHORT kLogitech = 0x046d, kUsagePage = 0xff43, kUsage = 0x0202;
constexpr USHORT kProducts[] = {0x0a5c, 0x0a89, 0x0a5b, 0x0a87, 0x0ab5, 0x0afe, 0x0b1f};
constexpr const wchar_t* kModels[] = {L"G633", L"G635", L"G733", L"G933", L"G935"};
constexpr uint8_t kLongReport = 0x11, kReceiver = 0xff, kFeature = 0x07, kGet = 0x0a, kSet = 0x1a;

struct Device {
    HANDLE handle = INVALID_HANDLE_VALUE;
    USHORT input = 0, output = 0;  // report sizes
    ~Device() {
        if (handle != INVALID_HANDLE_VALUE) CloseHandle(handle);
    }
    explicit operator bool() const { return handle != INVALID_HANDLE_VALUE; }
};

// Opens the headset's vendor collection; leaves `device` empty when none is connected.
void Open(Device& device) {
    GUID hid;
    HidD_GetHidGuid(&hid);
    const HDEVINFO set = SetupDiGetClassDevsW(&hid, nullptr, nullptr, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (set == INVALID_HANDLE_VALUE) return;
    SP_DEVICE_INTERFACE_DATA interface_data{sizeof interface_data};
    for (DWORD i = 0; !device && SetupDiEnumDeviceInterfaces(set, nullptr, &hid, i, &interface_data); ++i) {
        DWORD size = 0;
        SetupDiGetDeviceInterfaceDetailW(set, &interface_data, nullptr, 0, &size, nullptr);
        std::vector<uint8_t> buffer(size);
        auto detail = reinterpret_cast<SP_DEVICE_INTERFACE_DETAIL_DATA_W*>(buffer.data());
        if (buffer.empty()) continue;
        detail->cbSize = sizeof *detail;
        if (!SetupDiGetDeviceInterfaceDetailW(set, &interface_data, detail, size, nullptr, nullptr)) continue;

        const HANDLE handle = CreateFileW(detail->DevicePath, GENERIC_READ | GENERIC_WRITE,
                                          FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                                          FILE_FLAG_OVERLAPPED, nullptr);
        if (handle == INVALID_HANDLE_VALUE) continue;
        HIDD_ATTRIBUTES attributes{sizeof attributes};
        PHIDP_PREPARSED_DATA parsed = nullptr;
        HIDP_CAPS caps{};
        bool match = HidD_GetAttributes(handle, &attributes) && attributes.VendorID == kLogitech &&
                     std::find(std::begin(kProducts), std::end(kProducts), attributes.ProductID) != std::end(kProducts);
        if (match && HidD_GetPreparsedData(handle, &parsed)) {
            match = HidP_GetCaps(parsed, &caps) == HIDP_STATUS_SUCCESS && caps.UsagePage == kUsagePage &&
                    caps.Usage == kUsage;
            HidD_FreePreparsedData(parsed);
        } else {
            match = false;
        }
        if (match) {
            device.handle = handle;
            device.input = caps.InputReportByteLength;
            device.output = caps.OutputReportByteLength;
        } else {
            CloseHandle(handle);
        }
    }
    SetupDiDestroyDeviceInfoList(set);
}

// Overlapped transfer with a short timeout, so an absent headset never hangs the caller.
bool Transfer(HANDLE handle, void* data, DWORD size, bool write) {
    OVERLAPPED overlapped{};
    overlapped.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    DWORD moved = 0;
    bool ok = write ? WriteFile(handle, data, size, nullptr, &overlapped)
                    : ReadFile(handle, data, size, nullptr, &overlapped);
    if (ok || GetLastError() == ERROR_IO_PENDING) {
        if (WaitForSingleObject(overlapped.hEvent, 300) != WAIT_OBJECT_0) CancelIoEx(handle, &overlapped);
        ok = GetOverlappedResult(handle, &overlapped, &moved, TRUE);
    }
    CloseHandle(overlapped.hEvent);
    return ok;
}

// Sends one request and returns the headset's reply to it, or nothing.
std::vector<uint8_t> Request(uint8_t function, uint8_t argument) {
    Device device;
    Open(device);
    if (!device || device.output < 5 || device.input < 5) return {};
    std::vector<uint8_t> out(device.output), in(device.input);
    out[0] = kLongReport;
    out[1] = kReceiver;
    out[2] = kFeature;
    out[3] = function;
    out[4] = argument;
    if (!Transfer(device.handle, out.data(), device.output, true)) return {};
    // Other notifications (battery, lights) can arrive first.
    for (int attempt = 0; attempt < 8 && Transfer(device.handle, in.data(), device.input, false); ++attempt) {
        if (in[2] == kFeature && in[3] == function) return in;
        if (in[2] == 0xff) break;  // HID++ error reply
    }
    return {};
}

}  // namespace

bool Sidetone::Supports(const std::wstring& outputName, const std::wstring& micName) {
    const bool named = std::any_of(std::begin(kModels), std::end(kModels), [&](const wchar_t* model) {
        return outputName.find(model) != std::wstring::npos && micName.find(model) != std::wstring::npos;
    });
    if (!named) return false;
    Device device;
    Open(device);
    return static_cast<bool>(device);
}

bool Sidetone::Set(int level) {
    return !Request(kSet, static_cast<uint8_t>(std::clamp(level, 0, 100))).empty();
}

int Sidetone::Get() {
    const auto reply = Request(kGet, 0);
    return reply.empty() ? -1 : reply[4];
}

}  // namespace sonaris::audio
