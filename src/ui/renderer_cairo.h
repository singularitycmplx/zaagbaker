// The cairo backend of the editor's renderer: draws into an image surface.
#pragma once

#include <cairo.h>

#include <map>
#include <vector>

#include "ui/renderer.h"

namespace zaagbaker::ui {

class CairoRenderer final : public Renderer {
 public:
  // `target` must be an ARGB32 or RGB24 image surface; it must outlive the renderer.
  CairoRenderer(cairo_surface_t* target, double scale);
  ~CairoRenderer() override;
  CairoRenderer(const CairoRenderer&) = delete;
  CairoRenderer& operator=(const CairoRenderer&) = delete;

  double scale() const override { return scale_; }
  void clear(const Color& c) override;
  void push_clip(const Rect* rects, std::size_t n) override;
  void pop_clip() override;
  void begin_fade(const Rect& area, double depth) override;
  void end_fade() override;
  void begin_opacity() override;
  void end_opacity(double opacity) override;
  void backdrop(const Image& img) override;
  void cached(int id, const Rect& bounds, uint64_t version, const std::function<void(Renderer&)>& paint) override;
  void image(const Image& img, double x, double y, double alpha) override;
  void image_clipped(const Image& img, double x, double y, const Rect& clip) override;
  void image_wedge(const Image& img, double x, double y, double cx, double cy, double radius, double a0,
                   double a1) override;
  void image_rotated(const Image& img, double cx, double cy, double angle) override;
  void image_scaled(const Image& img, const Rect& dst, double corner) override;
  void fill(const Rect& r, double corner, const Color& c) override;
  void stroke(const Rect& r, double corner, const Color& c, double width) override;
  void polyline(const Point* pts, std::size_t n, const Color& c, double width) override;
  void area(const Point* pts, std::size_t n, double baseline, const Color& top, const Color& bottom) override;
  void circle(double cx, double cy, double r, const Color& c) override;
  void arc(double cx, double cy, double r, double a0, double a1, const Color& c, double width) override;
  void text(double x, double y, const char* s, const TextStyle& style) override;
  double text_width(const char* s, const TextStyle& style) override;
  void gradient(const Rect& r, double corner, const Color& from, const Color& to) override;
  void blur_region(const Rect& r, double corner, double radius, uint64_t version) override;

 private:
  // A renderer for a layer whose top left corner is at device position (ox, oy).
  CairoRenderer(cairo_surface_t* target, double scale, int ox, int oy);
  void source(const Color& c);
  void path(const Rect& r, double corner);
  // Paints an image at device position (dx, dy) under the current clip.
  void blit(const Image& img, double dx, double dy, double alpha);

  struct Layer {
    cairo_surface_t* surface = nullptr;
    uint64_t version = 0;
    double phase_x = 0, phase_y = 0;
  };

  // A strip at an edge of a fading area: what lay there before, and per row how much of what
  // is drawn over it is kept (0..256).
  struct Strip {
    int x = 0, y = 0, w = 0, h = 0;
    std::vector<uint32_t> under;
    std::vector<int> keep;
  };
  std::vector<Strip> strips_;
  std::vector<std::vector<unsigned char>> opacity_under_;  // one copy per group still open

  cairo_surface_t* target_;
  cairo_t* cr_;
  double scale_;
  int ox_ = 0, oy_ = 0;  // the target's position in the window, in device pixels
  std::map<int, Layer> layers_;
  Image blurred_;  // the last blur_region result
  uint64_t blurred_version_ = 0;
};

}  // namespace zaagbaker::ui
