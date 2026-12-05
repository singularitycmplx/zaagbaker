#include "ui/popup_menu.h"
#include "ui/markdown_image.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <sstream>

namespace zaagbaker::ui {

PopupMenu::PopupMenu(std::vector<MenuItem> items, std::string title, double x, double y, Size window, double now)
    : items_(std::move(items)), title_(std::move(title)), anchor_x_(x), anchor_y_(y), last_tick_(now),
      glow_(items_.size(), 0.0), window_(window) {
  static std::atomic<uint64_t> next{1};
  serial_ = next.fetch_add(1);
  id = "menu";
  double height = kPad * 2 + (title_.empty() ? 0 : kTitle);
  for (const MenuItem& it : items_) height += kItem + (it.separator ? kSeparator : 0);
  content_height_ = height;
  height = std::min(height, std::max(1.0, static_cast<double>(window.h) - 12.0));
  // To the lower right of the pointer; flipped where it would leave the window.
  double left = x + 8, top = y + 4;
  if (left + kWidth > window.w - 6) left = x - 8 - kWidth;
  if (top + height > window.h - 6) top = y - 4 - height;
  left = std::clamp(left, 6.0, std::max(6.0, window.w - 6 - kWidth));
  top = std::clamp(top, 6.0, std::max(6.0, window.h - 6 - height));
  set_bounds({std::floor(left), std::floor(top), kWidth, height});
}

std::unique_ptr<PopupMenu> PopupMenu::confirmation(std::string message, std::string cancel,
                                                   std::string confirm, std::function<void()> on_confirm, Size window,
                                                   double now) {
  std::vector<MenuItem> items(2);
  items[0].label = std::move(cancel);
  items[1].label = std::move(confirm);
  items[1].checked = true;
  items[1].action = std::move(on_confirm);
  auto dialog = std::make_unique<PopupMenu>(std::move(items), "CONFIRMATION", 0, 0, window, now);
  dialog->modal_ = true;
  dialog->message_ = std::move(message);
  dialog->bounds_ = {std::floor((window.w - 640.0) / 2), std::floor((window.h - 184.0) / 2), 640, 184};
  dialog->anchor_x_ = window.w / 2;
  dialog->anchor_y_ = window.h / 2;
  dialog->backdrop_ = {0, 0, static_cast<double>(window.w), static_cast<double>(window.h)};
  return dialog;
}

std::unique_ptr<PopupMenu> PopupMenu::notice(std::string title, std::string message, std::string button, Size window,
                                             double now) {
  auto dialog = confirmation(std::move(message), std::move(button), {}, {}, window, now);
  dialog->items_.resize(1);
  dialog->glow_.resize(1);
  dialog->title_ = std::move(title);
  return dialog;
}

void PopupMenu::spotlight_keyboard(Rect keyboard, Size window) {
  backdrop_ = {0, 0, double(window.w), double(window.h)};
  spotlight_ = keyboard;
  backdrop_opacity_ = 0.68;
  const double w = std::min(480.0, std::max(1.0, double(window.w) - 12));
  const double h = 150;
  // Centred across the window, just above the keys: the same place as the envelope freezer's wizard.
  bounds_ = {std::floor((double(window.w) - w) / 2), std::max(6.0, keyboard.y - h - 12), w, h};
  anchor_x_ = bounds_.x;
  anchor_y_ = bounds_.y + bounds_.h;
}

std::unique_ptr<PopupMenu> PopupMenu::announcement(std::string title, std::string markdown,
                                                   std::vector<MenuItem> items, Size window, double now,
                                                   std::map<std::string, Image> images) {
  auto dialog = std::make_unique<PopupMenu>(std::move(items), std::move(title), 0, 0, window, now);
  dialog->modal_ = dialog->markdown_modal_ = true;
  const double w = std::min(640.0, std::max(1.0, double(window.w) - 24));
  const double h = std::min(520.0, std::max(1.0, double(window.h) - 24));
  dialog->bounds_ = {(window.w - w) / 2, (window.h - h) / 2, w, h};
  dialog->anchor_x_ = window.w / 2; dialog->anchor_y_ = window.h / 2;
  dialog->backdrop_ = {0, 0, double(window.w), double(window.h)};
  dialog->markdown_images_ = std::move(images);
  // Wrap at word boundaries; retain UTF-8 sequences when breaking a long word.
  const std::size_t width = std::max<std::size_t>(12, static_cast<std::size_t>((w - 48) / 8));
  std::istringstream input(markdown);
  std::string line;
  while (std::getline(input, line)) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    std::string alt, image_url;
    if (markdown_image(line, &alt, &image_url)) {
      auto image = dialog->markdown_images_.find(image_url);
      if (image != dialog->markdown_images_.end() && !image->second.empty()) {
        const double factor = std::min({1.0, (w - 52) / image->second.w, 640.0 / image->second.h});
        dialog->markdown_lines_.push_back({alt, false, image_url, image->second.h * factor + 12});
      } else {
        dialog->markdown_lines_.push_back({alt.empty() ? "[Image unavailable]" : "[Image: " + alt + "]", false});
      }
      continue;
    }
    bool heading = !line.empty() && line[0] == '#';
    if (heading) { auto i = line.find_first_not_of("# "); line = i == std::string::npos ? "" : line.substr(i); }
    if (line.rfind("- ", 0) == 0 || line.rfind("* ", 0) == 0) line.replace(0, 2, "• ");
    // Render emphasis markers as text styling at paragraph granularity; links show their label and URL.
    for (std::size_t i = 0; i < line.size();) {
      if (line[i] == '*' || line[i] == '`') { line.erase(i, 1); continue; }
      if (line[i] == '[') {
        const auto end = line.find("](", i), close = end == std::string::npos ? end : line.find(')', end + 2);
        if (close != std::string::npos) { line.replace(i, close - i + 1, line.substr(i + 1, end - i - 1) + " (" + line.substr(end + 2, close - end - 2) + ")"); }
      }
      ++i;
    }
    while (line.size() > width) {
      std::size_t cut = line.rfind(' ', width);
      if (cut == std::string::npos || cut == 0) {
        cut = width;
        while (cut < line.size() && (static_cast<unsigned char>(line[cut]) & 0xc0) == 0x80) ++cut;
      }
      dialog->markdown_lines_.push_back({line.substr(0, cut), heading});
      line.erase(0, cut); if (!line.empty() && line[0] == ' ') line.erase(0, 1);
    }
    dialog->markdown_lines_.push_back({line, heading});
  }
  dialog->content_height_ = 0;
  for (const auto& entry : dialog->markdown_lines_) dialog->content_height_ += entry.height;
  return dialog;
}

Rect PopupMenu::item_rect(std::size_t i) const {
  if (modal_) return button_rect(i);
  double y = bounds_.y + kPad + (title_.empty() ? 0 : kTitle) + (modal_ ? 52 : 0);
  for (std::size_t k = 0; k < items_.size(); ++k) {
    if (items_[k].separator) y += kSeparator;
    if (k == i) break;
    y += kItem;
  }
  return {bounds_.x + kPad, y - scroll_, bounds_.w - 2 * kPad, kItem};
}

Rect PopupMenu::button_rect(std::size_t i) const {
  // A single button sits at the right; two share the width.
  if (items_.size() == 1) return {bounds_.x + bounds_.w - 162, bounds_.y + bounds_.h - 42, 140, 28};
  const double width = (bounds_.w - (items_.size() + 1) * 22.0) / items_.size();
  return {bounds_.x + 22 + i * (width + 22), bounds_.y + bounds_.h - 42, width, 28};
}

int PopupMenu::item_at(double x, double y) const {
  if (modal_ && bounds_.contains(x, y)) {
    for (std::size_t i = 0; i < items_.size(); ++i)
      if (button_rect(i).contains(x, y)) return static_cast<int>(i);
    return -1;
  }
  if (!bounds_.contains(x, y) || y < bounds_.y + kPad + (title_.empty() ? 0 : kTitle) || y >= bounds_.y + bounds_.h - kPad) return -1;
  for (std::size_t i = 0; i < items_.size(); ++i)
    if (item_rect(i).contains(x, y)) return static_cast<int>(i);
  return -1;
}

void PopupMenu::choose(int i) {
  if (closing_ || i < 0) return;
  if (items_[i].folder) {
    if (open_item_ == i && submenu_) { submenu_.reset(); open_item_ = -1; return; }
    const Rect row = item_rect(i);
    double x = bounds_.x + bounds_.w - 8;
    if (x + 8 + kWidth > window_.w - 6) x = bounds_.x;
    submenu_ = std::make_unique<PopupMenu>(items_[i].children, "", x, row.y - 4, window_, last_tick_);
    open_item_ = i;
    return;
  }
  if (!items_[i].keep_open) closing_ = true;
  hot_ = i;
  if (items_[i].action) items_[i].action();
}

bool PopupMenu::hit(double x, double y) const {
  return bounds_.contains(x, y) || (submenu_ && submenu_->hit(x, y));
}

bool PopupMenu::wheel(const WheelEvent& e) {
  if (submenu_ && submenu_->hit(e.x, e.y)) return submenu_->wheel(e);
  if (!bounds_.contains(e.x, e.y)) return false;
  const double viewport = markdown_modal_ ? std::max(0.0, bounds_.h - 106) : bounds_.h;
  scroll_ = std::clamp(scroll_ - e.steps * kItem * 2, 0.0, std::max(0.0, content_height_ - viewport));
  submenu_.reset(); open_item_ = -1;
  return true;
}

bool PopupMenu::press(const MouseEvent& e) {
  if (submenu_ && submenu_->hit(e.x, e.y)) {
    submenu_->press(e);
    if (submenu_->closing()) closing_ = true;
    return true;
  }
  if (closing_ || !bounds_.contains(e.x, e.y)) return false;
  choose(item_at(e.x, e.y));
  return true;
}

void PopupMenu::release(const MouseEvent& e) {
  if (e.button == MouseButton::Right && std::hypot(e.x - anchor_x_, e.y - anchor_y_) > 10) choose(item_at(e.x, e.y));
}

void PopupMenu::hover(double x, double y) {
  hovered_ = true;
  if (submenu_ && submenu_->hit(x, y)) { submenu_->hover(x, y); return; }
  hot_ = item_at(x, y);
}

void PopupMenu::tick(double now) {
  const double dt = std::clamp(now - last_tick_, 0.0, 0.1);
  last_tick_ = now;
  open_ = std::clamp(open_ + (closing_ ? -dt / kCloseSeconds : dt / kOpenSeconds), 0.0, 1.0);
  if (submenu_) submenu_->tick(now);
  for (std::size_t i = 0; i < glow_.size(); ++i) {
    const double target = static_cast<int>(i) == hot_ ? 1.0 : 0.0;
    glow_[i] = approach(glow_[i], target, dt, kHoverRate);
  }
}

void PopupMenu::paint(const Painter& p) {
  const double u = 1.0 - open_, e = 1.0 - u * u * u;  // eases out
  if (e <= 0.001) return;
  const Theme& t = p.t;
  // Grows from the corner nearest the pointer while sliding a few pixels into place.
  const double scale = 0.92 + 0.08 * e;
  const double ox = anchor_x_ < bounds_.x + bounds_.w / 2 ? bounds_.x : bounds_.x + bounds_.w;
  const double oy = anchor_y_ < bounds_.y + bounds_.h / 2 ? bounds_.y : bounds_.y + bounds_.h;
  const double slide = (oy == bounds_.y ? -6.0 : 6.0) * (1.0 - e);
  auto fx = [&](double x) { return ox + (x - ox) * scale; };
  auto fy = [&](double y) { return oy + (y - oy) * scale + slide; };
  const Rect box{fx(bounds_.x), fy(bounds_.y), bounds_.w * scale, bounds_.h * scale};
  if (modal_) {
    // A modal (the ideal-note notice and the like) floats well above the page: a big, thick shadow.
    p.big_shadow(box, 12, 26, 12, (t.light ? 0.45 : 0.70) * e);
  } else {
    const double shadow = (t.light ? 0.020 : 0.055) * e;
    for (int k = 5; k >= 1; --k)
      p.r.fill({box.x - k * 2.0, box.y - k * 2.0 + 5.0, box.w + k * 4.0, box.h + k * 4.0}, 12 + k * 2.0,
               rgb(0x000000).with(shadow));
  }
  if (!p.draft) p.r.blur_region(box, 12, 14, Hash(serial_).add(box.w).add(box.y).value());
  if (modal_) {
    const Color dim = rgb(0x000000).with(backdrop_opacity_ * e);
    if (spotlight_.w > 0 && spotlight_.h > 0) {
      const double left = std::clamp(spotlight_.x, 0.0, backdrop_.w);
      const double right = std::clamp(spotlight_.x + spotlight_.w, left, backdrop_.w);
      const double top = std::clamp(spotlight_.y, 0.0, backdrop_.h);
      const double bottom = std::clamp(spotlight_.y + spotlight_.h, top, backdrop_.h);
      p.r.fill({0, 0, backdrop_.w, top}, 0, dim);
      p.r.fill({0, bottom, backdrop_.w, backdrop_.h - bottom}, 0, dim);
      p.r.fill({0, top, left, bottom - top}, 0, dim);
      p.r.fill({right, top, backdrop_.w - right, bottom - top}, 0, dim);
    } else {
      p.r.fill(backdrop_, 0, dim);
    }
  }
  p.r.fill(box, 12, mix(t.panel, t.text, 0.03).with((p.draft ? 0.98 : 0.86) * e));
  p.r.stroke(box, 12, t.text.with(0.20 * e), 1);
  if (!title_.empty())
    p.label(fx(bounds_.x + 16), fy(bounds_.y + kPad + 15), title_, 9, t.text_dim.with(e), true);
  if (modal_) {
    if (markdown_modal_) {
      const Rect clip{bounds_.x + 20, bounds_.y + 42, bounds_.w - 40, std::max(0.0, bounds_.h - 106)};
      p.r.push_clip(&clip, 1);
      double y = clip.y - scroll_;
      for (const auto& line : markdown_lines_) {
        if (y + line.height >= clip.y && y < clip.y + clip.h) {
          auto image = markdown_images_.find(line.image_url);
          if (!line.image_url.empty() && image != markdown_images_.end()) {
            const double height = line.height - 12;
            const double width = height * image->second.w / image->second.h;
            p.r.image_scaled(image->second, {clip.x + 2, y + 4, width, height}, 4);
          } else {
            p.label(clip.x + 2, y + 16, line.text, line.heading ? 15 : 12, t.text.with(e), line.heading);
          }
        }
        y += line.height;
      }
      p.r.pop_clip();
      if (content_height_ > clip.h && clip.h > 0) {
        const double thumb = std::max(18.0, clip.h * clip.h / content_height_);
        const double top = clip.y + (clip.h - thumb) * scroll_ / (content_height_ - clip.h);
        p.r.fill({clip.x + clip.w - 3, top, 3, thumb}, 1.5, t.text_dim.with(0.7 * e));
      }
    } else {
    double line_y = bounds_.y + 67;
    for (std::size_t from = 0; from <= message_.size(); line_y += 20) {
      const std::size_t to = std::min(message_.find('\n', from), message_.size());
      p.label(bounds_.x + 22, line_y, message_.substr(from, to - from), 12, t.text.with(e), false);
      from = to + 1;
    }
    }
    for (std::size_t i = 0; i < items_.size(); ++i) {
      const Rect button = button_rect(i);
      const bool main = markdown_modal_ ? i + 1 == items_.size() : (i == 1 || items_.size() == 1);
      const Color tint = main ? t.primary : t.text_dim;
      p.r.fill(button, 7, tint.with((main ? 0.22 : 0.10) * e));
      p.r.stroke(button, 7, tint.with(0.55 * e), 1);
      p.label(button.x + button.w / 2, button.y + 18, items_[i].label, 10.5, t.text.with(e), true, Align::Center);
    }
    return;
  }
  const Rect clip{bounds_.x, bounds_.y + kPad + (title_.empty() ? 0 : kTitle), bounds_.w, bounds_.h - 2 * kPad - (title_.empty() ? 0 : kTitle)};
  p.r.push_clip(&clip, 1);
  // The rows come in one after another, each sliding up into place and fading in.
  const double stagger = 0.035;
  for (std::size_t i = 0; i < items_.size(); ++i) {
    const MenuItem& it = items_[i];
    const Rect r = item_rect(i);
    const double start = std::min(0.6, stagger * static_cast<double>(i));
    const double ri = ease_out((open_ - start) / (1.0 - start));
    if (ri <= 0.001) continue;
    const double rise = 6.0 * (1.0 - ri);
    auto ry = [&](double y) { return fy(y) + rise; };
    if (it.separator)
      p.r.fill({fx(r.x + 6), ry(r.y - kSeparator / 2), (r.w - 12) * scale, 1}, 0, t.text.with(0.14 * ri * e));
    const Color tint = it.danger ? t.tertiary : t.primary;
    const Rect row{fx(r.x), ry(r.y + 1), r.w * scale, (r.h - 2) * scale};
    if (it.checked) p.r.fill(row, 7, tint.with(0.16 * ri * e));
    if (glow_[i] > 0.0) {
      p.r.fill(row, 7, tint.with(0.30 * glow_[i] * ri * e));
      p.r.fill({row.x, row.y + 5, 2.5, row.h - 10}, 1.25, tint.with(glow_[i] * ri * e));
    }
    const Color ink = it.danger ? mix(t.text, t.tertiary, 0.45) : t.text;
    double text_x = r.x + 12 + 3 * glow_[i] + 32.0 * it.depth;
    if (!it.glyph.empty()) {
      std::vector<Point> line;
      for (const Point& q : it.glyph) line.push_back({fx(text_x + 22 * q.x), ry(r.y + 7 + 12 * q.y)});
      p.r.polyline(line.data(), line.size(), (it.checked ? t.primary : t.text_dim).with(ri * e), 1.6);
      text_x += 32;
    }
    p.label(fx(text_x), ry(r.y + 17), it.label, 10.5, ink.with(ri * e), true);
    if (it.folder) {
      const double cx = fx(r.x + r.w - 15), cy = ry(r.y + r.h / 2);
      const Point arrow[] = {{cx - 3 * scale, cy - 4 * scale}, {cx + 2 * scale, cy}, {cx - 3 * scale, cy + 4 * scale}};
      p.r.polyline(arrow, 3, t.text.with(0.8 * ri * e), 1.8);
    } else if (it.checked) p.r.circle(fx(r.x + r.w - 11), ry(r.y + r.h / 2), 3 * scale, t.primary.with(ri * e));
  }
  p.r.pop_clip();
  if (submenu_) submenu_->paint(p);
}

void PopupMenu::hash(Hash& h) const {
  h.add(serial_).add(open_).add(hot_).add(closing_).add(scroll_).add(open_item_);
  if (submenu_) submenu_->hash(h);
  for (double g : glow_) h.add(g);
}

}  // namespace zaagbaker::ui
