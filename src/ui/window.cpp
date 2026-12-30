#include "window.h"

#include "gfx.h"

#include <dwmapi.h>
#include <shellapi.h>
#include <windowsx.h>

#include <algorithm>
#include <cmath>

#include "../app/resource.h"

namespace sonaris::ui {
namespace {

constexpr float kWidth = 720, kHeight = 500;
constexpr float kCardW = 212, kCardH = 150, kGap = 16, kGridX = 26, kGridY = 92;
constexpr Rect kHero{24, 72, 672, 132};
constexpr UINT kMeterTimer = 1;
constexpr wchar_t kClass[] = L"SonarisWindow";
constexpr const wchar_t* kIcons[dsp::kEffectCount] = {L"\uE720", L"\uE74B", L"\uE74A", L"\uE99A", L"\uEC05", L"\uE8EE"};

struct Theme {
    bool dark;
    Color text, muted, card, stroke, accent, onAccent, base, warning, track;
    Color accentLight, accentDeep, accentText;  // gradient ends and accent-coloured glyphs
};

DWORD Personalize(const wchar_t* name, DWORD fallback) {
    DWORD value = fallback, size = sizeof value;
    RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize", name,
                 RRF_RT_REG_DWORD, nullptr, &value, &size);
    return value;
}

Theme ReadTheme() {
    // Violet taken from the logo; near-black, violet-tinted neutrals.
    const Color accent{255, 109, 46, 235}, white{255, 255, 255, 255};
    const Color light{255, 139, 70, 255}, deep{255, 82, 34, 204};
    if (Personalize(L"AppsUseLightTheme", 1) == 0)
        return {true,   {255, 245, 243, 250}, {255, 160, 156, 176}, {13, 255, 255, 255}, {26, 255, 255, 255},
                accent, white,                {255, 12, 11, 17},    {255, 255, 185, 80}, {34, 255, 255, 255},
                light,  deep,                 {255, 184, 156, 255}};
    return {false,  {255, 28, 22, 40}, {255, 92, 85, 112},   {190, 255, 255, 255}, {24, 30, 16, 60},
            accent, white,             {255, 247, 246, 250}, {255, 160, 90, 0},    {32, 30, 16, 60},
            light,  deep,              accent};
}

Color WithAlpha(Color c, float alpha) {
    c.A = static_cast<uint8_t>(std::clamp(alpha, 0.f, 1.f) * 255);
    return c;
}

// Anything that reacts to mouse or keyboard.
struct Item {
    Rect hit;
    std::function<void(float)> activate;  // x relative to the item
    std::function<void()> secondary;
    std::function<void(float)> drag;
    std::function<void()> release;
    std::function<void(int)> step;
};

struct Card {
    wuc::ContainerVisual root{nullptr};
    wuc::SpriteVisual selected{nullptr};  // accent layer, crossfaded over the normal one
    Rect rect;
    float scale = 1;
};

struct Toggle {
    Gfx::Shape track, knob;
};

enum class Page { Home, Detail, Settings };

}  // namespace

struct Window::Impl {
    Host& host;
    HWND hwnd = nullptr;
    Gfx gfx;
    Theme theme{};
    bool transparency = true, batterySaver = false;

    wuc::ContainerVisual root{nullptr}, home{nullptr}, overlay{nullptr};
    wuc::SpriteVisual background{nullptr}, status{nullptr}, meter{nullptr}, blur{nullptr}, tint{nullptr};
    Gfx::Shape focusRing;
    Card cards[dsp::kEffectCount];
    Toggle power;

    Page page = Page::Home;
    int detail = 0;
    std::vector<Item> homeItems, overlayItems;
    Gfx::Shape hero;
    wuc::SpriteVisual heroIcon{nullptr}, heroTitle{nullptr}, heroText{nullptr};

    int hovered = -1, pressed = -1, focused = -1;
    bool keyboard = false, tracking = false;
    float level = 0, shownLevel = -1;
    audio::Status shownStatus = audio::Status::Stopped;
    int shownEffect = -1;
    bool shownEnabled = false;
    std::shared_ptr<bool> alive = std::make_shared<bool>(true);

    explicit Impl(Host& h) : host(h) {}

    std::vector<Item>& items() { return page == Page::Home ? homeItems : overlayItems; }
    dsp::Params& params() { return host.settings.params; }

    // ---- building blocks ------------------------------------------------

    wuc::SpriteVisual Label(Rect box, std::wstring text, Font font, Color color, Align align = Align::Left,
                            float oversample = 1.f) {
        auto visual = gfx.Surface(box.Size(), [&](ID2D1DeviceContext* dc) {
            gfx.Text(dc, text, {0, 0, box.w, box.h}, font, color, align);
        }, oversample);
        visual.Offset({box.x, box.y, 0});
        return visual;
    }

    void Add(wuc::ContainerVisual const& parent, wuc::Visual const& child) { parent.Children().InsertAtTop(child); }

    void IconButton(wuc::ContainerVisual const& parent, std::vector<Item>& list, Rect box, const wchar_t* glyph,
                    std::function<void()> action) {
        auto bg = gfx.Rounded(box.Size(), {0.5f, 0.5f, box.w - 1, box.h - 1}, 11, theme.card, theme.stroke);
        bg.visual.Offset({box.x, box.y, 0});
        Add(parent, bg.visual);
        Add(parent, Label(box, glyph, Font::Icon, theme.text, Align::Center));
        list.push_back({box, [action](float) { action(); }, {}, {}, {}, {}});
    }

    Toggle MakeToggle(wuc::ContainerVisual const& parent, float x, float y, bool on) {
        Toggle t;
        t.track = gfx.Rounded({44, 22}, {0.5f, 0.5f, 43, 21}, 11, on ? theme.accent : theme.track, theme.stroke);
        t.track.visual.Offset({x, y, 0});
        t.knob = gfx.Rounded({16, 16}, {0, 0, 16, 16}, 8, theme.onAccent);
        t.knob.visual.Offset({x + (on ? 25.f : 3.f), y + 3, 0});
        Add(parent, t.track.visual);
        Add(parent, t.knob.visual);
        return t;
    }

    void SetToggle(Toggle const& t, bool on) {
        const auto at = t.track.visual.Offset();
        gfx.Recolor(t.track.fill, on ? theme.accent : theme.track);
        gfx.Bounce(t.knob.visual, L"Offset", float3{at.x + (on ? 25.f : 3.f), at.y + 3, 0}, 260);
    }

    void ToggleRow(float y, const wchar_t* text, std::function<bool()> get, std::function<void(bool)> set) {
        Add(overlay, Label({48, y, 400, 36}, text, Font::Body, theme.text));
        const Toggle t = MakeToggle(overlay, 628, y + 7, get());
        const auto flip = [this, t, get, set] {
            const bool on = !get();
            set(on);
            SetToggle(t, on);
            host.changed();
        };
        overlayItems.push_back({{36, y, 648, 36}, [flip](float) { flip(); }, {}, {}, {}, [flip](int) { flip(); }});
    }

    void SliderRow(float y, float height, std::wstring name, std::wstring unit, float min, float max, float step,
                   std::function<float()> get, std::function<void(float)> set) {
        constexpr float kTrackX = 300, kTrackW = 252;  // the value text starts further right
        const float middle = y + height / 2;
        const auto value = [this, name, unit, step](float v) {
            return [this, name, unit, step, v](ID2D1DeviceContext* dc) {
                wchar_t number[32];
                swprintf_s(number, step < 1 ? L"%.1f %s" : L"%.0f %s", v, unit.c_str());
                gfx.Text(dc, name, {0, 0, 240, 24}, Font::Body, theme.text);
                gfx.Text(dc, number, {516, 0, 108, 24}, Font::Body, theme.muted, Align::Right);
            };
        };
        auto label = gfx.Surface({624, 24}, value(get()));
        label.Offset({48, middle - 12, 0});
        Add(overlay, label);

        auto track = gfx.Rounded({kTrackW, 4}, {0, 0, kTrackW, 4}, 2, theme.track);
        track.visual.Offset({kTrackX, middle - 2, 0});
        const float at = (get() - min) / (max - min) * kTrackW;
        auto fill = gfx.Rounded({kTrackW, 4}, {0, 0, at, 4}, 2, theme.accent);
        gfx.Gradient(fill, theme.accentDeep, theme.accentLight);
        fill.visual.Offset({kTrackX, middle - 2, 0});
        auto knob = gfx.Rounded({16, 16}, {1, 1, 14, 14}, 7, theme.onAccent, theme.accent, 2);
        knob.visual.Offset({kTrackX + at - 8, middle - 8, 0});
        Add(overlay, track.visual);
        Add(overlay, fill.visual);
        Add(overlay, knob.visual);

        const auto apply = [=, this](float v, int ms) {
            v = std::clamp(min + std::round((v - min) / step) * step, min, max);
            if (v == get()) return;
            set(v);
            const float x = (v - min) / (max - min) * kTrackW;
            gfx.Repaint(label, value(v));
            gfx.Move(fill.geometry, L"Size", float2{x, 4}, ms);
            gfx.Move(knob.visual, L"Offset", float3{kTrackX + x - 8, middle - 8, 0}, ms);
        };
        Item item;
        item.hit = {kTrackX - 12, y, kTrackW + 24, height};
        item.drag = [=](float x) { apply(min + (x - 12) / kTrackW * (max - min), 40); };
        item.release = [this] { host.changed(); };
        item.step = [=, this](int dir) {
            apply(get() + dir * step, 120);
            host.changed();
        };
        overlayItems.push_back(std::move(item));
    }

    void SelectorRow(float y, const wchar_t* name, std::vector<std::wstring> options, int current,
                     std::function<void(int)> set) {
        Add(overlay, Label({48, y, 200, 36}, name, Font::Body, theme.text));
        auto index = std::make_shared<int>(current);
        auto names = std::make_shared<std::vector<std::wstring>>(std::move(options));
        const auto paint = [this, index, names](ID2D1DeviceContext* dc) {
            gfx.Text(dc, L"\uE76B", {8, 0, 24, 32}, Font::Icon, theme.muted, Align::Center);
            gfx.Text(dc, (*names)[*index], {40, 0, 292, 32}, Font::Body, theme.text, Align::Center);
            gfx.Text(dc, L"\uE76C", {340, 0, 24, 32}, Font::Icon, theme.muted, Align::Center);
        };
        const Rect box{300, y + 2, 372, 32};
        auto bg = gfx.Rounded(box.Size(), {0.5f, 0.5f, box.w - 1, box.h - 1}, 8, theme.card, theme.stroke);
        bg.visual.Offset({box.x, box.y, 0});
        auto text = gfx.Surface(box.Size(), paint);
        text.Offset({box.x, box.y, 0});
        Add(overlay, bg.visual);
        Add(overlay, text);
        const auto move = [this, index, names, text, paint, set](int dir) {
            const int count = static_cast<int>(names->size());
            if (count < 2) return;
            *index = (*index + dir + count) % count;
            text.Opacity(0);
            gfx.Repaint(text, paint);
            gfx.Move(text, L"Opacity", 1.f, 180);
            set(*index);
            host.changed();
        };
        overlayItems.push_back(
            {box, [move, box](float x) { move(x < box.w / 3 ? -1 : 1); }, {}, {}, {}, move});
    }

    // ---- home -------------------------------------------------------------

    void Build() {
        theme = ReadTheme();
        transparency = Personalize(L"EnableTransparency", 1) != 0;
        SYSTEM_POWER_STATUS battery{};
        batterySaver = GetSystemPowerStatus(&battery) && battery.SystemStatusFlag == 1;
        BOOL animations = TRUE;
        SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &animations, 0);
        gfx.animations = animations != FALSE;
        gfx.SetScale(GetDpiForWindow(hwnd) / 96.f);

        auto const& c = gfx.compositor();
        root = c.CreateContainerVisual();
        root.Scale({gfx.scale(), gfx.scale(), 1});
        background = c.CreateSpriteVisual();
        background.Size({kWidth, kHeight});
        Add(root, background);
        // Ambient light in the logo's violet. Static: it costs nothing once composed.
        const float strength = theme.dark ? 1.f : 0.55f;
        const auto glow = [&](Rect area, Color color) {
            color.A = static_cast<uint8_t>(color.A * strength);
            Add(root, gfx.Glow(area, color));
        };
        glow({-220, -260, 620, 520}, {92, 109, 46, 235});
        glow({380, 120, 560, 520}, {64, 155, 110, 250});
        glow({60, 330, 520, 360}, {48, 74, 34, 210});
        home = c.CreateContainerVisual();
        home.Size({kWidth, kHeight});
        Add(root, home);
        overlay = nullptr;
        page = Page::Home;
        homeItems.clear();
        overlayItems.clear();
        hovered = pressed = focused = -1;

        auto logo = gfx.Surface({80, 45}, [&](ID2D1DeviceContext* dc) { gfx.Image(dc, IDR_LOGO, {0, 0, 80, 45}); });
        logo.Offset({22, 18, 0});
        Add(home, logo);
        Add(home, Label({112, 16, 300, 32}, L"Sonaris", Font::Title, theme.text));
        status = gfx.Surface({430, 20}, [](ID2D1DeviceContext*) {});
        status.Offset({112, 48, 0});
        Add(home, status);

        Add(home, Label({494, 30, 90, 22}, L"Modulación", Font::Body, theme.muted, Align::Right));
        power = MakeToggle(home, 596, 30, params().enabled);
        const auto flip = [this] {
            params().enabled = !params().enabled;
            host.changed();
        };
        homeItems.push_back({{590, 24, 56, 34}, [flip](float) { flip(); }, {}, {}, {}, [flip](int) { flip(); }});
        IconButton(home, homeItems, {660, 23, 36, 36}, L"\uE713", [this] { OpenSettings(); });

        for (int i = 0; i < dsp::kEffectCount; ++i) BuildCard(i);

        Add(home, Label({26, 420, 300, 18}, L"NIVEL DE SALIDA", Font::Section, theme.muted));
        auto groove = gfx.Rounded({668, 6}, {0, 0, 668, 6}, 3, theme.track);
        groove.visual.Offset({26, 444, 0});
        Add(home, groove.visual);
        meter = c.CreateSpriteVisual();
        meter.Size({668, 6});
        meter.Offset({26, 444, 0});
        const auto level_brush = c.CreateLinearGradientBrush();
        level_brush.ColorStops().Append(c.CreateColorGradientStop(0, theme.accentDeep));
        level_brush.ColorStops().Append(c.CreateColorGradientStop(1, theme.accentText));
        meter.Brush(level_brush);
        meter.Scale({0, 1, 1});
        Add(home, meter);
        Add(home, Label({26, 462, 668, 20}, L"Ctrl+Alt+F1…F6 cambia de voz  ·  Ctrl+Alt+F9 activa o desactiva",
                        Font::Caption, theme.muted, Align::Center));

        focusRing = gfx.Rounded({kWidth, kHeight}, {0, 0, 0, 0}, 10, {0, 0, 0, 0}, theme.accent, 2);
        focusRing.visual.Opacity(0);
        Add(root, focusRing.visual);

        gfx.SetRoot(root);
        ApplyBackdrop();
        shownEffect = -1;
        shownStatus = audio::Status::Stopped;
        shownEnabled = !params().enabled;
        shownLevel = -1;
        Refresh();
    }

    wuc::SpriteVisual CardFace(int i, bool selected) {
        const auto& spec = dsp::Spec(i);
        const Color fg = selected ? theme.onAccent : theme.text;
        const Color sub = selected ? WithAlpha(theme.onAccent, 0.85f) : theme.muted;
        auto face = gfx.Surface({kCardW, kCardH}, [&](ID2D1DeviceContext* dc) {
            if (selected) {
                const auto color = [](Color c) { return D2D1::ColorF(c.R / 255.f, c.G / 255.f, c.B / 255.f); };
                const D2D1_GRADIENT_STOP stops[] = {{0, color(theme.accentLight)}, {1, color(theme.accentDeep)}};
                winrt::com_ptr<ID2D1GradientStopCollection> collection;
                winrt::com_ptr<ID2D1LinearGradientBrush> brush;
                dc->CreateGradientStopCollection(stops, 2, collection.put());
                dc->CreateLinearGradientBrush({{0, 0}, {kCardW, kCardH}}, collection.get(), brush.put());
                dc->FillRoundedRectangle({{0, 0, kCardW, kCardH}, 18, 18}, brush.get());
            }
            winrt::com_ptr<ID2D1SolidColorBrush> tile;
            dc->CreateSolidColorBrush(selected ? D2D1::ColorF(1, 1, 1, 0.16f) : D2D1::ColorF(0x8B5CF6, 0.18f),
                                      tile.put());
            dc->FillRoundedRectangle({{kCardW / 2 - 26, 18, kCardW / 2 + 26, 70}, 15, 15}, tile.get());
            gfx.Text(dc, kIcons[i], {0, 18, kCardW, 52}, Font::IconLarge, selected ? theme.onAccent : theme.accentText,
                     Align::Center);
            gfx.Text(dc, spec.name, {0, 82, kCardW, 24}, Font::BodyStrong, fg, Align::Center);
            gfx.Text(dc, spec.description, {8, 108, kCardW - 16, 18}, Font::Caption, sub, Align::Center);
            if (spec.paramCount) gfx.Text(dc, L"\uE712", {kCardW - 40, 6, 32, 24}, Font::Icon, sub, Align::Center);
        }, 1.15f);
        return face;
    }

    wuc::SpriteVisual IconTile(Rect box, int i, Color fg, Color fill) {
        auto visual = gfx.Surface(box.Size(), [&](ID2D1DeviceContext* dc) {
            winrt::com_ptr<ID2D1SolidColorBrush> brush;
            dc->CreateSolidColorBrush(D2D1::ColorF(fill.R / 255.f, fill.G / 255.f, fill.B / 255.f, fill.A / 255.f),
                                      brush.put());
            dc->FillRoundedRectangle({{0, 0, box.w, box.h}, 15, 15}, brush.get());
            gfx.Text(dc, kIcons[i], {0, 0, box.w, box.h}, Font::IconLarge, fg, Align::Center);
        }, 1.3f);
        visual.Offset({box.x, box.y, 0});
        return visual;
    }

    void BuildCard(int i) {
        Card& card = cards[i];
        card.rect = {kGridX + (i % 3) * (kCardW + kGap), kGridY + (i / 3) * (kCardH + kGap), kCardW, kCardH};
        card.scale = 1;
        card.root = gfx.compositor().CreateContainerVisual();
        card.root.Size(card.rect.Size());
        card.root.Offset({card.rect.x, card.rect.y, 0});
        card.root.CenterPoint({kCardW / 2, kCardH / 2, 0});
        Add(card.root, gfx.Rounded({kCardW, kCardH}, {0.5f, 0.5f, kCardW - 1, kCardH - 1}, 18, theme.card,
                                   theme.stroke).visual);
        auto normal = CardFace(i, false);
        card.selected = CardFace(i, true);
        card.selected.Opacity(0);
        Add(card.root, normal);
        Add(card.root, card.selected);
        Add(home, card.root);

        const bool adjustable = dsp::Spec(i).paramCount > 0;
        Item item;
        item.hit = card.rect;
        item.activate = [this, i, adjustable](float) {
            if (adjustable && params().effect == i) return OpenDetail(i);
            Select(i);
        };
        if (adjustable) item.secondary = [this, i] { OpenDetail(i); };
        homeItems.push_back(item);
        if (adjustable)
            homeItems.push_back({{card.rect.x + kCardW - 40, card.rect.y + 4, 36, 30},
                                 [this, i](float) { OpenDetail(i); }, {}, {}, {}, {}});
    }

    void Select(int effect) {
        params().effect = effect;
        params().enabled = true;
        host.changed();
    }

    void Magnify(float x, float y) {
        int nearest = -1;
        float best = 1.001f;
        for (int i = 0; i < dsp::kEffectCount; ++i) {
            Card& card = cards[i];
            float target = 1;
            if (x >= 0) {
                const float d = std::hypot(x - card.rect.x - kCardW / 2, y - card.rect.y - kCardH / 2);
                const float k = std::max(0.f, 1 - d / 230);
                target = 1 + 0.12f * k * k;
            }
            if (target > best) best = target, nearest = i;
            if (std::fabs(target - card.scale) > 0.003f || (target == 1 && card.scale != 1)) {
                card.scale = target;
                gfx.Spring(card.root, target);
            }
        }
        if (nearest >= 0) {
            home.Children().Remove(cards[nearest].root);
            Add(home, cards[nearest].root);
        }
    }

    // ---- overlays -------------------------------------------------------

    float BlurRadius() const {
        return host.settings.blur && transparency && !batterySaver ? host.settings.blurRadius : 0.f;
    }
    Color TintColor() const {
        const bool glass = host.settings.blur && transparency && !batterySaver;
        return WithAlpha(theme.base, glass ? host.settings.tint / 100 : 0.97f);
    }

    void CreateOverlay(Page which) {
        RemoveOverlay();
        Magnify(-1, -1);
        page = which;
        hovered = pressed = focused = -1;
        ShowFocus();
        overlay = gfx.compositor().CreateContainerVisual();
        overlay.Size({kWidth, kHeight});
        blur = nullptr;
        if (transparency && !batterySaver) {
            blur = gfx.Blur({kWidth, kHeight}, 0);
            Add(overlay, blur);
            gfx.Move(blur.Brush().Properties(), L"Blur.BlurAmount", BlurRadius(), 280);
        }
        tint = gfx.compositor().CreateSpriteVisual();
        tint.Size({kWidth, kHeight});
        tint.Brush(gfx.compositor().CreateColorBrush(TintColor()));
        Add(overlay, tint);
        overlay.Opacity(0);
        root.Children().InsertBelow(overlay, focusRing.visual);
        gfx.Move(overlay, L"Opacity", 1.f, 220);
    }

    void RemoveOverlay() {
        if (overlay) root.Children().Remove(overlay);
        overlay = nullptr;
        overlayItems.clear();
        for (auto& card : cards) card.root.IsVisible(true);
    }

    void OpenDetail(int i) {
        const Card& card = cards[i];
        const float s = card.scale;
        const Rect from{card.rect.x - kCardW * (s - 1) / 2, card.rect.y - kCardH * (s - 1) / 2, kCardW * s,
                        kCardH * s};
        Select(i);
        CreateOverlay(Page::Detail);
        detail = i;
        const auto& spec = dsp::Spec(i);

        // Shared elements: the card's surface, icon and texts travel to the header.
        hero = gfx.Rounded({kWidth, kHeight}, from, 18, theme.accent);
        gfx.Gradient(hero, theme.accentLight, theme.accentDeep);
        Add(overlay, hero.visual);
        const float cx = card.rect.x + kCardW / 2;
        heroIcon = IconTile({cx - 26, card.rect.y + 18, 52, 52}, i, theme.onAccent, {40, 255, 255, 255});
        heroIcon.CenterPoint({26, 26, 0});
        heroTitle = Label({card.rect.x, card.rect.y + 82, kCardW, 24}, spec.name, Font::BodyStrong, theme.onAccent,
                          Align::Center, 1.3f);
        heroTitle.CenterPoint({kCardW / 2, 12, 0});
        heroText = Label({card.rect.x, card.rect.y + 108, kCardW, 18}, spec.description, Font::Caption,
                         WithAlpha(theme.onAccent, 0.85f), Align::Center);
        Add(overlay, heroIcon);
        Add(overlay, heroTitle);
        Add(overlay, heroText);
        card.root.IsVisible(false);
        // The hero is part of the overlay, so the overlay itself must not fade it in from nothing.
        overlay.StopAnimation(L"Opacity");
        overlay.Opacity(1);
        tint.Opacity(0);
        gfx.Move(tint, L"Opacity", 1.f, 260);

        const float middle = kHero.x + kHero.w / 2;
        gfx.Move(hero.geometry, L"Offset", kHero.Pos(), 320);
        gfx.Move(hero.geometry, L"Size", kHero.Size(), 320);
        gfx.Move(heroIcon, L"Offset", float3{middle - 26, kHero.y + 14, 0}, 320);
        gfx.Move(heroIcon, L"Scale", float3{1.2f, 1.2f, 1}, 320);
        gfx.Move(heroTitle, L"Offset", float3{middle - kCardW / 2, kHero.y + 76, 0}, 320);
        gfx.Move(heroTitle, L"Scale", float3{1.25f, 1.25f, 1}, 320);
        gfx.Move(heroText, L"Offset", float3{middle - kCardW / 2, kHero.y + 102, 0}, 320);

        IconButton(overlay, overlayItems, {24, 22, 36, 36}, L"\uE72B", [this] { Back(); });
        Add(overlay, Label({72, 22, 400, 36}, L"Ajustar voz", Font::Title, theme.text));
        for (int p = 0; p < spec.paramCount; ++p) {
            const auto& param = spec.params[p];
            auto& value = params().value[i][p];
            SliderRow(236 + p * 64.f, 48, param.name, param.unit, param.min, param.max, param.step,
                      [&value] { return value.load(); }, [&value](float v) { value = v; });
        }
    }

    void OpenSettings() {
        CreateOverlay(Page::Settings);
        IconButton(overlay, overlayItems, {24, 18, 36, 36}, L"\uE72B", [this] { Back(); });
        Add(overlay, Label({72, 18, 400, 36}, L"Ajustes", Font::Title, theme.text));
        Settings& s = host.settings;
        for (const Rect panel : {Rect{24, 58, 672, 202}, Rect{24, 266, 672, 164}}) {
            auto group = gfx.Rounded(panel.Size(), {0.5f, 0.5f, panel.w - 1, panel.h - 1}, 16, theme.card,
                                     theme.stroke);
            group.visual.Offset({panel.x, panel.y, 0});
            Add(overlay, group.visual);
        }

        const auto devices = [this](EDataFlow flow, std::wstring& chosen, float y, const wchar_t* name) {
            std::vector<std::wstring> names{L"Predeterminado de Windows"}, ids{L""};
            for (auto& d : audio::ListDevices(flow))
                if (!audio::IsCableName(d.name)) names.push_back(d.name), ids.push_back(d.id);
            const auto found = std::find(ids.begin(), ids.end(), chosen);
            const int current = found == ids.end() ? 0 : static_cast<int>(found - ids.begin());
            SelectorRow(y, name, names, current, [this, ids, &chosen](int i) {
                chosen = ids[i];
                host.restartAudio();
            });
        };
        devices(eCapture, s.micId, 62, L"Micrófono");
        devices(eRender, s.monitorId, 102, L"Salida de escucha");
        ToggleRow(142, L"Escucharme (usa auriculares)", [this] { return host.listen; }, [this](bool on) {
            host.listen = on;
            host.restartAudio();
        });
        ToggleRow(182, L"Puerta de ruido", [this] { return params().gate.load(); },
                  [this](bool on) { params().gate = on; });
        SliderRow(222, 36, L"Umbral de la puerta", L"dB", -70, -20, 1, [this] { return params().gateDb.load(); },
                  [this](float v) { params().gateDb = v; });
        const auto glass = [this] {
            if (blur) gfx.Move(blur.Brush().Properties(), L"Blur.BlurAmount", BlurRadius(), 120);
            gfx.Recolor(tint.Brush().as<wuc::CompositionColorBrush>(), TintColor(), 120);
        };
        ToggleRow(270, L"Desenfoque", [&s] { return s.blur; }, [&s, glass](bool on) {
            s.blur = on;
            glass();
        });
        SliderRow(310, 36, L"Intensidad", L"px", 0, 60, 2, [&s] { return s.blurRadius; }, [&s, glass](float v) {
            s.blurRadius = v;
            glass();
        });
        SliderRow(350, 36, L"Tinte", L"%", 0, 100, 5, [&s] { return s.tint; }, [&s, glass](float v) {
            s.tint = v;
            glass();
        });
        SelectorRow(390, L"Fondo de la ventana", {L"Aura", L"Mica", L"Acrílico"}, static_cast<int>(s.backdrop),
                    [this](int i) {
                        host.settings.backdrop = static_cast<Backdrop>(i);
                        ApplyBackdrop();
                    });

        if (!host.hotkeyWarning.empty())
            Add(overlay, Label({48, 436, 624, 20}, host.hotkeyWarning, Font::Caption, theme.warning, Align::Center));
        const Rect credit{48, 460, 624, 24};
        Add(overlay, Label(credit, L"Audio virtual: VB-CABLE de VB-Audio (www.vb-cable.com), donationware: dona aquí",
                           Font::Caption, theme.muted, Align::Center));
        overlayItems.push_back({credit, [this](float) {
            ShellExecuteW(hwnd, L"open", L"https://vb-cable.com", nullptr, nullptr, SW_SHOWNORMAL);
        }, {}, {}, {}, {}});
    }

    // Runs `done` when the animations started by `animate` finish, if the window still exists.
    void After(std::function<void()> const& animate, std::function<void()> done) {
        auto batch = gfx.compositor().CreateScopedBatch(wuc::CompositionBatchTypes::Animation);
        animate();
        batch.End();
        batch.Completed([weak = std::weak_ptr<bool>(alive), done](auto&&, auto&&) {
            if (weak.lock()) done();
        });
    }

    void Back() {
        if (page == Page::Home) return;
        const bool shared = page == Page::Detail;
        page = Page::Home;
        hovered = pressed = focused = -1;
        ShowFocus();
        const auto closing = overlay;
        After([&] {
            if (blur) gfx.Move(blur.Brush().Properties(), L"Blur.BlurAmount", 0.f, 260);
            if (!shared) return gfx.Move(closing, L"Opacity", 0.f, 220);
            const Rect to = cards[detail].rect;
            gfx.Move(hero.geometry, L"Offset", to.Pos(), 300);
            gfx.Move(hero.geometry, L"Size", to.Size(), 300);
            gfx.Move(heroIcon, L"Offset", float3{to.x + kCardW / 2 - 26, to.y + 18, 0}, 300);
            gfx.Move(heroIcon, L"Scale", float3{1, 1, 1}, 300);
            gfx.Move(heroTitle, L"Offset", float3{to.x, to.y + 82, 0}, 300);
            gfx.Move(heroTitle, L"Scale", float3{1, 1, 1}, 300);
            gfx.Move(heroText, L"Offset", float3{to.x, to.y + 108, 0}, 300);
            // Everything except the travelling elements fades out.
            for (auto const& child : overlay.Children())
                if (child != hero.visual && child != heroIcon && child != heroTitle && child != heroText &&
                    child != blur)
                    gfx.Move(child, L"Opacity", 0.f, 180);
        }, [this, closing] {
            if (overlay == closing && page == Page::Home) RemoveOverlay();
        });
    }

    // ---- state ------------------------------------------------------------

    void Refresh() {
        const int effect = params().effect;
        const bool enabled = params().enabled;
        if (effect != shownEffect || enabled != shownEnabled) {
            for (int i = 0; i < dsp::kEffectCount; ++i)
                gfx.Move(cards[i].selected, L"Opacity", i == effect ? (enabled ? 1.f : 0.4f) : 0.f, 200);
            SetToggle(power, enabled);
            shownEffect = effect;
            shownEnabled = enabled;
        }
        const auto now = host.engine.status();
        if (now != shownStatus) {
            shownStatus = now;
            const wchar_t* text = L"";
            Color color = theme.warning;
            switch (now) {
                case audio::Status::Running:
                    text = L"En marcha · elige «CABLE Output» como micrófono en Discord";
                    color = theme.muted;
                    break;
                case audio::Status::Starting: text = L"Iniciando audio…", color = theme.muted; break;
                case audio::Status::NoCable: text = L"Falta VB-CABLE: Discord no recibirá tu voz"; break;
                case audio::Status::NoMic: text = L"No se ha encontrado ningún micrófono"; break;
                case audio::Status::MicDenied: text = L"Windows bloquea el micrófono (Privacidad > Micrófono)"; break;
                case audio::Status::Failed: text = L"Error de audio. Reintentando…"; break;
                default: break;
            }
            gfx.Repaint(status, [&](ID2D1DeviceContext* dc) {
                const bool fine = now == audio::Status::Running || now == audio::Status::Starting;
                const Color dot = now == audio::Status::Running ? Color{255, 74, 222, 160} : color;
                winrt::com_ptr<ID2D1SolidColorBrush> brush;
                dc->CreateSolidColorBrush(D2D1::ColorF(dot.R / 255.f, dot.G / 255.f, dot.B / 255.f), brush.put());
                dc->FillEllipse({{4, 10}, fine ? 3.f : 3.5f, fine ? 3.f : 3.5f}, brush.get());
                gfx.Text(dc, text, {14, 0, 416, 20}, Font::Caption, color);
            });
        }
    }

    void ApplyBackdrop() {
        const bool glass = transparency && host.settings.backdrop != Backdrop::Aura;
        const DWORD type = !glass ? 1 : host.settings.backdrop == Backdrop::Mica ? 2 : 3;
        const BOOL dark = theme.dark;
        DwmSetWindowAttribute(hwnd, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof dark);
        DwmSetWindowAttribute(hwnd, DWMWA_SYSTEMBACKDROP_TYPE, &type, sizeof type);
        const COLORREF caption = glass ? DWMWA_COLOR_DEFAULT : RGB(theme.base.R, theme.base.G, theme.base.B);
        DwmSetWindowAttribute(hwnd, DWMWA_CAPTION_COLOR, &caption, sizeof caption);
        background.Brush(gfx.compositor().CreateColorBrush(glass ? WithAlpha(theme.base, 0.35f) : theme.base));
    }

    void Meter() {
        if (IsIconic(hwnd)) return;
        level = std::max(host.engine.TakeLevel(), level * 0.82f);
        const float shown = std::clamp((20 * std::log10(level + 1e-6f) + 60) / 60, 0.f, 1.f);
        if (std::fabs(shown - shownLevel) < 0.004f) return;
        shownLevel = shown;
        meter.Scale({shown, 1, 1});
    }

    // ---- input ------------------------------------------------------------

    int HitTest(float x, float y) {
        auto& list = items();
        for (int i = static_cast<int>(list.size()) - 1; i >= 0; --i)
            if (list[i].hit.Contains(x, y)) return i;
        return -1;
    }

    void ShowFocus() {
        if (!keyboard || focused < 0 || focused >= static_cast<int>(items().size())) {
            focusRing.visual.Opacity(0);
            return;
        }
        Rect r = items()[focused].hit;
        if (page == Page::Home && r.w == kCardW) {
            // Follow the magnified card: Magnify() has already chosen its scale.
            for (const Card& card : cards)
                if (card.rect.x == r.x && card.rect.y == r.y) {
                    const float dx = r.w * (card.scale - 1) / 2, dy = r.h * (card.scale - 1) / 2;
                    r = {r.x - dx, r.y - dy, r.w + 2 * dx, r.h + 2 * dy};
                }
        }
        focusRing.visual.Opacity(1);
        gfx.Move(focusRing.geometry, L"Offset", float2{r.x - 2, r.y - 2}, 160);
        gfx.Move(focusRing.geometry, L"Size", float2{r.w + 4, r.h + 4}, 160);
    }

    void Focus(int direction) {
        const int count = static_cast<int>(items().size());
        if (!count) return;
        keyboard = true;
        focused = focused < 0 ? (direction > 0 ? 0 : count - 1) : (focused + direction + count) % count;
        if (page == Page::Home) {
            const Rect r = items()[focused].hit;
            if (r.w == kCardW) Magnify(r.x + r.w / 2, r.y + r.h / 2);
            else Magnify(-1, -1);
        }
        ShowFocus();
    }

    void Key(WPARAM key) {
        const bool valid = focused >= 0 && focused < static_cast<int>(items().size());
        switch (key) {
            case VK_TAB: Focus(GetKeyState(VK_SHIFT) < 0 ? -1 : 1); break;
            case VK_DOWN: Focus(1); break;
            case VK_UP: Focus(-1); break;
            case VK_ESCAPE: Back(); break;
            case VK_LEFT:
            case VK_RIGHT:
                if (valid && items()[focused].step) {
                    auto action = items()[focused].step;
                    action(key == VK_LEFT ? -1 : 1);
                } else Focus(key == VK_LEFT ? -1 : 1);
                break;
            case VK_RETURN:
            case VK_SPACE:
                if (valid && items()[focused].activate) {
                    // Copy first: the action may rebuild the item list.
                    auto action = items()[focused].activate;
                    action(items()[focused].hit.w * 0.9f);
                }
                break;
            case VK_APPS:
                if (valid && items()[focused].secondary) {
                    auto action = items()[focused].secondary;
                    action();
                }
                break;
        }
    }

    LRESULT Message(UINT message, WPARAM wParam, LPARAM lParam) {
        const float x = GET_X_LPARAM(lParam) / gfx.scale(), y = GET_Y_LPARAM(lParam) / gfx.scale();
        switch (message) {
            case WM_MOUSEMOVE: {
                if (!tracking) {
                    TRACKMOUSEEVENT track{sizeof track, TME_LEAVE, hwnd, 0};
                    tracking = TrackMouseEvent(&track) != FALSE;
                }
                if (pressed >= 0 && pressed < static_cast<int>(items().size()) && items()[pressed].drag) {
                    items()[pressed].drag(x - items()[pressed].hit.x);
                    return 0;
                }
                if (page == Page::Home) Magnify(x, y);
                hovered = HitTest(x, y);
                return 0;
            }
            case WM_MOUSELEAVE:
                tracking = false;
                if (page == Page::Home) Magnify(-1, -1);
                return 0;
            case WM_LBUTTONDOWN:
                keyboard = false;
                ShowFocus();
                pressed = HitTest(x, y);
                SetCapture(hwnd);
                if (pressed >= 0 && items()[pressed].drag) items()[pressed].drag(x - items()[pressed].hit.x);
                return 0;
            case WM_LBUTTONUP: {
                const int down = pressed;
                pressed = -1;
                ReleaseCapture();
                if (down < 0 || down >= static_cast<int>(items().size())) return 0;
                if (items()[down].release) {
                    items()[down].release();
                } else if (HitTest(x, y) == down && items()[down].activate) {
                    auto action = items()[down].activate;
                    action(x - items()[down].hit.x);
                }
                return 0;
            }
            case WM_RBUTTONUP:
                if (const int i = HitTest(x, y); i >= 0 && items()[i].secondary) {
                    auto action = items()[i].secondary;
                    action();
                }
                return 0;
            case WM_SETCURSOR:
                if (LOWORD(lParam) == HTCLIENT) {
                    SetCursor(LoadCursorW(nullptr, hovered >= 0 ? IDC_HAND : IDC_ARROW));
                    return TRUE;
                }
                break;
            case WM_KEYDOWN: Key(wParam); return 0;
            case WM_TIMER:
                if (wParam == kMeterTimer) Meter();
                return 0;
            case WM_DPICHANGED: {
                const auto& r = *reinterpret_cast<const RECT*>(lParam);
                SetWindowPos(hwnd, nullptr, r.left, r.top, r.right - r.left, r.bottom - r.top,
                             SWP_NOZORDER | SWP_NOACTIVATE);
                Build();
                return 0;
            }
            case WM_SETTINGCHANGE:
                if (lParam && wcscmp(reinterpret_cast<const wchar_t*>(lParam), L"ImmersiveColorSet") == 0) Build();
                return 0;
            case WM_CLOSE: host.closed(); return 0;
        }
        return DefWindowProcW(hwnd, message, wParam, lParam);
    }

    static LRESULT CALLBACK Proc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
        if (message == WM_NCCREATE) {
            const auto create = reinterpret_cast<CREATESTRUCTW*>(lParam);
            auto self = static_cast<Impl*>(create->lpCreateParams);
            self->hwnd = hwnd;
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        }
        auto self = reinterpret_cast<Impl*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        // Messages sent during creation arrive before the visual tree exists.
        if (self && self->root) return self->Message(message, wParam, lParam);
        return DefWindowProcW(hwnd, message, wParam, lParam);
    }
};

Window::Window(Host& host) : impl_(std::make_unique<Impl>(host)) {
    const HINSTANCE instance = GetModuleHandleW(nullptr);
    WNDCLASSEXW wc{sizeof wc};
    wc.lpfnWndProc = Impl::Proc;
    wc.hInstance = instance;
    wc.hIcon = LoadIconW(instance, MAKEINTRESOURCEW(IDI_SONARIS));
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = kClass;
    RegisterClassExW(&wc);

    constexpr DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    constexpr DWORD extended = WS_EX_NOREDIRECTIONBITMAP;
    POINT cursor{};
    GetCursorPos(&cursor);
    MONITORINFO monitor{sizeof monitor};
    GetMonitorInfoW(MonitorFromPoint(cursor, MONITOR_DEFAULTTOPRIMARY), &monitor);
    const RECT work = monitor.rcWork;

    CreateWindowExW(extended, kClass, L"Sonaris", style, work.left, work.top, 100, 100, nullptr, nullptr, instance,
                    impl_.get());
    const UINT dpi = GetDpiForWindow(impl_->hwnd);
    RECT r{0, 0, MulDiv(static_cast<int>(kWidth), dpi, 96), MulDiv(static_cast<int>(kHeight), dpi, 96)};
    AdjustWindowRectExForDpi(&r, style, FALSE, extended, dpi);
    const int w = r.right - r.left, h = r.bottom - r.top;
    SetWindowPos(impl_->hwnd, nullptr, (work.left + work.right - w) / 2, (work.top + work.bottom - h) / 2, w, h,
                 SWP_NOZORDER | SWP_NOACTIVATE);
    const MARGINS margins{-1, -1, -1, -1};
    DwmExtendFrameIntoClientArea(impl_->hwnd, &margins);

    impl_->gfx.Attach(impl_->hwnd, dpi / 96.f);
    impl_->Build();
    SetTimer(impl_->hwnd, kMeterTimer, 33, nullptr);
}

Window::~Window() {
    impl_->alive.reset();
    impl_->root = nullptr;
    DestroyWindow(impl_->hwnd);
}

void Window::Show() {
    ShowWindow(impl_->hwnd, IsIconic(impl_->hwnd) ? SW_RESTORE : SW_SHOW);
    SetForegroundWindow(impl_->hwnd);
}

void Window::Refresh() { impl_->Refresh(); }

}  // namespace sonaris::ui
