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

constexpr float kWidth = 720, kHeight = 500, kTitleBar = 32, kCaptionW = 46;  // smallest page
constexpr float kGap = 16, kGridX = 26, kGridY = 152;
constexpr UINT kMeterTimer = 1, kInfoTimer = 2;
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

// A container and the interactive items drawn in it.
struct Layer {
    wuc::ContainerVisual visual{nullptr};
    std::vector<Item> items;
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

// Text that is repainted only when it changes.
struct Caption {
    wuc::SpriteVisual visual{nullptr};
    std::wstring text;
};

enum class Page { Home, Detail, Settings, Info, Confirm };
enum Tab { kMonitorTab, kModulatorTab };

}  // namespace

struct Window::Impl {
    Host& host;
    HWND hwnd = nullptr;
    Gfx gfx;
    Theme theme{};
    bool transparency = true, batterySaver = false;

    wuc::ContainerVisual root{nullptr};
    wuc::SpriteVisual background{nullptr}, blur{nullptr}, tint{nullptr};
    Gfx::Shape focusRing;
    wuc::ContainerVisual content{nullptr}, ringLayer{nullptr}, glows{nullptr}, titleBar{nullptr};
    wuc::CompositionEffectBrush frost{nullptr};
    wuc::CompositionColorBrush frostTint{nullptr};
    wuc::SpriteVisual captionHover[3]{{nullptr}, {nullptr}, {nullptr}}, captionGlyph[3]{{nullptr}, {nullptr}, {nullptr}};
    int captionPressed = 0;
    float contentScale = 1, offsetX = 0, offsetY = 0;
    uint64_t builtSize = 0;
    bool sizing = false;
    // The page grows with the window, at native size: nothing is ever zoomed.
    float dx = 0, dy = 0;               // extra width and height over 720x500
    float cardW = 212, cardH = 136;
    Rect heroRect() const { return {24, 72, 672 + dx, 132}; }
    inline static bool wasMaximized = false;  // survives the trip to the tray
    Layer header, tabs[2], overlay;
    int tab = kMonitorTab;

    // Monitor tab
    Toggle monitorToggle;
    wuc::SpriteVisual monitorGlow{nullptr}, meter{nullptr};
    Caption monitorText;
    std::wstring devices;  // signature of what the selectors list

    // Modulator tab
    Card cards[dsp::kEffectCount];
    Toggle modulatorToggle;
    Caption modulatorText;
    wuc::ContainerVisual installButton{nullptr};

    wuc::Visual tabThumb{nullptr};
    Caption info[8];

    Page page = Page::Home;
    int detail = 0;
    std::vector<Item> homeItems;
    Gfx::Shape hero;
    wuc::SpriteVisual heroIcon{nullptr}, heroTitle{nullptr}, heroText{nullptr};

    int capturing = 0;  // 1 monitor hotkey, 2 modulator hotkey
    Caption captureText[2];

    int hovered = -1, pressed = -1, focused = -1;
    bool keyboard = false, tracking = false, metering = false;
    float level = 0, shownLevel = -1;
    int shownState = -1;
    std::shared_ptr<bool> alive = std::make_shared<bool>(true);

    explicit Impl(Host& h) : host(h) {}

    std::vector<Item>& items() { return page == Page::Home ? homeItems : overlay.items; }
    Settings& settings() { return host.settings; }
    dsp::Params& params() { return host.settings.params; }

    // ---- building blocks ------------------------------------------------

    void Add(wuc::ContainerVisual const& parent, wuc::Visual const& child) { parent.Children().InsertAtTop(child); }

    wuc::ContainerVisual Container() {
        auto visual = gfx.compositor().CreateContainerVisual();
        visual.Size({kWidth + dx, kHeight + dy});
        return visual;
    }

    wuc::SpriteVisual Label(Rect box, std::wstring const& text, Font font, Color color, Align align = Align::Left,
                            float oversample = 1.f) {
        auto visual = gfx.Surface(box.Size(), [&](ID2D1DeviceContext* dc) {
            gfx.Text(dc, text, {0, 0, box.w, box.h}, font, color, align);
        }, oversample);
        visual.Offset({box.x, box.y, 0});
        return visual;
    }

    Caption MakeCaption(wuc::ContainerVisual const& parent, Rect box) {
        Caption caption{Label(box, L"", Font::Caption, theme.muted), L""};
        Add(parent, caption.visual);
        return caption;
    }

    void SetCaption(Caption& caption, std::wstring const& text, Color color, Font font = Font::Caption,
                    Align align = Align::Left) {
        const std::wstring key = text + static_cast<wchar_t>(color.R) + static_cast<wchar_t>(color.G);
        if (!caption.visual || caption.text == key) return;
        caption.text = key;
        const float2 size = caption.visual.Size();
        gfx.Repaint(caption.visual, [&](ID2D1DeviceContext* dc) {
            gfx.Text(dc, text, {0, 0, size.x, size.y}, font, color, align);
        });
    }

    Color FrostColor() {
        Color color = theme.dark ? Color{255, 30, 27, 44} : Color{255, 255, 255, 255};
        return WithAlpha(color, 0.10f + 0.75f * settings().tint / 100);
    }

    void UpdateFrost() {
        if (!frost) return;
        gfx.Move(frost.Properties(), L"Blur.BlurAmount", BlurRadius(), 120);
        gfx.Recolor(frostTint, FrostColor(), 120);
    }

    void Panel(wuc::ContainerVisual const& parent, Rect box, float radius = 16) {
        Color fill = theme.card;
        if (frost) {
            // What is behind, blurred and clipped to the panel's rounded outline.
            auto const& c = gfx.compositor();
            auto glass = c.CreateSpriteVisual();
            glass.Size(box.Size());
            glass.Offset({box.x, box.y, 0});
            glass.Brush(frost);
            auto outline = c.CreateRoundedRectangleGeometry();
            outline.Size(box.Size());
            outline.CornerRadius({radius, radius});
            glass.Clip(c.CreateGeometricClip(outline));
            Add(parent, glass);
        }
        auto shape = gfx.Rounded(box.Size(), {0.5f, 0.5f, box.w - 1, box.h - 1}, radius, fill, theme.stroke);
        if (frost) shape.sprite.FillBrush(frostTint);
        shape.visual.Offset({box.x, box.y, 0});
        Add(parent, shape.visual);
    }

    void Button(Layer& layer, Rect box, std::wstring const& text, std::function<void()> action, bool primary = false,
                Font font = Font::Body) {
        auto bg = gfx.Rounded(box.Size(), {0.5f, 0.5f, box.w - 1, box.h - 1}, 11, primary ? theme.accent : theme.card,
                              theme.stroke);
        bg.visual.Offset({box.x, box.y, 0});
        Add(layer.visual, bg.visual);
        Add(layer.visual, Label(box, text, font, primary ? theme.onAccent : theme.text, Align::Center));
        layer.items.push_back({box, [action](float) { action(); }, {}, {}, {}, {}});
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

    void ToggleRow(Layer& layer, float y, const wchar_t* text, std::function<bool()> get,
                   std::function<void(bool)> set) {
        Add(layer.visual, Label({48, y, 400, 36}, text, Font::Body, theme.text));
        const Toggle t = MakeToggle(layer.visual, 628 + dx, y + 7, get());
        const auto flip = [this, t, get, set] {
            const bool on = !get();
            set(on);
            SetToggle(t, on);
            host.changed();
        };
        layer.items.push_back({{36, y, 648 + dx, 36}, [flip](float) { flip(); }, {}, {}, {}, [flip](int) { flip(); }});
    }

    void SliderRow(Layer& layer, float y, float height, std::wstring name, std::wstring unit, float min, float max,
                   float step, std::function<float()> get, std::function<void(float)> set) {
        constexpr float kTrackX = 300;
        const float kTrackW = 252 + dx;  // the value text starts further right
        const float middle = y + height / 2;
        const auto value = [this, name, unit, step](float v) {
            return [this, name, unit, step, v](ID2D1DeviceContext* dc) {
                wchar_t number[32];
                swprintf_s(number, step < 1 ? L"%.1f %s" : L"%.0f %s", v, unit.c_str());
                gfx.Text(dc, name, {0, 0, 240, 24}, Font::Body, theme.text);
                gfx.Text(dc, number, {516 + dx, 0, 108, 24}, Font::Body, theme.muted, Align::Right);
            };
        };
        auto label = gfx.Surface({624 + dx, 24}, value(get()));
        label.Offset({48, middle - 12, 0});
        Add(layer.visual, label);

        auto track = gfx.Rounded({kTrackW, 4}, {0, 0, kTrackW, 4}, 2, theme.track);
        track.visual.Offset({kTrackX, middle - 2, 0});
        const float at = (get() - min) / (max - min) * kTrackW;
        auto fill = gfx.Rounded({kTrackW, 4}, {0, 0, at, 4}, 2, theme.accent);
        gfx.Gradient(fill, theme.accentDeep, theme.accentLight);
        fill.visual.Offset({kTrackX, middle - 2, 0});
        auto knob = gfx.Rounded({16, 16}, {1, 1, 14, 14}, 7, theme.onAccent, theme.accent, 2);
        knob.visual.Offset({kTrackX + at - 8, middle - 8, 0});
        Add(layer.visual, track.visual);
        Add(layer.visual, fill.visual);
        Add(layer.visual, knob.visual);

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
        layer.items.push_back(std::move(item));
    }

    void SelectorRow(Layer& layer, float y, const wchar_t* name, std::vector<std::wstring> options, int current,
                     std::function<void(int)> set) {
        Add(layer.visual, Label({48, y, 200, 36}, name, Font::Body, theme.text));
        auto index = std::make_shared<int>(current);
        auto names = std::make_shared<std::vector<std::wstring>>(std::move(options));
        const auto paint = [this, index, names](ID2D1DeviceContext* dc) {
            gfx.Text(dc, L"\uE76B", {8, 0, 24, 32}, Font::Icon, theme.muted, Align::Center);
            gfx.Text(dc, (*names)[*index], {40, 0, 292 + dx, 32}, Font::Body, theme.text, Align::Center);
            gfx.Text(dc, L"\uE76C", {340 + dx, 0, 24, 32}, Font::Icon, theme.muted, Align::Center);
        };
        const Rect box{300, y + 2, 372 + dx, 32};
        Panel(layer.visual, box, 9);
        auto text = gfx.Surface(box.Size(), paint);
        text.Offset({box.x, box.y, 0});
        Add(layer.visual, text);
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
        layer.items.push_back({box, [move, box](float x) { move(x < box.w / 3 ? -1 : 1); }, {}, {}, {}, move});
    }

    // ---- window content ---------------------------------------------------

    void Build() {
        theme = ReadTheme();
        transparency = Personalize(L"EnableTransparency", 1) != 0;
        SYSTEM_POWER_STATUS battery{};
        batterySaver = GetSystemPowerStatus(&battery) && battery.SystemStatusFlag == 1;
        BOOL animations = TRUE;
        SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &animations, 0);
        gfx.animations = animations != FALSE;
        gfx.SetScale(GetDpiForWindow(hwnd) / 96.f);
        CancelCapture();

        auto const& c = gfx.compositor();
        root = c.CreateContainerVisual();
        background = c.CreateSpriteVisual();
        Add(root, background);
        // Ambient light in the logo's violet. Static: it costs nothing once composed.
        const float strength = theme.dark ? 1.f : 0.55f;
        glows = Container();
        const auto glow = [&](Rect area, Color color) {
            color.A = static_cast<uint8_t>(color.A * strength);
            Add(glows, gfx.Glow(area, color));
        };
        glow({-220, -260, 620, 520}, {92, 109, 46, 235});
        glow({380, 120, 560, 520}, {64, 155, 110, 250});
        glow({60, 330, 520, 360}, {48, 74, 34, 210});
        Add(root, glows);

        content = Container();
        ringLayer = Container();
        overlay = {};
        blur = tint = nullptr;
        page = Page::Home;
        hovered = pressed = focused = -1;
        BuildTitleBar();
        RECT client{};
        GetClientRect(hwnd, &client);
        builtSize = static_cast<uint64_t>(client.right) << 32 | static_cast<uint32_t>(client.bottom);
        const float dpi = gfx.scale();
        // Whole steps keep every edge on a pixel.
        dx = std::floor(std::clamp(client.right / dpi - kWidth, 0.f, 480.f) / 6) * 6;
        dy = std::floor(std::clamp(client.bottom / dpi - kTitleBar - kHeight, 0.f, 200.f) / 20) * 20;
        cardW = 212 + dx / 3;
        cardH = 136 + dy / 2;
        content.Size({kWidth + dx, kHeight + dy});
        ringLayer.Size({kWidth + dx, kHeight + dy});
        Layout();
        gfx.SetScale(contentScale);

        // Frosted panels: one blur brush and one tint shared by all of them, so settings apply live.
        frost = nullptr;
        if (transparency && !batterySaver) {
            frost = gfx.BlurBrush(BlurRadius());
            frostTint = c.CreateColorBrush(FrostColor());
        }
        // The logo's ribbon, large and faint: something for the glass to blur.
        auto ribbon = gfx.Surface({640, 300}, [&](ID2D1DeviceContext* dc) { gfx.Image(dc, IDR_RIBBON, {0, 0, 640, 300}); });
        ribbon.Offset({40 + dx / 2, 90 + dy / 2, 0});
        ribbon.Opacity(theme.dark ? 0.30f : 0.20f);
        Add(content, ribbon);

        BuildHeader();
        BuildMonitor();
        BuildModulator();
        for (int i = 0; i < 2; ++i) {
            tabs[i].visual.Opacity(i == tab ? 1.f : 0.f);
            tabs[i].visual.IsVisible(i == tab);
            Add(content, tabs[i].visual);
        }
        CollectItems();

        focusRing = gfx.Rounded({kWidth + dx, kHeight + dy}, {0, 0, 0, 0}, 10, {0, 0, 0, 0}, theme.accent, 2);
        focusRing.visual.Opacity(0);
        Add(ringLayer, focusRing.visual);
        Add(root, content);
        Add(root, ringLayer);
        Add(root, titleBar);
        Place(content);
        Place(ringLayer);

        gfx.SetRoot(root);
        ApplyBackdrop();
        shownState = -1;
        shownLevel = -1;
        Refresh();
    }

    void BuildHeader() {
        header = {Container(), {}};
        Add(content, header.visual);
        auto logo = gfx.Surface({80, 45}, [&](ID2D1DeviceContext* dc) { gfx.Image(dc, IDR_LOGO, {0, 0, 80, 45}); });
        logo.Offset({22, 18, 0});
        Add(header.visual, logo);
        Add(header.visual, Label({112, 24, 220, 34}, L"Sonaris", Font::Title, theme.text));

        // Segmented tabs: the thumb slides between them.
        const Rect bar{384 + dx, 24, 264, 34};
        Panel(header.visual, bar, 17);
        auto thumb = gfx.Rounded({130, 30}, {0, 0, 130, 30}, 15, theme.accent);
        gfx.Gradient(thumb, theme.accentLight, theme.accentDeep);
        thumb.visual.Offset({bar.x + 2 + tab * 130.f, bar.y + 2, 0});
        tabThumb = thumb.visual;
        Add(header.visual, thumb.visual);
        const wchar_t* names[] = {L"Monitor", L"Modulador"};
        for (int i = 0; i < 2; ++i) {
            const Rect box{bar.x + 2 + i * 130.f, bar.y + 2, 130, 30};
            Add(header.visual, Label(box, names[i], Font::Body, theme.text, Align::Center));
            header.items.push_back({box, [this, i](float) { ShowTab(i); }, {}, {}, {}, {}});
        }
        Button(header, {660 + dx, 23, 36, 36}, L"\uE713", [this] { OpenSettings(); }, false, Font::Icon);
    }

    std::wstring DeviceSignature() const {
        std::wstring signature = settings_ref().micId + L"|" + settings_ref().outputId + L"|";
        for (const EDataFlow flow : {eCapture, eRender})
            for (const auto& d : audio::ListDevices(flow)) signature += d.id;
        return signature;
    }
    Settings const& settings_ref() const { return host.settings; }

    void DeviceRow(Layer& layer, float y, const wchar_t* name, EDataFlow flow, std::wstring& chosen) {
        std::vector<std::wstring> names{L"Predeterminado de Windows"}, ids{L""};
        for (auto& d : audio::ListDevices(flow))
            if (!audio::IsCableName(d.name)) names.push_back(d.name), ids.push_back(d.id);
        const auto found = std::find(ids.begin(), ids.end(), chosen);
        const int current = found == ids.end() ? 0 : static_cast<int>(found - ids.begin());
        SelectorRow(layer, y, name, names, current, [this, ids, &chosen, flow](int i) {
            chosen = ids[i];
            // Picking speakers while monitoring asks first.
            if (flow == eRender && settings().monitorOn) {
                host.setMonitor(false);
                host.setMonitor(true);
            } else {
                host.applyAudio();
            }
        });
    }

    void BuildMonitor() {
        Layer& layer = tabs[kMonitorTab];
        layer = {Container(), {}};
        const bool on = settings().monitorOn;
        devices = DeviceSignature();

        // Extra height is shared out between the top card, the rows and the meter.
        const float a = dy * 0.35f, p = dy * 0.1f;
        const Rect card{24, 80, 672 + dx, 92 + a};
        Panel(layer.visual, card, 18);
        auto glow = gfx.Rounded(card.Size(), {0, 0, card.w, card.h}, 18, theme.accent);
        gfx.Gradient(glow, WithAlpha(theme.accentLight, 0.55f), WithAlpha(theme.accentDeep, 0.25f));
        monitorGlow = gfx.compositor().CreateSpriteVisual();
        monitorGlow.Offset({card.x, card.y, 0});
        monitorGlow.Size(card.Size());
        monitorGlow.Children().InsertAtTop(glow.visual);
        monitorGlow.Opacity(on ? 1.f : 0.f);
        Add(layer.visual, monitorGlow);
        Add(layer.visual, Label({48, 98 + a / 2, 400, 30}, L"Monitorización", Font::BodyStrong, theme.text));
        monitorText = MakeCaption(layer.visual, {48, 130 + a / 2, 540 + dx, 22});
        monitorToggle = MakeToggle(layer.visual, 628 + dx, 115 + a / 2, on);
        const auto flip = [this] { host.setMonitor(!settings().monitorOn); };
        layer.items.push_back({card, [flip](float) { flip(); }, {}, {}, {}, [flip](int) { flip(); }});

        Panel(layer.visual, {24, 184 + a, 672 + dx, 180 + 4 * p});
        const auto row = [&](int i) { return 192 + a + 42 * i + p * (i + 0.5f); };
        DeviceRow(layer, row(0), L"Micrófono", eCapture, settings().micId);
        DeviceRow(layer, row(1), L"Auriculares", eRender, settings().outputId);
        SliderRow(layer, row(2), 36, L"Volumen de tu voz", L"%", 0, 100, 5,
                  [this] { return std::round(settings().live.volume.load() * 100); },
                  [this](float v) {
                      settings().live.volume = v / 100;
                      host.volumeChanged();
                  });
        if (settings().modulatorOn) {
            SelectorRow(layer, row(3), L"Te escuchas con", {L"Voz original", L"Voz modificada"},
                        settings().live.monitorModified ? 1 : 0,
                        [this](int i) {
                            settings().live.monitorModified = i == 1;
                            host.applyAudio();
                        });
        } else {
            Add(layer.visual, Label({48, row(3), 200, 36}, L"Te escuchas con", Font::Body, theme.text));
            Add(layer.visual, Label({300, row(3), 372 + dx, 36}, L"Voz original (sin efectos)", Font::Body,
                                    theme.muted, Align::Center));
        }

        const float below = a + 4 * p;
        Add(layer.visual, Label({26, 382 + below, 400, 18}, L"NIVEL DEL MICRÓFONO", Font::Section, theme.muted));
        Panel(layer.visual, {26, 406 + below, 668 + dx, 8}, 4);
        meter = gfx.compositor().CreateSpriteVisual();
        meter.Size({668 + dx, 8});
        meter.Offset({26, 406 + below, 0});
        const auto brush = gfx.compositor().CreateLinearGradientBrush();
        brush.ColorStops().Append(gfx.compositor().CreateColorGradientStop(0, theme.accentDeep));
        brush.ColorStops().Append(gfx.compositor().CreateColorGradientStop(1, theme.accentText));
        meter.Brush(brush);
        meter.Scale({0, 1, 1});
        Add(layer.visual, meter);
        shownLevel = -1;

        Add(layer.visual, Label({26, 440 + dy, 668 + dx, 20},
                                HotkeyName(settings().monitorHotkey) + L" activa o desactiva la monitorización",
                                Font::Caption, theme.muted, Align::Center));
        Add(layer.visual, Label({26, 462 + dy, 668 + dx, 20},
                                L"Cerrar la ventana sale de Sonaris · minimizar lo deja en la bandeja", Font::Caption,
                                theme.muted, Align::Center));
    }

    wuc::SpriteVisual CardFace(int i, bool selected) {
        const auto& spec = dsp::Spec(i);
        const Color fg = selected ? theme.onAccent : theme.text;
        const Color sub = selected ? WithAlpha(theme.onAccent, 0.85f) : theme.muted;
        const float w = cardW, h = cardH, v = (cardH - 136) / 2;  // content stays centred
        return gfx.Surface({w, h}, [&](ID2D1DeviceContext* dc) {
            if (selected) {
                const auto color = [](Color c) { return D2D1::ColorF(c.R / 255.f, c.G / 255.f, c.B / 255.f); };
                const D2D1_GRADIENT_STOP stops[] = {{0, color(theme.accentLight)}, {1, color(theme.accentDeep)}};
                winrt::com_ptr<ID2D1GradientStopCollection> collection;
                winrt::com_ptr<ID2D1LinearGradientBrush> brush;
                dc->CreateGradientStopCollection(stops, 2, collection.put());
                dc->CreateLinearGradientBrush({{0, 0}, {w, h}}, collection.get(), brush.put());
                dc->FillRoundedRectangle({{0, 0, w, h}, 18, 18}, brush.get());
            }
            winrt::com_ptr<ID2D1SolidColorBrush> tile;
            dc->CreateSolidColorBrush(selected ? D2D1::ColorF(1, 1, 1, 0.16f) : D2D1::ColorF(0x8B5CF6, 0.18f),
                                      tile.put());
            dc->FillRoundedRectangle({{w / 2 - 26, 14 + v, w / 2 + 26, 66 + v}, 15, 15}, tile.get());
            gfx.Text(dc, kIcons[i], {0, 14 + v, w, 52}, Font::IconLarge, selected ? theme.onAccent : theme.accentText,
                     Align::Center);
            gfx.Text(dc, spec.name, {0, 76 + v, w, 24}, Font::BodyStrong, fg, Align::Center);
            gfx.Text(dc, spec.description, {8, 102 + v, w - 16, 18}, Font::Caption, sub, Align::Center);
            if (spec.paramCount) gfx.Text(dc, L"\uE712", {w - 40, 6, 32, 24}, Font::Icon, sub, Align::Center);
        });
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

    void BuildModulator() {
        Layer& layer = tabs[kModulatorTab];
        layer = {Container(), {}};
        const Rect bar{24, 76, 672 + dx, 60};
        Panel(layer.visual, bar);
        Add(layer.visual, Label({48, 82, 300, 26}, L"Modulador de voz", Font::BodyStrong, theme.text));
        modulatorText = MakeCaption(layer.visual, {48, 108, 410 + dx, 20});
        modulatorToggle = MakeToggle(layer.visual, 628 + dx, 95, settings().modulatorOn);
        const auto flip = [this] { host.setModulator(!settings().modulatorOn); };
        layer.items.push_back({{590 + dx, 82, 100, 48}, [flip](float) { flip(); }, {}, {}, {}, [flip](int) { flip(); }});

        // Offered only when the modulator is on and the cable is missing.
        installButton = Container();
        const Rect install{464 + dx, 90, 144, 32};
        auto bg = gfx.Rounded(install.Size(), {0, 0, install.w, install.h}, 11, theme.accent);
        bg.visual.Offset({install.x, install.y, 0});
        Add(installButton, bg.visual);
        Add(installButton, Label(install, L"Instalar VB-CABLE", Font::Body, theme.onAccent, Align::Center));
        installButton.IsVisible(false);
        Add(layer.visual, installButton);
        layer.items.push_back({install, [this](float) {
            if (installButton.IsVisible()) host.installCable();
        }, {}, {}, {}, {}});

        for (int i = 0; i < dsp::kEffectCount; ++i) BuildCard(layer, i);
        Add(layer.visual, Label({26, 456 + dy, 668 + dx, 20},
                                L"Ctrl+Alt+F1…F6 cambia de voz  ·  " + HotkeyName(settings().modulatorHotkey) +
                                    L" activa el modulador",
                                Font::Caption, theme.muted, Align::Center));
    }

    void BuildCard(Layer& layer, int i) {
        Card& card = cards[i];
        card.rect = {kGridX + (i % 3) * (cardW + kGap), kGridY + (i / 3) * (cardH + kGap), cardW, cardH};
        card.scale = 1;
        card.root = gfx.compositor().CreateContainerVisual();
        card.root.Size(card.rect.Size());
        card.root.Offset({card.rect.x, card.rect.y, 0});
        card.root.CenterPoint({cardW / 2, cardH / 2, 0});
        Panel(card.root, {0, 0, cardW, cardH}, 18);
        auto normal = CardFace(i, false);
        card.selected = CardFace(i, true);
        card.selected.Opacity(0);
        Add(card.root, normal);
        Add(card.root, card.selected);
        Add(layer.visual, card.root);

        const bool adjustable = dsp::Spec(i).paramCount > 0;
        Item item;
        item.hit = card.rect;
        item.activate = [this, i, adjustable](float) {
            if (adjustable && params().effect == i) return OpenDetail(i);
            Select(i);
        };
        if (adjustable) item.secondary = [this, i] { OpenDetail(i); };
        layer.items.push_back(item);
        if (adjustable)
            layer.items.push_back({{card.rect.x + cardW - 40, card.rect.y + 4, 36, 30},
                                   [this, i](float) { OpenDetail(i); }, {}, {}, {}, {}});
    }

    void Select(int effect) {
        params().effect = effect;
        host.changed();
    }

    void CollectItems() {
        homeItems = header.items;
        homeItems.insert(homeItems.end(), tabs[tab].items.begin(), tabs[tab].items.end());
    }

    // Crossfade between the two tabs.
    void ShowTab(int next) {
        if (next == tab) return;
        Magnify(-1, -1);
        const auto leaving = tabs[tab].visual;
        tab = next;
        CollectItems();
        hovered = pressed = focused = -1;
        ShowFocus();
        gfx.Move(tabThumb, L"Offset", float3{386 + dx + tab * 130.f, 26, 0}, 320);
        tabs[tab].visual.IsVisible(true);
        gfx.Move(tabs[tab].visual, L"Opacity", 1.f, 260);
        After([&] { gfx.Move(leaving, L"Opacity", 0.f, 200); }, [this, leaving] {
            if (leaving != tabs[tab].visual) leaving.IsVisible(false);
        });
    }

    void RebuildMonitor() {
        const auto old = tabs[kMonitorTab].visual;
        BuildMonitor();
        const auto visual = tabs[kMonitorTab].visual;
        visual.Opacity(tab == kMonitorTab ? 1.f : 0.f);
        visual.IsVisible(tab == kMonitorTab);
        content.Children().InsertAbove(visual, old);
        content.Children().Remove(old);
        CollectItems();
        shownState = -1;
    }

    void Magnify(float x, float y) {
        int nearest = -1;
        float best = 1.001f;
        for (int i = 0; i < dsp::kEffectCount; ++i) {
            Card& card = cards[i];
            float target = 1;
            if (x >= 0 && tab == kModulatorTab) {
                const float d = std::hypot(x - card.rect.x - cardW / 2, y - card.rect.y - cardH / 2);
                const float k = std::max(0.f, 1 - d / (220 + dx / 3));
                target = 1 + 24 / cardW * k * k;  // the same growth in pixels at any card size
            }
            if (target > best) best = target, nearest = i;
            if (std::fabs(target - card.scale) > 0.003f || (target == 1 && card.scale != 1)) {
                card.scale = target;
                gfx.Spring(card.root, target);
            }
        }
        if (nearest >= 0) {
            const auto layer = tabs[kModulatorTab].visual;
            layer.Children().Remove(cards[nearest].root);
            Add(layer, cards[nearest].root);
        }
    }

    // ---- overlays -------------------------------------------------------

    float BlurRadius() {
        return settings().blur && transparency && !batterySaver ? settings().blurRadius : 0.f;
    }
    Color TintColor() {
        const bool glass = settings().blur && transparency && !batterySaver;
        return WithAlpha(theme.base, glass ? settings().tint / 100 : 0.97f);
    }

    void CreateOverlay(Page which) {
        RemoveOverlay();
        Magnify(-1, -1);
        page = which;
        hovered = pressed = focused = -1;
        ShowFocus();
        overlay = {Container(), {}};
        blur = nullptr;
        if (transparency && !batterySaver) {
            blur = gfx.Blur({kWidth, kHeight}, 0);  // sized by CoverWindow()
            Add(overlay.visual, blur);
            gfx.Move(blur.Brush().Properties(), L"Blur.BlurAmount", BlurRadius(), 280);
        }
        tint = gfx.compositor().CreateSpriteVisual();
        tint.Size({kWidth, kHeight});
        tint.Brush(gfx.compositor().CreateColorBrush(TintColor()));
        Add(overlay.visual, tint);
        Place(overlay.visual);
        CoverWindow();
        overlay.visual.Opacity(0);
        root.Children().InsertBelow(overlay.visual, ringLayer);
        gfx.Move(overlay.visual, L"Opacity", 1.f, 220);
    }

    void RemoveOverlay() {
        CancelCapture();
        KillTimer(hwnd, kInfoTimer);
        if (overlay.visual) root.Children().Remove(overlay.visual);
        blur = tint = nullptr;
        overlay = {};
        for (auto& card : cards)
            if (card.root) card.root.IsVisible(true);
    }

    void BackButton(const wchar_t* title) {
        Button(overlay, {24, 18, 36, 36}, L"\uE72B", [this] { Back(); }, false, Font::Icon);
        Add(overlay.visual, Label({72, 18, 400, 36}, title, Font::Title, theme.text));
    }

    void OpenDetail(int i) {
        const Card& card = cards[i];
        const float s = card.scale;
        const Rect from{card.rect.x - cardW * (s - 1) / 2, card.rect.y - cardH * (s - 1) / 2, cardW * s, cardH * s};
        Select(i);
        CreateOverlay(Page::Detail);
        detail = i;
        const auto& spec = dsp::Spec(i);

        // Shared elements: the card's surface, icon and texts travel to the header.
        hero = gfx.Rounded({kWidth + dx, kHeight + dy}, from, 18, theme.accent);
        gfx.Gradient(hero, theme.accentLight, theme.accentDeep);
        Add(overlay.visual, hero.visual);
        const float cx = card.rect.x + cardW / 2, v = (cardH - 136) / 2;
        heroIcon = IconTile({cx - 26, card.rect.y + 14 + v, 52, 52}, i, theme.onAccent, {40, 255, 255, 255});
        heroIcon.CenterPoint({26, 26, 0});
        heroTitle = Label({card.rect.x, card.rect.y + 76 + v, cardW, 24}, spec.name, Font::BodyStrong, theme.onAccent,
                          Align::Center, 1.25f);
        heroTitle.CenterPoint({cardW / 2, 12, 0});
        heroText = Label({card.rect.x, card.rect.y + 102 + v, cardW, 18}, spec.description, Font::Caption,
                         WithAlpha(theme.onAccent, 0.85f), Align::Center);
        Add(overlay.visual, heroIcon);
        Add(overlay.visual, heroTitle);
        Add(overlay.visual, heroText);
        card.root.IsVisible(false);
        // The hero is part of the overlay, so the overlay itself must not fade it in from nothing.
        overlay.visual.StopAnimation(L"Opacity");
        overlay.visual.Opacity(1);
        tint.Opacity(0);
        gfx.Move(tint, L"Opacity", 1.f, 260);

        const Rect to = heroRect();
        const float middle = to.x + to.w / 2;
        gfx.Move(hero.geometry, L"Offset", to.Pos(), 320);
        gfx.Move(hero.geometry, L"Size", to.Size(), 320);
        gfx.Move(heroIcon, L"Offset", float3{middle - 26, to.y + 14, 0}, 320);
        gfx.Move(heroIcon, L"Scale", float3{1.2f, 1.2f, 1}, 320);
        gfx.Move(heroTitle, L"Offset", float3{middle - cardW / 2, to.y + 76, 0}, 320);
        gfx.Move(heroTitle, L"Scale", float3{1.25f, 1.25f, 1}, 320);
        gfx.Move(heroText, L"Offset", float3{middle - cardW / 2, to.y + 102, 0}, 320);

        BackButton(L"Ajustar voz");
        for (int p = 0; p < spec.paramCount; ++p) {
            const auto& param = spec.params[p];
            auto& value = params().value[i][p];
            SliderRow(overlay, 236 + p * 64.f, 48, param.name, param.unit, param.min, param.max, param.step,
                      [&value] { return value.load(); }, [&value](float v) { value = v; });
        }
    }

    Hotkey& HotkeyOf(int which) { return which == 1 ? settings().monitorHotkey : settings().modulatorHotkey; }

    void HotkeyRow(float y, const wchar_t* name, int which) {
        Add(overlay.visual, Label({48, y, 240, 36}, name, Font::Body, theme.text));
        const Rect box{300, y + 2, 372 + dx, 32};
        Panel(overlay.visual, box, 9);
        Caption& caption = captureText[which - 1];
        caption = MakeCaption(overlay.visual, box);
        SetCaption(caption, HotkeyName(HotkeyOf(which)), theme.text, Font::Body, Align::Center);
        overlay.items.push_back({box, [this, which](float) {
            CancelCapture();
            capturing = which;
            host.captureHotkey(true);
            SetCaption(captureText[which - 1], L"Pulsa la combinación (Esc cancela)", theme.accentText, Font::Body,
                       Align::Center);
        }, {}, {}, {}, {}});
    }

    void CancelCapture() {
        if (!capturing) return;
        SetCaption(captureText[capturing - 1], HotkeyName(HotkeyOf(capturing)), theme.text, Font::Body, Align::Center);
        capturing = 0;
        host.captureHotkey(false);
    }

    void Capture(WPARAM key) {
        if (key == VK_CONTROL || key == VK_SHIFT || key == VK_MENU || key == VK_LWIN || key == VK_RWIN) return;
        if (key == VK_ESCAPE) return CancelCapture();
        UINT modifiers = 0;
        if (GetKeyState(VK_CONTROL) < 0) modifiers |= MOD_CONTROL;
        if (GetKeyState(VK_MENU) < 0) modifiers |= MOD_ALT;
        if (GetKeyState(VK_SHIFT) < 0) modifiers |= MOD_SHIFT;
        if (GetKeyState(VK_LWIN) < 0 || GetKeyState(VK_RWIN) < 0) modifiers |= MOD_WIN;
        // A plain letter would be swallowed everywhere else.
        if (!(modifiers & (MOD_CONTROL | MOD_ALT | MOD_WIN)) && !(key >= VK_F1 && key <= VK_F24)) return;
        HotkeyOf(capturing) = {modifiers, static_cast<UINT>(key)};
        CancelCapture();
        host.changed();
        RebuildMonitor();
    }

    void OpenSettings() {
        CreateOverlay(Page::Settings);
        BackButton(L"Ajustes");
        Settings& s = settings();
        Panel(overlay.visual, {24, 58, 672 + dx, 198});
        Panel(overlay.visual, {24, 262, 672 + dx, 156});

        SelectorRow(overlay, 62, L"Latencia", {L"Automática (recomendada)", L"Mínima", L"Equilibrada",
                                               L"Máxima estabilidad"},
                    static_cast<int>(s.latency), [this](int i) {
                        settings().latency = static_cast<audio::Latency>(i);
                        host.applyAudio();
                    });
        HotkeyRow(100, L"Atajo de monitorización", 1);
        HotkeyRow(138, L"Atajo del modulador", 2);
        ToggleRow(overlay, 176, L"Puerta de ruido del modulador", [this] { return params().gate.load(); },
                  [this](bool on) { params().gate = on; });
        SliderRow(overlay, 214, 36, L"Umbral de la puerta", L"dB", -70, -20, 1,
                  [this] { return params().gateDb.load(); }, [this](float v) { params().gateDb = v; });

        const auto glass = [this] {
            if (blur) gfx.Move(blur.Brush().Properties(), L"Blur.BlurAmount", BlurRadius(), 120);
            gfx.Recolor(tint.Brush().as<wuc::CompositionColorBrush>(), TintColor(), 120);
            UpdateFrost();
        };
        ToggleRow(overlay, 264, L"Desenfoque", [&s] { return s.blur; }, [&s, glass](bool on) {
            s.blur = on;
            glass();
        });
        SliderRow(overlay, 302, 36, L"Intensidad", L"px", 0, 60, 2, [&s] { return s.blurRadius; },
                  [&s, glass](float v) {
                      s.blurRadius = v;
                      glass();
                  });
        SliderRow(overlay, 340, 36, L"Tinte", L"%", 0, 100, 5, [&s] { return s.tint; }, [&s, glass](float v) {
            s.tint = v;
            glass();
        });
        SelectorRow(overlay, 378, L"Fondo de la ventana", {L"Aura", L"Mica", L"Acrílico"},
                    static_cast<int>(s.backdrop), [this](int i) {
                        settings().backdrop = static_cast<Backdrop>(i);
                        ApplyBackdrop();
                    });

        Button(overlay, {24, 426, 200, 32}, L"Información de audio", [this] { OpenInfo(); });
        if (!host.hotkeyWarning.empty())
            Add(overlay.visual, Label({236, 432, 460 + dx, 20}, host.hotkeyWarning, Font::Caption, theme.warning));
        const Rect credit{48, 466 + dy, 624 + dx, 24};
        Add(overlay.visual, Label(credit, L"Audio virtual: VB-CABLE de VB-Audio (www.vb-cable.com), donationware: dona aquí",
                                  Font::Caption, theme.muted, Align::Center));
        overlay.items.push_back({credit, [this](float) {
            ShellExecuteW(hwnd, L"open", L"https://vb-cable.com", nullptr, nullptr, SW_SHOWNORMAL);
        }, {}, {}, {}, {}});
    }

    void OpenInfo() {
        CreateOverlay(Page::Info);
        BackButton(L"Información de audio");
        Panel(overlay.visual, {24, 68, 672 + dx, 300});
        for (int i = 0; i < 8; ++i) info[i] = MakeCaption(overlay.visual, {48, 82 + i * 34.f, 624 + dx, 26});
        Add(overlay.visual, Label({48, 384, 624 + dx, 22},
                                  L"Según las marcas de tiempo de Windows. No está medida: faltan conversores,",
                                  Font::Caption, theme.muted));
        Add(overlay.visual, Label({48, 406, 624 + dx, 22}, L"radio inalámbrica y el procesado del propio dispositivo.",
                                  Font::Caption, theme.muted));
        UpdateInfo();
        SetTimer(hwnd, kInfoTimer, 500, nullptr);
    }

    void UpdateInfo() {
        const auto& s = host.engine.stats();
        const uint32_t rate = s.captureRate;
        wchar_t line[8][200] = {};
        if (!host.engine.running() || !rate) {
            if (host.hardwareSidetone) {
                swprintf_s(line[0], L"Te oyes por el sidetone de tus cascos: el audio no pasa por el PC.");
                swprintf_s(line[1], L"Abriendo el micrófono…");
            } else {
                swprintf_s(line[0], L"Audio detenido: activa la monitorización o el modulador.");
            }
        } else {
            const auto ms = [](uint32_t frames, uint32_t hz) { return hz ? frames * 1000.0 / hz : 0.0; };
            swprintf_s(line[0], L"Micrófono: %u Hz, %u canales · periodo %.1f ms (%u muestras), búfer %u", rate,
                       s.captureChannels.load(), ms(s.capturePeriod, rate), s.capturePeriod.load(),
                       s.captureBuffer.load());
            swprintf_s(line[1], L"Modo: %s%s · cortes de captura: %u",
                       s.lowLatency ? L"IAudioClient3 compartido" : L"compartido estándar", s.raw ? L", sin procesado" : L"",
                       s.glitches.load());
            const auto output = [&](wchar_t* a, wchar_t* b, const wchar_t* name, audio::OutputState state,
                                    audio::OutputStats const& o) {
                if (state != audio::OutputState::Running) {
                    swprintf_s(a, 200, L"%s: inactiva", name);
                    return;
                }
                swprintf_s(a, 200, L"%s: %u Hz, %u canales · periodo %.1f ms, búfer %.1f ms, en cola %.1f ms", name,
                           o.rate.load(), o.channels.load(), ms(o.period, o.rate), ms(o.buffer, o.rate),
                           ms(o.queued, o.rate));
                swprintf_s(b, 200, L"    vaciados %u · descartes %u", o.underruns.load(), o.overruns.load());
            };
            output(line[2], line[3], L"Auriculares", host.engine.monitorState(), s.monitor);
            output(line[4], line[5], L"VB-CABLE", host.engine.cableState(), s.cable);
            if (host.hardwareSidetone)
                swprintf_s(line[2], L"Auriculares: sidetone de los cascos (la voz no pasa por el PC)");
            if (host.engine.monitorState() == audio::OutputState::Running)
                swprintf_s(line[6], L"Latencia del monitor en Windows: al menos %.0f ms (captura %.0f + salida %.0f)",
                           (s.captureDelayUs + s.monitor.deviceDelayUs) / 1000.0, s.captureDelayUs / 1000.0,
                           s.monitor.deviceDelayUs / 1000.0);
        }
        for (int i = 0; i < 8; ++i) SetCaption(info[i], line[i], theme.text);
    }

    void OpenConfirm(std::wstring const& device) {
        CreateOverlay(Page::Confirm);
        const float cx = dx / 2, cy = dy / 2;
        Panel(overlay.visual, {96 + cx, 132 + cy, 528, 232}, 22);
        Add(overlay.visual, Label({120 + cx, 154 + cy, 480, 34}, L"¿Seguro que son auriculares?", Font::Title,
                                  theme.text, Align::Center));
        Add(overlay.visual, Label({120 + cx, 200 + cy, 480, 22}, device, Font::Body, theme.accentText, Align::Center));
        Add(overlay.visual, Label({120 + cx, 232 + cy, 480, 20}, L"Si son altavoces, el micrófono volverá a captar tu voz",
                                  Font::Caption, theme.muted, Align::Center));
        Add(overlay.visual, Label({120 + cx, 252 + cy, 480, 20}, L"y se producirá un pitido (acople).", Font::Caption,
                                  theme.muted, Align::Center));
        Button(overlay, {144 + cx, 300 + cy, 200, 38}, L"Cancelar", [this] { Back(); }, true);
        Button(overlay, {376 + cx, 300 + cy, 200, 38}, L"Activar igualmente", [this] {
            Back();
            host.confirmSpeakers();
        });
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
        CancelCapture();
        KillTimer(hwnd, kInfoTimer);
        page = Page::Home;
        hovered = pressed = focused = -1;
        ShowFocus();
        const auto closing = overlay.visual;
        After([&] {
            if (blur) gfx.Move(blur.Brush().Properties(), L"Blur.BlurAmount", 0.f, 260);
            if (!shared) return gfx.Move(closing, L"Opacity", 0.f, 220);
            const Rect to = cards[detail].rect;
            gfx.Move(hero.geometry, L"Offset", to.Pos(), 300);
            gfx.Move(hero.geometry, L"Size", to.Size(), 300);
            const float v = (cardH - 136) / 2;
            gfx.Move(heroIcon, L"Offset", float3{to.x + cardW / 2 - 26, to.y + 14 + v, 0}, 300);
            gfx.Move(heroIcon, L"Scale", float3{1, 1, 1}, 300);
            gfx.Move(heroTitle, L"Offset", float3{to.x, to.y + 76 + v, 0}, 300);
            gfx.Move(heroTitle, L"Scale", float3{1, 1, 1}, 300);
            gfx.Move(heroText, L"Offset", float3{to.x, to.y + 102 + v, 0}, 300);
            // Everything except the travelling elements fades out.
            for (auto const& child : overlay.visual.Children())
                if (child != hero.visual && child != heroIcon && child != heroTitle && child != heroText &&
                    child != blur)
                    gfx.Move(child, L"Opacity", 0.f, 180);
        }, [this, closing] {
            if (overlay.visual == closing && page == Page::Home) RemoveOverlay();
        });
    }

    // ---- state ------------------------------------------------------------

    void Refresh() {
        if (page == Page::Home && DeviceSignature() != devices) RebuildMonitor();

        const Settings& s = settings();
        const auto status = host.engine.status();
        const auto monitorState = host.engine.monitorState();
        const auto cableState = host.engine.cableState();
        const int state = params().effect | s.monitorOn << 4 | s.modulatorOn << 5 | static_cast<int>(status) << 6 |
                          static_cast<int>(monitorState) << 10 | static_cast<int>(cableState) << 13 |
                          host.hardwareSidetone << 16 | host.wrongMic << 17;
        if (state == shownState) return;
        // The "what do you hear" row depends on the modulator.
        if (shownState >= 0 && s.modulatorOn != ((shownState >> 5 & 1) != 0) && page == Page::Home) {
            RebuildMonitor();
        }
        shownState = state;

        SetToggle(monitorToggle, s.monitorOn);
        SetToggle(modulatorToggle, s.modulatorOn);
        gfx.Move(monitorGlow, L"Opacity", s.monitorOn ? 1.f : 0.f, 260);
        for (int i = 0; i < dsp::kEffectCount; ++i)
            gfx.Move(cards[i].selected, L"Opacity", i == params().effect ? (s.modulatorOn ? 1.f : 0.4f) : 0.f, 200);

        const wchar_t* problem = status == audio::Status::NoMic       ? L"No se ha encontrado ningún micrófono"
                                 : status == audio::Status::MicDenied ? L"Windows bloquea el micrófono (Privacidad > Micrófono)"
                                 : status == audio::Status::Failed    ? L"Error de audio. Reintentando…"
                                                                      : nullptr;
        if (!s.monitorOn)
            SetCaption(monitorText, L"Desactivada. Actívala para oírte en los auriculares.", theme.muted);
        else if (problem)
            SetCaption(monitorText, problem, theme.warning);
        else if (host.hardwareSidetone)
            SetCaption(monitorText, L"Activa: sidetone de tus cascos, sin retardo.", theme.text);
        else if (monitorState == audio::OutputState::Failed)
            SetCaption(monitorText, L"No se puede usar la salida elegida. Reintentando…", theme.warning);
        else if (monitorState == audio::OutputState::Running && host.wrongMic)
            SetCaption(monitorText, L"Con retardo. Para oírte sin él, elige el micrófono de tus cascos.", theme.warning);
        else if (monitorState == audio::OutputState::Running)
            SetCaption(monitorText, L"Activa: estás escuchando tu voz.", theme.text);
        else
            SetCaption(monitorText, L"Iniciando…", theme.muted);

        const bool missing = s.modulatorOn && cableState == audio::OutputState::Missing;
        installButton.IsVisible(missing);
        if (!s.modulatorOn)
            SetCaption(modulatorText, L"Desactivado. Envía tu voz con efectos a Discord y juegos.", theme.muted);
        else if (problem)
            SetCaption(modulatorText, problem, theme.warning);
        else if (missing)
            SetCaption(modulatorText, L"Para usarlo en Discord falta VB-CABLE.", theme.warning);
        else if (cableState == audio::OutputState::Running)
            SetCaption(modulatorText, L"En marcha: elige «CABLE Output» como micrófono en Discord.", theme.text);
        else
            SetCaption(modulatorText, L"Iniciando…", theme.muted);

        UpdateMeterTimer();
    }

    // The meter is the only thing that polls, and only while there is audio to show.
    void UpdateMeterTimer() {
        const bool wanted = host.engine.running() && !IsIconic(hwnd);
        if (wanted == metering) return;
        metering = wanted;
        if (wanted) {
            SetTimer(hwnd, kMeterTimer, 33, nullptr);
        } else {
            KillTimer(hwnd, kMeterTimer);
            level = 0;
            shownLevel = 0;
            meter.Scale({0, 1, 1});
        }
    }

    void ApplyBackdrop() {
        const bool glass = transparency && settings().backdrop != Backdrop::Aura;
        const DWORD type = !glass ? 1 : settings().backdrop == Backdrop::Mica ? 2 : 3;
        const BOOL dark = theme.dark;
        DwmSetWindowAttribute(hwnd, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof dark);
        DwmSetWindowAttribute(hwnd, DWMWA_SYSTEMBACKDROP_TYPE, &type, sizeof type);
        const COLORREF caption = glass ? DWMWA_COLOR_DEFAULT : RGB(theme.base.R, theme.base.G, theme.base.B);
        DwmSetWindowAttribute(hwnd, DWMWA_CAPTION_COLOR, &caption, sizeof caption);
        background.Brush(gfx.compositor().CreateColorBrush(glass ? WithAlpha(theme.base, 0.35f) : theme.base));
    }

    void Meter() {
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
        if (page == Page::Home && tab == kModulatorTab && r.w == cardW) {
            // Follow the magnified card: Magnify() has already chosen its scale.
            for (const Card& card : cards)
                if (card.rect.x == r.x && card.rect.y == r.y) {
                    const float grownX = r.w * (card.scale - 1) / 2, grownY = r.h * (card.scale - 1) / 2;
                    r = {r.x - grownX, r.y - grownY, r.w + 2 * grownX, r.h + 2 * grownY};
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
            if (r.w == cardW) Magnify(r.x + r.w / 2, r.y + r.h / 2);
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

    // ---- window frame ------------------------------------------------------

    static int CaptionIndex(int code) {
        return code == HTMINBUTTON ? 0 : code == HTMAXBUTTON ? 1 : code == HTCLOSE ? 2 : -1;
    }

    LRESULT NcHitTest(POINT at) {
        ScreenToClient(hwnd, &at);
        RECT client{};
        GetClientRect(hwnd, &client);
        const float dpi = GetDpiForWindow(hwnd) / 96.f;
        if (!IsZoomed(hwnd)) {
            const int edge = static_cast<int>(6 * dpi);
            const bool left = at.x < edge, right = at.x >= client.right - edge;
            const bool top = at.y < edge, bottom = at.y >= client.bottom - edge;
            if (top) return left ? HTTOPLEFT : right ? HTTOPRIGHT : HTTOP;
            if (bottom) return left ? HTBOTTOMLEFT : right ? HTBOTTOMRIGHT : HTBOTTOM;
            if (left) return HTLEFT;
            if (right) return HTRIGHT;
        }
        if (at.y >= kTitleBar * dpi) return HTCLIENT;
        const int fromRight = static_cast<int>((client.right - at.x) / (kCaptionW * dpi));
        return fromRight == 0 ? HTCLOSE : fromRight == 1 ? HTMAXBUTTON : fromRight == 2 ? HTMINBUTTON : HTCAPTION;
    }

    void BuildTitleBar() {
        const float dpi = GetDpiForWindow(hwnd) / 96.f;
        gfx.SetScale(dpi);
        titleBar = gfx.compositor().CreateContainerVisual();
        titleBar.Scale({dpi, dpi, 1});
        const wchar_t* glyphs[] = {L"\uE921", IsZoomed(hwnd) ? L"\uE923" : L"\uE922", L"\uE8BB"};
        for (int i = 0; i < 3; ++i) {
            captionHover[i] = gfx.compositor().CreateSpriteVisual();
            captionHover[i].Size({kCaptionW, kTitleBar});
            captionHover[i].Brush(gfx.compositor().CreateColorBrush(i == 2 ? Color{255, 196, 43, 28} : theme.track));
            captionHover[i].Opacity(0);
            captionGlyph[i] = Label({0, 0, kCaptionW, kTitleBar}, glyphs[i], Font::Chrome, theme.text, Align::Center);
            Add(titleBar, captionHover[i]);
            Add(titleBar, captionGlyph[i]);
        }
    }

    void HoverCaption(int code) {
        const int hot = CaptionIndex(code);
        for (int i = 0; i < 3; ++i)
            if (captionHover[i]) gfx.Move(captionHover[i], L"Opacity", i == hot ? 1.f : 0.f, 120);
    }

    // Centres the page below the title bar, at the monitor's native scale.
    void Layout() {
        RECT client{};
        GetClientRect(hwnd, &client);
        const float w = static_cast<float>(client.right), h = static_cast<float>(client.bottom);
        if (w <= 0 || h <= 0) return;
        const float dpi = GetDpiForWindow(hwnd) / 96.f;
        const float top = kTitleBar * dpi;
        contentScale = dpi;
        offsetX = std::floor((w - (kWidth + dx) * dpi) / 2);
        offsetY = std::floor(top + std::max(0.f, (h - top - (kHeight + dy) * dpi) / 2));

        background.Size({w, h});
        glows.Scale({w / kWidth, h / kHeight, 1});
        for (auto const& layer : {content, ringLayer, overlay.visual})
            if (layer) Place(layer);
        for (int i = 0; i < 3; ++i) {
            const float x = w / dpi - (3 - i) * kCaptionW;
            captionHover[i].Offset({x, 0, 0});
            captionGlyph[i].Offset({x, 0, 0});
        }
        CoverWindow();
    }

    void Place(wuc::ContainerVisual const& layer) {
        layer.Offset({offsetX, offsetY, 0});
        layer.Scale({contentScale, contentScale, 1});
    }

    // The overlay's blur and tint live inside the scaled layer but must reach every window edge.
    void CoverWindow() {
        RECT client{};
        GetClientRect(hwnd, &client);
        const float3 origin{-offsetX / contentScale, -offsetY / contentScale, 0};
        const float2 size{client.right / contentScale, client.bottom / contentScale};
        for (auto const& sprite : {blur, tint})
            if (sprite) {
                sprite.Offset(origin);
                sprite.Size(size);
            }
    }

    void Resized() {
        RECT client{};
        GetClientRect(hwnd, &client);
        const uint64_t size = static_cast<uint64_t>(client.right) << 32 | static_cast<uint32_t>(client.bottom);
        if (size == builtSize || client.right <= 0) return;
        const Page was = page;
        Build();
        if (was == Page::Settings) OpenSettings();
        if (was == Page::Info) OpenInfo();
    }

    LRESULT Message(UINT message, WPARAM wParam, LPARAM lParam) {
        const float x = (GET_X_LPARAM(lParam) - offsetX) / gfx.scale();
        const float y = (GET_Y_LPARAM(lParam) - offsetY) / gfx.scale();
        const auto valid = [this](int i) { return i >= 0 && i < static_cast<int>(items().size()); };
        switch (message) {
            case WM_MOUSEMOVE: {
                if (!tracking) {
                    TRACKMOUSEEVENT track{sizeof track, TME_LEAVE, hwnd, 0};
                    tracking = TrackMouseEvent(&track) != FALSE;
                }
                if (valid(pressed) && items()[pressed].drag) {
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
                CancelCapture();
                pressed = HitTest(x, y);
                SetCapture(hwnd);
                if (valid(pressed) && items()[pressed].drag) items()[pressed].drag(x - items()[pressed].hit.x);
                return 0;
            case WM_LBUTTONUP: {
                const int down = pressed;
                pressed = -1;
                ReleaseCapture();
                if (!valid(down)) return 0;
                if (items()[down].release) {
                    auto action = items()[down].release;
                    action();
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
            case WM_KEYDOWN:
                if (capturing) Capture(wParam);
                else Key(wParam);
                return 0;
            case WM_SYSKEYDOWN:
                if (capturing) {
                    Capture(wParam);
                    return 0;
                }
                if (wParam == VK_F4) {
                    host.exit();
                    return 0;
                }
                break;
            case WM_TIMER:
                if (wParam == kMeterTimer) Meter();
                if (wParam == kInfoTimer && page == Page::Info) UpdateInfo();
                return 0;
            case WM_SIZE:
                if (wParam == SIZE_MINIMIZED) {
                    host.minimized();
                    return 0;
                }
                wasMaximized = wParam == SIZE_MAXIMIZED;
                // Follow the drag cheaply; redraw crisp surfaces once the size settles.
                if (sizing) Layout();
                else Resized();
                return 0;
            case WM_ENTERSIZEMOVE: sizing = true; return 0;
            case WM_EXITSIZEMOVE:
                sizing = false;
                Resized();
                return 0;
            case WM_GETMINMAXINFO: {
                auto info_ = reinterpret_cast<MINMAXINFO*>(lParam);
                const UINT dpi = GetDpiForWindow(hwnd);
                info_->ptMinTrackSize = {MulDiv(static_cast<int>(kWidth), dpi, 96),
                                         MulDiv(static_cast<int>(kHeight + kTitleBar), dpi, 96)};
                return 0;
            }
            case WM_NCHITTEST: return NcHitTest({GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)});
            case WM_NCMOUSEMOVE: {
                HoverCaption(static_cast<int>(wParam));
                if (page == Page::Home) Magnify(-1, -1);
                TRACKMOUSEEVENT track{sizeof track, TME_LEAVE | TME_NONCLIENT, hwnd, 0};
                TrackMouseEvent(&track);
                break;
            }
            case WM_NCMOUSELEAVE: HoverCaption(0); return 0;
            case WM_NCLBUTTONDOWN:
            case WM_NCLBUTTONDBLCLK:
                if (CaptionIndex(static_cast<int>(wParam)) >= 0) {
                    captionPressed = static_cast<int>(wParam);
                    return 0;
                }
                break;
            case WM_NCLBUTTONUP:
                if (CaptionIndex(static_cast<int>(wParam)) >= 0) {
                    const bool same = captionPressed == static_cast<int>(wParam);
                    captionPressed = 0;
                    if (!same) return 0;
                    if (wParam == HTMINBUTTON) ShowWindow(hwnd, SW_MINIMIZE);
                    if (wParam == HTMAXBUTTON) {
                        ShowWindow(hwnd, IsZoomed(hwnd) ? SW_RESTORE : SW_MAXIMIZE);
                    }
                    if (wParam == HTCLOSE) host.exit();
                    return 0;
                }
                break;
            case WM_KILLFOCUS: CancelCapture(); return 0;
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
            case WM_CLOSE: host.exit(); return 0;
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
        if (self && message == WM_NCCALCSIZE && wParam) {
            // A maximized window overhangs the monitor by its frame: pull the client back in.
            if (IsZoomed(hwnd)) {
                auto& rect = reinterpret_cast<NCCALCSIZE_PARAMS*>(lParam)->rgrc[0];
                const UINT dpi = GetDpiForWindow(hwnd);
                const int frame = GetSystemMetricsForDpi(SM_CXFRAME, dpi) + GetSystemMetricsForDpi(SM_CXPADDEDBORDER, dpi);
                InflateRect(&rect, -frame, -frame);
            }
            return 0;
        }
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

    // A caption-less frame: WM_NCCALCSIZE gives us the whole window. No WS_SYSMENU, so DWM does
    // not draw its own buttons over ours.
    constexpr DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_THICKFRAME | WS_MINIMIZEBOX | WS_MAXIMIZEBOX;
    constexpr DWORD extended = WS_EX_NOREDIRECTIONBITMAP;
    POINT cursor{};
    GetCursorPos(&cursor);
    MONITORINFO monitor{sizeof monitor};
    GetMonitorInfoW(MonitorFromPoint(cursor, MONITOR_DEFAULTTOPRIMARY), &monitor);
    const RECT work = monitor.rcWork;

    CreateWindowExW(extended, kClass, L"Sonaris", style, work.left, work.top, 100, 100, nullptr, nullptr, instance,
                    impl_.get());
    const UINT dpi = GetDpiForWindow(impl_->hwnd);
    const int w = MulDiv(static_cast<int>(kWidth), dpi, 96);
    const int h = MulDiv(static_cast<int>(kHeight + kTitleBar), dpi, 96);
    SetWindowPos(impl_->hwnd, nullptr, (work.left + work.right - w) / 2, (work.top + work.bottom - h) / 2, w, h,
                 SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
    const MARGINS margins{-1, -1, -1, -1};
    DwmExtendFrameIntoClientArea(impl_->hwnd, &margins);
    const DWM_WINDOW_CORNER_PREFERENCE corners = DWMWCP_ROUND;
    DwmSetWindowAttribute(impl_->hwnd, DWMWA_WINDOW_CORNER_PREFERENCE, &corners, sizeof corners);

    impl_->gfx.Attach(impl_->hwnd, dpi / 96.f);
    impl_->Build();
    if (Impl::wasMaximized) ShowWindow(impl_->hwnd, SW_MAXIMIZE);
}

Window::~Window() {
    impl_->CancelCapture();
    impl_->alive.reset();
    impl_->root = nullptr;
    DestroyWindow(impl_->hwnd);
}

void Window::Show() {
    ShowWindow(impl_->hwnd, IsIconic(impl_->hwnd) ? SW_RESTORE : SW_SHOW);
    SetForegroundWindow(impl_->hwnd);
}

void Window::Refresh() { impl_->Refresh(); }

void Window::AskSpeakers(std::wstring const& device) { impl_->OpenConfirm(device); }

}  // namespace sonaris::ui
