// The basic controls. Each is bound to a value by functions, so the same class serves any
// setting. A control without an action or setter is drawn disabled and ignores the mouse.
#pragma once

#include <functional>
#include <string>

#include "ui/component.h"
#include "ui/editor_state.h"

namespace zaagbaker::ui {

class Button : public Component {
 public:
  Button() = default;
  Button(std::string text, std::function<void()> action = {}) : text(std::move(text)), action(std::move(action)) {}

  std::string text;
  std::string icon;                  // "left", "right", "down", "close", "gear", "more": a symbol instead of text
  std::function<std::string()> label;  // if set, replaces text
  std::function<bool()> lit;         // shown as on
  std::function<void()> action;      // runs on press; empty = disabled
  int accent = 0;
  bool while_linking = false;        // works during modulation link mode too

  bool usable_while_linking() const override { return while_linking; }

  bool interactive() const override { return static_cast<bool>(action); }
  bool press(const MouseEvent& e) override;
  void release(const MouseEvent&) override { pressed_ = false; }
  void cancel() override { pressed_ = hovered_ = false; }
  void sprite_needs(SpriteNeeds& n) const override;
  void tick(double now) override;
  void paint(const Painter& p) override;
  void hash(Hash& h) const override;

 protected:
  bool is_lit() const { return lit && lit(); }
  std::string caption() const { return label ? label() : text; }
  ButtonState state() const;

  bool pressed_ = false;
  double glow_ = 0.0;        // how far the hover highlight has come, 0..1
  double last_tick_ = -1.0;
};

// A value box, optionally clickable.
class Field : public Component {
 public:
  explicit Field(std::function<std::string()> value) : value(std::move(value)) {}
  std::function<std::string()> value;
  std::function<void()> action;

  bool interactive() const override { return static_cast<bool>(action); }
  bool press(const MouseEvent& e) override {
    if (e.button != MouseButton::Left || !action) return false;
    action();
    return true;
  }

  void sprite_needs(SpriteNeeds& n) const override;
  void paint(const Painter& p) override;
  void hash(Hash& h) const override { h.add(value()).add(hovered_); }
};

// A rotary control. Its bounds are the knob's circle; the name and value go underneath.
// Dragging up and down changes it: 150 px for the whole range.
class Knob : public Component {
 public:
  std::string name;
  std::function<double()> norm;        // 0..1
  std::function<double()> display_norm; // optional effective value, without changing the drag base
  std::function<std::string()> value;  // the value as text
  std::function<void(double)> set;     // empty = read-only
  // If the value is being modulated: writes where it is right now (0..1) and returns true.
  // Shown as a white ring around the knob that follows it.
  std::function<bool(double*)> modulated;
  // True if a link or macro is routed into this setting: the knob is shown with a faint tint.
  std::function<bool()> linked;
  int accent = 0;
  bool bipolar = false;  // the coloured arc starts at the centre
  bool hover_value_overlay = false;  // show the value over the knob only while hovered or dragged
  bool pressed_value_overlay = false;  // only while the mouse is held
  bool label_above = false;  // the name goes above the knob instead of below it
  int key = -1;  // the module setting it changes (target_key), so the host does not fight a drag
  // What of it an envelope can be linked to.
  std::function<void(std::vector<LinkTarget>&)> targets;

  void link_targets(std::vector<LinkTarget>& out) const override {
    if (targets) targets(out);
  }

  // Places a knob of radius r centred on (cx, cy).
  void place(double cx, double cy, double r) { set_bounds({cx - r, cy - r, 2 * r, 2 * r}); }
  // The value box under the knob: as wide as the knob plus a margin, but never narrower than pill_min.
  double pill_width() const { return std::max(bounds_.w + 8, pill_min); }
  double pill_min = 56;  // a row of knobs in a narrow card sets this lower

  Rect footprint() const override;
  bool interactive() const override { return static_cast<bool>(set); }
  bool hit(double x, double y) const override;
  bool press(const MouseEvent& e) override;
  void drag(const MouseEvent& e) override;
  void release(const MouseEvent&) override { pressed_ = false; }
  void cancel() override { pressed_ = hovered_ = false; }
  int held_key() const override { return pressed_ ? key : -1; }
  void tick(double now) override;
  void sprite_needs(SpriteNeeds& n) const override;
  void paint(const Painter& p) override;
  void hash(Hash& h) const override;
  void live_hash(Hash& h) const override;
  void live_rects(std::vector<Rect>& out) const override;

 private:
  bool pressed_ = false;
  double start_y_ = 0.0, start_ = 0.0;
  double shown_ = -1.0;      // the position on screen: it follows the value
  double glow_ = 0.0;        // the hover ring
  double last_tick_ = -1.0;
};

// A horizontal bar with a thumb. With `inset`, the thumb travels that far inside the ends and
// the value is written to the left of the bar (the master fader); otherwise the name and value
// are written above it.
class Slider : public Component {
 public:
  std::string name;
  std::function<double()> norm;
  std::function<std::string()> value;
  std::function<void(double)> set;
  int accent = 0;
  int key = -1;  // as Knob::key
  double inset = 0.0;
  std::function<void(std::vector<LinkTarget>&)> targets;
  void link_targets(std::vector<LinkTarget>& out) const override { if (targets) targets(out); }
  // As Knob::modulated: shown as a white marker on the bar.
  std::function<bool(double*)> modulated;
  // As Knob::linked: the bar is shown with a faint tint.
  std::function<bool()> linked;
  // Empty: always usable. When it says no, the slider is greyed out and ignores the mouse.
  std::function<bool()> usable;
  bool active() const { return static_cast<bool>(set) && (!usable || usable()); }
  void live_hash(Hash& h) const override;
  void live_rects(std::vector<Rect>& out) const override;

  bool interactive() const override { return active(); }
  bool press(const MouseEvent& e) override;
  void drag(const MouseEvent& e) override;
  void release(const MouseEvent&) override { pressed_ = false; }
  void cancel() override { pressed_ = hovered_ = false; }
  int held_key() const override { return pressed_ ? key : -1; }
  void tick(double now) override;
  void sprite_needs(SpriteNeeds& n) const override;
  void paint(const Painter& p) override;
  void hash(Hash& h) const override;

 private:
  bool pressed_ = false;
  double shown_ = -1.0;  // the thumb's position on screen
  double last_tick_ = -1.0;
};

}  // namespace zaagbaker::ui
