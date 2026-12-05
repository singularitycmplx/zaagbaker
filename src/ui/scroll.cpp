#include "ui/scroll.h"

#include <algorithm>
#include <cmath>

namespace zaagbaker::ui {

int ScrollView::max_offset() const {
  // Up to the next step, so the end of the content can always be reached.
  return static_cast<int>(std::ceil(std::max(0.0, scrolled_length() - view_length()) / 4.0)) * 4;
}

void ScrollView::place() {
  int& at = model_.choice(key_);
  at = std::clamp(at, 0, max_offset()) / 4 * 4;
  if (horizontal_) place_content({bounds_.x - at, bounds_.y + bar_space(), content_length(), bounds_.h - bar_space()});
  else place_content({bounds_.x, bounds_.y + kMargin - at, bounds_.w - kBarSpace, content_length()});
}

bool ScrollView::scroll_to(double offset) {
  int& at = model_.choice(key_);
  const int next = std::clamp(static_cast<int>(std::lround(offset / 4.0)) * 4, 0, max_offset());
  if (next == at) return false;
  at = next;
  place();
  return true;
}

Rect ScrollView::thumb() const {
  const double length = view_length(), content = std::max(scrolled_length(), 1.0);
  const double size = std::max(32.0, length * std::min(1.0, length / content));
  const int most = max_offset();
  const double at = most ? (length - size) * offset() / most : 0.0;
  if (horizontal_) return {bounds_.x + at, bounds_.y, size, bar_space()};
  return {bounds_.x + bounds_.w - kBarWidth, bounds_.y + at, kBarWidth, size};
}

bool ScrollView::press(const MouseEvent& e) {
  // Only the bar takes the mouse; empty content does nothing.
  if (e.button != MouseButton::Left || !draggable() || !over_bar(e.x, e.y)) return false;
  const Rect t = thumb();
  const double at = horizontal_ ? e.x : e.y;
  const double from = horizontal_ ? t.x : t.y, size = horizontal_ ? t.w : t.h;
  holding_ = true;
  grab_ = at >= from && at < from + size ? at - from : size / 2;  // elsewhere: jump there
  drag(e);
  return true;
}

void ScrollView::drag(const MouseEvent& e) {
  if (!holding_) return;
  const Rect t = thumb();
  const double room = view_length() - (horizontal_ ? t.w : t.h);
  const double at = horizontal_ ? e.x - bounds_.x : e.y - bounds_.y;
  if (room > 0) scroll_to((at - grab_) / room * max_offset());
}

bool ScrollView::wheel(const WheelEvent& e) {
  if (max_offset() == 0) return false;
  if (horizontal_) {
    if (!takes_every_wheel_ && !e.across && !e.shift && !over_bar(e.x, e.y)) return false;
  } else if (e.across) {
    return false;
  }
  // At least one step for any movement, so fine-grained wheels work too.
  const double by = -e.steps * kWheelStep;
  scroll_to(offset() + (std::fabs(by) < 4 ? std::copysign(4.0, by) : by));
  return true;  // also at an end: the wheel does not fall through to something else
}

void ScrollView::paint(const Painter& p) {
  if (max_offset() == 0) return;
  const Rect t = thumb();
  const Rect track = horizontal_ ? Rect{bounds_.x, t.y, bounds_.w, t.h} : Rect{t.x, bounds_.y, t.w, bounds_.h};
  p.r.fill(track, kBarWidth / 2, p.t.text.with(0.05));
  p.r.fill(t, kBarWidth / 2, p.t.text.with(holding_ || (hovered_ && draggable()) ? 0.45 : 0.25));
}

}  // namespace zaagbaker::ui
