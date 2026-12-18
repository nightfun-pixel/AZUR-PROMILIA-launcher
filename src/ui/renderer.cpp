#include "ui/renderer.h"

#include <d2d1_1helper.h>
#include <d3d11_4.h>
#include <dwmapi.h>
#include <wincodec.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

#include "core/log.h"
#include "resource.h"
#include "ui/theme.h"

using Microsoft::WRL::ComPtr;

namespace blueward::ui {

namespace {

D2D1_COLOR_F WithAlpha(D2D1_COLOR_F color, float alpha) { return D2D1::ColorF(color.r, color.g, color.b, alpha); }

D2D1_ROUNDED_RECT Rounded(const Rect& rect, float radius) {
    return D2D1::RoundedRect(D2D1::RectF(rect.x, rect.y, rect.x + rect.w, rect.y + rect.h), radius, radius);
}

}  // namespace

bool Renderer::HasEmbeddedVideo() const { return media::HasEmbeddedVideo(); }

bool Renderer::Init(HWND hwnd, bool videoWanted) {
    hwnd_ = hwnd;
    videoWanted_ = videoWanted;
    dpi_ = static_cast<float>(GetDpiForWindow(hwnd));
    if (dpi_ <= 0) dpi_ = 96.0f;

    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1, D3D_FEATURE_LEVEL_10_0};
    videoSupported_ = true;
    HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_VIDEO_SUPPORT,
                                   levels, ARRAYSIZE(levels), D3D11_SDK_VERSION, &d3d_, nullptr, nullptr);
    if (FAILED(hr)) {
        videoSupported_ = false;
        hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, levels, ARRAYSIZE(levels),
                               D3D11_SDK_VERSION, &d3d_, nullptr, nullptr);
    }
    if (FAILED(hr))
        hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, levels, ARRAYSIZE(levels),
                               D3D11_SDK_VERSION, &d3d_, nullptr, nullptr);
    if (FAILED(hr)) return false;
    {
        ComPtr<ID3D11Multithread> multithread;
        if (SUCCEEDED(d3d_.As(&multithread))) multithread->SetMultithreadProtected(TRUE);
        else videoSupported_ = false;
    }

    ComPtr<IDXGIDevice> dxgiDevice;
    ComPtr<IDXGIAdapter> adapter;
    ComPtr<IDXGIFactory2> factory;
    if (FAILED(d3d_.As(&dxgiDevice)) || FAILED(dxgiDevice->GetAdapter(&adapter)) || FAILED(adapter->GetParent(IID_PPV_ARGS(&factory))))
        return false;

    RECT rc{};
    GetClientRect(hwnd, &rc);
    DXGI_SWAP_CHAIN_DESC1 desc{};
    desc.Width = static_cast<UINT>(std::max<LONG>(1, rc.right - rc.left));
    desc.Height = static_cast<UINT>(std::max<LONG>(1, rc.bottom - rc.top));
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.BufferCount = 2;
    desc.Scaling = DXGI_SCALING_NONE;
    desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    desc.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
    if (FAILED(factory->CreateSwapChainForHwnd(d3d_.Get(), hwnd, &desc, nullptr, nullptr, &swap_))) return false;
    factory->MakeWindowAssociation(hwnd, DXGI_MWA_NO_ALT_ENTER);

    D2D1_FACTORY_OPTIONS options{};
    if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory1), &options, &d2d_))) return false;
    if (FAILED(d2d_->CreateDevice(dxgiDevice.Get(), &d2dDevice_))) return false;
    if (FAILED(d2dDevice_->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, &ctx_))) return false;
    if (FAILED(ctx_->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1), &brush_))) return false;
    if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), reinterpret_cast<IUnknown**>(dwrite_.GetAddressOf()))))
        return false;
    CreateFormats(dpi_);
    if (!CreateTarget()) return false;
    videoMode_ = VideoMode::Off;
    if (videoWanted_) SetVideoMode(VideoMode::Playing);
    return true;
}

void Renderer::CreateFormats(float dpi) {
    (void)dpi;
    auto make = [&](ComPtr<IDWriteTextFormat>& format, const wchar_t* family, DWRITE_FONT_WEIGHT weight, float size,
                    DWRITE_WORD_WRAPPING wrapping = DWRITE_WORD_WRAPPING_NO_WRAP) {
        if (FAILED(dwrite_->CreateTextFormat(family, nullptr, weight, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, size, L"ru-ru", &format)))
            return false;
        format->SetWordWrapping(wrapping);
        format->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
        format->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
        return true;
    };
    make(brand_, L"Segoe UI Semibold", DWRITE_FONT_WEIGHT_SEMI_BOLD, 19.0f);
    make(subtitle_, L"Segoe UI", DWRITE_FONT_WEIGHT_NORMAL, 12.5f);
    make(h1_, L"Segoe UI Semibold", DWRITE_FONT_WEIGHT_SEMI_BOLD, 27.0f);
    make(heroH1_, L"Segoe UI Semibold", DWRITE_FONT_WEIGHT_SEMI_BOLD, 34.0f, DWRITE_WORD_WRAPPING_WRAP);
    make(percentBig_, L"Segoe UI Semibold", DWRITE_FONT_WEIGHT_SEMI_BOLD, 24.0f);
    make(body_, L"Segoe UI", DWRITE_FONT_WEIGHT_NORMAL, 14.0f, DWRITE_WORD_WRAPPING_WRAP);
    make(small_, L"Segoe UI", DWRITE_FONT_WEIGHT_NORMAL, 12.5f);
    make(tiny_, L"Segoe UI", DWRITE_FONT_WEIGHT_NORMAL, 11.0f);
    make(button_, L"Segoe UI Semibold", DWRITE_FONT_WEIGHT_SEMI_BOLD, 14.5f);
    make(buttonSmall_, L"Segoe UI Semibold", DWRITE_FONT_WEIGHT_SEMI_BOLD, 12.5f);
    make(mono_, L"Consolas", DWRITE_FONT_WEIGHT_NORMAL, 12.0f);
    make(badge_, L"Segoe UI Semibold", DWRITE_FONT_WEIGHT_SEMI_BOLD, 11.5f);
    make(title_, L"Segoe UI Semibold", DWRITE_FONT_WEIGHT_SEMI_BOLD, 17.0f);
    make(link_, L"Segoe UI Semibold", DWRITE_FONT_WEIGHT_SEMI_BOLD, 13.0f);
    make(wrap_, L"Segoe UI", DWRITE_FONT_WEIGHT_NORMAL, 13.0f, DWRITE_WORD_WRAPPING_WRAP);
}

bool Renderer::StartVideoNow() {
    if (!videoSupported_ || !target_) return false;
    const D2D1_SIZE_U size = target_->GetPixelSize();
    return video_.Start(d3d_.Get(), L"", size.width, size.height, IDR_BG_720);
}

void Renderer::SetVideoMode(VideoMode mode) {
    videoMode_ = mode;
    switch (mode) {
        case VideoMode::Off:
            if (video_.Running()) {
                video_.Update();
                video_.Stop();
                videoBitmap_.Reset();
            }
            break;
        case VideoMode::Paused:
            if (video_.Running() || StartVideoNow()) video_.SetPaused(true);
            break;
        case VideoMode::Playing:
            if (!videoWanted_) {
                if (video_.Running()) video_.Stop();
                videoBitmap_.Reset();
                videoMode_ = VideoMode::Off;
                return;
            }
            if (video_.Running()) video_.SetPaused(false);
            else StartVideoNow();
            break;
    }
}

bool Renderer::CreateTarget() {
    ComPtr<IDXGISurface> surface;
    if (FAILED(swap_->GetBuffer(0, IID_PPV_ARGS(&surface)))) return false;
    const D2D1_BITMAP_PROPERTIES1 props = D2D1::BitmapProperties1(
        D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
        dpi_, dpi_);
    if (FAILED(ctx_->CreateBitmapFromDxgiSurface(surface.Get(), &props, &target_))) return false;
    ctx_->SetTarget(target_.Get());
    return true;
}

void Renderer::Shutdown() {
    video_.Stop();
    videoBitmap_.Reset();
    if (ctx_) ctx_->SetTarget(nullptr);
    target_.Reset();
    brush_.Reset();
    brand_.Reset();
    subtitle_.Reset();
    h1_.Reset();
    heroH1_.Reset();
    percentBig_.Reset();
    body_.Reset();
    small_.Reset();
    tiny_.Reset();
    button_.Reset();
    buttonSmall_.Reset();
    mono_.Reset();
    badge_.Reset();
    title_.Reset();
    link_.Reset();
    wrap_.Reset();
    dwrite_.Reset();
    ctx_.Reset();
    d2dDevice_.Reset();
    d2d_.Reset();
    swap_.Reset();
    d3d_.Reset();
    videoStats_ = {};
}

bool Renderer::Reset() {
    Shutdown();
    return Init(hwnd_, videoWanted_);
}

void Renderer::Resize(unsigned widthPx, unsigned heightPx) {
    if (!swap_ || widthPx == 0 || heightPx == 0) return;
    ctx_->SetTarget(nullptr);
    target_.Reset();
    videoBitmap_.Reset();
    if (FAILED(swap_->ResizeBuffers(0, widthPx, heightPx, DXGI_FORMAT_UNKNOWN, 0)) || !CreateTarget()) {
        Shutdown();
        Init(hwnd_, videoWanted_);
    }
}

void Renderer::Fill(const Rect& rect, D2D1_COLOR_F color) {
    if (!ctx_) return;
    brush_->SetColor(color);
    ctx_->FillRectangle(D2D1::RectF(rect.x, rect.y, rect.x + rect.w, rect.y + rect.h), brush_.Get());
}

void Renderer::Stroke(const Rect& rect, D2D1_COLOR_F color, float width) {
    if (!ctx_) return;
    brush_->SetColor(color);
    ctx_->DrawRectangle(D2D1::RectF(rect.x, rect.y, rect.x + rect.w, rect.y + rect.h), brush_.Get(), width);
}

void Renderer::DrawText(const std::wstring& text, IDWriteTextFormat* format, const Rect& rect, D2D1_COLOR_F color,
                        DWRITE_TEXT_ALIGNMENT align, bool clip, bool centerVertically) {
    if (!ctx_ || !format) return;
    format->SetTextAlignment(align);
    format->SetParagraphAlignment(centerVertically ? DWRITE_PARAGRAPH_ALIGNMENT_CENTER : DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
    brush_->SetColor(color);
    ctx_->DrawTextW(text.c_str(), static_cast<UINT32>(text.size()), format, D2D1::RectF(rect.x, rect.y, rect.x + rect.w, rect.y + rect.h),
                    brush_.Get(), clip ? D2D1_DRAW_TEXT_OPTIONS_CLIP : D2D1_DRAW_TEXT_OPTIONS_NONE);
}

void Renderer::DrawCover(ID2D1Bitmap1* bitmap, const Rect& target) {
    const D2D1_SIZE_F size = bitmap->GetSize();
    if (size.width <= 0 || size.height <= 0 || target.w <= 0 || target.h <= 0) return;
    const float scale = std::max(target.w / size.width, target.h / size.height);
    const float sourceWidth = target.w / scale, sourceHeight = target.h / scale;
    const D2D1_RECT_F source = D2D1::RectF((size.width - sourceWidth) / 2, (size.height - sourceHeight) / 2,
                                           (size.width + sourceWidth) / 2, (size.height + sourceHeight) / 2);
    ctx_->PushAxisAlignedClip(D2D1::RectF(target.x, target.y, target.x + target.w, target.y + target.h),
                              D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
    ctx_->DrawBitmap(bitmap, D2D1::RectF(target.x, target.y, target.x + target.w, target.y + target.h), 1.0f,
                     D2D1_INTERPOLATION_MODE_LINEAR, &source);
    ctx_->PopAxisAlignedClip();
}

void Renderer::DrawBackground(float width, float height, float dpi) {
    (void)dpi;
    ctx_->Clear(theme::kBg);
    Fill({0, 0, width, height}, theme::kBg);
}

void Renderer::DrawStar(float cx, float cy, float outerRadius, float innerRadius, D2D1_COLOR_F color) {
    if (!d2d_ || !ctx_) return;
    ComPtr<ID2D1PathGeometry> geo;
    ComPtr<ID2D1GeometrySink> sink;
    if (FAILED(d2d_->CreatePathGeometry(&geo)) || FAILED(geo->Open(&sink))) return;
    const float diag = innerRadius * 0.70710678f;
    sink->BeginFigure(D2D1::Point2F(cx, cy - outerRadius), D2D1_FIGURE_BEGIN_FILLED);
    const D2D1_POINT_2F pts[7] = {
        D2D1::Point2F(cx + diag, cy - diag),
        D2D1::Point2F(cx + outerRadius, cy),
        D2D1::Point2F(cx + diag, cy + diag),
        D2D1::Point2F(cx, cy + outerRadius),
        D2D1::Point2F(cx - diag, cy + diag),
        D2D1::Point2F(cx - outerRadius, cy),
        D2D1::Point2F(cx - diag, cy - diag),
    };
    sink->AddLines(pts, 7);
    sink->EndFigure(D2D1_FIGURE_END_CLOSED);
    if (SUCCEEDED(sink->Close())) {
        brush_->SetColor(color);
        ctx_->FillGeometry(geo.Get(), brush_.Get());
    }
}

void Renderer::DrawSidebar(const UiModel& model, const Layout& layout, const std::wstring& hoverId,
                           const std::wstring& focusId) {
    Fill(layout.sidebar, theme::kRail);
    Fill({layout.sidebar.w - 1.0f, 0, 1.0f, layout.sidebar.h}, theme::kBorder);

    // Brand header with flat 4-point white star matching https://blueward.tech/
    DrawStar(28.0f, 30.0f, 10.5f, 3.2f, theme::kText);
    DrawText(L"BLUEWARD", brand_.Get(), {46.0f, 16.0f, 146.0f, 24.0f}, theme::kText);
    DrawText(L"AZUR PROMILIA RU · 0.2", tiny_.Get(), {18.0f, 46.0f, 174.0f, 16.0f}, theme::kMutedDim);
    Fill({16.0f, 72.0f, layout.sidebar.w - 32.0f, 1.0f}, WithAlpha(theme::kBorder, 0.7f));

    for (const PlacedButton& nav : layout.navButtons) {
        const bool active = nav.primary;
        const bool hover = nav.enabled && nav.id == hoverId;
        const float alpha = nav.enabled ? 1.0f : 0.42f;
        if (active || hover) {
            brush_->SetColor(WithAlpha(active ? theme::kPanel : theme::kPanelRaised, alpha));
            ctx_->FillRoundedRectangle(Rounded(nav.rect, theme::kButtonRadius), brush_.Get());
            if (active) {
                brush_->SetColor(WithAlpha(theme::kBorder, alpha));
                ctx_->DrawRoundedRectangle(Rounded(nav.rect, theme::kButtonRadius), brush_.Get(), 1.0f);
                Fill({nav.rect.x, nav.rect.y + 6.0f, 3.0f, nav.rect.h - 12.0f}, WithAlpha(theme::kButton, alpha));
            }
        }
        if (!focusId.empty() && nav.id == focusId) {
            brush_->SetColor(theme::kAccent);
            ctx_->DrawRoundedRectangle(Rounded(nav.rect, theme::kButtonRadius), brush_.Get(), 1.5f);
        }
        std::wstring label = L"Главная";
        if (nav.id == L"nav_files") label = L"Патчи и файлы";
        else if (nav.id == L"nav_settings") label = L"Настройки";
        DrawText(label, buttonSmall_.Get(), {nav.rect.x + 14.0f, nav.rect.y, nav.rect.w - 20.0f, nav.rect.h},
                 WithAlpha(active ? theme::kText : (hover ? theme::kText : theme::kMuted), alpha),
                 DWRITE_TEXT_ALIGNMENT_LEADING, true, true);
    }

    if (!layout.sidebarLinks.empty()) {
        const float divY = layout.sidebarLinks.front().rect.y - 12.0f;
        Fill({16.0f, divY, layout.sidebar.w - 32.0f, 1.0f}, WithAlpha(theme::kBorder, 0.7f));
        for (const PlacedButton& link : layout.sidebarLinks) {
            const bool hover = link.id == hoverId;
            if (hover) {
                brush_->SetColor(theme::kPanel);
                ctx_->FillRoundedRectangle(Rounded(link.rect, theme::kButtonRadius), brush_.Get());
            }
            if (!focusId.empty() && link.id == focusId) {
                brush_->SetColor(theme::kAccent);
                ctx_->DrawRoundedRectangle(Rounded(link.rect, theme::kButtonRadius), brush_.Get(), 1.5f);
            }
            std::wstring label = L"Telegram";
            if (link.id == L"discord") label = L"Discord";
            else if (link.id == L"github") label = L"GitHub";
            DrawText(label, small_.Get(), {link.rect.x + 14.0f, link.rect.y, link.rect.w - 32.0f, link.rect.h},
                     hover ? theme::kText : theme::kMuted, DWRITE_TEXT_ALIGNMENT_LEADING, true, true);
            DrawText(L"↗", tiny_.Get(), {link.rect.x + link.rect.w - 24.0f, link.rect.y, 16.0f, link.rect.h},
                     hover ? theme::kAccent : theme::kMutedDim, DWRITE_TEXT_ALIGNMENT_CENTER, true, true);
        }
    }
    (void)model;
}

void Renderer::DrawHeader(const UiModel& model, const Layout& layout, float width, float dpi, const std::wstring& hoverId,
                          const std::wstring& focusId) {
    (void)dpi;
    const float x0 = layout.sidebar.w;
    Fill({x0, 0, width - x0, theme::kHeaderHeight}, WithAlpha(theme::kRail, 0.85f));
    Fill({x0, theme::kHeaderHeight - 1, width - x0, 1}, WithAlpha(theme::kBorder, 0.85f));
    const std::wstring headerLabel = model.headerTitle.empty() ? model.title : model.headerTitle;
    DrawText(headerLabel, small_.Get(), {x0 + 24.0f, 0.0f, std::max(100.0f, width - x0 - 120.0f), theme::kHeaderHeight},
             theme::kMuted, DWRITE_TEXT_ALIGNMENT_LEADING, true, true);

    for (const PlacedButton& button : layout.headerButtons) {
        const bool hover = button.id == hoverId;
        const bool isClose = button.id == L"close";
        if (hover) {
            brush_->SetColor(isClose ? theme::kDangerHover : theme::kPanelRaised);
            ctx_->FillRoundedRectangle(Rounded(button.rect, theme::kButtonRadius), brush_.Get());
        }
        if (!focusId.empty() && button.id == focusId) {
            brush_->SetColor(theme::kAccent);
            ctx_->DrawRoundedRectangle(Rounded(button.rect, theme::kButtonRadius), brush_.Get(), 1.5f);
        }
        const float cx = button.rect.x + button.rect.w * 0.5f;
        const float cy = button.rect.y + button.rect.h * 0.5f;
        const D2D1_COLOR_F glyphColor = hover ? theme::kText : theme::kMuted;
        brush_->SetColor(glyphColor);
        if (isClose) {
            ctx_->DrawLine(D2D1::Point2F(cx - 4.5f, cy - 4.5f), D2D1::Point2F(cx + 4.5f, cy + 4.5f), brush_.Get(), 1.5f);
            ctx_->DrawLine(D2D1::Point2F(cx + 4.5f, cy - 4.5f), D2D1::Point2F(cx - 4.5f, cy + 4.5f), brush_.Get(), 1.5f);
        } else if (button.id == L"minimize") {
            ctx_->DrawLine(D2D1::Point2F(cx - 5.0f, cy), D2D1::Point2F(cx + 5.0f, cy), brush_.Get(), 1.5f);
        }
    }
}

void Renderer::DrawButton(const UiButton& source, const PlacedButton& button, const std::wstring& hoverId,
                          const std::wstring& focusId) {
    const bool hover = button.enabled && button.id == hoverId;
    const float alpha = button.enabled ? 1.0f : 0.42f;
    if (button.primary) {
        brush_->SetColor(WithAlpha(hover ? theme::kButtonHover : theme::kButton, alpha));
        ctx_->FillRoundedRectangle(Rounded(button.rect, theme::kButtonRadius), brush_.Get());
    } else if (button.quiet) {
        brush_->SetColor(WithAlpha(hover ? theme::kPanelRaised : theme::kPanel, 0.86f * alpha));
        ctx_->FillRoundedRectangle(Rounded(button.rect, theme::kButtonRadius), brush_.Get());
        brush_->SetColor(WithAlpha(hover ? theme::kAccent : theme::kBorder, 0.90f * alpha));
        ctx_->DrawRoundedRectangle(Rounded(button.rect, theme::kButtonRadius), brush_.Get(), 1.0f);
    } else {
        brush_->SetColor(WithAlpha(hover ? theme::kPanelRaised : theme::kRail, 0.92f * alpha));
        ctx_->FillRoundedRectangle(Rounded(button.rect, theme::kButtonRadius), brush_.Get());
        brush_->SetColor(WithAlpha(theme::kBorder, 0.95f * alpha));
        ctx_->DrawRoundedRectangle(Rounded(button.rect, theme::kButtonRadius), brush_.Get(), 1.0f);
    }
    const D2D1_COLOR_F textColor = button.primary ? theme::kText : (hover ? theme::kText : theme::kMuted);
    DrawText(source.label, button.primary ? button_.Get() : buttonSmall_.Get(), button.rect, WithAlpha(textColor, alpha),
             DWRITE_TEXT_ALIGNMENT_CENTER, true, true);
    if (!focusId.empty() && button.id == focusId) {
        brush_->SetColor(theme::kAccent);
        ctx_->DrawRoundedRectangle(Rounded(button.rect, theme::kButtonRadius), brush_.Get(), 2.0f);
    }
}

void Renderer::DrawUpdateBanner(const UiModel& model, const Layout& layout, const std::wstring& hoverId,
                                const std::wstring& focusId) {
    if (!model.hasLauncherUpdate || layout.updateBanner.w <= 0.0f) return;
    brush_->SetColor(WithAlpha(theme::kPanel, 0.94f));
    ctx_->FillRoundedRectangle(Rounded(layout.updateBanner, 6.0f), brush_.Get());
    brush_->SetColor(WithAlpha(theme::kAccent, 0.45f));
    ctx_->DrawRoundedRectangle(Rounded(layout.updateBanner, 6.0f), brush_.Get(), 1.0f);
    brush_->SetColor(theme::kAccent);
    ctx_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(layout.updateBanner.x + 16.0f, layout.updateBanner.y + 18.0f), 4.0f, 4.0f),
                      brush_.Get());
    DrawText(model.launcherUpdateText, small_.Get(),
             {layout.updateBanner.x + 28.0f, layout.updateBanner.y, layout.updateBanner.w - 154.0f, layout.updateBanner.h},
             theme::kText, DWRITE_TEXT_ALIGNMENT_LEADING, true, true);
    for (const PlacedButton& placed : layout.buttons) {
        if (placed.id != L"update") continue;
        bool drawn = false;
        for (const UiButton& source : model.buttons) {
            if (source.id == L"update") {
                DrawButton(source, placed, hoverId, focusId);
                drawn = true;
                break;
            }
        }
        if (!drawn) {
            const UiButton fallback{L"update", L"Обновить", false, true};
            DrawButton(fallback, placed, hoverId, focusId);
        }
    }
}

void Renderer::DrawHeroMain(const UiModel& model, const Layout& layout, const std::wstring& hoverId,
                            const std::wstring& focusId) {
    const Rect& ws = layout.workspace;
    if (videoBitmap_) {
        DrawCover(videoBitmap_.Get(), ws);
    } else {
        auto radial = [&](float cx, float cy, float radius, D2D1_COLOR_F inner, D2D1_COLOR_F outer) {
            const D2D1_GRADIENT_STOP stops[2] = {{0.0f, inner}, {1.0f, outer}};
            ComPtr<ID2D1GradientStopCollection> collection;
            ComPtr<ID2D1RadialGradientBrush> gradient;
            if (SUCCEEDED(ctx_->CreateGradientStopCollection(stops, 2, &collection))) {
                const D2D1_RADIAL_GRADIENT_BRUSH_PROPERTIES props{D2D1::Point2F(cx, cy), D2D1::Point2F(0, 0), radius, radius};
                if (SUCCEEDED(ctx_->CreateRadialGradientBrush(props, collection.Get(), &gradient)))
                    ctx_->FillRectangle(D2D1::RectF(ws.x, ws.y, ws.x + ws.w, ws.y + ws.h), gradient.Get());
            }
        };
        radial(ws.x + ws.w * 0.74f, ws.y + ws.h * 0.28f, std::max(ws.w, ws.h) * 0.55f, WithAlpha(theme::kButton, 0.20f),
               WithAlpha(theme::kButton, 0.0f));
        radial(ws.x + ws.w * 0.40f, ws.y + ws.h * 0.85f, std::max(ws.w, ws.h) * 0.45f, WithAlpha(theme::kAccent, 0.10f),
               WithAlpha(theme::kAccent, 0.0f));
    }
    // Left-to-right + bottom charcoal scrim so Hero copy always has crisp contrast.
    auto linear = [&](float x0, float y0, float x1, float y1, std::initializer_list<D2D1_GRADIENT_STOP> stops) {
        ComPtr<ID2D1GradientStopCollection> collection;
        ComPtr<ID2D1LinearGradientBrush> gradient;
        if (SUCCEEDED(ctx_->CreateGradientStopCollection(stops.begin(), static_cast<UINT32>(stops.size()), &collection)) &&
            SUCCEEDED(ctx_->CreateLinearGradientBrush(D2D1::LinearGradientBrushProperties(D2D1::Point2F(x0, y0), D2D1::Point2F(x1, y1)),
                                                      collection.Get(), &gradient)))
            ctx_->FillRectangle(D2D1::RectF(ws.x, ws.y, ws.x + ws.w, ws.y + ws.h), gradient.Get());
    };
    linear(ws.x, ws.y, ws.x + ws.w, ws.y,
           {{0.0f, WithAlpha(theme::kBg, 0.94f)}, {0.55f, WithAlpha(theme::kBg, 0.68f)}, {1.0f, WithAlpha(theme::kBg, 0.28f)}});
    linear(ws.x, ws.y + ws.h * 0.52f, ws.x, ws.y + ws.h,
           {{0.0f, WithAlpha(theme::kBg, 0.0f)}, {1.0f, WithAlpha(theme::kBg, 0.92f)}});

    DrawUpdateBanner(model, layout, hoverId, focusId);

    // Signal pill badge
    if (!model.badge.empty() && layout.badge.w > 0.0f) {
        const float pillW = std::min(layout.badge.w, std::max(140.0f, 34.0f + static_cast<float>(model.badge.size()) * 7.2f));
        const Rect pill{layout.badge.x, layout.badge.y, pillW, layout.badge.h};
        brush_->SetColor(WithAlpha(theme::kPanel, 0.92f));
        ctx_->FillRoundedRectangle(Rounded(pill, 13.0f), brush_.Get());
        brush_->SetColor(WithAlpha(theme::kBorder, 0.95f));
        ctx_->DrawRoundedRectangle(Rounded(pill, 13.0f), brush_.Get(), 1.0f);
        D2D1_COLOR_F dotColor = theme::kAccent;
        if (!model.error.empty()) dotColor = theme::kDanger;
        else if (model.isOutdated || model.isRunningWarning) dotColor = theme::kGold;
        else if (model.badge.rfind(L"Установлен", 0) == 0 || model.badge.rfind(L"Готово", 0) == 0) dotColor = theme::kOk;
        brush_->SetColor(dotColor);
        ctx_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(pill.x + 14.0f, pill.y + pill.h * 0.5f), 4.0f, 4.0f), brush_.Get());
        DrawText(model.badge, badge_.Get(), {pill.x + 24.0f, pill.y, pill.w - 32.0f, pill.h}, theme::kText,
                 DWRITE_TEXT_ALIGNMENT_LEADING, true, true);
    }

    DrawText(model.title, heroH1_.Get(), layout.title, theme::kText);
    DrawText(model.subtitle, small_.Get(), layout.subtitle, theme::kMuted);
    if (!model.lead.empty()) DrawText(model.lead, body_.Get(), layout.lead, theme::kMuted);

    // Inline error box / process warning / result line
    if (!model.error.empty() && layout.message.h > 0.0f) {
        brush_->SetColor(theme::kDangerBg);
        ctx_->FillRoundedRectangle(Rounded(layout.message, 6.0f), brush_.Get());
        brush_->SetColor(theme::kDangerBorder);
        ctx_->DrawRoundedRectangle(Rounded(layout.message, 6.0f), brush_.Get(), 1.0f);
        Fill({layout.message.x, layout.message.y + 4.0f, 3.0f, std::max(0.0f, layout.message.h - 8.0f)}, theme::kDanger);
        float textTop = layout.message.y + 8.0f;
        if (!model.errorCode.empty()) {
            const float codeW = std::min(layout.message.w - 24.0f,
                                         std::max(96.0f, static_cast<float>(model.errorCode.size()) * 7.8f + 16.0f));
            const Rect badgeRect{layout.message.x + 12.0f, textTop, codeW, 18.0f};
            brush_->SetColor(WithAlpha(theme::kDangerHover, 0.25f));
            ctx_->FillRoundedRectangle(Rounded(badgeRect, 3.0f), brush_.Get());
            DrawText(model.errorCode, mono_.Get(), badgeRect, theme::kDanger, DWRITE_TEXT_ALIGNMENT_CENTER, true, true);
            textTop += 22.0f;
        }
        const float remH = std::max(14.0f, layout.message.y + layout.message.h - 6.0f - textTop);
        DrawText(model.error, wrap_.Get(), {layout.message.x + 12.0f, textTop, layout.message.w - 22.0f, remH}, theme::kDanger);
    } else if (!model.notice.empty() && layout.message.h > 0.0f) {
        brush_->SetColor(theme::kWarnBg);
        ctx_->FillRoundedRectangle(Rounded(layout.message, 6.0f), brush_.Get());
        brush_->SetColor(theme::kWarnBorder);
        ctx_->DrawRoundedRectangle(Rounded(layout.message, 6.0f), brush_.Get(), 1.0f);
        DrawText(model.notice, small_.Get(), {layout.message.x + 12.0f, layout.message.y, layout.message.w - 24.0f, layout.message.h},
                 theme::kGold, DWRITE_TEXT_ALIGNMENT_LEADING, true, true);
    } else if (model.success && !model.status.empty() && layout.message.h > 0.0f) {
        DrawText(model.status, small_.Get(), layout.message, theme::kOk, DWRITE_TEXT_ALIGNMENT_LEADING, true, true);
    }

    for (const PlacedButton& button : layout.buttons) {
        if (button.id == L"update") continue;  // drawn inside DrawUpdateBanner
        for (const UiButton& source : model.buttons) {
            if (source.id == button.id) {
                DrawButton(source, button, hoverId, focusId);
                break;
            }
        }
    }

    if (!model.feedback.empty() && layout.feedbackBar.w > 0.0f) {
        DrawText(model.feedback, small_.Get(), layout.feedbackBar, theme::kOk);
    }
}

void Renderer::DrawOperationPanel(const UiModel& model, const Layout& layout, const std::wstring& hoverId,
                                  const std::wstring& focusId) {
    const Rect& ws = layout.workspace;
    if (videoBitmap_) {
        DrawCover(videoBitmap_.Get(), ws);
        Fill(ws, WithAlpha(theme::kBg, 0.80f));
    }

    brush_->SetColor(WithAlpha(theme::kPanel, 0.96f));
    ctx_->FillRoundedRectangle(Rounded(layout.card, theme::kCardRadius), brush_.Get());
    brush_->SetColor(theme::kBorder);
    ctx_->DrawRoundedRectangle(Rounded(layout.card, theme::kCardRadius), brush_.Get(), 1.0f);

    DrawText(model.badge, badge_.Get(), layout.badge, theme::kAccent);
    DrawText(model.title, h1_.Get(), layout.title, theme::kText);

    if (model.showStages && layout.stageStrip.w > 0.0f) {
        static constexpr const wchar_t* kStages[4] = {L"Проверка", L"Загрузка", L"Распаковка", L"Установка"};
        const float gap = 8.0f;
        const float stepW = (layout.stageStrip.w - gap * 3.0f) / 4.0f;
        for (int i = 0; i < 4; ++i) {
            const Rect sr{layout.stageStrip.x + static_cast<float>(i) * (stepW + gap), layout.stageStrip.y, stepW, 30.0f};
            const bool done = i < model.stageIndex;
            const bool active = i == model.stageIndex;
            brush_->SetColor(active ? theme::kPanelRaised : WithAlpha(theme::kRail, 0.85f));
            ctx_->FillRoundedRectangle(Rounded(sr, 4.0f), brush_.Get());
            brush_->SetColor(active ? theme::kButton : (done ? WithAlpha(theme::kOk, 0.55f) : theme::kBorder));
            ctx_->DrawRoundedRectangle(Rounded(sr, 4.0f), brush_.Get(), 1.0f);
            const D2D1_COLOR_F dotColor = done ? theme::kOk : (active ? theme::kAccent : theme::kMutedDim);
            brush_->SetColor(dotColor);
            ctx_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(sr.x + 12.0f, sr.y + 15.0f), 3.5f, 3.5f), brush_.Get());
            DrawText(kStages[i], tiny_.Get(), {sr.x + 21.0f, sr.y, sr.w - 25.0f, sr.h},
                     (done || active) ? theme::kText : theme::kMutedDim, DWRITE_TEXT_ALIGNMENT_LEADING, true, true);
        }
    }

    const std::wstring primaryLine = !model.status.empty() ? model.status : L"Выполняется…";
    DrawText(primaryLine, body_.Get(), {layout.message.x, layout.message.y, layout.message.w, 22.0f}, theme::kText);
    if (!model.stageNote.empty() && model.stageNote != model.status) {
        DrawText(model.stageNote, tiny_.Get(), {layout.message.x, layout.message.y + 24.0f, layout.message.w, 16.0f}, theme::kMuted);
    }
    DrawText(model.percent, percentBig_.Get(),
             {layout.message.x + layout.message.w, layout.message.y - 2.0f, 84.0f, 36.0f},
             model.indeterminate ? theme::kAccent : theme::kText, DWRITE_TEXT_ALIGNMENT_TRAILING, true, true);

    if (layout.progress.w > 0.0f && layout.progress.h > 0.0f) {
        brush_->SetColor(theme::kRail);
        ctx_->FillRoundedRectangle(Rounded(layout.progress, 4.0f), brush_.Get());
        brush_->SetColor(WithAlpha(theme::kBorder, 0.8f));
        ctx_->DrawRoundedRectangle(Rounded(layout.progress, 4.0f), brush_.Get(), 1.0f);
        if (model.indeterminate) {
            const double phase = std::fmod(static_cast<double>(GetTickCount64()) / 1400.0, 1.0);
            const float segW = std::max(48.0f, layout.progress.w * 0.28f);
            const float travel = layout.progress.w - segW;
            const Rect fill{layout.progress.x + static_cast<float>(phase) * travel, layout.progress.y, segW, layout.progress.h};
            brush_->SetColor(theme::kButton);
            ctx_->FillRoundedRectangle(Rounded(fill, 4.0f), brush_.Get());
        } else if (model.progress > 0.0) {
            Rect fill = layout.progress;
            fill.w = std::max(8.0f, fill.w * static_cast<float>(model.progress));
            brush_->SetColor(theme::kButton);
            ctx_->FillRoundedRectangle(Rounded(fill, 4.0f), brush_.Get());
        }
    }

    if (!model.metricsLeft.empty()) {
        DrawText(model.metricsLeft, small_.Get(), {layout.metricsRow.x, layout.metricsRow.y, layout.metricsRow.w * 0.58f, 20.0f},
                 theme::kMuted);
    }
    if (!model.metricsRight.empty()) {
        DrawText(model.metricsRight, mono_.Get(),
                 {layout.metricsRow.x + layout.metricsRow.w * 0.58f, layout.metricsRow.y + 1.0f, layout.metricsRow.w * 0.42f, 18.0f},
                 theme::kAccent, DWRITE_TEXT_ALIGNMENT_TRAILING);
    }

    for (const PlacedButton& button : layout.buttons) {
        for (const UiButton& source : model.buttons) {
            if (source.id == button.id) {
                DrawButton(source, button, hoverId, focusId);
                break;
            }
        }
    }
}

void Renderer::DrawListPage(const UiModel& model, const Layout& layout, const std::wstring& hoverId,
                            const std::wstring& focusId) {
    DrawUpdateBanner(model, layout, hoverId, focusId);
    DrawText(model.title, h1_.Get(), layout.title, theme::kText);
    DrawText(model.subtitle, small_.Get(), layout.subtitle, theme::kMuted);

    const float inlineReserve = 192.0f;
    for (std::size_t i = 0; i < model.rows.size() && i < layout.rows.size(); ++i) {
        const UiRow& row = model.rows[i];
        const Rect& rect = layout.rows[i].rect;
        const float textW = row.actionId.empty() ? rect.w : std::max(140.0f, rect.w - inlineReserve);
        DrawText(row.label, tiny_.Get(), {rect.x, rect.y + 6.0f, textW, 15.0f}, theme::kMutedDim);
        const D2D1_COLOR_F valueColor = row.emphasis ? theme::kAccent : theme::kText;
        if (row.kind == L"path") {
            DrawText(row.value, mono_.Get(), {rect.x, rect.y + 23.0f, textW, 22.0f}, valueColor);
        } else {
            DrawText(row.value, body_.Get(), {rect.x, rect.y + 22.0f, textW, 24.0f}, valueColor);
        }
        Fill({rect.x, rect.y + rect.h - 1.0f, rect.w, 1.0f}, WithAlpha(theme::kBorder, 0.70f));
    }

    for (const PlacedButton& button : layout.buttons) {
        if (button.id == L"update" && model.hasLauncherUpdate && layout.updateBanner.w > 0.0f) {
            // Check if update also lives inside rows (`update` row action); updateButton inside banner has y < contentTop
            if (button.rect.y < layout.contentTop) continue;
        }
        for (const UiButton& source : model.buttons) {
            if (source.id == button.id) {
                DrawButton(source, button, hoverId, focusId);
                break;
            }
        }
    }

    if (!model.footer.empty()) {
        DrawText(model.footer, tiny_.Get(),
                 {layout.card.x, layout.workspace.y + layout.workspace.h - 32.0f, layout.card.w, 16.0f},
                 theme::kMutedDim, DWRITE_TEXT_ALIGNMENT_LEADING);
    }
    if (!model.feedback.empty() && layout.feedbackBar.w > 0.0f) {
        DrawText(model.feedback, small_.Get(), layout.feedbackBar, theme::kOk);
    }
}

bool Renderer::Render(const UiModel& model, float width, float height, float dpi, const std::wstring& hoverId,
                      const std::wstring& focusId) {
    if (!ctx_ && !Init(hwnd_, videoWanted_)) return true;
    dpi_ = dpi;
    bool backdrop = false;
    if (video_.Running()) {
        video_.Update();
        if (ID3D11Texture2D* frame = video_.Frame()) {
            if (!videoBitmap_ || videoGeneration_ != video_.FrameGeneration()) {
                videoBitmap_.Reset();
                ComPtr<IDXGISurface> surface;
                const D2D1_BITMAP_PROPERTIES1 props = D2D1::BitmapProperties1(
                    D2D1_BITMAP_OPTIONS_NONE, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE), 96.0f, 96.0f);
                if (SUCCEEDED(frame->QueryInterface(IID_PPV_ARGS(&surface))))
                    ctx_->CreateBitmapFromDxgiSurface(surface.Get(), &props, &videoBitmap_);
                videoGeneration_ = video_.FrameGeneration();
            }
            backdrop = videoBitmap_ != nullptr;
        }
        videoStats_ = video_.Stats();
    }

    const Layout layout = ComputeLayout(model, width, height);
    ctx_->BeginDraw();
    ctx_->SetTransform(D2D1::Matrix3x2F::Identity());
    DrawBackground(width, height, dpi);
    if (model.page == Page::Main && model.showProgress) {
        DrawOperationPanel(model, layout, hoverId, focusId);
    } else if (model.page == Page::Main) {
        DrawHeroMain(model, layout, hoverId, focusId);
    } else {
        DrawListPage(model, layout, hoverId, focusId);
    }
    DrawSidebar(model, layout, hoverId, focusId);
    DrawHeader(model, layout, width, dpi, hoverId, focusId);
    (void)backdrop;
    const HRESULT drawn = ctx_->EndDraw();
    if (drawn == D2DERR_RECREATE_TARGET) {
        Shutdown();
        return true;
    }
    if (!capturePath_.empty()) {
        if (SavePng(capturePath_)) ++capturesDone_;
        else ++capturesFailed_;
        LogInfo(std::wstring(L"снимок окна: ") + (capturesFailed_ == 0 ? L"сохранён" : L"не удался"));
        capturePath_.clear();
    }
    const HRESULT shown = swap_->Present(1, 0);
    if (shown == DXGI_STATUS_OCCLUDED) return false;
    if (shown == DXGI_ERROR_DEVICE_REMOVED || shown == DXGI_ERROR_DEVICE_RESET) Shutdown();
    return true;
}

bool Renderer::SavePng(const std::wstring& path) {
    ComPtr<ID3D11Texture2D> back;
    if (!swap_ || FAILED(swap_->GetBuffer(0, IID_PPV_ARGS(&back)))) return false;
    D3D11_TEXTURE2D_DESC desc{};
    back->GetDesc(&desc);
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    desc.MiscFlags = 0;
    ComPtr<ID3D11Texture2D> staging;
    ComPtr<ID3D11DeviceContext> context;
    if (FAILED(d3d_->CreateTexture2D(&desc, nullptr, &staging))) return false;
    d3d_->GetImmediateContext(&context);
    context->CopyResource(staging.Get(), back.Get());
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped))) return false;

    bool ok = false;
    ComPtr<IWICImagingFactory> factory;
    ComPtr<IWICStream> stream;
    ComPtr<IWICBitmapEncoder> encoder;
    ComPtr<IWICBitmapFrameEncode> frame;
    ComPtr<IPropertyBag2> options;
    std::vector<BYTE> pixels(static_cast<std::size_t>(desc.Width) * desc.Height * 4);
    for (UINT y = 0; y < desc.Height; ++y) {
        const BYTE* from = static_cast<const BYTE*>(mapped.pData) + static_cast<std::size_t>(y) * mapped.RowPitch;
        BYTE* to = pixels.data() + static_cast<std::size_t>(y) * desc.Width * 4;
        std::memcpy(to, from, static_cast<std::size_t>(desc.Width) * 4);
        for (UINT x = 0; x < desc.Width; ++x) to[x * 4 + 3] = 0xFF;
    }
    WICPixelFormatGUID format = GUID_WICPixelFormat32bppBGRA;
    if (SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory))) &&
        SUCCEEDED(factory->CreateStream(&stream)) && SUCCEEDED(stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE)) &&
        SUCCEEDED(factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder)) &&
        SUCCEEDED(encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache)) && SUCCEEDED(encoder->CreateNewFrame(&frame, &options)) &&
        SUCCEEDED(frame->Initialize(options.Get())) && SUCCEEDED(frame->SetSize(desc.Width, desc.Height)) &&
        SUCCEEDED(frame->SetPixelFormat(&format)) && IsEqualGUID(format, GUID_WICPixelFormat32bppBGRA) &&
        SUCCEEDED(frame->WritePixels(desc.Height, desc.Width * 4, static_cast<UINT>(pixels.size()), pixels.data())) &&
        SUCCEEDED(frame->Commit()) && SUCCEEDED(encoder->Commit()))
        ok = true;
    context->Unmap(staging.Get(), 0);
    return ok;
}

}  // namespace blueward::ui
