#ifndef _USE_MATH_DEFINES
#define _USE_MATH_DEFINES
#endif

#include "ui/widgets.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace zaagbaker::ui {
namespace {
constexpr double kKnobStart = 0.75 * M_PI, kKnobEnd = 2.25 * M_PI;  // 270 degrees from the bottom left
int px(double v) { return static_cast<int>(v); }
}  // namespace

// ---- Button ----

bool Button::press(const MouseEvent& e) {
  if (e.button != MouseButton::Left || !action) return false;
  pressed_ = true;
  action();
  return true;
}

ButtonState Button::state() const {
  if (!action) return is_lit() ? ButtonState::OffOn : ButtonState::Off;
  if (pressed_) return ButtonState::Pressed;
  if (is_lit()) return ButtonState::On;
  return hovered_ ? ButtonState::Hover : ButtonState::Normal;
}

void Button::sprite_needs(SpriteNeeds& n) const { n.buttons.insert({px(bounds_.w), px(bounds_.h)}); }

// The hover highlight fades in and out; it does not snap.
void Button::tick(double now) {
  const double dt = last_tick_ < 0 ? 0.0 : std::min(now - last_tick_, 0.1);
  last_tick_ = now;
  const double target = hovered_ && action ? 1.0 : 0.0;
  glow_ = std::abs(target - glow_) < 1e-3 ? target : approach(glow_, target, dt, kHoverRate);
}

void Button::paint(const Painter& p) {
  const Rect& q = bounds_;
  const ButtonState s = state();
  if (s == ButtonState::Normal || s == ButtonState::Hover) {
    // Crossfade from the normal body to the hovered one.
    p.button_body(q, ButtonState::Normal, accent);
    if (glow_ > 0.002) p.button_body(q, ButtonState::Hover, accent, glow_);
  } else {
    p.button_body(q, s, accent);
  }
  if (!icon.empty()) {
    p.icon(icon, q.x + q.w / 2, q.y + q.h / 2, s);
    return;
  }
  const Color ink = s == ButtonState::On ? p.t.on_primary : (s == ButtonState::Off ? p.t.text_faint : p.t.text);
  p.label(q.x + q.w / 2, q.y + q.h / 2 + 3.8, caption(), q.w < 60 ? 10 : 10.5, ink, true, Align::Center);
}

void Button::hash(Hash& h) const {
  h.add(state()).add(hovered_).add(caption()).add(static_cast<int>(glow_ * 512.0));
}

// ---- Field ----

void Field::sprite_needs(SpriteNeeds& n) const { n.pills.insert({px(bounds_.w), px(bounds_.h)}); }

void Field::paint(const Painter& p) {
  p.pill(bounds_);
  p.label(bounds_.x + bounds_.w / 2, bounds_.y + bounds_.h / 2 + 4.2, value(), 12, p.t.text, true, Align::Center);
  if (action) {
    const double x = bounds_.x + bounds_.w - 16, y = bounds_.y + bounds_.h / 2;
    const Point arrow[] = {{x - 4, y - 2}, {x, y + 2}, {x + 4, y - 2}};
    p.r.polyline(arrow, 3, hovered_ ? p.t.text : p.t.text_dim, 1.5);
  }
}

// ---- Knob ----

Rect Knob::footprint() const {
  const double w = pill_width();
  if (label_above) return {bounds_.x + bounds_.w / 2 - w / 2, bounds_.y - 16, w, bounds_.h + 16};
  return {bounds_.x + bounds_.w / 2 - w / 2, bounds_.y, w, bounds_.h + 34};
}

bool Knob::hit(double x, double y) const {
  const double r = bounds_.w / 2;
  return std::hypot(x - (bounds_.x + r), y - (bounds_.y + r)) <= r + 6;
}

bool Knob::press(const MouseEvent& e) {
  if (e.button != MouseButton::Left || !set) return false;
  pressed_ = true;
  start_y_ = e.y;
  start_ = norm();
  return true;
}

void Knob::drag(const MouseEvent& e) {
  if (pressed_) set(std::clamp(start_ + (start_y_ - e.y) / 150.0, 0.0, 1.0));
}

void Knob::sprite_needs(SpriteNeeds& n) const {
  n.knobs.insert(px(bounds_.w / 2));
  n.pills.insert({px(pill_width()), 17});
}

// The pointer swings to a new value; while it is held, it stays under the mouse.
void Knob::tick(double now) {
  const double dt = last_tick_ < 0 ? 0.0 : std::min(now - last_tick_, 0.1);
  last_tick_ = now;
  const double target = std::clamp(display_norm && !pressed_ ? display_norm() : norm(), 0.0, 1.0);
  if (shown_ < 0 || pressed_) shown_ = target;
  else shown_ = std::abs(target - shown_) < 1e-4 ? target : approach(shown_, target, dt, kValueRate);
  const double ring = hovered_ && set ? 1.0 : 0.0;
  glow_ = std::abs(ring - glow_) < 1e-3 ? ring : approach(glow_, ring, dt, kHoverRate);
}

void Knob::paint(const Painter& p) {
  const double rad = bounds_.w / 2, cx = bounds_.x + rad, cy = bounds_.y + rad;
  const bool enabled = static_cast<bool>(set);
  const double v = std::clamp(shown_ < 0 ? (display_norm ? display_norm() : norm()) : shown_, 0.0, 1.0);
  const double angle = kKnobStart + (kKnobEnd - kKnobStart) * v;
  const Color colour = enabled ? p.t.accent(accent) : mix(p.t.accent(accent), p.t.panel, 0.42);
  char key[48];
  auto sprite = [&](const char* part) {
    std::snprintf(key, sizeof key, "knob/%d/%s", px(rad), part);
    return p.skin.find(key);
  };
  char arc_name[16];
  std::snprintf(arc_name, sizeof arc_name, enabled ? "arc%d" : "arcoff%d", accent);
  const Image* body = sprite(enabled ? "body" : "body_off");
  const Image* arc = sprite(arc_name);
  const Image* pointer = sprite(enabled ? "ptr" : "ptr_off");
  const double x = bounds_.x - kKnobPad, y = bounds_.y - kKnobPad;
  if (body && arc && pointer) {
    p.layer(layer, bounds_.grown(kKnobPad), Hash().add(v).add(enabled).add(accent).add(bipolar).add(cx).add(cy).value(),
            [&](Painter& into) {
              into.r.image(*body, x, y);
              if (bipolar && std::abs(v - 0.5) > 0.001) {
                const double center = (kKnobStart + kKnobEnd) * 0.5;
                into.r.image_wedge(*arc, x, y, cx, cy, rad + kKnobPad,
                                   std::min(center, angle) - 0.02, std::max(center, angle) + 0.02);
              } else if (!bipolar && v > 0.001) {
                // A little beyond both ends, so the round caps are not cut flat.
                into.r.image_wedge(*arc, x, y, cx, cy, rad + kKnobPad, kKnobStart - 0.22,
                                   v > 0.999 ? kKnobEnd + 0.22 : angle + 0.02);
              }
              into.r.image_rotated(*pointer, cx, cy, angle);
            });
  } else {
    const double cap = rad * 0.68;
    p.r.arc(cx, cy, rad - 2, kKnobStart, kKnobEnd, p.t.text.with(0.14), 3.8);
    if (bipolar && std::abs(v - 0.5) > 0.001) {
      const double center = (kKnobStart + kKnobEnd) * 0.5;
      p.r.arc(cx, cy, rad - 2, std::min(center, angle), std::max(center, angle), colour, 3.8);
    } else if (!bipolar && v > 0.001) p.r.arc(cx, cy, rad - 2, kKnobStart, angle, colour, 3.8);
    p.r.circle(cx, cy, cap, mix(p.t.panel, p.t.text, 0.14));
    p.r.arc(cx, cy, cap, 0, 2 * M_PI, p.t.text.with(0.28), 1.2);
    const Point line[2] = {{cx + 0.34 * cap * std::cos(angle), cy + 0.34 * cap * std::sin(angle)},
                           {cx + 0.88 * cap * std::cos(angle), cy + 0.88 * cap * std::sin(angle)}};
    p.r.polyline(line, 2, enabled ? p.t.text : p.t.text_dim, 2.6);
  }
  // A setting a link or macro drives: tinted inside and outlined, whether or not a note is on.
  const bool is_linked = enabled && linked && linked();
  if (is_linked) {
    p.r.circle(cx, cy, rad * 0.9, colour.with(0.20));
    p.r.arc(cx, cy, rad + 2.0, 0, 2 * M_PI, colour.with(0.72), 1.6);
  }
  double now = 0.0;
  if (modulated && modulated(&now)) {
    const double end = kKnobStart + (kKnobEnd - kKnobStart) * std::clamp(now, 0.0, 1.0);
    const Color white = p.t.light ? p.t.text : rgb(0xFFFFFF);
    const double ring = rad + 3.5;
    if (end > kKnobStart + 0.01) p.r.arc(cx, cy, ring, kKnobStart, end, white.with(0.75), 1.8);
    p.r.circle(cx + ring * std::cos(end), cy + ring * std::sin(end), 3.0, white.with(0.95));
  }
  if (enabled && (glow_ > 0.002 || pressed_))
    p.r.arc(cx, cy, rad * 0.68 + 1.5, 0, 2 * M_PI, p.t.primary.with(pressed_ ? 0.9 : 0.55 * glow_), 1.4);
  const Color name_ink = is_linked ? mix(p.t.text_dim, colour, 0.50) : p.t.text_dim;
  const Color value_ink = !enabled ? p.t.text_dim : (is_linked ? mix(p.t.text, colour, 0.30) : p.t.text);
  if (label_above) p.label(cx, cy - rad - 5, name, 9, name_ink, true, Align::Center);
  else p.label(cx, cy + rad + 12, name, 9, name_ink, true, Align::Center);
  if (hover_value_overlay || pressed_value_overlay) {
    if (pressed_ || (hover_value_overlay && hovered_)) {
      const double w = pill_width();
      const Rect box{cx - w / 2, cy - 8.5, w, 17};
      p.pill(box);
      p.label(cx, box.y + 12.3, value(), 10.5, value_ink, false, Align::Center);
    }
    return;
  }
  const double w = pill_width();
  const Rect box{cx - w / 2, cy + rad + 17, w, 17};
  p.pill(box);
  p.label(cx, box.y + 12.3, value(), 10.5, value_ink, false, Align::Center);
}

void Knob::hash(Hash& h) const {
  h.add(norm()).add(value()).add(hovered_).add(pressed_).add(static_cast<int>(shown_ * 4096.0)).add(static_cast<int>(glow_ * 512.0))
      .add(linked ? linked() : false);
}

void Knob::live_hash(Hash& h) const {
  double now = 0.0;
  if (modulated && modulated(&now)) h.add(static_cast<int>(now * 1000.0));
  else if (modulated) h.add(-1);
}

void Knob::live_rects(std::vector<Rect>& out) const {
  if (modulated) out.push_back(footprint().grown(kKnobPad));
}

// ---- Slider ----

bool Slider::press(const MouseEvent& e) {
  if (e.button != MouseButton::Left || !active()) return false;
  pressed_ = true;
  drag(e);
  return true;
}

void Slider::drag(const MouseEvent& e) {
  if (pressed_) set(std::clamp((e.x - (bounds_.x + inset)) / (bounds_.w - 2 * inset), 0.0, 1.0));
}

void Slider::sprite_needs(SpriteNeeds& n) const { n.bars.insert(px(bounds_.w)); }

void Slider::tick(double now) {
  const double dt = last_tick_ < 0 ? 0.0 : std::min(now - last_tick_, 0.1);
  last_tick_ = now;
  const double target = std::clamp(norm(), 0.0, 1.0);
  if (shown_ < 0 || pressed_) shown_ = target;
  else shown_ = std::abs(target - shown_) < 1e-4 ? target : approach(shown_, target, dt, kValueRate);
}

void Slider::paint(const Painter& p) {
  const Rect& q = bounds_;
  const bool enabled = active();
  const double v = std::clamp(shown_ < 0 ? norm() : shown_, 0.0, 1.0);
  const double cy = q.y + q.h / 2, tx = q.x + inset + (q.w - 2 * inset) * v, by = cy - kBarHeight / 2;
  char key[48];
  std::snprintf(key, sizeof key, "bar/%d/track", px(q.w));
  const Image* track = p.skin.find(key);
  std::snprintf(key, sizeof key, "bar/%d/%s%d", px(q.w), enabled ? "fill" : "off", accent);
  const Image* fill = p.skin.find(key);
  if (track && fill) {
    p.r.image(*track, q.x - kBarPad, by - kBarPad);
    if (v > 0.001)
      p.r.image_clipped(*fill, q.x - kBarPad, by - kBarPad,
                        {q.x - kBarPad, by - kBarPad, tx - q.x + kBarPad, kBarHeight + 2 * kBarPad});
  } else {
    p.r.fill({q.x, by, q.w, kBarHeight}, 3, p.t.well);
    p.r.fill({q.x, by, tx - q.x, kBarHeight}, 3, p.t.accent(accent));
  }
  if (linked && linked()) p.r.fill({q.x, by, q.w, kBarHeight}, 3, p.t.accent(accent).with(0.16));
  std::snprintf(key, sizeof key, enabled ? "thumb/n" : "thumb/off%d", accent);
  const double tr = enabled ? kThumbRadius : kThumbRadius - 2;
  if (!p.sprite(key, tx - tr, cy - tr, kDotPad)) {
    p.r.circle(tx, cy, tr, p.t.light ? rgb(0xFFFFFF) : p.t.text);
    p.r.arc(tx, cy, tr, 0, 2 * M_PI, p.t.accent(accent), 1.2);
  }
  if (enabled && (hovered_ || pressed_)) p.r.arc(tx, cy, tr + 2.5, 0, 2 * M_PI, p.t.primary.with(0.8), 1.4);
  double moved = 0.0;
  if (modulated && modulated(&moved)) {
    const Color white = p.t.light ? p.t.text : rgb(0xFFFFFF);
    const double mx = q.x + inset + (q.w - 2 * inset) * std::clamp(moved, 0.0, 1.0);
    p.r.fill({std::min(tx, mx), cy - 1, std::fabs(mx - tx), 2}, 1, white.with(0.75));
    p.r.circle(mx, cy, 3.5, white.with(0.95));
    p.r.arc(mx, cy, 3.5, 0, 2 * M_PI, p.t.bg.with(0.8), 1.0);
  }
  const std::string text = value ? value() : std::string();
  if (inset > 0) {
    p.label(q.x - 12, cy + 3.5, text, 10, p.t.text_dim, true, Align::Right);
  } else {
    p.label(q.x, q.y - 3, name, 9, p.t.text_dim, true);
    p.label(q.x + q.w, q.y - 3, text, 10.5, p.t.text, false, Align::Right);
  }
}

void Slider::live_hash(Hash& h) const {
  double now = 0.0;
  if (modulated && modulated(&now)) h.add(static_cast<int>(now * 1000.0));
  else if (modulated) h.add(-1);
}

void Slider::live_rects(std::vector<Rect>& out) const {
  if (!modulated) return;
  Rect area = bounds_.grown(8);
  // The labels above are taken whole: text cut by the clip does not repaint to the same pixels.
  if (inset <= 0) {
    area.y -= 8;
    area.h += 8;
  }
  out.push_back(area);
}

void Slider::hash(Hash& h) const {
  h.add(norm()).add(hovered_).add(pressed_).add(static_cast<int>(shown_ * 4096.0)).add(active()).add(linked ? linked() : false);
  if (value) h.add(value());
}

}  // namespace zaagbaker::ui
