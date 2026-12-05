// The interface every part of the editor implements: panels, buttons, knobs and graph editors
// are all Components in one tree. A component places its own children inside its bounds, so it
// can be moved or resized by changing one rectangle, and it declares what the skin must bake
// for it, so adding one needs no change elsewhere.
//
//   statics   scene(), decorate(), sprite_needs()   -> baked once per theme, scale and size
//   picture   paint(), paint_overlay()              -> every frame that changed
//   redraw    hash(), live_hash(), live_rects()     -> what "changed" means
//   input     interactive(), hit(), press(), drag(), release(), wheel(), hover(), leave()
//   time      tick()
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <functional>
#include <memory>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "ui/renderer.h"
#include "ui/skin.h"
#include "ui/theme.h"

namespace zaagbaker::ui {

// Corner radii of the design standard. Spacing follows a 4 px grid with 12 px gutters.
inline constexpr double kPanelCorner = 16;
inline constexpr double kWellCorner = 10;
inline constexpr double kButtonCorner = 8;
inline constexpr double kGutter = 12;

// Motion. Everything that animates moves towards its target with these: fast at first, then
// settling, so no change is a jump. The rates are per second.
inline constexpr double kHoverRate = 14.0;   // hover and press highlights
inline constexpr double kValueRate = 22.0;   // knob and slider positions
// The approach to a target after dt seconds at `rate`.
inline double approach(double value, double target, double dt, double rate) {
  return value + (target - value) * (1.0 - std::exp(-rate * std::max(0.0, dt)));
}
// Starts quickly and slows to rest.
inline double ease_out(double t) {
  const double u = 1.0 - std::clamp(t, 0.0, 1.0);
  return 1.0 - u * u * u;
}

// FNV-1a over the bytes of what is added.
class Hash {
 public:
  explicit Hash(uint64_t seed = 1469598103934665603ull) : h_(seed) {}
  template <typename T>
  Hash& add(const T& v) {
    unsigned char bytes[sizeof v];
    std::memcpy(bytes, &v, sizeof v);
    for (unsigned char b : bytes) h_ = (h_ ^ b) * 1099511628211ull;
    return *this;
  }
  Hash& add(const std::string& s) {
    for (char c : s) add(c);
    return add(s.size());
  }
  uint64_t value() const { return h_; }

 private:
  uint64_t h_;
};

// ---- Layout helpers: one place to say how an area is divided ----

struct Track {
  double px = 0;    // a fixed size, or
  double flex = 0;  // a share of what is left
};
inline Track fixed(double px) { return {px, 0}; }
inline Track flex(double weight = 1) { return {0, weight}; }
// Cuts `area` into side-by-side (or stacked) rectangles with `gap` between them, in whole
// pixels. The last flexible track takes up the rounding.
std::vector<Rect> row(const Rect& area, const std::vector<Track>& tracks, double gap = kGutter);
std::vector<Rect> column(const Rect& area, const std::vector<Track>& tracks, double gap = kGutter);

// ---- What the skin bakes for a tree of components ----

struct StaticScene {
  std::vector<Rect> panels;  // frosted glass
  std::vector<Rect> wells;   // sunken plot areas
};

struct SpriteNeeds {
  std::set<std::pair<int, int>> buttons, pills;  // width, height
  std::set<std::pair<int, int>> cards, wells;    // panels and wells that scroll: width, height
  std::set<int> knobs;                           // radius
  std::set<int> bars;                            // width
};

// ---- Input ----

enum class MouseButton : uint8_t { Left, Right };

struct MouseEvent {
  double x = 0, y = 0;  // logical pixels
  MouseButton button = MouseButton::Left;
  bool shift = false, ctrl = false;
  int clicks = 1;  // 2 for the second press of a double click
};

struct WheelEvent {
  double x = 0, y = 0;
  double steps = 0;  // notches; positive = away from the user (sideways: to the left)
  bool shift = false, ctrl = false;
  bool across = false;  // a sideways wheel or swipe: only for what scrolls horizontally
};

// A key for whatever is being typed into. `Text` carries what was pasted.
enum class Key : uint8_t {
  Nothing, Char, Text, Enter, Escape, Backspace, Delete, Left, Right, Up, Down, Home, End, Tab, PageUp, PageDown
};

struct KeyEvent {
  Key key = Key::Nothing;
  char32_t ch = 0;  // Key::Char; with ctrl, the letter in lower case
  bool shift = false, ctrl = false;
  std::string text;  // Key::Text
};

// ---- Modulation link mode ----

// Something on screen that an envelope can be linked to.
struct LinkTarget {
  Point at;
  double radius = 9;
  std::string name;           // "EQ 3"
  std::vector<int> params;    // the modulation targets it offers
  std::vector<bool> usable;   // false: the parameter does nothing here
  std::string note;
  bool valid = true;          // false: shown as something that cannot be linked
};

// ---- Drawing ----

enum class ButtonState : uint8_t { Normal, Hover, Pressed, On, Off, OffOn };

// Draws the design standard: baked sprites where the skin has them, plain geometry where not.
class Painter {
 public:
  // `draft`: the skin has no background for this window size (a resize is under way, or the
  // first bake is not done).
  Painter(Renderer& r, const Skin& skin, bool draft) : r(r), skin(skin), t(skin.theme), draft(draft) {}
  Painter on(Renderer& other) const { return {other, skin, draft}; }

  Renderer& r;
  const Skin& skin;
  const Theme& t;
  const bool draft;

  void label(double x, double y, const std::string& s, double size, const Color& c, bool bold = false,
             Align align = Align::Left) const {
    r.text(x, y, s.c_str(), {size, c, bold, align});
  }
  // A sprite whose artwork has a margin of `pad` around logical (x, y). False if not baked.
  bool sprite(const std::string& key, double x, double y, double pad, double alpha = 1.0) const;
  // A cached layer; a draft is drawn directly, its layout changes all the time.
  void layer(int id, const Rect& bounds, uint64_t version, const std::function<void(Painter&)>& paint) const;
  // `alpha` fades the body, so two states can be crossfaded.
  void button_body(const Rect& q, ButtonState state, int accent, double alpha = 1.0) const;
  // The symbol of an icon button: "left", "right", "close" or "gear".
  void icon(const std::string& name, double cx, double cy, ButtonState state) const;
  void pill(const Rect& q) const;
  // A glass panel and a sunken area that move with a scroll, so they cannot be part of the
  // window's background.
  void card(const Rect& q) const;
  void well(const Rect& q) const;
  // A curve with a soft glow, and optionally a shaded area down (or up) to a baseline.
  void curve(const std::vector<Point>& pts, const Color& c, double width, const double* baseline = nullptr) const;
  // A graph handle. `hot` (0..1) grows it and adds a halo.
  void dot(const std::string& key, double x, double y, double radius, const Color& c, double hot = 0.0) const;
  // A soft shadow under a floating rounded rectangle: a few faint layers, a little below the shape.
  void drop_shadow(const Rect& q, double corner, int spread, double alpha) const {
    for (int k = spread; k >= 1; --k)
      r.fill({q.x - k, q.y - k + 3, q.w + 2.0 * k, q.h + 2.0 * k}, corner + k, rgb(0x000000).with(alpha));
  }
  // A large, thick shadow for a panel that floats well above the page: `spread` px out from its
  // edge and `drop` px lower, about `alpha` at the edge. Each layer is a share of it, so they add up.
  void big_shadow(const Rect& q, double corner, int spread, double drop, double alpha) const {
    const double each = alpha / spread;
    for (int k = spread; k >= 1; --k)
      r.fill({q.x - k, q.y - k + drop, q.w + 2.0 * k, q.h + 2.0 * k}, corner + k, rgb(0x000000).with(each));
  }
};

// ---- The component ----

class Component {
 public:
  Component() = default;
  virtual ~Component() = default;
  Component(const Component&) = delete;
  Component& operator=(const Component&) = delete;

  std::string id;        // for tests and tools, e.g. "eq.main.graph"
  int layer = 0;         // base number for cached layers, unique in the tree
  bool visible = true;

  const Rect& bounds() const { return bounds_; }
  // The space it takes up on screen, including labels outside its bounds.
  virtual Rect footprint() const { return bounds_; }
  void set_bounds(const Rect& r) {
    bounds_ = r;
    on_layout();
  }

  template <typename T, typename... A>
  T& add(A&&... args) {
    auto child = std::make_unique<T>(std::forward<A>(args)...);
    T& ref = *child;
    children_.push_back(std::move(child));
    return ref;
  }
  const std::vector<std::unique_ptr<Component>>& children() const { return children_; }
  Component* find(const std::string& wanted);

  // Places the children inside bounds().
  virtual void on_layout() {}

  // True for a scrolling viewport: its children are drawn and take the mouse only inside its
  // bounds, and their panels, wells, titles and grids are drawn each frame rather than baked.
  virtual bool clips_children() const { return false; }

  virtual void scene(StaticScene&) const {}
  virtual void decorate(const Painter&) const {}  // titles and grids, baked into the background
  virtual void sprite_needs(SpriteNeeds&) const {}

  virtual void paint(const Painter&) {}
  virtual void paint_overlay(const Painter&) {}  // above all components of the page: tooltips
  virtual bool overlaying() const { return false; }  // paint_overlay would draw something

  virtual void hash(Hash&) const {}
  virtual void live_hash(Hash&) const {}                 // spectrum, playheads
  virtual void live_rects(std::vector<Rect>&) const {}   // where those are drawn
  // Advances animations to `now` (seconds).
  virtual void tick(double now) { (void)now; }

  // Whether the component can be hovered and pressed.
  virtual bool interactive() const { return false; }
  virtual bool hit(double x, double y) const { return bounds_.contains(x, y); }
  virtual bool pointer_cursor(double, double) const { return interactive(); }
  // True claims the press: the component then gets the drags and the release.
  virtual bool press(const MouseEvent&) { return false; }
  virtual void drag(const MouseEvent&) {}
  virtual void release(const MouseEvent&) {}
  virtual bool wheel(const WheelEvent&) { return false; }
  virtual void hover(double x, double y) {
    (void)x;
    (void)y;
    hovered_ = true;
  }
  virtual void leave() { hovered_ = false; }
  // Adds what of this component an envelope can be linked to (and what of its kind cannot).
  virtual void link_targets(std::vector<LinkTarget>&) const {}
  // Whether it still takes the mouse while a link is being made: tabs and the like.
  virtual bool usable_while_linking() const { return false; }
  // The data under the component was replaced: forget what was held or hovered.
  virtual void cancel() { hovered_ = false; }
  // The module setting being changed by a drag (its target_key), or -1: host values do not
  // overwrite it.
  virtual int held_key() const { return -1; }
  // Something is being dragged that Esc should drop.
  virtual bool dragging() const { return false; }

  bool hovered() const { return hovered_; }

 protected:
  Rect bounds_;
  bool hovered_ = false;

 private:
  std::vector<std::unique_ptr<Component>> children_;
};

}  // namespace zaagbaker::ui
