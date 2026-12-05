#include "ui/image.h"

#include <algorithm>
#include <cmath>
#include <vector>

namespace zaagbaker::ui {

uint32_t premultiplied(const Color& c, double coverage) {
  const double a = std::clamp(c.a * coverage, 0.0, 1.0);
  auto byte = [](double v) { return static_cast<uint32_t>(std::clamp(v, 0.0, 1.0) * 255.0 + 0.5); };
  return (byte(a) << 24) | (byte(c.r * a) << 16) | (byte(c.g * a) << 8) | byte(c.b * a);
}

namespace {

// All four channels of a premultiplied pixel times k / 255, rounded.
inline uint32_t scaled(uint32_t p, uint32_t k) {
  uint32_t rb = (p & 0x00FF00FFu) * k + 0x00800080u;
  uint32_t ag = ((p >> 8) & 0x00FF00FFu) * k + 0x00800080u;
  rb = ((rb + ((rb >> 8) & 0x00FF00FFu)) >> 8) & 0x00FF00FFu;
  ag = (ag + ((ag >> 8) & 0x00FF00FFu)) & 0xFF00FF00u;
  return rb | ag;
}

// One box blur pass along every row (horizontal), for channels stored as `Channels` bytes.
template <int Channels>
void box_rows(const uint8_t* in, uint8_t* out, int w, int h, int r) {
  const uint32_t inv = (1u << 22) / (2 * r + 1);
  for (int y = 0; y < h; ++y) {
    const uint8_t* s = in + static_cast<std::size_t>(y) * w * Channels;
    uint8_t* d = out + static_cast<std::size_t>(y) * w * Channels;
    uint32_t sum[Channels] = {};
    for (int i = -r; i <= r; ++i)
      for (int c = 0; c < Channels; ++c) sum[c] += s[std::clamp(i, 0, w - 1) * Channels + c];
    for (int x = 0; x < w; ++x) {
      const int add = std::min(x + r + 1, w - 1) * Channels, drop = std::max(x - r, 0) * Channels;
      for (int c = 0; c < Channels; ++c) {
        d[x * Channels + c] = static_cast<uint8_t>((sum[c] * inv + (1u << 21)) >> 22);
        sum[c] += s[add + c] - s[drop + c];
      }
    }
  }
}

// The same down every column, walking the image row by row so the cache (and the compiler's
// vectoriser) can keep up.
void box_columns(const uint8_t* in, uint8_t* out, int stride, int h, int r) {
  const uint32_t inv = (1u << 22) / (2 * r + 1);
  std::vector<uint32_t> sum(stride, 0u);
  auto row = [&](int y) { return in + static_cast<std::size_t>(std::clamp(y, 0, h - 1)) * stride; };
  for (int i = -r; i <= r; ++i) {
    const uint8_t* s = row(i);
    for (int x = 0; x < stride; ++x) sum[x] += s[x];
  }
  for (int y = 0; y < h; ++y) {
    uint8_t* d = out + static_cast<std::size_t>(y) * stride;
    const uint8_t *add = row(y + r + 1), *drop = row(y - r);
    uint32_t* acc = sum.data();
    for (int x = 0; x < stride; ++x) {
      d[x] = static_cast<uint8_t>((acc[x] * inv + (1u << 21)) >> 22);
      acc[x] += add[x] - drop[x];
    }
  }
}

template <int Channels>
void blur_bytes(uint8_t* data, int w, int h, int radius) {
  std::vector<uint8_t> tmp(static_cast<std::size_t>(w) * h * Channels);
  for (int pass = 0; pass < 3; ++pass) {
    box_rows<Channels>(data, tmp.data(), w, h, radius);
    box_columns(tmp.data(), data, w * Channels, h, radius);
  }
}

}  // namespace

void composite(Image& dst, const Image& src, int x, int y, double opacity) {
  const uint32_t k = static_cast<uint32_t>(std::clamp(opacity, 0.0, 1.0) * 255.0 + 0.5);
  const int x0 = std::max(0, -x), x1 = std::min(src.w, dst.w - x);
  const int y0 = std::max(0, -y), y1 = std::min(src.h, dst.h - y);
  for (int sy = y0; sy < y1; ++sy) {
    const uint32_t* s = src.row(sy);
    uint32_t* d = dst.row(sy + y) + x;
    for (int sx = x0; sx < x1; ++sx) {
      uint32_t p = s[sx];
      if (k != 255) p = scaled(p, k);
      const uint32_t a = p >> 24;
      if (a == 0 && p == 0) continue;
      d[sx] = a == 255 ? p : p + scaled(d[sx], 255 - a);
    }
  }
}

void blur(Image& img, int radius) {
  if (radius < 1 || img.empty()) return;
  blur_bytes<4>(reinterpret_cast<uint8_t*>(img.px.data()), img.w, img.h, radius);
}

void blur_mask(std::vector<uint8_t>& mask, int w, int h, int radius) {
  if (radius < 1 || mask.empty()) return;
  blur_bytes<1>(mask.data(), w, h, radius);
}

Image downsample(const Image& img, int factor) {
  Image out(std::max(1, (img.w + factor - 1) / factor), std::max(1, (img.h + factor - 1) / factor));
  for (int y = 0; y < out.h; ++y) {
    for (int x = 0; x < out.w; ++x) {
      uint32_t sum[4] = {0, 0, 0, 0}, n = 0;
      for (int sy = y * factor; sy < std::min(img.h, (y + 1) * factor); ++sy) {
        for (int sx = x * factor; sx < std::min(img.w, (x + 1) * factor); ++sx, ++n) {
          const uint32_t p = img.row(sy)[sx];
          for (int c = 0; c < 4; ++c) sum[c] += p >> (8 * c) & 255;
        }
      }
      uint32_t p = 0;
      for (int c = 0; c < 4; ++c) p |= (n ? (sum[c] + n / 2) / n : 0) << (8 * c);
      out.row(y)[x] = p;
    }
  }
  return out;
}

Image upsample(const Image& img, int w, int h) {
  Image out(w, h);
  const double kx = static_cast<double>(img.w) / w, ky = static_cast<double>(img.h) / h;
  for (int y = 0; y < h; ++y) {
    const double fy = std::clamp((y + 0.5) * ky - 0.5, 0.0, img.h - 1.0);
    const int y0 = static_cast<int>(fy), y1 = std::min(y0 + 1, img.h - 1);
    const uint32_t wy = static_cast<uint32_t>((fy - y0) * 256.0);
    for (int x = 0; x < w; ++x) {
      const double fx = std::clamp((x + 0.5) * kx - 0.5, 0.0, img.w - 1.0);
      const int x0 = static_cast<int>(fx), x1 = std::min(x0 + 1, img.w - 1);
      const uint32_t wx = static_cast<uint32_t>((fx - x0) * 256.0);
      const uint32_t p00 = img.row(y0)[x0], p01 = img.row(y0)[x1], p10 = img.row(y1)[x0], p11 = img.row(y1)[x1];
      uint32_t p = 0;
      for (int c = 0; c < 32; c += 8) {
        const uint32_t top = (p00 >> c & 255) * (256 - wx) + (p01 >> c & 255) * wx;
        const uint32_t bot = (p10 >> c & 255) * (256 - wx) + (p11 >> c & 255) * wx;
        p |= (((top * (256 - wy) + bot * wy) + 32768) >> 16) << c;
      }
      out.row(y)[x] = p;
    }
  }
  return out;
}

double round_rect_coverage(double x, double y, double rx, double ry, double rw, double rh, double corner) {
  const double hw = rw * 0.5, hh = rh * 0.5;
  const double r = std::min({corner, hw, hh});
  const double qx = std::fabs(x + 0.5 - (rx + hw)) - (hw - r);
  const double qy = std::fabs(y + 0.5 - (ry + hh)) - (hh - r);
  const double dist = std::hypot(std::max(qx, 0.0), std::max(qy, 0.0)) + std::min(std::max(qx, qy), 0.0) - r;
  return std::clamp(0.5 - dist, 0.0, 1.0);
}

}  // namespace zaagbaker::ui
