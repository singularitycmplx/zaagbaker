#include "ui/assets.h"

#include <cairo.h>
#include <lunasvg.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <mutex>

#include "png_assets_generated.h"
#include "svg_assets_generated.h"

namespace zaagbaker::ui {

Vars& Vars::set(const char* name, double value) {
  // Always with a '.' decimal point, whatever locale the host has set.
  const long long milli = std::llround(value * 1000.0);
  const long long mag = milli < 0 ? -milli : milli;
  char buf[48];
  std::snprintf(buf, sizeof buf, "%s%lld.%03lld", milli < 0 ? "-" : "", mag / 1000, mag % 1000);
  return put(name, buf);
}

bool expand_asset(const char* name, const Vars& vars, std::string* out) {
  const char* src = nullptr;
  for (const auto& a : kEmbeddedAssets)
    if (std::strcmp(a.name, name) == 0) src = a.data;
  if (!src) return false;
  const std::string in(src);
  out->clear();
  std::size_t pos = 0;
  while (true) {
    const std::size_t open = in.find("{{", pos);
    if (open == std::string::npos) break;
    const std::size_t close = in.find("}}", open + 2);
    if (close == std::string::npos) return false;
    const auto it = vars.map().find(in.substr(open + 2, close - open - 2));
    if (it == vars.map().end()) return false;
    out->append(in, pos, open - pos);
    out->append(it->second);
    pos = close + 2;
  }
  out->append(in, pos, std::string::npos);
  return true;
}

Image render_asset(const char* name, const Vars& vars, double w, double h, double scale) {
  std::string svg;
  if (!expand_asset(name, vars, &svg)) {
    std::fprintf(stderr, "zaagbaker ui: cannot expand asset '%s'\n", name);
    return {};
  }
  const auto doc = lunasvg::Document::loadFromData(svg);
  if (!doc) {
    std::fprintf(stderr, "zaagbaker ui: cannot parse asset '%s'\n", name);
    return {};
  }
  Image img(static_cast<int>(std::ceil(w * scale - 1e-6)), static_cast<int>(std::ceil(h * scale - 1e-6)));
  if (img.empty()) return img;
  lunasvg::Bitmap bitmap(reinterpret_cast<uint8_t*>(img.px.data()), img.w, img.h, img.w * 4);
  // The drawing fills the requested box. Its own size may differ from the box (a template can be
  // drawn at 188 x 72 in a box of 155 x 59.36): drawing it at its own size would crop it.
  const double dw = doc->width(), dh = doc->height();
  const float sx = dw > 0 ? static_cast<float>(img.w / dw) : static_cast<float>(scale);
  const float sy = dh > 0 ? static_cast<float>(img.h / dh) : static_cast<float>(scale);
  doc->render(bitmap, lunasvg::Matrix(sx, 0.0f, 0.0f, sy, 0.0f, 0.0f));
  return img;
}

namespace {

const EmbeddedPng* find_png(const char* name) {
  for (const auto& a : kEmbeddedPngs)
    if (a.name && std::strcmp(a.name, name) == 0) return &a;
  return nullptr;
}

// Decodes a PNG once and keeps it, so every bake of every size reuses the same pixels.
const Image* embedded_png(const char* name) {
  static std::mutex mutex;
  static std::map<std::string, Image> cache;
  std::lock_guard<std::mutex> lock(mutex);
  const auto cached = cache.find(name);
  if (cached != cache.end()) return cached->second.empty() ? nullptr : &cached->second;

  const EmbeddedPng* asset = find_png(name);
  Image image;
  if (asset && asset->size) {
    struct Reader {
      const unsigned char* data;
      std::size_t size;
      std::size_t offset = 0;
    } reader{asset->data, asset->size};
    auto read = [](void* closure, unsigned char* out, unsigned int length) -> cairo_status_t {
      auto& r = *static_cast<Reader*>(closure);
      if (length > r.size - r.offset) return CAIRO_STATUS_READ_ERROR;
      std::memcpy(out, r.data + r.offset, length);
      r.offset += length;
      return CAIRO_STATUS_SUCCESS;
    };
    cairo_surface_t* surface = cairo_image_surface_create_from_png_stream(read, &reader);
    const cairo_format_t format = cairo_image_surface_get_format(surface);
    const int w = cairo_image_surface_get_width(surface), h = cairo_image_surface_get_height(surface);
    if (cairo_surface_status(surface) == CAIRO_STATUS_SUCCESS && w > 0 && h > 0 &&
        (format == CAIRO_FORMAT_ARGB32 || format == CAIRO_FORMAT_RGB24)) {
      image = Image(w, h);
      const auto* source = cairo_image_surface_get_data(surface);
      const int stride = cairo_image_surface_get_stride(surface);
      for (int y = 0; y < h; ++y) {
        std::memcpy(image.row(y), source + static_cast<std::size_t>(y) * stride, static_cast<std::size_t>(w) * 4);
        if (format == CAIRO_FORMAT_RGB24)
          for (int x = 0; x < w; ++x) image.row(y)[x] |= 0xff000000u;
      }
    } else {
      std::fprintf(stderr, "zaagbaker ui: cannot decode png '%s'\n", name);
    }
    cairo_surface_destroy(surface);
  }

  const auto inserted = cache.emplace(name, std::move(image)).first;
  return inserted->second.empty() ? nullptr : &inserted->second;
}

// A premultiplied pixel whose colour cannot exceed its alpha, which src-over then relies on.
uint32_t clamp_premultiplied(uint32_t p) {
  const uint32_t a = p >> 24;
  return (a << 24) | std::min(p & 0x00ff0000u, a << 16) | std::min(p & 0x0000ff00u, a << 8) |
         std::min(p & 0x000000ffu, a);
}

// Scales a premultiplied image with an area (box) filter: averaging keeps colour <= alpha and
// has no ringing, unlike the high quality filters of a rasteriser.
Image resize_premultiplied(const Image& src, int w, int h) {
  Image tmp(w, src.h);
  const double sx = static_cast<double>(src.w) / w;
  for (int y = 0; y < src.h; ++y) {
    const uint32_t* row = src.row(y);
    for (int x = 0; x < w; ++x) {
      const double x0 = x * sx, x1 = (x + 1) * sx;
      const int i0 = static_cast<int>(std::floor(x0));
      const int i1 = std::min(src.w, static_cast<int>(std::ceil(x1)));
      double sum[4] = {}, total = 0.0;
      for (int i = i0; i < i1; ++i) {
        const double cover = std::min(x1, i + 1.0) - std::max(x0, static_cast<double>(i));
        if (cover <= 0.0) continue;
        const uint32_t p = row[i];
        for (int c = 0; c < 4; ++c) sum[c] += (p >> (8 * c) & 255) * cover;
        total += cover;
      }
      uint32_t p = 0;
      for (int c = 0; c < 4; ++c)
        p |= static_cast<uint32_t>(std::clamp(total > 0.0 ? sum[c] / total : 0.0, 0.0, 255.0) + 0.5) << (8 * c);
      tmp.row(y)[x] = clamp_premultiplied(p);
    }
  }
  Image out(w, h);
  const double sy = static_cast<double>(src.h) / h;
  for (int y = 0; y < h; ++y) {
    const double y0 = y * sy, y1 = (y + 1) * sy;
    const int j0 = static_cast<int>(std::floor(y0));
    const int j1 = std::min(src.h, static_cast<int>(std::ceil(y1)));
    for (int x = 0; x < w; ++x) {
      double sum[4] = {}, total = 0.0;
      for (int j = j0; j < j1; ++j) {
        const double cover = std::min(y1, j + 1.0) - std::max(y0, static_cast<double>(j));
        if (cover <= 0.0) continue;
        const uint32_t p = tmp.row(j)[x];
        for (int c = 0; c < 4; ++c) sum[c] += (p >> (8 * c) & 255) * cover;
        total += cover;
      }
      uint32_t p = 0;
      for (int c = 0; c < 4; ++c)
        p |= static_cast<uint32_t>(std::clamp(total > 0.0 ? sum[c] / total : 0.0, 0.0, 255.0) + 0.5) << (8 * c);
      out.row(y)[x] = clamp_premultiplied(p);
    }
  }
  return out;
}

}  // namespace

bool png_size(const char* name, int* w, int* h) {
  const Image* image = embedded_png(name);
  if (!image) return false;
  *w = image->w;
  *h = image->h;
  return true;
}

Image render_png(const char* name, double w, double h, double scale) {
  const Image* source = embedded_png(name);
  if (!source) return {};
  const int width = static_cast<int>(std::ceil(w * scale - 1e-6));
  const int height = static_cast<int>(std::ceil(h * scale - 1e-6));
  if (width <= 0 || height <= 0) return {};
  return resize_premultiplied(*source, width, height);
}

uint64_t assets_hash() {
  uint64_t h = 1469598103934665603ull;
  for (const auto& a : kEmbeddedAssets) {
    for (const char* p = a.name; *p; ++p) h = (h ^ static_cast<unsigned char>(*p)) * 1099511628211ull;
    for (const char* p = a.data; *p; ++p) h = (h ^ static_cast<unsigned char>(*p)) * 1099511628211ull;
  }
  for (const auto& a : kEmbeddedPngs) {
    for (const char* p = a.name; *p; ++p) h = (h ^ static_cast<unsigned char>(*p)) * 1099511628211ull;
    for (std::size_t i = 0; i < a.size; ++i) h = (h ^ a.data[i]) * 1099511628211ull;
  }
  return h;
}

}  // namespace zaagbaker::ui
