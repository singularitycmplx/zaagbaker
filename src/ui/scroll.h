// A scrolling area, vertical or horizontal. A subclass says how long its content is and places
// it; the view clips it to its own bounds, scrolls with the wheel and shows a bar. In a vertical
// view the content fades out over the first and last kFade pixels; room is left above and below
// it, so that at either end of the scroll nothing is faded that cannot be brought further in.
//
// A horizontal view has its bar along the top, where it is in sight even when the bottom of a
// tall view is not. It answers a sideways wheel, Shift with the wheel, and the wheel over its bar;
// other turns of the wheel go to what is around it (unless it takes them all).
//
// Scrolling places the content again at another height, so components keep working in window
// coordinates. The offset moves in steps of 4 logical pixels, which are whole device pixels at
// every UI scale: cached pictures stay exact.
#pragma once

#include <string>

#include "ui/component.h"
#include "ui/editor_model.h"

namespace zaagbaker::ui {

class ScrollView : public Component {
 public:
  static constexpr double kBarWidth = 6, kBarSpace = 10;  // the bar, and the room kept for it
  static constexpr double kWheelStep = 48;                // per notch
  static constexpr double kFade = 15;                     // how far in from its edges content fades
  static constexpr double kMargin = 16;                   // above and below the content
  // Where the content is drawn and then faded: the view less the bar.
  Rect content_view() const {
    return horizontal_ ? Rect{bounds_.x, bounds_.y + bar_space(), bounds_.w, bounds_.h - bar_space()}
                       : Rect{bounds_.x, bounds_.y, bounds_.w - kBarSpace, bounds_.h};
  }
  double fade_depth() const { return horizontal_ ? 0.0 : kFade; }
  bool horizontal() const { return horizontal_; }

  // `key` names the view and keeps its position across rebuilds.
  ScrollView(EditorModel& model, const std::string& key, bool horizontal = false)
      : model_(model), key_("scroll." + key), horizontal_(horizontal) {
    id = key_;
  }

  int offset() const { return model_.choice(key_); }
  int max_offset() const;
  // Moves to an offset, as far as the content allows. True if it changed.
  bool scroll_to(double offset);

  void on_layout() override { place(); }
  bool clips_children() const override { return true; }
  bool interactive() const override { return true; }
  bool pointer_cursor(double x, double y) const override {
    return holding_ || (draggable() && bounds_.contains(x, y) && over_bar(x, y));
  }
  void hover(double x, double y) override { hovered_ = pointer_cursor(x, y); }
  bool press(const MouseEvent& e) override;
  void drag(const MouseEvent& e) override;
  void release(const MouseEvent&) override { holding_ = false; }
  bool wheel(const WheelEvent& e) override;
  void cancel() override { holding_ = hovered_ = false; }
  void paint(const Painter& p) override;
  void hash(Hash& h) const override { h.add(offset()).add(holding_).add(hovered_); }

 protected:
  virtual double bar_space() const { return kBarSpace; }
  Rect thumb() const;
  bool holding() const { return holding_; }
  // The length of the content along the way it scrolls.
  virtual double content_length() const = 0;
  // Places the content in `area`: as wide (a horizontal view: as high) as the view less the
  // bar, from its scrolled start.
  virtual void place_content(const Rect& area) = 0;

  EditorModel& model_;
  bool takes_every_wheel_ = false;  // a horizontal view with nothing around it that scrolls

 private:
  void place();
  double margin() const { return horizontal_ ? 0.0 : kMargin; }
  double view_length() const { return horizontal_ ? bounds_.w : bounds_.h; }
  double scrolled_length() const { return content_length() + 2 * margin(); }
  bool draggable() const { return max_offset() > 0 && view_length() > 32.0; }
  bool over_bar(double x, double y) const {
    return horizontal_ ? y < bounds_.y + bar_space() : x >= bounds_.x + bounds_.w - kBarSpace;
  }

  std::string key_;
  bool horizontal_;
  bool holding_ = false;  // the bar is being dragged
  double grab_ = 0.0;     // where on the thumb
};

}  // namespace zaagbaker::ui
