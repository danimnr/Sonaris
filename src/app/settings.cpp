#include "settings.h"

#include <shlobj.h>

#include <algorithm>

namespace sonaris {
namespace {

std::wstring Path() {
    PWSTR base = nullptr;
    std::wstring path;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_RoamingAppData, 0, nullptr, &base))) {
        path = std::wstring(base) + L"\\Sonaris";
        CreateDirectoryW(path.c_str(), nullptr);
        path += L"\\sonaris.ini";
    }
    CoTaskMemFree(base);
    return path;
}

struct Ini {
    std::wstring path = Path();

    std::wstring Text(const wchar_t* key) const {
        wchar_t buffer[512] = {};
        GetPrivateProfileStringW(L"sonaris", key, L"", buffer, 512, path.c_str());
        return buffer;
    }
    float Number(const std::wstring& key, float fallback, float min, float max) const {
        const auto text = Text(key.c_str());
        return text.empty() ? fallback : std::clamp(static_cast<float>(_wtof(text.c_str())), min, max);
    }
    bool Flag(const wchar_t* key, bool fallback) const { return Number(key, fallback ? 1.f : 0.f, 0, 1) > 0.5f; }
    int Integer(const std::wstring& key, int fallback, int min, int max) const {
        return static_cast<int>(Number(key, static_cast<float>(fallback), static_cast<float>(min),
                                       static_cast<float>(max)));
    }
    void Set(const std::wstring& key, const std::wstring& value) const {
        WritePrivateProfileStringW(L"sonaris", key.c_str(), value.c_str(), path.c_str());
    }
    void Set(const std::wstring& key, float value) const { Set(key, std::to_wstring(value)); }
    void Set(const std::wstring& key, int value) const { Set(key, std::to_wstring(value)); }
    void Set(const std::wstring& key, bool value) const { Set(key, std::wstring(value ? L"1" : L"0")); }
};

std::wstring ParamKey(int effect, int param) {
    return L"param" + std::to_wstring(effect) + L"_" + std::to_wstring(param);
}

}  // namespace

std::wstring HotkeyName(Hotkey hotkey) {
    if (!hotkey.key) return L"Sin atajo";
    std::wstring name;
    if (hotkey.modifiers & MOD_CONTROL) name += L"Ctrl+";
    if (hotkey.modifiers & MOD_ALT) name += L"Alt+";
    if (hotkey.modifiers & MOD_SHIFT) name += L"Mayús+";
    if (hotkey.modifiers & MOD_WIN) name += L"Win+";
    wchar_t key[64] = {};
    UINT scan = MapVirtualKeyW(hotkey.key, MAPVK_VK_TO_VSC_EX);
    LONG code = (scan & 0xFF) << 16;
    if (scan & 0xFF00) code |= 1 << 24;  // extended keys: arrows, Home, Insert...
    if (!GetKeyNameTextW(code, key, 64)) swprintf_s(key, L"0x%02X", hotkey.key);
    return name + key;
}

void Settings::Load() {
    const Ini ini;
    monitorOn = ini.Flag(L"monitorOn", false);
    modulatorOn = ini.Flag(L"modulatorOn", false);
    micId = ini.Text(L"mic");
    outputId = ini.Text(L"output");
    speakersAccepted = ini.Text(L"speakersAccepted");
    live.volume = ini.Number(L"volume", 0.5f, 0, 1);
    live.monitorModified = ini.Flag(L"monitorModified", false);
    latency = static_cast<audio::Latency>(ini.Integer(L"latency", 0, 0, 3));
    monitorHotkey.modifiers = ini.Integer(L"monitorMods", monitorHotkey.modifiers, 0, 15);
    monitorHotkey.key = ini.Integer(L"monitorKey", monitorHotkey.key, 0, 255);
    modulatorHotkey.modifiers = ini.Integer(L"modulatorMods", modulatorHotkey.modifiers, 0, 15);
    modulatorHotkey.key = ini.Integer(L"modulatorKey", modulatorHotkey.key, 0, 255);

    blur = ini.Flag(L"blur", true);
    blurRadius = ini.Number(L"blurRadius", blurRadius, 0, 60);
    tint = ini.Number(L"tint", tint, 0, 100);
    backdrop = static_cast<Backdrop>(ini.Integer(L"backdrop", 0, 0, 2));
    trayHintShown = ini.Flag(L"trayHint", false);

    params.effect = ini.Integer(L"effect", 0, 0, dsp::kEffectCount - 1);
    params.gate = ini.Flag(L"gate", false);
    params.gateDb = ini.Number(L"gateDb", -45, -70, -20);
    for (int e = 0; e < dsp::kEffectCount; ++e)
        for (int p = 0; p < dsp::Spec(e).paramCount; ++p) {
            const auto& spec = dsp::Spec(e).params[p];
            params.value[e][p] = ini.Number(ParamKey(e, p), spec.def, spec.min, spec.max);
        }
}

void Settings::Save() const {
    const Ini ini;
    ini.Set(L"monitorOn", monitorOn);
    ini.Set(L"modulatorOn", modulatorOn);
    ini.Set(L"mic", micId);
    ini.Set(L"output", outputId);
    ini.Set(L"speakersAccepted", speakersAccepted);
    ini.Set(L"volume", live.volume.load());
    ini.Set(L"monitorModified", live.monitorModified.load());
    ini.Set(L"latency", static_cast<int>(latency));
    ini.Set(L"monitorMods", static_cast<int>(monitorHotkey.modifiers));
    ini.Set(L"monitorKey", static_cast<int>(monitorHotkey.key));
    ini.Set(L"modulatorMods", static_cast<int>(modulatorHotkey.modifiers));
    ini.Set(L"modulatorKey", static_cast<int>(modulatorHotkey.key));
    ini.Set(L"blur", blur);
    ini.Set(L"blurRadius", blurRadius);
    ini.Set(L"tint", tint);
    ini.Set(L"backdrop", static_cast<int>(backdrop));
    ini.Set(L"trayHint", trayHintShown);
    ini.Set(L"effect", params.effect.load());
    ini.Set(L"gate", params.gate.load());
    ini.Set(L"gateDb", params.gateDb.load());
    for (int e = 0; e < dsp::kEffectCount; ++e)
        for (int p = 0; p < dsp::Spec(e).paramCount; ++p) ini.Set(ParamKey(e, p), params.value[e][p].load());
}

}  // namespace sonaris
