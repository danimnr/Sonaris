#pragma once
#include <unknwn.h>
#include <windows.h>

#include <d2d1_1.h>
#include <dwrite.h>
#include <winrt/Windows.Foundation.Numerics.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Graphics.DirectX.h>
#include <winrt/Windows.UI.Composition.Desktop.h>
#include <winrt/Windows.UI.Composition.h>
#include <winrt/Windows.UI.h>

#include <chrono>
#include <functional>
#include <string>

namespace sonaris::ui {

namespace wuc = winrt::Windows::UI::Composition;
using winrt::Windows::Foundation::Numerics::float2;
using winrt::Windows::Foundation::Numerics::float3;
using Color = winrt::Windows::UI::Color;

struct Rect {
    float x = 0, y = 0, w = 0, h = 0;
    bool Contains(float px, float py) const { return px >= x && px < x + w && py >= y && py < y + h; }
    float2 Pos() const { return {x, y}; }
    float2 Size() const { return {w, h}; }
};

enum class Font { Title, Body, BodyStrong, Caption, Icon, IconLarge, Section, Chrome };
enum class Align { Left, Center, Right };

// Text and images drawn once onto composition surfaces; everything that moves is a visual.
class Gfx {
public:
    // Creates the compositor and its desktop target for `window`.
    void Attach(HWND window, float scale);
    wuc::Compositor const& compositor() const { return compositor_; }
    void SetRoot(wuc::Visual const& root) { target_.Root(root); }
    float scale() const { return scale_; }
    bool animations = true;

    using Painter = std::function<void(ID2D1DeviceContext*)>;
    // `oversample` keeps content crisp when its visual is magnified.
    wuc::SpriteVisual Surface(float2 size, Painter const& paint, float oversample = 1.f);
    void Repaint(wuc::SpriteVisual const& visual, Painter const& paint);

    void Text(ID2D1DeviceContext* dc, std::wstring const& text, Rect box, Font font, Color color,
              Align align = Align::Left);
    void Image(ID2D1DeviceContext* dc, int resource, Rect box);

    // Retained shape: rounded rectangle whose size, corner and colors can be animated.
    struct Shape {
        wuc::ShapeVisual visual{nullptr};
        wuc::CompositionRoundedRectangleGeometry geometry{nullptr};
        wuc::CompositionSpriteShape sprite{nullptr};
        wuc::CompositionColorBrush fill{nullptr}, stroke{nullptr};
    };
    Shape Rounded(float2 canvas, Rect rect, float radius, Color fill, Color stroke = {0, 0, 0, 0},
                  float thickness = 1);
    void Gradient(Shape const& shape, Color from, Color to);
    // Soft radial halo, the ambient light behind the content.
    wuc::SpriteVisual Glow(Rect area, Color color);
    void Bounce(wuc::CompositionObject const& target, std::wstring_view property, float3 value, int ms);
    void SetScale(float scale) { scale_ = scale; }

    // Gaussian blur of whatever is behind the visual inside the window.
    wuc::CompositionEffectBrush BlurBrush(float radius);
    wuc::SpriteVisual Blur(float2 size, float radius);

    void Move(wuc::CompositionObject const& target, std::wstring_view property, float value, int ms);
    void Move(wuc::CompositionObject const& target, std::wstring_view property, float2 value, int ms);
    void Move(wuc::CompositionObject const& target, std::wstring_view property, float3 value, int ms);
    void Recolor(wuc::CompositionColorBrush const& brush, Color color, int ms = 180);
    void Spring(wuc::Visual const& visual, float scale);

private:
    std::chrono::milliseconds Duration(int ms) const { return std::chrono::milliseconds(animations ? ms : 1); }
    wuc::CompositionEasingFunction Ease();
    IDWriteTextFormat* Format(Font font, Align align);

    wuc::Compositor compositor_{nullptr};
    wuc::Desktop::DesktopWindowTarget target_{nullptr};
    wuc::CompositionGraphicsDevice device_{nullptr};
    winrt::com_ptr<IDWriteFactory> dwrite_;
    winrt::com_ptr<IDWriteTextFormat> formats_[8][3];
    float scale_ = 1;
};

}  // namespace sonaris::ui
