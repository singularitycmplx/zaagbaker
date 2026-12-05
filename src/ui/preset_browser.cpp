#ifndef _USE_MATH_DEFINES
#define _USE_MATH_DEFINES
#endif

#include "ui/preset_browser.h"
#include "ui/modal.h"

#include <algorithm>
#include <cmath>
#include <functional>
#include <system_error>

#include "ui/scroll.h"

namespace zaagbaker::ui {
namespace {

namespace fs = std::filesystem;
using community::Card;
using community::Feed;

constexpr double kTau = 2 * M_PI;

// ---- Text ----

std::string cut(const Painter& p, const std::string& s, double width, double size, bool bold) {
  const TextStyle style{size, p.t.text, bold, Align::Left};
  if (p.r.text_width(s.c_str(), style) <= width) return s;
  std::string out = s;
  while (!out.empty()) {
    // Back one whole character.
    std::size_t to = out.size() - 1;
    while (to > 0 && (static_cast<unsigned char>(out[to]) & 0xC0) == 0x80) --to;
    out.resize(to);
    if (p.r.text_width((out + "...").c_str(), style) <= width) break;
  }
  return out + "...";
}

// Lines of at most `width`, estimated so that layout and painting agree.
std::vector<std::string> wrap(const std::string& text, double width, double size) {
  const auto most = static_cast<std::size_t>(std::max(8.0, width / (size * 0.57)));
  std::vector<std::string> lines;
  std::string line;
  std::size_t used = 0;
  std::size_t space = std::string::npos, space_used = 0;
  for (std::size_t i = 0; i < text.size();) {
    std::size_t n = 1;
    while (i + n < text.size() && (static_cast<unsigned char>(text[i + n]) & 0xC0) == 0x80) ++n;
    if (text[i] == '\n') {
      lines.push_back(line);
      line.clear();
      used = 0;
      space = std::string::npos;
      i += n;
      continue;
    }
    if (text[i] == ' ') {
      space = line.size();
      space_used = used;
    }
    line.append(text, i, n);
    i += n;
    if (++used <= most) continue;
    if (space != std::string::npos && space > 0) {
      lines.push_back(line.substr(0, space));
      line.erase(0, space + 1);
      used -= space_used + 1;
    } else {
      const std::size_t keep = line.size() - n;
      lines.push_back(line.substr(0, keep));
      line.erase(0, keep);
      used = 1;
    }
    space = std::string::npos;
  }
  if (!line.empty()) lines.push_back(line);
  return lines;
}

std::string note_name(int note) {
  static const char* names[] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
  if (note < 0 || note > 127) return {};
  return names[note % 12] + std::to_string(note / 12 - 1);
}

std::string compact(int n) {
  if (n < 1000) return std::to_string(n);
  if (n < 10000) return std::to_string(n / 1000) + "." + std::to_string(n / 100 % 10) + "k";
  return std::to_string(n / 1000) + "k";
}

std::string utf8_of(const fs::path& p) {
  const auto s = p.u8string();
  return {s.begin(), s.end()};
}

// ---- Icons ----

// A filled polygon, drawn as thin rows.
void polygon(const Painter& p, const std::vector<Point>& pts, const Color& c) {
  double top = pts[0].y, bottom = pts[0].y;
  for (const Point& q : pts) {
    top = std::min(top, q.y);
    bottom = std::max(bottom, q.y);
  }
  constexpr double kRow = 0.5;
  for (double y = top; y < bottom; y += kRow) {
    std::vector<double> xs;
    const double mid = y + kRow / 2;
    for (std::size_t i = 0; i < pts.size(); ++i) {
      const Point a = pts[i], b = pts[(i + 1) % pts.size()];
      if ((a.y <= mid && b.y > mid) || (b.y <= mid && a.y > mid)) xs.push_back(a.x + (mid - a.y) / (b.y - a.y) * (b.x - a.x));
    }
    std::sort(xs.begin(), xs.end());
    for (std::size_t i = 0; i + 1 < xs.size(); i += 2) p.r.fill({xs[i], y, xs[i + 1] - xs[i], kRow}, 0, c);
  }
}

// An icon about `s` across, centred on (x, y). `filled`: the active form of heart and star.
void icon(const Painter& p, const std::string& name, double x, double y, double s, const Color& c, bool filled = false) {
  const double h = s / 2;
  auto line = [&](std::initializer_list<Point> pts, double width = 1.6) {
    const std::vector<Point> v(pts);
    p.r.polyline(v.data(), v.size(), c, width);
  };
  if (name == "play") {
    polygon(p, {{x - h * 0.65, y - h}, {x + h, y}, {x - h * 0.65, y + h}}, c);
  } else if (name == "stop") {
    p.r.fill({x - h * 0.75, y - h * 0.75, s * 0.75, s * 0.75}, 1.5, c);
  } else if (name == "heart" || name == "star") {
    std::vector<Point> shape;
    if (name == "heart") {
      for (int i = 0; i < 28; ++i) {
        const double a = i * kTau / 28;
        const double u = 16 * std::pow(std::sin(a), 3);
        const double v = 13 * std::cos(a) - 5 * std::cos(2 * a) - 2 * std::cos(3 * a) - std::cos(4 * a);
        shape.push_back({x + u * h / 16, y - (v + 2) * h / 16});
      }
    } else {
      for (int i = 0; i < 10; ++i) {
        const double a = -M_PI / 2 + i * M_PI / 5, r = i % 2 ? h * 0.45 : h * 1.05;
        shape.push_back({x + r * std::cos(a), y + r * std::sin(a)});
      }
    }
    if (filled) polygon(p, shape, c);
    shape.push_back(shape.front());
    p.r.polyline(shape.data(), shape.size(), c, 1.3);
  } else if (name == "download") {
    line({{x, y - h}, {x, y + h * 0.35}});
    line({{x - h * 0.55, y - h * 0.2}, {x, y + h * 0.35}, {x + h * 0.55, y - h * 0.2}});
    line({{x - h * 0.8, y + h * 0.9}, {x + h * 0.8, y + h * 0.9}});
  } else if (name == "search") {
    p.r.arc(x - h * 0.2, y - h * 0.2, h * 0.65, 0, kTau, c, 1.6);
    line({{x + h * 0.3, y + h * 0.3}, {x + h, y + h}});
  } else if (name == "folder") {
    line({{x - h, y + h * 0.7}, {x - h, y - h * 0.7}, {x - h * 0.25, y - h * 0.7}, {x, y - h * 0.4}, {x + h, y - h * 0.4},
          {x + h, y + h * 0.7}, {x - h, y + h * 0.7}},
         1.4);
  } else if (name == "right") {
    line({{x - h * 0.35, y - h * 0.65}, {x + h * 0.35, y}, {x - h * 0.35, y + h * 0.65}});
  } else if (name == "down") {
    line({{x - h * 0.65, y - h * 0.35}, {x, y + h * 0.35}, {x + h * 0.65, y - h * 0.35}});
  } else if (name == "close") {
    line({{x - h * 0.6, y - h * 0.6}, {x + h * 0.6, y + h * 0.6}});
    line({{x + h * 0.6, y - h * 0.6}, {x - h * 0.6, y + h * 0.6}});
  } else if (name == "note") {
    p.r.circle(x - h * 0.35, y + h * 0.55, h * 0.4, c);
    line({{x, y + h * 0.55}, {x, y - h * 0.9}, {x + h * 0.7, y - h * 0.55}});
  } else if (name == "grid") {
    for (int i = 0; i < 4; ++i) p.r.fill({x - h + (i % 2) * (h + 1), y - h + (i / 2) * (h + 1), h - 1, h - 1}, 1, c);
  } else if (name == "list") {
    for (int i = -1; i <= 1; ++i) line({{x - h, y + i * h * 0.7}, {x + h, y + i * h * 0.7}});
  } else if (name == "trend") {
    line({{x - h, y + h * 0.6}, {x - h * 0.25, y - h * 0.15}, {x + h * 0.2, y + h * 0.25}, {x + h, y - h * 0.6}});
    line({{x + h * 0.4, y - h * 0.6}, {x + h, y - h * 0.6}, {x + h, y}});
  } else if (name == "new") {
    for (int i = 0; i < 4; ++i) {
      const double a = i * M_PI / 4;
      line({{x - h * std::cos(a), y - h * std::sin(a)}, {x + h * std::cos(a), y + h * std::sin(a)}}, 1.3);
    }
  } else if (name == "top") {
    p.r.fill({x - h, y + h * 0.1, s * 0.25, h * 0.8}, 1, c);
    p.r.fill({x - s * 0.125, y - h * 0.9, s * 0.25, h * 1.8}, 1, c);
    p.r.fill({x + h - s * 0.25, y - h * 0.3, s * 0.25, h * 1.2}, 1, c);
  } else if (name == "user") {
    p.r.arc(x, y - h * 0.4, h * 0.45, 0, kTau, c, 1.5);
    p.r.arc(x, y + h * 1.15, h * 0.95, M_PI * 1.12, M_PI * 1.88, c, 1.5);
  }
}

// ---- Artwork ----

// Two colours of a preset's own, from its name and creator.
std::pair<Color, Color> art_colors(const Painter& p, const std::string& seed) {
  const uint64_t h = Hash().add(seed).value();
  const double hue = (h % 3600) / 3600.0;
  const double turn = 0.10 + (h >> 20 & 255) / 255.0 * 0.22;
  const Color a = from_hsv({hue, 0.66, 1.0}), b = from_hsv({std::fmod(hue + turn, 1.0), 0.80, 0.96});
  // A little of the theme, so the wall of cards belongs to the editor.
  return {mix(a, p.t.primary, 0.14), mix(b, p.t.secondary, 0.10)};
}

// The picture of a preset: a shaded ground and its waveform. Without a rendered preview, a shape
// made from the seed. `played` 0..1 lights the bars up to the playback position (negative: all).
void artwork(const Painter& p, const Rect& r, const std::string& seed, const std::vector<uint8_t>& shape,
             double corner, double played, double lift) {
  const auto [a, b] = art_colors(p, seed);
  const Color ground = mix(p.t.bg, rgb(0x000000), 0.35);
  p.r.gradient(r, corner, mix(ground, a, 0.34 + 0.08 * lift), mix(ground, b, 0.10 + 0.06 * lift));
  // Faint teeth along the bottom.
  const uint64_t h = Hash().add(seed).value();
  const double tooth = 18 + static_cast<double>(h % 22);
  std::vector<Point> saw;
  for (double x = r.x + 6; x + tooth <= r.x + r.w - 6; x += tooth) {
    saw.push_back({x, r.y + r.h - 6});
    saw.push_back({x + tooth, r.y + r.h - 6 - r.h * 0.16});
    saw.push_back({x + tooth, r.y + r.h - 6});
  }
  if (saw.size() > 2) p.r.polyline(saw.data(), saw.size(), mix(a, b, 0.5).with(0.16), 1);

  const double inner = r.w - 20;
  const int n = std::clamp(static_cast<int>(inner / 4.0), 12, 160);
  const double step = inner / n, middle = r.y + r.h / 2, tallest = r.h * 0.40;
  for (int i = 0; i < n; ++i) {
    const double u = static_cast<double>(i) / std::max(1, n - 1);
    double v;
    if (!shape.empty()) {
      const std::size_t from = i * shape.size() / n, to = std::max(from + 1, (i + 1) * shape.size() / n);
      int most = 0;
      for (std::size_t k = from; k < to && k < shape.size(); ++k) most = std::max<int>(most, shape[k]);
      v = most / 255.0;
    } else {
      const double teeth = 3 + static_cast<double>(h % 5);
      const double ramp = std::fmod(u * teeth, 1.0);
      const double swell = std::sin(u * M_PI * (1 + (h >> 8 & 3)) + (h >> 12 & 7));
      v = (0.22 + 0.70 * (1.0 - ramp)) * (0.55 + 0.45 * swell * swell);
    }
    const double half = std::max(1.0, v * tallest);
    Color c = mix(a, b, u);
    if (shape.empty()) c = c.with(0.55);
    if (played >= 0 && u > played) c = c.with(0.28);
    p.r.fill({r.x + 10 + i * step, middle - half, std::max(1.0, step - 1.4), 2 * half}, 1, c);
  }
  if (played >= 0) p.r.fill({r.x + 10 + played * inner, r.y + 6, 1.5, r.h - 12}, 0, p.t.text.with(0.85));
}

// ---- Small parts ----

class Label : public Component {
 public:
  Label(std::string text, double size, bool bold = false, int tone = 0, Align align = Align::Left)
      : text_(std::move(text)), size_(size), bold_(bold), tone_(tone), align_(align) {}
  // With a link, an address in the text (from "https://" on) is a link that opens with it.
  std::function<void(const std::string&)> link;
  bool interactive() const override { return static_cast<bool>(link) && text_.find(kLinkStart) != std::string::npos; }
  bool press(const MouseEvent& e) override {
    if (e.button != MouseButton::Left || !interactive() || !link_box_.contains(e.x, e.y)) return false;
    link(text_.substr(text_.find(kLinkStart)));
    return true;
  }
  void paint(const Painter& p) override {
    const Color c = tone_ == 0 ? p.t.text : tone_ == 1 ? p.t.text_dim : tone_ == 2 ? p.t.primary : p.t.secondary;
    const double y = bounds_.y + bounds_.h / 2 + size_ * 0.36;
    const std::size_t at = link ? text_.find(kLinkStart) : std::string::npos;
    if (at == std::string::npos) {
      const double x = align_ == Align::Left ? bounds_.x
                       : align_ == Align::Center ? bounds_.x + bounds_.w / 2 : bounds_.x + bounds_.w;
      p.label(x, y, cut(p, text_, bounds_.w, size_, bold_), size_, c, bold_, align_);
      return;
    }
    // The text before the address, then the address itself as a link: underlined, in the accent colour.
    const TextStyle style{size_, c, bold_, Align::Left};
    const std::string head = text_.substr(0, at), address = text_.substr(at);
    const double hw = p.r.text_width(head.c_str(), style), aw = p.r.text_width(address.c_str(), style);
    const double total = hw + aw;
    const double x = align_ == Align::Left ? bounds_.x
                     : align_ == Align::Center ? bounds_.x + (bounds_.w - total) / 2 : bounds_.x + bounds_.w - total;
    p.label(x, y, head, size_, c, bold_, Align::Left);
    p.label(x + hw, y, address, size_, p.t.primary, bold_, Align::Left);
    p.r.fill({x + hw, y + 3, aw, 1}, 0, p.t.primary);
    link_box_ = {x + hw, bounds_.y, aw, bounds_.h};
  }
  void hash(Hash& h) const override { h.add(text_); }

 private:
  static constexpr const char* kLinkStart = "https://";
  std::string text_;
  double size_;
  bool bold_;
  int tone_;
  Align align_;
  Rect link_box_{};  // where the address was last painted
};

class Paragraph : public Component {
 public:
  static constexpr double kLine = 17;
  Paragraph(std::vector<std::string> lines, int tone = 0) : lines_(std::move(lines)), tone_(tone) {}
  void paint(const Painter& p) override {
    const Color c = tone_ == 0 ? p.t.text : tone_ == 1 ? p.t.text_dim : p.t.primary;
    for (std::size_t i = 0; i < lines_.size(); ++i) p.label(bounds_.x, bounds_.y + 12 + i * kLine, lines_[i], 11, c);
  }
  void hash(Hash& h) const override {
    for (const auto& l : lines_) h.add(l);
  }

 private:
  std::vector<std::string> lines_;
  int tone_;
};

enum class Look : uint8_t { Primary, Soft, Quiet, Danger };

// A rounded button of the browser.
class Chip : public Component {
 public:
  Chip(std::string text, std::function<void()> action, Look look = Look::Soft, std::string glyph = {}, bool on = false)
      : text_(std::move(text)), action_(std::move(action)), look_(look), glyph_(std::move(glyph)), on_(on) {}
  bool interactive() const override { return static_cast<bool>(action_); }
  // Set for a button that is held: called when it is let go, or Esc cancels it.
  std::function<void()> let_go;
  bool dragging() const override { return held_; }
  void release(const MouseEvent&) override { finish(); }
  void cancel() override {
    finish();
    Component::cancel();
  }
  bool press(const MouseEvent& e) override {
    if (e.button != MouseButton::Left || !action_) return false;
    held_ = static_cast<bool>(let_go);
    action_();
    return true;
  }
  void tick(double now) override {
    const double dt = last_ < 0 ? 0.0 : std::min(now - last_, 0.1);
    last_ = now;
    const double target = hovered_ ? 1.0 : 0.0;
    glow_ = std::abs(target - glow_) < 0.01 ? target : approach(glow_, target, dt, kHoverRate);
  }
  void paint(const Painter& p) override {
    const Rect& q = bounds_;
    const double corner = std::min(10.0, q.h / 2);
    Color ink = p.t.text;
    if (!action_) {
      p.r.fill(q, corner, p.t.text.with(0.04));
      ink = p.t.text_faint;
    } else if (look_ == Look::Primary) {
      p.r.gradient(q, corner, lighten(p.t.primary, 0.06 * glow_), mix(p.t.primary, p.t.tertiary, 0.45 - 0.2 * glow_));
      ink = p.t.on_primary;
    } else if (look_ == Look::Danger) {
      p.r.fill(q, corner, p.t.primary.with(0.10 + 0.14 * glow_));
      p.r.stroke(q, corner, p.t.primary.with(0.75), 1);
    } else {
      const double base = look_ == Look::Quiet ? 0.0 : 0.075;
      p.r.fill(q, corner, on_ ? p.t.primary.with(0.24 + 0.08 * glow_) : p.t.text.with(base + 0.09 * glow_));
      if (on_) p.r.stroke(q, corner, p.t.primary.with(0.9), 1);
      else if (look_ == Look::Soft) p.r.stroke(q, corner, p.t.text.with(0.10 + 0.20 * glow_), 1);
    }
    const double size = q.h < 28 ? 9.5 : 10.5;
    const TextStyle style{size, ink, true, Align::Left};
    const std::string shown = text_.empty() ? text_ : cut(p, text_, q.w - (glyph_.empty() ? 10 : 28), size, true);
    const double tw = shown.empty() ? 0 : p.r.text_width(shown.c_str(), style);
    const double gw = glyph_.empty() ? 0 : (shown.empty() ? 12 : 18);
    const double x = q.x + (q.w - tw - gw) / 2;
    if (!glyph_.empty()) icon(p, glyph_, x + 6, q.y + q.h / 2, 11, ink, on_);
    if (!shown.empty()) p.label(x + gw, q.y + q.h / 2 + size * 0.36, shown, size, ink, true);
  }
  void hash(Hash& h) const override {
    h.add(text_).add(on_).add(static_cast<bool>(action_)).add(static_cast<int>(glow_ * 100));
  }

 private:
  std::string text_;
  std::function<void()> action_;
  Look look_;
  std::string glyph_;
  void finish() {
    if (!held_) return;
    held_ = false;
    if (let_go) let_go();
  }
  bool on_;
  bool held_ = false;
  double glow_ = 0.0, last_ = -1.0;
};

// The words of a tags box. A word is finished once a separator follows it; the last word is still
// being typed. The text stays what the form submits, so this only splits it for display.
struct TagWords {
  std::vector<std::string> done;
  std::string typing;
};

TagWords tag_words(const std::string& text) {
  TagWords out;
  std::string word;
  for (const char c : text) {
    if (c == ' ' || c == ',' || c == '#') {
      if (!word.empty()) out.done.push_back(word);
      word.clear();
    } else {
      word += c;
    }
  }
  out.typing = word;
  return out;
}

constexpr double kTagRow = 28, kTagChip = 22, kTagGap = 6;

// Where a tag, or the word being typed (chip -1), falls in a box. Tags wrap onto rows.
struct TagSpot {
  Rect r;
  int chip;
};

std::vector<TagSpot> tag_layout(const TagWords& words, const Rect& box, int& rows) {
  std::vector<TagSpot> out;
  const double left = box.x + 10, right = box.x + box.w - 10;
  double x = left, y = box.y + 3;
  rows = 1;
  auto place = [&](double w, int chip) {
    if (x > left && x + w > right) {
      x = left;
      y += kTagRow;
      ++rows;
    }
    out.push_back({{x, y, w, kTagChip}, chip});
    x += w + kTagGap;
  };
  // Widths are estimates, so the box can be sized before it is painted.
  for (std::size_t i = 0; i < words.done.size(); ++i)
    place(36 + 6.4 * static_cast<double>(words.done[i].size()), static_cast<int>(i));
  place(std::max(12.0, 8 + 6.4 * static_cast<double>(words.typing.size())), -1);
  return out;
}

int tag_rows(const std::string& text, double width) {
  int rows = 1;
  tag_layout(tag_words(text), Rect{0, 0, width, 0}, rows);
  return rows;
}

// The tags box of a share or edit form: each finished tag is a chip with a close button, and the
// word being typed follows them.
class TagField : public Component {
 public:
  static constexpr const char* kKey = "field.2";
  static constexpr const char* kPlaceholder = "Up to 5, e.g. kick, zaag, hard";
  TagField(BrowserModel& model, TextInput& in) : model_(model), in_(in) {}
  bool interactive() const override { return true; }
  bool press(const MouseEvent& e) override {
    if (e.button != MouseButton::Left) return false;
    model_.focus_on(kKey);
    int rows = 1;
    for (const TagSpot& s : tag_layout(tag_words(in_.text), bounds_, rows)) {
      if (s.chip >= 0 && e.x >= s.r.x + s.r.w - 18 && e.x <= s.r.x + s.r.w && e.y >= s.r.y &&
          e.y <= s.r.y + s.r.h) {
        remove(s.chip);
        return true;
      }
    }
    in_.all = false;
    in_.caret = in_.anchor = in_.text.size();
    return true;
  }
  void paint(const Painter& p) override {
    const Rect& q = bounds_;
    const bool focus = model_.focus() == kKey;
    p.r.fill(q, 10, mix(p.t.bg, rgb(0x000000), p.t.light ? 0.0 : 0.30));
    p.r.stroke(q, 10, focus ? p.t.primary : p.t.text.with(hovered_ ? 0.32 : 0.16), focus ? 1.5 : 1);
    const TagWords words = tag_words(in_.text);
    int rows = 1;
    const std::vector<TagSpot> spots = tag_layout(words, q, rows);
    const Rect clip{q.x + 2, q.y + 2, q.w - 4, q.h - 4};
    p.r.push_clip(&clip, 1);
    const TextStyle style{12, p.t.text, false, Align::Left};
    const bool blink = !model_.motion() || static_cast<long long>(model_.now() * 2.0) % 2 == 0;
    for (const TagSpot& s : spots) {
      const double mid = s.r.y + kTagChip / 2;
      if (s.chip >= 0) {
        p.r.fill(s.r, 11, p.t.primary.with(0.18));
        p.r.stroke(s.r, 11, p.t.primary.with(0.7), 1);
        p.label(s.r.x + 9, mid + 3.8, "#" + words.done[s.chip], 10.5, p.t.text, true);
        icon(p, "close", s.r.x + s.r.w - 11, mid, 8, p.t.text_dim);
        continue;
      }
      if (!words.typing.empty()) p.label(s.r.x, mid + 4.3, words.typing, 12, p.t.text);
      if (focus && blink && in_.caret >= in_.text.size()) {
        const double cx = s.r.x + (words.typing.empty() ? 0 : p.r.text_width(words.typing.c_str(), style));
        p.r.fill({cx, mid - 7.5, 1.5, 15}, 0, p.t.primary);
      }
    }
    if (in_.text.empty() && !focus) p.label(q.x + 12, q.y + q.h / 2 + 4.3, kPlaceholder, 12, p.t.text_dim);
    p.r.pop_clip();
  }
  void hash(Hash& h) const override {
    const bool focus = model_.focus() == kKey;
    h.add(in_.text).add(in_.caret).add(in_.anchor).add(in_.all).add(focus).add(hovered_);
    if (focus && model_.motion()) h.add(static_cast<long long>(model_.now() * 2.0));
  }

 private:
  // Removes one tag; the text is rebuilt from the rest, and the word being typed is kept.
  void remove(int chip) {
    TagWords words = tag_words(in_.text);
    words.done.erase(words.done.begin() + chip);
    std::string text;
    for (const std::string& t : words.done) text += t + " ";
    model_.focus_on(kKey);
    in_.set(text + words.typing);
  }
  BrowserModel& model_;
  TextInput& in_;
};

class TextField : public Component {
 public:
  TextField(BrowserModel& model, TextInput& in, std::string field, std::string placeholder, bool secret = false,
            bool multiline = false)
      : model_(model), in_(in), field_(std::move(field)), placeholder_(std::move(placeholder)), secret_(secret),
        multiline_(multiline) {
    in.secret = secret;  // a password's text is never copied
  }
  bool interactive() const override { return true; }
  // Press places the caret (a double click selects all); dragging extends the selection from there.
  bool press(const MouseEvent& e) override {
    if (e.button != MouseButton::Left) return false;
    model_.focus_on(field_);
    in_.caret = position_at(e);
    if (e.clicks >= 2) {
      in_.select_all();
    } else {
      in_.all = false;
      in_.anchor = in_.caret;
    }
    pressed_ = true;
    return true;
  }
  void drag(const MouseEvent& e) override {
    if (!pressed_) return;
    in_.all = false;
    in_.caret = position_at(e);
  }
  void release(const MouseEvent&) override { pressed_ = false; }
  void cancel() override {
    pressed_ = false;
    Component::cancel();
  }
  void paint(const Painter& p) override {
    const Rect& q = bounds_;
    const bool focus = model_.focus() == field_;
    p.r.fill(q, 10, mix(p.t.bg, rgb(0x000000), p.t.light ? 0.0 : 0.30));
    p.r.stroke(q, 10, focus ? p.t.primary : p.t.text.with(hovered_ ? 0.32 : 0.16), focus ? 1.5 : 1);
    const double left = q.x + (field_ == "search" ? 34 : 12), room = q.x + q.w - 12 - left;
    if (field_ == "search") icon(p, "search", q.x + 19, q.y + q.h / 2, 12, p.t.text_dim);
    const TextStyle style{12, p.t.text, false, Align::Left};
    stops_.clear();
    // The characters shown, each with the byte it starts at, in lines.
    struct Glyph {
      std::string s;
      std::size_t at;
    };
    std::vector<std::vector<Glyph>> lines(1);
    double width = 0;
    for (std::size_t i = 0; i < in_.text.size(); i = in_.after(i)) {
      const Glyph g{secret_ ? std::string("\xE2\x80\xA2") : in_.text.substr(i, in_.after(i) - i), i};
      const double w = p.r.text_width(g.s.c_str(), style);
      if (multiline_ && width + w > room && !lines.back().empty()) {
        // The word that did not fit moves down whole, if the line has a space to break at.
        std::vector<Glyph>& full = lines.back();
        std::size_t from = full.size();
        while (from > 0 && full[from - 1].s != " ") --from;
        std::vector<Glyph> word;
        if (from > 0 && g.s != " ") word.assign(full.begin() + static_cast<std::ptrdiff_t>(from), full.end());
        full.resize(full.size() - word.size());
        width = 0;
        for (const Glyph& moved : word) width += p.r.text_width(moved.s.c_str(), style);
        lines.push_back(std::move(word));
      }
      lines.back().push_back(g);
      width += w;
    }
    // The line with the cursor stays in sight.
    std::size_t caret_line = lines.size() - 1;
    for (std::size_t i = 0; i < lines.size(); ++i)
      if (!lines[i].empty() && in_.caret >= lines[i].front().at && in_.caret <= lines[i].back().at) caret_line = i;
    const std::size_t visible = multiline_ ? std::max<std::size_t>(1, static_cast<std::size_t>((q.h - 12) / 17)) : 1;
    const std::size_t first = caret_line >= visible ? caret_line - visible + 1 : 0;
    const Rect clip{left - 2, q.y + 2, room + 4, q.h - 4};
    p.r.push_clip(&clip, 1);
    for (std::size_t i = first; i < lines.size() && i < first + visible; ++i) {
      std::string s;
      std::vector<double> at;  // where each character starts
      double caret_x = -1;
      for (const Glyph& g : lines[i]) {
        at.push_back(p.r.text_width(s.c_str(), style));
        if (g.at == in_.caret) caret_x = at.back();
        s += g.s;
      }
      const double full = p.r.text_width(s.c_str(), style);
      if (i + 1 == lines.size() && in_.caret >= in_.text.size()) caret_x = full;
      const double shift = !multiline_ && focus && caret_x > room - 2 ? caret_x - (room - 2) : 0;
      const double y = multiline_ ? q.y + 20 + (i - first) * 17.0 : q.y + q.h / 2 + 4.3;
      const double mid = multiline_ ? y - 4 : q.y + q.h / 2;
      if (focus && in_.selected()) {
        // The selected part of this line: from its first selected character to its last, or the line's end.
        double x0 = -1, x1 = -1;
        for (std::size_t k = 0; k < lines[i].size(); ++k) {
          const std::size_t byte = lines[i][k].at;
          if (byte < in_.lo() || byte >= in_.hi()) continue;
          if (x0 < 0) x0 = at[k];
          x1 = k + 1 < lines[i].size() ? at[k + 1] : full;
        }
        if (x0 >= 0) p.r.fill({left - shift + x0, y - 12, x1 - x0, 16}, 2, p.t.primary.with(0.35));
      }
      p.label(left - shift, y, s, 12, p.t.text);
      for (std::size_t k = 0; k < lines[i].size(); ++k) stops_.push_back({left - shift + at[k], mid, lines[i][k].at});
      stops_.push_back({left - shift + full, mid, lines[i].empty() ? in_.text.size() : in_.after(lines[i].back().at)});
      const bool blink = !model_.motion() || static_cast<long long>(model_.now() * 2.0) % 2 == 0;
      if (focus && caret_x >= 0 && blink) p.r.fill({left - shift + caret_x, y - 11, 1.5, 15}, 0, p.t.primary);
    }
    if (in_.text.empty() && !focus)
      p.label(left, multiline_ ? q.y + 20 : q.y + q.h / 2 + 4.3, cut(p, placeholder_, room, 12, false), 12, p.t.text_dim);
    p.r.pop_clip();
  }
  void hash(Hash& h) const override {
    const bool focus = model_.focus() == field_;
    h.add(in_.text).add(in_.caret).add(in_.anchor).add(in_.all).add(focus).add(hovered_);
    if (focus && model_.motion()) h.add(static_cast<long long>(model_.now() * 2.0));
  }

 private:
  struct Stop {
    double x, y;
    std::size_t at;
  };
  BrowserModel& model_;
  TextInput& in_;
  std::string field_, placeholder_;
  bool secret_, multiline_;
  std::vector<Stop> stops_;
  // The character boundary nearest to the pointer, as painted.
  std::size_t position_at(const MouseEvent& e) const {
    std::size_t at = in_.caret;
    double best = 1e18;
    for (const Stop& s : stops_) {
      const double d = std::abs(s.y - e.y) * 1000 + std::abs(s.x - e.x);
      if (d < best) {
        best = d;
        at = std::min(s.at, in_.text.size());
      }
    }
    return at;
  }
  bool pressed_ = false;  // the pointer holds the field: a drag extends the selection
};

// A row of the sidebar: a community list or a folder.
class SideRow : public Component {
 public:
  SideRow(std::string name, std::string glyph, int depth, int count, bool selected, bool focus,
          std::function<void()> choose, std::function<void()> toggle = {}, bool open = false)
      : name_(std::move(name)), glyph_(std::move(glyph)), depth_(depth), count_(count), selected_(selected), focus_(focus),
        choose_(std::move(choose)), toggle_(std::move(toggle)), open_(open) {}
  bool interactive() const override { return true; }
  bool press(const MouseEvent& e) override {
    if (e.button != MouseButton::Left) return false;
    // The arrow, or a second click on the folder shown, opens and closes it.
    if (toggle_ && (e.x < indent() + 16 || selected_)) {
      toggle_();
      return true;
    }
    choose_();
    return true;
  }
  void paint(const Painter& p) override {
    const Rect& q = bounds_;
    if (selected_) {
      p.r.gradient({q.x, q.y + 1, q.w, q.h - 2}, 8, p.t.primary.with(0.34), p.t.primary.with(0.08));
      p.r.fill({q.x, q.y + 7, 3, q.h - 14}, 1.5, p.t.primary);
      if (focus_) p.r.stroke({q.x, q.y + 1, q.w, q.h - 2}, 8, p.t.text.with(0.6), 1);
    } else if (hovered_) {
      p.r.fill({q.x, q.y + 1, q.w, q.h - 2}, 8, p.t.text.with(0.07));
    }
    const double y = q.y + q.h / 2;
    double x = indent();
    if (toggle_) icon(p, open_ ? "down" : "right", x + 5, y, 10, p.t.text_dim);
    x += 14;
    icon(p, glyph_, x + 7, y, 12, selected_ ? p.t.primary : p.t.text_dim);
    x += 22;
    const std::string count = count_ >= 0 ? std::to_string(count_) : std::string();
    p.label(x, y + 4, cut(p, name_, q.x + q.w - x - (count.empty() ? 6 : 36), 11.5, selected_), 11.5, p.t.text, selected_);
    if (!count.empty()) p.label(q.x + q.w - 10, y + 4, count, 9.5, p.t.text_dim, false, Align::Right);
  }
  void hash(Hash& h) const override { h.add(name_).add(selected_).add(focus_).add(open_).add(count_).add(hovered_); }

 private:
  double indent() const { return bounds_.x + 4 + depth_ * 13.0; }
  std::string name_, glyph_;
  int depth_, count_;
  bool selected_, focus_;
  std::function<void()> choose_, toggle_;
  bool open_;
};

// A scrolling stack of rows; a row's components share its width by their weights.
class Stack : public ScrollView {
 public:
  Stack(EditorModel& editor, const std::string& key) : ScrollView(editor, key) {}
  void row(double height, std::vector<std::pair<Component*, double>> parts, double gap = 8) {
    rows_.push_back({height, gap, std::move(parts)});
  }

 protected:
  double content_length() const override {
    double h = 0;
    for (const Row& r : rows_) h += r.height + r.gap;
    return h;
  }
  void place_content(const Rect& area) override {
    double y = area.y;
    for (const Row& r : rows_) {
      double weights = 0;
      for (const auto& part : r.parts) weights += part.second;
      double x = area.x;
      const double free = area.w - 2 - 8.0 * (r.parts.empty() ? 0 : r.parts.size() - 1);
      for (const auto& [component, weight] : r.parts) {
        const double w = std::floor(free * weight / weights);
        component->set_bounds({x + 1, y, w, r.height});
        x += w + 8;
      }
      y += r.height + r.gap;
    }
  }

 private:
  struct Row {
    double height, gap;
    std::vector<std::pair<Component*, double>> parts;
  };
  std::vector<Row> rows_;
};

// ---- Preset cards ----

struct CardFace {
  std::string title, subtitle, seed, badge;
  int ideal_note = -1, likes = -1, downloads = -1;
  bool liked = false, selected = false, loaded = false;
  std::vector<uint8_t> shape;
  long long id = 0;                // a community preset with a preview
  std::filesystem::path preview;   // an installed preset with a preview file: its preset file
};

class PresetCard : public Component {
 public:
  enum class Style : uint8_t { Tile, Row, Hero };
  static constexpr double kTile = 164, kRowHeight = 54, kHero = 190;

  PresetCard(BrowserModel& model, BrowserEntry entry, CardFace face, Style style)
      : model_(model), entry_(std::move(entry)), face_(std::move(face)), style_(style) {}

  bool interactive() const override { return true; }
  // The round play button of a preset with a preview: at the bottom right of the picture, below
  // the ideal note. Held, it plays the preview; let go, it stops.
  Rect play_button() const {
    const Rect& q = bounds_;
    if (style_ == Style::Row) return {q.x + q.w - 44, q.y + q.h / 2 - 16, 32, 32};
    if (style_ == Style::Hero) return {q.x + q.w - 60, q.y + q.h - 60, 44, 44};
    return {q.x + q.w - 52, q.y + 60, 38, 38};
  }
  bool playable() const { return face_.id || !face_.preview.empty(); }
  bool previewing() const {
    return (face_.id && model_.playing() == face_.id) || (!face_.preview.empty() && model_.playing_file() == face_.preview);
  }
  bool dragging() const override { return held_; }  // Esc cancels the held preview.
  void release(const MouseEvent&) override { let_go(); }
  void cancel() override {
    let_go();
    Component::cancel();
  }
  bool press(const MouseEvent& e) override {
    if (e.button != MouseButton::Left) return false;
    const BrowserEntry entry = entry_;
    if (playable() && play_button().contains(e.x, e.y)) {
      model_.select(entry);
      held_ = true;
      if (face_.id) model_.hold_preview(face_.id);
      else model_.hold_preview_file(face_.preview);
    } else if (e.clicks >= 2) {
      model_.activate(entry);
      if (entry.kind == BrowserEntry::Kind::File) model_.host().browser_close();
    } else if (entry.kind == BrowserEntry::Kind::File) {
      model_.activate(entry);  // an installed preset loads at once
    } else {
      model_.select(entry);
    }
    return true;
  }
  void tick(double now) override {
    const double dt = last_ < 0 ? 0.0 : std::min(now - last_, 0.1);
    last_ = now;
    const double target = hovered_ ? 1.0 : 0.0;
    if (!model_.motion()) glow_ = target;
    else glow_ = std::abs(target - glow_) < 0.01 ? target : approach(glow_, target, dt, kHoverRate);
  }

  void paint(const Painter& p) override {
    const Rect& q = bounds_;
    const bool playing = previewing();
    const bool fetching = face_.id && model_.fetching() == face_.id;
    const double played = playing ? model_.progress() : -1;
    if (face_.selected) p.r.fill(q.grown(3), 17, p.t.primary.with(0.22));
    p.r.fill(q, 14, mix(p.t.panel, p.t.text, 0.045 + 0.05 * glow_));
    if (style_ == Style::Hero) paint_hero(p, played);
    else if (style_ == Style::Row) paint_row(p, played);
    else paint_tile(p, played);
    p.r.stroke(q, 14, face_.selected ? p.t.primary : p.t.text.with(0.09 + 0.22 * glow_), face_.selected ? 2 : 1);
    if (playable() && (hovered_ || playing || fetching || face_.selected || style_ == Style::Hero)) {
      const Rect b = play_button();
      const double cx = b.x + b.w / 2, cy = b.y + b.h / 2;
      p.r.circle(cx, cy, b.w / 2 + 3, rgb(0x000000).with(0.40));
      p.r.circle(cx, cy, b.w / 2, playing ? p.t.text : p.t.primary);
      const Color ink = playing ? p.t.bg : p.t.on_primary;
      if (fetching) {
        const double a = model_.motion() ? std::fmod(model_.now() * 5.0, kTau) : 0.0;
        p.r.arc(cx, cy, b.w / 4, a, a + 4.2, ink, 2.2);
      } else {
        icon(p, playing ? "stop" : "play", cx + (playing ? 0 : 1.5), cy, b.w * 0.36, ink);
      }
    }
  }
  void hash(Hash& h) const override {
    h.add(face_.title).add(face_.likes).add(face_.liked).add(face_.selected).add(face_.loaded).add(face_.badge)
        .add(face_.shape.size())
        .add(hovered_).add(static_cast<int>(glow_ * 100));
    if (previewing()) h.add(static_cast<int>(model_.progress() * 500));
    if (face_.id && model_.fetching() == face_.id) h.add(static_cast<long long>(model_.now() * 20.0));
  }

 private:
  void let_go() {
    if (!held_) return;
    held_ = false;
    model_.stop_preview();
  }
  // A small tag ending at x.
  double pill(const Painter& p, double x, double y, const std::string& text, const Color& c, bool note) const {
    const TextStyle style{9.5, p.t.text, true, Align::Left};
    const double w = p.r.text_width(text.c_str(), style) + (note ? 26 : 14);
    const Rect r{x - w, y, w, 18};
    p.r.fill(r, 9, rgb(0x000000).with(0.55));
    p.r.stroke(r, 9, c.with(0.9), 1);
    if (note) icon(p, "note", r.x + 11, r.y + 9, 9, c);
    p.label(r.x + (note ? 19 : 7), r.y + 12.5, text, 9.5, rgb(0xFFFFFF), true);
    return w;
  }
  // Downloads and likes, ending at `right`. Returns where they start.
  double stats(const Painter& p, double right, double y) const {
    double x = right;
    auto count = [&](int value, const char* glyph, const Color& c, bool filled) {
      if (value < 0) return;
      const std::string n = compact(value);
      x -= p.r.text_width(n.c_str(), {10, p.t.text, false, Align::Left});
      p.label(x, y, n, 10, p.t.text_dim);
      icon(p, glyph, x - 9, y - 3.5, 10, c, filled);
      x -= 24;
    };
    count(face_.downloads, "download", p.t.text_dim, false);
    count(face_.likes, "heart", face_.liked ? p.t.primary : p.t.text_dim, face_.liked);
    return x;
  }
  void paint_tile(const Painter& p, double played) {
    const Rect& q = bounds_;
    const Rect art{q.x + 6, q.y + 6, q.w - 12, 100};
    artwork(p, art, face_.seed, face_.shape, 10, played, glow_);
    if (face_.ideal_note >= 0) pill(p, art.x + art.w - 6, art.y + 6, note_name(face_.ideal_note), p.t.primary, true);
    if (!face_.badge.empty()) {
      const double w = p.r.text_width(face_.badge.c_str(), {9.5, p.t.text, true, Align::Left}) + 14;
      pill(p, art.x + 6 + w, art.y + art.h - 24, face_.badge, p.t.secondary, false);
    }
    p.label(q.x + 12, q.y + 128, cut(p, face_.title, q.w - 24, 13, true), 13, p.t.text, true);
    const double right = stats(p, q.x + q.w - 12, q.y + 148);
    const std::string sub = face_.loaded ? (face_.subtitle.rfind("by ", 0) == 0 ? face_.subtitle + " · LOADED" : "LOADED")
                                         : face_.subtitle;
    p.label(q.x + 12, q.y + 148, cut(p, sub, right - q.x - 18, 10, face_.loaded), 10,
            face_.loaded ? p.t.primary : p.t.text_dim, face_.loaded);
  }
  void paint_row(const Painter& p, double played) {
    const Rect& q = bounds_;
    artwork(p, {q.x + 5, q.y + 5, 112, q.h - 10}, face_.seed, face_.shape, 9, played, glow_);
    double right = q.x + q.w - (face_.id ? 56 : 12);
    if (face_.ideal_note >= 0) pill(p, right, q.y + q.h / 2 - 9, note_name(face_.ideal_note), p.t.primary, true);
    right -= 62;  // the columns line up whether or not there is a note
    right = stats(p, right, q.y + q.h / 2 + 4);
    if (!face_.badge.empty()) right -= pill(p, right, q.y + q.h / 2 - 9, face_.badge, p.t.secondary, false) + 12;
    const double room = std::max(40.0, right - q.x - 136);
    p.label(q.x + 130, q.y + 23, cut(p, face_.title, room, 13, true), 13, p.t.text, true);
    const std::string sub = face_.loaded ? (face_.subtitle.rfind("by ", 0) == 0 ? face_.subtitle + " · LOADED" : "LOADED")
                                         : face_.subtitle;
    p.label(q.x + 130, q.y + 41, cut(p, sub, room, 10, face_.loaded), 10, face_.loaded ? p.t.primary : p.t.text_dim,
            face_.loaded);
  }
  void paint_hero(const Painter& p, double played) {
    const Rect& q = bounds_;
    const Rect art{q.x + 6, q.y + 6, q.w - 12, q.h - 12};
    const auto [a, b] = art_colors(p, face_.seed);
    p.r.gradient(art, 11, mix(p.t.bg, a, 0.36), mix(p.t.bg, b, 0.14));
    const double split = art.x + art.w * 0.42;
    artwork(p, {split, art.y + 10, art.x + art.w - split - 10, art.h - 20}, face_.seed, face_.shape, 9, played, glow_);
    const double room = split - q.x - 40;
    p.label(q.x + 22, q.y + 32, "#1 TRENDING", 10, a, true);
    p.label(q.x + 22, q.y + 66, cut(p, face_.title, room, 24, true), 24, p.t.text, true);
    p.label(q.x + 22, q.y + 88, cut(p, face_.subtitle, room, 11, false), 11, p.t.text_dim);
    stats(p, split - 14, q.y + q.h - 37);
    if (face_.ideal_note >= 0) pill(p, q.x + q.w - 22, q.y + 22, note_name(face_.ideal_note), p.t.primary, true);
  }

  BrowserModel& model_;
  BrowserEntry entry_;
  CardFace face_;
  Style style_;
  double glow_ = 0.0, last_ = -1.0;
  bool held_ = false;
};

class FolderCard : public Component {
 public:
  FolderCard(BrowserModel& model, BrowserEntry entry, int presets, bool selected)
      : model_(model), entry_(std::move(entry)), presets_(presets), selected_(selected) {}
  bool interactive() const override { return true; }
  bool press(const MouseEvent& e) override {
    if (e.button != MouseButton::Left) return false;
    const BrowserEntry entry = entry_;
    model_.activate(entry);
    return true;
  }
  void paint(const Painter& p) override {
    const Rect& q = bounds_;
    p.r.fill(q, 14, mix(p.t.panel, p.t.text, hovered_ ? 0.11 : 0.055));
    p.r.stroke(q, 14, selected_ ? p.t.primary : p.t.text.with(hovered_ ? 0.30 : 0.10), selected_ ? 2 : 1);
    icon(p, "folder", q.x + 26, q.y + q.h / 2, 20, p.t.secondary);
    p.label(q.x + 48, q.y + q.h / 2 - 2, cut(p, entry_.name, q.w - 60, 12.5, true), 12.5, p.t.text, true);
    p.label(q.x + 48, q.y + q.h / 2 + 14, std::to_string(presets_) + (presets_ == 1 ? " preset" : " presets"), 9.5,
            p.t.text_dim);
  }
  void hash(Hash& h) const override { h.add(entry_.name).add(selected_).add(hovered_); }

 private:
  BrowserModel& model_;
  BrowserEntry entry_;
  int presets_;
  bool selected_;
};

// A stand-in for a card that has not arrived.
class Skeleton : public Component {
 public:
  explicit Skeleton(BrowserModel& model) : model_(model) {}
  void paint(const Painter& p) override {
    const Rect& q = bounds_;
    const double wave = model_.motion() ? 0.5 + 0.5 * std::sin(model_.now() * 4.0 - q.x / 140.0) : 0.4;
    p.r.fill(q, 14, p.t.text.with(0.035));
    p.r.fill({q.x + 6, q.y + 6, q.w - 12, std::max(8.0, q.h - 64)}, 10, p.t.text.with(0.035 + 0.055 * wave));
    p.r.fill({q.x + 12, q.y + q.h - 40, q.w * 0.55, 12}, 6, p.t.text.with(0.05 + 0.05 * wave));
    p.r.fill({q.x + 12, q.y + q.h - 19, q.w * 0.35, 9}, 4, p.t.text.with(0.04 + 0.04 * wave));
  }
  void hash(Hash& h) const override {
    if (model_.motion()) h.add(static_cast<long long>(model_.now() * 20.0));
  }

 private:
  BrowserModel& model_;
};

// The main area: wide items fill a line, cards flow in columns.
class Grid : public ScrollView {
 public:
  static constexpr double kGap = 12;
  Grid(EditorModel& editor, const std::string& key) : ScrollView(editor, key) {}
  // `cell`: shares its line with other cells of the same height.
  void put(Component* c, double height, bool cell) { items_.push_back({c, height, cell}); }
  int columns() const { return std::max(2, static_cast<int>((bounds_.w - kBarSpace - 4 + kGap) / (206 + kGap))); }
  // Scrolls so that this component is in sight.
  void reveal(const Component* wanted) {
    const Rect r = wanted->bounds();
    if (r.y < bounds_.y + kMargin) scroll_to(offset() - (bounds_.y + kMargin - r.y));
    else if (r.y + r.h > bounds_.y + bounds_.h - kMargin) scroll_to(offset() + (r.y + r.h - bounds_.y - bounds_.h + kMargin));
  }

 protected:
  double content_length() const override { return layout({0, 0, bounds_.w - kBarSpace, 0}, false); }
  void place_content(const Rect& area) override { layout(area, true); }

 private:
  struct Item {
    Component* component;
    double height;
    bool cell;
  };
  double layout(const Rect& area, bool place) const {
    const int n = columns();
    const double w = std::floor((area.w - 4 - kGap * (n - 1)) / n);
    double y = 0, line = 0;
    int column = 0;
    for (const Item& item : items_) {
      if (column && (!item.cell || std::abs(line - item.height) > 1)) {  // folders and presets keep their lines
        y += line + kGap;
        column = 0;
      }
      if (item.cell) {
        if (place) item.component->set_bounds({area.x + 2 + column * (w + kGap), area.y + y, w, item.height});
        line = item.height;
        if (++column == n) {
          y += line + kGap;
          column = 0;
        }
      } else {
        if (place) item.component->set_bounds({area.x + 2, area.y + y, area.w - 4, item.height});
        y += item.height + kGap;
      }
    }
    if (column) y += line + kGap;
    return y;
  }
  std::vector<Item> items_;
};

// The large picture of the chosen preset, with its play button.
class DetailArt : public Component {
 public:
  DetailArt(BrowserModel& model, Card card) : model_(model), card_(std::move(card)) {}
  bool interactive() const override { return !card_.shape.empty(); }
  // Held, it plays the preview; let go, it stops.
  bool dragging() const override { return held_; }
  void release(const MouseEvent&) override { let_go(); }
  void cancel() override {
    let_go();
    Component::cancel();
  }
  bool press(const MouseEvent& e) override {
    if (e.button != MouseButton::Left) return false;
    held_ = true;
    model_.hold_preview(card_.id);
    return true;
  }
  void paint(const Painter& p) override {
    const bool playing = model_.playing() == card_.id;
    const bool fetching = model_.fetching() == card_.id;
    artwork(p, bounds_, card_.title + card_.creator, card_.shape, 14, playing ? model_.progress() : -1, hovered_ ? 1 : 0);
    // At the bottom right, clear of the waveform's middle and of the ideal note above.
    const double cx = bounds_.x + bounds_.w - 40, cy = bounds_.y + bounds_.h - 34;
    if (!card_.shape.empty()) {
      p.r.circle(cx, cy, 25, rgb(0x000000).with(0.45));
      p.r.circle(cx, cy, 22, playing ? p.t.text : p.t.primary);
      const Color ink = playing ? p.t.bg : p.t.on_primary;
      if (fetching) {
        const double a = model_.motion() ? std::fmod(model_.now() * 5.0, kTau) : 0.0;
        p.r.arc(cx, cy, 7, a, a + 4.2, ink, 2.2);
      } else {
        icon(p, playing ? "stop" : "play", cx + (playing ? 0 : 2), cy, 16, ink);
      }
    }
    p.r.stroke(bounds_, 14, p.t.text.with(0.14), 1);
  }
  void hash(Hash& h) const override {
    h.add(hovered_);
    if (model_.playing() == card_.id) h.add(static_cast<int>(model_.progress() * 500));
    if (model_.fetching() == card_.id) h.add(static_cast<long long>(model_.now() * 20.0));
  }

 private:
  void let_go() {
    if (!held_) return;
    held_ = false;
    model_.stop_preview();
  }
  BrowserModel& model_;
  Card card_;
  bool held_ = false;
};

// Two octaves around the ideal note, which is lit.
class NoteKeys : public Component {
 public:
  explicit NoteKeys(int note) : note_(note) {}
  void paint(const Painter& p) override {
    const int low = std::clamp(note_ / 12 * 12 - (note_ % 12 < 6 ? 12 : 0), 0, 96);
    constexpr int kWhites = 14;
    const double w = bounds_.w / kWhites;
    static constexpr int white[] = {0, 2, 4, 5, 7, 9, 11};
    for (int i = 0; i < kWhites; ++i) {
      const int pitch = low + i / 7 * 12 + white[i % 7];
      p.r.fill({bounds_.x + i * w, bounds_.y, w - 1.5, bounds_.h}, 3,
               pitch == note_ ? p.t.primary : mix(p.t.panel, p.t.text, 0.82));
    }
    for (int i = 0; i < kWhites; ++i) {
      const int step = i % 7;
      if (step == 2 || step == 6) continue;
      const int pitch = low + i / 7 * 12 + white[step] + 1;
      const Rect k{bounds_.x + (i + 1) * w - w * 0.32, bounds_.y, w * 0.62, bounds_.h * 0.60};
      p.r.fill(k.grown(1), 3, p.t.panel);
      p.r.fill(k, 2, pitch == note_ ? p.t.primary : mix(p.t.bg, p.t.text, 0.12));
    }
  }
  void hash(Hash& h) const override { h.add(note_); }

 private:
  int note_;
};

// The dimmed sheet and card of a form. It is a modal: it fades in and out, with what is in it, and
// takes every click beneath it while it is there.
class FormSheet : public Modal {
 public:
  FormSheet(ModalClock clock, Rect box) : Modal(clock), box_(box) {}
  void set_box(const Rect& box) { box_ = box; }
  void paint(const Painter& p) override {
    p.r.fill(bounds_, 20, rgb(0x000000).with(0.66));
    p.r.fill(box_.grown(7), 22, p.t.primary.with(0.10));
    p.r.fill(box_, 16, mix(p.t.panel, p.t.text, 0.05));
    p.r.stroke(box_, 16, p.t.text.with(0.18), 1);
    p.r.gradient({box_.x + 24, box_.y, 72, 3}, 1.5, p.t.primary, p.t.secondary);
  }

 private:
  Rect box_;
};

class Toast : public Component {
 public:
  // `link` opens an address in the text (see Label).
  Toast(std::string text, std::function<void(const std::string&)> link) : text_(std::move(text)) {
    label_ = &add<Label>(text_, 11.5, true, 0, Align::Center);
    label_->link = std::move(link);
  }
  void on_layout() override { label_->set_bounds({bounds_.x + 14, bounds_.y, bounds_.w - 28, bounds_.h}); }
  void paint(const Painter& p) override {
    p.r.fill(bounds_, 12, mix(p.t.bg, p.t.text, 0.10));
    p.r.stroke(bounds_, 12, p.t.primary, 1);
  }
  void hash(Hash& h) const override { h.add(text_); }

 private:
  std::string text_;
  Label* label_ = nullptr;
};

int count_inside(const PresetFolder& f) {
  int n = static_cast<int>(f.files.size());
  for (const PresetFolder& sub : f.folders) n += count_inside(sub);
  return n;
}

}  // namespace

PresetBrowser::PresetBrowser(EditorModel& editor, BrowserModel& model, Size window)
    : editor_(editor), model_(model), built_(model.revision()) {
  id = "browser";
  const double W = window.w, H = window.h;
  bounds_ = {0, 0, W, H};
  panel_ = {kMargin, kMargin, W - 2 * kMargin, H - 2 * kMargin};
  const double top = panel_.y + kHeader;
  main_ = {panel_.x + kSidebar + 16, top, panel_.w - kSidebar - 28, panel_.y + panel_.h - top - 12};
  build_header();
  build_sidebar();
  Rect main = main_;
  if (const Card* card = model_.selected_card()) {
    main.w -= kDetail + 12;
    build_detail({main.x + main.w + 12, main.y, kDetail, main.h}, *card);
  }
  build_main(main);
  if (model_.shown_form() != Form::Closed) build_form();
  if (!model_.toast_text().empty()) build_toast();
}

bool PresetBrowser::press(const MouseEvent& e) {
  if (e.button == MouseButton::Left && !panel_.contains(e.x, e.y)) model_.host().browser_close();
  else if (!model_.focus().empty() && model_.form() == Form::Closed) model_.focus_on({});
  return true;
}

void PresetBrowser::paint(const Painter& p) {
  const Patch& patch = model_.host().browser_patch();
  p.r.blur_region(bounds_, 0, 9, Hash().add(std::string(patch.name)).add(bounds_.w).add(bounds_.h).value());
  p.r.fill(bounds_, 0, rgb(0x000000).with(0.52));
  p.r.fill(panel_.grown(6), 25, rgb(0x000000).with(0.35));
  p.r.fill(panel_, 20, mix(p.t.bg, p.t.panel, 0.55).with(0.975));
  // A wash of colour from each end of the diagonal.
  p.r.gradient(panel_, 20, p.t.primary.with(0.11), p.t.primary.with(0.0));
  p.r.gradient(panel_, 20, p.t.secondary.with(0.0), p.t.secondary.with(0.055));
  p.r.stroke(panel_, 20, p.t.text.with(0.14), 1);
  p.r.fill({panel_.x + kSidebar + 4, panel_.y + kHeader, 1, panel_.h - kHeader - 16}, 0, p.t.text.with(0.09));
  p.label(panel_.x + 24, panel_.y + 38, "PRESETS", 24, p.t.text, true);
  p.r.gradient({panel_.x + 24, panel_.y + 47, 96, 4}, 2, p.t.primary, p.t.secondary);
}

void PresetBrowser::hash(Hash& h) const { h.add(built_).add(hovered_); }

void PresetBrowser::build_header() {
  const double y = panel_.y + 18, h = 34;
  double right = panel_.x + panel_.w - 16;
  auto place = [&](const char* key, std::string text, double w, std::function<void()> action, Look look,
                   std::string glyph) {
    Chip& c = add<Chip>(std::move(text), std::move(action), look, std::move(glyph));
    c.id = std::string("browser.") + key;
    right -= w;
    c.set_bounds({right, y, w, h});
    right -= 8;
  };
  BrowserModel& m = model_;
  place("close", "", 34, [&m] { m.host().browser_close(); }, Look::Soft, "close");
  const bool in = m.community().signed_in();
  place("account", in ? m.community().username() : "SIGN IN", 134, [&m] { m.account(); }, Look::Soft, "user");
  place("share", "SHARE PRESET", 124, [&m] { m.share(); }, Look::Primary, {});
  place("motion", m.motion() ? "MOTION ON" : "MOTION OFF", 98, [&m] { m.toggle_motion(); }, Look::Quiet, {});
  place("view", m.list_view() ? "GRID" : "LIST", 70, [&m] { m.toggle_view(); }, Look::Soft, m.list_view() ? "grid" : "list");
  TextField& search = add<TextField>(m, m.search(), "search",
                                     m.in_community() ? "Search the community" : "Search installed presets");
  search.id = "browser.search";
  search.set_bounds({main_.x, y, std::min(420.0, right - main_.x - 4), h});
}

void PresetBrowser::build_sidebar() {
  BrowserModel& m = model_;
  const double x = panel_.x + 12, w = kSidebar - 18;
  double y = panel_.y + kHeader;
  add<Label>("COMMUNITY", 10, true, 1).set_bounds({x + 8, y, w, 18});
  y += 24;
  static constexpr const char* kGlyphs[] = {"trend", "new", "top", "star", "user", "folder"};
  for (int i = 0; i < BrowserModel::kFeeds; ++i) {
    const Feed feed = static_cast<Feed>(i);
    const bool selected = m.in_community() && m.feed() == feed && m.creator().empty();
    SideRow& row = add<SideRow>(BrowserModel::feed_name(feed), kGlyphs[i], 0, -1, selected, selected && m.sidebar_focus(),
                                [&m, feed] { m.show_feed(feed); });
    row.id = "browser.feed." + std::to_string(i);
    row.set_bounds({x, y, w, 30});
    y += 30;
  }
  y += 14;
  add<Label>("INSTALLED", 10, true, 1).set_bounds({x + 8, y, w, 18});
  y += 22;
  const double bottom = panel_.y + panel_.h - 12;
  Stack& tree = add<Stack>(editor_, "browser.tree");
  const fs::path root = presets_dir();
  int n = 0;
  for (const TreeRow& t : m.tree()) {
    const bool selected = !m.in_community() && t.path == (m.folder().empty() ? root : m.folder());
    std::function<void()> toggle;
    if (t.folders) toggle = [&m, path = t.path] { m.toggle_folder(path); };
    SideRow& row = tree.add<SideRow>(t.name, "folder", t.depth, t.presets, selected, selected && m.sidebar_focus(),
                                     [&m, path = t.path] { m.show_folder(path); }, std::move(toggle), t.open);
    row.id = "browser.folder." + std::to_string(n++);
    tree.row(28, {{&row, 1}}, 0);
  }
  tree.set_bounds({x, y - 8, w + 4, bottom - 40 - (y - 8)});
  const fs::path current = m.host().browser_file();
  const bool own = !current.empty() && !is_factory_preset(current);
  Chip& save = add<Chip>("SAVE", own ? std::function<void()>([&m] { m.save(false); }) : std::function<void()>(), Look::Soft);
  save.id = "browser.save";
  save.set_bounds({x, bottom - 32, 66, 32});
  Chip& as_new = add<Chip>("SAVE AS NEW", [&m] { m.save(true); }, Look::Soft);
  as_new.id = "browser.save_new";
  as_new.set_bounds({x + 74, bottom - 32, w - 74, 32});
}

void PresetBrowser::build_main(const Rect& area) {
  BrowserModel& m = model_;
  community::Community& service = m.community();
  double y = area.y;
  // The heading.
  std::string title;
  if (m.in_community()) {
    title = m.creator().empty() ? BrowserModel::feed_name(m.feed()) : "PRESETS BY " + m.creator();
    // What the account holds against its limits.
    const community::List& held = service.list();
    if (m.creator().empty() && m.feed() == Feed::Library && held.private_used >= 0)
      title += "  -  " + std::to_string(held.private_used) + " / " + std::to_string(held.private_max);
  } else {
    title = "Installed";
    if (!m.folder().empty())
      for (const auto& part : m.folder().lexically_relative(presets_dir())) title += "  /  " + utf8_of(part);
    if (!m.search().text.empty()) title += "  -  search results";
  }
  add<Label>(title, 16, true).set_bounds({area.x + 2, y, area.w - 130, 26});
  if (m.in_community() && !m.creator().empty()) {
    Chip& clear = add<Chip>("CLEAR", [&m] { m.show_feed(m.feed()); }, Look::Soft, "close");
    clear.id = "browser.clear_creator";
    clear.set_bounds({area.x + area.w - 90, y, 86, 26});
  } else {
    const std::size_t n = m.in_community() ? service.list().items.size() : m.local_files().size();
    std::string count = std::to_string(n) + (m.in_community() && service.list().more ? "+" : "") +
                        (n == 1 ? " preset" : " presets");
    if (m.in_community() && !service.list().loaded) count = "loading";
    add<Label>(count, 10, false, 1, Align::Right).set_bounds({area.x + area.w - 120, y, 116, 26});
  }
  y += 34;
  if (m.in_user_presets()) {
    Chip& create = add<Chip>("NEW FOLDER", [&m] { m.new_local_folder(); }, Look::Soft, "folder");
    create.id = "browser.local_newfolder";
    create.set_bounds({area.x + 2, y, 140, 24});
    y += 32;
  } else if (m.in_community() && m.feed() == Feed::Library && m.creator().empty()) {
    double x = area.x + 2;
    int i = 0;
    auto action = [&](const char* key, const char* text, std::function<void()> act, Look look, const char* glyph) {
      const double w = 40 + std::string(text).size() * 7.2;
      Chip& c = add<Chip>(text, std::move(act), look, glyph);
      c.id = std::string("browser.") + key;
      c.set_bounds({area.x + area.w - 4 - w, y, w, 24});
    };
    action("newfolder", "NEW FOLDER", [&m] { m.new_folder(); }, Look::Soft, "folder");
    const std::string& shown = m.library_folder();
    const double reserve = 150 + (shown.empty() || shown == community::kUnfiled ? 0 : 150);
    if (!shown.empty() && shown != community::kUnfiled) {
      const double w = 40 + 13 * 7.2;
      Chip& c = add<Chip>("DELETE FOLDER", [&m] { m.delete_folder(); }, Look::Danger);
      c.id = "browser.deletefolder";
      c.set_bounds({area.x + area.w - 4 - 150 - 8 - w, y, w, 24});
    }
    for (const community::FolderCount& f : service.list().folders) {
      const std::string name = f.name.empty() ? "Unfiled" : f.name;
      const std::string value = f.name.empty() ? community::kUnfiled : f.name;
      const std::string text = name + " " + std::to_string(f.count);
      const double w = 22 + text.size() * 6.4;
      if (x + w > area.x + area.w - 4 - reserve) break;
      Chip& c = add<Chip>(text, [&m, folder = value] { m.set_library_folder(folder); }, Look::Soft, "folder",
                          m.library_folder() == value);
      c.id = "browser.libfolder." + std::to_string(i++);
      c.set_bounds({x, y, w, 24});
      x += w + 6;
    }
    y += 32;
  } else if (m.in_community() && m.feed() != Feed::Library && (!service.tags().empty() || !m.tag().empty())) {
    double x = area.x + 2;
    int i = 0;
    std::vector<std::string> tags = service.tags();
    // The chosen tag leads, so it can always be switched off.
    if (!m.tag().empty()) {
      tags.erase(std::remove(tags.begin(), tags.end(), m.tag()), tags.end());
      tags.insert(tags.begin(), m.tag());
    }
    for (const std::string& tag : tags) {
      const double w = 22 + tag.size() * 6.4;
      if (x + w > area.x + area.w - 4) break;
      Chip& c = add<Chip>("#" + tag, [&m, tag] { m.set_tag(tag); }, Look::Soft, "", m.tag() == tag);
      c.id = "browser.tag." + std::to_string(i++);
      c.set_bounds({x, y, w, 24});
      x += w + 6;
    }
    y += 32;
  }
  const std::string key = m.in_community() ? "browser.grid.c" + std::to_string(static_cast<int>(m.feed()))
                                           : "browser.grid." + utf8_of(m.folder());
  Grid& grid = add<Grid>(editor_, key);
  // set_bounds places what is there, so the width is known before anything is put in.
  const Rect space{area.x, y - 12, area.w, area.y + area.h - y + 12};
  const bool list = m.list_view();
  const Component* chosen = nullptr;
  // A message in place of presets, with up to one thing to do about it.
  auto message = [&](const std::string& first, const std::string& second, const char* button = nullptr,
                     std::function<void()> act = {}) {
    Label& a = grid.add<Label>(first, 15, true, 0, Align::Center);
    grid.put(&a, 120, false);
    Label& b = grid.add<Label>(second, 11, false, 1, Align::Center);
    b.link = [&m](const std::string& url) { m.host().browser_open_url(url); };
    grid.put(&b, 20, false);
    if (button) {
      Chip& c = grid.add<Chip>(button, std::move(act), Look::Primary);
      c.id = "browser.message_action";
      grid.put(&c, 34, false);
    }
  };

  if (!m.in_community()) {
    int n = 0;
    for (const PresetFolder* f : m.local_folders()) {
      const BrowserEntry e{BrowserEntry::Kind::Folder, f->name, f->path, 0};
      FolderCard& c = grid.add<FolderCard>(m, e, count_inside(*f), m.selected(e));
      c.id = "browser.card." + std::to_string(n++);
      if (m.selected(e)) chosen = &c;
      grid.put(&c, list ? PresetCard::kRowHeight : 62, !list);
    }
    const fs::path current = m.host().browser_file();
    for (const LocalEntry& file : m.local_files()) {
      const BrowserEntry e{BrowserEntry::Kind::File, file.name, file.path, 0};
      CardFace face;
      face.title = file.name;
      face.seed = file.name;
      face.subtitle = !file.author.empty() ? "by " + file.author
                      : !file.folder.empty() ? file.folder : is_factory_preset(file.path) ? "Factory" : "Installed";
      face.ideal_note = file.ideal_note;
      face.selected = m.selected(e);
      face.loaded = file.path == current;
      // A preset with a preview file beside it (all the factory ones) is drawn from it and can be heard.
      face.shape = m.local_shape(file.path);
      if (!face.shape.empty()) face.preview = file.path;
      PresetCard& c = grid.add<PresetCard>(m, e, face, list ? PresetCard::Style::Row : PresetCard::Style::Tile);
      c.id = "browser.card." + std::to_string(n++);
      if (m.selected(e)) chosen = &c;
      grid.put(&c, list ? PresetCard::kRowHeight : PresetCard::kTile, !list);
    }
    if (n == 0)
      message(m.search().text.empty() ? "No presets here yet" : "Nothing matches",
              m.search().text.empty() ? "Save one, or put .zgbkr files into this folder." : "Try another search.");
  } else {
    const community::List& found = service.list();
    if (!service.available()) {
      message("Community unavailable", "This build has no connection to the community.");
    } else if (!service.signed_in() && m.feed() != Feed::Trending && m.feed() != Feed::Top) {
      message("Sign in to browse", "Sign in to view, preview and download community presets.", "SIGN IN", [&m] { m.account(); });
    } else if (found.items.empty() && found.loading) {
      for (int i = 0; i < (list ? 6 : 9); ++i) {
        Skeleton& s = grid.add<Skeleton>(m);
        grid.put(&s, list ? PresetCard::kRowHeight : PresetCard::kTile, !list);
      }
    } else if (!found.error.empty() && found.items.empty()) {
      message("Couldn't load the community", found.error, "RETRY", [&service] { service.refresh(); });
    } else if (found.items.empty() && found.loaded) {
      if (m.feed() == Feed::Library)
        message(m.library_folder().empty() ? "Your library is empty" : "Nothing in this folder",
                "Keep the preset you're playing here, private to you.", "UPLOAD PRESET",
                [&m] { m.save_online(); });
      else if (m.feed() == Feed::Mine)
        message("You haven't shared a preset yet", "Share the one you're playing.", "SHARE PRESET", [&m] { m.share(); });
      else if (m.feed() == Feed::Favorites) message("No favorites yet", "Choose a preset and press FAVORITE to keep it here.");
      else if (!m.search().text.empty() || !m.tag().empty()) message("Nothing matches", "Try another search or tag.");
      else message("Nothing here yet", "Be the first to share one.", "SHARE PRESET", [&m] { m.share(); });
    }
    const bool hero = m.feed() == Feed::Trending && m.creator().empty() && m.tag().empty() && m.search().text.empty() && !list;
    for (std::size_t i = 0; i < found.items.size(); ++i) {
      const Card& card = found.items[i];
      const BrowserEntry e{BrowserEntry::Kind::Community, card.title, {}, card.id};
      CardFace face;
      face.title = card.title;
      face.seed = card.title + card.creator;
      face.subtitle = card.state == "private" ? (card.folder.empty() ? std::string("Unfiled") : card.folder)
                                              : "by " + card.creator;
      face.ideal_note = card.ideal_note;
      face.likes = card.likes;
      face.downloads = card.downloads;
      face.liked = card.liked;
      face.selected = m.selected(e);
      face.shape = card.shape;
      // Only something with a preview has a play button.
      face.id = card.shape.empty() ? 0 : card.id;
      if (card.state != "published")
        face.badge = card.state == "processing" ? "RENDERING" : card.state == "failed" ? "FAILED"
                     : card.state == "hidden" ? "HIDDEN" : card.state == "private" ? "PRIVATE" : "UNPUBLISHED";
      const bool big = hero && i == 0;
      PresetCard& c = grid.add<PresetCard>(m, e, face, big ? PresetCard::Style::Hero
                                                          : list ? PresetCard::Style::Row : PresetCard::Style::Tile);
      c.id = "browser.card." + std::to_string(i);
      if (m.selected(e)) chosen = &c;
      grid.put(&c, big ? PresetCard::kHero : list ? PresetCard::kRowHeight : PresetCard::kTile, !big && !list);
    }
    if (found.more || (found.loading && !found.items.empty())) {
      std::function<void()> act;
      if (!found.loading) act = [&service] { service.load_more(); };
      Chip& more = grid.add<Chip>(found.loading ? "LOADING..." : "LOAD MORE", std::move(act), Look::Soft);
      more.id = "browser.more";
      grid.put(&more, 34, false);
    }
    if (!found.error.empty() && !found.items.empty()) {
      Label& e = grid.add<Label>(found.error, 11, false, 2, Align::Center);
      e.link = [&m](const std::string& url) { m.host().browser_open_url(url); };
      grid.put(&e, 22, false);
    }
  }
  grid.set_bounds(space);
  // set_bounds is what lays the items out, once all of them are in.
  grid.id = "browser.grid";
  m.set_columns(grid.columns());
  if (chosen && m.take_reveal()) grid.reveal(chosen);
}

void PresetBrowser::build_detail(const Rect& area, const Card& card) {
  BrowserModel& m = model_;
  const long long id_ = card.id;
  Stack& s = add<Stack>(editor_, "browser.detail." + std::to_string(id_));
  const double width = area.w - ScrollView::kBarSpace - 4;
  auto chip = [&](const std::string& key, std::string text, std::function<void()> act, Look look, std::string glyph = {},
                  bool on = false) -> Chip* {
    Chip& c = s.add<Chip>(std::move(text), std::move(act), look, std::move(glyph), on);
    c.id = "browser.detail." + key;
    return &c;
  };
  auto label = [&](std::string text, double size, bool bold, int tone) -> Label* {
    return &s.add<Label>(std::move(text), size, bold, tone);
  };
  DetailArt& art = s.add<DetailArt>(m, card);
  art.id = "browser.detail.art";
  s.row(150, {{&art, 1}}, 12);
  Chip* close = chip("close", "", [&m] { m.clear_selection(); }, Look::Quiet, "close");
  s.row(28, {{label(card.title, 18, true, 0), 7.5}, {close, 1}}, 2);
  s.row(26, {{chip("creator", "by " + card.creator, [&m, name = card.creator] { m.show_creator(name); }, Look::Quiet, "user"),
              1}},
        4);
  s.row(18, {{label(std::to_string(card.likes) + " likes    " + std::to_string(card.downloads) + " downloads" +
                        (card.published.empty() ? std::string() : "    " + card.published),
                    10, false, 1),
              1}},
        10);
  const bool live = card.state == "published";
  const bool priv = card.state == "private";
  const bool playing = m.playing() == id_;
  std::function<void()> listen;
  if (!card.shape.empty()) listen = [&m, id_] { m.hold_preview(id_); };
  // Held, it plays; the panel is not rebuilt while it is held, so its label does not change.
  Chip* hear = chip("preview", "HOLD TO PLAY", std::move(listen), Look::Soft, "play");
  if (!card.shape.empty()) hear->let_go = [&m] { m.stop_preview(); };
  s.row(36, {{hear, 1}, {chip("load", "LOAD", [&m, id_] { m.load(id_); }, Look::Primary), 1}});
  s.row(34, {{chip("save", "SAVE LOCALLY", [&m, id_] { m.save_locally(id_); }, Look::Soft, "download"), 1}});
  if (live)
    s.row(34, {{chip("like", card.liked ? "LIKED" : "LIKE", [&m, id_] { m.like(id_); }, Look::Soft, "heart", card.liked), 1},
               {chip("favorite", card.favorited ? "FAVORITED" : "FAVORITE", [&m, id_] { m.favorite(id_); }, Look::Soft,
                     "star", card.favorited),
                1}},
          12);
  if (card.mine && !live) {
    const std::string state = card.state == "processing" ? "The preview is being rendered. This list updates by itself."
                              : card.state == "failed"   ? "Not published: " + card.failure
                              : card.state == "hidden"
                                  ? "A moderator hid this preset."
                                  : priv ? "Private: kept in your library" +
                                            (card.folder.empty() ? std::string(".") : ", in \"" + card.folder + "\".")
                                   : "Unpublished: only you can see it.";
    const auto lines = wrap(state, width, 11);
    s.row(lines.size() * Paragraph::kLine + 4, {{&s.add<Paragraph>(lines, 2), 1}}, 8);
  }
  // The tempo it is meant for, beside the note (or alone).
  const std::string tempo = card.bpm > 0 ? "RECOMMENDED    " + std::to_string(card.bpm) + " BPM" : std::string();
  if (card.ideal_note < 0 && !tempo.empty()) s.row(18, {{label(tempo, 10, true, 2), 1}}, 10);
  if (card.ideal_note >= 0) {
    s.row(18, {{label("IDEAL NOTE    " + note_name(card.ideal_note), 10, true, 2), 1},
               {label(tempo, 10, true, 2), 1}},
          4);
    NoteKeys& keys = s.add<NoteKeys>(card.ideal_note);
    keys.id = "browser.detail.keys";
    s.row(46, {{&keys, 1}}, 12);
  }
  if (!card.description.empty()) {
    const auto lines = wrap(card.description, width, 11);
    s.row(lines.size() * Paragraph::kLine + 4, {{&s.add<Paragraph>(lines), 1}}, 10);
  }
  std::vector<std::pair<Component*, double>> tags;
  for (std::size_t i = 0; i < card.tags.size(); ++i) {
    tags.push_back({chip("tag." + std::to_string(i), "#" + card.tags[i],
                         [&m, t = card.tags[i]] {
                           m.show_feed(Feed::New);
                           m.set_tag(t);
                         },
                         Look::Soft),
                    1});
    if (tags.size() == 3 || i + 1 == card.tags.size()) {
      while (tags.size() < 3) tags.push_back({&s.add<Component>(), 1});
      s.row(24, std::move(tags), 6);
      tags.clear();
    }
  }
  if (card.mine) {
    std::vector<std::pair<Component*, double>> own;
    own.push_back({chip("edit", "EDIT", [&m, id_] { m.open_form(Form::Edit, id_); }, Look::Soft), 1});
    if (priv) {
      own.push_back({chip("move", "MOVE", [&m, id_] { m.move_to_folder(id_); }, Look::Soft, "folder"), 1});
      own.push_back({chip("sharecopy", "SHARE", [&m, id_] { m.share_copy(id_); }, Look::Soft), 1});
    }
    const char* action = card.state == "published" ? "unpublish" : card.state == "unpublished" ? "republish"
                         : card.state == "failed" ? "retry" : nullptr;
    if (action) {
      std::string text = action;
      for (char& c : text) c = static_cast<char>(c - 'a' + 'A');
      own.push_back({chip("state", text, [&m, id_, action] { m.change(id_, action); }, Look::Soft), 1.3});
    }
    own.push_back({chip("delete", "DELETE", [&m, id_] { m.remove(id_); }, Look::Danger), 1});
    s.row(32, std::move(own), 8);
  }
  if (live) {
    s.row(30, {{chip("web", "WEB PAGE", [&m, id_] { m.open_web(id_); }, Look::Quiet), 1},
               {chip("copy", "COPY LINK", [&m, id_] { m.copy_link(id_); }, Look::Quiet), 1}},
          6);
    if (!card.mine) s.row(28, {{chip("report", "REPORT", [&m, id_] { m.report(id_); }, Look::Quiet), 1}});
  }
  s.set_bounds(area);
  s.id = "browser.detail";
}

void PresetBrowser::build_form() {
  BrowserModel& m = model_;
  const Form form = m.shown_form();
  FormSheet& sheet = add<FormSheet>(m.form_clock(), panel_);
  const bool share = form == Form::Share || form == Form::Edit || form == Form::ShareCopy;
  const double w = share ? 520 : 440;
  // Rows are listed first, so that the box can be sized around them.
  struct Part {
    double height, gap;
    std::function<void(Rect)> make;
  };
  std::vector<Part> parts;
  auto text_row = [&](const std::string& text, double size, bool bold, int tone, double gap = 4) {
    for (const std::string& line : wrap(text, w - 48, size))
      parts.push_back({size + 8, 0, [this, &sheet, &m, line, size, bold, tone](Rect r) {
                         Label& l = sheet.add<Label>(line, size, bold, tone);
                         l.link = [&m](const std::string& url) { m.host().browser_open_url(url); };
                         l.set_bounds(r);
                       }});
    if (!parts.empty()) parts.back().gap = gap;
  };
  auto field = [&](int i, const char* label, const char* hint, bool secret = false, bool multi = false) {
    parts.push_back({16, 3, [this, &sheet, label](Rect r) { sheet.add<Label>(label, 9.5, true, 1).set_bounds(r); }});
    parts.push_back({multi ? 76.0 : 34.0, 10, [this, &sheet, &m, i, hint, secret, multi](Rect r) {
                       const std::string key = "field." + std::to_string(i);
                       TextField& f = sheet.add<TextField>(m, m.input(i), key, hint, secret, multi);
                       f.id = "browser." + key;
                       f.set_bounds(r);
                     }});
  };
  // The tags box: the label, then chips for the finished tags with the word being typed after them.
  auto tags = [&](const char* label) {
    parts.push_back({16, 3, [this, &sheet, label](Rect r) { sheet.add<Label>(label, 9.5, true, 1).set_bounds(r); }});
    const int rows = tag_rows(m.input(2).text, w - 48);
    parts.push_back({rows * kTagRow + 6, 10, [this, &sheet, &m](Rect r) {
                       TagField& f = sheet.add<TagField>(m, m.input(2));
                       f.id = "browser.field.2";
                       f.set_bounds(r);
                     }});
  };
  struct Choice {
    const char* key;
    std::string text;
    std::function<void()> act;
    Look look;
  };
  auto buttons = [&](std::vector<Choice> row, double gap = 8) {
    parts.push_back({34, gap, [this, &sheet, row](Rect r) {
                       const double each = std::floor((r.w - 8.0 * (row.size() - 1)) / row.size());
                       for (std::size_t i = 0; i < row.size(); ++i) {
                         Chip& c = sheet.add<Chip>(row[i].text, row[i].act, row[i].look);
                         c.id = std::string("browser.form.") + row[i].key;
                         c.set_bounds({r.x + i * (each + 8), r.y, each, r.h});
                       }
                     }});
  };
  const bool busy = m.busy();
  auto submit = [&](const std::string& text, Look look = Look::Primary) {
    if (!m.form_error().empty()) text_row(m.form_error(), 11, true, 2, 8);
    const std::string name_error = m.local_name_error();
    if (!name_error.empty()) text_row(name_error, 11, true, 2, 8);
    std::function<void()> send;
    if (!busy && name_error.empty()) send = [&m] { m.submit(); };
    buttons({{"cancel", "CANCEL", [&m] { m.close_form(); }, Look::Soft},
             {"submit", busy ? std::string("PLEASE WAIT...") : text, std::move(send), look}},
            0);
  };
  std::string title;
  switch (form) {
    case Form::SignIn:
    case Form::Register: {
      const bool create = form == Form::Register;
      title = create ? "CREATE ACCOUNT" : "SIGN IN";
      if (!m.form_notice().empty()) text_row(m.form_notice(), 11, false, 1, 10);
      field(0, "USERNAME", create ? "3-32 letters, numbers or _" : "Your username");
      field(1, "PASSWORD", create ? "At least 8 characters" : "Your password", true);
      if (create) {
        field(2, "REPEAT PASSWORD", "The same again", true);
        text_row("No email needed. There is no password recovery, so keep your password somewhere safe.", 10.5, false, 1, 10);
      }
      buttons({{"switch", create ? "I HAVE AN ACCOUNT" : "CREATE AN ACCOUNT",
                [&m, create] {
                  const std::string name = m.input(0).text;
                  m.open_form(create ? Form::SignIn : Form::Register);
                  m.input(0).set(name);
                },
                Look::Quiet}});
      submit(create ? "CREATE ACCOUNT" : "SIGN IN");
      break;
    }
    case Form::Account:
      title = "ACCOUNT";
      text_row("Signed in as " + m.community().username(), 12, true, 0, 12);
      buttons({{"mine", "MY PRESETS",
                [&m] {
                  m.close_form();
                  m.show_feed(Feed::Mine);
                },
                Look::Primary},
               {"favorites", "FAVORITES",
                [&m] {
                  m.close_form();
                  m.show_feed(Feed::Favorites);
                },
                Look::Soft}});
      buttons({{"password", "CHANGE PASSWORD", [&m] { m.open_form(Form::ChangePassword); }, Look::Soft}});
      buttons({{"signout", "SIGN OUT",
                [&m] {
                  m.community().sign_out();
                  m.close_form();
                  m.toast("Signed out.");
                },
                Look::Soft},
               {"delete", "DELETE ACCOUNT", [&m] { m.open_form(Form::DeleteAccount); }, Look::Danger}},
              12);
      buttons({{"cancel", "CLOSE", [&m] { m.close_form(); }, Look::Quiet}}, 0);
      break;
    case Form::ChangePassword:
      title = "CHANGE PASSWORD";
      field(0, "CURRENT PASSWORD", "Your password now", true);
      field(1, "NEW PASSWORD", "At least 8 characters", true);
      field(2, "REPEAT NEW PASSWORD", "The same again", true);
      submit("CHANGE PASSWORD");
      break;
    case Form::DeleteAccount:
      title = "DELETE ACCOUNT";
      text_row("This removes your shared presets, likes and favorites and cannot be undone. Presets saved on this "
               "computer stay.",
               11, false, 1, 12);
      field(0, "PASSWORD", "Your password", true);
      submit("DELETE FOR GOOD", Look::Danger);
      break;
    case Form::Save:
      title = "SAVE TO LIBRARY";
      text_row("Kept in your private library, 100 presets at most. Nobody else can see it. Share it later from there.", 11, false,
               1, 10);
      field(0, "TITLE", "Name your preset");
      field(1, "FOLDER", "Optional, e.g. Basses");
      submit("SAVE");
      break;
    case Form::LocalDuplicate:
    case Form::LocalRename:
      title = form == Form::LocalDuplicate ? "DUPLICATE PRESET" : "RENAME PRESET";
      text_row(form == Form::LocalDuplicate ? "A copy will be saved on this computer." : "Rename this local preset.",
               11, false, 1, 10);
      field(0, "NAME", "Preset name");
      submit(form == Form::LocalDuplicate ? "DUPLICATE" : "RENAME");
      break;
    case Form::LocalNewFolder:
      title = "NEW USER FOLDER";
      field(0, "NAME", "Folder name");
      submit("MAKE FOLDER");
      break;
    case Form::NewFolder:
      title = "NEW FOLDER";
      field(0, "NAME", "e.g. Basses");
      submit("MAKE FOLDER");
      break;
    case Form::Move:
      title = "MOVE TO FOLDER";
      field(0, "FOLDER", "A folder name, or empty for none");
      submit("MOVE");
      break;
    case Form::Share:
    case Form::ShareCopy:
    case Form::Edit: {
      title = form == Form::Share ? "SHARE PRESET" : form == Form::ShareCopy ? "SHARE A COPY" : "EDIT PRESET";
      field(0, "TITLE", "Name your preset");
      field(1, "DESCRIPTION", "What is it good for? (optional)", false, true);
      tags("TAGS");
      if (form == Form::Share) {
        const int note = m.host().browser_patch().ideal_note;
        // No warning when a preset has no ideal note: the row only says what is set.
        if (note >= 0)
          parts.push_back({32, 10, [&sheet, note](Rect r) {
                             sheet.add<Label>("Ideal note: " + note_name(note) + "  (the preview plays it)", 11, true, 0)
                                 .set_bounds(r);
                           }});
        const int bpm = m.host().browser_patch().recommended_bpm;
        parts.push_back({32, 10, [this, &sheet, &m, bpm](Rect r) {
                           constexpr double kChip = 40, kGap = 4;
                           const double chips = 4 * kChip + 3 * kGap;
                           sheet.add<Label>(bpm > 0 ? "Recommended tempo: " + std::to_string(bpm) + " BPM  (the preview plays at it)"
                                              : "No tempo set (the preview plays at " + std::to_string(BrowserModel::kDefaultBpm) + " BPM)",
                                      11, true, bpm > 0 ? 0 : 1)
                               .set_bounds({r.x, r.y, r.w - chips - 8, r.h});
                           static constexpr int kSteps[] = {-10, -1, 1, 10};
                           static constexpr const char* kNames[] = {"bpm_down10", "bpm_down1", "bpm_up1", "bpm_up10"};
                           static constexpr const char* kText[] = {"-10", "-1", "+1", "+10"};
                           for (int i = 0; i < 4; ++i) {
                             Chip& c = sheet.add<Chip>(kText[i], [&m, by = kSteps[i]] { m.step_bpm(by); }, Look::Soft);
                             c.id = std::string("browser.form.") + kNames[i];
                             c.set_bounds({r.x + r.w - chips + i * (kChip + kGap), r.y, kChip, r.h});
                           }
                         }});
        // Plays once per click: the sound a listener gets from the preview.
        buttons({{"preview", "PLAY PREVIEW", [&m] { m.play_share_preview(); }, Look::Soft}});
        const std::string problem = m.share_problem();
        if (!problem.empty()) text_row(problem, 11, true, 2, 10);
        else text_row("Anyone can download what you share. Share only your own work.", 10.5, false, 1, 10);
      }
      submit(form == Form::Edit ? "SAVE CHANGES" : "PUBLISH");
      break;
    }
    case Form::Report: {
      title = "REPORT";
      parts.push_back({30, 10, [this, &sheet, &m](Rect r) {
                         static constexpr const char* kReasons[] = {"Spam", "Offensive", "Stolen", "Broken"};
                         const double each = std::floor((r.w - 24) / 4);
                         for (int i = 0; i < 4; ++i) {
                           Chip& c = sheet.add<Chip>(kReasons[i],
                                               [&m, i] {
                                                 m.input(0).set(std::string(kReasons[i]) + ": ");
                                                 m.focus_on("field.0");
                                               },
                                               Look::Soft);
                           c.id = "browser.form.reason" + std::to_string(i);
                           c.set_bounds({r.x + i * (each + 8), r.y, each, r.h});
                         }
                       }});
      field(0, "WHAT IS WRONG?", "Tell the moderators", false, true);
      parts.push_back({34, 12, [this, &sheet, &m](Rect r) {
                         const double each = std::floor((r.w - 8) / 2);
                         for (int i = 0; i < 2; ++i) {
                           const bool creator = i == 1;
                           Chip& c = sheet.add<Chip>(creator ? "THE CREATOR" : "THIS PRESET",
                                               [&m, creator] { m.set_report_creator(creator); }, Look::Soft, "",
                                               m.report_creator() == creator);
                           c.id = std::string("browser.form.target.") + (creator ? "creator" : "preset");
                           c.set_bounds({r.x + i * (each + 8), r.y, each, r.h});
                         }
                       }});
      submit("SEND REPORT");
      break;
    }
    default: break;
  }
  double h = 66;
  for (const Part& part : parts) h += part.height + part.gap;
  h += 22;
  const Rect box{std::floor(panel_.x + (panel_.w - w) / 2), std::floor(panel_.y + std::max(0.0, (panel_.h - h) / 2)), w, h};
  sheet.set_box(box);
  sheet.set_bounds(panel_);
  sheet.add<Label>(title, 17, true).set_bounds({box.x + 24, box.y + 22, box.w - 48, 28});
  double y = box.y + 66;
  for (const Part& part : parts) {
    part.make({box.x + 24, y, box.w - 48, part.height});
    y += part.height + part.gap;
  }
}

void PresetBrowser::build_toast() {
  const std::string& text = model_.toast_text();
  const double w = std::min(panel_.w - 40, 60 + text.size() * 7.2);
  Toast& t = add<Toast>(text, [this](const std::string& url) { model_.host().browser_open_url(url); });
  t.id = "browser.toast";
  t.set_bounds({std::floor(panel_.x + (panel_.w - w) / 2), panel_.y + panel_.h - 56, w, 38});
}

}  // namespace zaagbaker::ui
