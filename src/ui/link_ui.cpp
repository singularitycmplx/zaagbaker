#include "ui/link_ui.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <vector>

namespace zaagbaker::ui {
namespace {

template <typename... A>
std::string format(const char* fmt, A... a) {
  char buf[128];
  std::snprintf(buf, sizeof buf, fmt, a...);
  return buf;
}

const char* parameter_name(DestKind k) {
  return k == DestKind::BandGain ? "GAIN" : (k == DestKind::BandFreq ? "FREQ" : "Q");
}

std::string hertz(double f) { return f < 1000.0 ? format("%.0f Hz", f) : format("%.2f kHz", f / 1000.0); }

// A name short enough for a chip.
std::string chip_name(const Patch& patch, int target) {
  std::string name = destination_name(patch, target);
  const std::size_t at = name.find("FEEDBACK");
  if (at != std::string::npos) name.replace(at, 8, "FB");
  return name;
}

// UP, DOWN or CENTER, with a drawing of what the envelope does to the setting (the flat line).
class ModeButton : public Button {
 public:
  ModeButton(const char* name, int mode) : Button(name), mode_(mode) {}
  void paint(const Painter& p) override {
    const Rect& q = bounds_;
    const ButtonState s = state();
    p.button_body(q, s, 0);
    const Color ink = s == ButtonState::On ? p.t.on_primary : (s == ButtonState::Off ? p.t.text_faint : p.t.text);
    const double cx = q.x + q.w / 2, mid = q.y + (mode_ == 0 ? 12.5 : (mode_ == 1 ? 6.5 : 9.5));
    p.r.fill({cx - 15, mid - 0.5, 30, 1}, 0, ink.with(0.45 * ink.a));
    std::vector<Point> shape;
    for (int i = 0; i <= 24; ++i) {
      const double u = i / 24.0, bump = std::sin(u * 3.14159265358979323846);
      const double y = mode_ == 0 ? -6.5 * bump : (mode_ == 1 ? 6.5 * bump : -4.5 * std::sin(u * 6.283185307179586));
      shape.push_back({cx - 15 + 30 * u, mid + y});
    }
    p.r.polyline(shape.data(), shape.size(), ink, 1.6);
    p.label(cx, q.y + q.h - 5, text, 8.5, ink, true, Align::Center);
  }

 private:
  int mode_;
};

}  // namespace

// ---- Popover ----

LinkPopover::LinkPopover(EditorModel& model, int env, LinkChoice choice, int selected, double x, double y, Size window,
                         double now)
    : model_(model), env_(env), choice_(std::move(choice)), selected_(selected),
      before_(read_links(model.preset(), env)), last_tick_(now) {
  id = "popover";
  const bool tabs = choice_.targets.size() > 1;
  const double height = tabs ? 220 : 188;
  // Beside the pointer; flipped where it would leave the window.
  double left = x + 18, top = y - 40;
  if (left + kWidth > window.w - 6) left = x - 18 - kWidth;
  left = std::clamp(left, 6.0, std::max(6.0, window.w - 6 - kWidth));
  top = std::clamp(top, 6.0, std::max(6.0, window.h - 6 - height));
  bounds_ = {std::floor(left), std::floor(top), kWidth, height};

  const double bx = bounds_.x + 14;
  double row = bounds_.y + 32;
  if (tabs) {
    for (std::size_t i = 0; i < choice_.targets.size() && i < 3; ++i) {
      const int target = choice_.targets[i];
      Button& b = add<Button>(parameter_name(destination_of(model_.preset(), target).kind));
      b.lit = [this, target] { return selected_ == target; };
      b.label = [this, target, name = b.text] {
        return find_link(read_links(model_.preset(), env_), target) >= 0 ? name + " \xE2\x80\xA2" : name;
      };
      b.id = "popover.param" + std::to_string(i);
      b.set_bounds({bx + i * 79.0, row, 74, 24});
      params_.push_back(&b);
    }
    row += 32;
  }
  static constexpr const char* kModes[3] = {"UP", "DOWN", "CENTER"};
  static constexpr const char* kModeIds[3] = {"popover.up", "popover.down", "popover.center"};
  for (int i = 0; i < 3; ++i) {
    modes_[i] = &add<ModeButton>(kModes[i], i);
    modes_[i]->lit = [this, i] { return !full() && static_cast<int>(mode()) == i; };
    modes_[i]->id = kModeIds[i];
    modes_[i]->set_bounds({bx + i * 79.0, row, 74, 34});
  }
  strength_ = &add<Slider>();
  strength_->id = "popover.strength";
  strength_->name = "STRENGTH";
  // A square law: fine control over small amounts.
  strength_->norm = [this] {
    return std::sqrt(std::clamp(strength() / max_strength(destination().kind), 0.0f, 1.0f));
  };
  strength_->value = [this] { return strength_text(destination(), strength()); };
  strength_->set_bounds({bx, row + 54, 232, 16});
  const double foot = row + 108;
  remove_ = &add<Button>("REMOVE");
  remove_->id = "popover.remove";
  remove_->set_bounds({bx, foot, 74, 26});
  cancel_ = &add<Button>("CANCEL");
  cancel_->id = "popover.cancel";
  cancel_->set_bounds({bx + 79, foot, 74, 26});
  done_ = &add<Button>("DONE");
  done_->id = "popover.done";
  done_->lit = [] { return true; };
  done_->set_bounds({bx + 158, foot, 74, 26});
  refresh();
}

LinkPopover::Draft LinkPopover::draft(int target) const {
  const auto it = changed_.find(target);
  if (it != changed_.end()) return it->second;
  const int i = find_link(before_, target);
  if (i >= 0) return {link_mode(before_.routes[i]), std::fabs(before_.routes[i].amount)};
  return {LinkMode::Up, default_strength(destination_of(model_.preset(), target).kind)};
}

EnvLinks LinkPopover::working() const {
  EnvLinks links = before_;
  auto set = [&](int target) {
    const Draft d = draft(target);
    const RouteData route = make_route(env_, target, d.mode, d.strength);
    const int i = find_link(links, target);
    if (i >= 0) links.routes[i] = route;
    else if (links.count < kLinksPerEnvelope) links.routes[links.count++] = route;
  };
  for (const auto& [target, d] : changed_) set(target);
  // The selected parameter is previewed even before it is touched; one that was only looked
  // at is dropped again when another is selected.
  if (!changed_.count(selected_) && find_link(before_, selected_) < 0) set(selected_);
  return links;
}

bool LinkPopover::full() const { return find_link(working(), selected_) < 0; }

void LinkPopover::begin() {
  refresh();
  preview();
}

void LinkPopover::select(int target) {
  selected_ = target;
  refresh();
  preview();
}

void LinkPopover::set_mode(LinkMode mode) {
  Draft d = draft(selected_);
  d.mode = mode;
  changed_[selected_] = d;
  preview();
}

void LinkPopover::set_strength(float strength) {
  Draft d = draft(selected_);
  d.strength = std::clamp(strength, 0.0f, max_strength(destination().kind));
  changed_[selected_] = d;
  preview();
}

void LinkPopover::commit() {
  if (result_ != Result::Open) return;
  const EnvLinks links = working();
  preview();
  // A link from a switched-off envelope would do nothing.
  EnvShape e = read_env(model_.preset(), env_);
  if (!e.enabled && find_link(links, selected_) >= 0) {
    e.enabled = true;
    model_.send(Edit::of_env(env_, e));
  }
  result_ = Result::Done;
}

void LinkPopover::cancel() {
  if (result_ != Result::Open) return;
  model_.send(Edit::of_links(env_, before_));
  result_ = Result::Cancelled;
}

void LinkPopover::remove() {
  if (result_ != Result::Open) return;
  EnvLinks links = working();
  const int i = find_link(links, selected_);
  if (i >= 0) {
    for (int k = i; k + 1 < links.count; ++k) links.routes[k] = links.routes[k + 1];
    --links.count;
  }
  model_.send(Edit::of_links(env_, links));
  result_ = Result::Removed;
}

void LinkPopover::refresh() {
  const bool blocked = full();
  for (std::size_t i = 0; i < params_.size(); ++i) {
    const int target = choice_.targets[i];
    if (i < choice_.usable.size() && !choice_.usable[i]) params_[i]->action = {};
    else params_[i]->action = [this, target] { select(target); };
  }
  for (int i = 0; i < 3; ++i) {
    if (blocked) modes_[i]->action = {};
    else modes_[i]->action = [this, i] { set_mode(static_cast<LinkMode>(i)); };
  }
  if (blocked) strength_->set = {};
  else
    strength_->set = [this](double u) {
      set_strength(static_cast<float>(u * u) * max_strength(destination().kind));
    };
  if (find_link(before_, selected_) >= 0) remove_->action = [this] { remove(); };
  else remove_->action = {};
  cancel_->action = [this] { cancel(); };
  if (blocked) done_->action = {};
  else done_->action = [this] { commit(); };
}

std::string LinkPopover::range_text() const {
  const Draft d = draft(selected_);
  const Destination dest = destination();
  // What the link adds with the envelope at the bottom and at the top.
  const float low = d.mode == LinkMode::Center ? -0.5f * d.strength : 0.0f;
  const float high = d.mode == LinkMode::Center ? 0.5f * d.strength
                                                : (d.mode == LinkMode::Down ? -d.strength : d.strength);
  const char* arrow = "   to   ";
  if (dest.kind == DestKind::Level) {
    // The level with the envelope at the bottom and at the top, as a share of the knob's.
    const EnvLinks links = working();
    const int at = find_link(links, selected_);
    const RouteData route = at >= 0 ? links.routes[at] : make_route(env_, selected_, d.mode, d.strength);
    return format("level %.0f %%", 100.0 * level_endpoint(route, false)) + arrow +
           format("%.0f %%", 100.0 * level_endpoint(route, true));
  }
  if (dest.kind == DestKind::BandGain || dest.kind == DestKind::BandFreq || dest.kind == DestKind::BandQ) {
    const ModuleData* m = find_module(model_.preset().rack, dest.uid);
    if (!m) return {};
    const BandData& base = m->eq.band[dest.band];
    auto at = [&](float offset) {
      const BandData b = modulated_band(base, dest.kind == DestKind::BandGain ? offset : 0.0f,
                                        dest.kind == DestKind::BandFreq ? offset : 0.0f,
                                        dest.kind == DestKind::BandQ ? offset : 0.0f, m->eq.mod_gain_limit);
      if (dest.kind == DestKind::BandGain) return format("%+.1f dB", b.gain_db);
      if (dest.kind == DestKind::BandFreq) return hertz(b.freq);
      return format("Q %.2f", b.q);
    };
    return at(low) + arrow + at(high);
  }
  auto added = [&](float offset) {
    return std::string(offset < 0 ? "-" : "+") + strength_text(dest, std::fabs(offset));
  };
  return added(low) + arrow + added(high);
}

std::string LinkPopover::note() const {
  const std::string name = "ENV " + std::to_string(env_ + 1);
  if (full()) return name + " has " + std::to_string(kLinksPerEnvelope) + " links: remove one first";
  if (!read_env(model_.preset(), env_).enabled) return name + " is off: Done switches it on";
  return choice_.note;
}

bool LinkPopover::wheel(const WheelEvent& e) {
  if (!full()) {
    const float max = max_strength(destination().kind);
    const double u = std::sqrt(std::clamp(strength() / max, 0.0f, 1.0f)) + e.steps * (e.ctrl ? 0.005 : 0.025);
    set_strength(static_cast<float>(std::pow(std::clamp(u, 0.0, 1.0), 2.0)) * max);
  }
  return true;
}

void LinkPopover::tick(double now) {
  const double dt = std::clamp(now - last_tick_, 0.0, 0.1);
  last_tick_ = now;
  open_ = std::min(1.0, open_ + dt / kOpenSeconds);
  if (result_ == Result::Open) refresh();
}

void LinkPopover::paint(const Painter& p) {
  const Theme& t = p.t;
  const double u = 1.0 - open_, e = 1.0 - u * u * u;
  const Rect box{bounds_.x, bounds_.y + 8 * (1 - e), bounds_.w, bounds_.h};
  const Color accent = t.env(env_);
  for (int k = 5; k >= 1; --k)
    p.r.fill({box.x - k * 2.0, box.y - k * 2.0 + 5, box.w + k * 4.0, box.h + k * 4.0}, 14 + k * 2.0,
             rgb(0).with((t.light ? 0.020 : 0.060) * e));
  if (!p.draft) p.r.blur_region(box, 14, 14, Hash(0x9091).add(env_).add(selected_).add(box.x).add(box.y).value());
  p.r.fill(box, 14, mix(t.panel, t.text, 0.03).with((p.draft ? 0.98 : 0.92) * e));
  p.r.stroke(box, 14, accent.with(0.75 * e), 1.2);
  p.r.circle(box.x + 18, box.y + 17, 4, accent.with(e));
  p.label(box.x + 28, box.y + 21, "ENV " + std::to_string(env_ + 1) + "  >  " + choice_.name, 11,
          t.text.with(e), true);
  if (e < 0.5) return;  // the controls appear once the panel is nearly in place
  const double y = strength_->bounds().y;
  p.label(bounds_.x + bounds_.w / 2, y + 30, full() ? std::string() : range_text(), 10.5, t.text, false, Align::Center);
  p.label(bounds_.x + bounds_.w / 2, y + 45, note(), 9, full() ? t.tertiary : t.text_dim, false, Align::Center);
}

void LinkPopover::hash(Hash& h) const {
  h.add(env_).add(selected_).add(open_).add(strength()).add(mode()).add(full()).add(range_text()).add(note());
}

// ---- Bar ----

LinkBar::LinkBar(EditorModel& model, int env, Actions actions)
    : model_(model), env_(env), actions_(std::move(actions)) {
  id = "linkbar";
  for (int i = 0; i < kLinksPerEnvelope; ++i) {
    Button& chip = add<Button>("", [this, i] {
      const EnvLinks links = read_links(model_.preset(), env_);
      if (i >= links.count) return;
      const Rect& r = chips_[i]->bounds();
      actions_.edit(links.routes[i].target, r.x + r.w / 2, r.y + r.h + 46);
    });
    chip.label = [this, i] {
      const EnvLinks links = read_links(model_.preset(), env_);
      return i < links.count ? chip_name(model_.preset(), links.routes[i].target) : std::string();
    };
    chip.id = "linkbar.chip" + std::to_string(i);
    chips_[i] = &chip;
  }
  more_ = &add<Button>("MORE...", [this] {
    const Rect& r = more_->bounds();
    actions_.more(r.x + r.w / 2 - 80, r.y + r.h);
  });
  more_->id = "linkbar.more";
  cancel_ = &add<Button>("CANCEL", [this] {
    if (actions_.cancel) actions_.cancel();
  });
  cancel_->id = "linkbar.cancel";
  tick(0.0);
}

void LinkBar::on_layout() {
  const Rect& q = bounds_;
  for (int i = 0; i < kLinksPerEnvelope; ++i) chips_[i]->set_bounds({q.x + 240 + i * 108.0, q.y + 9, 104, 26});
  cancel_->set_bounds({q.x + q.w - 96, q.y + 9, 86, 26});
  more_->set_bounds({q.x + q.w - 190, q.y + 9, 86, 26});
}

void LinkBar::tick(double) {
  const int count = read_links(model_.preset(), env_).count;
  for (int i = 0; i < kLinksPerEnvelope; ++i) chips_[i]->visible = i < count;
  more_->visible = more_here_;
}

bool LinkBar::press(const MouseEvent& e) {
  if (e.button == MouseButton::Left && grip().contains(e.x, e.y)) {
    dragging_ = true;
    grab_x_ = e.x - bounds_.x;
    grab_y_ = e.y - bounds_.y;
  }
  return true;
}

void LinkBar::drag(const MouseEvent& e) {
  if (dragging_ && actions_.moved) actions_.moved(e.x - grab_x_, e.y - grab_y_);
}

void LinkBar::paint(const Painter& p) {
  const Theme& t = p.t;
  const Color accent = t.env(env_);
  p.r.fill(bounds_, 12, mix(t.panel, t.text, 0.04));
  p.r.stroke(bounds_, 12, accent.with(0.85), 1.4);
  // The grip: six dots, two columns of three.
  const Rect g = grip();
  for (int col = 0; col < 2; ++col)
    for (int row = 0; row < 3; ++row)
      p.r.circle(g.x + 4 + col * 6, g.y + 4 + row * 10, 1.4, accent.with(dragging_ ? 0.95 : 0.55));
  const std::string name = "ENV " + std::to_string(env_ + 1);
  p.label(bounds_.x + 30, bounds_.y + 19,
          name + (here_ ? ": CLICK A DESTINATION" : (more_here_ ? ": SEE MORE..." : ": OPEN THE SIGNAL PATH")),
          10.5, accent, true);
  const int count = read_links(model_.preset(), env_).count;
  p.label(bounds_.x + 30, bounds_.y + 34,
          format("%d of %d links  \xC2\xB7  Esc or LINK cancels", count, kLinksPerEnvelope), 9, t.text_dim);
}

void LinkBar::hash(Hash& h) const {
  h.add(env_).add(here_).add(more_here_).add(read_links(model_.preset(), env_).count);
  h.add(bounds_.x).add(bounds_.y).add(dragging_);
}

}  // namespace zaagbaker::ui
