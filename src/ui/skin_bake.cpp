// Renders a skin: SVG templates through the rasteriser, then the glass compositing.
#ifndef _USE_MATH_DEFINES
#define _USE_MATH_DEFINES
#endif

#include <algorithm>
#include <atomic>
#include <cairo.h>
#include <cmath>
#include <cstdio>
#include <set>
#include <vector>

#include "ui/assets.h"
#include "ui/renderer_cairo.h"
#include "ui/skin.h"
#include "ui/editor.h"

namespace zaagbaker::ui {
namespace {

const Color kWhite = rgb(0xFFFFFF), kBlack = rgb(0x000000);

uint64_t next_serial() {
  static std::atomic<uint64_t> serial{1};
  return serial.fetch_add(1);
}

int device(double v, double s) { return static_cast<int>(std::lround(v * s)); }

// A blurred rounded rectangle under (or, with a bright colour, a glow around) a shape.
void soft_shape(Image& dst, const Rect& r, double corner, double dy, double softness, const Color& c, double s) {
  const int radius = std::max(1, device(softness / 2.0, s));
  const int pad = radius * 3 + 2;
  const double x = r.x * s, y = (r.y + dy) * s, w = r.w * s, h = r.h * s, k = corner * s;
  const int ox = static_cast<int>(std::floor(x)) - pad, oy = static_cast<int>(std::floor(y)) - pad;
  const int mw = static_cast<int>(std::ceil(w)) + 2 * pad + 1, mh = static_cast<int>(std::ceil(h)) + 2 * pad + 1;
  std::vector<uint8_t> mask(static_cast<std::size_t>(mw) * mh, 0);
  // Pixels clear of the edges and corners are fully covered; only the rim needs the exact test.
  const double inset = std::min({k, w / 2, h / 2}) + 1.0;
  for (int py = 0; py < mh; ++py) {
    const bool inner_row = py + oy >= y + inset && py + oy + 1 <= y + h - inset;
    for (int px = 0; px < mw; ++px) {
      const bool inner = inner_row && px + ox >= x + 1 && px + ox + 1 <= x + w - 1;
      const double cov = inner ? 1.0 : round_rect_coverage(px, py, x - ox, y - oy, w, h, k);
      mask[static_cast<std::size_t>(py) * mw + px] = static_cast<uint8_t>(cov * 255.0 + 0.5);
    }
  }
  blur_mask(mask, mw, mh, radius);
  uint32_t table[256];
  for (int i = 0; i < 256; ++i) table[i] = premultiplied(c, i / 255.0);
  Image tinted(mw, mh);
  for (std::size_t i = 0; i < mask.size(); ++i) tinted.px[i] = table[mask[i]];
  composite(dst, tinted, ox, oy);
}

// Replaces what is under a rounded rectangle with the blurred backdrop: the frosted glass.
void frost(Image& dst, const Image& blurred, const Rect& r, double corner, double s) {
  const int x0 = std::max(0, static_cast<int>(std::floor(r.x * s)));
  const int y0 = std::max(0, static_cast<int>(std::floor(r.y * s)));
  const int x1 = std::min(dst.w, static_cast<int>(std::ceil((r.x + r.w) * s)));
  const int y1 = std::min(dst.h, static_cast<int>(std::ceil((r.y + r.h) * s)));
  // The part of each row that is certainly inside is copied whole.
  const int in0 = static_cast<int>(std::ceil((r.x + corner) * s)) + 1;
  const int in1 = static_cast<int>(std::floor((r.x + r.w - corner) * s)) - 1;
  for (int y = y0; y < y1; ++y) {
    const bool inner_row = y >= r.y * s + 1 && y + 1 <= (r.y + r.h) * s - 1;
    for (int x = x0; x < x1; ++x) {
      if (inner_row && x == in0 && in1 > in0) {
        std::copy(blurred.row(y) + in0, blurred.row(y) + in1, dst.row(y) + in0);
        x = in1 - 1;
        continue;
      }
      const double cov = round_rect_coverage(x, y, r.x * s, r.y * s, r.w * s, r.h * s, corner * s);
      if (cov <= 0.0) continue;
      const uint32_t a = static_cast<uint32_t>(cov * 256.0), b = blurred.row(y)[x];
      uint32_t& d = dst.row(y)[x];
      uint32_t out = 0;
      for (int c = 0; c < 32; c += 8) out |= (((d >> c & 255) * (256 - a) + (b >> c & 255) * a + 128) >> 8) << c;
      d = out;
    }
  }
}

// Fine grain, the same every time, so flat gradients do not band.
void add_grain(Image& img) {
  for (int y = 0; y < img.h; ++y) {
    for (int x = 0; x < img.w; ++x) {
      uint32_t h = static_cast<uint32_t>(x) * 0x9E3779B1u ^ static_cast<uint32_t>(y) * 0x85EBCA77u;
      h ^= h >> 15;
      h *= 0x2C1B3C6Du;
      h ^= h >> 13;
      const int n = static_cast<int>(h % 5) - 2;
      uint32_t& p = img.row(y)[x];
      uint32_t out = p & 0xFF000000u;
      for (int c = 0; c < 24; c += 8) out |= static_cast<uint32_t>(std::clamp(static_cast<int>(p >> c & 255) + n, 0, 255)) << c;
      p = out;
    }
  }
}

struct Baker {
  const Theme& t;
  double s;
  Skin& skin;
  const Skin* old;  // same theme and scale, or null

  // Copies a sprite, or every sprite under a "name/" prefix, from the old skin.
  bool take(const std::string& key) {
    if (!old) return false;
    if (key.back() != '/') {
      const Image* img = old->find(key);
      if (img) skin.images[key] = *img;
      return img != nullptr;
    }
    bool any = false;
    for (auto it = old->images.lower_bound(key); it != old->images.end() && it->first.rfind(key, 0) == 0; ++it) {
      skin.images[it->first] = it->second;
      any = true;
    }
    return any;
  }

  // An SVG template placed on `dst` at logical position (x, y).
  void place(Image& dst, const char* asset, const Vars& v, double x, double y, double w, double h) const {
    composite(dst, render_asset(asset, v, w, h, s), device(x, s), device(y, s));
  }

  Image canvas(double w, double h) const {
    return Image(static_cast<int>(std::ceil(w * s - 1e-6)), static_cast<int>(std::ceil(h * s - 1e-6)));
  }

  Vars panel_vars(double w, double h, double corner) const {
    Vars v;
    v.set("W", w).set("H", h).set("wi", w - 1).set("hi", h - 1).set("r", corner);
    v.set("background", t.bg).set("shine", t.shine).set("primary", t.primary);
    v.set("veil", t.light ? 0.20 : 0.36);
    v.set("tint_top", t.light ? 0.66 : 0.090).set("tint_bottom", t.light ? 0.44 : 0.028);
    v.set("edge_top", t.light ? 0.95 : 0.34).set("edge_mid", t.light ? 0.55 : 0.07);
    v.set("edge_accent", t.light ? 0.30 : 0.26);
    return v;
  }

  Vars well_vars(double w, double h) const {
    Vars v;
    v.set("W", w).set("H", h).set("wi", w - 1).set("hi", h - 1).set("r", kWellCorner);
    v.set("well", t.well).set("shine", t.shine);
    v.set("op_top", t.light ? 0.80 : 0.82).set("op_bottom", t.light ? 0.92 : 0.66);
    v.set("lip", t.light ? 0.10 : 0.46).set("edge", t.light ? 0.60 : 0.09);
    return v;
  }

  // The static pictures of both pages: background, glass panels, wells, logo, titles, grids.
  // `layout` is an editor of this size, whose components say what goes where.
  void pages(Editor& layout) {
    const Size size = layout.window();
    Vars bg;
    bg.set("background", t.bg).set("primary", t.primary).set("secondary", t.secondary).set("tertiary", t.tertiary);
    bg.set("glow", t.light ? 0.30 : 0.36).set("shape", t.light ? 0.13 : 0.15);
    bg.set("W", size.w).set("H", size.h);
    Image back(device(size.w, s), device(size.h, s));
    std::fill(back.px.begin(), back.px.end(), premultiplied(t.bg));
    place(back, "background", bg, 0, 0, size.w, size.h);

    constexpr int kShrink = 4;
    Image small = downsample(back, kShrink);
    blur(small, std::max(1, device(22.0 / kShrink, s)));
    const Image frosted = upsample(small, back.w, back.h);
    // The wordmark is one piece of artwork, so it keeps its own colours and its aspect ratio.
    const Image logo = [&] {
      int sw = 0, sh = 0;
      if (!png_size("logo", &sw, &sh) || !sw || !sh) return Image();
      constexpr double kBoxW = 155, kBoxH = 52;
      double w = kBoxW, h = w * sh / sw;
      if (h > kBoxH) {
        h = kBoxH;
        w = h * sw / sh;
      }
      return render_png("logo", w, h, s);
    }();

    for (const bool classic : build_layouts()) {
      layout.set_classic(classic);
      for (const Page page : build_pages(classic)) {
        layout.show_page(page);
        layout.tick(0.0);  // builds the page
        layout.finish_page_motion();
        Image img = back;
        StaticScene scene;
        SpriteNeeds unused;
        layout.collect(scene, unused);
        for (const Rect& r : scene.panels) soft_shape(img, r, kPanelCorner, 6, 18, t.shadow, s);
        for (const Rect& r : scene.panels) {
          frost(img, frosted, r, kPanelCorner, s);
          place(img, "panel", panel_vars(r.w, r.h, kPanelCorner), r.x, r.y, r.w, r.h);
        }
        for (const Rect& r : scene.wells) place(img, "well", well_vars(r.w, r.h), r.x, r.y, r.w, r.h);
        // The classic logo is drawn by the header's decorate instead.
        if (!classic && !logo.empty()) composite(img, logo, device(kLogoX, s), device(kLogoY, s));
        add_grain(img);
        {
          cairo_surface_t* surf = cairo_image_surface_create_for_data(
              reinterpret_cast<unsigned char*>(img.px.data()), CAIRO_FORMAT_ARGB32, img.w, img.h, img.w * 4);
          {
            CairoRenderer r(surf, s);
            layout.decorate(Painter(r, skin, false));
          }
          cairo_surface_flush(surf);
          cairo_surface_destroy(surf);
        }
        skin.images[Editor::page_key(page, classic)] = std::move(img);
      }
    }
    layout.set_classic(false);

    skin.images["panel/drawer"] = [&] {
      const Rect drawer = layout.drawer_bounds();
      Image img = canvas(drawer.w, drawer.h);
      Vars v = panel_vars(drawer.w, drawer.h, kPanelCorner);
      v.set("veil", t.light ? 0.55 : 0.66);  // floats over the controls: needs more body
      place(img, "panel", v, 0, 0, drawer.w, drawer.h);
      return img;
    }();
  }

  void button(int w, int h) {
    const std::string base = "btn/" + std::to_string(w) + "x" + std::to_string(h) + "/";
    if (take(base)) return;
    const double corner = std::min<double>(kButtonCorner, h / 2.0);
    auto bake = [&](const std::string& state, Color top, double top_a, Color bottom, double bottom_a, Color edge,
                    double edge_a, double gloss, double shadow, const Color* glow) {
      Image img = canvas(w + 2 * kButtonPad, h + 2 * kButtonPad);
      const Rect r{kButtonPad, kButtonPad, static_cast<double>(w), static_cast<double>(h)};
      if (shadow > 0) soft_shape(img, r, corner, 2, 6, t.shadow.with(t.shadow.a * shadow), s);
      if (glow) soft_shape(img, r, corner, 1, 6, glow->with(t.light ? 0.40 : 0.62), s);
      // Cut the shadow and glow out from under the body, so translucent fills stay clean.
      for (int y = 0; y < img.h; ++y) {
        for (int x = 0; x < img.w; ++x) {
          if (!shadow && !glow) break;  // nothing was drawn
          const double keep = 1.0 - round_rect_coverage(x, y, r.x * s, r.y * s, r.w * s, r.h * s, corner * s);
          if (keep >= 1.0) continue;
          uint32_t& p = img.row(y)[x];
          uint32_t out = 0;
          for (int c = 0; c < 32; c += 8) out |= static_cast<uint32_t>((p >> c & 255) * keep + 0.5) << c;
          p = out;
        }
      }
      Vars v;
      v.set("W", w + 2 * kButtonPad).set("H", h + 2 * kButtonPad);
      v.set("x", r.x + 0.5).set("y", r.y + 0.5).set("w", w - 1.0).set("h", h - 1.0).set("r", corner);
      v.set("gx", r.x + 1.5).set("gy", r.y + 1.5).set("gw", w - 3.0).set("gh", h * 0.48).set("gr", std::max(0.0, corner - 1.5));
      v.set("top", top).set("top_a", top_a).set("bottom", bottom).set("bottom_a", bottom_a);
      v.set("edge", edge).set("edge_a", edge_a).set("gloss", gloss);
      place(img, "button", v, 0, 0, w + 2 * kButtonPad, h + 2 * kButtonPad);
      skin.images[base + state] = std::move(img);
    };
    const bool li = t.light;
    const Color line = li ? t.text : kWhite;
    bake("n", kWhite, li ? 0.86 : 0.115, kWhite, li ? 0.60 : 0.040, line, li ? 0.14 : 0.15, 0.04, 0.55, nullptr);
    bake("h", kWhite, li ? 0.98 : 0.190, kWhite, li ? 0.80 : 0.095, t.primary, 0.75, 0.08, 0.75, nullptr);
    bake("p", kBlack, li ? 0.10 : 0.22, kWhite, li ? 0.55 : 0.05, t.primary, 0.90, 0.0, 0.25, nullptr);
    bake("on", lighten(t.primary, 0.07), 1.0, lighten(t.primary, -0.05), 1.0, kWhite, 0.38, 0.22, 0.4, &t.primary);
    bake("off", line, li ? 0.035 : 0.045, line, li ? 0.020 : 0.018, line, li ? 0.08 : 0.075, 0.0, 0.0, nullptr);
    for (int a = 0; a < 3; ++a) {
      const Color c = t.accent(a);
      bake("offon" + std::to_string(a), c, li ? 0.26 : 0.34, c, li ? 0.18 : 0.20, c, 0.70, 0.03, 0.0, nullptr);
    }
  }

  // A panel that scrolls: it cannot show the background blurred behind it, so it has a body of
  // its own under the glass.
  void card(int w, int h) {
    const std::string key = "card/" + std::to_string(w) + "x" + std::to_string(h);
    if (take(key)) return;
    Image img = canvas(w + 2 * kCardPad, h + 2 * kCardPad);
    const Rect r{kCardPad, kCardPad, static_cast<double>(w), static_cast<double>(h)};
    soft_shape(img, r, kPanelCorner, 6, 18, t.shadow, s);
    Image body(img.w, img.h);
    std::fill(body.px.begin(), body.px.end(), premultiplied(mix(t.bg, t.panel, 0.55), t.light ? 0.80 : 0.74));
    // Only inside the panel's outline, over the shadow.
    for (int y = 0; y < img.h; ++y) {
      for (int x = 0; x < img.w; ++x) {
        const double cov = round_rect_coverage(x, y, r.x * s, r.y * s, r.w * s, r.h * s, kPanelCorner * s);
        if (cov >= 1.0) continue;
        uint32_t& p = body.row(y)[x];
        uint32_t out = 0;
        for (int c = 0; c < 32; c += 8) out |= static_cast<uint32_t>((p >> c & 255) * cov + 0.5) << c;
        p = out;
      }
    }
    composite(img, body, 0, 0);
    place(img, "panel", panel_vars(w, h, kPanelCorner), r.x, r.y, w, h);
    skin.images[key] = std::move(img);
  }

  void well(int w, int h) {
    const std::string key = "well/" + std::to_string(w) + "x" + std::to_string(h);
    if (take(key)) return;
    Image img = canvas(w, h);
    place(img, "well", well_vars(w, h), 0, 0, w, h);
    skin.images[key] = std::move(img);
  }

  void pill(int w, int h) {
    if (take("pill/" + std::to_string(w) + "x" + std::to_string(h))) return;
    Image img = canvas(w, h);
    Vars v = well_vars(w, h);
    v.set("r", std::min(8.0, h / 2.0));
    place(img, "well", v, 0, 0, w, h);
    skin.images["pill/" + std::to_string(w) + "x" + std::to_string(h)] = std::move(img);
  }

  void knob(int r) {
    const std::string base = "knob/" + std::to_string(r) + "/";
    if (take(base)) return;
    const double size = 2 * (r + kKnobPad), c = size / 2;
    const double stroke = r >= 26 ? 4.5 : 3.8;
    const double track = r - stroke / 2, cap = r * 0.68;
    const double a0 = 0.75 * M_PI, a1 = 2.25 * M_PI;
    Vars num;
    auto n = [](double v) {
      Vars one;
      one.set("v", v);
      return one.map().at("v");
    };
    const std::string path = "M " + n(c + track * std::cos(a0)) + " " + n(c + track * std::sin(a0)) + " A " + n(track) +
                             " " + n(track) + " 0 1 1 " + n(c + track * std::cos(a1)) + " " +
                             n(c + track * std::sin(a1));
    for (const bool off : {false, true}) {
      const std::string suffix = off ? "_off" : "";
      Image body = canvas(size, size);
      soft_shape(body, {c - cap, c - cap, 2 * cap, 2 * cap}, cap, 4, 9, t.shadow.with(off ? t.shadow.a * 0.5 : t.shadow.a), s);
      Color hi = t.light ? kWhite : mix(t.bg, kWhite, 0.34);
      Color lo = t.light ? mix(t.bg, kBlack, 0.10) : mix(t.bg, kWhite, 0.07);
      if (off) {
        hi = mix(hi, t.panel, 0.45);
        lo = mix(lo, t.panel, 0.30);
      }
      Vars v;
      v.set("S", size).set("c", c).set("arc", path).set("stroke", stroke);
      v.set("track", t.text).set("track_a", off ? 0.09 : 0.14);
      v.set("cap_r", cap).set("dish_r", cap * 0.74).set("dish_a", off ? 0.35 : 0.75);
      v.set("cap_hi", hi).set("cap_lo", lo).set("rim", t.light ? 0.9 : 0.42);
      place(body, "knob_body", v, 0, 0, size, size);
      skin.images[base + "body" + suffix] = std::move(body);

      Image pointer = canvas(size, size);
      Vars p;
      const double thick = r >= 26 ? 3.2 : 2.6;
      p.set("S", size).set("x", c + cap * 0.34).set("y", c - thick / 2).set("w", cap * 0.56).set("h", thick);
      p.set("r", thick / 2).set("color", t.text).set("alpha", off ? 0.55 : 1.0);
      place(pointer, "knob_pointer", p, 0, 0, size, size);
      skin.images[base + "ptr" + suffix] = std::move(pointer);
    }
    for (int a = 0; a < 3; ++a) {
      for (const bool off : {false, true}) {
        const Color col = off ? mix(t.accent(a), t.panel, 0.42) : t.accent(a);
        Vars v;
        v.set("S", size).set("arc", path).set("stroke", stroke);
        v.set("from", col).set("to", off ? col : lighten(col, 0.09));
        const Image sharp = render_asset("knob_arc", v, size, size, s);
        Image img = canvas(size, size);
        if (!off) {
          Image glow = sharp;
          blur(glow, std::max(1, device(2.6, s)));
          composite(img, glow, 0, 0, t.light ? 0.55 : 1.0);
        }
        composite(img, sharp, 0, 0);
        skin.images[base + (off ? "arcoff" : "arc") + std::to_string(a)] = std::move(img);
      }
    }
  }

  void bar(int w) {
    const std::string base = "bar/" + std::to_string(w) + "/";
    if (take(base)) return;
    auto bake = [&](const std::string& name, Color from, Color to, double alpha, Color edge, double edge_a,
                    const Color* glow) {
      const double cw = w + 2 * kBarPad, ch = kBarHeight + 2 * kBarPad;
      Image img = canvas(cw, ch);
      const Rect r{kBarPad, kBarPad, static_cast<double>(w), kBarHeight};
      if (glow) soft_shape(img, r, kBarHeight / 2, 0, 5, glow->with(t.light ? 0.35 : 0.60), s);
      Vars v;
      v.set("W", cw).set("H", ch).set("x", r.x).set("y", r.y).set("w", r.w).set("h", r.h).set("r", kBarHeight / 2);
      v.set("from", from).set("to", to).set("alpha", alpha).set("edge", edge).set("edge_a", edge_a);
      place(img, "bar", v, 0, 0, cw, ch);
      skin.images[base + name] = std::move(img);
    };
    bake("track", t.well, t.well, 0.92, t.text, 0.12, nullptr);
    for (int a = 0; a < 3; ++a) {
      const Color c = t.accent(a), dim = mix(c, t.panel, 0.42);
      bake("fill" + std::to_string(a), lighten(c, -0.08), lighten(c, 0.07), 1.0, kWhite, 0.12, &c);
      bake("off" + std::to_string(a), dim, dim, 1.0, kWhite, 0.0, nullptr);
    }
  }

  void dot(const std::string& key, double r, const Color& c, const Color& ring, double ring_a, bool glow) {
    if (take(key)) return;
    const double size = 2 * (r + kDotPad), mid = size / 2;
    Image img = canvas(size, size);
    if (glow) soft_shape(img, {mid - r, mid - r, 2 * r, 2 * r}, r, 0, 6, c.with(t.light ? 0.45 : 0.75), s);
    Vars v;
    v.set("S", size).set("c", mid).set("r", r).set("color", c).set("hi", lighten(c, 0.14));
    v.set("ring", ring).set("ring_a", ring_a).set("stroke", 1.2);
    place(img, "dot", v, 0, 0, size, size);
    skin.images[key] = std::move(img);
  }

  void ghost(const std::string& key, const Color& c) {
    if (take(key)) return;
    const double size = 2 * (kGhostRadius + kDotPad), mid = size / 2;
    Image img = canvas(size, size);
    Vars v;
    v.set("S", size).set("c", mid).set("r", kGhostRadius).set("halo", kGhostHalo).set("color", c);
    v.set("ring", t.light ? t.text : kWhite);
    place(img, "ghost", v, 0, 0, size, size);
    skin.images[key] = std::move(img);
  }

  // `scale` shrinks the symbol about the centre of the 28 px icon (1: as drawn).
  void icon(const char* name, const char* path, double scale = 1.0) {
    const std::pair<const char*, Color> states[3] = {{"n", t.text}, {"on", t.on_primary}, {"off", t.text_faint}};
    char transform[96];
    std::snprintf(transform, sizeof transform, "translate(14 14) scale(%.3f) translate(-14 -14)", scale);
    for (const auto& [state, color] : states) {
      if (take(std::string("icon/") + name + "/" + state)) continue;
      Image img = canvas(28, 28);
      Vars v;
      v.set("d", std::string(path)).set("color", color).set("t", std::string(transform));
      place(img, "icon", v, 0, 0, 28, 28);
      skin.images[std::string("icon/") + name + "/" + state] = std::move(img);
    }
  }
};

}  // namespace

// The sprites both pages need, and those of any module a rack could hold.
void collect_needs(Editor& layout, SpriteNeeds& needs) {
  for (const bool every_module : {false, true}) {
    if (every_module) layout.set_patch(showroom_patch());
    for (const bool classic : build_layouts()) {
      layout.set_classic(classic);
      for (const Page page : build_pages(classic)) {
        layout.show_page(page);
        layout.tick(0.0);
        layout.finish_page_motion();
        StaticScene unused;
        layout.collect(unused, needs);
      }
    }
  }
  layout.set_classic(false);
}

std::shared_ptr<const Skin> flat_skin(const ThemeSpec& spec, int scale, Size size) {
  auto skin = std::make_shared<Skin>();
  skin->theme = derive_theme(spec);
  skin->scale = scale;
  skin->size = size;
  skin->serial = next_serial();
  return skin;
}

std::shared_ptr<const Skin> bake_skin(const ThemeSpec& spec, int scale, Size size, const Skin* reuse) {
  auto skin = std::make_shared<Skin>();
  skin->theme = derive_theme(spec);
  skin->scale = scale;
  skin->size = size;
  skin->serial = next_serial();
  const bool usable = reuse && reuse->theme.spec == spec && reuse->scale == scale;
  Baker baker{skin->theme, scale / 100.0, *skin, usable ? reuse : nullptr};
  Editor layout;
  layout.set_size(size);
  baker.pages(layout);

  // The sprite sizes come from the components, so layout changes need no changes here.
  SpriteNeeds needs;
  collect_needs(layout, needs);
  const auto& [buttons, pills, cards, wells, knobs, bars] = needs;
  for (const auto& [w, h] : cards) baker.card(w, h);
  for (const auto& [w, h] : wells) baker.well(w, h);
  for (const auto& [w, h] : buttons) baker.button(w, h);
  for (const auto& [w, h] : pills) baker.pill(w, h);
  for (int r : knobs) baker.knob(r);
  for (int w : bars) baker.bar(w);

  const Theme& t = skin->theme;
  Vars freezer;
  freezer.set("ink", t.text).set("well", t.well);
  skin->images["icon/envelope-freezer"] = render_asset("envelope-freezer", freezer, 96, 96, baker.s);
  skin->images["icon/pitch-baker"] = render_asset("pitch-baker", freezer, 96, 96, baker.s);
  for (int i = 0; i < 16; ++i)
    baker.dot("dot/band/" + std::to_string(i), kBandDotRadius, t.band(i), kWhite, 0.55, true);
  for (int i = 0; i < 16; ++i) baker.ghost("dot/ghost/" + std::to_string(i), t.band(i));
  for (int i = 0; i < 4; ++i)
    baker.dot("dot/env/" + std::to_string(i), kPointDotRadius, t.env_slot(i), kWhite, 0.65, true);
  baker.dot("dot/shaper", kPointDotRadius + 1, t.primary, kWhite, 0.75, true);
  baker.dot("thumb/n", kThumbRadius, t.light ? kWhite : mix(t.text, t.primary, 0.08), t.primary, 0.9, true);
  for (int a = 0; a < 3; ++a)
    baker.dot("thumb/off" + std::to_string(a), kThumbRadius - 2, mix(t.accent(a), t.panel, 0.25), t.text, 0.35, false);

  baker.icon("left", "M16.5 9 L11 14 L16.5 19");
  baker.icon("right", "M11.5 9 L17 14 L11.5 19");
  baker.icon("down", "M9 11.5 L14 17 L19 11.5");
  baker.icon("more", "M8 14 h.1 M14 14 h.1 M20 14 h.1");
  baker.icon("hamburger", "M7 9 H21 M7 14 H21 M7 19 H21");
  baker.icon("close", "M9.5 9.5 L18.5 18.5 M18.5 9.5 L9.5 18.5");
  baker.icon("gear",
             "M12.2 3.2h3.6l.6 2.6 1.7.7 2.3-1.4 2.5 2.5-1.4 2.3.7 1.7 2.6.6v3.6l-2.6.6-.7 1.7 1.4 2.3-2.5 2.5-2.3-1.4"
             "-1.7.7-.6 2.6h-3.6l-.6-2.6-1.7-.7-2.3 1.4-2.5-2.5 1.4-2.3-.7-1.7-2.6-.6v-3.6l2.6-.6.7-1.7-1.4-2.3 "
             "2.5-2.5 2.3 1.4 1.7-.7z M17.6 14 a3.6 3.6 0 1 1 -7.2 0 a3.6 3.6 0 1 1 7.2 0", kGearScale);
  return skin;
}

}  // namespace zaagbaker::ui
