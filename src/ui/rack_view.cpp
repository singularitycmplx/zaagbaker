#include "ui/rack_view.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

#include "dsp.h"
#include "dsp/chord_bank.h"
#include "ui/modulation.h"
#include "ui/number_field.h"

namespace zaagbaker::ui {
namespace {

constexpr double kEqCard = 296, kShaperCard = 288, kKnobCard = 140;
constexpr double kEqWidth = 600, kShaperWidth = 400;
constexpr double kDistortionWidth = 320, kDistortionPlot = 160, kDistortionPlotTop = 84;
constexpr double kChordWidth = 480, kChordCard = 400, kChordPlotTop = 80, kChordPlot = 200, kChordKnobY = 340;
constexpr double kChordPianoHeight = 24;  // the strip of keys at the foot of the plot
constexpr double kKnobStep = 96;  // centre to centre
constexpr double kPlotBottom = 44;  // below the waveshaper's plot: its dry / wet bar
constexpr double kKnobRadius = 22;
constexpr double kAutoScrollEdge = 48, kAutoScrollSpeed = 700;  // while dragging a module
constexpr double kBesideShift = 20;  // align the short link toward the receiving module

std::string setting_text(const ParamInfo& info, double v) {
  char buf[48];
  const std::string unit = info.unit;
  if (info.max == 1.0f && info.min == 0.0f && unit == "%") std::snprintf(buf, sizeof buf, "%.1f %%", v * 100.0);
  else if (unit == "x") std::snprintf(buf, sizeof buf, "x%.*f", info.decimals, v);
  else if (unit.empty()) std::snprintf(buf, sizeof buf, "%.*f", info.decimals, v);
  else std::snprintf(buf, sizeof buf, "%.*f %s", info.decimals, v, unit.c_str());
  return buf;
}

// Dims the controls of a switched-off module. It does not take the mouse: they stay editable.
class Shade : public Component {
 public:
  Shade(EditorModel& model, int uid) : model_(model), uid_(uid) {}
  void paint(const Painter& p) override {
    if (off()) p.r.fill(bounds_, kPanelCorner - 1, p.t.bg.with(0.45));
  }
  void hash(Hash& h) const override { h.add(off()); }

 private:
  bool off() const {
    const ModuleData* m = find_module(model_.preset().rack, uid_);
    return m && !m->enabled;
  }
  EditorModel& model_;
  int uid_;
};

}  // namespace

double card_width(const ModuleData& m) {
  // The title, the switches on the right and, where there is one, the note beside the title.
  const double title = 8.0 * std::strlen(module_base_name(m));
  const double needed = 32 + title + 136;
  if (m.type == ModuleType::Eq) return std::max(kEqWidth, needed);
  if (m.type == ModuleType::Shaper) return std::max(kShaperWidth, needed);
  if (m.type == ModuleType::Distortion) return std::max(kDistortionWidth, needed);
  if (m.type == ModuleType::ChordResonator) return std::max(kChordWidth, needed);
  if (m.type == ModuleType::PitchShift)
    return std::max(420.0, 32 + kKnobStep * (m.p[3] >= 1.5f ? 4 : 3));
  return std::max(needed, 32 + kKnobStep * module_info(m.type).params);
}

double card_height(const ModuleData& m, bool folded) {
  if (folded) return kCardHeader;
  if (m.type == ModuleType::Eq) return kEqCard;
  if (m.type == ModuleType::Shaper) return kShaperCard;
  if (m.type == ModuleType::Distortion) return kDistortionPlotTop + kDistortionPlot + 14;
  if (m.type == ModuleType::Gate) return 270;
  if (m.type == ModuleType::ChordResonator) return kChordCard;
  return kKnobCard;
}

Patch showroom_patch() {
  Patch p;
  for (int kind = 1; kind < kOscKinds; ++kind) add_oscillator(p, kind - 1, static_cast<OscKind>(kind));
  // Both of the modulator column's fixed cards.
  p.osc[0].retrigger_mode = 2;
  p.pitch.adsr = true;
  p.pitch.depth = 12.0f;
  p.osc[0].pitch_env = true;
  int uid = 1;
  for (int t = 0; t < kModuleTypes; ++t, ++uid)
    insert_module(p.rack, make_module(static_cast<ModuleType>(t), uid), p.rack.count);
  return p;
}

// ---- Modulators ----

namespace {
// A macro's play button: the macro runs, without a note, while it is held.
class ModTrashButton : public Button {
 public:
  void paint(const Painter& p) override {
    p.button_body(bounds_, state(), accent);
    const double x = bounds_.x + bounds_.w / 2, y = bounds_.y + bounds_.h / 2;
    const Color c = hovered_ ? p.t.text : p.t.text_dim;
    const Point bin[] = {{x - 4, y - 3}, {x - 3, y + 5}, {x + 3, y + 5}, {x + 4, y - 3}};
    p.r.polyline(bin, 4, c, 1.2);
    p.r.fill({x - 5.5, y - 4, 11, 1.2}, 0.5, c);
    p.r.fill({x - 2, y - 6, 4, 1.2}, 0.5, c);
  }
};

class PreviewButton : public Button {
 public:
  PreviewButton(EditorModel& model, int slot) : model_(model), slot_(slot) { action = [] {}; }
  bool dragging() const override { return held_; }  // Esc cancels the held preview.
  bool press(const MouseEvent& e) override {
    if (!Button::press(e)) return false;
    held_ = true;
    model_.set_macro_preview(slot_);
    return true;
  }
  void release(const MouseEvent& e) override {
    stop();
    Button::release(e);
  }
  void cancel() override {
    stop();
    Button::cancel();
  }
  void paint(const Painter& p) override {
    Button::paint(p);
    const double cx = bounds_.x + bounds_.w / 2 + 1, cy = bounds_.y + bounds_.h / 2;
    const Point tri[] = {{cx - 4, cy - 5}, {cx + 5, cy}, {cx - 4, cy + 5}, {cx - 4, cy - 5}};
    p.r.polyline(tri, 4, held_ ? p.t.primary : p.t.text, 1.5);
  }

 private:
  void stop() {
    if (held_) model_.set_macro_preview(-1);
    held_ = false;
  }
  EditorModel& model_;
  int slot_;
  bool held_ = false;
};
// The grip at the top left of a modulator card: drag it up or down to move the card.
class ModGrip : public Component {
 public:
  ModGrip(ModulatorColumn& column, int index) : column_(column), index_(index) {}
  bool interactive() const override { return true; }
  bool press(const MouseEvent& e) override {
    if (e.button != MouseButton::Left) return false;
    held_ = true;
    press_y_ = e.y;
    column_.begin_drag(index_);
    return true;
  }
  void drag(const MouseEvent& e) override {
    if (held_) column_.drag_to(e.y - press_y_);
  }
  void release(const MouseEvent&) override {
    if (!held_) return;
    held_ = false;
    column_.drop();
  }
  void cancel() override {
    held_ = hovered_ = false;
    column_.cancel_drag();
  }
  void paint(const Painter& p) override {
    const Color c = (held_ || hovered_) ? p.t.primary : p.t.text_faint;
    for (int col = 0; col < 2; ++col)
      for (int row = 0; row < 3; ++row)
        p.r.circle(bounds_.x + 3 + 4 * col, bounds_.y + 3 + 4 * row, 1.4, c);
  }
  void hash(Hash& h) const override { h.add(held_).add(hovered_); }

 private:
  ModulatorColumn& column_;
  int index_;
  bool held_ = false;
  double press_y_ = 0.0;
};
// Movement the patch has outside its modulators: what it is, and its switch.
class FixedSourceCard : public Panel {
 public:
  FixedSourceCard(std::string title, std::function<std::string()> detail, std::function<bool()> on,
                  std::function<void()> toggle)
      : Panel(), detail_(std::move(detail)), name_(std::move(title)) {
    switch_ = &add<Button>();
    switch_->label = [on] { return std::string(on() ? "ON" : "OFF"); };
    switch_->lit = on;
    switch_->action = std::move(toggle);
  }
  Button& switch_button() { return *switch_; }
  void on_layout() override { switch_->set_bounds({bounds_.x + bounds_.w - 52, bounds_.y + 8, 40, 20}); }
  void paint(const Painter& p) override {
    p.label(bounds_.x + 16, bounds_.y + 22, name_, 11, p.t.text, true);
    p.label(bounds_.x + 16, bounds_.y + 40, detail_(), 9, p.t.text_dim);
    p.label(bounds_.x + 16, bounds_.y + 53, "Follows OVERRIDE", 9, p.t.text_dim);
  }
  void hash(Hash& h) const override { h.add(detail_()); }

 private:
  std::function<std::string()> detail_;
  std::string name_;
  Button* switch_;
};
}  // namespace

ModulatorColumn::ModulatorColumn(EditorModel& model) : ScrollView(model, "mods") {
  add_ = &add<Button>("+ ADD MODULATOR");
  add_->id = "mod.add";
  add_->action = [this] {
    std::vector<MenuItem> items;
    const int slot = free_mod_slot(model_.preset());
    for (int kind = 0; kind < 2; ++kind) {
      MenuItem item;
      item.label = kind ? "Macro envelope" : "Envelope";
      if (slot >= 0) item.action = [this, slot, kind] {
        model_.choice("scroll.mods") = 1 << 20;
        model_.send(Edit::of(EditKind::ModAdd, slot, kind));
      };
      items.push_back(std::move(item));
    }
    const Rect b = add_->bounds();
    model_.open_menu(std::move(items), slot < 0 ? "MODULATORS FULL" : "ADD MODULATOR", b.x, b.y + b.h);
  };
  for (int i = 0; i < mod_count(model.preset()); ++i) {
    const int slot = mod_slot(model.preset(), i);
    const bool macro = model.preset().macro[slot];
    const std::string id = "env." + std::to_string(slot);
    auto& env = add<EnvelopeView>(model, slot, EnvelopeView::Style::Panel,
                                 macro ? "MACRO" : "ENV " + std::to_string(slot + 1));
    env.set_bottom_strip(52);
    auto& trash = add<ModTrashButton>();
    trash.id = id + ".trash";
    trash.action = [&model, slot, button = &trash] {
      if (model.recording_macro() >= 0) return;
      // Deleting loses the modulator's links, so the menu asks first, as the oscillator's does.
      MenuItem remove;
      remove.label = "Delete modulator";
      remove.danger = true;
      remove.action = [&model, slot] { model.send(Edit::of(EditKind::ModRemove, slot)); };
      MenuItem keep;
      keep.label = "Keep it";
      model.open_menu({remove, keep}, "DELETE MODULATOR", button->bounds().x,
                      button->bounds().y + button->bounds().h + 4);
    };
    auto& grip = add<ModGrip>(*this, i);
    grip.id = id + ".grip";
    ModCard card{&env, &trash, nullptr, nullptr};
    card.grip = &grip;
    if (macro) {
      card.play = &add<PreviewButton>(model, slot);
      card.play->id = id + ".play";
      card.record = &add<Button>();
      card.record->id = id + ".record";
      card.record->label = [this, slot] { return model_.recording_macro() == slot ? "END" : "RECORD"; };
      card.record->lit = [this, slot] { return model_.recording_macro() == slot; };
      card.record->action = [this, slot] {
        if (model_.recording_macro() == slot) model_.finish_macro(true);
        else model_.record_macro(slot);
      };
      card.cancel = &add<Button>("CANCEL", [this, slot] {
        if (model_.recording_macro() == slot) model_.finish_macro(false);
      });
      card.cancel->id = id + ".cancel";
      card.cancel->visible = model.recording_macro() == slot;
      // Depth, a manual position, and every target the macro moves, in the link inspector.
      card.tune = &add<Button>("TUNE");
      card.tune->id = id + ".tune";
      card.tune->action = [this, slot, button = card.tune] {
        if (model_.recording_macro() >= 0) return;
        const Rect r = button->bounds();
        model_.open_macro_inspector(slot, r.x + r.w, r.y);
      };
    }
    envs_.push_back(card);
  }
}

double ModulatorColumn::content_length() const {
  const double fixed = fixed_.size() * (kFixedCard + kGutter);
  return envs_.empty() && fixed_.empty() ? 32 : 32 + fixed + envs_.size() * (kEnvCard + kGutter) - kGutter;
}

void ModulatorColumn::begin_drag(int index) {
  drag_from_ = index;
  drop_at_ = index;
}

void ModulatorColumn::drag_to(double dy) {
  if (drag_from_ < 0) return;
  const int n = static_cast<int>(envs_.size());
  drop_at_ = std::clamp(drag_from_ + static_cast<int>(std::lround(dy / (kEnvCard + kGutter))), 0, n - 1);
}

void ModulatorColumn::cancel_drag() { drag_from_ = drop_at_ = -1; }

void ModulatorColumn::drop() {
  if (drag_from_ < 0) return;
  const int from = drag_from_, to = drop_at_;
  cancel_drag();
  if (from != to) model_.send(Edit::of(EditKind::ModMove, mod_slot(model_.preset(), from), to));
}

// A line in the gap where the dragged card would land.
void ModulatorColumn::paint(const Painter& p) {
  ScrollView::paint(p);
  if (drag_from_ < 0 || drop_at_ == drag_from_) return;
  const Rect b = envs_[drop_at_].env->bounds();
  const double y = drop_at_ < drag_from_ ? b.y - kGutter / 2 : b.y + b.h + kGutter / 2;
  p.r.fill({b.x, y - 1, b.w, 2}, 1, p.t.primary);
}

void ModulatorColumn::hash(Hash& h) const {
  ScrollView::hash(h);
  h.add(drag_from_).add(drop_at_);
}

void ModulatorColumn::place_content(const Rect& area) {
  double y = area.y;
  add_->set_bounds({area.x, y, 138, 24});
  y += 32;
  for (Component* card : fixed_) {
    card->set_bounds({area.x, y, area.w, kFixedCard});
    y += kFixedCard + kGutter;
  }
  for (const auto& card : envs_) {
    card.env->set_bounds({area.x, y, area.w, kEnvCard});
    if (card.grip) card.grip->set_bounds({area.x + 8, y + 6, 10, 16});

    // The buttons sit in the bottom strip of the card, under the curve.
    const double by = y + kEnvCard - 26;
    card.trash->set_bounds({area.x + area.w - 36, by, 28, 20});
    if (card.record) {
      const double actions = by - 24;
      card.play->set_bounds({area.x + 10, actions, 28, 20});
      card.record->set_bounds({area.x + 44, actions, 56, 20});
      card.cancel->set_bounds({area.x + 104, actions, 48, 20});
      if (card.tune) card.tune->set_bounds({area.x + 156, actions, 48, 20});
    }
    y += kEnvCard + kGutter;
  }
}

// ---- A module ----

namespace {
int distortion_mode(const ModuleData& m) { return static_cast<int>(std::round(std::clamp(m.p[1], 0.0f, 2.0f))); }

class DistortionPlot : public Component {
 public:
  DistortionPlot(EditorModel& model, int uid) : model_(model), uid_(uid) {}

  void hash(Hash& h) const override {
    if (const auto* m = find_module(model_.preset().rack, uid_)) h.add(m->p[0]).add(m->p[1]);
  }

  void paint(const Painter& p) override {
    const auto* m = find_module(model_.preset().rack, uid_);
    if (!m) return;
    const Rect& b = bounds_;
    p.r.fill(b, 4, p.t.well);
    const double cx = b.x + b.w / 2, cy = b.y + b.h / 2, radius = b.w / 2 - 10;
    for (int i = -2; i <= 2; ++i) {
      const double offset = radius * i / 2;
      const Point vertical[] = {{cx + offset, cy - radius}, {cx + offset, cy + radius}};
      const Point horizontal[] = {{cx - radius, cy + offset}, {cx + radius, cy + offset}};
      const Color color = i == 0 ? p.t.text_faint : p.t.grid;
      p.r.polyline(vertical, 2, color, 1);
      p.r.polyline(horizontal, 2, color, 1);
    }
    p.label(b.x + 5, b.y + 9, "OUT", 8, p.t.text_dim, true);
    p.label(b.x + b.w - 16, b.y + b.h - 2, "IN", 8, p.t.text_dim, true);

    // Static transfer at the knob setting: the filter history and drive smoothing aren't plotted.
    const int mode = distortion_mode(*m);
    const double amount = std::clamp(m->p[0] * 0.01, 0.0, 1.0);
    const double gain = mode == 2 ? dsp::ColourClip::drive_gain(amount) : dsp::Saturator::drive_gain(mode, amount);
    constexpr double range = 1.2;  // also fits the biased saturator's negative peak
    constexpr int steps = 512;
    Point curve[steps + 1];
    for (int i = 0; i <= steps; ++i) {
      const double x = range * (2.0 * i / steps - 1.0);
      const double y = mode == 2 ? dsp::ColourClip::transfer(x, amount, gain)
                                 : (1.0 - amount) * x + amount * dsp::Saturator::shape(mode, x, gain);
      curve[i] = {cx + radius * x / range, cy - radius * y / range};
    }
    p.r.polyline(curve, steps + 1, p.t.primary, 1.6);
  }

 private:
  EditorModel& model_;
  int uid_;
};

// ---- The chord resonator ----

// The root the module is using: the note being played when it follows, else the setting.
int chord_root_now(const ModuleData& m, const LiveState* live) {
  if (m.p[kChordFollow] >= 0.5f && live) {
    const int note = live->played_note.load(std::memory_order_relaxed);
    if (note >= 0) return dsp::pitch_class(note);
  }
  return dsp::pitch_class(static_cast<int>(std::lround(m.p[kChordRoot])));
}
int chord_type_of(const ModuleData& m) { return dsp::clamp_chord(static_cast<int>(std::lround(m.p[kChordParam]))); }
int chord_mask_of(const ModuleData& m) { return static_cast<int>(std::lround(m.p[kChordMask])) & dsp::kChordMaskBits; }

// One colour for each of the twelve notes, so every octave of a note looks alike.
Color note_color(int pc) { return from_hsv({dsp::pitch_class(pc) / 12.0, 0.55, 1.0}); }

// The peaks across the spectrum, and under them one octave of keys with the chord lit.
class ChordPlot : public Component {
 public:
  ChordPlot(EditorModel& model, int uid) : model_(model), uid_(uid) {}

  void hash(Hash& h) const override {
    if (const auto* m = find_module(model_.preset().rack, uid_)) {
      for (int i = 0; i < kMaxParams; ++i) h.add(m->p[i]);
      h.add(m->enabled);
    }
  }
  void live_hash(Hash& h) const override {
    const auto* m = find_module(model_.preset().rack, uid_);
    if (m && m->p[kChordFollow] >= 0.5f) h.add(chord_root_now(*m, model_.live()));
    if (!model_.live()) return;
    // The spectrum in quarter dB; below the display's floor it all looks the same.
    const SpectrumAnalyser& an = model_.spectrum(uid_);
    for (int k = 0; k < SpectrumAnalyser::kPoints; ++k) h.add(static_cast<int>(std::max(an.db(k), -56.0) * 4.0));
  }
  void live_rects(std::vector<Rect>& out) const override { out.push_back(bounds_); }

  bool interactive() const override { return true; }
  bool hit(double x, double y) const override { return piano().contains(x, y); }
  bool press(const MouseEvent& e) override {
    const auto* m = find_module(model_.preset().rack, uid_);
    if (e.button != MouseButton::Left || !m || m->p[kChordFollow] >= 0.5f) return false;  // it is following
    const int pc = key_at(e.x, e.y);
    if (pc < 0) return false;
    // A custom chord: each key switches its note on or off. Any other chord: the key is the root.
    if (chord_type_of(*m) == dsp::kChordCustom) {
      model_.send(Edit::param(uid_, kChordMask, static_cast<float>(chord_mask_of(*m) ^ (1 << pc))));
      return true;
    }
    model_.send(Edit::param(uid_, kChordRoot, static_cast<float>(pc)));
    return true;
  }

  void paint(const Painter& p) override {
    const auto* m = find_module(model_.preset().rack, uid_);
    if (!m) return;
    const Rect plot = graph();
    p.r.fill(plot, 4, p.t.well);
    const int root = chord_root_now(*m, model_.live()), chord = chord_type_of(*m);
    const bool follow = m->p[kChordFollow] >= 0.5f;
    const int root_setting = dsp::pitch_class(static_cast<int>(std::lround(m->p[kChordRoot])));
    const int mask = dsp::sounding_mask(chord_mask_of(*m), chord, follow, root, root_setting);
    int pcs[dsp::kChordMaxTones];
    const int tones = dsp::chord_pitch_classes(root, chord, mask, pcs);

    // A grid by decade, and the part under the low cut.
    const double low_cut = std::clamp<double>(m->p[kChordLowCut], 20.0, 400.0);
    for (const double hz : {100.0, 1000.0, 10000.0}) {
      const Point line[] = {{x_of(hz), plot.y + 14}, {x_of(hz), plot.y + plot.h}};
      p.r.polyline(line, 2, p.t.grid, 1);
      char text[16];
      std::snprintf(text, sizeof text, hz >= 1000.0 ? "%.0fk" : "%.0f", hz >= 1000.0 ? hz / 1000.0 : hz);
      p.label(x_of(hz) + 3, plot.y + plot.h - 4, text, 9, p.t.text_dim, true);
    }
    p.r.fill({plot.x, plot.y, x_of(low_cut) - plot.x, plot.h}, 4, p.t.bg.with(0.35));
    if (model_.live() && !p.draft) paint_spectrum(p, plot);
    p.label(plot.x + 8, plot.y + 12, std::string(dsp::note_name(root)) + " " + dsp::kChords[chord].name, 10, p.t.text, true);
    if (follow) p.label(plot.x + plot.w - 8, plot.y + 12, "FOLLOWING", 8, p.t.text_dim, true, Align::Right);
    if (tones == 0) p.label(plot.x + plot.w / 2, plot.y + plot.h / 2, "NO NOTES: CLICK KEYS BELOW", 10, p.t.text_dim, true, Align::Center);

    // One spike for every peak. Height is the gain, thickness the width of the peak (a narrow one
    // is a fine line), and dimmer the less of it is mixed in.
    const double resonance = std::clamp<double>(m->p[kChordResonance], 0.0, 100.0) * 0.01;
    const double gain = std::clamp((m->p[kChordGain] + 24.0) / 48.0, 0.0, 1.0);
    const double mix = std::clamp<double>(m->p[kChordMix], 0.0, 100.0) * 0.01;
    const double base = plot.y + plot.h - 1, top = plot.y + 18;
    const double height = (base - top) * (0.35 + 0.65 * gain);
    const double thick = 6.0 - 3.0 * resonance;
    double freq[dsp::kChordSlots];
    dsp::chord_slots(root, chord, mask, low_cut, 12000.0, freq);
    const double alpha = (m->enabled ? 0.9 : 0.35) * (0.3 + 0.7 * mix);
    for (int i = 0; i < dsp::kChordSlots; ++i) {
      if (freq[i] <= 0.0) continue;
      const int tone = i / dsp::kChordOctaves;
      const int pc = pcs[tone];
      const double x = x_of(freq[i]);
      const Point spike[] = {{x, base}, {x, base - height * (tone == 0 ? 1.0 : 0.88)}};
      p.r.polyline(spike, 2, note_color(pc).with(alpha), thick);
    }

    // The keys of one octave: the notes of the chord lit in their colours.
    const Rect keys = piano();
    bool lit[12] = {};
    for (int t = 0; t < tones; ++t) lit[pcs[t]] = true;
    static constexpr int kWhite[7] = {0, 2, 4, 5, 7, 9, 11};
    static constexpr int kBlack[5] = {1, 3, 6, 8, 10};
    static constexpr double kBlackAt[5] = {1, 2, 4, 5, 6};  // in white keys from the left
    const double white = keys.w / 7.0;
    for (int w = 0; w < 7; ++w) {
      const int pc = kWhite[w];
      const Rect key{keys.x + w * white + 1, keys.y, white - 2, keys.h};
      p.r.fill(key, 3, lit[pc] ? note_color(pc).with(0.9) : p.t.text.with(0.14));
      if (pc == root) p.r.stroke(key, 3, p.t.text, 1.5);
      if (lit[pc]) p.label(key.x + key.w / 2, key.y + key.h - 4, dsp::note_name(pc), 8, rgb(0x101018), true, Align::Center);
    }
    for (int b = 0; b < 5; ++b) {
      const int pc = kBlack[b];
      const Rect key{keys.x + kBlackAt[b] * white - white * 0.3, keys.y, white * 0.6, keys.h * 0.6};
      p.r.fill(key, 2, lit[pc] ? note_color(pc) : p.t.bg.with(0.9));
      if (pc == root) p.r.stroke(key, 2, p.t.text, 1.5);
    }
  }

 private:
  // The module's output, as a faint curve under the spikes. Quieter parts are cubed down, as in
  // the EQ's spectrum, so only the strong content stands out.
  void paint_spectrum(const Painter& p, const Rect& plot) const {
    constexpr double kTop = -8.0, kFloor = -56.0;
    const SpectrumAnalyser& an = model_.spectrum(uid_);
    const int n = SpectrumAnalyser::kPoints;
    const double base = plot.y + plot.h - 1, height = plot.h * 0.9;
    std::vector<Point> curve;
    curve.reserve(n);
    for (int k = 0; k < n; ++k) {
      const double lin = std::clamp((an.db(k) - kFloor) / (kTop - kFloor), 0.0, 1.0);
      const double hz = 20.0 * std::pow(1000.0, (k + 0.5) / n);
      curve.push_back({x_of(hz), base - lin * lin * lin * height});
    }
    p.r.polyline(curve.data(), curve.size(), p.t.secondary.with(0.6), 1.5);
  }

  Rect graph() const { return {bounds_.x, bounds_.y, bounds_.w, bounds_.h - kChordPianoHeight - 6}; }
  Rect piano() const { return {bounds_.x, bounds_.y + bounds_.h - kChordPianoHeight, bounds_.w, kChordPianoHeight}; }
  // 20 Hz to 16 kHz, spread evenly by octave.
  double x_of(double hz) const {
    const Rect plot = graph();
    return plot.x + plot.w * std::clamp(std::log(hz / 20.0) / std::log(800.0), 0.0, 1.0);
  }
  // The note of the key under a point, or -1.
  int key_at(double x, double y) const {
    const Rect keys = piano();
    if (!keys.contains(x, y)) return -1;
    static constexpr int kWhite[7] = {0, 2, 4, 5, 7, 9, 11};
    static constexpr int kBlack[5] = {1, 3, 6, 8, 10};
    static constexpr double kBlackAt[5] = {1, 2, 4, 5, 6};
    const double white = keys.w / 7.0;
    if (y < keys.y + keys.h * 0.6)
      for (int b = 0; b < 5; ++b)
        if (std::fabs(x - (keys.x + kBlackAt[b] * white)) < white * 0.3) return kBlack[b];
    return kWhite[std::clamp(static_cast<int>((x - keys.x) / white), 0, 6)];
  }

  EditorModel& model_;
  int uid_;
};

class GateScope : public Component {
 public:
  GateScope(EditorModel& model, int uid) : model_(model), uid_(uid) {}
  void live_hash(Hash& h) const override {
    if (const LiveState* live = model_.live())
      for (const auto& trace : live->gate_trace) h.add(trace.revision());
  }
  void live_rects(std::vector<Rect>& out) const override { out.push_back(bounds_); }
  void paint(const Painter& p) override {
    const Rect b = bounds_;
    p.r.fill(b, 4, p.t.well);
    const double top = b.y + 19, middle = top + 30, half = 27;
    const double bottom_top = b.y + 86, bottom_h = b.h - 92;
    auto magnitude = [](double v) {
      return std::clamp((20.0 * std::log10(std::max(std::abs(v), 0.0000316228)) + 90.0) / 90.0, 0.0, 1.0);
    };
    const ModuleData* module = find_module(model_.preset().rack, uid_);
    const double threshold = module ? std::pow(10.0, module->p[0] / 20.0) : 0.0;
    const double t = magnitude(threshold) * half;
    for (double y : {middle - t, middle + t}) {
      const Point line[] = {{b.x + 6, y}, {b.x + b.w - 6, y}};
      p.r.polyline(line, 2, p.t.tertiary.with(0.8), 1);
    }
    p.label(b.x + 7, b.y + 12, "DETECTOR / THRESHOLD", 8, p.t.text_dim, true);
    p.label(b.x + 7, b.y + 81, "GAIN", 8, p.t.primary, true);
    p.label(b.x + 45, b.y + 81, "INPUT", 8, p.t.text_dim, true);
    p.label(b.x + 86, b.y + 81, "OUTPUT", 8, p.t.secondary, true);
    GateTrace::Point points[GateTrace::kPoints]{};
    bool found = false;
    if (const LiveState* live = model_.live()) {
      for (const auto& trace : live->gate_trace) {
        GateTrace::Point candidate[GateTrace::kPoints]{};
        trace.latest(candidate);
        if (candidate[GateTrace::kPoints - 1].uid == uid_) {
          std::copy(std::begin(candidate), std::end(candidate), std::begin(points));
          found = true;
          break;
        }
      }
    }
    if (!found) return;
    Point gains[GateTrace::kPoints], inputs[GateTrace::kPoints], outputs[GateTrace::kPoints];
    for (int i = 0; i < GateTrace::kPoints; ++i) {
      const auto& v = points[i];
      const double x = b.x + 6 + (b.w - 12) * i / (GateTrace::kPoints - 1);
      const bool valid = v.uid == uid_;
      const Point bar[] = {{x, middle - (valid ? magnitude(v.high) : 0) * half},
                           {x, middle + (valid ? magnitude(v.low) : 0) * half}};
      p.r.polyline(bar, 2, p.t.primary.with(0.75), 1);
      gains[i] = {x, bottom_top + bottom_h * (1.0 - (valid ? std::clamp<double>(v.gain, 0, 1) : 1))};
      inputs[i] = {x, bottom_top + bottom_h * (1.0 - (valid ? magnitude(v.input) : 0))};
      outputs[i] = {x, bottom_top + bottom_h * (1.0 - (valid ? magnitude(v.output) : 0))};
    }
    p.r.polyline(inputs, GateTrace::kPoints, p.t.text_dim.with(0.7), 1);
    p.r.polyline(outputs, GateTrace::kPoints, p.t.secondary, 1.2);
    p.r.polyline(gains, GateTrace::kPoints, p.t.primary, 1.2);
  }
 private:
  EditorModel& model_;
  int uid_;
};

void set_tree_visible(Component& c, bool on) {
  c.visible = on;
  for (const auto& child : c.children()) set_tree_visible(*child, on);
}

// The settings of the MULTI PEAK band that was last picked: its number of peaks, the spread
// spacing and the direction it fans out.
class MultiPeakPanel : public Component {
 public:
  MultiPeakPanel(EditorModel& model, EqEditor& eq, int uid) : model_(model), eq_(eq), uid_(uid) {
    id = "module." + std::to_string(uid) + ".multi_peak";
    peaks_ = &add<NumberField>("PEAKS", dsp::kMultiPeakMin, dsp::kMultiPeakMax,
                               [this] { return peaks(); }, [this](int v) { return set_peaks(v); });
    peaks_->id = id + ".count";
    peaks_->down().id = id + ".count.down";
    peaks_->up().id = id + ".count.up";
    mode_ = &add<Button>("", [this] { cycle_mode(); });
    mode_->id = id + ".mode";
    mode_->label = [this] { return std::string(kSpreadModeNames[mode()]); };
    direction_ = &add<Button>("", [this] { cycle_direction(); });
    direction_->id = id + ".direction";
    direction_->label = [this] { return std::string(kSpreadDirNames[direction()]); };
  }

  void on_layout() override {
    const Rect& q = bounds_;
    peaks_->set_bounds({q.x + 10, q.y + 16, 96, 26});
    mode_->set_bounds({q.x + 118, q.y + 16, 150, 26});
    direction_->set_bounds({q.x + 280, q.y + 16, 118, 26});
  }

  void paint(const Painter& p) override {
    const Rect& q = bounds_;
    p.drop_shadow(q, 10, 8, (p.t.light ? 0.015 : 0.030));
    p.r.fill(q, 10, mix(p.t.panel, p.t.text, 0.06));
    p.r.stroke(q, 10, p.t.text.with(0.20), 1);
    p.label(q.x + 118, q.y + 11, "SPREAD", 8, p.t.text_dim, true);
    p.label(q.x + 280, q.y + 11, "DIRECTION", 8, p.t.text_dim, true);
  }

  void hash(Hash& h) const override { h.add(visible).add(peaks()).add(mode()).add(direction()); }

 private:
  const ModuleData* module() const { return find_module(model_.preset().rack, uid_); }
  const BandData* band() const {
    const ModuleData* m = module();
    const int i = eq_.multi_peak_band();
    return m && i >= 0 ? &m->eq.band[i] : nullptr;
  }
  int peaks() const {
    const BandData* b = band();
    return b ? b->peaks : 3;
  }
  int mode() const {
    const BandData* b = band();
    return b ? std::clamp(b->spread_mode, 0, dsp::kSpreadModeCount - 1) : dsp::kSpreadModeLinear;
  }
  int direction() const {
    const BandData* b = band();
    return b ? std::clamp(b->spread_dir, 0, dsp::kSpreadDirCount - 1) : dsp::kSpreadDirCentered;
  }
  void put(const BandData& b) {
    const int i = eq_.multi_peak_band();
    if (i >= 0) model_.send(Edit::of_band(uid_, i, b));
  }
  std::string set_peaks(int v) {
    if (const BandData* b = band()) {
      BandData next = *b;
      next.peaks = v;
      put(next);
    }
    return "";
  }
  void cycle_mode() {
    if (const BandData* b = band()) {
      BandData next = *b;
      next.spread_mode = (mode() + 1) % dsp::kSpreadModeCount;
      put(next);
    }
  }
  void cycle_direction() {
    if (const BandData* b = band()) {
      BandData next = *b;
      next.spread_dir = (direction() + 1) % dsp::kSpreadDirCount;
      put(next);
    }
  }

  EditorModel& model_;
  EqEditor& eq_;
  int uid_;
  NumberField* peaks_ = nullptr;
  Button* mode_ = nullptr;
  Button* direction_ = nullptr;
};
}  // namespace

ModuleCard::ModuleCard(EditorModel& model, RackColumn& column, int uid)
    : model_(model), column_(column), uid_(uid), folded_(model.choice("fold." + std::to_string(uid)) != 0) {
  id = "module." + std::to_string(uid);
  on_ = &add<Button>("", [this] { model_.send(Edit::module_on(uid_, !data().enabled)); });
  on_->label = [this] { return std::string(data().enabled ? "ON" : "OFF"); };
  on_->lit = [this] { return data().enabled; };
  on_->id = id + ".on";
  fold_ = &add<Button>("", [this] {
    model_.choice("fold." + std::to_string(uid_)) = !folded_;
    model_.relayout();
  });
  fold_->icon = folded_ ? "right" : "down";
  fold_->id = id + ".fold";
  fold_->while_linking = true;  // a folded module's destinations are hidden
  more_ = &add<Button>("", [this] { open_menu(more_->bounds().x, more_->bounds().y + more_->bounds().h + 4); });
  more_->icon = "more";
  more_->id = id + ".menu";
  if (folded_) return;

  const ModuleData& m = data();
  if (m.type == ModuleType::Eq) {
    eq_ = &add<EqEditor>(model_, uid_);
    eq_->id = id + ".graph";
    auto& multi_peak = add<MultiPeakPanel>(model_, *eq_, uid_);
    multi_peak_ = &multi_peak;
    set_tree_visible(*multi_peak_, false);
  } else if (m.type == ModuleType::Shaper) {
    shaper_ = &add<ShaperEditor>(model_, uid_);
    shaper_->id = id + ".graph";
    const ParamInfo& info = module_info(m.type).param[kShaperMix];
    mix_ = &add<Slider>();
    mix_->id = id + ".p0";
    mix_->name = info.name;
    mix_->norm = [this] { return static_cast<double>(data().p[kShaperMix]); };
    mix_->value = [this, &info] { return setting_text(info, data().p[kShaperMix]); };
    mix_->set = [this](double n) { model_.send(Edit::param(uid_, kShaperMix, static_cast<float>(n))); };
    mix_->key = target_key(uid_, kShaperMix);
    mix_->linked = [this] { return links_to(model_.preset(), target_key(uid_, kShaperMix)); };
    mix_->modulated = [this, &info](double* now) {
      float env[kModSources];
      const Patch& p = model_.preset();
      const int target = target_key(uid_, kShaperMix);
      if (!data().enabled || !moving_now(p, model_.live(), target, env)) return false;
      *now = (data().p[kShaperMix] + mod_amount(p, env, target) * info.mod_scale - info.min) / (info.max - info.min);
      return true;
    };
  } else {
    const ModuleInfo& type = module_info(m.type);
    if (m.type == ModuleType::Gate) {
      gate_scope_ = &add<GateScope>(model_, uid_);
      gate_scope_->id = id + ".scope";
    }
    if (m.type == ModuleType::PitchShift) {
      algorithm_ = &add<Button>();
      algorithm_->id = id + ".algorithm";
      algorithm_->label = [this] { return data().p[3] < 0.5f ? "GRANULAR" : data().p[3] < 1.5f ? "VOCODER" : "SIGNALSMITH"; };
      algorithm_->action = [this] {
        std::vector<MenuItem> items;
        for (int i = 0; i < 3; ++i) {
          MenuItem item;
          item.label = i == 0 ? "Granular" : i == 1 ? "Phase vocoder" : "Signalsmith";
          item.checked = static_cast<int>(std::round(data().p[3])) == i;
          item.action = [this, i] { model_.send(Edit::param(uid_, 3, static_cast<float>(i))); };
          items.push_back(std::move(item));
        }
        model_.open_menu(std::move(items), "PITCH ALGORITHM", algorithm_->bounds().x, algorithm_->bounds().y + 24);
      };
    }
    if (m.type == ModuleType::Distortion) {
      distortion_plot_ = &add<DistortionPlot>(model_, uid_);
      distortion_plot_->id = id + ".graph";
      // The mode is a menu, like the pitch algorithm; the drive stays a knob.
      algorithm_ = &add<Button>();
      algorithm_->id = id + ".mode";
      algorithm_->label = [this] {
        const int mode = distortion_mode(data());
        return mode == 0 ? "SATURATOR" : mode == 1 ? "TUBE" : "HARD CLIP";
      };
      algorithm_->action = [this] {
        std::vector<MenuItem> items;
        for (int i = 0; i < 3; ++i) {
          MenuItem item;
          item.label = i == 0 ? "Saturator" : i == 1 ? "Tube saturator" : "Hard clip";
          item.checked = distortion_mode(data()) == i;
          item.action = [this, i] { model_.send(Edit::param(uid_, 1, static_cast<float>(i))); };
          items.push_back(std::move(item));
        }
        model_.open_menu(std::move(items), "DISTORTION", algorithm_->bounds().x, algorithm_->bounds().y + 24);
      };
    }
    if (m.type == ModuleType::ChordResonator) {
      chord_plot_ = &add<ChordPlot>(model_, uid_);
      chord_plot_->id = id + ".graph";
      // The chord and the root are menus and the follow is a switch; the other four are knobs.
      chord_ = &add<Button>();
      chord_->id = id + ".chord";
      chord_->label = [this] { return std::string(dsp::kChords[chord_type_of(data())].name); };
      chord_->action = [this] {
        std::vector<MenuItem> items;
        for (int i = 0; i <= dsp::kChordCustom; ++i) {
          MenuItem item;
          item.label = dsp::kChords[i].name;
          item.checked = chord_type_of(data()) == i;
          item.action = [this, i] { model_.send(Edit::param(uid_, kChordParam, static_cast<float>(i))); };
          items.push_back(std::move(item));
        }
        model_.open_menu(std::move(items), "CHORD", chord_->bounds().x, chord_->bounds().y + 24);
      };
      follow_ = &add<Button>();
      follow_->id = id + ".follow";
      follow_->label = [] { return std::string("FOLLOW"); };
      follow_->lit = [this] { return data().p[kChordFollow] >= 0.5f; };
      follow_->action = [this] {
        model_.send(Edit::param(uid_, kChordFollow, data().p[kChordFollow] >= 0.5f ? 0.0f : 1.0f));
      };
      chord_shape_ = &add<Button>();
      chord_shape_->id = id + ".shape";
      chord_shape_->label = [this] { return std::string(data().p[kChordShape] >= 0.5f ? "COMB" : "PEAKS"); };
      chord_shape_->action = [this] {
        std::vector<MenuItem> items;
        for (int i = 0; i < 2; ++i) {
          MenuItem item;
          item.label = i == 0 ? "Peaks (filter)" : "Comb";
          item.checked = (data().p[kChordShape] >= 0.5f) == (i == 1);
          item.action = [this, i] { model_.send(Edit::param(uid_, kChordShape, static_cast<float>(i))); };
          items.push_back(std::move(item));
        }
        model_.open_menu(std::move(items), "SHAPE", chord_shape_->bounds().x, chord_shape_->bounds().y + 24);
      };
      chord_waterfall_ = &add<Button>();
      chord_waterfall_->id = id + ".waterfall";
      chord_waterfall_->label = [this] {
        const int ms = static_cast<int>(std::lround(data().p[kChordWaterfall]));
        return ms <= 0 ? std::string("WF OFF") : "WF " + std::to_string(ms) + " ms";
      };
      chord_waterfall_->action = [this] {
        static constexpr int kSteps[] = {0, 5, 10, 20, 30, 50};
        std::vector<MenuItem> items;
        for (const int ms : kSteps) {
          MenuItem item;
          item.label = ms == 0 ? "Off" : std::to_string(ms) + " ms";
          item.checked = static_cast<int>(std::lround(data().p[kChordWaterfall])) == ms;
          item.action = [this, ms] { model_.send(Edit::param(uid_, kChordWaterfall, static_cast<float>(ms))); };
          items.push_back(std::move(item));
        }
        model_.open_menu(std::move(items), "WATERFALL", chord_waterfall_->bounds().x,
                         chord_waterfall_->bounds().y + 24);
      };
      root_ = &add<Button>();
      root_->id = id + ".root";
      root_->label = [this] {
        return "ROOT " + std::string(dsp::note_name(static_cast<int>(std::lround(data().p[kChordRoot]))));
      };
      root_->action = [this] {
        std::vector<MenuItem> items;
        for (int i = 0; i < 12; ++i) {
          MenuItem item;
          item.label = dsp::note_name(i);
          item.checked = dsp::pitch_class(static_cast<int>(std::lround(data().p[kChordRoot]))) == i;
          item.action = [this, i] { model_.send(Edit::param(uid_, kChordRoot, static_cast<float>(i))); };
          items.push_back(std::move(item));
        }
        model_.open_menu(std::move(items), "ROOT", root_->bounds().x, root_->bounds().y + 24);
      };
    }
    for (int i = 0; i < type.params; ++i) {
      // The menus and the switch, above, and the settings that are menus too.
      if (m.type == ModuleType::ChordResonator && (i < 3 || i >= 7)) continue;
      if (m.type == ModuleType::Distortion && i == 1) continue;  // the mode is the menu above
      if (m.type == ModuleType::PitchShift) {
        const int algorithm = std::clamp(static_cast<int>(std::round(m.p[3])), 0, 2);
        if (i == 3 || (i == 1 && algorithm != 0) || (i == 4 && algorithm != 1) ||
            ((i == 5 || i == 6) && algorithm != 2)) continue;
      }
      const ParamInfo& info = type.param[i];
      Knob& k = add<Knob>();
      k.id = id + ".p" + std::to_string(i);
      k.name = info.name;
      const double range = static_cast<double>(info.max) - info.min;
      k.norm = [this, i, &info, range] { return (data().p[i] - info.min) / range; };
      k.value = [this, i, &info] { return setting_text(info, data().p[i]); };
      k.set = [this, i, &info, range](double n) {
        model_.send(Edit::param(uid_, i, static_cast<float>(info.min + n * range)));
      };
      k.key = target_key(uid_, i);
      k.linked = [this, i] { return links_to(model_.preset(), target_key(uid_, i)); };
      if (info.mod_scale != 0.0) {
        Knob* knob = &k;
        // Where the envelopes have the setting right now.
        k.modulated = [this, i, &info, range](double* now) {
          const Patch& p = model_.preset();
          float env[kModSources];
          const int target = target_key(uid_, i);
          if (!data().enabled || !moving_now(p, model_.live(), target, env)) return false;
          *now = (data().p[i] + mod_amount(p, env, target) * info.mod_scale - info.min) / range;
          return true;
        };
        k.targets = [this, i, knob](std::vector<LinkTarget>& out) {
          const Rect& b = knob->bounds();
          LinkTarget t;
          t.at = {b.x + b.w / 2, b.y + b.h / 2};
          t.radius = b.w / 2;
          t.name = destination_name(model_.preset(), target_key(uid_, i));
          t.params = {target_key(uid_, i)};
          t.usable = {true};
          if (!data().enabled) t.note = "this module is bypassed";
          out.push_back(std::move(t));
        };
      }
      knobs_.push_back(&k);
    }
  }
  // An EQ and the waveshaper show their bypass in the way their curve is drawn.
  if (m.type != ModuleType::Eq && m.type != ModuleType::Shaper) shade_ = &add<Shade>(model_, uid_);
}

const ModuleData& ModuleCard::data() const {
  static const ModuleData gone;  // for the moment between a removal and the rebuild
  const ModuleData* m = find_module(model_.preset().rack, uid_);
  return m ? *m : gone;
}

void ModuleCard::on_layout() {
  const Rect& q = bounds_;
  more_->set_bounds({q.x + q.w - 40, q.y + 8, 28, 24});
  fold_->set_bounds({q.x + q.w - 72, q.y + 8, 28, 24});
  on_->set_bounds({q.x + q.w - 124, q.y + 8, 44, 24});
  if (algorithm_) {
    if (distortion_plot_) algorithm_->set_bounds({q.x + 14, q.y + kCardHeader + 8, kDistortionPlot, 24});
    else algorithm_->set_bounds({q.x + q.w - 244, q.y + 8, 112, 24});
  }
  if (eq_) {
    eq_->set_bounds({q.x + 16, q.y + 46, q.w - 32, q.h - 62});
    if (multi_peak_) {
      const double w = std::min(412.0, q.w - 32);
      multi_peak_->set_bounds({q.x + std::floor((q.w - w) / 2), q.y + q.h - 54, w, 44});
    }
  }
  if (shaper_) {
    // The plot fills the card; the dry / wet bar sits under it.
    const double plot = q.h - 46 - kPlotBottom;
    shaper_->set_bounds({q.x + 16, q.y + 46, q.w - 32, plot});
    mix_->set_bounds({q.x + 16, q.y + 46 + plot + 16, q.w - 32, 16});
  }
  if (chord_plot_) {
    chord_->set_bounds({q.x + 16, q.y + 48, 116, 24});
    follow_->set_bounds({q.x + 140, q.y + 48, 70, 24});
    root_->set_bounds({q.x + 216, q.y + 48, 74, 24});
    chord_shape_->set_bounds({q.x + 296, q.y + 48, 70, 24});
    chord_waterfall_->set_bounds({q.x + 372, q.y + 48, 80, 24});
    chord_plot_->set_bounds({q.x + 16, q.y + kChordPlotTop, q.w - 32, kChordPlot + kChordPianoHeight + 6});
    const double row = kKnobStep * static_cast<double>(knobs_.size());
    const double start = q.x + std::floor((q.w - row) / 2);
    for (std::size_t i = 0; i < knobs_.size(); ++i)
      knobs_[i]->place(start + kKnobStep / 2 + i * kKnobStep, q.y + kChordKnobY, kKnobRadius);
  } else if (distortion_plot_) {
    distortion_plot_->set_bounds({q.x + 14, q.y + kDistortionPlotTop, kDistortionPlot, kDistortionPlot});
    knobs_.front()->place(q.x + (14 + kDistortionPlot + q.w) / 2,
                          q.y + kDistortionPlotTop + kDistortionPlot / 2, kKnobRadius);
  } else {
    // The row of knobs is centred in the card, so a single knob sits in the middle.
    const double row = kKnobStep * static_cast<double>(knobs_.size());
    const double start = q.x + std::floor((q.w - row) / 2);
    for (std::size_t i = 0; i < knobs_.size(); ++i)
      knobs_[i]->place(start + kKnobStep / 2 + i * kKnobStep, q.y + kCardHeader + 32, kKnobRadius);
  }
  if (gate_scope_) gate_scope_->set_bounds({q.x + 12, q.y + 138, q.w - 24, q.h - 150});
  if (shade_) shade_->set_bounds({q.x + 1, q.y + kCardHeader, q.w - 2, q.h - kCardHeader - 1});
}

void ModuleCard::tick(double now) {
  Component::tick(now);
  if (!multi_peak_) return;
  const bool show = eq_ && eq_->multi_peak_band() >= 0;
  if (multi_peak_->visible != show) set_tree_visible(*multi_peak_, show);
}

void ModuleCard::scene(StaticScene& s) const { s.panels.push_back(bounds_); }

void ModuleCard::sprite_needs(SpriteNeeds& n) const {
  // Both heights, so that folding needs no new picture.
  for (const double h : {kCardHeader, card_height(data(), false)})
    n.cards.insert({static_cast<int>(bounds_.w), static_cast<int>(h)});
}

void ModuleCard::decorate(const Painter& p) const {
  // The grip: this bar moves the module.
  for (int c = 0; c < 2; ++c)
    for (int r = 0; r < 3; ++r) p.r.circle(bounds_.x + 15 + 5 * c, bounds_.y + 15 + 5 * r, 1.4, p.t.text_faint);
}

void ModuleCard::paint(const Painter& p) {
  const ModuleData& m = data();
  const std::string name = module_name(model_.preset().rack, uid_);
  p.label(bounds_.x + 32, bounds_.y + 24, name, 12, m.enabled ? p.t.text : p.t.text_dim, true);
  if (column_.dragged() == uid_) p.r.stroke(bounds_.grown(-1), kPanelCorner - 1, p.t.primary, 2);
}

void ModuleCard::hash(Hash& h) const {
  h.add(module_name(model_.preset().rack, uid_)).add(data().enabled).add(eq_ ? eq_->multi_peak_band() : -1);
}

bool ModuleCard::hit(double x, double y) const { return bounds_.contains(x, y) && y < bounds_.y + kCardHeader; }

bool ModuleCard::press(const MouseEvent& e) {
  if (e.button == MouseButton::Right) {
    open_menu(e.x, e.y);
    return true;
  }
  column_.begin_drag(uid_, e.x, e.y);
  return true;
}

void ModuleCard::drag(const MouseEvent& e) { column_.drag_to(e.x, e.y); }
void ModuleCard::release(const MouseEvent&) { column_.drop(); }
void ModuleCard::cancel() {
  column_.cancel_drag();
  hovered_ = false;
}
bool ModuleCard::dragging() const { return column_.dragged() == uid_; }

void ModuleCard::open_menu(double x, double y) {
  const Rack& rack = model_.preset().rack;
  const int at = module_index(rack, uid_);
  if (at < 0) return;
  EditorModel& model = model_;
  const int uid = uid_;
  std::vector<MenuItem> items;
  auto item = [&](const char* label, std::function<void()> action) {
    MenuItem m;
    m.label = label;
    m.action = std::move(action);
    items.push_back(std::move(m));
  };
  if (at > 0) item("Move up", [&model, uid, at] { model.send(Edit::move(uid, at - 1)); });
  if (at + 1 < rack.count) item("Move down", [&model, uid, at] { model.send(Edit::move(uid, at + 1)); });
  if (can_add(rack, data().type))
    item("Duplicate", [&model, uid] {
      const Rack& now = model.preset().rack;
      const int from = module_index(now, uid);
      if (from < 0) return;
      ModuleData copy = now.modules[from];
      copy.uid = next_uid(now);
      model.send(Edit::insert(copy, from + 1));
    });
  item("Remove", [&model, uid] { model.send(Edit::remove(uid)); });
  items.back().danger = true;
  items.back().separator = items.size() > 1;
  model_.open_menu(std::move(items), module_name(rack, uid_), x, y);
}

// ---- The oscillators ----

namespace {
constexpr double kMixBottom = 32;
}  // namespace

OscBlock::OscBlock(EditorModel& model) : model_(model) {
  id = "oscillators";
  rack_ = &add<OscRack>(model, true);
}

double OscBlock::height_for(double lane) {
  (void)lane;
  return OscRack::height_for(OscPanel::kCompactHeight) + kMixBottom;
}

void OscBlock::on_layout() {
  const Rect& q = bounds_;
  rack_->set_bounds({q.x, q.y, q.w, OscRack::height_for(OscPanel::kCompactHeight)});
}

OscAddRow::OscAddRow(EditorModel& model, const RackColumn& column) : model_(model), column_(column) {
  id = "oscillators.add";
  add_ = &add<AddOscillatorButton>(model);
}

void OscAddRow::on_layout() { add_->set_bounds({bounds_.x, bounds_.y + 2, AddOscillatorButton::kWidth, 24}); }

void OscAddRow::tick(double now) {
  const double target = column_.oscillator_fade();
  if (last_tick_ < 0) fade_ = target;
  else {
    const double dt = std::clamp(now - last_tick_, 0.0, 0.1);
    fade_ = approach(fade_, target, dt, kHoverRate);
    if (std::abs(fade_ - target) < 0.001) fade_ = target;
  }
  last_tick_ = now;
  add_->fade = fade_;
  add_->visible = fade_ > 0.001;  // not clickable once it has gone
}

void OscAddRow::paint(const Painter& p) {
  const double fade = fade_;
  if (fade <= 0.001) return;
  if (fade < 1.0) p.r.begin_opacity();
  p.label(add_->bounds().x + add_->bounds().w + 10, add_->bounds().y + 16, oscillator_count_text(model_.preset()), 10,
          p.t.text_dim, true);
  if (fade < 1.0) p.r.end_opacity(fade);
}

void OscAddRow::hash(Hash& h) const { h.add(model_.preset().osc_count); }

void OscAddRow::live_hash(Hash& h) const { h.add(static_cast<int>(fade_ * 100.0)); }

void OscBlock::paint(const Painter& p) {
  // The oscillators' outputs converge on the centre of the rack; one trail leads from there into
  // the first connector.
  const double rail = bounds_.x + kRail + 24;
  const Rect box = rack_->container();
  const double top = box.y + box.h, bottom = bounds_.y + bounds_.h;
  const double merge_y = std::min(bottom, top + 7), cx = box.x + box.w / 2;
  const Color wire = p.t.text.with(0.38);
  const auto outputs = rack_->visible_outputs();
  double left = cx, right = cx;
  const double bus_y = merge_y;
  for (const Point& output : outputs) {
    const Point branch[] = {{output.x, top}, {output.x, bus_y}};
    p.r.polyline(branch, 2, wire, 1.5);
  }
  const auto bus_outputs = rack_->bus_outputs();
  for (const Point& output : bus_outputs) {
    left = std::min(left, output.x);
    right = std::max(right, output.x);
  }
  if (!bus_outputs.empty()) {
    const Point bus[] = {{left, bus_y}, {right, bus_y}};
    p.r.polyline(bus, 2, wire, 1.5);
  }
  const Point trail[] = {{cx, merge_y}, {rail, merge_y}, {rail, bottom}};
  p.r.polyline(trail, 3, wire, 1.5);
}

void OscBlock::hash(Hash& h) const { h.add(model_.preset().osc_count).add(rack_->scroll_offset()); }

void AddOscillatorButton::paint(const Painter& p) {
  if (fade < 1.0) p.r.begin_opacity();
  Button::paint(p);
  if (fade < 1.0) p.r.end_opacity(fade);
}

void AddOscillatorButton::hash(Hash& h) const {
  Button::hash(h);
  h.add(static_cast<int>(fade * 100.0));
}

// ---- The rack of oscillators ----

OscStrip::OscStrip(EditorModel& model, bool compact) : ScrollView(model, "oscillators", true) {
  takes_every_wheel_ = !compact;  // the classic page has nothing else to scroll here
  const Patch& p = model.preset();
  for (int i = 0; i < std::clamp(p.osc_count, 0, kMaxOscs); ++i)
    cards_.push_back(&add<OscPanel>(model, p.osc_order[i], compact));
}

double OscStrip::card_width(double view) {
  const int columns = std::clamp(static_cast<int>((view + kGutter) / (kMinCard + kGutter)), 1, 3);
  return std::floor((view - (columns - 1) * kGutter) / columns);
}

double OscStrip::content_length() const {
  const double n = static_cast<double>(cards_.size());
  return n > 0 ? n * card_width(bounds_.w) + (n - 1) * kGutter : 0.0;
}

void OscStrip::place_content(const Rect& area) {
  const double width = card_width(bounds_.w);
  for (std::size_t i = 0; i < cards_.size(); ++i)
    cards_[i]->set_bounds({area.x + static_cast<double>(i) * (width + kGutter), area.y, width, area.h});
}

std::vector<Point> OscStrip::visible_outputs() const {
  std::vector<Point> outputs;
  const Rect view = content_view();
  for (const OscPanel* card : cards_) {
    const Rect& b = card->bounds();
    const double left = std::max(b.x, view.x);
    const double right = std::min(b.x + b.w, view.x + view.w);
    if (right > left) {
      const double x = std::clamp(b.x + b.w / 2, left, right);
      outputs.push_back({x, b.y + b.h});
    }
  }
  return outputs;
}

std::vector<Point> OscStrip::bus_outputs() const {
  std::vector<Point> outputs;
  const Rect view = content_view();
  for (const OscPanel* card : cards_) {
    const Rect& b = card->bounds();
    outputs.push_back({std::clamp(b.x + b.w / 2, view.x, view.x + view.w), b.y + b.h});
  }
  return outputs;
}

void OscStrip::paint(const Painter& p) {
  const Rect track{bounds_.x, bounds_.y + 3, bounds_.w, kMinimapHeight - 6};
  p.r.fill(track, 4, p.t.bg.with(0.65));
  const double length = std::max(bounds_.w, content_length());
  const double scale = length > 0 ? bounds_.w / length : 1;
  const double width = card_width(bounds_.w);
  const Patch& patch = model_.preset();
  for (std::size_t i = 0; i < cards_.size(); ++i) {
    const int osc = patch.osc_order[i];
    const double x = track.x + i * (width + kGutter) * scale;
    const double w = width * scale;
    const Color accent = p.t.accent(osc % 3 == 0 ? 1 : osc % 3 == 1 ? 2 : 0);
    const Rect card{x + 1, track.y + 3, std::max(0.0, w - 2), track.h - 6};
    // Half opacity; a disabled block keeps its lower share of that.
    p.r.fill(card, 2, accent.with(patch.osc[osc].enabled ? 0.35 : 0.13));
  }
  // The viewable area sits over the blocks, clearly visible.
  const double start = std::min<double>(offset(), std::max(0.0, length - bounds_.w));
  const Rect visible{track.x + start * scale, track.y, std::min(track.w, bounds_.w * scale), track.h};
  p.r.fill(visible, 4, p.t.text.with(holding() ? 0.18 : 0.12));
  p.r.stroke(visible, 4, p.t.text.with(holding() ? 0.55 : 0.4), 1.5);
}

void OscStrip::hash(Hash& h) const {
  ScrollView::hash(h);
  const Patch& patch = model_.preset();
  h.add(patch.osc_count);
  for (std::size_t i = 0; i < cards_.size(); ++i) {
    const int osc = patch.osc_order[i];
    h.add(osc).add(patch.osc[osc].enabled);
  }
}

AddOscillatorButton::AddOscillatorButton(EditorModel& model) : Button("+ ADD OSCILLATOR"), model_(model) {
  id = "osc.add";
  action = [this] { open_menu(); };
}

void AddOscillatorButton::open_menu() {
  std::vector<MenuItem> items;
  EditorModel& model = model_;
  if (free_osc_slot(model.preset()) < 0) {
    MenuItem full;
    full.label = "Limit of " + std::to_string(kMaxOscs) + " reached";
    items.push_back(std::move(full));
  } else {
    for (int kind = 1; kind < kOscKinds; ++kind) {
      MenuItem item;
      item.label = osc_type_name(static_cast<OscKind>(kind));
      item.separator = static_cast<OscKind>(kind) == OscKind::Sampler;
      item.action = [&model, kind] {
        const int slot = free_osc_slot(model.preset());
        if (slot < 0) return;
        // It goes last: the strip is shown at its end.
        model.choice("scroll.oscillators") = 1 << 20;
        model.send(Edit::add_osc(slot, static_cast<OscKind>(kind)));
      };
      items.push_back(std::move(item));
    }
  }
  model_.open_menu(std::move(items), "ADD OSCILLATOR", bounds_.x, bounds_.y + bounds_.h);
}

std::string oscillator_count_text(const Patch& p) {
  const std::string count = std::to_string(p.osc_count) + " / " + std::to_string(kMaxOscs);
  return p.osc_count >= kMaxOscs ? count + " MAX" : count;
}

OscRack::OscRack(EditorModel& model, bool compact) : model_(model), compact_(compact) {
  id = "oscillators.rack";
  if (!compact) add_ = &add<AddOscillatorButton>(model);
  strip_ = &add<OscStrip>(model, compact);
}

void OscRack::on_layout() {
  if (add_) add_->set_bounds({bounds_.x, bounds_.y, AddOscillatorButton::kWidth, 28});
  const Rect box = container();
  strip_->set_bounds({box.x + kInset, box.y + kTop, box.w - 2 * kInset, box.h - kTop - kBottom});
}

void OscRack::paint(const Painter& p) {
  const Rect box = container();
  p.r.fill(box, kPanelCorner, rgb(0x000000).with(p.t.light ? 0.07 : 0.30));
  p.r.stroke(box, kPanelCorner, p.t.text.with(0.08), 1);
  // The standard layout's block draws the branches (OscBlock::paint); drawing them here too
  // would double the strokes.
  if (!compact_)
    for (const Point& output : strip_->visible_outputs()) {
      const Point branch[] = {output, {output.x, box.y + box.h}};
      p.r.polyline(branch, 2, p.t.text.with(0.38), 1.5);
    }
  if (add_) {
    const double y = add_->bounds().y + 18;
    p.label(add_->bounds().x + add_->bounds().w + 12, y, oscillator_count_text(model_.preset()), 10, p.t.text_dim,
            true);
    if (strip_->max_offset() > 0)
      p.label(box.x + box.w - 4, y, "WHEEL OR DRAG THE BAR TO SCROLL", 9, p.t.text_faint, true, Align::Right);
  }
  if (model_.preset().osc_count == 0)
    p.label(box.x + box.w / 2, box.y + box.h / 2, "NO OSCILLATORS", 12, p.t.text_dim, true, Align::Center);
}

void OscRack::hash(Hash& h) const { h.add(model_.preset().osc_count).add(strip_->max_offset()).add(strip_->offset()); }

// ---- The ends ----

EndCard::EndCard(EditorModel& model, bool output) : model_(model), output_(output) {
  id = output ? "output" : "source";
  if (output || !kHasOscillatorPage) return;  // the effects build has no oscillators to edit
  edit_ = &add<Button>("EDIT", [this] { model_.show_page(Page::Oscillators); });
  edit_->id = "source.edit";
}

void EndCard::on_layout() {
  if (edit_) edit_->set_bounds({bounds_.x + bounds_.w - 140, bounds_.y + 14, 128, 24});
}

void EndCard::decorate(const Painter& p) const {
  p.r.fill({bounds_.x + 14, bounds_.y + 17, 4, 18}, 2, p.t.accent(output_ ? 1 : 0));
  p.label(bounds_.x + 28, bounds_.y + 30, output_ ? "OUTPUT" : (kHasOscillatorPage ? "OSCILLATORS" : "INPUT"), 12,
          p.t.text, true);
}

std::string EndCard::summary() const {
  if (output_) {
    char buf[48];
    std::snprintf(buf, sizeof buf, "MASTER %+.1f dB", -24.0 + 30.0 * model_.master());
    return buf;
  }
  if (!kHasOscillatorPage) return "audio input";
  const Patch& patch = model_.preset();
  if (patch.osc_count == 0) return "no oscillators";
  std::string out;
  for (int i = 0; i < std::min(patch.osc_count, kMaxOscs); ++i) {
    const int o = patch.osc_order[i];
    if (!patch.osc[o].enabled) continue;
    // The narrow column of the classic page has room for a few names.
    if (out.size() > 48) return out + "  + ...";
    out += (out.empty() ? "" : "  +  ") + osc_name(patch, o);
  }
  return out.empty() ? "all oscillators are off" : out;
}

void EndCard::paint(const Painter& p) {
  // In the narrow column of the classic page the summary goes under the title, clear of the EDIT button.
  if (bounds_.w < 380) p.label(bounds_.x + 28, bounds_.y + 46, summary(), 10, p.t.text_dim);
  else p.label(bounds_.x + 140, bounds_.y + 30, summary(), 10, p.t.text_dim);
}

void EndCard::hash(Hash& h) const { h.add(summary()); }

// ---- The wires ----

class ConnectorButton : public Button {
 public:
  explicit ConnectorButton(std::function<void()> action) : Button("", std::move(action)) {}
  void paint(const Painter& p) override {
    Button::paint(p);
    const double x = bounds_.x + bounds_.w / 2, y = bounds_.y + bounds_.h / 2;
    const Point horizontal[] = {{x - 4, y}, {x + 4, y}};
    const Point vertical[] = {{x, y - 4}, {x, y + 4}};
    p.r.polyline(horizontal, 2, p.t.text, 1.5);
    p.r.polyline(vertical, 2, p.t.text, 1.5);
  }
};

Connector::Connector(EditorModel& model, int position) : model_(model), position_(position) {
  id = "connector." + std::to_string(position);
  add_ = &add<ConnectorButton>([this] { open_menu(add_->bounds().x + add_->bounds().w + 4, add_->bounds().y); });
  add_->id = "insert." + std::to_string(position);
}

// Between rows the button sits on the rail; within a row it is centred between the cards.
void Connector::on_layout() {
  if (beside_) {
    add_->set_bounds({bounds_.x + std::floor(bounds_.w / 2) - 18,
                      bounds_.y + std::floor(bounds_.h / 2) - 10, 36, 20});
    return;
  }
  add_->set_bounds({bounds_.x + kRail + 24 - 18, bounds_.y + 6, 36, 20});
}

void Connector::paint(const Painter& p) {
  const Color wire = p.t.text.with(0.30);
  if (beside_) {
    // The button breaks the wire so it does not show through it.
    const double cy = bounds_.y + std::floor(bounds_.h / 2);
    const Rect button = add_->bounds();
    p.r.fill({bounds_.x, cy - 1, std::max(0.0, button.x - bounds_.x), 2}, 1, wire);
    const double right = button.x + button.w;
    p.r.fill({right, cy - 1, std::max(0.0, bounds_.x + bounds_.w - right), 2}, 1, wire);
    return;
  }
  // The rail down the left edge of the rack, where the signal enters each row.
  const double rail = bounds_.x + kRail + 24;
  const Rect button = add_->bounds();
  if (!wrapped_) p.r.fill({rail - 1, bounds_.y, 2, std::max(0.0, button.y - bounds_.y)}, 1, wire);
  const double below = button.y + button.h;
  p.r.fill({rail - 1, below, 2, std::max(0.0, bounds_.y + bounds_.h - below)}, 1, wire);
}

void Connector::open_menu(double x, double y) {
  const Rack& rack = model_.preset().rack;
  std::vector<MenuItem> items;
  EditorModel& model = model_;
  const int at = position_;
  auto offer = [&](const char* label, ModuleType type, int eq_mode) {
    if (!can_add(rack, type)) return;
    MenuItem item;
    item.label = label;
    item.action = [&model, type, eq_mode, at] {
      model.send(Edit::insert(make_module(type, next_uid(model.preset().rack), eq_mode), at));
    };
    items.push_back(std::move(item));
  };
  offer("EQ", ModuleType::Eq, kEqStereo);
  offer("Side EQ", ModuleType::Eq, kEqSide);
  offer("Waveshaper", ModuleType::Shaper, 0);
  offer("Distortion", ModuleType::Distortion, 0);
  offer("Clipper", ModuleType::Clipper, 0);
  offer("Phaser", ModuleType::Phaser, 0);
  offer("Flanger", ModuleType::Flanger, 0);
  offer("Delay", ModuleType::Delay, 0);
  offer("Space", ModuleType::Space, 0);
  offer("Tail gate", ModuleType::Gate, 0);
  offer("Pitch shift", ModuleType::PitchShift, 0);
  offer("Chord resonator", ModuleType::ChordResonator, 0);
  if (items.empty()) {
    MenuItem full;
    full.label = "The rack is full";
    items.push_back(std::move(full));
  }
  model_.open_menu(std::move(items), "ADD A MODULE", x, y);
}

// ---- The handle between the columns ----

// A short rounded grip, centred in the gutter.
void ColumnSplit::paint(const Painter& p) {
  const Color grip = (held_ || hovered_) ? p.t.primary : p.t.text.with(0.30);
  p.r.fill(this->grip(), 2.5, grip);
}

// ---- The rack ----

namespace {
// The return wire from the right of a row to its following insert button.
class RowReturn : public Component {
 public:
  void place(const Rect& row_end, const Rect& next, double rail) {
    start_ = {row_end.x + row_end.w, row_end.y + row_end.h / 2};
    end_ = {rail + 18, next.y + 16};
    const double right = start_.x + 6;
    set_bounds({std::min(end_.x, start_.x), start_.y, right - std::min(end_.x, start_.x), end_.y - start_.y});
  }
  void paint(const Painter& p) override {
    const Point wire[] = {start_, {start_.x + 6, start_.y}, {start_.x + 6, end_.y}, end_};
    p.r.polyline(wire, 4, p.t.text.with(0.30), 1.5);
  }
 private:
  Point start_{}, end_{};
};
}  // namespace

RackColumn::RackColumn(EditorModel& model) : ScrollView(model, "rack") {
  const Rack& rack = model.preset().rack;
  if (kHasOscillatorPage && !model.classic()) source_ = oscillators_ = &add<OscBlock>(model);
  else source_ = &add<EndCard>(model, false);
  for (int i = 0; i < rack.count; ++i) wrap_wires_.push_back(&add<RowReturn>());
  for (int i = 0; i <= rack.count; ++i) {
    connectors_.push_back(&add<Connector>(model, i));
    if (i < rack.count) cards_.push_back(&add<ModuleCard>(model, *this, rack.modules[i].uid));
  }
  output_ = &add<EndCard>(model, true);
}

double RackColumn::card_width_at(std::size_t i) const {
  const ModuleData* m = find_module(model_.preset().rack, cards_[i]->uid());
  return m ? std::min(card_width(*m), lane() - 12) : lane() - 12;
}

double RackColumn::card_height_at(std::size_t i) const {
  const ModuleData* m = find_module(model_.preset().rack, cards_[i]->uid());
  return m ? card_height(*m, cards_[i]->folded()) : kCardHeader;
}

// Modules go side by side while the next one still fits; otherwise they start a new row.
std::vector<Row> RackColumn::pack(double lane_width) const {
  lane_width = std::max(0.0, lane_width - 12);
  std::vector<Row> rows;
  for (std::size_t i = 0; i < cards_.size(); ++i) {
    const double w = std::min(card_width_at(i), lane_width), h = card_height_at(i);
    if (rows.empty() || rows.back().width + kBeside + kBesideShift + w > lane_width) {
      rows.push_back({{i}, w, h});
    } else {
      Row& row = rows.back();
      row.cards.push_back(i);
      row.width += kBeside + kBesideShift + w;
      row.height = std::max(row.height, h);
    }
  }
  return rows;
}

// The rack reads top to bottom, and within a row left to right. The wires between rows are
// full width (kConnector), the ones within a row are short (kBeside wide).
double RackColumn::content_length() const {
  const std::vector<Row> rows = pack(lane());
  double h = source_height(lane()) + kEndCard + (rows.size() + 1) * kConnector;
  for (const Row& row : rows) h += row.height;
  return h;
}

void RackColumn::place_content(const Rect& area) {
  const std::vector<Row> rows = pack(area.w);
  double y = area.y;
  auto put = [&](Component& c, double h) {
    c.set_bounds({area.x, y, area.w, h});
    y += h;
  };
  put(*source_, source_height(area.w));
  // Keep the add row while any oscillator block remains visible, then fade at the top edge.
  osc_fade_ = oscillators_ ? std::clamp((area.y + source_height(area.w) - kMixBottom - bounds_.y) / OscBlock::kFadeBand, 0.0, 1.0) : 0.0;
  for (Component* wire : wrap_wires_) wire->visible = false;
  if (rows.empty()) put(*connectors_[0], kConnector);
  for (const Row& row : rows) {
    // The wire before a row: connectors_[i] is the one in front of module i.
    Connector* into_row = connectors_[row.cards.front()];
    into_row->set_beside(false);
    into_row->set_wrapped(row.cards.front() != 0);
    put(*into_row, kConnector);
    // Rows start at the left edge; every card in a row shares its top edge.
    double x = area.x;
    for (std::size_t k = 0; k < row.cards.size(); ++k) {
      const std::size_t i = row.cards[k];
      if (k > 0) {
        connectors_[i]->set_beside(true);
        const double shared_height = std::min(card_height_at(row.cards[k - 1]), card_height_at(i));
        connectors_[i]->set_bounds({x, y, kBeside + kBesideShift, shared_height});
        x += kBeside + kBesideShift;
      }
      const double w = card_width_at(i);
      cards_[i]->set_bounds({x, y, w, card_height_at(i)});
      x += w;
    }
    y += row.height;
  }
  // The wire into the output.
  connectors_.back()->set_beside(false);
  connectors_.back()->set_wrapped(!rows.empty());
  put(*connectors_.back(), kConnector);
  for (const Row& row : rows) {
    const std::size_t last = row.cards.back();
    auto* wire = static_cast<RowReturn*>(wrap_wires_[last]);
    wire->visible = true;
    wire->place(cards_[last]->bounds(), connectors_[last + 1]->bounds(), area.x + kRail + 24);
  }
  put(*output_, kEndCard);
  for (ModuleCard* card : cards_)
    if (auto it = motions_.find(card->uid()); it != motions_.end()) it->second.to = card->bounds();
  apply_card_motion();
}

void RackColumn::begin_drag(int uid, double x, double y) {
  drag_uid_ = uid;
  moved_ = false;
  press_x_ = x_ = x;
  press_y_ = y_ = y;
}

void RackColumn::drag_to(double x, double y) {
  if (!drag_uid_) return;
  x_ = x;
  y_ = y;
  if (std::hypot(x - press_x_, y - press_y_) >= 4.0) moved_ = true;  // a click moves nothing
}

// The position among the other modules: a module counts as before the pointer when the pointer
// is below it, or level with it and to its right.
int RackColumn::drop_position() const {
  int at = 0;
  for (const ModuleCard* card : cards_) {
    if (card->uid() == drag_uid_) continue;
    const Rect& b = card->bounds();
    if (y_ > b.y + b.h || (y_ >= b.y && x_ > b.x + b.w / 2)) ++at;
  }
  return at;
}

void RackColumn::drop() {
  const int uid = dragged();
  const int to = drop_position();
  drag_uid_ = 0;
  if (uid && to != module_index(model_.preset().rack, uid)) model_.send(Edit::move(uid, to));
}

// Dragging near an edge scrolls.
void RackColumn::tick(double now) {
  const double dt = last_tick_ < 0 ? 0.0 : std::clamp(now - last_tick_, 0.0, 0.05);
  last_tick_ = now;
  if (!motions_.empty()) {
    motion_progress_ = std::clamp((now - motion_started_) / 0.36, 0.0, 1.0);
    apply_card_motion();
    if (motion_progress_ >= 1.0) motions_.clear();
  }
  if (!dragged()) return;
  const double above = bounds_.y + kAutoScrollEdge - y_;
  const double below = y_ - (bounds_.y + bounds_.h - kAutoScrollEdge);
  const double pull = above > 0 ? -above : std::max(0.0, below);
  if (pull == 0.0) return;
  const double by = std::clamp(pull / kAutoScrollEdge, -1.0, 1.0) * kAutoScrollSpeed * dt;
  scroll_to(offset() + (std::fabs(by) < 4 ? std::copysign(4.0, by) : by));
}

std::map<int, Rect> RackColumn::card_positions() const {
  std::map<int, Rect> positions;
  for (const ModuleCard* card : cards_) positions.emplace(card->uid(), card->bounds());
  return positions;
}

void RackColumn::animate_move_from(const std::map<int, Rect>& previous, double now) {
  motions_.clear();
  std::size_t order = 0;
  for (ModuleCard* card : cards_) {
    const auto found = previous.find(card->uid());
    const Rect target = card->bounds();
    if (found != previous.end() &&
        (std::fabs(found->second.x - target.x) > 0.5 || std::fabs(found->second.y - target.y) > 0.5)) {
      motions_.emplace(card->uid(), CardMotion{found->second, target, order++});
      card->set_bounds(found->second);
    }
  }
  motion_started_ = now;
  motion_progress_ = 0.0;
}

void RackColumn::apply_card_motion() {
  for (ModuleCard* card : cards_) {
    auto it = motions_.find(card->uid());
    if (it == motions_.end()) continue;
    const double delay = std::min(0.28, static_cast<double>(it->second.order) * 0.045);
    const double local = std::clamp((motion_progress_ - delay) / (1.0 - delay), 0.0, 1.0);
    const double e = ease_out(local);
    const Rect& a = it->second.from;
    const Rect& b = it->second.to;
    card->set_bounds({a.x + (b.x - a.x) * e, a.y + (b.y - a.y) * e,
                      a.w + (b.w - a.w) * e, a.h + (b.h - a.h) * e});
  }
}

void RackColumn::paint_overlay(const Painter& p) {
  const int uid = dragged();
  if (!uid) return;
  // Where it would go: a bar at the left edge of the module it would be put in front of, or at
  // the right edge of the last module.
  const int to = drop_position();
  std::vector<const ModuleCard*> others;
  for (const ModuleCard* card : cards_)
    if (card->uid() != uid) others.push_back(card);
  if (to != module_index(model_.preset().rack, uid) && !others.empty()) {
    const Rect& b = to < static_cast<int>(others.size()) ? others[to]->bounds() : others.back()->bounds();
    const double x = to < static_cast<int>(others.size()) ? b.x - 7 : b.x + b.w + 7;
    const Rect mark{x - 2, b.y, 4, b.h};
    p.r.fill(mark.grown(3), 5, p.t.primary.with(0.3));
    p.r.fill(mark, 2, p.t.primary);
  }
  const std::string name = module_name(model_.preset().rack, uid);
  const Size window = model_.window();
  const Rect tag{std::floor(std::clamp(x_ + 14, 6.0, window.w - 190.0)),
                 std::floor(std::clamp(y_ - 12, 6.0, window.h - 30.0)), 180, 26};
  p.r.fill(tag, 8, mix(p.t.panel, p.t.well, 0.5).with(0.94));
  p.r.stroke(tag, 8, p.t.primary, 1.2);
  p.label(tag.x + tag.w / 2, tag.y + 17, name, 11, p.t.text, true, Align::Center);
}

void RackColumn::hash(Hash& h) const {
  ScrollView::hash(h);
  h.add(dragged()).add(motion_progress_);
  if (dragged()) h.add(x_).add(y_);
}

}  // namespace zaagbaker::ui
