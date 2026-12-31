#include "gfx.h"

#include <d2d1effects.h>
#include <d3d11.h>
#include <windows.graphics.effects.interop.h>
#include <windows.ui.composition.interop.h>
#include <wincodec.h>
#include <winrt/Windows.Graphics.Effects.h>

namespace sonaris::ui {
namespace {

namespace wge = winrt::Windows::Graphics::Effects;
namespace abi_effects = ABI::Windows::Graphics::Effects;
using winrt::Windows::Foundation::PropertyValue;

// Composition describes effects through this D2D interop interface; no Win2D needed.
struct GaussianBlur
    : winrt::implements<GaussianBlur, wge::IGraphicsEffect, wge::IGraphicsEffectSource,
                        abi_effects::IGraphicsEffectD2D1Interop> {
    winrt::hstring name = L"Blur";
    wge::IGraphicsEffectSource source = wuc::CompositionEffectSourceParameter(L"source");

    winrt::hstring Name() const { return name; }
    void Name(winrt::hstring const& value) { name = value; }

    HRESULT __stdcall GetEffectId(GUID* id) noexcept override {
        *id = CLSID_D2D1GaussianBlur;
        return S_OK;
    }
    HRESULT __stdcall GetNamedPropertyMapping(LPCWSTR property, UINT* index,
                                              abi_effects::GRAPHICS_EFFECT_PROPERTY_MAPPING* mapping) noexcept override {
        if (wcscmp(property, L"BlurAmount") != 0) return E_INVALIDARG;
        *index = D2D1_GAUSSIANBLUR_PROP_STANDARD_DEVIATION;
        *mapping = abi_effects::GRAPHICS_EFFECT_PROPERTY_MAPPING_DIRECT;
        return S_OK;
    }
    HRESULT __stdcall GetPropertyCount(UINT* count) noexcept override {
        *count = 3;
        return S_OK;
    }
    HRESULT __stdcall GetProperty(UINT index,
                                  ABI::Windows::Foundation::IPropertyValue** value) noexcept override try {
        winrt::Windows::Foundation::IInspectable boxed{nullptr};
        switch (index) {
            case D2D1_GAUSSIANBLUR_PROP_STANDARD_DEVIATION: boxed = PropertyValue::CreateSingle(0.f); break;
            case D2D1_GAUSSIANBLUR_PROP_OPTIMIZATION:
                boxed = PropertyValue::CreateUInt32(D2D1_GAUSSIANBLUR_OPTIMIZATION_BALANCED);
                break;
            case D2D1_GAUSSIANBLUR_PROP_BORDER_MODE:
                boxed = PropertyValue::CreateUInt32(D2D1_BORDER_MODE_HARD);
                break;
            default: return E_BOUNDS;
        }
        *value = boxed.as<ABI::Windows::Foundation::IPropertyValue>().detach();
        return S_OK;
    } catch (...) { return winrt::to_hresult(); }
    HRESULT __stdcall GetSource(UINT index, abi_effects::IGraphicsEffectSource** out) noexcept override {
        if (index != 0) return E_BOUNDS;
        winrt::copy_to_abi(source, *reinterpret_cast<void**>(out));
        return S_OK;
    }
    HRESULT __stdcall GetSourceCount(UINT* count) noexcept override {
        *count = 1;
        return S_OK;
    }
};

D2D1_COLOR_F ToD2D(Color c) { return {c.R / 255.f, c.G / 255.f, c.B / 255.f, c.A / 255.f}; }

}  // namespace

void Gfx::Attach(HWND window, float scale) {
    scale_ = scale;
    compositor_ = wuc::Compositor();

    namespace abi = ABI::Windows::UI::Composition;
    const auto desktop = compositor_.as<abi::Desktop::ICompositorDesktopInterop>();
    winrt::check_hresult(desktop->CreateDesktopWindowTarget(
        window, false, reinterpret_cast<abi::Desktop::IDesktopWindowTarget**>(winrt::put_abi(target_))));

    winrt::com_ptr<ID3D11Device> d3d;
    HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                                   nullptr, 0, D3D11_SDK_VERSION, d3d.put(), nullptr, nullptr);
    if (FAILED(hr))
        winrt::check_hresult(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr,
                                               D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION,
                                               d3d.put(), nullptr, nullptr));
    winrt::com_ptr<ID2D1Device> d2d;
    winrt::check_hresult(D2D1CreateDevice(d3d.as<IDXGIDevice>().get(), nullptr, d2d.put()));
    winrt::check_hresult(compositor_.as<abi::ICompositorInterop>()->CreateGraphicsDevice(
        d2d.get(), reinterpret_cast<abi::ICompositionGraphicsDevice**>(winrt::put_abi(device_))));

    winrt::check_hresult(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                             reinterpret_cast<IUnknown**>(dwrite_.put())));
}

wuc::SpriteVisual Gfx::Surface(float2 size, Painter const& paint, float oversample) {
    using namespace winrt::Windows::Graphics::DirectX;
    const float pixels = scale_ * oversample;
    const auto surface = device_.CreateDrawingSurface({std::ceil(size.x * pixels), std::ceil(size.y * pixels)},
                                                      DirectXPixelFormat::B8G8R8A8UIntNormalized,
                                                      DirectXAlphaMode::Premultiplied);
    const auto brush = compositor_.CreateSurfaceBrush(surface);
    brush.Stretch(wuc::CompositionStretch::Fill);
    const auto visual = compositor_.CreateSpriteVisual();
    visual.Size(size);
    visual.Brush(brush);
    Repaint(visual, paint);
    return visual;
}

void Gfx::Repaint(wuc::SpriteVisual const& visual, Painter const& paint) {
    const auto surface = visual.Brush().as<wuc::CompositionSurfaceBrush>().Surface().as<wuc::CompositionDrawingSurface>();
    const auto interop = surface.as<ABI::Windows::UI::Composition::ICompositionDrawingSurfaceInterop>();
    winrt::com_ptr<ID2D1DeviceContext> dc;
    POINT offset{};
    if (FAILED(interop->BeginDraw(nullptr, __uuidof(ID2D1DeviceContext), dc.put_void(), &offset))) return;
    const float pixels = surface.Size().Width / visual.Size().x;
    dc->SetDpi(96 * pixels, 96 * pixels);
    dc->SetTransform(D2D1::Matrix3x2F::Translation(offset.x / pixels, offset.y / pixels));
    dc->Clear(D2D1::ColorF(0, 0.f));
    dc->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
    paint(dc.get());
    interop->EndDraw();
}

IDWriteTextFormat* Gfx::Format(Font font, Align align) {
    auto& slot = formats_[static_cast<int>(font)][static_cast<int>(align)];
    if (!slot) {
        struct Face {
            const wchar_t* family;
            float size;
            DWRITE_FONT_WEIGHT weight;
        };
        static constexpr Face faces[] = {
            {L"Segoe UI Variable Display", 26, DWRITE_FONT_WEIGHT_BOLD},
            {L"Segoe UI Variable Text", 14, DWRITE_FONT_WEIGHT_NORMAL},
            {L"Segoe UI Variable Text", 16, DWRITE_FONT_WEIGHT_SEMI_BOLD},
            {L"Segoe UI Variable Small", 12, DWRITE_FONT_WEIGHT_NORMAL},
            {L"Segoe Fluent Icons", 18, DWRITE_FONT_WEIGHT_NORMAL},
            {L"Segoe Fluent Icons", 26, DWRITE_FONT_WEIGHT_NORMAL},
            {L"Segoe UI Variable Small", 11, DWRITE_FONT_WEIGHT_BOLD},
            {L"Segoe Fluent Icons", 10, DWRITE_FONT_WEIGHT_NORMAL},
        };
        const Face& f = faces[static_cast<int>(font)];
        winrt::check_hresult(dwrite_->CreateTextFormat(f.family, nullptr, f.weight, DWRITE_FONT_STYLE_NORMAL,
                                                       DWRITE_FONT_STRETCH_NORMAL, f.size, L"es-ES", slot.put()));
        slot->SetTextAlignment(align == Align::Center  ? DWRITE_TEXT_ALIGNMENT_CENTER
                               : align == Align::Right ? DWRITE_TEXT_ALIGNMENT_TRAILING
                                                       : DWRITE_TEXT_ALIGNMENT_LEADING);
        slot->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        slot->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
        winrt::com_ptr<IDWriteInlineObject> ellipsis;
        dwrite_->CreateEllipsisTrimmingSign(slot.get(), ellipsis.put());
        const DWRITE_TRIMMING trimming{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
        slot->SetTrimming(&trimming, ellipsis.get());
    }
    return slot.get();
}

void Gfx::Text(ID2D1DeviceContext* dc, std::wstring const& text, Rect box, Font font, Color color, Align align) {
    winrt::com_ptr<ID2D1SolidColorBrush> brush;
    dc->CreateSolidColorBrush(ToD2D(color), brush.put());
    dc->DrawTextW(text.c_str(), static_cast<UINT32>(text.size()), Format(font, align),
                  D2D1::RectF(box.x, box.y, box.x + box.w, box.y + box.h), brush.get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
}

void Gfx::Image(ID2D1DeviceContext* dc, int resource, Rect box) {
    const HMODULE module = GetModuleHandleW(nullptr);
    const HRSRC info = FindResourceW(module, MAKEINTRESOURCEW(resource), RT_RCDATA);
    if (!info) return;
    const HGLOBAL data = LoadResource(module, info);
    const auto wic = winrt::try_create_instance<IWICImagingFactory>(CLSID_WICImagingFactory);
    if (!data || !wic) return;
    winrt::com_ptr<IWICStream> stream;
    winrt::com_ptr<IWICBitmapDecoder> decoder;
    winrt::com_ptr<IWICBitmapFrameDecode> frame;
    winrt::com_ptr<IWICFormatConverter> converter;
    winrt::com_ptr<ID2D1Bitmap1> bitmap;
    if (FAILED(wic->CreateStream(stream.put())) ||
        FAILED(stream->InitializeFromMemory(static_cast<BYTE*>(LockResource(data)), SizeofResource(module, info))) ||
        FAILED(wic->CreateDecoderFromStream(stream.get(), nullptr, WICDecodeMetadataCacheOnDemand, decoder.put())) ||
        FAILED(decoder->GetFrame(0, frame.put())) || FAILED(wic->CreateFormatConverter(converter.put())) ||
        FAILED(converter->Initialize(frame.get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr, 0,
                                     WICBitmapPaletteTypeCustom)) ||
        FAILED(dc->CreateBitmapFromWicBitmap(converter.get(), bitmap.put())))
        return;
    dc->DrawBitmap(bitmap.get(), D2D1::RectF(box.x, box.y, box.x + box.w, box.y + box.h), 1,
                   D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC);
}

Gfx::Shape Gfx::Rounded(float2 canvas, Rect rect, float radius, Color fill, Color stroke, float thickness) {
    Shape s;
    s.geometry = compositor_.CreateRoundedRectangleGeometry();
    s.geometry.Offset(rect.Pos());
    s.geometry.Size(rect.Size());
    s.geometry.CornerRadius({radius, radius});
    s.fill = compositor_.CreateColorBrush(fill);
    s.stroke = compositor_.CreateColorBrush(stroke);
    s.sprite = compositor_.CreateSpriteShape(s.geometry);
    s.sprite.FillBrush(s.fill);
    s.sprite.StrokeBrush(s.stroke);
    s.sprite.StrokeThickness(thickness);
    s.visual = compositor_.CreateShapeVisual();
    s.visual.Size(canvas);
    s.visual.Shapes().Append(s.sprite);
    return s;
}

void Gfx::Gradient(Shape const& shape, Color from, Color to) {
    const auto brush = compositor_.CreateLinearGradientBrush();
    brush.StartPoint({0, 0});
    brush.EndPoint({1, 1});
    brush.ColorStops().Append(compositor_.CreateColorGradientStop(0, from));
    brush.ColorStops().Append(compositor_.CreateColorGradientStop(1, to));
    shape.sprite.FillBrush(brush);
}

wuc::SpriteVisual Gfx::Glow(Rect area, Color color) {
    const auto brush = compositor_.CreateRadialGradientBrush();
    Color clear = color;
    clear.A = 0;
    brush.ColorStops().Append(compositor_.CreateColorGradientStop(0, color));
    brush.ColorStops().Append(compositor_.CreateColorGradientStop(1, clear));
    const auto visual = compositor_.CreateSpriteVisual();
    visual.Offset({area.x, area.y, 0});
    visual.Size(area.Size());
    visual.Brush(brush);
    return visual;
}

wuc::SpriteVisual Gfx::Blur(float2 size, float radius) {
    const auto visual = compositor_.CreateSpriteVisual();
    visual.Size(size);
    visual.Brush(BlurBrush(radius));
    return visual;
}

wuc::CompositionEffectBrush Gfx::BlurBrush(float radius) {
    const auto factory =
        compositor_.CreateEffectFactory(winrt::make<GaussianBlur>().as<wge::IGraphicsEffect>(), {L"Blur.BlurAmount"});
    const auto brush = factory.CreateBrush();
    brush.SetSourceParameter(L"source", compositor_.CreateBackdropBrush());
    brush.Properties().InsertScalar(L"Blur.BlurAmount", radius);
    return brush;
}

wuc::CompositionEasingFunction Gfx::Ease() {
    return compositor_.CreateCubicBezierEasingFunction({0.16f, 1.f}, {0.3f, 1.f});
}

// No explicit start key frame: a new animation continues from wherever the last one is.
void Gfx::Move(wuc::CompositionObject const& target, std::wstring_view property, float value, int ms) {
    auto animation = compositor_.CreateScalarKeyFrameAnimation();
    animation.InsertKeyFrame(1.f, value, Ease());
    animation.Duration(Duration(ms));
    target.StartAnimation(property, animation);
}

void Gfx::Move(wuc::CompositionObject const& target, std::wstring_view property, float2 value, int ms) {
    auto animation = compositor_.CreateVector2KeyFrameAnimation();
    animation.InsertKeyFrame(1.f, value, Ease());
    animation.Duration(Duration(ms));
    target.StartAnimation(property, animation);
}

void Gfx::Move(wuc::CompositionObject const& target, std::wstring_view property, float3 value, int ms) {
    auto animation = compositor_.CreateVector3KeyFrameAnimation();
    animation.InsertKeyFrame(1.f, value, Ease());
    animation.Duration(Duration(ms));
    target.StartAnimation(property, animation);
}

void Gfx::Bounce(wuc::CompositionObject const& target, std::wstring_view property, float3 value, int ms) {
    auto animation = compositor_.CreateVector3KeyFrameAnimation();
    animation.InsertKeyFrame(1.f, value, compositor_.CreateCubicBezierEasingFunction({0.34f, 1.56f}, {0.64f, 1.f}));
    animation.Duration(Duration(ms));
    target.StartAnimation(property, animation);
}

void Gfx::Recolor(wuc::CompositionColorBrush const& brush, Color color, int ms) {
    auto animation = compositor_.CreateColorKeyFrameAnimation();
    animation.InsertKeyFrame(1.f, color);
    animation.Duration(Duration(ms));
    brush.StartAnimation(L"Color", animation);
}

void Gfx::Spring(wuc::Visual const& visual, float scale) {
    if (!animations) {
        visual.Scale({1, 1, 1});
        return;
    }
    auto spring = compositor_.CreateSpringVector3Animation();
    spring.FinalValue(float3{scale, scale, 1});
    spring.DampingRatio(0.75f);
    spring.Period(std::chrono::milliseconds(45));
    visual.StartAnimation(L"Scale", spring);
}

}  // namespace sonaris::ui
