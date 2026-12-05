#ifndef _USE_MATH_DEFINES
#define _USE_MATH_DEFINES
#endif

#include "ui/point_editor.h"

#include <algorithm>
#include <cmath>

namespace zaagbaker::ui {

int PointEditor::pick(double x, double y) const {
  if (!editable()) return -1;
  int best = -1;
  double best_d = pick_radius();
  for (int i = 0; i < slots(); ++i) {
    if (!present(i)) continue;
    const Point q = position(i);
    const double d = std::hypot(x - q.x, y - q.y);
    // Of points on top of each other, the one drawn last wins.
    if (d <= best_d) {
      best_d = d;
      best = i;
    }
  }
  return best;
}

int PointEditor::hot() const {
  const int i = drag_ >= 0 ? drag_ : (menu_point_ >= 0 ? menu_point_ : hover_);
  return i >= 0 && i < slots() && present(i) ? i : -1;
}

double PointEditor::glow(int i) const {
  const auto it = glow_.find(i);
  return it == glow_.end() ? 0.0 : it->second;
}

void PointEditor::forget() {
  glow_.clear();
  hover_ = drag_ = menu_point_ = -1;
  selected_.clear();
  boxing_ = group_ = false;
}

bool PointEditor::press(const MouseEvent& e) {
  if (!editable()) return false;
  int i = pick(e.x, e.y);
  if (e.button == MouseButton::Right) {
    if (i >= 0) {
      open_point_menu(i, e.x, e.y);
      return true;
    }
    if (!bounds_.contains(e.x, e.y)) return false;
    i = add_at(e.x, e.y);
    if (i < 0) {
      notice_ = full_message();
      notice_until_ = model_.now() + 1.4;
      notice_x_ = e.x;
      notice_y_ = e.y;
      return true;
    }
    forget();
    // The new point is under the pointer and follows it while the button is held.
    drag_ = hover_ = i;
    moved_ = true;
    offset_x_ = offset_y_ = 0.0;
    return true;
  }
  if (i < 0) {
    if (!selectable() || !bounds_.contains(e.x, e.y)) return false;
    selected_.clear();
    boxing_ = true;
    moved_ = false;
    hover_ = -1;
    press_x_ = box_x_ = e.x;
    press_y_ = box_y_ = e.y;
    return true;
  }
  if (e.clicks == 2 && removable(i)) {
    remove(i);
    forget();
    hover_ = pick(e.x, e.y);
    return true;
  }
  const Point q = position(i);
  drag_ = hover_ = i;
  moved_ = false;
  press_x_ = e.x;
  press_y_ = e.y;
  offset_x_ = q.x - e.x;
  offset_y_ = q.y - e.y;
  group_ = selected(i);
  if (group_) begin_group_move(selected_);
  else selected_.clear();
  return true;
}

void PointEditor::drag(const MouseEvent& e) {
  if (!boxing_ && (drag_ < 0 || !present(drag_))) return;
  // A click must not nudge the point.
  if (!moved_ && std::hypot(e.x - press_x_, e.y - press_y_) < 2.0) return;
  moved_ = true;
  if (boxing_) {
    const Rect area = bounds_.grown(8);
    box_x_ = std::clamp(e.x, area.x, area.x + area.w);
    box_y_ = std::clamp(e.y, area.y, area.y + area.h);
    selected_.clear();
    for (int i = 0; i < slots(); ++i) {
      if (!present(i)) continue;
      const Point q = position(i);
      if (q.x >= std::min(press_x_, box_x_) && q.x <= std::max(press_x_, box_x_) &&
          q.y >= std::min(press_y_, box_y_) && q.y <= std::max(press_y_, box_y_))
        selected_.insert(i);
    }
  } else if (group_) {
    move_group(e.x - press_x_, e.y - press_y_);
  } else {
    move_to(drag_, e.x + offset_x_, e.y + offset_y_);
  }
}

void PointEditor::release(const MouseEvent& e) {
  drag_ = -1;
  boxing_ = group_ = false;
  hover_ = pick(e.x, e.y);
}

void PointEditor::paint_selection_box(const Painter& p) const {
  if (!boxing_ || !moved_) return;
  const Rect box{std::min(press_x_, box_x_), std::min(press_y_, box_y_), std::fabs(box_x_ - press_x_),
                 std::fabs(box_y_ - press_y_)};
  p.r.fill(box, 2, p.t.text.with(0.10));
  p.r.stroke(box, 2, p.t.text.with(0.70), 1);
}

bool PointEditor::wheel(const WheelEvent& e) {
  const int i = drag_ >= 0 ? drag_ : pick(e.x, e.y);
  if (i < 0) return false;
  if (drag_ < 0) hover_ = i;
  if (!adjust(i, e.steps, e.shift, e.ctrl)) {
    notice_ = e.shift ? "NO SECOND SETTING" : "NOTHING TO ADJUST";
    notice_until_ = model_.now() + 0.9;
    notice_x_ = e.x;
    notice_y_ = e.y;
  }
  return true;
}

void PointEditor::hover(double x, double y) {
  hovered_ = true;
  hover_ = pick(x, y);
}

void PointEditor::leave() {
  hovered_ = false;
  hover_ = -1;
}

void PointEditor::open_point_menu(int i, double x, double y) {
  std::vector<MenuItem> items = type_items(i);
  if (removable(i)) {
    MenuItem del;
    del.label = "Delete";
    del.glyph = {{0.2, 0.15}, {0.8, 0.85}, {0.5, 0.5}, {0.8, 0.15}, {0.2, 0.85}};
    del.danger = true;
    del.separator = !items.empty();
    del.action = [this, i] {
      remove(i);
      forget();
    };
    items.push_back(del);
  }
  if (items.empty()) return;
  menu_point_ = i;
  model_.open_menu(std::move(items), describe(i).title, x, y);
}

void PointEditor::tick(double now) {
  const double dt = last_tick_ < 0 ? 0.0 : std::clamp(now - last_tick_, 0.0, 0.1);
  last_tick_ = now;
  if (menu_point_ >= 0 && !model_.menu_open()) menu_point_ = -1;
  if (!notice_.empty() && now >= notice_until_) notice_.clear();
  const int target = hot();
  if (target >= 0) glow_.emplace(target, 0.0);
  for (auto it = glow_.begin(); it != glow_.end();) {
    it->second = std::clamp(it->second + (it->first == target ? dt : -dt) / kGlowSeconds, 0.0, 1.0);
    if (it->second <= 0.0 && it->first != target) it = glow_.erase(it);
    else ++it;
  }
}

void PointEditor::paint_overlay(const Painter& p) {
  const Theme& t = p.t;
  const Size window = model_.window();
  auto box_at = [&](double cx, double top, double w, double h) {
    return Rect{std::floor(std::clamp(cx - w / 2, 6.0, window.w - 6 - w)),
                std::floor(std::clamp(top, 6.0, window.h - 6 - h)), w, h};
  };
  auto frame = [&](const Rect& b, const Color& accent, double alpha) {
    p.r.fill({b.x - 2, b.y + 3, b.w + 4, b.h + 2}, 10, rgb(0x000000).with(0.22 * alpha));
    p.r.fill(b, 8, mix(t.panel, t.well, 0.5).with(0.94 * alpha));
    p.r.stroke(b, 8, accent.with(0.75 * alpha), 1);
  };
  if (!notice_.empty()) {
    const Rect b = box_at(notice_x_, notice_y_ - 40, 18 + 6.2 * notice_.size(), 24);
    frame(b, t.tertiary, 1.0);
    p.label(b.x + b.w / 2, b.y + 15.5, notice_, 9.5, t.text, true, Align::Center);
    return;
  }
  const int i = hot();
  if (i < 0 || menu_point_ >= 0) return;
  const double alpha = glow(i);
  if (alpha <= 0.01) return;
  const Readout info = describe(i);
  const Point q = position(i);
  // Wide enough for the longest line (about 6 px per character at these sizes).
  const double w = std::max({150.0, 20 + 6.4 * info.title.size(), 20 + 6.2 * info.detail.size(),
                             20 + 5.0 * info.hint.size()});
  const double h = info.hint.empty() ? 40 : 54;
  const double above = q.y - h - 20;
  // Above the point, where it hides the fewest others; below it at the top of the window.
  const Rect b = box_at(q.x, above < 6 ? q.y + 22 : above + 5 * (1 - alpha), w, h);
  const Color c = colour(t, i);
  frame(b, c, alpha);
  p.label(b.x + 10, b.y + 15, info.title, 9.5, mix(c, t.text, 0.35).with(alpha), true);
  p.label(b.x + 10, b.y + 31, info.detail, 11, t.text.with(alpha), false);
  if (!info.hint.empty()) p.label(b.x + 10, b.y + 46, info.hint, 8.5, t.text_dim.with(alpha), false);
}

void PointEditor::hash(Hash& h) const {
  h.add(hovered_).add(hover_).add(drag_).add(menu_point_).add(notice_);
  for (const auto& [i, v] : glow_) h.add(i).add(v);
  for (const int i : selected_) h.add(i);
  h.add(selected_.size()).add(boxing_).add(box_x_).add(box_y_);
}

}  // namespace zaagbaker::ui
