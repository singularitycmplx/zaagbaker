#ifndef _USE_MATH_DEFINES
#define _USE_MATH_DEFINES
#endif

#include "ui/panels.h"
#include "ui/editor.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

#include "dsp.h"
#include "ui/modulation.h"
#include "ui/scroll.h"
#include "wavetables.h"

namespace zaagbaker::ui {
namespace {

template <typename... A>
std::string format(const char* fmt, A... a) {
  char buf[96];
  std::snprintf(buf, sizeof buf, fmt, a...);
  return buf;
}

// A button that does nothing yet: drawn disabled, lit if `lit` says so.
Button& dead_button(Component& parent, std::string text, std::function<bool()> lit = {}) {
  Button& b = parent.add<Button>(std::move(text));
  b.lit = std::move(lit);
  return b;
}

}  // namespace

void Panel::decorate(const Painter& p) const {
  if (!title_.empty()) p.label(bounds_.x + 16, bounds_.y + 23, title_, 12, p.t.text, true);
}

// ---- Envelope ----

namespace {
class EnvelopeLinkButton : public Button {
 public:
  EnvelopeLinkButton(EditorModel& model, int env) : model_(model), env_(env) {}
  void paint(const Painter& p) override {
    p.button_body(bounds_, state(), accent);
    const double x = bounds_.x + 7, y = bounds_.y + bounds_.h / 2 + 3.5;
    const Color color = state() == ButtonState::On ? p.t.on_primary : p.t.text;
    p.label(x, y, "LINK", 10, color, true);
    p.label(x + 30, y, "(" + std::to_string(count()) + ")", 10, color, false);
  }
  void hash(Hash& h) const override { Button::hash(h); h.add(count()); }

 private:
  int count() const { return read_links(model_.preset(), env_).count; }
  EditorModel& model_;
  int env_;
};

class EnvelopeDropdown : public Button {
 public:
  EnvelopeDropdown(bool grid, std::function<void()> action) : Button("", std::move(action)), grid_(grid) {}
  void paint(const Painter& p) override {
    p.button_body(bounds_, state(), accent);
    const double x = bounds_.x + 9, y = bounds_.y + bounds_.h / 2;
    const auto color = p.t.text;
    if (grid_) {
      p.r.stroke({x - 4, y - 4, 8, 8}, 0, color, 1);
      p.r.fill({x - 0.5, y - 4, 1, 8}, 0, color);
      p.r.fill({x - 4, y - 0.5, 8, 1}, 0, color);
    } else {
      const Point snap[] = {{x - 4, y - 4}, {x - 4, y + 1}, {x - 2, y + 4},
                            {x + 2, y + 4}, {x + 4, y + 1}, {x + 4, y - 4}};
      p.r.polyline(snap, 6, color, 1.25);
    }
    p.label(x + 8, y + 3, caption(), 8, color, true);
    const double end = bounds_.x + bounds_.w - 5;
    const Point arrow[] = {{end - 2, y - 1}, {end, y + 1}, {end + 2, y - 1}};
    p.r.polyline(arrow, 3, p.t.text_dim, 1);
  }
 private:
  bool grid_;
};

constexpr double kLengthLabel = 34, kSnapLabel = 28, kGridLabel = 27, kModeLabel = 32;
constexpr double kBeatsWidth = 38, kSnapWidth = 52, kGridWidth = 48;

// The override fader: four quarter-note bands, marked behind the thumb. The numbers sit on the
// quarter boundaries, so each one lines up with a divider.
}  // namespace

class OverrideFader : public Slider {
 public:
  std::function<std::string()> readout;  // the value, drawn on the bar's right end
  void paint(const Painter& p) override {
    Slider::paint(p);
    const Rect q = bounds_;
    const double cy = q.y + q.h / 2;
    const double left = q.x + inset, right = q.x + q.w - inset;
    if (readout)
      p.label(right, cy - 9, readout(), 9.5, p.t.text.with(0.75), false, Align::Right);
    for (int i = 1; i < 4; ++i) {
      const double x = left + (right - left) * i / 4.0;
      p.r.fill({x - 0.5, cy - 5, 1, 10}, 0, p.t.bg.with(0.7));
    }
    for (int i = 0; i < 4; ++i) {
      const double x = left + (right - left) * i / 4.0;
      p.label(x, cy + 13.5, std::to_string(i + 1), 7, p.t.text_dim, true, i == 0 ? Align::Left : Align::Center);
    }
  }
};

namespace {
}  // namespace

EnvelopeView::EnvelopeView(EditorModel& model, int env, Style style, std::string title)
    : model_(model), env_(env), style_(style), title_(std::move(title)) {
  id = "env." + std::to_string(env);
  editor_ = &add<EnvelopeEditor>(model_, env_);
  editor_->id = id + ".graph";
  on_ = &add<Button>("", std::function<void()>());
  on_->label = [this] {
    if (editor_->legacy()) return std::string("ADSR");
    return std::string(read_env(model_.preset(), env_).enabled ? "ON" : "OFF");
  };
  on_->lit = [this] { return !editor_->legacy() && read_env(model_.preset(), env_).enabled; };
  on_->action = [this] {
    if (editor_->legacy()) return;
    EnvShape e = read_env(model_.preset(), env_);
    e.enabled = !e.enabled;
    model_.send(Edit::of_env(env_, e));
  };
  on_->id = id + ".on";
  {
    snap_ = &add<EnvelopeDropdown>(false, [this] {
      const int current = snap_index(model_, env_);
      std::vector<MenuItem> items;
      const char* names[] = {"LINE", "OFF"};
      for (int i = 0; i < 2; ++i) {
        MenuItem item;
        item.label = names[i];
        item.checked = i == current;
        item.action = [this, i] { model_.choice(snap_key(env_)) = i; };
        items.push_back(std::move(item));
      }
      model_.open_menu(std::move(items), "SNAP", snap_->bounds().x,
                       snap_->bounds().y + snap_->bounds().h + 4);
    });
    snap_->label = [this] { return snap_index(model_, env_) ? "OFF" : "LINE"; };
    snap_->id = id + ".snap";
    beats_ = &add<Button>("", [this] {
      std::vector<MenuItem> items;
      for (int i = 1; i <= 4; ++i) {
        MenuItem item;
        item.label = std::to_string(i) + (i == 1 ? " BEAT" : " BEATS");
        item.checked = model_.preset().env[env_].beats == i;
        item.action = [this, i] { model_.send(Edit::of(EditKind::EnvelopeBeats, env_, 0, static_cast<float>(i))); };
        items.push_back(std::move(item));
      }
      model_.open_menu(std::move(items), "LENGTH", beats_->bounds().x, beats_->bounds().y + beats_->bounds().h + 4);
    });
    beats_->label = [this] { return format("%g BT", static_cast<double>(model_.preset().env[env_].beats)); };
    beats_->id = id + ".beats";
    meter_ = &add<EnvelopeDropdown>(true, [this] {
      const int current = meter_index(model_, env_);
      std::vector<MenuItem> items;
      for (int i = 0; i < kMeterCount; ++i) {
        MenuItem item;
        item.label = kMeterNames[i];
        item.checked = i == current;
        item.action = [this, i] { model_.choice(meter_key(env_)) = i + 2; };
        items.push_back(std::move(item));
      }
      model_.open_menu(std::move(items), "TIME SIGNATURE", meter_->bounds().x,
                       meter_->bounds().y + meter_->bounds().h + 4);
    });
    meter_->label = [this] { return std::string(kMeterNames[meter_index(model_, env_)]); };
    meter_->id = id + ".meter";
  }
  if (style_ == Style::Panel && !model_.preset().macro[env_]) {
    link_ = &add<EnvelopeLinkButton>(model_, env_);
    link_->action = [this] { model_.toggle_linking(env_); };
    link_->lit = [this] { return model_.linking() == env_; };
    link_->id = id + ".link";
    link_->while_linking = true;
  }
  if (style_ == Style::Panel) {
    playback_ = &add<Button>();
    playback_->id = id + ".playback";
    playback_->label = [this] {
      const char* names[] = {"ONCE", "BEAT", "LOOP"};
      return std::string(names[mod_playback_mode(model_.preset(), env_) - 1]);
    };
    playback_->action = [this] {
      std::vector<MenuItem> items;
      const char* names[] = {"One shot", "Retrigger every beat", "Loop"};
      for (int mode = 1; mode <= 3; ++mode) {
        MenuItem item;
        item.label = names[mode - 1];
        item.checked = mod_playback_mode(model_.preset(), env_) == mode;
        item.action = [this, mode] { model_.send(Edit::of(EditKind::MacroMode, env_, mode)); };
        items.push_back(std::move(item));
      }
      const Rect b = playback_->bounds();
      model_.open_menu(std::move(items), "PLAYBACK", b.x, b.y + b.h + 4);
    };
  }
}

void EnvelopeView::on_layout() {
  editor_->set_bounds(curve_area());
  if (playback_) playback_->visible = bottom_strip_ > 0;
  on_->set_bounds({bounds_.x + bounds_.w - 52, bounds_.y + 6, 40, 20});
  if (style_ == Style::Panel) {
    if (link_) link_->set_bounds({bounds_.x + bounds_.w - 118, bounds_.y + 6, 60, 20});
    if (bottom_strip_ > 0) {
      const double x = bounds_.x + 8, y = bounds_.y + bounds_.h - 26;
      if (playback_) playback_->set_bounds({bounds_.x + bounds_.w - 55, y - 24, 46, 20});
      beats_->set_bounds({x + kLengthLabel, y, kBeatsWidth, 20});
      snap_->set_bounds({beats_->bounds().x + beats_->bounds().w + 3 + kSnapLabel, y, kSnapWidth, 20});
      meter_->set_bounds({snap_->bounds().x + snap_->bounds().w + 3 + kGridLabel, y, kGridWidth, 20});
    } else {
      const double right = bounds_.x + bounds_.w, y = bounds_.y + 6;
      beats_->set_bounds({right - 276, y, kBeatsWidth, 20});
      snap_->set_bounds({right - 232, y, kSnapWidth, 20});
      meter_->set_bounds({right - 174, y, kGridWidth, 20});
    }
  } else {
    if (meter_) meter_->set_bounds({bounds_.x + bounds_.w - 160, bounds_.y + 6, kGridWidth, 20});
    snap_->set_bounds({bounds_.x + bounds_.w - 106, bounds_.y + 6, kSnapWidth, 20});
    beats_->set_bounds({bounds_.x + bounds_.w - 204, bounds_.y + 6, kBeatsWidth, 20});
  }
}

void EnvelopeView::scene(StaticScene& s) const {
  if (style_ == Style::Inset) {
    s.wells.push_back(bounds_);
    return;
  }
  const Rect c = curve_area();
  s.panels.push_back(bounds_);
  s.wells.push_back({c.x - 6, c.y - 6, c.w + 12, c.h + 12});
}

void EnvelopeView::decorate(const Painter& p) const {
  if (style_ == Style::Panel) {
    const bool has_grip = bottom_strip_ > 0;
    p.label(bounds_.x + (has_grip ? 22 : 14), bounds_.y + (has_grip ? 17 : 20), title_, 11,
            editor_->line_colour(p.t), true);
  }
}

void EnvelopeView::paint(const Painter& p) {
  const Patch& preset = model_.preset();
  // The classic page's oscillator envelopes say what they are linked to.
  const bool inset = style_ == Style::Inset;
  if (inset) {
    const bool linked = find_link(read_links(preset, env_), osc_level_target(env_)) >= 0;
    p.label(bounds_.x + 14, bounds_.y + 20,
            title_ + (linked ? "   LINKED > " : "   NOT LINKED > ") + osc_name(preset, env_) + " LEVEL", 9.5,
            editor_->line_colour(p.t), true);
  }
  if (bottom_strip_ > 0) {
    const auto group = [&](const Button* button, const char* title, double label_width) {
      if (!button) return;
      const Rect b = button->bounds();
      p.r.stroke({b.x - label_width, b.y, b.w + label_width, b.h}, 4, p.t.text.with(0.24), 1);
      p.label(b.x - label_width / 2, b.y + b.h / 2 + 2.5, title, 7, p.t.text_dim, true, Align::Center);
    };
    group(playback_, "MODE", kModeLabel);
    group(beats_, "LENGTH", kLengthLabel);
    group(snap_, "SNAP", kSnapLabel);
    group(meter_, "GRID", kGridLabel);
  }
}

// ---- Envelope override ----

namespace {
// Whether a smooth move of the fader restarts the oscillators. Shown under the override button.
class RestartCheckbox : public Component {
 public:
  explicit RestartCheckbox(EditorModel& model) : model_(model) {}
  bool interactive() const override { return true; }
  bool press(const MouseEvent& e) override {
    if (e.button != MouseButton::Left) return false;
    model_.set_envelope_override_restart(!model_.envelope_override_restart());
    return true;
  }
  void paint(const Painter& p) override {
    const bool on = model_.envelope_override_restart();
    const double label_width = p.r.text_width("RESTART OSC", {8.5, p.t.text, true, Align::Left});
    const double x = bounds_.x + (bounds_.w - 17 - label_width) / 2, y = bounds_.y + (bounds_.h - 12) / 2;
    p.r.fill({x, y, 12, 12}, 2, on ? p.t.primary : p.t.text_dim);
    if (on) {
      const Point tick[] = {{x + 2.5, y + 6}, {x + 5, y + 9}, {x + 10, y + 3}};
      p.r.polyline(tick, 3, p.t.on_primary, 1.5);
    }
    p.label(x + 17, bounds_.y + bounds_.h / 2 + 3, "RESTART OSC", 8.5, p.t.text, true);
  }
  void hash(Hash& h) const override { h.add(model_.envelope_override_restart()); }

 private:
  EditorModel& model_;
};
}  // namespace

EnvelopeOverrideBar::EnvelopeOverrideBar(EditorModel& model) : model_(model) {
  id = "env.override";
  toggle_ = &add<Button>();
  toggle_->id = "env.override.on";
  toggle_->label = [this] { return std::string("OVERRIDE"); };
  toggle_->lit = [this] { return model_.envelope_override(); };
  toggle_->action = [this] { model_.set_envelope_override(!model_.envelope_override()); };
  fader_ = &add<OverrideFader>();
  fader_->id = "env.override.slider";
  fader_->name = "";
  fader_->norm = [this] { return model_.envelope_override_beats() / kEnvelopeOverrideBeats; };
  fader_->readout = [this] { return format("%.2f BT", model_.envelope_override_beats()); };
  fader_->set = [this](double n) { model_.set_envelope_override_beats(n * kEnvelopeOverrideBeats); };
  restart_ = &add<RestartCheckbox>(model_);
  restart_->id = "env.override.restart";
}

void EnvelopeOverrideBar::on_layout() {
  const Rect b = bounds_;
  // The button and the checkbox share a column and a width, and the pair is centred on the fader.
  toggle_->set_bounds({b.x + 8, b.y + 6, 104, 24});
  restart_->set_bounds({b.x + 8, b.y + 36, 104, 16});
  fader_->set_bounds({b.x + 128, b.y + 12, b.w - 136, 34});
}

void EnvelopeOverrideBar::paint(const Painter& p) {
  p.r.fill({bounds_.x, bounds_.y, bounds_.w, 1}, 0, p.t.text.with(0.10));
}

// ---- Header ----

namespace {
// The site the subtitle links to.
constexpr const char* kSiteUrl = "https://singularitycmplx.com";

class LogoLink : public Component {
 public:
  explicit LogoLink(EditorModel& model) : model_(model) { id = "header.logo"; }
  bool interactive() const override { return true; }
  bool press(const MouseEvent& e) override {
    if (e.button != MouseButton::Left) return false;
    model_.open_about();
    return true;
  }
 private:
  EditorModel& model_;
};

// "BY SINGULARITY COMPLEX" under the logo. A click opens the site in the default browser.
class SiteLink : public Component {
 public:
  explicit SiteLink(EditorModel& model) : model_(model) { id = "header.site"; }
  bool interactive() const override { return true; }
  bool press(const MouseEvent& e) override {
    if (e.button != MouseButton::Left) return false;
    model_.open_url(kSiteUrl);
    return true;
  }
  void paint(const Painter& p) override {
    p.label(bounds_.x, bounds_.y + bounds_.h - 3, "BY SINGULARITY COMPLEX", 9, hovered_ ? p.t.primary : p.t.text_dim,
            true);
  }
  void hash(Hash& h) const override { h.add(hovered_); }

 private:
  EditorModel& model_;
};
}  // namespace

Header::Header(EditorModel& model) : model_(model) {
  add<LogoLink>(model);
  add<SiteLink>(model).visible = !model.classic();
  id = "header";
  auto button = [&](const char* key, const char* text, std::function<void()> action) {
    Button& b = add<Button>(text, std::move(action));
    b.id = std::string("header.") + key;
    return &b;
  };
  prev_ = button("prev", "", [&model] { model.step_preset(-1); });
  prev_->icon = "left";
  name_ = &add<Field>([&model] { return std::string(model.preset().name); });
  name_->id = "header.name";
  if (!zaagbaker::kEffectsBuild)
    name_->action = [this, &model] { model.open_preset_menu(name_->bounds()); };
  next_ = button("next", "", [&model] { model.step_preset(1); });
  next_->icon = "right";
  preset_actions_ = button("preset_actions", "", [this, &model] { model.open_preset_actions(preset_actions_->bounds()); });
  preset_actions_->icon = "hamburger";
  preset_actions_->while_linking = true;
  osc_tab_ = button("tab_osc", "OSCILLATORS", [&model] { model.show_page(Page::Oscillators); });
  osc_tab_->lit = [&model] { return model.page() == Page::Oscillators; };
  osc_tab_->while_linking = true;
  osc_tab_->visible = model.classic();
  signal_tab_ = button("tab_signal", model.classic() ? "WAVESHAPER" : "SIGNAL CHAIN",
                       [&model] { model.show_page(Page::Signal); });
  signal_tab_->lit = [&model] { return model.page() == Page::Signal; };
  signal_tab_->while_linking = true;
  signal_tab_->visible = model.classic();
  // The toolbar. None of it is wired up yet.
  auto tool = [&](const char* text, double width, std::function<bool()> lit = {}) {
    Button& b = dead_button(*this, text, std::move(lit));
    tools_.push_back({&b, width});
    return &b;
  };
  Button* ideal = tool("IDEAL NOTE", 104);
  ideal->id = "header.ideal_note";
  ideal->label = [&model] {
    const int note = model.preset().ideal_note;
    if (note < 0 || note > 127) return std::string("IDEAL NOTE");
    static const char* names[] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
    return std::string("IDEAL: ") + names[note % 12] + std::to_string(note / 12 - 1);
  };
  ideal->action = [&model] { model.set_ideal_note_mode(); };
  ideal->visible = !zaagbaker::kEffectsBuild;
  // A and B: the two presets. Clicking one makes it the active preset; the active one is lit.
  for (int slot = 0; slot < 2; ++slot) {
    Button& b = add<Button>(slot == 0 ? "A" : "B", [&model, slot] { model.select_ab(slot); });
    b.id = slot == 0 ? "header.ab.a" : "header.ab.b";
    b.lit = [&model, slot] { return model.ab_active() == slot; };
    tools_.push_back({&b, 28.0});
  }
  master_ = &add<Knob>();
  master_->id = "header.master";
  master_->name = "MASTER";
  master_->norm = [&model] { return model.master(); };
  master_->value = [&model] { return format("%+.1f dB", -24.0 + 30.0 * model.master()); };
  master_->set = [&model](double n) { model.set_master(n); };
  master_->pressed_value_overlay = true;
  master_->label_above = true;
  // The effects build has one preset and no pages to switch between, so none of these show.
  if (zaagbaker::kEffectsBuild)
    for (Button* b : {prev_, next_, osc_tab_, signal_tab_}) b->visible = false;
}

// The preset bar grows a little with the window; the tabs and master stay at the right edge.
void Header::on_layout() {
  const double W = bounds_.w;
  const double name_w = std::clamp(240.0 + std::floor((W - kWidth) / 3), 200.0, 380.0);
  prev_->set_bounds({180, 15, 28, 28});
  name_->set_bounds({212, 15, name_w, 28});
  next_->set_bounds({216 + name_w, 15, 28, 28});
  preset_actions_->set_bounds({248 + name_w, 15, 28, 28});
  double x = preset_actions_->bounds().x + preset_actions_->bounds().w + 4;
  for (const auto& [button, width] : tools_) {
    button->set_bounds({x, 15, width, 28});
    x += width + 4;
  }
  const double tabs_end = W - 72;
  const double tabs_w = std::max(0.0, std::min(300.0, tabs_end - x - 8));
  const double tab_w = std::floor((tabs_w - 4) / 2);
  osc_tab_->set_bounds({tabs_end - tabs_w, 16, tab_w, 28});
  signal_tab_->set_bounds({osc_tab_->bounds().x + tab_w + 4, 16, tabs_w - tab_w - 4, 28});
  master_->place(W - 36, 33, 14);
  if (Component* logo = find("header.logo")) logo->set_bounds({14, 4, 155, model_.classic() ? 63.0 : 55.0});
  if (Component* site = find("header.site")) site->set_bounds({14, 60, 200, 14});
}

void Header::decorate(const Painter& p) const {
  if (!model_.classic()) return;  // the standard header's wordmark is part of the baked page
  // The name in two lines, with a saw blade beside it, clear of the preset bar at x = 208.
  p.label(14, 30, "ZAAG", 24, p.t.text, true);
  p.label(14, 59, "MAKER.", 24, p.t.primary, true);
  const Point blade[] = {{105, 11}, {158, 11}, {158, 17}, {152, 30}, {146, 17}, {140, 30}, {134, 17},
                         {128, 30}, {122, 17}, {116, 30}, {110, 17}, {105, 30}, {105, 11}};
  p.r.polyline(blade, sizeof blade / sizeof blade[0], p.t.primary, 2);
}

// ---- Oscillators ----

namespace {

constexpr const char* kWaveNames[8] = {"SINE", "TRIANGLE", "SAW", "SQUARE", "SUB SINE / BLEND",
                                       "INIT SAW / BLEND", "ROUNDED SINE", "PULSE"};

// One cycle of what an oscillator plays; for a wavetable also the whole table.
class WaveView : public Component {
 public:
  WaveView(EditorModel& model, int osc, int accent, bool stack)
      : model_(model), osc_(osc), accent_(accent), stack_(stack) {}

  void scene(StaticScene& s) const override { s.wells.push_back(bounds_); }
  void decorate(const Painter& p) const override {
    if (!stack_) p.r.fill({bounds_.x + 6, bounds_.y + bounds_.h / 2 - 0.5, bounds_.w - 12, 1}, 0, p.t.grid);
  }
  void paint(const Painter& p) override {
    constexpr int kN = 192;
    const Oscillator& o = model_.preset().osc[osc_];
    const Color c = p.t.accent(accent_);
    // One sample of one cycle, from the same routine the synth uses for that kind.
    auto wave = [&](double position, double ph) {
      const double dt = 1.0 / kN;
      const double v = o.kind == OscKind::Wavetable ? dsp::wavetable_wave(o.wave, position, ph, dt)
                       : o.kind == OscKind::Blend   ? dsp::general_wave(o.wave, ph, dt, o.blend)
                                                    : dsp::osc_a_wave(o.wave, ph, dt, o.blend);
      return std::clamp(v, -1.0, 1.0);
    };
    const uint64_t version = Hash().add(o.kind).add(o.wave).add(o.blend).add(o.position).value();
    p.layer(layer, bounds_.grown(2), version, [&](Painter& into) {
      std::vector<Point> pts(kN + 1);
      if (!stack_) {
        const Rect view{bounds_.x + 6, bounds_.y + 6, bounds_.w - 12, bounds_.h - 12};
        for (int i = 0; i <= kN; ++i)
          pts[i] = {view.x + view.w * i / kN,
                    view.y + view.h * (0.5 - 0.45 * wave(o.position, (i % kN) / double(kN)))};
        const double mid = view.y + view.h / 2;
        into.curve(pts, c, 2.0, &mid);
        return;
      }
      // One cycle every eighth of the position range, with the current one lit.
      const Rect area{bounds_.x + 10, bounds_.y + 6, bounds_.w - 36, bounds_.h - 12};
      const double down = 40.0 / 86.0 * area.h, top = 18.0 / 86.0 * area.h, swing = 17.0 / 86.0 * area.h;
      auto frame = [&](double position, const Color& colour, double width) {
        for (int i = 0; i <= kN; ++i)
          pts[i] = {area.x + 16 * position + area.w * i / kN,
                    area.y + top + down * position - swing * wave(position, (i % kN) / double(kN))};
        into.r.polyline(pts.data(), pts.size(), colour, width);
      };
      for (int k = 0; k <= 8; ++k) frame(k / 8.0, into.t.text.with(0.16), 1.0);
      frame(std::clamp<double>(o.position, 0.0, 1.0), c, 2.0);
    });
  }
  void hash(Hash& h) const override {
    const Oscillator& o = model_.preset().osc[osc_];
    h.add(o.kind).add(o.wave).add(o.blend).add(o.position);
  }

 private:
  EditorModel& model_;
  int osc_, accent_;
  bool stack_;
};

// The outline of a sampler's file, with a draggable end marker.
class SampleView : public Component {
 public:
  SampleView(EditorModel& model, int osc, int accent) : model_(model), osc_(osc), accent_(accent) {}

  void scene(StaticScene& s) const override { s.wells.push_back(bounds_); }
  bool interactive() const override { return true; }
  bool press(const MouseEvent& e) override {
    if (e.button != MouseButton::Left) return false;
    const auto& sampler = model_.preset().osc[osc_].sampler;
    const auto& preview = model_.sample_preview(sampler.path);
    const double left = bounds_.x + 8, width = std::max(1.0, bounds_.w - 16);
    if (!preview.peaks.empty() && std::abs(e.x - (left + width * sampler.end)) <= 10) {
      dragging_ = true;
      drag(e);
      return true;
    }
    model_.open_sample_picker(osc_);
    return true;
  }
  void drag(const MouseEvent& e) override {
    if (!dragging_) return;
    const double left = bounds_.x + 8, width = std::max(1.0, bounds_.w - 16);
    model_.send(Edit::of(EditKind::Oscillator, osc_, kOscParamSampleEnd,
                         static_cast<float>(std::clamp((e.x - left) / width, 0.0, 1.0))));
  }
  void release(const MouseEvent&) override { dragging_ = false; }
  void cancel() override { dragging_ = false; Component::cancel(); }
  bool dragging() const override { return dragging_; }
  void paint(const Painter& p) override {
    const std::string path = model_.preset().osc[osc_].sampler.path;
    const SamplePreview& preview = model_.sample_preview(path);
    const double mid = bounds_.y + bounds_.h / 2;
    if (preview.peaks.empty()) {
      const bool broken = preview.status == SampleStatus::Missing || preview.status == SampleStatus::Unsupported;
      p.label(bounds_.x + bounds_.w / 2, mid + 4, broken ? "!" : "CLICK TO CHOOSE A WAV", broken ? 22 : 10,
              broken ? p.t.tertiary : p.t.text_dim, true, Align::Center);
      return;
    }
    const double left = bounds_.x + 8, width = bounds_.w - 16, half = bounds_.h / 2 - 8;
    const double step = width / preview.peaks.size();
    for (std::size_t i = 0; i < preview.peaks.size(); ++i) {
      const double top = mid - half * std::clamp<double>(preview.peaks[i].second, 0.0, 1.0);
      const double bottom = mid - half * std::clamp<double>(preview.peaks[i].first, -1.0, 0.0);
      p.r.fill({left + i * step, top, std::max(1.0, step - 0.5), std::max(1.0, bottom - top)}, 0,
               p.t.accent(accent_));
    }
    const double end = left + width * model_.preset().osc[osc_].sampler.end;
    p.r.fill({end, bounds_.y + 4, std::max(0.0, left + width - end), bounds_.h - 8}, 0, p.t.bg.with(0.65));
    p.r.fill({end - 1, bounds_.y + 4, 2, bounds_.h - 8}, 0, p.t.accent(accent_));
    p.r.fill({end - 4, bounds_.y + 4, 8, 4}, 1, p.t.accent(accent_));
    if (const LiveState* live = model_.live()) {
      const float pos = live->sample_pos[osc_].load(std::memory_order_relaxed);
      if (pos >= 0.0f && pos <= model_.preset().osc[osc_].sampler.end)
        p.r.fill({left + width * pos - 0.5, bounds_.y + 5, 1, bounds_.h - 10}, 0, p.t.text);
    }
  }
  void hash(Hash& h) const override {
    const std::string path = model_.preset().osc[osc_].sampler.path;
    const SamplePreview& preview = model_.sample_preview(path);
    h.add(path).add(preview.status).add(preview.seconds).add(preview.peaks.size())
        .add(model_.preset().osc[osc_].sampler.end);
  }
  void live_hash(Hash& h) const override {
    if (const LiveState* live = model_.live()) h.add(live->sample_pos[osc_].load(std::memory_order_relaxed));
  }
  void live_rects(std::vector<Rect>& rects) const override { rects.push_back(bounds_); }

 private:
  EditorModel& model_;
  int osc_, accent_;
  bool dragging_ = false;
};

// Dims a switched-off oscillator.
class DimShade : public Component {
 public:
  DimShade(EditorModel& model, int osc) : model_(model), osc_(osc) {}
  void paint(const Painter& p) override {
    if (!model_.preset().osc[osc_].enabled) p.r.fill(bounds_, kPanelCorner - 1, p.t.bg.with(0.55));
  }
  void hash(Hash& h) const override { h.add(model_.preset().osc[osc_].enabled); }

 private:
  EditorModel& model_;
  int osc_;
};

// A button that opens a list of choices: an arrow at its right says so.
class DropButton : public Button {
 public:
  void paint(const Painter& p) override {
    Button::paint(p);
    const double x = bounds_.x + bounds_.w - 13, y = bounds_.y + bounds_.h / 2;
    const Point arrow[] = {{x - 4, y - 2}, {x, y + 2}, {x + 4, y - 2}};
    p.r.polyline(arrow, 3, hovered_ ? p.t.text : p.t.text_dim, 1.5);
  }
};

// "C4" for MIDI note 60, as the keyboard counts.
std::string note_name(int note) {
  static constexpr const char* kNames[12] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
  return kNames[note % 12] + std::to_string(note / 12 - 1);
}

constexpr const char* kRouteNames[2] = {"CHAIN", "MASTER"};
constexpr const char* kTriggerNames[3] = {"NOTE", "NOTE+", "BEAT"};
constexpr const char* kPitchNames[2] = {"ORIG", "KEY"};

}  // namespace

OscPanel::OscPanel(EditorModel& model, int osc, bool compact) : model_(model), osc_(osc) {
  static constexpr int kAccent[3] = {1, 2, 0};
  accent_ = kAccent[osc % 3];
  kind_ = model.preset().osc[osc].kind;
  // Only the first slots have an envelope of their own to show beside their oscillator.
  compact_ = compact || osc >= kOscEnvs || !is_synth_kind(kind_);
  id = "osc" + std::to_string(osc);
  auto o = [&model, osc]() -> const Oscillator& { return model.preset().osc[osc]; };
  on_ = &dead_button(*this, "", [o] { return o().enabled; });
  on_->label = [o] { return std::string(o().enabled ? "ON" : "OFF"); };
  on_->accent = accent_;
  auto set_osc = [&model, osc](int param, float value) { model.send(Edit::of(EditKind::Oscillator, osc, param, value)); };
  on_->id = id + ".on";
  on_->action = [o, set_osc] { set_osc(kOscParamOn, !o().enabled); };
  remove_ = &add<Button>("", [this] { open_delete_menu(); });
  remove_->icon = "close";
  remove_->id = id + ".remove";
  if (kind_ != OscKind::Sampler) {
    settings_ = &add<Button>();
    settings_->id = id + ".settings";
    settings_->icon = "gear";
    settings_->action = [this] {
      std::vector<MenuItem> items;
      for (int mode = 0; mode < 2; ++mode) {
        MenuItem item;
        item.label = mode ? "Phase: Sync" : "Phase: Free";
        item.checked = model_.preset().osc[osc_].phase_sync == (mode != 0);
        item.action = [this, mode] { model_.send(Edit::of(EditKind::OscPlayback, osc_, 0, mode)); };
        items.push_back(std::move(item));
      }
      const char* names[] = {"Retrigger: Note", "Retrigger: 1", "Retrigger: Beat"};
      for (int mode = 0; mode < 3; ++mode) {
        MenuItem item;
        item.label = names[mode];
        item.separator = mode == 0;
        item.checked = model_.preset().osc[osc_].retrigger_mode == mode;
        item.action = [this, mode] { model_.send(Edit::of(EditKind::OscPlayback, osc_, 1, mode)); };
        items.push_back(std::move(item));
      }
      const Rect b = settings_->bounds();
      model_.open_menu(std::move(items), "OSCILLATOR SETTINGS", b.x, b.y + b.h);
    };
  }

  if (kind_ == OscKind::Sampler) {
    build_sampler();
  } else {
    if (kind_ != OscKind::Wavetable) view_ = &add<WaveView>(model, osc, accent_, false);
    if (kind_ != OscKind::Wavetable) {
      Button& b = add<DropButton>();
      b.accent = accent_;
      b.id = id + ".wave";
      b.label = [o] { return std::string(kWaveNames[std::clamp(o().wave, 0, 7)]); };
      Button* wave = &b;
      b.action = [this, o, wave] {
        std::vector<MenuItem> items;
        for (int i = 0; i < 8; ++i) {
          MenuItem item;
          item.label = kWaveNames[i];
          item.checked = o().wave == i;
          item.action = [this, i] { model_.send(Edit::of(EditKind::Oscillator, osc_, kOscParamWave, i)); };
          items.push_back(std::move(item));
        }
        model_.open_menu(std::move(items), "WAVEFORM", wave->bounds().x, wave->bounds().y + wave->bounds().h);
      };
      waves_.push_back(&b);
    } else {
      table_prev_ = &dead_button(*this, "");
      table_prev_->icon = "left";
      table_prev_->id = id + ".table.prev";
      table_prev_->action = [o, set_osc] { set_osc(kOscParamWave, std::max(0, o().wave - 1)); };
      table_ = &add<Field>([o] { return format("TABLE %d / %d", o().wave + 1, kWavetableCount); });
      table_next_ = &dead_button(*this, "");
      table_next_->icon = "right";
      table_next_->id = id + ".table.next";
      table_next_->action = [o, set_osc] { set_osc(kOscParamWave, std::min(kWavetableCount - 1, o().wave + 1)); };
      stack_ = &add<WaveView>(model, osc, accent_, true);
    }

    // The kind's own setting: a sub's high cut (log scale), a blend, a wavetable's position.
    slider_ = &add<Slider>();
    slider_->accent = accent_;
    const int param = kind_ == OscKind::Sub     ? kOscParamHighCut
                      : kind_ == OscKind::Blend ? kOscParamBlend
                                                : kOscParamPosition;
    if (kind_ == OscKind::Sub) {
      slider_->name = "SUB HIGH CUT";
      slider_->norm = [o] { return std::log(std::clamp<double>(o().lowpass_hz, 20.0, 20000.0) / 20.0) / std::log(1000.0); };
      slider_->value = [o] { return format("%.0f Hz", std::clamp<double>(o().lowpass_hz, 20.0, 20000.0)); };
    } else if (kind_ == OscKind::Blend) {
      // Greyed out for a wave with no blend, where it reads and is kept at 0.
      slider_->usable = [o] { return wave_uses_blend(o()); };
      slider_->name = "BLEND";
      slider_->norm = [o] { return wave_uses_blend(o()) ? static_cast<double>(o().blend) : 0.0; };
      slider_->value = [o] { return format("%.3f", wave_uses_blend(o()) ? o().blend : 0.0f); };
    } else {
      slider_->name = "WT POSITION";
      slider_->norm = [o] { return static_cast<double>(o().position); };
      slider_->value = [o] { return format("%.3f", o().position); };
    }
    slider_->id = id + ".slider";
    slider_->set = [set_osc, param](double n) {
      set_osc(param, static_cast<float>(param == kOscParamHighCut ? 20.0 * std::pow(1000.0, n) : n));
    };
  }

  auto knob = [&](int k, const char* name, std::function<double()> norm, std::function<std::string()> value) {
    Knob& knob = add<Knob>();
    knob.name = name;
    knob.norm = std::move(norm);
    knob.value = std::move(value);
    knob.accent = accent_;
    knob.id = id + ".knob." + std::to_string(k);
    knob.set = [set_osc, k](double n) {
      const double values[] = {std::round(n * 6.0 - 3.0), std::round(n * 24.0 - 12.0), n * 200.0 - 100.0, n * 360.0, n};
      set_osc(kOscParamOctave + k, static_cast<float>(values[k]));
    };
    knobs_[k] = &knob;
  };
  knob(0, "OCTAVE", [o] { return (o().octave + 3.0) / 6.0; }, [o] { return format("%.0f", o().octave); });
  knob(1, "SEMI", [o] { return (o().semi + 12.0) / 24.0; }, [o] { return format("%.0f st", o().semi); });
  knob(2, "FINE", [o] { return (o().fine + 100.0) / 200.0; }, [o] { return format("%.0f ct", o().fine); });
  if (kind_ != OscKind::Sampler)
    knob(3, "PHASE", [o] { return o().phase_deg / 360.0; }, [o] { return format("%.0f deg", o().phase_deg); });
  knob(4, "LEVEL", [o] { return static_cast<double>(o().level); }, [o] { return format("%.3f", o().level); });
  knobs_[4]->id = id + ".level";
  auto target_for = [&model, osc, o](Component* control, int param, std::vector<LinkTarget>& out) {
    const Rect& b = control->bounds();
    LinkTarget t;
    t.at = {b.x + b.w / 2, b.y + b.h / 2};
    t.radius = std::min(b.w, b.h) / 2;
    const int target = osc_target(osc, param);
    t.name = destination_name(model.preset(), target);
    t.params = {target}; t.usable = {true};
    if (!o().enabled) t.note = "this oscillator is off";
    out.push_back(std::move(t));
  };
  for (int k = 0; k < 4; ++k)
    if (knobs_[k])
      knobs_[k]->targets = [target_for, control = knobs_[k], k](std::vector<LinkTarget>& out) {
        target_for(control, OscOctave + k, out);
      };
  if (slider_) {
    const int param = kind_ == OscKind::Sub ? OscHighCut : kind_ == OscKind::Blend ? OscBlend : OscPosition;
    slider_->targets = [target_for, control = slider_, param](std::vector<LinkTarget>& out) {
      target_for(control, param, out);
    };
    slider_->linked = [&model, osc, param] { return links_to(model.preset(), osc_target(osc, param)); };
  }
  for (int k = 0; k < 5; ++k) {
    if (!knobs_[k]) continue;
    const int param = k == 4 ? OscLevel : OscOctave + k;
    knobs_[k]->linked = [&model, osc, param] { return links_to(model.preset(), osc_target(osc, param)); };
  }
  // Where an oscillator's setting is right now: the setting plus what moves it, in its own units.
  auto offset_for = [&model, osc, o](int param, double* offset) {
    float env[kModSources];
    const int target = osc_target(osc, param);
    if (!o().enabled || !moving_now(model.preset(), model.live(), target, env)) return false;
    *offset = mod_amount(model.preset(), env, target) * kOscTargetInfo[param].mod_scale;
    return true;
  };
  for (int k = 0; k < 4; ++k) {
    if (!knobs_[k]) continue;
    knobs_[k]->modulated = [offset_for, o, k](double* now) {
      double d = 0.0;
      if (!offset_for(OscOctave + k, &d)) return false;
      const double at[] = {(o().octave + d + 3.0) / 6.0, (o().semi + d + 12.0) / 24.0, (o().fine + d + 100.0) / 200.0,
                           (o().phase_deg + d) / 360.0};
      // The phase goes round; the others stop at their ends.
      *now = k == 3 ? at[k] - std::floor(at[k]) : std::clamp(at[k], 0.0, 1.0);
      return true;
    };
  }
  if (slider_) {
    const OscKind kind = kind_;
    slider_->modulated = [offset_for, o, kind](double* now) {
      double d = 0.0;
      const int param = kind == OscKind::Sub ? OscHighCut : kind == OscKind::Blend ? OscBlend : OscPosition;
      if (!offset_for(param, &d)) return false;
      if (param == OscHighCut) {
        const double hz = std::clamp(o().lowpass_hz * std::exp2(d), 20.0, 20000.0);
        *now = std::log(hz / 20.0) / std::log(1000.0);
      } else {
        *now = std::clamp((param == OscBlend ? o().blend : o().position) + d, 0.0, 1.0);
      }
      return true;
    };
  }
  // The level: macros add to the setting, and while a note is held the envelopes scale it.
  knobs_[4]->modulated = [&model, o, osc](double* now) {
    const LiveState* live = model.live();
    if (!live || !o().enabled) return false;
    const Patch& p = model.preset();
    const int target = osc_level_target(osc);
    const bool held = live->note_held.load(std::memory_order_relaxed);
    float env[kModSources];
    const bool moving = moving_now(p, live, target, env);
    if (!moving && !(held && o().legacy_adsr && o().env_enabled)) return false;
    double level = o().level;
    for (int r = 0; moving && r < p.route_count; ++r) {
      const RouteData& route = p.routes[r];
      if (route.target == target && p.macro[route.source]) level += route_offset(p, route, env[route.source]);
    }
    const double gain = held ? live->osc_env_gain[osc].load(std::memory_order_relaxed) : 1.0;
    *now = std::clamp(level, 0.0, 1.0) * gain;
    return true;
  };
  knobs_[4]->targets = [&model, o, osc, knob = knobs_[4]](std::vector<LinkTarget>& out) {
    const Rect& b = knob->bounds();
    LinkTarget t;
    t.at = {b.x + b.w / 2, b.y + b.h / 2};
    t.radius = b.w / 2;
    t.name = destination_name(model.preset(), osc_level_target(osc));
    t.params = {osc_level_target(osc)};
    t.usable = {true};
    if (!o().enabled) t.note = "this oscillator is off";
    out.push_back(std::move(t));
  };

  if (!compact_)
    env_ = &add<EnvelopeView>(model, osc, EnvelopeView::Style::Inset, "ENV " + std::to_string(osc + 1));
  shade_ = &add<DimShade>(model, osc);
}

void OscPanel::build_sampler() {
  EditorModel& model = model_;
  const int osc = osc_;
  auto o = [&model, osc]() -> const Oscillator& { return model.preset().osc[osc]; };
  auto set_osc = [&model, osc](int param, float value) { model.send(Edit::of(EditKind::Oscillator, osc, param, value)); };
  view_ = &add<SampleView>(model, osc, accent_);
  view_->id = id + ".sample.view";
  file_ = &add<Field>([this, o] {
    const std::string path = o().sampler.path;
    if (path.empty()) return std::string("CHOOSE SAMPLE");
    // The file's name, cut to the box.
    std::string name = path.substr(path.find_last_of('/') + 1);
    const auto most = static_cast<std::size_t>(std::max(4.0, (file_->bounds().w - 44) / 8.0));
    if (name.size() > most) {
      std::size_t to = most - 3;
      while (to > 0 && (static_cast<unsigned char>(name[to]) & 0xC0) == 0x80) --to;
      name = name.substr(0, to) + "...";
    }
    return name;
  });
  file_->id = id + ".sample";
  file_->action = [&model, osc] { model.open_sample_picker(osc); };
  auto choice = [&](const char* key, std::function<std::string()> label) {
    Button& b = add<Button>();
    b.accent = accent_;
    b.id = id + "." + key;
    b.label = std::move(label);
    return &b;
  };
  route_ = choice("route", [o] { return std::string(kRouteNames[std::clamp(o().sampler.route, 0, 1)]); });
  route_->action = [o, set_osc] { set_osc(kOscParamRoute, (o().sampler.route + 1) % 2); };
  trigger_ = choice("trigger", [o] { return std::string(kTriggerNames[std::clamp(o().sampler.trigger, 0, 2)]); });
  trigger_->action = [o, set_osc] { set_osc(kOscParamTrigger, (o().sampler.trigger + 1) % 3); };
  pitch_ = choice("pitch", [o] { return std::string(kPitchNames[std::clamp(o().sampler.pitch, 0, 1)]); });
  pitch_->action = [o, set_osc] { set_osc(kOscParamPitch, (o().sampler.pitch + 1) % 2); };
  root_ = &add<Button>();
  root_->label = [o] { return note_name(o().sampler.root); };
  root_->id = id + ".root";
  // The root note from a list: an octave unfolds into its notes.
  root_->action = [this, &model, o, set_osc] {
    std::vector<MenuItem> octaves;
    for (int first = 0; first < 128; first += 12) {
      MenuItem octave;
      octave.label = "Octave " + std::to_string(first / 12 - 1);
      octave.folder = true;
      for (int note = first; note < std::min(128, first + 12); ++note) {
        MenuItem item;
        item.label = note_name(note);
        item.checked = note == o().sampler.root;
        octave.checked = octave.checked || item.checked;
        item.action = [set_osc, note] { set_osc(kOscParamRoot, static_cast<float>(note)); };
        octave.children.push_back(std::move(item));
      }
      octaves.push_back(std::move(octave));
    }
    model.open_menu(std::move(octaves), "ROOT NOTE", root_->bounds().x, root_->bounds().y + root_->bounds().h);
  };
}

void OscPanel::open_choices(Button& from, const char* title, std::vector<std::string> names, int param, int current) {
  std::vector<MenuItem> items;
  EditorModel& model = model_;
  const int osc = osc_;
  for (std::size_t i = 0; i < names.size(); ++i) {
    MenuItem item;
    item.label = names[i];
    item.checked = static_cast<int>(i) == current;
    item.action = [&model, osc, param, i] {
      model.send(Edit::of(EditKind::Oscillator, osc, param, static_cast<float>(i)));
    };
    items.push_back(std::move(item));
  }
  model_.open_menu(std::move(items), title, from.bounds().x, from.bounds().y + from.bounds().h);
}

// Deleting loses the oscillator's settings and links, so it asks first.
void OscPanel::open_delete_menu() {
  EditorModel& model = model_;
  const int osc = osc_;
  MenuItem remove;
  remove.label = "Delete " + osc_name(model.preset(), osc);
  remove.danger = true;
  remove.action = [&model, osc] { model.send(Edit::remove_osc(osc)); };
  MenuItem keep;
  keep.label = "Keep it";
  model.open_menu({remove, keep}, "DELETE OSCILLATOR", remove_->bounds().x,
                  remove_->bounds().y + remove_->bounds().h + 4);
}

std::string OscPanel::sample_status() const {
  const std::string path = model_.preset().osc[osc_].sampler.path;
  const SamplePreview& preview = model_.sample_preview(path);
  switch (preview.status) {
    case SampleStatus::Unset: return "NO SAMPLE CHOSEN";
    case SampleStatus::Missing: return "FILE MISSING FROM SAMPLE FOLDER";
    case SampleStatus::Unsupported: return "UNSUPPORTED FILE";
    default: return format("%.2f s  %s", preview.seconds, preview.channels > 1 ? "STEREO" : "MONO");
  }
}

void OscPanel::paint(const Painter& p) {
  const Rect& q = bounds_;
  if (kind_ == OscKind::Sampler) {
    const std::string path = model_.preset().osc[osc_].sampler.path;
    const SampleStatus status = model_.sample_preview(path).status;
    const bool broken = status == SampleStatus::Missing || status == SampleStatus::Unsupported;
    p.label(q.x + q.w / 2, q.y + 194, sample_status(), 9, broken ? p.t.tertiary : p.t.text_dim, true, Align::Center);
    p.label(route_->bounds().x + route_->bounds().w / 2, route_->bounds().y - 5, "OUTPUT", 8, p.t.text, true, Align::Center);
    p.label(trigger_->bounds().x + trigger_->bounds().w / 2, trigger_->bounds().y - 5, "TRIGGER", 8, p.t.text, true, Align::Center);
    p.label(pitch_->bounds().x + pitch_->bounds().w / 2, pitch_->bounds().y - 5, "PITCH", 8, p.t.text, true, Align::Center);
  }
}

void OscPanel::hash(Hash& h) const {
  h.add(osc_name(model_.preset(), osc_));
  if (kind_ == OscKind::Sampler) h.add(sample_status()).add(model_.preset().osc[osc_].sampler.pitch);
}

void OscPanel::layout_sampler() {
  const Rect& p = bounds_;
  view_->set_bounds({p.x + 16, p.y + 56, p.w - 32, 84});
  file_->set_bounds({p.x + 16, p.y + 150, p.w - 32, 28});
  Button* choices[3] = {route_, trigger_, pitch_};
  const double gap = 6, cell = (p.w - 32 - 2 * gap) / 3;
  for (int i = 0; i < 3; ++i) choices[i]->set_bounds({p.x + 16 + i * (cell + gap), p.y + 214, cell, 24});
  root_->set_bounds({view_->bounds().x + view_->bounds().w - 48, view_->bounds().y + view_->bounds().h - 26, 40, 20});
  // One row of four: octave, semitone, fine, level (a sampler has no phase).
  const double slot = std::floor((p.w - 32) / 4);
  const int row[4] = {0, 1, 2, 4};
  for (int i = 0; i < 4; ++i) {
    knobs_[row[i]]->pill_min = slot - 2;
    knobs_[row[i]]->place(p.x + 16 + slot * (i + 0.5), p.y + 260, 14);
  }
}

void OscPanel::layout_compact() {
  const Rect& p = bounds_;
  if (kind_ == OscKind::Sampler) {
    layout_sampler();
  } else {
    if (view_) view_->set_bounds({p.x + 16, p.y + 56, p.w - 32, 84});
    const double top = p.y + 152, half = std::floor((p.w - 40) / 2);
    // Two to a row; the two long names have a row each.
    static constexpr int kRow[8] = {0, 0, 1, 1, 2, 3, 4, 4};
    static constexpr int kColumn[8] = {0, 1, 0, 1, -1, -1, 0, 1};
    if (waves_.size() == 1) waves_[0]->set_bounds({p.x + 16, top, p.w - 32, 26});
    else for (std::size_t i = 0; i < waves_.size(); ++i) {
      const bool whole = kColumn[i] < 0;
      waves_[i]->set_bounds({p.x + 16 + (whole ? 0 : kColumn[i] * (half + 8)), top + kRow[i] * 30.0,
                             whole ? p.w - 32 : half, 26});
    }
    if (table_) {
      table_prev_->set_bounds({p.x + 16, top, 28, 26});
      table_->set_bounds({p.x + 52, top, p.w - 104, 26});
      table_next_->set_bounds({p.x + p.w - 44, top, 28, 26});
      stack_->set_bounds({p.x + 16, p.y + 56, p.w - 32, 84});
    }
    if (slider_) slider_->set_bounds({p.x + 16, p.y + 206, p.w - 32, 16});
    // All five in one row; each value box takes an equal share of the card's width.
    const double slot = std::floor((p.w - 32) / 5);
    for (int k = 0; k < 5; ++k) {
      if (!knobs_[k]) continue;
      knobs_[k]->pill_min = slot - 2;
      knobs_[k]->place(p.x + 16 + slot * (k + 0.5), p.y + 260, 14);
    }
  }
  shade_->set_bounds({p.x + 1, p.y + 54, p.w - 2, p.h - 82});
}

void OscPanel::on_layout() {
  const Rect& p = bounds_;
  if (settings_) settings_->set_bounds({p.x + p.w - 120, p.y + 14, 28, 24});
  on_->set_bounds({p.x + p.w - 88, p.y + 14, 40, 24});
  remove_->set_bounds({p.x + p.w - 42, p.y + 14, 28, 24});
  if (compact_) {
    layout_compact();
    return;
  }
  // Taller than the least it needs, the preview and the envelope share the room.
  shift_ = std::floor(std::max(0.0, p.h - 530) * 0.4);
  const double top = p.y + shift_;
  if (view_) view_->set_bounds({p.x + 16, p.y + 56, p.w - 32, 80 + shift_});
  const double bw = std::floor((p.w - 40) / 2);
  if (waves_.size() == 1) waves_[0]->set_bounds({p.x + 16, top + 146, p.w - 32, 24});
  else for (std::size_t i = 0; i < waves_.size(); ++i)
    waves_[i]->set_bounds({p.x + 16 + (i % 2) * (bw + 8), top + 146 + (i / 2) * 28.0, bw, 24});
  if (table_) {
    table_prev_->set_bounds({p.x + 16, top + 146, 28, 24});
    table_->set_bounds({p.x + 52, top + 146, p.w - 104, 24});
    table_next_->set_bounds({p.x + p.w - 44, top + 146, 28, 24});
    stack_->set_bounds({p.x + 16, p.y + 56, p.w - 32, 80 + shift_});
  }
  slider_->set_bounds({p.x + 16, top + 198, p.w - 32, 16});
  const double ky = top + 248, slot = std::floor((p.w - 32) / 5);
  for (int k = 0; k < 5; ++k) {
    knobs_[k]->pill_min = slot - 2;
    knobs_[k]->place(p.x + 16 + slot * (k + 0.5), ky, 14);
  }
  env_->set_bounds({p.x + 12, top + 306, p.w - 24, p.h - 314 - shift_});
  shade_->set_bounds({p.x + 1, p.y + 54, p.w - 2, p.h - 55});
}

void OscPanel::scene(StaticScene& s) const { s.panels.push_back(bounds_); }

void OscPanel::decorate(const Painter& p) const {
  const Rect& q = bounds_;
  p.r.fill({q.x + 16, q.y + 15, 4, 17}, 2, p.t.accent(accent_));
  p.label(q.x + 28, q.y + 29, osc_name(model_.preset(), osc_), 15, p.t.text, true);
  p.label(q.x + 16, q.y + 46, std::string("TYPE: ") + osc_type_name(kind_), 9, p.t.text_dim, true);
}

// ---- Settings drawer ----

namespace {

// A built-in theme: its colours and name.
class ThemeChip : public Button {
 public:
  explicit ThemeChip(int index) : Button(builtin_themes()[index].name), index_(index) {}
  void paint(const Painter& p) override {
    const Rect& q = bounds_;
    p.button_body(q, is_lit() ? ButtonState::OffOn : (hovered_ ? ButtonState::Hover : ButtonState::Normal), 0);
    const ThemeSpec& spec = builtin_themes()[index_].spec;
    const Theme sample = derive_theme(spec);
    const Rect swatch{q.x + 8, q.y + 8, 46, q.h - 16};
    p.r.fill(swatch, swatch.h / 2, spec.background);
    for (int i = 0; i < 3; ++i) p.r.circle(q.x + 18 + i * 13, q.y + q.h / 2, 4.5, sample.accent(i));
    p.r.stroke(swatch, swatch.h / 2, p.t.text.with(0.25), 1);
    p.label(q.x + 62, q.y + q.h / 2 + 4, text, 11, p.t.text, true);
  }

 private:
  int index_;
};

// A colour slot: its colour, name and value.
class Swatch : public Button {
 public:
  Swatch(const char* name, const ThemeEditor& theme, int slot) : Button(name), theme_(theme), slot_(slot) {}
  void paint(const Painter& p) override {
    const Rect& q = bounds_;
    p.button_body(q, is_lit() ? ButtonState::OffOn : (hovered_ ? ButtonState::Hover : ButtonState::Normal), 0);
    const double cy = q.y + q.h / 2;
    p.r.circle(q.x + 19, cy, 10, p.t.text.with(0.55));
    p.r.circle(q.x + 19, cy, 8.5, theme_.slot_color(slot_));
    p.label(q.x + 38, cy + 4, text, 10.5, p.t.text, true);
    p.label(q.x + q.w - 12, cy + 4, to_hex(theme_.slot_color(slot_)), 10.5, p.t.text_dim, false, Align::Right);
  }
  void hash(Hash& h) const override {
    Button::hash(h);
    const Color c = theme_.slot_color(slot_);
    h.add(c.r).add(c.g).add(c.b);
  }

 private:
  const ThemeEditor& theme_;
  int slot_;
};

void marker(const Painter& p, double x, double y, double radius, const Color& c) {
  p.r.circle(x, y, radius, c);
  p.r.arc(x, y, radius, 0, 2 * M_PI, rgb(0).with(0.55), 3.5);
  p.r.arc(x, y, radius, 0, 2 * M_PI, rgb(0xFFFFFF), 1.8);
}

// Saturation to the right, brightness upwards; or, as a strip, the hue.
class ColourPicker : public Component {
 public:
  ColourPicker(DrawerLinks& links, bool hue) : links_(links), hue_(hue) {}
  bool interactive() const override { return true; }
  bool hit(double x, double y) const override { return bounds_.grown(4).contains(x, y); }
  bool press(const MouseEvent& e) override {
    if (e.button != MouseButton::Left) return false;
    held_ = true;
    drag(e);
    return true;
  }
  void drag(const MouseEvent& e) override {
    if (!held_) return;
    if (hue_) links_.theme->set_hue((e.x - bounds_.x) / bounds_.w);
    else links_.theme->set_sv((e.x - bounds_.x) / bounds_.w, 1.0 - (e.y - bounds_.y) / bounds_.h);
    links_.changed(false);  // live preview; saved on release
  }
  void release(const MouseEvent&) override {
    if (held_) links_.changed(true);
    held_ = false;
  }
  void cancel() override { held_ = hovered_ = false; }
  void paint(const Painter& p) override {
    const Hsv& hsv = links_.theme->picker();
    const Rect& q = bounds_;
    if (hue_) {
      Image strip(180, 1);
      for (int x = 0; x < strip.w; ++x) strip.row(0)[x] = premultiplied(from_hsv({(x + 0.5) / strip.w, 0.9, 1.0}));
      p.r.image_scaled(strip, q, q.h / 2);
      p.r.stroke(q, q.h / 2, p.t.text.with(0.25), 1);
      marker(p, q.x + q.w * hsv.h, q.y + q.h / 2, 8, from_hsv({hsv.h, 0.9, 1.0}));
      return;
    }
    constexpr int kN = 96;
    Image sv(kN, kN);
    for (int y = 0; y < kN; ++y)
      for (int x = 0; x < kN; ++x)
        sv.row(y)[x] = premultiplied(from_hsv({hsv.h, (x + 0.5) / kN, 1.0 - (y + 0.5) / kN}));
    p.r.image_scaled(sv, q, kWellCorner);
    p.r.stroke(q, kWellCorner, p.t.text.with(0.25), 1);
    marker(p, q.x + q.w * hsv.s, q.y + q.h * (1.0 - hsv.v), 7, from_hsv(hsv));
  }
  void hash(Hash& h) const override {
    const Hsv& hsv = links_.theme->picker();
    h.add(hsv.h).add(hsv.s).add(hsv.v);
  }

 private:
  DrawerLinks& links_;
  bool hue_, held_ = false;
};

}  // namespace

SettingsDrawer::SettingsDrawer(DrawerLinks links) : links_(std::move(links)) {
  id = "drawer";
  ThemeEditor& theme = *links_.theme;
  close_ = &add<Button>("", [this] { links_.close(); });
  close_->icon = "close";
  close_->id = "drawer.close";
  for (int i = 0; i < kThemeCount; ++i) {
    ThemeChip& chip = add<ThemeChip>(i);
    chip.id = "drawer.theme" + std::to_string(i);
    chip.lit = [&theme, i] { return theme.settings().theme == builtin_themes()[i].spec; };
    chip.action = [this, i] {
      links_.theme->apply_builtin(i);
      links_.changed(true);
    };
    themes_.push_back(&chip);
  }
  static constexpr const char* kSlotNames[4] = {"BACKGROUND", "PRIMARY", "SECONDARY", "TERTIARY"};
  for (int i = 0; i < ThemeEditor::kSlots; ++i) {
    Swatch& s = add<Swatch>(kSlotNames[i], theme, i);
    s.id = "drawer.swatch" + std::to_string(i);
    s.lit = [&theme, i] { return theme.slot() == i; };
    s.action = [this, i] { links_.theme->select_slot(i); };
    swatches_.push_back(&s);
  }
  auto_ = &add<Button>("AUTO", [this] {
    links_.theme->toggle_auto_tertiary();
    links_.changed(true);
  });
  auto_->lit = [&theme] { return theme.settings().theme.auto_tertiary; };
  auto_->id = "drawer.auto";
  sv_ = &add<ColourPicker>(links_, false);
  sv_->id = "drawer.sv";
  hue_ = &add<ColourPicker>(links_, true);
  hue_->id = "drawer.hue";
  for (int i = 0; i < 3; ++i) {
    Button& b = add<Button>(format("%d %%", kScales[i]), [this, i] {
      links_.theme->set_scale(i);
      links_.scale_chosen();
      links_.changed(true);
    });
    b.lit = [&theme, i] { return theme.settings().scale == kScales[i]; };
    b.id = "drawer.scale" + std::to_string(i);
    scales_.push_back(&b);
  }
  reset_ = &add<Button>("RESET COLORS", [this] {
    links_.theme->reset_theme();
    links_.changed(true);
  });
  reset_->id = "drawer.reset";
}

// The colour field takes the height that is left.
void SettingsDrawer::on_layout() {
  const double x = bounds_.x, cx = x + 24;
  close_->set_bounds({x + 312, 20, 36, 28});
  for (int i = 0; i < kThemeCount; ++i) themes_[i]->set_bounds({cx + (i % 2) * 164.0, 96.0 + (i / 2) * 44.0, 152, 36});
  for (int i = 0; i < 4; ++i) swatches_[i]->set_bounds({cx, 212.0 + i * 42.0, i == 3 ? 244.0 : 316.0, 34});
  auto_->set_bounds({cx + 252, 338, 64, 34});
  sv_->set_bounds({cx, 392, 316, std::min(320.0, bounds_.h - 564)});
  const double hue_y = sv_->bounds().y + sv_->bounds().h + 12;
  hue_->set_bounds({cx, hue_y, 316, 16});
  for (int i = 0; i < 3; ++i) scales_[i]->set_bounds({cx + i * 108.0, hue_y + 48, 100, 28});
  reset_->set_bounds({cx, hue_y + 92, 316, 32});
}

void SettingsDrawer::reset_closed() {
  open_bounds_ = rect_in(links_.window());
  motion_to_ = open_bounds_;
  motion_to_.x = links_.window().w + 12.0;
  motion_from_ = motion_to_;
  target_open_ = false;
  animating_ = false;
  set_bounds(motion_to_);
}

void SettingsDrawer::set_open(bool open, double now) {
  if (target_open_ == open && (animating_ || (open ? bounds_.x == open_bounds_.x : settled_closed()))) return;
  open_bounds_ = rect_in(links_.window());
  motion_from_ = bounds_;
  motion_to_ = open_bounds_;
  if (!open) motion_to_.x = links_.window().w + 12.0;
  motion_start_ = now;
  target_open_ = open;
  animating_ = true;
}

void SettingsDrawer::tick(double now) {
  if (!animating_) return;
  const double t = std::clamp((now - motion_start_) / 0.28, 0.0, 1.0);
  const double e = ease_out(t);
  set_bounds({motion_from_.x + (motion_to_.x - motion_from_.x) * e,
              motion_from_.y + (motion_to_.y - motion_from_.y) * e,
              motion_from_.w + (motion_to_.w - motion_from_.w) * e,
              motion_from_.h + (motion_to_.h - motion_from_.h) * e});
  if (t >= 1.0) {
    set_bounds(motion_to_);
    animating_ = false;
  }
}

void SettingsDrawer::paint(const Painter& p) {
  const Theme& t = p.t;
  const Size window = links_.window();
  p.r.fill({0, 0, static_cast<double>(window.w), static_cast<double>(window.h)}, 0, rgb(0).with(t.light ? 0.08 : 0.22));
  // What is behind the drawer only matters as colour, so it is re-blurred when the theme, page
  // or preset changes, not for every frame of the spectrum.
  if (!p.draft) p.r.blur_region(bounds_, kPanelCorner, 16, Hash(p.skin.serial).add(links_.behind()).value());
  if (p.draft || !p.sprite("panel/drawer", bounds_.x, bounds_.y, 0)) {
    p.r.fill(bounds_, kPanelCorner, t.panel.with(0.96));
    p.r.stroke(bounds_, kPanelCorner, t.text.with(0.2), 1);
  }
  const double left = bounds_.x + 24, hue_y = hue_->bounds().y;
  p.label(left, 40, "SETTINGS", 15, t.text, true);
  p.label(left, 86, "THEMES", 9, t.text_dim, true);
  p.label(left, 204, "COLORS", 9, t.text_dim, true);
  p.label(left, hue_y + 40, "UI SCALE", 9, t.text_dim, true);
  p.label(bounds_.x + bounds_.w / 2, hue_y + 150, links_.note(), 10, t.text_dim, false, Align::Center);
}

void SettingsDrawer::hash(Hash& h) const { h.add(links_.note()).add(bounds_.x).add(animating_); }

}  // namespace zaagbaker::ui
