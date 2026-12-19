// Direct2D / DirectWrite software renderer for the KeySwitch overlay.
// Draws the whole capsule (shadow, tiles, text) into a premultiplied 32bpp WIC bitmap
// and pushes it to a layered window via UpdateLayeredWindow.
#pragma once
#include <windows.h>
#include <d2d1.h>
#include <d2d1helper.h>
#include <dwrite.h>
#include <wincodec.h>
#include <string>
#include <vector>

struct TileView {
  std::wstring badge;
  std::wstring title;
  std::wstring subtitle;
};

struct LayoutResult {
  float dipW = 0, dipH = 0;          // full window size (DIP), shadow margins included
  float margin = 28;                 // DIP margin around the capsule
  float capX = 0, capY = 0, capW = 0, capH = 0;  // capsule rect (DIP, window space)
  float badgeSize = 32;
  std::vector<D2D1_RECT_F> tiles;    // tile rects (DIP, window space)
};

struct FrameParams {
  const std::vector<TileView>* items = nullptr;
  int target = -1;        // selected tile
  int slideFrom = -1;     // previously selected tile (for sliding highlight), -1 = none
  float slideT = 1.0f;    // 0..1 eased progress from slideFrom to target
  int hover = -1;         // hovered tile (mouse), -1 = none
  float alpha = 1.0f;     // global opacity 0..1
  float translateY = 0.0f;// entrance offset, DIP (positive = lower)
  float scale = 1.0f;     // entrance scale around bottom-center of capsule
  bool light = false;     // light system theme
  D2D1_COLOR_F accent = {0.0f, 0.60f, 0.83f, 1.0f};
  float dpi = 96.0f;
};

class OverlayRenderer {
 public:
  bool Init();
  void Shutdown();
  bool Ready() const { return ready_; }

  // Measures items with DirectWrite, computes capsule + tile geometry (DIP) and caches all
  // text layouts so per-frame rendering does no text layout work at all.
  bool ComputeLayout(const std::vector<TileView>& items, LayoutResult* out);

  // Renders one frame into the internal bitmap (pixel size wpx x hpx).
  bool Render(int wpx, int hpx, const LayoutResult& lay, const FrameParams& f);

  // Presents the last rendered bitmap to the layered window at screen (x, y).
  bool Present(HWND hwnd, int x, int y, int wpx, int hpx);
  const char* LastError() const { return err_; }

 private:
  struct CachedText {
    IDWriteTextLayout* badge = nullptr;
    IDWriteTextLayout* title = nullptr;
    IDWriteTextLayout* sub = nullptr;
    float titleH = 0.0f;
    float subH = 0.0f;
  };
  void ClearCache();

 private:
  char err_[160] = {};

 private:
  bool EnsureTarget(int wpx, int hpx);
  IDWriteTextFormat* MakeFormat(const std::wstring& text, float size, int weight, bool center);
  IDWriteTextLayout* MakeLayout(const std::wstring& text, IDWriteTextFormat* fmt, float maxW, float maxH);
  float MeasureText(const std::wstring& text, float size, int weight);

  std::vector<CachedText> cache_;
  bool ready_ = false;
  ID2D1Factory* d2d_ = nullptr;
  IDWriteFactory* dwrite_ = nullptr;
  IWICImagingFactory* wic_ = nullptr;
  IWICBitmap* wicBmp_ = nullptr;
  ID2D1RenderTarget* rt_ = nullptr;
  ID2D1SolidColorBrush* brush_ = nullptr;
  HDC memDC_ = nullptr;
  HBITMAP dib_ = nullptr;
  HGDIOBJ oldDib_ = nullptr;
  void* dibBits_ = nullptr;
  int bmpW_ = 0, bmpH_ = 0;
};