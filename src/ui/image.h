// A block of premultiplied ARGB32 pixels (cairo's CAIRO_FORMAT_ARGB32, and uploadable to
// OpenGL as BGRA / UNSIGNED_INT_8_8_8_8_REV), plus the few compositing operations baking needs.
#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

#include "ui/theme.h"

namespace zaagbaker::ui {

struct Image {
  int w = 0, h = 0;
  std::vector<uint32_t> px;  // w * h, no padding

  Image() = default;
  Image(int width, int height) : w(width), h(height), px(static_cast<std::size_t>(width) * height, 0u) {}
  bool empty() const { return px.empty(); }
  uint32_t* row(int y) { return px.data() + static_cast<std::size_t>(y) * w; }
  const uint32_t* row(int y) const { return px.data() + static_cast<std::size_t>(y) * w; }
};

// A premultiplied pixel from a plain colour and an extra coverage 0..1.
uint32_t premultiplied(const Color& c, double coverage = 1.0);

// src over dst, with src's top left corner at (x, y). Clipped to dst.
void composite(Image& dst, const Image& src, int x, int y, double opacity = 1.0);

// Approximate Gaussian blur: three box passes in each direction. Edges repeat.
void blur(Image& img, int radius);
void blur_mask(std::vector<uint8_t>& mask, int w, int h, int radius);  // one byte per pixel

// Shrinks by an integer factor (averaging), and enlarges again to w x h (bilinear).
Image downsample(const Image& img, int factor);
Image upsample(const Image& img, int w, int h);

// Coverage 0..1 of the pixel centre (x + 0.5, y + 0.5) by a rounded rectangle, anti-aliased.
double round_rect_coverage(double x, double y, double rx, double ry, double rw, double rh, double corner);

}  // namespace zaagbaker::ui
