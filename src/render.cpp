#include "render.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cwchar>

namespace {

inline D2D1_COLOR_F Col(float r, float g, float b, float a = 1.0f) {
  D2D1_COLOR_F c;
  c.r = r; c.g = g; c.b = b; c.a = a;
  return c;
}

inline D2D1_COLOR_F MulA(D2D1_COLOR_F c, float k) {
  c.a *= k;
  return c;
}

inline D2D1_COLOR_F Lerp(const D2D1_COLOR_F& a, const D2D1_COLOR_F& b, float t) {
  return Col(a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t, a.b + (b.b - a.b) * t, a.a + (b.a - a.a) * t);
}

inline float Clampf(float v, float lo, float hi) {
  return v < lo ? lo : (v > hi ? hi : v);
}

bool HasCJK(const std::wstring& s) {
  for (wchar_t ch : s) {
    if ((unsigned)ch >= 0x2E80) return true;
  }
  return false;
}

float SrgbToLinear(float c) {
  return c <= 0.04045f ? c / 12.92f : powf((c + 0.055f) / 1.055f, 2.4f);
}

float RelativeLuminance(const D2D1_COLOR_F& c) {
  return 0.2126f * SrgbToLinear(c.r) + 0.7152f * SrgbToLinear(c.g) + 0.0722f * SrgbToLinear(c.b);
}

}  // namespace

// Layout constants (DIP).
static const float kMargin = 28.0f;
static const float kPadX = 10.0f;
static const float kPadY = 10.0f;
static const float kTileH = 56.0f;
static const float kTilePadL = 5.0f;
static const float kTilePadR = 14.0f;
static const float kBadge = 32.0f;
static const float kBadgeGap = 10.0f;
static const float kTileGap = 6.0f;
static const float kTileMinW = 128.0f;
static const float kTileMaxW = 232.0f;
static const float kTextMinW = 44.0f;
static const float kTextMaxW = 176.0f;
static const float kTitleSize = 14.5f;
static const float kSubSize = 10.5f;
static const float kShadowOffsetY = 5.0f;

bool OverlayRenderer::Init() {
  if (ready_) return true;
  if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic_)))) {
    return false;
  }
  if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, IID_PPV_ARGS(&d2d_)))) {
    Shutdown();
    return false;
  }
  if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), (IUnknown**)&dwrite_))) {
    Shutdown();
    return false;
  }
  memDC_ = CreateCompatibleDC(nullptr);
  if (!memDC_) {
    Shutdown();
    return false;
  }
  ready_ = true;
  return true;
}

void OverlayRenderer::Shutdown() {
  ClearCache();
  if (rt_) { rt_->Release(); rt_ = nullptr; }
  if (brush_) { brush_->Release(); brush_ = nullptr; }
  if (wicBmp_) { wicBmp_->Release(); wicBmp_ = nullptr; }
  if (dib_) {
    if (oldDib_) SelectObject(memDC_, oldDib_);
    DeleteObject(dib_);
    dib_ = nullptr;
    oldDib_ = nullptr;
  }
  if (memDC_) { DeleteDC(memDC_); memDC_ = nullptr; }
  if (dwrite_) { dwrite_->Release(); dwrite_ = nullptr; }
  if (d2d_) { d2d_->Release(); d2d_ = nullptr; }
  if (wic_) { wic_->Release(); wic_ = nullptr; }
  dibBits_ = nullptr;
  bmpW_ = bmpH_ = 0;
  ready_ = false;
}

IDWriteTextFormat* OverlayRenderer::MakeFormat(const std::wstring& text, float size, int weight, bool center) {
  const wchar_t* family = HasCJK(text) ? L"Microsoft YaHei UI" : L"Segoe UI Variable Display";
  IDWriteTextFormat* fmt = nullptr;
  HRESULT hr = dwrite_->CreateTextFormat(family, nullptr, (DWRITE_FONT_WEIGHT)weight, DWRITE_FONT_STYLE_NORMAL,
                                         DWRITE_FONT_STRETCH_NORMAL, size, L"", &fmt);
  if (FAILED(hr) || !fmt) {
    family = HasCJK(text) ? L"Microsoft YaHei" : L"Segoe UI";
    hr = dwrite_->CreateTextFormat(family, nullptr, (DWRITE_FONT_WEIGHT)weight, DWRITE_FONT_STYLE_NORMAL,
                                   DWRITE_FONT_STRETCH_NORMAL, size, L"", &fmt);
    if (FAILED(hr) || !fmt) return nullptr;
  }
  fmt->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
  fmt->SetTextAlignment(center ? DWRITE_TEXT_ALIGNMENT_CENTER : DWRITE_TEXT_ALIGNMENT_LEADING);
  fmt->SetParagraphAlignment(center ? DWRITE_PARAGRAPH_ALIGNMENT_CENTER : DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
  return fmt;
}

IDWriteTextLayout* OverlayRenderer::MakeLayout(const std::wstring& text, IDWriteTextFormat* fmt, float maxW, float maxH) {
  if (!fmt) return nullptr;
  IDWriteTextLayout* layout = nullptr;
  if (FAILED(dwrite_->CreateTextLayout(text.c_str(), (UINT32)text.size(), fmt, maxW, maxH, &layout))) return nullptr;
  return layout;
}

float OverlayRenderer::MeasureText(const std::wstring& text, float size, int weight) {
  if (text.empty()) return 0.0f;
  IDWriteTextFormat* fmt = MakeFormat(text, size, weight, false);
  if (!fmt) return 0.0f;
  float w = 0.0f;
  IDWriteTextLayout* layout = MakeLayout(text, fmt, 1000.0f, 100.0f);
  if (layout) {
    DWRITE_TEXT_METRICS m;
    if (SUCCEEDED(layout->GetMetrics(&m))) w = m.widthIncludingTrailingWhitespace;
    layout->Release();
  }
  fmt->Release();
  return w;
}

void OverlayRenderer::ClearCache() {
  for (CachedText& c : cache_) {
    if (c.badge) c.badge->Release();
    if (c.title) c.title->Release();
    if (c.sub) c.sub->Release();
  }
  cache_.clear();
}

bool OverlayRenderer::ComputeLayout(const std::vector<TileView>& items, LayoutResult* out) {
  if (!ready_ || !out || items.empty()) return false;
  LayoutResult r;
  int n = (int)items.size();
  r.tiles.resize(n);
  std::vector<float> textWidths(n, 0.0f);
  float x = kMargin + kPadX;
  for (int i = 0; i < n; ++i) {
    float wt = MeasureText(items[i].title, kTitleSize, DWRITE_FONT_WEIGHT_SEMI_BOLD);
    float ws = MeasureText(items[i].subtitle, kSubSize, DWRITE_FONT_WEIGHT_NORMAL);
    float textW = Clampf(std::max(wt, ws) + 1.0f, kTextMinW, kTextMaxW);
    textWidths[i] = textW;
    float w = Clampf(kTilePadL + kBadge + kBadgeGap + textW + kTilePadR, kTileMinW, kTileMaxW);
    r.tiles[i] = D2D1::RectF(x, kMargin + kPadY, x + w, kMargin + kPadY + kTileH);
    x += w;
    if (i + 1 < n) x += kTileGap;
  }
  r.capX = kMargin;
  r.capY = kMargin;
  r.capW = (x + kPadX) - kMargin;
  r.capH = kTileH + kPadY * 2;
  r.margin = kMargin;
  r.badgeSize = kBadge;
  r.dipW = r.capW + kMargin * 2;
  r.dipH = r.capH + kMargin * 2;

  // Pre-build every text layout once; frames only draw cached layouts.
  ClearCache();
  cache_.resize(n);
  for (int i = 0; i < n; ++i) {
    const TileView& it = items[i];
    CachedText& ct = cache_[i];
    if (!it.badge.empty()) {
      float bSize = HasCJK(it.badge) ? 15.5f : (it.badge.size() <= 2 ? 13.0f : 11.5f);
      int bWeight = HasCJK(it.badge) ? DWRITE_FONT_WEIGHT_BOLD : DWRITE_FONT_WEIGHT_SEMI_BOLD;
      IDWriteTextFormat* bf = MakeFormat(it.badge, bSize, bWeight, true);
      ct.badge = MakeLayout(it.badge, bf, kBadge, kBadge);
      if (bf) bf->Release();
    }
    IDWriteTextFormat* tf = MakeFormat(it.title, kTitleSize, DWRITE_FONT_WEIGHT_SEMI_BOLD, false);
    IDWriteTextFormat* sf = MakeFormat(it.subtitle, kSubSize, DWRITE_FONT_WEIGHT_NORMAL, false);
    ct.title = MakeLayout(it.title, tf, textWidths[i] + 2.0f, 100.0f);
    ct.sub = MakeLayout(it.subtitle, sf, textWidths[i] + 2.0f, 100.0f);
    if (tf) tf->Release();
    if (sf) sf->Release();
    if (ct.title) {
      DWRITE_TEXT_METRICS m;
      if (SUCCEEDED(ct.title->GetMetrics(&m))) ct.titleH = m.height;
    }
    if (ct.sub) {
      DWRITE_TEXT_METRICS m;
      if (SUCCEEDED(ct.sub->GetMetrics(&m))) ct.subH = m.height;
    }
  }
  *out = r;
  return true;
}

bool OverlayRenderer::EnsureTarget(int wpx, int hpx) {
  if (wpx <= 0 || hpx <= 0) return false;
  if (rt_ && wicBmp_ && bmpW_ == wpx && bmpH_ == hpx) return true;

  if (rt_) { rt_->Release(); rt_ = nullptr; }
  if (brush_) { brush_->Release(); brush_ = nullptr; }
  if (wicBmp_) { wicBmp_->Release(); wicBmp_ = nullptr; }
  if (dib_) {
    if (oldDib_) { SelectObject(memDC_, oldDib_); oldDib_ = nullptr; }
    DeleteObject(dib_);
    dib_ = nullptr;
  }
  dibBits_ = nullptr;
  bmpW_ = bmpH_ = 0;

  BITMAPINFO bi;
  ZeroMemory(&bi, sizeof(bi));
  bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
  bi.bmiHeader.biWidth = wpx;
  bi.bmiHeader.biHeight = -hpx;  // top-down
  bi.bmiHeader.biPlanes = 1;
  bi.bmiHeader.biBitCount = 32;
  bi.bmiHeader.biCompression = BI_RGB;
  void* bits = nullptr;
  dib_ = CreateDIBSection(memDC_, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
  if (!dib_ || !bits) {
    snprintf(err_, sizeof(err_), "CreateDIBSection err=%lu", (unsigned long)GetLastError());
    return false;
  }
  oldDib_ = SelectObject(memDC_, dib_);
  dibBits_ = bits;

  HRESULT hr = wic_->CreateBitmap(wpx, hpx, GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnLoad, &wicBmp_);
  if (FAILED(hr)) {
    snprintf(err_, sizeof(err_), "wic CreateBitmap hr=0x%08X", (unsigned)hr);
    return false;
  }

  D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties(
      D2D1_RENDER_TARGET_TYPE_SOFTWARE,
      D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
      96.0f, 96.0f, D2D1_RENDER_TARGET_USAGE_NONE, D2D1_FEATURE_LEVEL_DEFAULT);
  hr = d2d_->CreateWicBitmapRenderTarget(wicBmp_, &props, &rt_);
  if (FAILED(hr) || !rt_) {
    snprintf(err_, sizeof(err_), "CreateWicBitmapRenderTarget hr=0x%08X", (unsigned)hr);
    if (wicBmp_) { wicBmp_->Release(); wicBmp_ = nullptr; }
    return false;
  }
  rt_->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
  rt_->SetAntialiasMode(D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
  if (FAILED(rt_->CreateSolidColorBrush(Col(1, 1, 1, 1), &brush_))) {
    snprintf(err_, sizeof(err_), "CreateSolidColorBrush failed");
    rt_->Release(); rt_ = nullptr;
    return false;
  }
  bmpW_ = wpx;
  bmpH_ = hpx;
  return true;
}

bool OverlayRenderer::Render(int wpx, int hpx, const LayoutResult& lay, const FrameParams& f) {
  if (!ready_ || !f.items || f.items->empty()) return false;
  if ((int)cache_.size() != (int)f.items->size()) {
    snprintf(err_, sizeof(err_), "text cache not prepared");
    return false;
  }
  if (!EnsureTarget(wpx, hpx)) return false;

  const int n = (int)f.items->size();
  const float A = Clampf(f.alpha, 0.0f, 1.0f);
  const bool light = f.light;

  rt_->SetDpi(f.dpi, f.dpi);
  rt_->BeginDraw();
  rt_->SetTransform(D2D1::Matrix3x2F(1, 0, 0, 1, 0, 0));
  rt_->Clear(D2D1::ColorF(0, 0, 0, 0));

  if (A > 0.001f) {
    float sc = f.scale;
    float ccx = lay.capX + lay.capW * 0.5f;
    float ccy = lay.capY + lay.capH * 0.5f;
    rt_->SetTransform(D2D1::Matrix3x2F(sc, 0, 0, sc, ccx * (1 - sc), ccy * (1 - sc) + f.translateY));

    D2D1_RECT_F cap = D2D1::RectF(lay.capX, lay.capY, lay.capX + lay.capW, lay.capY + lay.capH);
    const float R = 17.0f;

    // Soft shadow: stacked translucent rounded rects, outermost first.
    {
      const int N = 14;
      float strength = light ? 0.34f : 0.90f;
      for (int i = N; i >= 1; --i) {
        float t = (float)i / (float)N;
        float spread = t * 16.0f;
        float a = strength * powf(1.0f - t, 1.45f) * 0.115f * A;
        D2D1_RECT_F sr = D2D1::RectF(cap.left - spread, cap.top - spread + kShadowOffsetY,
                                     cap.right + spread, cap.bottom + spread + kShadowOffsetY);
        brush_->SetColor(Col(0, 0, 0, a));
        rt_->FillRoundedRectangle(D2D1::RoundedRect(sr, R + spread, R + spread), brush_);
      }
    }

    // Capsule body.
    D2D1_COLOR_F capFill = light ? Col(0.985f, 0.986f, 0.992f, 0.965f) : Col(0.106f, 0.117f, 0.140f, 0.972f);
    brush_->SetColor(MulA(capFill, A));
    rt_->FillRoundedRectangle(D2D1::RoundedRect(cap, R, R), brush_);
    brush_->SetColor(MulA(light ? Col(0.0f, 0.0f, 0.0f, 0.10f) : Col(1, 1, 1, 0.095f), A));
    rt_->DrawRoundedRectangle(D2D1::RoundedRect(cap, R, R), brush_, 1.0f);

    // Hovered tile (not selected).
    if (f.hover >= 0 && f.hover < n && f.hover != f.target) {
      brush_->SetColor(MulA(light ? Col(0, 0, 0, 0.048f) : Col(1, 1, 1, 0.055f), A));
      rt_->FillRoundedRectangle(D2D1::RoundedRect(lay.tiles[f.hover], 12.0f, 12.0f), brush_);
    }

    // Sliding selection card.
    float slideT = Clampf(f.slideT, 0.0f, 1.0f);
    bool sliding = f.slideFrom >= 0 && f.slideFrom < n && f.slideFrom != f.target;
    if (f.target >= 0 && f.target < n) {
      D2D1_RECT_F sr = lay.tiles[f.target];
      if (sliding) {
        const D2D1_RECT_F& a = lay.tiles[f.slideFrom];
        const D2D1_RECT_F& b = lay.tiles[f.target];
        sr = D2D1::RectF(a.left + (b.left - a.left) * slideT, a.top + (b.top - a.top) * slideT,
                         a.right + (b.right - a.right) * slideT, a.bottom + (b.bottom - a.bottom) * slideT);
      }
      brush_->SetColor(MulA(light ? Col(0, 0, 0, 0.060f) : Col(1, 1, 1, 0.098f), A));
      rt_->FillRoundedRectangle(D2D1::RoundedRect(sr, 12.0f, 12.0f), brush_);
      brush_->SetColor(MulA(light ? Col(0, 0, 0, 0.085f) : Col(1, 1, 1, 0.115f), A));
      rt_->DrawRoundedRectangle(D2D1::RoundedRect(sr, 12.0f, 12.0f), brush_, 1.0f);

      // Accent bar under the selected tile.
      float barW = 20.0f, barH = 2.5f;
      float bcx = (sr.left + sr.right) * 0.5f;
      float bcy = sr.bottom - 6.0f - barH * 0.5f;
      D2D1_RECT_F bar = D2D1::RectF(bcx - barW * 0.5f, bcy - barH * 0.5f, bcx + barW * 0.5f, bcy + barH * 0.5f);
      brush_->SetColor(MulA(f.accent, A));
      rt_->FillRoundedRectangle(D2D1::RoundedRect(bar, barH * 0.5f, barH * 0.5f), brush_);
    }

    // Badge / text palette.
    const float accLum = RelativeLuminance(f.accent);
    D2D1_COLOR_F accentGlyph = accLum > 0.30f ? Col(0.035f, 0.075f, 0.095f) : Col(0.97f, 0.98f, 0.99f);
    D2D1_COLOR_F accentStroke = Col(1, 1, 1, 0.26f);
    D2D1_COLOR_F badgeBase = light ? Col(0.900f, 0.915f, 0.945f) : Col(0.205f, 0.228f, 0.272f);
    D2D1_COLOR_F badgeBaseStroke = light ? Col(0, 0, 0, 0.115f) : Col(1, 1, 1, 0.135f);
    D2D1_COLOR_F glyphBase = light ? Col(0.20f, 0.23f, 0.28f) : Col(0.90f, 0.92f, 0.955f);
    D2D1_COLOR_F titleBase = light ? Col(0.085f, 0.10f, 0.125f) : Col(0.935f, 0.945f, 0.965f);
    D2D1_COLOR_F titleSel = light ? Col(0.03f, 0.045f, 0.06f) : Col(1, 1, 1, 1);
    D2D1_COLOR_F subCol = light ? Col(0.37f, 0.42f, 0.49f) : Col(0.585f, 0.625f, 0.690f);

    for (int i = 0; i < n; ++i) {
      const TileView& it = (*f.items)[i];
      const D2D1_RECT_F& tr = lay.tiles[i];
      const CachedText& ct = cache_[i];

      float s = 0.0f;
      if (i == f.target) {
        s = sliding ? slideT : 1.0f;
      } else if (sliding && i == f.slideFrom) {
        s = 1.0f - slideT;
      }

      const float b = lay.badgeSize;
      const float bx = tr.left + kTilePadL + (kBadge - b) * 0.5f;
      const float by = (tr.top + tr.bottom) * 0.5f - b * 0.5f;
      const float brR = b * 0.27f;
      D2D1_RECT_F br = D2D1::RectF(bx, by, bx + b, by + b);

      brush_->SetColor(MulA(Lerp(badgeBase, f.accent, s), A));
      rt_->FillRoundedRectangle(D2D1::RoundedRect(br, brR, brR), brush_);
      brush_->SetColor(MulA(Lerp(badgeBaseStroke, accentStroke, s), A));
      rt_->DrawRoundedRectangle(D2D1::RoundedRect(br, brR, brR), brush_, 1.0f);

      if (ct.badge) {
        brush_->SetColor(MulA(Lerp(glyphBase, accentGlyph, s), A));
        rt_->DrawTextLayout(D2D1::Point2F(br.left, br.top), ct.badge, brush_, D2D1_DRAW_TEXT_OPTIONS_NONE);
      }

      const float textX = tr.left + kTilePadL + kBadge + kBadgeGap;
      const float gap = it.subtitle.empty() ? 0.0f : 2.0f;
      const float total = ct.titleH + gap + ct.subH;
      const float y0 = (tr.top + tr.bottom) * 0.5f - total * 0.5f + 0.5f;
      if (ct.title) {
        brush_->SetColor(MulA(Lerp(titleBase, titleSel, s), A));
        rt_->DrawTextLayout(D2D1::Point2F(textX, y0), ct.title, brush_, D2D1_DRAW_TEXT_OPTIONS_NONE);
      }
      if (ct.sub && !it.subtitle.empty()) {
        brush_->SetColor(MulA(subCol, A));
        rt_->DrawTextLayout(D2D1::Point2F(textX, y0 + ct.titleH + gap), ct.sub, brush_, D2D1_DRAW_TEXT_OPTIONS_NONE);
      }
    }
  }

  HRESULT hr = rt_->EndDraw();
  if (FAILED(hr)) {
    snprintf(err_, sizeof(err_), "EndDraw hr=0x%08X", (unsigned)hr);
    // Device loss or equivalent: drop the target, retry on next frame.
    if (rt_) { rt_->Release(); rt_ = nullptr; }
    if (brush_) { brush_->Release(); brush_ = nullptr; }
    if (wicBmp_) { wicBmp_->Release(); wicBmp_ = nullptr; }
    bmpW_ = bmpH_ = 0;
    return false;
  }

  WICRect rc;
  rc.X = 0; rc.Y = 0; rc.Width = wpx; rc.Height = hpx;
  hr = wicBmp_->CopyPixels(&rc, wpx * 4, (UINT)(wpx * 4 * hpx), (BYTE*)dibBits_);
  if (FAILED(hr)) snprintf(err_, sizeof(err_), "CopyPixels hr=0x%08X", (unsigned)hr);
  return SUCCEEDED(hr);
}

bool OverlayRenderer::Present(HWND hwnd, int x, int y, int wpx, int hpx) {
  if (!ready_ || !memDC_ || !dib_ || bmpW_ != wpx || bmpH_ != hpx) return false;
  POINT ptDst;
  ptDst.x = x; ptDst.y = y;
  POINT ptSrc;
  ptSrc.x = 0; ptSrc.y = 0;
  SIZE sz;
  sz.cx = wpx; sz.cy = hpx;
  BLENDFUNCTION blend;
  blend.BlendOp = AC_SRC_OVER;
  blend.BlendFlags = 0;
  blend.SourceConstantAlpha = 255;
  blend.AlphaFormat = AC_SRC_ALPHA;
  BOOL ok = UpdateLayeredWindow(hwnd, nullptr, &ptDst, &sz, memDC_, &ptSrc, 0, &blend, ULW_ALPHA);
  if (!ok) snprintf(err_, sizeof(err_), "UpdateLayeredWindow err=%lu", (unsigned long)GetLastError());
  return ok != FALSE;
}