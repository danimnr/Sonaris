#include "settings.h"

#include <shlobj.h>
#include <windows.h>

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
    void Set(const std::wstring& key, const std::wstring& value) const {
        WritePrivateProfileStringW(L"sonaris", key.c_str(), value.c_str(), path.c_str());
    }
    void Set(const std::wstring& key, float value) const { Set(key, std::to_wstring(value)); }
};

std::wstring ParamKey(int effect, int param) {
    return L"param" + std::to_wstring(effect) + L"_" + std::to_wstring(param);
}

}  // namespace

void Settings::Load() {
    const Ini ini;
    micId = ini.Text(L"mic");
    monitorId = ini.Text(L"monitor");
    blur = ini.Number(L"blur", 1, 0, 1) > 0.5f;
    blurRadius = ini.Number(L"blurRadius", blurRadius, 0, 60);
    tint = ini.Number(L"tint", tint, 0, 100);
    backdrop = static_cast<Backdrop>(static_cast<int>(ini.Number(L"backdrop", 0, 0, 2)));
    trayHintShown = ini.Number(L"trayHint", 0, 0, 1) > 0.5f;

    params.effect = static_cast<int>(ini.Number(L"effect", 0, 0, dsp::kEffectCount - 1));
    params.enabled = ini.Number(L"enabled", 1, 0, 1) > 0.5f;
    params.gate = ini.Number(L"gate", 1, 0, 1) > 0.5f;
    params.gateDb = ini.Number(L"gateDb", -45, -70, -20);
    for (int e = 0; e < dsp::kEffectCount; ++e)
        for (int p = 0; p < dsp::Spec(e).paramCount; ++p) {
            const auto& spec = dsp::Spec(e).params[p];
            params.value[e][p] = ini.Number(ParamKey(e, p), spec.def, spec.min, spec.max);
        }
}

void Settings::Save() const {
    const Ini ini;
    ini.Set(L"mic", micId);
    ini.Set(L"monitor", monitorId);
    ini.Set(L"blur", blur ? 1.f : 0.f);
    ini.Set(L"blurRadius", blurRadius);
    ini.Set(L"tint", tint);
    ini.Set(L"backdrop", static_cast<float>(backdrop));
    ini.Set(L"trayHint", trayHintShown ? 1.f : 0.f);
    ini.Set(L"effect", static_cast<float>(params.effect.load()));
    ini.Set(L"enabled", params.enabled ? 1.f : 0.f);
    ini.Set(L"gate", params.gate ? 1.f : 0.f);
    ini.Set(L"gateDb", params.gateDb.load());
    for (int e = 0; e < dsp::kEffectCount; ++e)
        for (int p = 0; p < dsp::Spec(e).paramCount; ++p) ini.Set(ParamKey(e, p), params.value[e][p].load());
}

}  // namespace sonaris
