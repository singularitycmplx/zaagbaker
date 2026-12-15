// The link inspector: a floating panel that opens on a right click on a knob or slider that a
// modulator moves, or from a macro's TUNE button. For each link it shows where the setting travels
// (a minimum and a maximum, in the setting's own units), the source's live value on that track and
// as a short trace, and edits all of it at once: drag the ends, type a value, bend the curve.
// A macro's inspector adds its depth and a manual position, and lists everything the macro moves.
//
// Changes are heard and seen at once and are kept. The inspector closes with its X, on Esc, or on
// any click outside it; its pin keeps it open through clicks elsewhere.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "ui/editor_model.h"
#include "ui/modulation.h"
#include "ui/widgets.h"

namespace zaagbaker::ui {

class LinkInspector : public Component {
 public:
  static constexpr double kWidth = 332, kOpenSeconds = 0.12;
  static constexpr int kMaxLanes = 3, kHistory = 96;

  // A setting's inspector lists the links into `targets`. A macro's (`macro` >= 0) lists all of that
  // macro's links, and `targets` is empty.
  LinkInspector(EditorModel& model, std::string name, std::vector<int> targets, int macro, double x, double y,
                Size window, double now);

  bool closed() const { return closed_; }
  void close() { closed_ = true; }
  // A pinned inspector stays open when a click lands outside it.
  bool pinned() const { return pinned_; }
  // The combined section's numbers, as at this moment.
  struct Result {
    bool shown = false, level = false, active = false;
    int target = -1;
    double base_pct = 0, delta_pct = 0, result_pct = 0;  // of the setting's range
    std::string input_native, delta_native, result_native;
  };
  Result combined() const;
  bool editing() const { return edit_.lane >= 0; }
  bool cancel_edit();  // Esc while typing: true if there was something to cancel
  bool key(const KeyEvent& e);
  int lane_count() const { return static_cast<int>(lanes_.size()); }
  int macro() const { return macro_; }
  double progress() const { return open_; }

  bool interactive() const override { return true; }
  bool dragging() const override { return dragging_header_ || drag_.zone != Zone::Nowhere; }
  bool press(const MouseEvent& e) override;
  void drag(const MouseEvent& e) override;
  void release(const MouseEvent&) override;
  bool wheel(const WheelEvent& e) override;
  void hover(double x, double y) override {
    hovered_ = true;
    hx_ = x;
    hy_ = y;
  }
  void leave() override {
    hovered_ = false;
    hx_ = hy_ = -1;
  }
  void cancel() override {
    drag_ = {};
    dragging_header_ = false;
    hovered_ = false;
  }
  void tick(double now) override;
  void paint(const Painter& p) override;
  void hash(Hash& h) const override;
  void live_hash(Hash& h) const override;

  // For tests: the controls' places.
  enum class Zone {
    Nowhere, Close, Pin, Header, Remove, Invert, Track, MinBox, MaxBox, Curve, Depth, Position, Manual, Scroll
  };
  struct Hit {
    int lane = -1;
    Zone zone = Zone::Nowhere;
  };
  Hit hit_at(double x, double y) const;
  Rect zone_rect(int lane, Zone zone) const;
  double track_end_x(int lane, bool end) const;

 private:
  struct Lane {
    int source, target;
  };
  struct View {  // a link as drawn, in the units of the track (offsets from the setting)
    double a = 0, b = 0, base = 0, now = 0;
    bool has_now = false, level = false;
  };
  struct Axis { double lo = 0, hi = 0; };
  struct Drag {
    Zone zone = Zone::Nowhere;
    int lane = -1;
    int handle = 0;  // Track: 0 the minimum end, 1 the maximum end, 2 both
    double x0 = 0, y0 = 0, a0 = 0, b0 = 0;
  };
  struct Typing {  // a value being typed into a MIN or MAX box
    int lane = -1, which = 0;
    std::string text;
  };

  const RouteData* route_of(const Lane& lane) const;
  View view_of(const Lane& lane, const float (&env)[kModSources], bool playing) const;
  void update_axes();
  double track_x(int lane, double value) const;
  double limit(const Lane& lane) const;
  bool scales_level(const Lane& lane) const;
  void refresh();
  void layout();
  void apply_ends(const Lane& lane, double a, double b);
  void apply_route(const RouteData& r);
  void set_depth(double depth);
  void set_position(double position);
  void begin_edit(int lane, int which);
  void commit_edit();
  void drag_to(const MouseEvent& e);
  int scroll_max() const { return std::max(0, static_cast<int>(all_.size()) - kMaxLanes); }
  double head_height() const { return macro_ >= 0 ? 112 : 40; }
  std::string absolute(const Lane& lane, double offset) const;
  int common_target() const;  // the one destination every link moves, or -1
  bool result_available() const;
  Result result_at(const float (&env)[kModSources], bool playing) const;
  double normalised_value(int target, double offset) const;
  double contribution(const Lane& lane, const View& view, const Patch& patch) const;

  EditorModel& model_;
  std::string name_;
  std::vector<int> targets_;
  int macro_;
  Size window_;
  double anchor_x_, anchor_y_;
  std::vector<Lane> all_;    // every link, in order
  std::vector<Lane> lanes_;  // the ones shown: kMaxLanes from scroll_
  int scroll_ = 0;
  bool closed_ = false;
  bool pinned_ = false;
  double open_ = 0.0, last_tick_, sample_clock_ = 0.0;
  unsigned samples_ = 0;
  int head_ = 0;  // the next history slot
  int history_tail_ = 0;  // idle samples left before the last trace has scrolled off
  float history_[kMaxLanes][kHistory];
  long long history_key_[kMaxLanes];
  float result_history_[kHistory];
  uint64_t result_key_ = 0;
  Axis axes_[kMaxLanes];
  long long axis_key_[kMaxLanes]{};
  Drag drag_;
  bool dragging_header_ = false;
  double grabbed_x_ = 0, grabbed_y_ = 0;  // the pointer's place in the header when the drag began
  Typing edit_;
  double hx_ = -1, hy_ = -1;
};

}  // namespace zaagbaker::ui
