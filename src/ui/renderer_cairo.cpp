// M_PI on MSVC needs this before <cmath> is included.
#ifndef _USE_MATH_DEFINES
#define _USE_MATH_DEFINES
#endif

#include "ui/renderer_cairo.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <utility>

namespace zaagbaker::ui {
namespace {

// A cairo surface over an image's own pixels. Cairo only reads it when it is a source.
cairo_surface_t* wrap(const Image& img) {
  auto* data = reinterpret_cast<unsigned char*>(const_cast<uint32_t*>(img.px.data()));
  return cairo_image_surface_create_for_data(data, CAIRO_FORMAT_ARGB32, img.w, img.h, img.w * 4);
}

}  // namespace

CairoRenderer::CairoRenderer(cairo_surface_t* target, double scale)
    : target_(target), cr_(cairo_create(target)), scale_(scale) {
  cairo_scale(cr_, scale_, scale_);
}

CairoRenderer::CairoRenderer(cairo_surface_t* target, double scale, int ox, int oy)
    : target_(target), cr_(cairo_create(target)), scale_(scale), ox_(ox), oy_(oy) {
  cairo_translate(cr_, -ox, -oy);
  cairo_scale(cr_, scale_, scale_);
}

CairoRenderer::~CairoRenderer() {
  for (auto& [id, layer] : layers_) cairo_surface_destroy(layer.surface);
  cairo_destroy(cr_);
}

void CairoRenderer::push_clip(const Rect* rects, std::size_t n) {
  cairo_save(cr_);
  cairo_matrix_t logical;
  cairo_get_matrix(cr_, &logical);
  cairo_identity_matrix(cr_);
  cairo_new_path(cr_);
  for (std::size_t i = 0; i < n; ++i) {
    const double x0 = std::floor(rects[i].x * scale_), y0 = std::floor(rects[i].y * scale_);
    const double x1 = std::ceil((rects[i].x + rects[i].w) * scale_), y1 = std::ceil((rects[i].y + rects[i].h) * scale_);
    cairo_rectangle(cr_, x0 - ox_, y0 - oy_, x1 - x0, y1 - y0);
  }
  cairo_clip(cr_);
  cairo_set_matrix(cr_, &logical);
}

void CairoRenderer::pop_clip() { cairo_restore(cr_); }

void CairoRenderer::begin_opacity() {
  cairo_surface_flush(target_);
  const int bytes = cairo_image_surface_get_stride(target_) * cairo_image_surface_get_height(target_);
  const unsigned char* data = cairo_image_surface_get_data(target_);
  opacity_under_.emplace_back(data, data + bytes);
}

// Groups nest: a dialog's group inside the browser's is blended over what the browser drew so far.
void CairoRenderer::end_opacity(double opacity) {
  if (opacity_under_.empty()) return;
  cairo_surface_flush(target_);
  unsigned char* data = cairo_image_surface_get_data(target_);
  const std::vector<unsigned char>& under = opacity_under_.back();
  const int keep = static_cast<int>(std::clamp(opacity, 0.0, 1.0) * 256.0 + 0.5);
  for (std::size_t i = 0; i < under.size(); ++i)
    data[i] = static_cast<unsigned char>((data[i] * keep + under[i] * (256 - keep) + 128) / 256);
  cairo_surface_mark_dirty(target_);
  opacity_under_.pop_back();
}

// Only the two strips are touched: they are copied before the drawing and mixed back after it.
// Where nothing was drawn (outside a clip) a pixel equals its copy and stays exactly as it was.
void CairoRenderer::begin_fade(const Rect& area, double depth) {
  strips_.clear();
  if (cairo_surface_get_type(target_) != CAIRO_SURFACE_TYPE_IMAGE) return;
  cairo_surface_flush(target_);
  const unsigned char* data = cairo_image_surface_get_data(target_);
  const int stride = cairo_image_surface_get_stride(target_);
  const int width = cairo_image_surface_get_width(target_), height = cairo_image_surface_get_height(target_);
  const int x0 = std::clamp(static_cast<int>(std::floor(area.x * scale_)) - ox_, 0, width);
  const int x1 = std::clamp(static_cast<int>(std::ceil((area.x + area.w) * scale_)) - ox_, 0, width);
  const double top = area.y * scale_, bottom = (area.y + area.h) * scale_;
  const double reach = std::max(1.0, depth * scale_);
  for (const bool upper : {true, false}) {
    // One row beyond the edge as well: cairo can put a row of a glyph there despite the clip,
    // and a partial repaint would pile it up. Such a row is restored (nothing is kept of it).
    const int first = static_cast<int>(upper ? std::floor(top) - 1 : std::floor(bottom - reach));
    const int last = static_cast<int>(upper ? std::ceil(top + reach) : std::ceil(bottom) + 1);
    Strip strip;
    strip.x = x0;
    strip.y = std::clamp(first - oy_, 0, height);
    strip.w = x1 - x0;
    strip.h = std::clamp(last - oy_, 0, height) - strip.y;
    if (strip.w <= 0 || strip.h <= 0) continue;
    for (int row = 0; row < strip.h; ++row) {
      // How far the middle of this row of pixels is from the edge.
      const double middle = strip.y + oy_ + row + 0.5;
      const double in = upper ? middle - top : bottom - middle;
      // The outermost row is fully gone.
      strip.keep.push_back(static_cast<int>(std::lround(std::clamp((in - 0.5) / reach, 0.0, 1.0) * 256.0)));
    }
    strip.under.resize(static_cast<std::size_t>(strip.w) * strip.h);
    for (int row = 0; row < strip.h; ++row)
      std::memcpy(strip.under.data() + static_cast<std::size_t>(row) * strip.w,
                  data + static_cast<std::size_t>(strip.y + row) * stride + 4 * static_cast<std::size_t>(strip.x),
                  4 * static_cast<std::size_t>(strip.w));
    strips_.push_back(std::move(strip));
  }
}

void CairoRenderer::end_fade() {
  if (strips_.empty()) return;
  cairo_surface_flush(target_);
  unsigned char* data = cairo_image_surface_get_data(target_);
  const int stride = cairo_image_surface_get_stride(target_);
  for (const Strip& strip : strips_) {
    for (int row = 0; row < strip.h; ++row) {
      const uint32_t keep = static_cast<uint32_t>(strip.keep[row]);
      if (keep >= 256) continue;
      auto* over = reinterpret_cast<uint32_t*>(data + static_cast<std::size_t>(strip.y + row) * stride) + strip.x;
      const uint32_t* under = strip.under.data() + static_cast<std::size_t>(row) * strip.w;
      for (int x = 0; x < strip.w; ++x) {
        const uint32_t a = under[x], b = over[x];
        if (a == b) continue;
        uint32_t out = 0;
        for (int c = 0; c < 32; c += 8) out |= (((a >> c & 255) * (256 - keep) + (b >> c & 255) * keep + 128) >> 8) << c;
        over[x] = out;
      }
    }
    cairo_surface_mark_dirty_rectangle(target_, strip.x, strip.y, strip.w, strip.h);
  }
  strips_.clear();
}

void CairoRenderer::backdrop(const Image& img) {
  if (img.empty()) return;
  cairo_surface_t* s = wrap(img);
  cairo_save(cr_);
  cairo_identity_matrix(cr_);
  cairo_set_operator(cr_, CAIRO_OPERATOR_SOURCE);
  cairo_set_source_surface(cr_, s, -ox_, -oy_);
  cairo_rectangle(cr_, -ox_, -oy_, img.w, img.h);
  cairo_fill(cr_);
  cairo_restore(cr_);
  cairo_surface_destroy(s);
}

void CairoRenderer::cached(int id, const Rect& bounds, uint64_t version,
                           const std::function<void(Renderer&)>& paint) {
  const int x = static_cast<int>(std::floor(bounds.x * scale_)), y = static_cast<int>(std::floor(bounds.y * scale_));
  // Moved by whole device pixels (a scroll), the stored picture is still exact. Moved by a part
  // of one, it is drawn again.
  const double phase_x = bounds.x * scale_ - x, phase_y = bounds.y * scale_ - y;
  Layer& layer = layers_[id];
  if (!layer.surface || layer.version != version || std::fabs(layer.phase_x - phase_x) > 1e-6 ||
      std::fabs(layer.phase_y - phase_y) > 1e-6) {
    if (layer.surface) cairo_surface_destroy(layer.surface);
    const int w = static_cast<int>(std::ceil((bounds.x + bounds.w) * scale_)) - x;
    const int h = static_cast<int>(std::ceil((bounds.y + bounds.h) * scale_)) - y;
    layer.surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, std::max(1, w), std::max(1, h));
    layer.version = version;
    layer.phase_x = phase_x;
    layer.phase_y = phase_y;
    CairoRenderer inner(layer.surface, scale_, x, y);
    paint(inner);
    cairo_surface_flush(layer.surface);
  }
  cairo_save(cr_);
  cairo_identity_matrix(cr_);
  cairo_set_source_surface(cr_, layer.surface, x - ox_, y - oy_);
  cairo_rectangle(cr_, x - ox_, y - oy_, cairo_image_surface_get_width(layer.surface),
                  cairo_image_surface_get_height(layer.surface));
  cairo_fill(cr_);
  cairo_restore(cr_);
}

void CairoRenderer::source(const Color& c) { cairo_set_source_rgba(cr_, c.r, c.g, c.b, c.a); }

void CairoRenderer::path(const Rect& r, double corner) {
  cairo_new_path(cr_);
  const double c = std::max(0.0, std::min({corner, r.w / 2, r.h / 2}));
  if (c <= 0.0) {
    cairo_rectangle(cr_, r.x, r.y, r.w, r.h);
    return;
  }
  cairo_arc(cr_, r.x + r.w - c, r.y + c, c, -M_PI / 2, 0);
  cairo_arc(cr_, r.x + r.w - c, r.y + r.h - c, c, 0, M_PI / 2);
  cairo_arc(cr_, r.x + c, r.y + r.h - c, c, M_PI / 2, M_PI);
  cairo_arc(cr_, r.x + c, r.y + c, c, M_PI, 3 * M_PI / 2);
  cairo_close_path(cr_);
}

void CairoRenderer::clear(const Color& c) {
  source(c);
  cairo_paint(cr_);
}

void CairoRenderer::blit(const Image& img, double dx, double dy, double alpha) {
  cairo_surface_t* s = wrap(img);
  cairo_save(cr_);
  cairo_identity_matrix(cr_);
  const double x = std::round(dx) - ox_, y = std::round(dy) - oy_;
  cairo_set_source_surface(cr_, s, x, y);
  cairo_rectangle(cr_, x, y, img.w, img.h);
  cairo_clip(cr_);
  if (alpha >= 1.0) cairo_paint(cr_);
  else cairo_paint_with_alpha(cr_, alpha);
  cairo_restore(cr_);
  cairo_surface_destroy(s);
}

void CairoRenderer::image(const Image& img, double x, double y, double alpha) {
  if (!img.empty()) blit(img, x * scale_, y * scale_, alpha);
}

void CairoRenderer::image_clipped(const Image& img, double x, double y, const Rect& clip) {
  if (img.empty() || clip.w <= 0 || clip.h <= 0) return;
  cairo_save(cr_);
  path(clip, 0.0);
  cairo_clip(cr_);
  blit(img, x * scale_, y * scale_, 1.0);
  cairo_restore(cr_);
}

void CairoRenderer::image_wedge(const Image& img, double x, double y, double cx, double cy, double radius, double a0,
                                double a1) {
  if (img.empty() || a1 <= a0) return;
  cairo_save(cr_);
  cairo_new_path(cr_);
  cairo_move_to(cr_, cx, cy);
  cairo_arc(cr_, cx, cy, radius, a0, a1);
  cairo_close_path(cr_);
  cairo_clip(cr_);
  blit(img, x * scale_, y * scale_, 1.0);
  cairo_restore(cr_);
}

void CairoRenderer::image_rotated(const Image& img, double cx, double cy, double angle) {
  if (img.empty()) return;
  cairo_surface_t* s = wrap(img);
  cairo_save(cr_);
  cairo_identity_matrix(cr_);
  cairo_translate(cr_, cx * scale_ - ox_, cy * scale_ - oy_);
  cairo_rotate(cr_, angle);
  cairo_set_source_surface(cr_, s, -img.w / 2.0, -img.h / 2.0);
  cairo_pattern_set_filter(cairo_get_source(cr_), CAIRO_FILTER_BILINEAR);
  cairo_paint(cr_);
  cairo_restore(cr_);
  cairo_surface_destroy(s);
}

void CairoRenderer::image_scaled(const Image& img, const Rect& dst, double corner) {
  if (img.empty() || dst.w <= 0 || dst.h <= 0) return;
  cairo_surface_t* s = wrap(img);
  cairo_save(cr_);
  path(dst, corner);
  cairo_clip(cr_);
  cairo_translate(cr_, dst.x, dst.y);
  cairo_scale(cr_, dst.w / img.w, dst.h / img.h);
  cairo_set_source_surface(cr_, s, 0, 0);
  cairo_pattern_set_filter(cairo_get_source(cr_), CAIRO_FILTER_BILINEAR);
  cairo_pattern_set_extend(cairo_get_source(cr_), CAIRO_EXTEND_PAD);
  cairo_paint(cr_);
  cairo_restore(cr_);
  cairo_surface_destroy(s);
}

void CairoRenderer::fill(const Rect& r, double corner, const Color& c) {
  if (r.w <= 0 || r.h <= 0) return;
  path(r, corner);
  source(c);
  cairo_fill(cr_);
}

void CairoRenderer::stroke(const Rect& r, double corner, const Color& c, double width) {
  path(r, corner);
  source(c);
  cairo_set_line_width(cr_, width);
  cairo_stroke(cr_);
}

void CairoRenderer::polyline(const Point* pts, std::size_t n, const Color& c, double width) {
  if (n < 2) return;
  cairo_new_path(cr_);
  cairo_move_to(cr_, pts[0].x, pts[0].y);
  for (std::size_t i = 1; i < n; ++i) cairo_line_to(cr_, pts[i].x, pts[i].y);
  source(c);
  cairo_set_line_width(cr_, width);
  cairo_set_line_cap(cr_, CAIRO_LINE_CAP_ROUND);
  cairo_set_line_join(cr_, CAIRO_LINE_JOIN_ROUND);
  cairo_stroke(cr_);
}

void CairoRenderer::area(const Point* pts, std::size_t n, double baseline, const Color& top, const Color& bottom) {
  if (n < 2) return;
  double lo = baseline, hi = baseline;
  cairo_new_path(cr_);
  cairo_move_to(cr_, pts[0].x, baseline);
  for (std::size_t i = 0; i < n; ++i) {
    cairo_line_to(cr_, pts[i].x, pts[i].y);
    lo = std::min(lo, pts[i].y);
    hi = std::max(hi, pts[i].y);
  }
  cairo_line_to(cr_, pts[n - 1].x, baseline);
  cairo_close_path(cr_);
  if (top == bottom) {
    source(top);
    cairo_fill(cr_);
    return;
  }
  cairo_pattern_t* g = cairo_pattern_create_linear(0, lo, 0, std::max(hi, lo + 1.0));
  cairo_pattern_add_color_stop_rgba(g, 0.0, top.r, top.g, top.b, top.a);
  cairo_pattern_add_color_stop_rgba(g, 1.0, bottom.r, bottom.g, bottom.b, bottom.a);
  cairo_set_source(cr_, g);
  cairo_fill(cr_);
  cairo_pattern_destroy(g);
}

void CairoRenderer::circle(double cx, double cy, double r, const Color& c) {
  cairo_new_path(cr_);
  cairo_arc(cr_, cx, cy, r, 0, 2 * M_PI);
  source(c);
  cairo_fill(cr_);
}

void CairoRenderer::arc(double cx, double cy, double r, double a0, double a1, const Color& c, double width) {
  cairo_new_path(cr_);
  cairo_arc(cr_, cx, cy, r, a0, a1);
  source(c);
  cairo_set_line_width(cr_, width);
  cairo_set_line_cap(cr_, CAIRO_LINE_CAP_ROUND);
  cairo_stroke(cr_);
}

void CairoRenderer::text(double x, double y, const char* s, const TextStyle& style) {
  cairo_select_font_face(cr_, "sans-serif", CAIRO_FONT_SLANT_NORMAL,
                         style.bold ? CAIRO_FONT_WEIGHT_BOLD : CAIRO_FONT_WEIGHT_NORMAL);
  cairo_set_font_size(cr_, style.size);
  if (style.align != Align::Left) {
    cairo_text_extents_t e;
    cairo_text_extents(cr_, s, &e);
    x -= style.align == Align::Center ? e.x_advance / 2 : e.x_advance;
  }
  source(style.color);
  cairo_move_to(cr_, x, y);
  cairo_show_text(cr_, s);
  cairo_new_path(cr_);
}

double CairoRenderer::text_width(const char* s, const TextStyle& style) {
  cairo_select_font_face(cr_, "sans-serif", CAIRO_FONT_SLANT_NORMAL,
                         style.bold ? CAIRO_FONT_WEIGHT_BOLD : CAIRO_FONT_WEIGHT_NORMAL);
  cairo_set_font_size(cr_, style.size);
  cairo_text_extents_t e;
  cairo_text_extents(cr_, s, &e);
  return e.x_advance;
}

void CairoRenderer::gradient(const Rect& r, double corner, const Color& from, const Color& to) {
  cairo_pattern_t* shade = cairo_pattern_create_linear(r.x, r.y, r.x + r.w, r.y + r.h);
  cairo_pattern_add_color_stop_rgba(shade, 0, from.r, from.g, from.b, from.a);
  cairo_pattern_add_color_stop_rgba(shade, 1, to.r, to.g, to.b, to.a);
  path(r, corner);
  cairo_set_source(cr_, shade);
  cairo_fill(cr_);
  cairo_pattern_destroy(shade);
}

void CairoRenderer::blur_region(const Rect& r, double corner, double radius, uint64_t version) {
  cairo_surface_flush(target_);
  const int sw = cairo_image_surface_get_width(target_), sh = cairo_image_surface_get_height(target_);
  const int stride = cairo_image_surface_get_stride(target_);
  const unsigned char* data = cairo_image_surface_get_data(target_);
  const int x0 = std::clamp(static_cast<int>(r.x * scale_), 0, sw), y0 = std::clamp(static_cast<int>(r.y * scale_), 0, sh);
  const int x1 = std::clamp(static_cast<int>(std::ceil((r.x + r.w) * scale_)), 0, sw);
  const int y1 = std::clamp(static_cast<int>(std::ceil((r.y + r.h) * scale_)), 0, sh);
  if (x1 <= x0 || y1 <= y0 || !data) return;
  if (blurred_.w != x1 - x0 || blurred_.h != y1 - y0 || blurred_version_ != version) {
    Image region(x1 - x0, y1 - y0);
    for (int y = 0; y < region.h; ++y)
      std::memcpy(region.row(y), data + static_cast<std::size_t>(y0 + y) * stride + 4 * x0,
                  static_cast<std::size_t>(region.w) * 4);
    for (auto& p : region.px) p |= 0xFF000000u;  // RGB24 leaves the top byte undefined
    constexpr int kShrink = 4;
    Image small = downsample(region, kShrink);
    blur(small, std::max(1, static_cast<int>(radius * scale_ / kShrink)));
    blurred_ = upsample(small, region.w, region.h);
    blurred_version_ = version;
  }
  cairo_save(cr_);
  path(r, corner);
  cairo_clip(cr_);
  blit(blurred_, x0, y0, 1.0);
  cairo_restore(cr_);
}

}  // namespace zaagbaker::ui
