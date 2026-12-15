#ifndef _USE_MATH_DEFINES
#define _USE_MATH_DEFINES
#endif

#include "ui/component.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace zaagbaker::ui {
namespace {

const Color kWhite = rgb(0xFFFFFF);

std::vector<Rect> split(const Rect& area, const std::vector<Track>& tracks, double gap, bool across) {
  const double length = across ? area.w : area.h;
  double fixed_total = gap * std::max<std::size_t>(tracks.size(), 1) - gap, weights = 0.0;
  std::size_t last_flex = tracks.size();
  for (std::size_t i = 0; i < tracks.size(); ++i) {
    fixed_total += tracks[i].px;
    weights += tracks[i].flex;
    if (tracks[i].flex > 0) last_flex = i;
  }
  const double spare = std::max(0.0, length - fixed_total);
  std::vector<double> sizes(tracks.size());
  double used = 0.0;
  for (std::size_t i = 0; i < tracks.size(); ++i) {
    sizes[i] = tracks[i].px;
    if (tracks[i].flex > 0 && i != last_flex) {
      sizes[i] = std::floor(spare * tracks[i].flex / weights);
      used += sizes[i];
    }
  }
  if (last_flex < tracks.size()) sizes[last_flex] = spare - used;
  std::vector<Rect> out;
  double at = across ? area.x : area.y;
  for (const double s : sizes) {
    out.push_back(across ? Rect{at, area.y, s, area.h} : Rect{area.x, at, area.w, s});
    at += s + gap;
  }
  return out;
}

}  // namespace

std::vector<Rect> row(const Rect& area, const std::vector<Track>& tracks, double gap) {
  return split(area, tracks, gap, true);
}
std::vector<Rect> column(const Rect& area, const std::vector<Track>& tracks, double gap) {
  return split(area, tracks, gap, false);
}

Component* Component::find(const std::string& wanted) {
  if (id == wanted) return this;
  for (const auto& child : children_)
    if (Component* found = child->find(wanted)) return found;
  return nullptr;
}

bool Painter::sprite(const std::string& key, double x, double y, double pad, double alpha) const {
  const Image* img = skin.find(key);
  if (!img) return false;
  r.image(*img, x - pad, y - pad, alpha);
  return true;
}

void Painter::layer(int id, const Rect& bounds, uint64_t version, const std::function<void(Painter&)>& paint) const {
  if (draft) {
    Painter direct = on(r);
    paint(direct);
    return;
  }
  r.cached(id, bounds, Hash(version).add(skin.serial).add(bounds.w).add(bounds.h).value(), [&](Renderer& into) {
    Painter inner = on(into);
    paint(inner);
  });
}

void Painter::button_body(const Rect& q, ButtonState state, int accent, double alpha) const {
  char key[64];
  static constexpr const char* kNames[] = {"n", "h", "p", "on", "off", "offon"};
  if (state == ButtonState::OffOn)
    std::snprintf(key, sizeof key, "btn/%dx%d/offon%d", static_cast<int>(q.w), static_cast<int>(q.h), accent);
  else
    std::snprintf(key, sizeof key, "btn/%dx%d/%s", static_cast<int>(q.w), static_cast<int>(q.h),
                  kNames[static_cast<int>(state)]);
  if (sprite(key, q.x, q.y, kButtonPad, alpha)) return;
  Color body = t.text.with(0.10), edge = t.text.with(0.16);
  switch (state) {
    case ButtonState::On:
      body = edge = t.primary;
      break;
    case ButtonState::OffOn:
      body = t.accent(accent).with(0.28);
      edge = t.accent(accent).with(0.70);
      break;
    case ButtonState::Off:
      body = t.text.with(0.035);
      edge = t.text.with(0.08);
      break;
    case ButtonState::Hover:
    case ButtonState::Pressed:
      body = t.text.with(state == ButtonState::Hover ? 0.17 : 0.06);
      edge = t.primary.with(0.80);
      break;
    case ButtonState::Normal: break;
  }
  r.fill(q, std::min(kButtonCorner, q.h / 2), body);
  r.stroke(q, std::min(kButtonCorner, q.h / 2), edge, 1);
}

void Painter::icon(const std::string& name, double cx, double cy, ButtonState state) const {
  const bool off = state == ButtonState::Off || state == ButtonState::OffOn;
  const char* variant = off ? "off" : (state == ButtonState::On ? "on" : "n");
  if (sprite("icon/" + name + "/" + variant, cx - 14, cy - 14, 0)) return;
  const Color c = off ? t.text_faint : (state == ButtonState::On ? t.on_primary : t.text);
  if (name == "gear") {
    const double s = kGearScale;  // the same size as the baked symbol
    r.arc(cx, cy, 6.5 * s, 0, 2 * M_PI, c, 2.0);
    r.circle(cx, cy, 2.0 * s, c);
    for (int i = 0; i < 8; ++i) {
      const double a = i * M_PI / 4;
      const Point tooth[2] = {{cx + 7 * s * std::cos(a), cy + 7 * s * std::sin(a)},
                              {cx + 10 * s * std::cos(a), cy + 10 * s * std::sin(a)}};
      r.polyline(tooth, 2, c, 2.6);
    }
  } else if (name == "down") {
    const Point p[3] = {{cx - 5, cy - 2.5}, {cx, cy + 2.5}, {cx + 5, cy - 2.5}};
    r.polyline(p, 3, c, 1.9);
  } else if (name == "hamburger") {
    for (int i = -1; i <= 1; ++i) {
      const Point line[] = {{cx - 6, cy + i * 4.0}, {cx + 6, cy + i * 4.0}};
      r.polyline(line, 2, c, 1.5);
    }
  } else if (name == "more") {
    for (int i = -1; i <= 1; ++i) r.circle(cx + 5.0 * i, cy, 1.7, c);
  } else if (name == "close") {
    const Point a[2] = {{cx - 4.5, cy - 4.5}, {cx + 4.5, cy + 4.5}}, b[2] = {{cx + 4.5, cy - 4.5}, {cx - 4.5, cy + 4.5}};
    r.polyline(a, 2, c, 1.9);
    r.polyline(b, 2, c, 1.9);
  } else if (name == "pin") {
    // A round head and its needle.
    r.circle(cx, cy - 3.0, 3.2, c);
    const Point needle[] = {{cx, cy - 0.5}, {cx, cy + 6.0}};
    r.polyline(needle, 2, c, 1.6);
  } else {
    const double d = name == "left" ? 2.5 : -2.5;
    const Point p[3] = {{cx + d, cy - 5}, {cx - d, cy}, {cx + d, cy + 5}};
    r.polyline(p, 3, c, 1.9);
  }
}

void Painter::pill(const Rect& q) const {
  char key[48];
  std::snprintf(key, sizeof key, "pill/%dx%d", static_cast<int>(q.w), static_cast<int>(q.h));
  if (!sprite(key, q.x, q.y, 0)) r.fill(q, std::min(8.0, q.h / 2), t.well.with(0.8));
}

void Painter::card(const Rect& q) const {
  char key[48];
  std::snprintf(key, sizeof key, "card/%dx%d", static_cast<int>(q.w), static_cast<int>(q.h));
  if (!draft && sprite(key, q.x, q.y, kCardPad)) return;
  r.fill(q, kPanelCorner, mix(t.panel, t.text, 0.16));
  r.fill(q.grown(-1), kPanelCorner - 1, t.panel);
}

void Painter::well(const Rect& q) const {
  char key[48];
  std::snprintf(key, sizeof key, "well/%dx%d", static_cast<int>(q.w), static_cast<int>(q.h));
  if (!draft && sprite(key, q.x, q.y, 0)) return;
  r.fill(q, kWellCorner, t.well);
}

void Painter::curve(const std::vector<Point>& pts, const Color& c, double width, const double* baseline) const {
  if (pts.size() < 2) return;
  // A draft shades flat: gradients cost too much to redo for every step of a drag.
  if (baseline)
    r.area(pts.data(), pts.size(), *baseline, c.with((draft ? 0.12 : 0.24) * c.a),
           c.with((draft ? 0.12 : 0.03) * c.a));
  if (!draft) r.polyline(pts.data(), pts.size(), c.with((t.light ? 0.14 : 0.22) * c.a), width + 4);
  r.polyline(pts.data(), pts.size(), c, width);
}

void Painter::dot(const std::string& key, double x, double y, double radius, const Color& c, double hot) const {
  if (hot > 0.0) {
    r.circle(x, y, radius + 4 + 8 * hot, c.with(0.18 * hot));
    r.arc(x, y, radius + 2.5 + 3.0 * hot, 0, 2 * M_PI, c.with(hot), 1.6);
  }
  const Image* img = skin.find(key);
  if (img && hot > 0.0) {
    const double size = 2 * (radius + kDotPad) * (1.0 + 0.25 * hot);
    r.image_scaled(*img, {x - size / 2, y - size / 2, size, size});
  } else if (img) {
    r.image(*img, x - radius - kDotPad, y - radius - kDotPad);
  } else {
    r.circle(x, y, radius * (1.0 + 0.25 * hot), c);
    r.arc(x, y, radius * (1.0 + 0.25 * hot), 0, 2 * M_PI, kWhite.with(0.6), 1.2);
  }
}

}  // namespace zaagbaker::ui
