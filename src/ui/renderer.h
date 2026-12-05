// The drawing interface of the editor. Widget and page code draws only through this, so a
// second backend (OpenGL) can be added without touching it. Coordinates are logical pixels
// (the 1200 x 800 editor); images hold device pixels, already baked at the current scale.
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>

#include "ui/image.h"
#include "ui/theme.h"

namespace zaagbaker::ui {

struct Rect {
  double x = 0, y = 0, w = 0, h = 0;
  bool contains(double px, double py) const { return px >= x && px < x + w && py >= y && py < y + h; }
  Rect grown(double d) const { return {x - d, y - d, w + 2 * d, h + 2 * d}; }
};

struct Point {
  double x = 0, y = 0;
};

enum class Align : uint8_t { Left, Center, Right };

struct TextStyle {
  double size = 11;
  Color color;
  bool bold = false;
  Align align = Align::Left;
};

class Renderer {
 public:
  virtual ~Renderer() = default;
  virtual double scale() const = 0;  // device pixels per logical pixel

  virtual void clear(const Color& c) = 0;
  // Limits all drawing to these rectangles (widened to whole device pixels) until pop_clip.
  virtual void push_clip(const Rect* rects, std::size_t n) = 0;
  virtual void pop_clip() = 0;
  // Fades what is drawn between these two calls out towards the top and bottom of `area`: at an
  // edge it is invisible, `depth` further in it is whole. What was there before shows through.
  // Calls do not nest.
  virtual void begin_fade(const Rect& area, double depth) = 0;
  virtual void end_fade() = 0;
  // Blend all drawing between these calls with what was already on the target.
  virtual void begin_opacity() {}
  virtual void end_opacity(double) {}
  // An opaque image covering the whole window, copied without blending.
  virtual void backdrop(const Image& img) = 0;
  // Draws what `paint` draws inside `bounds`, but keeps the result: `paint` only runs again
  // when `version` changes for this `id`. For shapes that are costly and change rarely.
  virtual void cached(int id, const Rect& bounds, uint64_t version,
                      const std::function<void(Renderer&)>& paint) = 0;

  // An image 1:1 in device pixels, top left corner at (x, y).
  virtual void image(const Image& img, double x, double y, double alpha = 1.0) = 0;
  // The same, showing only what lies inside `clip`.
  virtual void image_clipped(const Image& img, double x, double y, const Rect& clip) = 0;
  // The same, showing only the pie slice around (cx, cy) from angle a0 to a1 (radians).
  virtual void image_wedge(const Image& img, double x, double y, double cx, double cy, double radius, double a0,
                           double a1) = 0;
  // An image centred on (cx, cy) and turned by `angle` radians.
  virtual void image_rotated(const Image& img, double cx, double cy, double angle) = 0;
  // An image stretched to `dst` (bilinear), with rounded corners.
  virtual void image_scaled(const Image& img, const Rect& dst, double corner = 0.0) = 0;

  virtual void fill(const Rect& r, double corner, const Color& c) = 0;
  virtual void stroke(const Rect& r, double corner, const Color& c, double width) = 0;
  virtual void polyline(const Point* pts, std::size_t n, const Color& c, double width) = 0;
  // The area between a curve (left to right) and a horizontal baseline, shaded from top to bottom.
  virtual void area(const Point* pts, std::size_t n, double baseline, const Color& top, const Color& bottom) = 0;
  virtual void circle(double cx, double cy, double r, const Color& c) = 0;
  virtual void arc(double cx, double cy, double r, double a0, double a1, const Color& c, double width) = 0;
  virtual void text(double x, double y, const char* s, const TextStyle& style) = 0;
  // How far text() would advance. The default is an estimate.
  virtual double text_width(const char* s, const TextStyle& style) {
    double n = 0;
    for (; *s; ++s) n += (static_cast<unsigned char>(*s) & 0xC0) != 0x80;
    return n * style.size * (style.bold ? 0.64 : 0.57);
  }
  // A rounded rectangle shaded from its top left corner (`from`) to its bottom right one (`to`).
  virtual void gradient(const Rect& r, double corner, const Color& from, const Color& to) {
    fill(r, corner, {(from.r + to.r) / 2, (from.g + to.g) / 2, (from.b + to.b) / 2, (from.a + to.a) / 2});
  }

  // Blurs what has been drawn inside the rounded rectangle (the backdrop of a floating panel).
  // The blurred picture is kept and reused until `version` changes.
  virtual void blur_region(const Rect& r, double corner, double radius, uint64_t version) = 0;
};

}  // namespace zaagbaker::ui
