#include "ui/editor.h"
#include "ui/storage.h"

#include <algorithm>
#include <utility>
#include <cmath>
#include <cstdio>
#include <mutex>
#include <optional>

#include "rack/patch_io.h"
#include "rack/fxp.h"
#include "ui/modal.h"
#include "ui/number_field.h"
#include "version.h"
#include "ui/pages.h"
#include "ui/piano.h"
#include "ui/sample_dialog.h"
#include "ui/sample_library.h"
#include "ui/special_assignment.h"
#include "ui/widgets.h"

namespace zaagbaker::ui {
namespace {

constexpr double kDoubleClickSeconds = 0.4, kDoubleClickDistance = 6.0;

class SpecialAssignmentPopup : public Component {
 public:
  SpecialAssignmentPopup(EditorModel& model, const SpecialAssignment& assignment, Rect box)
      : model_(model), assignment_(assignment), provider_(special_assignment_provider(assignment.kind)) {
    id = "special.assignment.popup";
    set_bounds(box);
    const Rect content{box.x + 12, box.y + 8, box.w - 24, 100};
    auto& provider_content = add<Component>();
    provider_content.set_bounds(content);
    provider_.add_controls(provider_content, content, assignment_, model);
    // Added last, above every provider control, and owned by the keyboard rather than a provider.
    auto& remove = add<Button>("REMOVE", [&model, assignment] { model.remove_special_assignment(assignment); });
    remove.id = "special.assignment.remove";
    remove.set_bounds({box.x + box.w - 92, box.y + 70, 80, 28});
  }
  bool interactive() const override { return true; }
  bool press(const MouseEvent&) override { return true; }
  const SpecialAssignment& assignment() const { return assignment_; }
  void paint(const Painter& p) override {
    p.big_shadow(bounds_, 10, 10, 5, p.t.light ? 0.22 : 0.40);
    p.r.fill(bounds_, 10, mix(p.t.panel, p.t.text, 0.06));
    p.r.stroke(bounds_, 10, p.t.text.with(0.25), 1);
    provider_.render(p, {bounds_.x + 12, bounds_.y + 8, bounds_.w - 24, 100}, assignment_, model_.preset());
  }
  void hash(Hash& h) const override { h.add(assignment_.note).add(assignment_.kind); }
 private:
  EditorModel& model_;
  SpecialAssignment assignment_;
  const SpecialAssignmentProvider& provider_;
};

// Whether a modal is on its way out: it takes no input then.
bool fading_out(const Component* c) {
  const auto* modal = dynamic_cast<const Modal*>(c);
  return modal && modal->closing();
}

class EnvelopeFreezerButton : public Button {
 public:
  explicit EnvelopeFreezerButton(Editor& editor)
      : Button("ENVELOPE FREEZER", [&editor] { editor.start_envelope_freezer(); }) {}

  void paint(const Painter& p) override {
    Button::paint(p);
    const double cx = bounds_.x + bounds_.w / 2;
    const double cy = bounds_.y + bounds_.h / 2;
    p.sprite("icon/envelope-freezer", cx - 48, cy - 104, 0);
    p.label(cx, cy + 26, "Freeze all envelope values", 12, p.t.text_dim, false, Align::Center);
    p.label(cx, cy + 43, "at a given duty cycle", 12, p.t.text_dim, false, Align::Center);
    p.label(cx, cy + 60, "using a trigger key", 12, p.t.text_dim, false, Align::Center);
  }
};

class PitchBakerButton : public Button {
 public:
  explicit PitchBakerButton(Editor& editor) : Button("PITCH BAKER", [&editor] { editor.start_pitch_baker(); }) {}

  void paint(const Painter& p) override {
    Button::paint(p);
    const double cx = bounds_.x + bounds_.w / 2;
    const double cy = bounds_.y + bounds_.h / 2;
    p.sprite("icon/pitch-baker", cx - 48, cy - 104, 0);
    p.label(cx, cy + 26, "Bake the ideal note's sound", 12, p.t.text_dim, false, Align::Center);
    p.label(cx, cy + 43, "to a run of pitched keys", 12, p.t.text_dim, false, Align::Center);
    p.label(cx, cy + 60, "that keep time", 12, p.t.text_dim, false, Align::Center);
  }
};

class ZaagToolsDialog : public Modal {
 public:
  ZaagToolsDialog(Editor& editor, Size size) {
    id = "zaag.tools.dialog";
    set_bounds({0, 0, double(size.w), double(size.h)});
    auto& card = add<EnvelopeFreezerButton>(editor);
    card.id = "zaag.tools.freezer";
    card.set_bounds({48, 110, 240, 240});
    auto& baker = add<PitchBakerButton>(editor);
    baker.id = "zaag.tools.baker";
    baker.set_bounds({304, 110, 240, 240});
    auto& cancel = add<Button>("CANCEL", [&editor] { editor.close_zaag_tools(false); });
    cancel.id = "zaag.tools.cancel";
    cancel.set_bounds({double(size.w) - 180, 28, 132, 38});
  }
  void paint(const Painter& p) override {
    p.r.fill(bounds_, 0, p.t.bg);
    p.label(48, 55, "ZAAG TOOLS", 22, p.t.text, true);
  }
};

class FreezeWizardDialog : public Modal {
 public:
  FreezeWizardDialog(Editor& editor, Size size) : editor_(editor) {
    id = "zaag.freezer.dialog";
    set_bounds({0, 0, double(size.w), double(size.h)});
    const Component* original = editor.root().find("piano");
    const Rect keys = original ? original->bounds() : Rect{12, double(size.h) - 84, double(size.w) - 24, 72};
    const double width = std::min(620.0, double(size.w) - 24.0);
    box_ = {std::floor((size.w - width) / 2), keys.y - 246, width, 240};
    auto& mode = add<Button>("", [&editor] {
      if (auto* live = const_cast<LiveState*>(editor.live())) {
        live->freeze_audition_mode.store((live->freeze_audition_mode.load() + 1) % kFreezeAuditionModes);
        live->freeze_rejected_note.store(-1);
      }
    });
    mode.id = "zaag.freezer.mode";
    mode.label = [&editor] {
      static const char* names[kFreezeAuditionModes] = {"HELD NOTE", "EACH BEAT", "FROZEN", "OFF"};
      return std::string("AUDITION: ") +
             names[std::clamp(editor.live()->freeze_audition_mode.load(), 0, kFreezeAuditionModes - 1)];
    };
    mode.set_bounds({box_.x + 18, box_.y + 66, 180, 32});
    auto& slider = add<Slider>();
    slider.id = "zaag.freezer.slider";
    slider.name = "DUTY CYCLE";
    slider.norm = [&editor] { return std::clamp(editor.freezer_beat() / kEnvelopeOverrideBeats, 0.0, 1.0); };
    slider.value = [&editor] {
      char text[32];
      std::snprintf(text, sizeof text, "%.2f BT", editor.freezer_beat());
      return std::string(text);
    };
    slider.set = [&editor](double n) { editor.set_freezer_beat(n * kEnvelopeOverrideBeats); };
    slider_ = {box_.x + 18, box_.y + 116, box_.w - 36, 34};
    slider.set_bounds(slider_);
    auto& cancel = add<Button>("CANCEL", [&editor] { editor.close_zaag_tools(false); });
    cancel.id = "zaag.freezer.cancel";
    cancel.set_bounds({box_.x + box_.w - 202, box_.y + 198, 85, 30});
    auto& set = add<Button>("OKAY", [&editor] { editor.close_zaag_tools(true); });
    set.id = "zaag.freezer.okay";
    set.set_bounds({box_.x + box_.w - 105, box_.y + 198, 85, 30});
    auto& piano = add<Piano>(editor);
    piano.id = "zaag.freezer.piano";
    piano.set_bounds(keys);
  }
  void paint(const Painter& p) override {
    p.big_shadow(box_, 12, 26, 12, p.t.light ? 0.45 : 0.70);
    p.r.fill(box_, 12, mix(p.t.panel, p.t.text, 0.06));
    p.r.stroke(box_, 12, p.t.text.with(0.25), 1);
    p.label(box_.x + 18, box_.y + 25, "ENVELOPE FREEZER", 13, p.t.text, true);
    p.label(box_.x + 18, box_.y + 48, "Set the duty cycle, then press a key to assign it.", 11, p.t.text_dim);
    const LiveState* live = editor_.live();
    const auto capture = live->freeze_capture.load(std::memory_order_acquire);
    const int rejected = live->freeze_rejected_note.load();
    const bool off = live->freeze_audition_mode.load() == kFreezeAuditionOff;
    // Beat marks under the fader, numbered from 1 at its left edge.
    for (int beat = 0; beat < static_cast<int>(kEnvelopeOverrideBeats); ++beat) {
      const double x = slider_.x + slider_.w * beat / kEnvelopeOverrideBeats;
      char text[8];
      std::snprintf(text, sizeof text, "%d", beat + 1);
      p.label(x, slider_.y + slider_.h + 3, text, 8, p.t.text_faint, false,
              beat == 0 ? Align::Left : Align::Center);
    }
    const Rect notice{box_.x + 18, box_.y + 158, box_.w - 36, 30};
    p.r.fill(notice, 6, p.t.well);
    std::string message = "No assignment yet";
    if (capture) {
      static const char* names[] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
      const int note = freeze_capture_note(capture);
      const double beat = editor_.freezer_beat();
      const int whole = static_cast<int>(std::floor(beat));
      const int percent = std::min(99, static_cast<int>(std::lround((beat - whole) * 100.0f)));
      message = "Assign to " + std::string(names[note % 12]) + std::to_string(note / 12 - 1) +
                " - Freeze envelopes at Beat " + std::to_string(whole + 1) + " : " + std::to_string(percent) + "% duty cycle";
    }
    p.label(notice.x + 10, notice.y + 20, message, 10.5, capture ? p.t.primary : p.t.text_dim, true);
    if (off) p.label(box_.x + 210, box_.y + 87, "Off: select an audition mode to record.", 10, p.t.text_dim);
    else if (rejected >= 0) p.label(box_.x + 210, box_.y + 87, "No freezer can take that key.", 10, p.t.text_dim);
  }
  void hash(Hash& h) const override {
    const LiveState* live = editor_.live();
    h.add(live->freeze_capture.load()).add(live->freeze_rejected_note.load()).add(live->freeze_audition_mode.load())
        .add(editor_.freezer_beat());
  }
 private:
  Editor& editor_;
  Rect box_{};
  Rect slider_{};
};

// The name of a key, as the wizard writes it.
std::string bake_key_name(int note) {
  static const char* names[] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
  return std::string(names[note % 12]) + std::to_string(note / 12 - 1);
}

class PitchBakeDialog : public Modal {
 public:
  PitchBakeDialog(Editor& editor, Size size) : editor_(editor) {
    id = "zaag.baker.dialog";
    set_bounds({0, 0, double(size.w), double(size.h)});
    const Component* original = editor.root().find("piano");
    const Rect keys = original ? original->bounds() : Rect{12, double(size.h) - 84, double(size.w) - 24, 72};
    const double width = std::min(620.0, double(size.w) - 24.0);
    box_ = {std::floor((size.w - width) / 2), keys.y - 206, width, 196};
    const double field_w = (width - 36 - 24) / 3;
    const double top = box_.y + 70;
    const auto place = [&](NumberField& field, int column) {
      field.set_bounds({box_.x + 18 + column * (field_w + 12), top, field_w, 34});
    };
    auto& offset = add<NumberField>(
        "OFFSET FROM IDEAL", kBakeOffsetMin, kBakeOffsetMax,
        [&editor] {
          const BakeBlock d = editor.pitch_baker_draft();
          return d.anchor < 0 ? 0 : d.anchor - editor.preset().ideal_note;
        },
        [this](int v) {
          BakeBlock next = editor_.pitch_baker_draft();
          const int ideal = editor_.preset().ideal_note;
          next.anchor = ideal < 0 ? -1 : ideal + v;
          return offer(next);
        },
        true);
    offset.id = "zaag.baker.offset";
    offset.down().id = "zaag.baker.offset.down";
    offset.up().id = "zaag.baker.offset.up";
    place(offset, 0);
    auto& below = add<NumberField>(
        "KEYS BELOW", 0, kBakeMaxReach, [&editor] { return editor.pitch_baker_draft().below; },
        [this](int v) {
          BakeBlock next = editor_.pitch_baker_draft();
          next.below = v;
          return offer(next);
        });
    below.id = "zaag.baker.below";
    below.down().id = "zaag.baker.below.down";
    below.up().id = "zaag.baker.below.up";
    place(below, 1);
    auto& above = add<NumberField>(
        "KEYS ABOVE", 0, kBakeMaxReach, [&editor] { return editor.pitch_baker_draft().above; },
        [this](int v) {
          BakeBlock next = editor_.pitch_baker_draft();
          next.above = v;
          return offer(next);
        });
    above.id = "zaag.baker.above";
    above.down().id = "zaag.baker.above.down";
    above.up().id = "zaag.baker.above.up";
    place(above, 2);
    auto& cancel = add<Button>("CANCEL", [&editor] { editor.close_zaag_tools(false); });
    cancel.id = "zaag.baker.cancel";
    cancel.set_bounds({box_.x + box_.w - 202, box_.y + 150, 85, 30});
    auto& set = add<Button>("OKAY", [&editor] { editor.close_zaag_tools(true); });
    set.id = "zaag.baker.okay";
    set.set_bounds({box_.x + box_.w - 105, box_.y + 150, 85, 30});
    auto& piano = add<Piano>(editor);
    piano.id = "zaag.baker.piano";
    piano.set_bounds(keys);
  }
  void paint(const Painter& p) override {
    p.big_shadow(box_, 12, 26, 12, p.t.light ? 0.45 : 0.70);
    p.r.fill(box_, 12, mix(p.t.panel, p.t.text, 0.06));
    p.r.stroke(box_, 12, p.t.text.with(0.25), 1);
    p.label(box_.x + 18, box_.y + 25, "PITCH BAKER", 13, p.t.text, true);
    p.label(box_.x + 18, box_.y + 48, "Play the keys to hear them. Each holds for 4 beats, then repeats the 4th.", 11,
            p.t.text_dim);
    const LiveState* live = editor_.live();
    const BakeBlock d = editor_.pitch_baker_draft();
    const int ideal = editor_.preset().ideal_note;
    const Rect notice{box_.x + 18, box_.y + 112, box_.w - 36, 30};
    p.r.fill(notice, 6, p.t.well);
    std::string message = ideal < 0 ? "Set an ideal note first." : "There is no room for the keys.";
    Color color = p.t.text_dim;
    if (!reason_.empty()) {
      message = reason_;
      color = rgb(0xff5d6c);
    } else if (d.anchor >= 0) {
      message = "Keys " + bake_key_name(d.lo()) + " to " + bake_key_name(d.hi()) + " - " + bake_key_name(d.anchor) +
                " plays " + bake_key_name(ideal) + ", each key a semitone apart";
      color = p.t.primary;
    }
    p.label(notice.x + 10, notice.y + 20, message, 10.5, color, true);
    if (d.anchor >= 0) {
      const std::string state = live->bake_busy.load()
                                    ? "Baking " + std::to_string(baked_keys(d)) + " / " + std::to_string(d.count())
                                : live->bake_ready.load() ? "Samples ready."
                                                          : "Waiting for audio...";
      p.label(box_.x + 18, box_.y + 165, state, 10, p.t.text_dim);
    }
  }
  void hash(Hash& h) const override {
    const BakeBlock d = editor_.pitch_baker_draft();
    const LiveState* live = editor_.live();
    h.add(d.anchor).add(d.below).add(d.above).add(live->bake_ready.load()).add(live->bake_busy.load());
    h.add(baked_keys(d)).add(reason_);
  }
 private:
  // Takes the keys if the preset can have them: "" then, or the reason it cannot.
  std::string offer(const BakeBlock& next) {
    reason_ = editor_.set_pitch_baker_draft(next);
    return reason_;
  }
  int baked_keys(const BakeBlock& d) const {
    if (d.anchor < 0) return 0;
    int n = 0;
    for (int s = dsp::kBakeMaxReach - d.below; s <= dsp::kBakeMaxReach + d.above; ++s)
      n += editor_.live()->bake_progress[s].load() >= 1.0f;
    return n;
  }
  Editor& editor_;
  Rect box_{};
  std::string reason_;  // why the last change was refused, or ""
};

class MasterPitchDialog : public Modal {
 public:
  MasterPitchDialog(EditorModel& model, Size window) : model_(model), algorithm_(model.pitch_algorithm()) {
    id = "master.pitch.dialog";
    set_bounds({0, 0, static_cast<double>(window.w), static_cast<double>(window.h)});
    // As wide as the chosen method's controls need: the title needs the narrowest, two knobs the widest.
    const double width = algorithm_ == 2 ? 250 : 210;
    box_ = {std::floor((window.w - width) / 2), std::floor((window.h - 220.0) / 2), width, 220};
    auto& close = add<Button>("DONE", [&model] { model.close_pitch_settings(); });
    close.id = "master.pitch.dialog.close";
    close.set_bounds({box_.x + box_.w - 100, box_.y + box_.h - 42, 80, 26});
    if (algorithm_ == 1) {
      auto& lock = add<Button>("", [&model] {
        model.set_master_pitch_setting(1, model.master_pitch_setting(1) >= 0.5f ? 0.0f : 1.0f);
      });
      lock.id = "master.pitch.dialog.phase_lock";
      lock.label = [&model] { return model.master_pitch_setting(1) >= 0.5f ? "PHASE LOCK: ON" : "PHASE LOCK: OFF"; };
      lock.lit = [&model] { return model.master_pitch_setting(1) >= 0.5f; };
      lock.set_bounds({box_.x + (box_.w - 155) / 2, box_.y + 82, 155, 30});
    } else {
      auto knob = [&](int setting, const char* name, float min, float max, const char* unit, double x) {
        auto& k = add<Knob>();
        k.id = "master.pitch.dialog.setting" + std::to_string(setting);
        k.name = name;
        k.norm = [&model, setting, min, max] { return (model.master_pitch_setting(setting) - min) / (max - min); };
        k.set = [&model, setting, min, max](double n) { model.set_master_pitch_setting(setting, min + n * (max - min)); };
        k.value = [&model, setting, unit] {
          char text[48];
          std::snprintf(text, sizeof text, setting == 3 ? "%+.1f %s" : "%.0f %s", model.master_pitch_setting(setting), unit);
          return std::string(text);
        };
        k.bipolar = setting == 3;
        k.place(x, box_.y + 95, 22);
      };
      if (algorithm_ == 0) knob(0, "GRAIN", 10, 40, "ms", box_.x + box_.w / 2);
      else {
        knob(2, "TONALITY", 0, 20000, "Hz", box_.x + box_.w * 0.3);
        knob(3, "FORMANTS", -12, 12, "st", box_.x + box_.w * 0.7);
      }
    }
  }
  int algorithm() const { return algorithm_; }
  bool interactive() const override { return true; }
  bool press(const MouseEvent&) override { return true; }
  void paint(const Painter& p) override {
    p.r.fill(bounds_, 0, rgb(0x000000).with(0.58));
    p.r.fill(box_, 12, mix(p.t.panel, p.t.text, 0.06));
    p.r.stroke(box_, 12, p.t.text.with(0.25), 1);
    const char* name = algorithm_ == 0 ? "GRANULAR" : algorithm_ == 1 ? "PHASE VOCODER" : "SIGNALSMITH";
    p.label(box_.x + 22, box_.y + 30, "MASTER PITCH SETTINGS", 13, p.t.text, true);
    p.label(box_.x + 22, box_.y + 51, name, 10, p.t.primary, true);
  }
 private:
  EditorModel& model_;
  int algorithm_;
  Rect box_;
};

template <typename F>
void walk(Component& c, F&& f) {
  if (!c.visible) return;
  f(c);
  for (const auto& child : c.children()) walk(*child, f);
}

bool overlaps(const Rect& a, const Rect& b) {
  return b.w > 0 && b.h > 0 && a.x < b.x + b.w && b.x < a.x + a.w && a.y < b.y + b.h && b.y < a.y + a.h;
}

// Where the children of a component can be seen: its own area if it clips them, within what it
// is itself seen through. `storage` holds the result when it is a new rectangle.
const Rect* viewport_inside(const Component& c, const Rect* viewport, Rect& storage) {
  if (!c.clips_children()) return viewport;
  storage = c.bounds();
  if (viewport) {
    const double x = std::max(storage.x, viewport->x), y = std::max(storage.y, viewport->y);
    const double right = std::min(storage.x + storage.w, viewport->x + viewport->w);
    const double bottom = std::min(storage.y + storage.h, viewport->y + viewport->h);
    storage = {x, y, std::max(0.0, right - x), std::max(0.0, bottom - y)};
  }
  return &storage;
}

// What is on screen: f(component, viewport) for every visible component, where `viewport` is the
// scrolling area it is in (or null). Scrolled out of sight, a component is left out.
template <typename F>
void walk_shown(Component& c, F&& f, const Rect* viewport = nullptr) {
  if (!c.visible || (viewport && !overlaps(c.footprint().grown(kCardPad), *viewport))) return;
  f(c, viewport);
  Rect storage;
  const Rect* inner = viewport_inside(c, viewport, storage);
  for (const auto& child : c.children()) walk_shown(*child, f, inner);
}

// Whether the pointer can reach the children of a component.
bool open_to(const Component& c, double x, double y) { return !c.clips_children() || c.bounds().contains(x, y); }

// Scrolled wholly out of its area, a component takes no input, even where what it grips (a
// graph's points, a knob's rim) would reach back into sight.
bool gone(const Component& c, const Rect* viewport) { return viewport && !overlaps(c.bounds(), *viewport); }

// The component under the pointer that is drawn on top.
Component* topmost(Component& c, double x, double y, bool linking = false, const Rect* viewport = nullptr) {
  if (!c.visible || gone(c, viewport)) return nullptr;
  Rect storage;
  const Rect* inner = viewport_inside(c, viewport, storage);
  if (open_to(c, x, y))
    for (auto it = c.children().rbegin(); it != c.children().rend(); ++it)
      if (Component* found = topmost(**it, x, y, linking, inner)) return found;
  if (linking && !c.usable_while_linking()) return nullptr;
  return c.interactive() && c.hit(x, y) ? &c : nullptr;
}

// Offers a press from the top down; returns who took it. With `linking`, only to what stays
// usable in link mode.
Component* offer_press(Component& c, const MouseEvent& e, bool linking = false, const Rect* viewport = nullptr) {
  if (!c.visible || gone(c, viewport)) return nullptr;
  Rect storage;
  const Rect* inner = viewport_inside(c, viewport, storage);
  if (open_to(c, e.x, e.y))
    for (auto it = c.children().rbegin(); it != c.children().rend(); ++it)
      if (Component* taker = offer_press(**it, e, linking, inner)) return taker;
  // A scroll bar works in link mode too: destinations have to be brought into sight.
  if (linking && !c.usable_while_linking() && !c.clips_children()) return nullptr;
  return c.interactive() && c.hit(e.x, e.y) && c.press(e) ? &c : nullptr;
}

// Returns who took the wheel. With `views_only`, only scrolling areas are asked.
Component* offer_wheel(Component& c, const WheelEvent& e, bool views_only = false, const Rect* viewport = nullptr) {
  if (!c.visible || gone(c, viewport)) return nullptr;
  Rect storage;
  const Rect* inner = viewport_inside(c, viewport, storage);
  if (open_to(c, e.x, e.y))
    for (auto it = c.children().rbegin(); it != c.children().rend(); ++it)
      if (Component* taker = offer_wheel(**it, e, views_only, inner)) return taker;
  if (views_only && !c.clips_children()) return nullptr;
  return c.interactive() && c.hit(e.x, e.y) && c.wheel(e) ? &c : nullptr;
}

// While the wheel is turning a view, it stays with it: a point that scrolls under the pointer
// does not take it over.
constexpr double kWheelLatchSeconds = 0.35;

}  // namespace

Editor::Editor(EditorContext ctx, EditorHost* host)
    : ctx_(std::move(ctx)), host_(host), preset_(legacy::factory_patch(0)) {
  if (ctx_.community)
    library_ = std::make_unique<BrowserModel>(static_cast<BrowserHost&>(*this), ctx_.community, ctx_.community_url, config_dir());
  rebuild();
}

Editor::~Editor() {
  if (dialog_ && dialog_->id == "zaag.freezer.dialog" && ctx_.live) ctx_.live->freeze_setup.store(0);
  if (dialog_ && dialog_->id == "zaag.baker.dialog" && ctx_.live) ctx_.live->bake_preview.store(-1);
  if (capturing_ideal_note_ && ctx_.live) ctx_.live->ideal_note_capture.store(-2);
  if (browser_ && library_) library_->closed();  // no preview outlives the window
}

void Editor::drop_input() {
  drop_special_assignment_popup();
  menu_.reset();  // its actions refer to components
  drop_dialog();
  if (root_) walk(*root_, [](Component& c) { c.cancel(); });
  if (browser_) walk(*browser_, [](Component& c) { c.cancel(); });
  captured_ = nullptr;
  hovered_ = nullptr;
}

void Editor::rebuild() {
  // A non-page rebuild replaces the components referenced by any in-flight page tween.
  if (!page_motion_requested_) {
    page_motions_.clear();
    page_motion_active_ = false;
  }
  const std::map<int, Rect> move_from = std::move(pending_module_positions_);
  pending_module_positions_.clear();
  const bool rebuild_page_motion = page_motion_requested_;
  // A popover keeps its changes, but link mode stays: a resize or a page switch is not an answer.
  if (popover_) {
    popover_->commit();
    release_pointers(*popover_);
    popover_.reset();
  }
  close_inspector();
  drop_input();
  rebuild_wanted_ = false;
  wheeled_ = nullptr;
  built_shape_ = path_shape();
  root_ = std::make_unique<Component>();
  root_->set_bounds({0, 0, static_cast<double>(size_.w), static_cast<double>(size_.h)});
  build_page(*root_, *this, page(), size_);
  if (rebuild_page_motion) {
    page_motions_.clear();
    const auto& children = root_->children();
    for (std::size_t i = 2; i < children.size(); ++i) {
      Component* c = children[i].get();
      const Rect to = c->bounds();
      Rect from = to;
      from.x += page_motion_direction_ * 42.0;
      page_motions_.push_back({c, from, to});
      c->set_bounds(from);
    }
    page_motion_started_ = now_;
    page_motion_active_ = !page_motions_.empty();
    page_motion_requested_ = false;
  }
  if (!move_from.empty())
    if (auto* rack = dynamic_cast<RackColumn*>(root_->find("scroll.rack")))
      rack->animate_move_from(move_from, now_);
  if (!rebuild_page_motion) page_motion_requested_ = false;
  DrawerLinks links;
  links.theme = &theme_;
  links.changed = [this](bool commit) {
    if (host_) host_->settings_changed(commit);
  };
  links.scale_chosen = [this] {
    if (host_) host_->scale_chosen();
  };
  links.close = [this] { set_settings_open(false); };
  links.note = [this] { return note_; };
  links.behind = [this] {
    Hash h;
    h.add(page_).add(classic_).add(std::string(preset_.name)).add(built_shape_);
    for (const auto& [key, value] : choices_) h.add(key).add(value);
    return h.value();
  };
  links.window = [this] { return size_; };
  drawer_ = std::make_unique<SettingsDrawer>(std::move(links));
  drawer_->set_bounds(SettingsDrawer::rect_in(size_));
  drawer_->reset_closed();
  if (settings_open_) drawer_->set_open(true, now_);
  // Every component gets its own cached layer.
  int next = 0;
  walk(*root_, [&](Component& c) { c.layer = ++next; });
  if (link_env_ >= 0) make_link_bar();
  if (browser_) library_->touch();  // laid out again for this size, once the current event is done
}

void Editor::set_size(Size logical) {
  const Size s = clamp_size(logical);
  if (s == size_) return;
  size_ = s;
  rebuild();
  if (capturing_ideal_note_ && menu_ && !browser_)
    if (Component* piano = root_->find("piano")) menu_->spotlight_keyboard(piano->bounds(), size_);
}

void Editor::set_preset(const PresetData& preset) { set_patch(legacy::from_preset(preset)); }

void Editor::set_patch(const Patch& patch) {
  drop_special_assignment_popup();
  set_macro_preview(-1);
  finish_macro(false);
  popover_.reset();
  drop_input();
  stop_linking();
  preset_ = patch;
  previews_.clear();
  follow_path();
}

uint64_t Editor::path_shape() const {
  Hash h;
  for (int i = 0; i < preset_.rack.count; ++i) {
    const ModuleData& m = preset_.rack.modules[i];
    h.add(m.uid).add(m.type).add(m.eq.mode).add(m.eq.role);
  }
  for (int i = 0; i < std::clamp(preset_.osc_count, 0, kMaxOscs); ++i)
    h.add(preset_.osc_order[i]).add(preset_.osc[preset_.osc_order[i]].kind);
  h.add(preset_.osc_count);
  for (int i = 0; i < mod_count(preset_); ++i) {
    const int slot = mod_slot(preset_, i);
    h.add(slot).add(preset_.macro[slot]);
  }
  h.add(has_pitch_envelope(preset_));
  return h.add(preset_.rack.count).value();
}

void Editor::follow_path() {
  if (path_shape() != built_shape_) rebuild();
}

void Editor::show_page(Page page) {
  if (!kHasOscillatorPage) page = Page::Signal;  // the only page this build has
  if (page == page_) return;
  page_motion_direction_ = page == Page::Signal ? 1.0 : -1.0;
  page_motion_requested_ = true;
  page_ = page;
  if (!classic_) {
    page_motion_requested_ = false;  // nothing moves: it is kept for the classic layout
    return;
  }
  // The component asking for this is still running: rebuild when it is done.
  rebuild_wanted_ = true;
}

void Editor::set_settings_open(bool open) {
  if (open) drop_special_assignment_popup();
  if (open) {
    if (settings_open_ && drawer_->target_open()) return;
    close_popover();
    stop_linking();
    settings_open_ = true;
    drawer_->set_open(true, now_);
    drawer_->tick(now_ + 0.001);
  } else {
    if (!settings_open_ || !drawer_->target_open()) return;
    drawer_->set_open(false, now_);
  }
  if (menu_) menu_->close();
  if (hovered_) hovered_->leave();
  hovered_ = nullptr;
}

// ---- The synth ----

// Takes the preset the audio thread is using, when it changes (menu, host, automation).
void Editor::sync_preset() {
  if (!ctx_.live) return;
  const int index = ctx_.live->preset_index.load(std::memory_order_relaxed);
  const unsigned generation = ctx_.live->blob.generation.load(std::memory_order_acquire);
  if (index < 0 || index >= kFactoryCount) return;
  if (index == preset_index_ && generation == blob_generation_) return;
  // Only a library load keeps its file. A factory preset from the arrows, or a host state, has none.
  const bool from_library = !pending_path_.empty() && generation != blob_generation_;
  library_path_ = from_library ? pending_path_ : std::filesystem::path{};
  pending_path_.clear();
  // Whatever was held or pending belongs to the old preset.
  popover_.reset();  // without keeping or undoing: those links are gone
  drop_input();
  if (browser_) library_->touch();
  stop_linking();
  waiting_.clear();
  finish_macro(false);
  preset_ = legacy::factory_patch(index);
  preset_index_ = index;
  if (generation != blob_generation_) {
    // A state load: take the saved edits as well.
    std::lock_guard<std::mutex> lock(ctx_.live->blob.mu);
    preset_ = ctx_.live->blob.preset;
    baseline_ = ctx_.live->blob.has_baseline ? std::make_unique<Patch>(ctx_.live->blob.baseline) : nullptr;
    blob_generation_ = generation;
  }
  previews_.clear();
  load_samples();
  follow_path();
}

// ---- Samples ----

void Editor::load_samples() {
  if (ctx_.load_samples) ctx_.load_samples(preset_);
}

void Editor::refresh_samples() {
  previews_.clear();
  load_samples();
}

const SamplePreview& Editor::sample_preview(const std::string& reference) {
  const auto known = previews_.find(reference);
  if (known != previews_.end()) return known->second;
  SamplePreview preview;
  dsp::SampleWav wav;
  preview.status = load_sample(reference, &wav);
  if (preview.status == SampleStatus::Ready && !wav.samples.empty()) {
    const std::size_t frames = wav.samples.size() / wav.channels;
    preview.channels = wav.channels;
    preview.seconds = static_cast<double>(frames) / wav.sample_rate;
    constexpr std::size_t kStretches = 160;
    for (std::size_t i = 0; i < kStretches; ++i) {
      const std::size_t first = i * frames / kStretches;
      const std::size_t last = std::min(frames, std::max(first + 1, (i + 1) * frames / kStretches));
      float low = 0.0f, high = 0.0f;
      for (std::size_t k = first * wav.channels; k < last * wav.channels; ++k) {
        low = std::min(low, wav.samples[k]);
        high = std::max(high, wav.samples[k]);
      }
      preview.peaks.push_back({low, high});
    }
  }
  return previews_.emplace(reference, std::move(preview)).first->second;
}

void Editor::show_dialog(std::unique_ptr<Component> dialog) {
  drop_special_assignment_popup();
  if (dialog_) release_pointers(*dialog_);
  dialog_ = std::move(dialog);
  dialog_close_requested_ = dialog_rebuild_requested_ = false;
  int layer = 10000;
  walk(*dialog_, [&](Component& c) { c.layer = ++layer; });
}

void Editor::drop_dialog() {
  if (dialog_ && dialog_->id == "zaag.freezer.dialog" && ctx_.live) ctx_.live->freeze_setup.store(0);
  if (dialog_ && dialog_->id == "zaag.baker.dialog" && ctx_.live) ctx_.live->bake_preview.store(-1);
  if (dialog_) release_pointers(*dialog_);
  dialog_.reset();
  dialog_close_requested_ = dialog_rebuild_requested_ = false;
}

void Editor::follow_dialog() {
  if (!dialog_) return;
  if (dialog_close_requested_) {
    dialog_close_requested_ = false;
    // A modal fades out first; drop_dialog takes it down once it has.
    if (auto* modal = dynamic_cast<Modal*>(dialog_.get())) modal->close(now_);
    else drop_dialog();
  } else if (dialog_rebuild_requested_ && !fading_out(dialog_.get())) {
    if (auto* samples = dynamic_cast<SampleDialog*>(dialog_.get()))
      show_dialog(std::make_unique<SampleDialog>(*this, samples->slot(), size_, samples->message()));
    dialog_rebuild_requested_ = false;
  }
}

void Editor::open_sample_picker(int slot) {
  if (!has_osc(preset_, slot) || preset_.osc[slot].kind != OscKind::Sampler) return;
  if (menu_) menu_->close();
  close_popover();
  stop_linking();
  // The folder is there to be found, even before there is anything in it.
  std::error_code ec;
  if (!samples_dir().empty()) std::filesystem::create_directories(samples_dir(), ec);
  refresh_samples();
  choices_.erase("scroll.samples");
  show_dialog(std::make_unique<SampleDialog>(*this, slot, size_, std::string()));
  // The component asking is still running; the rest of this click is not for the dialog.
  menu_opened_ = false;
}

// Host automation (and our own parameter round trip) changes the host-parameter settings on the
// audio side. Copy those values into the editor, except for a control the user is dragging.
void Editor::pull_host_values() {
  if (macro_start_) return;
  const LiveState& live = *ctx_.live;
  const int held = captured_ ? captured_->held_key() : -1;
  for (int i = 0; i < kHostBindings; ++i) {
    const HostBinding& b = kHostBinding[i];
    const ModuleData* first = first_of(preset_.rack, b.type);
    // Not while the two sides disagree about which module that is (an edit on its way).
    if (!first || live.host_uid[i].load() != first->uid || held == target_key(first->uid, b.index)) continue;
    const float value = live.host_value[i].load();
    if (std::fabs(value - first->p[b.index]) > 1e-4f) find_module(preset_.rack, first->uid)->p[b.index] = value;
  }
}

// The override is a host parameter, so automation and the editor's own fader both reach us here.
void Editor::pull_override_values() {
  if (!ctx_.live) return;
  const LiveState& live = *ctx_.live;
  envelope_override_ = live.envelope_override_on.load(std::memory_order_relaxed);
  envelope_override_restart_ = live.envelope_override_restart.load(std::memory_order_relaxed);
  // Not while its fader is under the pointer: that would fight the drag.
  if (!captured_ || captured_->id != "env.override.slider")
    envelope_override_beats_ = live.envelope_override_beats.load(std::memory_order_relaxed);
}

void Editor::set_macro_preview(int slot) {
  if (ctx_.live) ctx_.live->macro_preview.store(slot, std::memory_order_relaxed);
}

void Editor::record_macro(int slot) {
  if (macro_start_ || !has_mod(preset_, slot) || !preset_.macro[slot]) return;
  close_popover();
  stop_linking();
  macro_start_ = std::make_unique<Patch>(preset_);
  macro_recording_ = slot;
  relayout();
}

void Editor::finish_macro(bool commit) {
  if (!macro_start_) return;
  const Patch& start = *macro_start_;
  Edit capture = Edit::of(EditKind::MacroCapture, macro_recording_);
  bool overflow = false;
  auto add = [&](int target, double delta) {
    if (!std::isfinite(delta) || std::abs(delta) <= 1e-6) return;
    if (capture.macro_count == kMacroTargets) { overflow = true; return; }
    capture.macro_routes[capture.macro_count++] = {macro_recording_, target, static_cast<float>(delta), 0};
  };
  if (commit) {
    for (int i = 0; i < start.rack.count; ++i) {
      const auto& a = start.rack.modules[i];
      const auto* b = find_module(preset_.rack, a.uid);
      if (!b) continue;
      if (a.type == ModuleType::Eq) {
        for (int j = 0; j < kEqBands && band_target(a, j) > 0; ++j) {
          const auto& from = a.eq.band[j];
          const auto& to = b->eq.band[j];
          if (!from.enabled) continue;
          const int key = band_target(a, j);
          add(key, (to.gain_db - from.gain_db) / 24.0);
          add(key + 1, std::log2(to.freq / from.freq) / 5.0);
          add(key + 2, std::log2(to.q / from.q) / 4.0);
        }
      } else {
        const auto& info = module_info(a.type);
        for (int j = 0; j < info.params; ++j)
          if (modulatable(a, j)) add(target_key(a.uid, j), (b->p[j] - a.p[j]) / info.param[j].mod_scale);
      }
    }
    for (int i = 0; i < kMaxOscs; ++i) {
      const auto& a = start.osc[i];
      const auto& b = preset_.osc[i];
      const double deltas[] = {b.level - a.level, (b.octave - a.octave) / 3.0, (b.semi - a.semi) / 12.0,
                               (b.fine - a.fine) / 100.0, (b.phase_deg - a.phase_deg) / 360.0,
                               a.kind == OscKind::Sub ? std::log2(b.lowpass_hz / a.lowpass_hz) / 5.0 : 0.0,
                               b.blend - a.blend, b.position - a.position};
      for (int j = 0; j < kOscTargets; ++j)
        if (valid_target(start, osc_target(i, j))) add(osc_target(i, j), deltas[j]);
    }
  }
  preset_ = start;
  macro_start_.reset();
  macro_recording_ = -1;
  relayout();
  int other_routes = 0;
  for (int i = 0; i < preset_.route_count; ++i) other_routes += preset_.routes[i].source != capture.uid;
  if (commit && (overflow || other_routes + capture.macro_count > kMaxRoutes)) {
    open_notice("MACRO NOT RECORDED", "Too many modulation targets. The previous macro was kept.");
    return;
  }
  if (commit && capture.macro_count) send(capture);
}

void Editor::send(const Edit& e) {
  if (macro_start_) {
    if (e.kind == EditKind::Param) {
      const auto* m = find_module(preset_.rack, e.uid);
      if (m && modulatable(*m, e.index) && m->type != ModuleType::Eq) apply_edit(preset_, e);
    } else if (e.kind == EditKind::Band) {
      const auto* m = find_module(preset_.rack, e.uid);
      if (m && e.index >= 0 && e.index < kEqBands && band_target(*m, e.index) > 0 && m->eq.band[e.index].enabled) {
        BandData b = m->eq.band[e.index];
        b.freq = e.band.freq;
        b.gain_db = e.band.gain_db;
        b.q = e.band.q;
        apply_edit(preset_, Edit::of_band(e.uid, e.index, b));
      }
    } else if (e.kind == EditKind::Oscillator && e.index >= kOscParamHighCut && e.index <= kOscParamLevel) {
      static constexpr int targets[] = {OscHighCut, OscBlend, OscPosition, OscOctave, OscSemitone, OscFine, OscPhase, OscLevel};
      if (e.uid >= 0 && e.uid < kMaxOscs && valid_target(preset_, osc_target(e.uid, targets[e.index - kOscParamHighCut])))
        apply_edit(preset_, e);
    }
    return;
  }
  const int old_pitch_modules = count_of(preset_.rack, ModuleType::PitchShift);
  if (e.kind == EditKind::Move && root_) {
    if (auto* rack = dynamic_cast<RackColumn*>(root_->find("scroll.rack")))
      pending_module_positions_ = rack->card_positions();
  }
  const int bound = e.kind == EditKind::Param ? host_binding(preset_.rack, e.uid, e.index) : -1;
  // A module that is new starts open, even if its number was that of a folded one before.
  if (e.kind == EditKind::Insert && !find_module(preset_.rack, e.module.uid))
    choices_.erase("fold." + std::to_string(e.module.uid));
  apply_edit(preset_, e);
  const ModuleData* edited = find_module(preset_.rack, e.uid);
  if (e.changes_layout() || (e.kind == EditKind::Param && edited && edited->type == ModuleType::PitchShift && e.index == 3))
    rebuild_wanted_ = true;  // the component asking is still running
  // Files are read before the edit goes, so they are there when the synth hears of them.
  if (e.kind == EditKind::OscSample || e.kind == EditKind::OscAdd || e.kind == EditKind::OscRemove) load_samples();
  if (ctx_.edits) flush_edits();
  const int new_pitch_modules = count_of(preset_.rack, ModuleType::PitchShift);
  if (new_pitch_modules != old_pitch_modules) pending_rack_latency_ = new_pitch_modules;
  // While a change of the rack still waits for room in the queue, a host parameter would reach
  // the synth ahead of it and could move another module: the value then goes down the queue.
  const bool rack_waiting =
      std::any_of(waiting_.begin(), waiting_.end(), [](const Edit& w) { return w.changes_layout(); });
  if (bound >= 0 && !rack_waiting) {
    // Host parameters go through the host, so they are automatable and the audio side gets
    // them back as parameter changes.
    if (ctx_.set_param) ctx_.set_param(kHostBinding[bound].id, host_normalise(bound, e.value));
    return;
  }
  if (!ctx_.edits) { report_rack_latency_if_ready(); return; }
  if (waiting_.empty() && ctx_.edits->push(e)) { report_rack_latency_if_ready(); return; }
  // The queue is full (the audio side is not running just now). Keep the newest of each item.
  waiting_.erase(std::remove_if(waiting_.begin(), waiting_.end(),
                                [&](const Edit& old) { return old.superseded_by(e); }),
                 waiting_.end());
  waiting_.push_back(e);
}

// A note from the piano. If the queue is full the note is dropped: the piano keeps no state of
// its own, so a dropped release cannot leave a note stuck (the synth ends it at the next note-off).
void Editor::play(int pitch, bool on, float velocity) {
  if (pitch < 0 || pitch > 127) return;
  if (on && capturing_ideal_note_ && ctx_.live) {
    int armed = -1;
    ctx_.live->ideal_note_capture.compare_exchange_strong(armed, pitch, std::memory_order_relaxed);
  }
  if (ctx_.notes) ctx_.notes->push(NoteEvent{pitch, on, velocity});
}

void Editor::drop_special_assignment_popup() {
  if (special_assignment_popup_) release_pointers(*special_assignment_popup_);
  special_assignment_popup_.reset();
  special_assignment_note_ = -1;
}

// Where the pointer may go and the popover stays: the popover, the key, and the gap between them
// (with a little room beside it), so that a slow move up from the key reaches the popover.
bool Editor::over_special_assignment_zone(double x, double y) const {
  if (!special_assignment_popup_) return false;
  const Rect box = special_assignment_popup_->bounds();
  if (box.contains(x, y) || special_assignment_key_.contains(x, y)) return true;
  return x >= box.x - 12 && x < box.x + box.w + 12 && y >= box.y + box.h && y < special_assignment_key_.y;
}

void Editor::hover_special_assignment(int note, Rect key) {
  if (dialog_ || browser_ || menu_open() || settings_open_ || link_env_ >= 0 || popover_) return;
  SpecialAssignment assignment{};
  if (!special_assignment_at(preset_, note, assignment)) {
    drop_special_assignment_popup();
    return;
  }
  if (special_assignment_popup_ && special_assignment_note_ == note) return;
  drop_special_assignment_popup();
  constexpr double width = 260, height = 110;
  const double x = std::clamp(key.x + key.w / 2 - width / 2, 0.0, std::max(0.0, size_.w - width));
  constexpr double kGap = 8;  // between the popover and the keyboard
  const Rect box{x, std::max(0.0, key.y - height - kGap), width, height};
  special_assignment_key_ = key;
  special_assignment_note_ = note;
  special_assignment_popup_ = std::make_unique<SpecialAssignmentPopup>(*this, assignment, box);
}

void Editor::remove_special_assignment(const SpecialAssignment& assignment) {
  SpecialAssignment current{};
  if (!special_assignment_at(preset_, assignment.note, current) || current.kind != assignment.kind) return;
  switch (assignment.kind) {
    case SpecialAssignmentKind::EnvelopeFreeze: send(Edit::of(EditKind::EnvelopeFreeze, assignment.note, 1, 0)); break;
    case SpecialAssignmentKind::PitchBake: send(Edit::of(EditKind::PitchBake, -1)); break;
  }
  defer([this] { drop_special_assignment_popup(); });
}

void Editor::edit_special_assignment(const SpecialAssignment& assignment) {
  SpecialAssignment current{};
  if (!special_assignment_at(preset_, assignment.note, current) || current.kind != assignment.kind) return;
  switch (assignment.kind) {
    case SpecialAssignmentKind::EnvelopeFreeze:
      defer([this, note = assignment.note] { drop_special_assignment_popup(); show_envelope_freezer(note); });
      break;
    case SpecialAssignmentKind::PitchBake: defer([this] { drop_special_assignment_popup(); show_pitch_baker(); }); break;
  }
}

void Editor::flush_edits() {
  std::size_t sent = 0;
  while (sent < waiting_.size() && ctx_.edits->push(waiting_[sent])) ++sent;
  waiting_.erase(waiting_.begin(), waiting_.begin() + static_cast<std::ptrdiff_t>(sent));
  report_rack_latency_if_ready();
}

void Editor::report_rack_latency_if_ready() {
  if (pending_rack_latency_ < 0 || !waiting_.empty()) return;
  const int count = std::exchange(pending_rack_latency_, -1);
  if (ctx_.set_rack_latency) ctx_.set_rack_latency(count);
}

// ---- Preset browser ----

void Editor::open_preset_menu(Rect) {
  drop_special_assignment_popup();
  if ((browser_ && !browser_closing_) || zaagbaker::kEffectsBuild) return;
  diagnostic_log(ctx_.diagnostics, "preset browser open begin");
  if (menu_) menu_->close();
  close_popover();
  stop_linking();
  finish_macro(false);
  if (!library_)
    library_.reset(new BrowserModel(static_cast<BrowserHost&>(*this), ctx_.community, ctx_.community_url, config_dir()));
  library_->tick(now_);
  library_->open();
  const double from = browser_ ? browser_opacity() : 0.0;
  browser_closing_ = false;
  browser_fade_started_ = now_;
  browser_fade_from_ = from;
  build_browser();
  diagnostic_log(ctx_.diagnostics, "preset browser open complete");
}

void Editor::open_preset_actions(Rect anchor) {
  std::vector<MenuItem> items(8);
  items[0].label = "Save preset";
  items[0].action = [this] { defer([this] {
    if (!library_path_.empty() && !is_factory_preset(library_path_)) {
      if (!save_preset_to(library_path_)) open_notice("SAVE FAILED", "The preset could not be saved.");
    } else {
      open_preset_menu({});
      if (library_) library_->open_form(Form::LocalDuplicate);
    }
  }); };
  items[1].label = "Revert preset";
  items[1].action = [this] { defer([this] {
    if (baseline_) apply_loaded(*baseline_, browser_base(), library_path_);
    else open_notice("CANNOT REVERT", "There is no saved preset to revert to.");
  }); };
  items[2].label = "Duplicate preset";
  items[2].action = [this] { defer([this] {
    std::filesystem::path file;
    std::string why;
    if (duplicate_user_preset(preset_, browser_base(), &file, &why)) {
      save_local_preview(file, preset_, browser_base());
      load_preset_file(file);
    } else open_notice("DUPLICATE FAILED", why);
  }); };
  items[3].label = "Rename preset";
  if (!library_path_.empty()) items[3].action = [this] { defer([this] {
    open_preset_menu({});
    if (library_) library_->open_form(Form::LocalRename);
  }); };
  // Cloning overwrites the other preset, so each asks first.
  items[4].label = "Clone preset A to B";
  items[4].action = [this] { defer([this] { confirm_clone_ab(0); }); };
  items[5].label = "Clone preset B to A";
  items[5].action = [this] { defer([this] { confirm_clone_ab(1); }); };
  items[6].label = "Theme Settings";
  items[6].separator = true;
  items[6].action = [this] { defer([this] { open_settings(); }); };
  items[7].label = "About";
  items[7].separator = true;
  items[7].action = [this] { defer([this] { open_about(); }); };
  if (zaagbaker::kEffectsBuild) items = {items[6], items[7]};
  open_menu(std::move(items), "PRESET", anchor.x, anchor.y + anchor.h + 4);
}

void Editor::build_browser() {
  if (browser_) release_pointers(*browser_);
  browser_ = std::make_unique<PresetBrowser>(*this, *library_, size_);
  int layer = 20000;
  walk(*browser_, [&](Component& c) { c.layer = ++layer; });
  // What is under the pointer is lit at once.
  walk(*browser_, [&](Component& c) { c.tick(now_); });
  if (!captured_) set_hovered(hover_target(pointer_x_, pointer_y_), pointer_x_, pointer_y_);
}

void Editor::follow_browser() {
  if (!browser_ || browser_->built() == library_->revision()) return;
  // Not while something in it is held: a scroll bar being dragged stays itself.
  if (captured_) {
    bool inside = false;
    walk(*browser_, [&](Component& c) { inside = inside || &c == captured_; });
    if (inside) return;
  }
  build_browser();
}

void Editor::drop_browser() {
  if (!browser_ || browser_closing_) return;
  diagnostic_log(ctx_.diagnostics, "preset browser close");
  browser_fade_from_ = browser_opacity();
  browser_fade_started_ = now_;
  browser_closing_ = true;
  release_pointers(*browser_);
  if (hovered_ == browser_.get()) hovered_ = nullptr;
  if (captured_ == browser_.get()) captured_ = nullptr;
  library_->closed();
}

double Editor::browser_opacity() const {
  const double t = std::clamp((now_ - browser_fade_started_) / 0.20, 0.0, 1.0);
  return browser_closing_ ? browser_fade_from_ * (1.0 - t) : browser_fade_from_ + (1.0 - browser_fade_from_) * t;
}

// Asked for by a component of the browser, so it is taken down once that is done.
void Editor::browser_close() {
  defer([this] { drop_browser(); });
}

int Editor::browser_base() const { return std::clamp(preset_index_, 0, kFactoryCount - 1); }

void Editor::browser_load_file(const std::filesystem::path& file) {
  defer([this, file] { load_preset_file(file); });
}

void Editor::browser_load_patch(const Patch& patch, int base) {
  defer([this, copy = std::make_shared<Patch>(patch), base] { apply_loaded(*copy, base, {}); });
}

bool Editor::browser_save(bool as_new) {
  if (!as_new && !library_path_.empty() && !is_factory_preset(library_path_)) return save_preset_to(library_path_);
  return save_as_new();
}

std::string Editor::browser_local_name_error(const std::string& name, bool rename) const {
  if (rename && library_path_.empty()) return "Duplicate this community preset before renaming it.";
  const auto folder = library_path_.empty() || (!rename && is_factory_preset(library_path_))
                          ? user_presets_dir() : library_path_.parent_path();
  return preset_name_error(folder, name, rename ? library_path_ : std::filesystem::path{});
}

bool Editor::browser_save_local_named(const std::string& name, bool rename, std::string* why) {
  const std::string error = browser_local_name_error(name, rename);
  if (!error.empty()) { if (why) *why = error; return false; }
  const auto folder = library_path_.empty() || (!rename && is_factory_preset(library_path_))
                          ? user_presets_dir() : library_path_.parent_path();
  const auto target = preset_named_path(folder, name);
  Patch named = preset_;
  named.name = fxp::detail::stable_name(name);
  std::optional<Patch> renamed_saved;
  if (rename) {
    renamed_saved = read_preset(library_path_);
    if (!renamed_saved) { if (why) *why = "The saved preset could not be read."; return false; }
    renamed_saved->name = named.name;
    std::error_code ec;
    std::filesystem::create_hard_link(library_path_, target, ec);
    if (ec) { if (why) *why = "The preset could not be renamed; the destination may already exist."; return false; }
    if (!std::filesystem::remove(library_path_, ec) || ec) {
      std::error_code ignored;
      std::filesystem::remove(target, ignored);
      if (why) *why = "The preset could not be renamed: its old file could not be removed.";
      return false;
    }
  } else if (!save_new_preset(target, named, browser_base())) {
    if (why) *why = "The preset could not be saved; the destination may already exist.";
    return false;
  }
  if (rename) {
    auto old_audio = library_path_; old_audio.replace_extension(".wav");
    auto new_audio = target; new_audio.replace_extension(".wav");
    std::error_code ec;
    if (std::filesystem::is_regular_file(old_audio, ec)) std::filesystem::rename(old_audio, new_audio, ec);
    if (ec) save_local_preview(target, *renamed_saved, browser_base());
  } else {
    save_local_preview(target, named, browser_base());
  }
  apply_loaded(named, browser_base(), target);
  if (renamed_saved) remember_baseline(*renamed_saved);
  return true;
}

void Editor::browser_confirm(const std::string& message, const std::string& yes, std::function<void()> act) {
  open_confirmation(message, "Cancel", yes, std::move(act));
}

void Editor::browser_open_url(const std::string& url) {
  if (host_) host_->open_url(url);
}

void Editor::browser_copy(const std::string& text) {
  if (host_) host_->copy_text(text);
}

PreviewPlayer* Editor::browser_preview() { return ctx_.live ? &ctx_.live->audio_preview : nullptr; }

void Editor::browser_sound_preview(int note, int bpm) {
  if (!ctx_.live) return;
  // The audio thread starts a preview from each new generation, so the values go in first.
  ctx_.live->preview_note.store(note, std::memory_order_relaxed);
  ctx_.live->preview_bpm.store(bpm, std::memory_order_relaxed);
  ctx_.live->preview_generation.fetch_add(1, std::memory_order_release);
}

bool Editor::editing_link() const {
  for (const auto& in : inspectors_)
    if (in->editing()) return true;
  return false;
}

bool Editor::wants_text() const { return browser_open() || editing_link(); }

bool Editor::key(const KeyEvent& e) {
  if (e.key == Key::Escape) return escape();
  if (!menu_) {
    for (auto it = inspectors_.rbegin(); it != inspectors_.rend(); ++it)
      if ((*it)->editing()) return (*it)->key(e);
  }
  if (menu_ && !menu_->closing()) return browser_ != nullptr;  // a question waits for its answer
  if (!browser_ || dialog_) return false;
  if (browser_closing_ || library_->form_leaving()) return true;
  return library_->key(e);
}

void Editor::save_local_preview(const std::filesystem::path& file, const Patch& patch, int base) {
  if (ctx_.render_local_preview && !ctx_.render_local_preview(file, patch, base))
    defer([this] { open_notice("PREVIEW FAILED", "The preset was saved, but its preview could not be generated. Any existing preview may be out of date."); });
}

bool Editor::save_preset_to(const std::filesystem::path& file) {
  diagnostic_log(ctx_.diagnostics, "preset save begin");
  const int base = browser_base();
  if (!save_preset(file, macro_start_ ? *macro_start_ : preset_, base)) {
    diagnostic_log(ctx_.diagnostics, "preset save failed");
    return false;
  }
  save_local_preview(file, macro_start_ ? *macro_start_ : preset_, base);
  library_path_ = file;
  remember_baseline(macro_start_ ? *macro_start_ : preset_);
  diagnostic_log(ctx_.diagnostics, "preset save complete");
  return true;
}

bool Editor::save_as_new() {
  std::filesystem::path file;
  if (!duplicate_user_preset(macro_start_ ? *macro_start_ : preset_, browser_base(), &file, nullptr)) return false;
  save_local_preview(file, macro_start_ ? *macro_start_ : preset_, browser_base());
  load_preset_file(file);
  return true;
}

// A preset from the library becomes the patch, in the editor and in the synth.
void Editor::load_preset_file(const std::filesystem::path& path) {
  diagnostic_log(ctx_.diagnostics, "preset load begin");
  int base = 0;
  std::string why;
  const std::optional<Patch> loaded = read_preset(path, &base, &why);
  if (!loaded) {  // nothing changes, and the user is told
    diagnostic_log(ctx_.diagnostics, "preset load failed");
    // The file's name, cut to the width of the box (never inside a UTF-8 sequence).
    std::string name = path.filename().string();
    if (name.size() > 60) {
      std::size_t to = 57;
      while (to > 0 && (static_cast<unsigned char>(name[to]) & 0xC0) == 0x80) --to;
      name = name.substr(0, to) + "...";
    }
    open_notice("PRESET NOT LOADED", "Couldn't load " + name + "\n" + why);
    return;
  }
  apply_loaded(*loaded, base, path);
  diagnostic_log(ctx_.diagnostics, "preset load complete");
}

void Editor::apply_loaded(const Patch& patch, int base, const std::filesystem::path& file) {
  const Patch copy = patch;  // patch may be the baseline that is replaced below
  remember_baseline(copy);
  const int pitch_modules_before = count_of(preset_.rack, ModuleType::PitchShift);
  set_patch(copy);
  if (ctx_.load_patch) {
    pending_path_ = file;  // the synth's hand-over (sync_preset) makes it the current file
    // A preset without a file must not keep the previous one's.
    if (file.empty()) library_path_.clear();
    ctx_.load_patch(copy, base);
  } else {
    library_path_ = file;
  }
  const int pitch_modules = count_of(preset_.rack, ModuleType::PitchShift);
  if (pitch_modules != pitch_modules_before) pending_rack_latency_ = pitch_modules;
  report_rack_latency_if_ready();
  if (browser_) library_->touch();
}

void Editor::remember_baseline(const Patch& patch) {
  baseline_ = std::make_unique<Patch>(patch);
  if (ctx_.set_baseline) ctx_.set_baseline(patch);
}

void Editor::step_preset(int by) {
  if (!library_) {
    library_.reset(new BrowserModel(static_cast<BrowserHost&>(*this), ctx_.community, ctx_.community_url, config_dir()));
    library_->open();
  }
  library_->step_preset(by);
}

double Editor::master() const {
  return ctx_.live ? ctx_.live->master_norm.load(std::memory_order_relaxed) : master_;
}

double Editor::master_pitch() const {
  return ctx_.live ? ctx_.live->master_pitch_norm.load(std::memory_order_relaxed) : master_pitch_;
}
void Editor::set_master_pitch(double norm) {
  master_pitch_ = norm;
  if (ctx_.set_param) ctx_.set_param(kParamMasterPitch, norm);
}
double Editor::effective_pitch() const {
  return ctx_.live ? ctx_.live->effective_pitch_norm.load(std::memory_order_relaxed) : master_pitch_;
}
double Editor::key_glide() const {
  return ctx_.live ? ctx_.live->key_glide_norm.load(std::memory_order_relaxed) : key_glide_;
}
void Editor::set_key_glide(double norm) {
  key_glide_ = std::clamp(norm, 0.0, 1.0);
  if (ctx_.set_param) ctx_.set_param(kParamKeyGlide, key_glide_);
}
bool Editor::envelope_override() const {
  return ctx_.live ? ctx_.live->envelope_override_on.load(std::memory_order_relaxed) : envelope_override_;
}
void Editor::set_envelope_override(bool on) {
  envelope_override_ = on;
  if (ctx_.live) ctx_.live->envelope_override_on.store(on, std::memory_order_relaxed);
  if (ctx_.set_param) ctx_.set_param(kParamEnvelopeOverrideOn, on ? 1.0 : 0.0);
}
double Editor::envelope_override_beats() const {
  return ctx_.live ? ctx_.live->envelope_override_beats.load(std::memory_order_relaxed) : envelope_override_beats_;
}
bool Editor::envelope_override_restart() const {
  return ctx_.live ? ctx_.live->envelope_override_restart.load(std::memory_order_relaxed) : envelope_override_restart_;
}
void Editor::set_envelope_override_restart(bool on) {
  envelope_override_restart_ = on;
  if (ctx_.live) ctx_.live->envelope_override_restart.store(on, std::memory_order_relaxed);
  if (ctx_.set_param) ctx_.set_param(kParamEnvelopeOverrideRestart, on ? 1.0 : 0.0);
}
void Editor::set_envelope_override_beats(double beats) {
  envelope_override_beats_ = std::clamp(beats, 0.0, kEnvelopeOverrideBeats);
  if (ctx_.live)
    ctx_.live->envelope_override_beats.store(static_cast<float>(envelope_override_beats_), std::memory_order_relaxed);
  if (ctx_.set_param)
    ctx_.set_param(kParamEnvelopeOverride, envelope_override_beats_ / kEnvelopeOverrideBeats);
}
bool Editor::key_mapped_pitch() const {
  return ctx_.live ? ctx_.live->key_mapped_pitch.load(std::memory_order_relaxed) : key_mapped_pitch_;
}
void Editor::set_key_mapped_pitch(bool enabled) {
  key_mapped_pitch_ = enabled;
  if (ctx_.set_param) ctx_.set_param(kParamKeyMappedPitch, enabled ? 1.0 : 0.0);
}
bool Editor::key_legato() const {
  return ctx_.live ? ctx_.live->key_legato.load(std::memory_order_relaxed) : key_legato_;
}
void Editor::set_key_legato(bool enabled) {
  key_legato_ = enabled;
  if (ctx_.set_param) ctx_.set_param(kParamKeyLegato, enabled ? 1.0 : 0.0);
}
int Editor::pitch_algorithm() const {
  return ctx_.live ? ctx_.live->pitch_algorithm.load(std::memory_order_relaxed) : pitch_algorithm_;
}
void Editor::set_pitch_algorithm(int algorithm) {
  pitch_algorithm_ = std::clamp(algorithm, 0, 2);
  if (ctx_.set_param) ctx_.set_param(kParamPitchAlgorithm, pitch_algorithm_ / 2.0);
}
float Editor::master_pitch_setting(int i) const {
  if (i < 0 || i >= kMasterPitchSettings) return 0.0f;
  return ctx_.live ? ctx_.live->pitch_settings[i].load(std::memory_order_relaxed) : pitch_settings_[i];
}
void Editor::set_master_pitch_setting(int i, float value) {
  if (i < 0 || i >= kMasterPitchSettings || !std::isfinite(value)) return;
  static constexpr float lo[] = {10, 0, 0, -12}, hi[] = {40, 1, 20000, 12};
  value = std::clamp(value, lo[i], hi[i]);
  pitch_settings_[i] = value;
  if (ctx_.set_param) ctx_.set_param(kMasterSettingIds[i], (value - lo[i]) / (hi[i] - lo[i]));
}
void Editor::open_pitch_settings() {
  if (menu_) menu_.reset();
  stop_linking();
  show_dialog(std::make_unique<MasterPitchDialog>(*this, size_));
}
void Editor::close_pitch_settings() { dialog_close_requested_ = true; }
void Editor::set_master(double norm) {
  master_ = norm;
  if (ctx_.set_param) ctx_.set_param(kParamMaster, norm);
}

void Editor::tick(double now) {
  now_ = now;
  if (capturing_ideal_note_ && ctx_.live) {
    if (!menu_ || menu_->closing()) {
      ctx_.live->ideal_note_capture.store(-2, std::memory_order_relaxed);
      capturing_ideal_note_ = false;
    } else {
      const int note = ctx_.live->ideal_note_capture.load(std::memory_order_relaxed);
      if (note >= 0 && note <= 127) {
        ctx_.live->ideal_note_capture.store(-2, std::memory_order_relaxed);
        capturing_ideal_note_ = false;
        send(Edit::of(EditKind::IdealNote, 0, 0, static_cast<float>(note)));
        menu_->close();
      }
    }
  }
  if (!deferred_.empty()) {
    std::vector<std::function<void()>> work = std::move(deferred_);
    deferred_.clear();
    for (auto& f : work) f();
  }
  if (ctx_.live && ctx_.notify_latency_change) {
    const unsigned generation = ctx_.live->latency_generation.load(std::memory_order_acquire);
    if (generation != latency_generation_) {
      latency_generation_ = generation;
      ctx_.notify_latency_change();
    }
  }
  sync_preset();
  if (ctx_.live) {
    pull_host_values();
    pull_override_values();
  }
  if (ctx_.edits) flush_edits();
  if (ctx_.live && page() == Page::Signal) {
    for (int i = 0; i < kMaxModules; ++i) {
      const auto& tap = ctx_.live->eq_taps[i];
      const int uid = tap.uid.load(std::memory_order_acquire);
      if (uid != spectrum_uids_[i]) {
        spectra_[i].reset();
        spectrum_uids_[i] = uid;
      }
      if (uid) spectra_[i].update(tap.left, sample_rate(), &tap.right);
    }
  }
  if (ctx_.live && now_ >= next_guess_) {
    next_guess_ = now_ + 0.25;
    note_guess_.update(ctx_.live->output_tap, sample_rate());
  }
  if (rebuild_wanted_) rebuild();
  follow_dialog();
  if (dialog_) {
    if (auto* modal = dynamic_cast<Modal*>(dialog_.get()); modal && modal->done(now)) {
      drop_dialog();
    } else if (auto* pitch = dynamic_cast<MasterPitchDialog*>(dialog_.get());
               pitch && pitch->algorithm() != pitch_algorithm() && !fading_out(pitch)) {
      show_dialog(std::make_unique<MasterPitchDialog>(*this, size_));
    }
  }
  if (dialog_) walk(*dialog_, [&](Component& c) { c.tick(now); });
  walk(*root_, [&](Component& c) { c.tick(now); });
  walk(*drawer_, [&](Component& c) { c.tick(now); });
  if (settings_open_ && drawer_->settled_closed()) settings_open_ = false;
  if (page_motion_active_) {
    const double t = std::clamp((now - page_motion_started_) / 0.30, 0.0, 1.0);
    const double e = ease_out(t);
    for (const PageMotion& m : page_motions_)
      if (m.component)
        m.component->set_bounds({m.from.x + (m.to.x - m.from.x) * e,
                                 m.from.y + (m.to.y - m.from.y) * e,
                                 m.from.w + (m.to.w - m.from.w) * e,
                                 m.from.h + (m.to.h - m.from.h) * e});
    if (t >= 1.0) {
      for (const PageMotion& m : page_motions_) if (m.component) m.component->set_bounds(m.to);
      page_motions_.clear();
      page_motion_active_ = false;
    }
  }
  if (bar_) bar_->tick(now);
  if (special_assignment_popup_) walk(*special_assignment_popup_, [&](Component& c) { c.tick(now); });
  if (popover_) walk(*popover_, [&](Component& c) { c.tick(now); });
  finish_popover();
  for (auto it = inspectors_.begin(); it != inspectors_.end();) {
    (*it)->tick(now);
    if ((*it)->closed()) {
      release_pointers(**it);
      it = inspectors_.erase(it);
    } else {
      ++it;
    }
  }
  if (library_) library_->tick(now);
  if (library_ && browser_) {
    if (browser_closing_ && browser_opacity() <= 0.0) {
      // The pointer may have moved back over the browser while it faded out.
      release_pointers(*browser_);
      browser_.reset();
    }
    if (browser_ && !browser_closing_) {
      follow_browser();
    }
    if (browser_) walk(*browser_, [&](Component& comp) { comp.tick(now); });
  }
  if (menu_) {
    menu_->tick(now);
    if (menu_->done()) {
      if (hovered_ == menu_.get()) hovered_ = nullptr;
      if (captured_ == menu_.get()) captured_ = nullptr;
      menu_.reset();
      if (rebuild_wanted_) rebuild();
    }
  }
}

// ---- Input ----

void Editor::open_menu(std::vector<MenuItem> items, std::string title, double x, double y) {
  drop_special_assignment_popup();
  if (hovered_ == menu_.get()) hovered_ = nullptr;
  if (captured_ == menu_.get()) captured_ = nullptr;
  menu_ = std::make_unique<PopupMenu>(std::move(items), std::move(title), x, y, size_, now_);
  menu_opened_ = true;
}

void Editor::open_confirmation(std::string message, std::string cancel, std::string confirm,
                               std::function<void()> on_confirm) {
  if (hovered_ == menu_.get()) hovered_ = nullptr;
  if (captured_ == menu_.get()) captured_ = nullptr;
  menu_ = PopupMenu::confirmation(std::move(message), std::move(cancel), std::move(confirm), std::move(on_confirm),
                                  size_, now_);
  menu_opened_ = true;
}

void Editor::open_about() {
  open_notice("ZAAGBAKER", std::string("by singularity complex\nhttps://singularitycmplx.com\nVersion ") +
                               zaagbaker::kVersion + " (build " + zaagbaker::kBuildId + ")");
}

void Editor::open_notice(std::string title, std::string message) {
  if (hovered_ == menu_.get()) hovered_ = nullptr;
  if (captured_ == menu_.get()) captured_ = nullptr;
  menu_ = PopupMenu::notice(std::move(title), std::move(message), "OK", size_, now_);
  menu_opened_ = true;
}

void Editor::set_ideal_note_mode() {
  if (!ctx_.live || macro_start_) return;
  if (hovered_ == menu_.get()) hovered_ = nullptr;
  if (captured_ == menu_.get()) captured_ = nullptr;
  menu_ = PopupMenu::notice("SET IDEAL NOTE", browser_ ? "Play the ideal note on your MIDI keyboard."
                                                      : "Play the ideal note on your MIDI\nor on-screen keyboard.",
                            "Cancel", size_, now_);
  if (!browser_)
    if (Component* piano = root_->find("piano")) menu_->spotlight_keyboard(piano->bounds(), size_);
  menu_opened_ = true;
  capturing_ideal_note_ = true;
  ctx_.live->ideal_note_capture.store(-1, std::memory_order_relaxed);
}

void Editor::select_ab(int slot) {
  if (!ctx_.live || slot < 0 || slot > 1 || slot == ab_active()) return;
  // Edits still waiting for the queue belong to the preset being left: send them first.
  flush_edits();
  ctx_.live->ab_request.store(slot, std::memory_order_release);
}

void Editor::confirm_clone_ab(int from) {
  const char* to = from == 0 ? "B" : "A";
  open_confirmation(std::string("Are you sure you want to overwrite preset ") + to + "?", "Cancel", "Overwrite",
                    [this, from] { clone_ab(from); });
}

void Editor::clone_ab(int from) {
  if (!ctx_.live || from < 0 || from > 1) return;
  // Edits still waiting for the queue belong to the active preset: send them before the copy.
  flush_edits();
  ctx_.live->ab_clone.store(from, std::memory_order_release);
}

void Editor::open_zaag_tools() {
  if (!ctx_.live || dialog_ || browser_) return;
  ctx_.live->freeze_setup.store(0);
  show_dialog(std::make_unique<ZaagToolsDialog>(*this, size_));
}

void Editor::start_envelope_freezer() {
  if (!ctx_.live) return;
  // A button action cannot destroy its own component; replace it after the event returns.
  defer([this] {
    if (!dialog_ || dialog_->id != "zaag.tools.dialog" || !ctx_.live) return;
    show_envelope_freezer();
  });
}

double Editor::freezer_beat() const {
  return ctx_.live ? ctx_.live->freeze_slider_beat.load(std::memory_order_relaxed) : 0.0;
}
void Editor::set_freezer_beat(double beats) {
  if (ctx_.live)
    ctx_.live->freeze_slider_beat.store(static_cast<float>(std::clamp(beats, 0.0, kEnvelopeOverrideBeats)),
                                        std::memory_order_relaxed);
}

void Editor::show_envelope_freezer(int note) {
  if (!ctx_.live) return;
  const auto* saved = freeze_of(preset_, note);
  if (saved) set_freezer_beat(saved->beat);
  ctx_.live->freeze_capture.store(saved ? pack_freeze_capture(note, static_cast<float>(freezer_beat())) : 0);
  ctx_.live->freeze_rejected_note.store(-1);
  ctx_.live->freeze_audition_mode.store(0);
  ctx_.live->freeze_setup.store(2, std::memory_order_release);
  show_dialog(std::make_unique<FreezeWizardDialog>(*this, size_));
}

void Editor::start_pitch_baker() {
  if (!ctx_.live) return;
  defer([this] {
    if (!dialog_ || dialog_->id != "zaag.tools.dialog" || !ctx_.live) return;
    show_pitch_baker();
  });
}

void Editor::show_pitch_baker() {
  if (!ctx_.live) return;
  ctx_.live->freeze_setup.store(0);
  BakeBlock draft = block_of(preset_);
  if (bake_block_problem(preset_, draft)) draft = default_bake_block(preset_);
  ctx_.live->bake_preview.store(draft.anchor);
  ctx_.live->bake_preview_below.store(draft.below);
  ctx_.live->bake_preview_above.store(draft.above);
  show_dialog(std::make_unique<PitchBakeDialog>(*this, size_));
}

BakeBlock Editor::pitch_baker_draft() const {
  BakeBlock draft;
  if (!ctx_.live) return draft;
  draft.anchor = ctx_.live->bake_preview.load();
  draft.below = ctx_.live->bake_preview_below.load();
  draft.above = ctx_.live->bake_preview_above.load();
  return draft;
}

std::string Editor::set_pitch_baker_draft(const BakeBlock& block) {
  if (const char* problem = bake_block_problem(preset_, block)) return problem;
  if (!ctx_.live) return "";
  ctx_.live->bake_preview.store(block.anchor);
  ctx_.live->bake_preview_below.store(block.below);
  ctx_.live->bake_preview_above.store(block.above);
  return "";
}

void Editor::close_zaag_tools(bool commit) {
  if (!ctx_.live) return;
  if (dialog_ && dialog_->id == "zaag.baker.dialog") {
    if (commit) {
      const BakeBlock keys = pitch_baker_draft();
      if (!bake_block_problem(preset_, keys))
        send(Edit::of(EditKind::PitchBake, keys.anchor, keys.below, static_cast<float>(keys.above)));
    }
    // The preview stays until the dialog is gone, so a held key is not cut short.
    dialog_close_requested_ = true;
    return;
  }
  if (commit) {
    const auto capture = ctx_.live->freeze_capture.load(std::memory_order_acquire);
    if (!capture) return;
    const int key = freeze_capture_note(capture);
    // Capturing chooses the key. The slider can still be adjusted after that key is released.
    const float beat = static_cast<float>(freezer_beat());
    if (!freeze_can_assign(preset_, key) || !std::isfinite(beat) || beat < 0) return;
    send(Edit::of(EditKind::EnvelopeFreeze, key, 0, beat));
  }
  ctx_.live->freeze_setup.store(0);
  dialog_close_requested_ = true;
}

void Editor::show_announcement(std::string title, std::string markdown, std::vector<MenuItem> items,
                               std::map<std::string, Image> images) {
  if (!can_show_announcement()) return;
  menu_ = PopupMenu::announcement(std::move(title), std::move(markdown), std::move(items), size_, now_, std::move(images));
  menu_opened_ = true;
}

void Editor::finish_page_motion() {
  if (rebuild_wanted_) rebuild();
  for (const PageMotion& m : page_motions_)
    if (m.component) m.component->set_bounds(m.to);
  page_motions_.clear();
  page_motion_active_ = false;
}

void Editor::set_classic(bool on) {
  if (on == classic_) return;
  classic_ = on;
  // The header and the page change: they are built again once the current event is done.
  rebuild_wanted_ = true;
}

Component* Editor::overlay_root() const {
  return settings_open_ ? static_cast<Component*>(drawer_.get()) : root_.get();
}

Component* Editor::hover_target(double x, double y) const {
  if (dialog_) return topmost(*dialog_, x, y);
  if (menu_ && !menu_->closing()) return menu_->hit(x, y) ? menu_.get() : nullptr;
  if (browser_) return topmost(*browser_, x, y);
  if (special_assignment_popup_ && special_assignment_popup_->hit(x, y)) return topmost(*special_assignment_popup_, x, y);
  if (LinkInspector* in = inspector_at(x, y)) return in;
  if (popover_) return popover_->hit(x, y) ? topmost(*popover_, x, y) : nullptr;
  if (bar_ && bar_->hit(x, y)) return topmost(*bar_, x, y);
  return topmost(*overlay_root(), x, y, link_env_ >= 0 && !settings_open_);
}

void Editor::set_hovered(Component* c, double x, double y) {
  if (hovered_ && hovered_ != c) hovered_->leave();
  hovered_ = c;
  if (c) c->hover(x, y);
}

void Editor::press(double x, double y, MouseButton button, bool shift, bool ctrl, double now) {
  now_ = now;
  if (captured_ || grip_held_) return;  // one button at a time
  MouseEvent e{x, y, button, shift, ctrl, 1};
  if (button == MouseButton::Left) {
    const bool twice = now - last_click_time_ <= kDoubleClickSeconds &&
                       std::hypot(x - last_click_x_, y - last_click_y_) <= kDoubleClickDistance;
    e.clicks = twice ? 2 : 1;
    last_click_time_ = twice ? -10.0 : now;
    last_click_x_ = x;
    last_click_y_ = y;
  } else {
    last_click_time_ = -10.0;
  }

  if (dialog_) {
    if (fading_out(dialog_.get())) return;
    captured_ = offer_press(*dialog_, e);
    captured_button_ = button;
    return;
  }
  if (can_resize_ && grip_bounds().contains(x, y)) {  // on top of everything but a menu
    if (button == MouseButton::Left) {
      if (menu_) menu_->close();
      grip_held_ = true;
      grip_dx_ = size_.w - x;
      grip_dy_ = size_.h - y;
    }
    return;
  }
  if (menu_ && menu_->modal() && !menu_->closing()) {
    if (!menu_->hit(x, y)) {
      if (capturing_ideal_note_ && !browser_ && button == MouseButton::Left) {
        if (Component* piano = root_->find("piano"); piano && piano->hit(x, y)) {
          captured_ = offer_press(*piano, e);
          captured_button_ = button;
        }
      }
      return;
    }
    menu_->press(e);
    captured_ = menu_.get();
    captured_button_ = button;
    return;
  }
  if (menu_ && menu_->modal() && menu_->closing()) return;
  if (menu_ && !menu_->closing()) {
    if (menu_->hit(x, y)) {
      menu_->press(e);
      return;
    }
    menu_->close();
    // A right click goes on, so that it can open the next point's menu.
    if (button == MouseButton::Left) return;
  }
  pointer_x_ = x;
  pointer_y_ = y;
  if (browser_) {
    if (browser_closing_ || library_->form_leaving()) return;  // a form fading out takes no clicks
    menu_opened_ = false;
    captured_ = offer_press(*browser_, e);
    captured_button_ = button;
    if (menu_opened_) {  // the rest of this click belongs to the question
      if (hovered_) hovered_->leave();
      captured_ = hovered_ = menu_.get();
    }
    return;
  }
  if (special_assignment_popup_ && special_assignment_popup_->hit(x, y)) {
    captured_ = offer_press(*special_assignment_popup_, e);
    captured_button_ = button;
    return;
  }
  if (special_assignment_popup_ && !over_special_assignment_zone(x, y)) drop_special_assignment_popup();
  if (settings_open_ && !drawer_->hit(x, y)) {
    set_settings_open(false);
    return;
  }
  if (LinkInspector* hit = inspector_at(x, y)) {
    // Only one value is typed into at a time, and the one clicked comes to the front.
    for (const auto& in : inspectors_)
      if (in.get() != hit && in->editing()) in->cancel_edit();
    raise_inspector(hit);
    captured_ = offer_press(*hit, e);
    captured_button_ = button;
    return;
  }
  {
    const std::size_t before = inspectors_.size();
    close_unpinned_inspectors();
    // A click elsewhere takes down the unpinned ones, and goes no further. Pinned ones stay,
    // and let the click through. A right click goes on, to open another inspector.
    if (inspectors_.size() != before && button == MouseButton::Left) return;
  }
  menu_opened_ = false;
  if (button == MouseButton::Right && link_env_ < 0 && !popover_ && !settings_open_ && open_inspector(x, y)) return;
  Component* taker = nullptr;
  if (popover_) {
    if (!popover_->hit(x, y)) {
      close_popover();  // a click elsewhere is "done"
      return;
    }
    taker = offer_press(*popover_, e);
  } else if (link_env_ >= 0 && bar_ && bar_->hit(x, y)) {
    taker = offer_press(*bar_, e);
  } else if (link_env_ >= 0) {
    const std::vector<LinkTarget> targets = link_targets();
    const LinkTarget* target = button == MouseButton::Left ? target_at(targets, x, y) : nullptr;
    if (target) {
      // The popover opens on the first parameter that is already linked, else the first usable.
      const EnvLinks links = read_links(preset_, link_env_);
      int selected = -1;
      for (const int param : target->params)
        if (selected < 0 && find_link(links, param) >= 0) selected = param;
      for (std::size_t i = 0; selected < 0 && i < target->params.size(); ++i)
        if (target->usable[i]) selected = target->params[i];
      open_popover({target->name, target->params, target->usable, target->note}, selected, x, y);
      return;
    }
    taker = offer_press(*root_, e, true);  // tabs and LINK buttons; everything else waits
  } else {
    taker = offer_press(*overlay_root(), e);
  }
  captured_ = taker;
  captured_button_ = button;
  if (menu_opened_) {
    // The rest of this click belongs to the menu.
    if (auto* opener = dynamic_cast<Button*>(taker)) opener->release(e);
    if (hovered_) hovered_->leave();
    captured_ = hovered_ = menu_.get();
  }
  finish_popover();
  if (rebuild_wanted_) rebuild();
}

void Editor::drag_baked_key(int pitch) {
  const BakeBlock block = block_of(preset());
  if (!host_ || !ctx_.bake_snapshot || !block.has(pitch)) return;
  auto audio = ctx_.bake_snapshot(preset(), block);
  const int slot = pitch - block.anchor + dsp::kBakeMaxReach;
  if (!audio || slot < 0 || slot >= dsp::kBakeSlots || !audio->keys[slot]) {
    set_note("Baked sample is not ready yet.");
    return;
  }
  host_->drag_baked_key(pitch, std::move(audio), slot);
}

void Editor::drag(double x, double y, bool shift, bool ctrl) {
  if (grip_held_) {
    // Steps of 4 logical pixels.
    auto step = [](double v) { return static_cast<int>(std::lround(v / 4.0)) * 4; };
    if (host_) host_->resize_to(clamp_size({step(x + grip_dx_), step(y + grip_dy_)}));
    return;
  }
  if (!captured_) return;
  const MouseEvent e{x, y, captured_button_, shift, ctrl, 1};
  captured_->drag(e);
  if (captured_ == menu_.get()) menu_->hover(x, y);
}

void Editor::release(double x, double y, MouseButton button) {
  pointer_x_ = x;
  pointer_y_ = y;
  if (grip_held_) {
    if (button != MouseButton::Left) return;
    grip_held_ = false;
    grip_hovered_ = can_resize_ && grip_bounds().contains(x, y);
    if (host_) host_->resize_finished();
    return;
  }
  if (!captured_ || button != captured_button_) return;
  Component* c = captured_;
  captured_ = nullptr;
  c->release({x, y, button, false, false, 1});
  if (special_assignment_popup_ && !over_special_assignment_zone(x, y)) drop_special_assignment_popup();
  follow_dialog();
  finish_popover();
  if (rebuild_wanted_) rebuild();
  set_hovered(hover_target(x, y), x, y);
}

void Editor::move(double x, double y) {
  pointer_x_ = x;
  pointer_y_ = y;
  if (captured_ || grip_held_) return;
  if (special_assignment_popup_ && !over_special_assignment_zone(x, y)) drop_special_assignment_popup();
  grip_hovered_ = !dialog_ && can_resize_ && grip_bounds().contains(x, y);
  set_hovered(grip_hovered_ ? nullptr : hover_target(x, y), x, y);
}

void Editor::leave() {
  if (captured_ || grip_held_) return;
  grip_hovered_ = false;
  drop_special_assignment_popup();
  pointer_x_ = pointer_y_ = -100;
  set_hovered(nullptr, 0, 0);
}

void Editor::wheel(double x, double y, double steps, bool shift, bool ctrl, double now) {
  now_ = now;
  if (steps == 0.0 || grip_held_) return;
  if (menu_open()) { menu_->wheel({x, y, steps, shift, ctrl}); return; }
  if (browser_ && !dialog_) {
    if (!browser_closing_ && !library_->form_leaving() && offer_wheel(*browser_, {x, y, steps, shift, ctrl}))
      set_hovered(hover_target(x, y), x, y);
    return;
  }
  if (dialog_) {
    if (!fading_out(dialog_.get()) && offer_wheel(*dialog_, {x, y, steps, shift, ctrl}))
      set_hovered(hover_target(x, y), x, y);
    return;
  }
  const WheelEvent e{x, y, steps, shift, ctrl};
  if (LinkInspector* in = inspector_at(x, y)) {
    in->wheel(e);
    return;
  }
  if (popover_) {
    popover_->wheel(e);  // anywhere: it sets the strength
    return;
  }
  if (captured_) {
    // A module being dragged can be taken beyond what is in sight.
    if (captured_->dragging()) offer_wheel(*root_, e, true);
    else captured_->wheel(e);
    return;
  }
  const bool linking = link_env_ >= 0 && !settings_open_;
  if (wheeled_ && !settings_open_ && now - wheeled_at_ < kWheelLatchSeconds && wheeled_->bounds().contains(x, y) &&
      !shift && !ctrl && wheeled_->wheel(e)) {
    wheeled_at_ = now;
  } else {
    Component* taker = offer_wheel(*overlay_root(), e, linking);
    wheeled_ = taker && taker->clips_children() ? static_cast<ScrollView*>(taker) : nullptr;
    wheeled_at_ = now;
    if (!wheeled_) return;
  }
  // Something else is under the pointer now.
  set_hovered(hover_target(x, y), x, y);
}

void Editor::wheel_across(double x, double y, double steps) {
  if (steps == 0.0 || grip_held_ || menu_open() || dialog_ || browser_ || popover_ || captured_) return;
  WheelEvent e{x, y, steps};
  e.across = true;
  if (offer_wheel(*overlay_root(), e, true)) set_hovered(hover_target(x, y), x, y);
}

// ---- Modulation link mode ----

void Editor::release_pointers(Component& going) {
  // Visit hidden descendants too: a hidden control may still own an input pointer.
  std::function<void(Component&)> clear = [&](Component& c) {
    if (captured_ == &c) captured_ = nullptr;
    if (hovered_ == &c) hovered_ = nullptr;
    for (const auto& child : c.children()) clear(*child);
  };
  clear(going);
}

void Editor::make_link_bar() {
  if (bar_) release_pointers(*bar_);
  LinkBar::Actions actions;
  actions.edit = [this](int target, double x, double y) { edit_link(target, x, y); };
  actions.more = [this](double x, double y) { open_more(x, y); };
  // Deferred: the bar is the button's owner, and it goes away with link mode.
  actions.cancel = [this] { defer([this] { stop_linking(); }); };
  actions.moved = [this](double x, double y) { place_link_bar(x, y); };
  bar_ = std::make_unique<LinkBar>(*this, link_env_, std::move(actions));
  place_link_bar(link_bar_at_.x, link_bar_at_.y);
}

void Editor::place_link_bar(double x, double y) {
  if (!bar_) return;
  const Rect size = LinkBar::rect_in(size_);
  link_bar_at_ = {std::clamp(x, 0.0, std::max(0.0, size_.w - size.w)),
                  std::clamp(y, 0.0, std::max(0.0, size_.h - size.h))};
  bar_->set_bounds({link_bar_at_.x, link_bar_at_.y, size.w, size.h});
}

void Editor::toggle_linking(int env) {
  const bool off = link_env_ == env;
  close_popover();
  if (menu_) menu_->close();
  stop_linking();
  if (off || env < 0 || env >= kModSources) return;
  link_env_ = env;
  make_link_bar();
  // Nothing under the pointer stays lit.
  walk(*root_, [](Component& c) {
    if (!c.usable_while_linking()) c.cancel();
  });
}

void Editor::stop_linking() {
  if (bar_) release_pointers(*bar_);
  bar_.reset();
  link_env_ = -1;
}

void Editor::open_popover(LinkChoice choice, int selected, double x, double y) {
  if (selected < 0 || link_env_ < 0) return;
  close_popover();
  if (hovered_) hovered_->leave();
  hovered_ = nullptr;
  popover_ = std::make_unique<LinkPopover>(*this, link_env_, std::move(choice), selected, x, y, size_, now_);
  popover_->begin();
}

void Editor::edit_link(int target, double x, double y) {
  const Destination d = destination_of(preset_, target);
  if (d.kind == DestKind::Level || d.kind == DestKind::OscSetting) {
    const int osc = osc_target_index(preset_, target);
    open_popover({destination_name(preset_, target), {target}, {true},
                  preset_.osc[osc].enabled ? "" : "this oscillator is off"},
                 target, x, y);
    return;
  }
  const ModuleData* m = find_module(preset_.rack, d.uid);
  if (!m) return;
  const std::string note = m->enabled ? "" : "this module is bypassed";
  LinkChoice choice;
  if (d.band >= 0) {
    const int first = band_target(*m, d.band);
    const int type = m->eq.band[d.band].type;
    choice = {module_short_name(preset_.rack, d.uid) + " " + std::to_string(d.band + 1),
              {first, first + 1, first + 2},
              {band_has_gain(type), true, type != 7},
              note};
  } else {
    choice = {destination_name(preset_, target), {target}, {true}, note};
  }
  open_popover(std::move(choice), target, x, y);
}

// The destinations of folded modules, which show no controls to click.
std::vector<MenuItem> Editor::folded_targets(double x, double y) {
  const EnvLinks links = read_links(preset_, link_env_);
  std::vector<MenuItem> items;
  for (int i = 0; i < preset_.rack.count; ++i) {
    const ModuleData& m = preset_.rack.modules[i];
    if (!choices_.count("fold." + std::to_string(m.uid)) || !choices_["fold." + std::to_string(m.uid)]) continue;
    bool first_of_module = true;
    auto add = [&](std::string label, int target, int span) {
      MenuItem item;
      item.label = std::move(label);
      int linked = target;
      for (int k = span - 1; k >= 0; --k)
        if (find_link(links, target + k) >= 0) {
          item.checked = true;
          linked = target + k;
        }
      item.separator = first_of_module && !items.empty();
      first_of_module = false;
      item.action = [this, linked, x, y] { edit_link(linked, x + 80, y + 60); };
      items.push_back(std::move(item));
    };
    if (m.type == ModuleType::Eq) {
      for (int b = 0; b < kEqBands; ++b)
        if (m.eq.band[b].enabled && band_target(m, b) >= 0)
          add(module_short_name(preset_.rack, m.uid) + " BAND " + std::to_string(b + 1), band_target(m, b), 3);
    } else {
      for (int k = 0; k < module_info(m.type).params; ++k)
        if (modulatable(m, k))
          add(destination_name(preset_, target_key(m.uid, k)), target_key(m.uid, k), 1);
    }
  }
  return items;
}

void Editor::open_more(double x, double y) {
  if (link_env_ < 0) return;
  open_menu(folded_targets(x, y), "FOLDED MODULES", x, y);
}

void Editor::finish_popover() {
  if (!popover_ || popover_->result() == LinkPopover::Result::Open) return;
  // Cancelling goes back to choosing; Done and Remove end link mode.
  const bool again = popover_->result() == LinkPopover::Result::Cancelled;
  release_pointers(*popover_);
  popover_.reset();
  if (!again) stop_linking();
}

bool Editor::open_inspector(double x, double y) {
  if (dialog_ || browser_ || menu_open() || macro_start_) return false;
  Component* under = topmost(*overlay_root(), x, y);
  std::vector<LinkTarget> found;
  if (const auto* knob = dynamic_cast<const Knob*>(under)) knob->link_targets(found);
  else if (const auto* slider = dynamic_cast<const Slider*>(under)) slider->link_targets(found);
  std::vector<int> params;
  std::string name;
  for (const LinkTarget& t : found) {
    if (!t.valid) continue;
    if (name.empty()) name = t.name;
    params.insert(params.end(), t.params.begin(), t.params.end());
  }
  if (params.empty()) return false;
  return open_link_inspector(name, std::move(params), x, y);
}

bool Editor::open_link_inspector(const std::string& name, std::vector<int> targets, double x, double y) {
  if (dialog_ || browser_ || macro_start_) return false;
  close_unpinned_inspectors();  // a pinned one stays beside the new one
  auto next = std::make_unique<LinkInspector>(*this, name, std::move(targets), -1, x, y, size_, now_);
  if (next->closed()) return false;  // nothing moves it
  if (hovered_) hovered_->leave();
  hovered_ = nullptr;
  inspectors_.push_back(std::move(next));
  return true;
}

void Editor::open_macro_inspector(int macro, double x, double y) {
  if (macro < 0 || macro >= kModSources || !preset_.macro[macro] || dialog_ || browser_ || macro_start_) return;
  close_unpinned_inspectors();
  auto next = std::make_unique<LinkInspector>(*this, std::string(), std::vector<int>{}, macro, x, y, size_, now_);
  if (next->closed()) return;
  if (hovered_) hovered_->leave();
  hovered_ = nullptr;
  inspectors_.push_back(std::move(next));
}

LinkInspector* Editor::inspector_at(double x, double y) const {
  for (auto it = inspectors_.rbegin(); it != inspectors_.rend(); ++it)
    if ((*it)->hit(x, y)) return it->get();
  return nullptr;
}

void Editor::raise_inspector(LinkInspector* inspector) {
  const auto found = std::find_if(inspectors_.begin(), inspectors_.end(),
                                  [inspector](const auto& in) { return in.get() == inspector; });
  if (found == inspectors_.end() || found + 1 == inspectors_.end()) return;
  std::rotate(found, found + 1, inspectors_.end());
}

void Editor::close_inspector() {
  for (const auto& in : inspectors_) release_pointers(*in);
  inspectors_.clear();
}

void Editor::close_unpinned_inspectors() {
  for (auto it = inspectors_.begin(); it != inspectors_.end();) {
    if ((*it)->pinned()) {
      ++it;
      continue;
    }
    release_pointers(**it);
    it = inspectors_.erase(it);
  }
}

void Editor::close_top_inspector() {
  if (inspectors_.empty()) return;
  release_pointers(*inspectors_.back());
  inspectors_.pop_back();
}

void Editor::close_popover() {
  if (!popover_) return;
  popover_->commit();
  finish_popover();
}

bool Editor::escape() {
  if (dialog_) {
    if (dialog_->id == "zaag.tools.dialog" || dialog_->id == "zaag.freezer.dialog" || dialog_->id == "zaag.baker.dialog")
      close_zaag_tools(false);
    if (auto* modal = dynamic_cast<Modal*>(dialog_.get())) modal->close(now_);
    else drop_dialog();
    return true;
  }
  if (menu_open()) {
    menu_->close();
    return true;
  }
  if (special_assignment_popup_) { drop_special_assignment_popup(); return true; }
  if (captured_ && captured_->dragging()) {
    captured_->cancel();
    captured_ = nullptr;
    return true;
  }
  if (browser_) {
    if (browser_closing_) return true;
    // One thing at a time: a form, a search, a selection, then the browser itself.
    if (!library_->escape()) drop_browser();
    return true;
  }
  if (!inspectors_.empty()) {
    for (auto it = inspectors_.rbegin(); it != inspectors_.rend(); ++it)
      if ((*it)->cancel_edit()) return true;  // Esc first drops a value being typed
    close_top_inspector();
    return true;
  }
  if (popover_) {
    popover_->cancel();
    finish_popover();
    return true;
  }
  if (link_env_ >= 0) {
    stop_linking();
    return true;
  }
  if (macro_start_) { finish_macro(false); return true; }
  return false;
}

std::vector<LinkTarget> Editor::link_targets() const {
  std::vector<LinkTarget> targets;
  walk_shown(*root_, [&](Component& c, const Rect* viewport) {
    const std::size_t before = targets.size();
    c.link_targets(targets);
    if (!viewport) return;
    // What is scrolled out of sight cannot be clicked.
    targets.erase(std::remove_if(targets.begin() + static_cast<std::ptrdiff_t>(before), targets.end(),
                                 [&](const LinkTarget& t) { return !viewport->contains(t.at.x, t.at.y); }),
                  targets.end());
  });
  return targets;
}

const LinkTarget* Editor::target_at(const std::vector<LinkTarget>& targets, double x, double y) const {
  const LinkTarget* best = nullptr;
  double best_d = 18.0;  // the point editors' pick radius
  for (const LinkTarget& t : targets) {
    if (!t.valid) continue;
    const double d = std::hypot(x - t.at.x, y - t.at.y);
    if (d <= best_d) {
      best_d = d;
      best = &t;
    }
  }
  return best;
}

// Dims what cannot be linked, rings what can, and draws the bar.
void Editor::paint_linking(const Painter& p) {
  const Theme& t = p.t;
  const Color accent = t.env(link_env_);
  const std::vector<LinkTarget> targets = link_targets();
  // The panels in sight, with what clips each and the vertical view whose fade it shares.
  struct Shown {
    Rect panel;
    std::optional<Rect> clip, fade;
  };
  std::vector<Shown> panels;
  std::function<void(Component&, std::optional<Rect>, std::optional<Rect>)> gather =
      [&](Component& c, std::optional<Rect> clip, std::optional<Rect> fade) {
        if (!c.visible || (clip && !overlaps(c.footprint().grown(kCardPad), *clip))) return;
        StaticScene scene;
        c.scene(scene);
        for (const Rect& panel : scene.panels) panels.push_back({panel, clip, fade});
        if (c.clips_children()) {
          Rect storage;
          clip = *viewport_inside(c, clip ? &*clip : nullptr, storage);
          if (static_cast<ScrollView&>(c).fade_depth() > 0) fade = c.bounds();
        }
        for (const auto& child : c.children()) gather(*child, clip, fade);
      };
  gather(*root_, std::nullopt, std::nullopt);
  auto clipped = [&](const Shown& shown, const auto& draw) {
    if (shown.clip) p.r.push_clip(&*shown.clip, 1);
    if (shown.fade) p.r.begin_fade(*shown.fade, ScrollView::kFade);  // as the content itself fades
    draw();
    if (shown.fade) p.r.end_fade();
    if (shown.clip) p.r.pop_clip();
  };
  const Component* source = root_->find("env." + std::to_string(link_env_));
  bool any = false;
  for (const LinkTarget& target : targets) any = any || target.valid;
  for (const Shown& shown : panels) {
    const Rect& panel = shown.panel;
    clipped(shown, [&] {
      bool keep = false;
      for (const LinkTarget& target : targets) keep = keep || (target.valid && panel.contains(target.at.x, target.at.y));
      if (source && panel.x == source->bounds().x && panel.y == source->bounds().y) {
        p.r.stroke(panel.grown(1), kPanelCorner + 1, accent.with(0.35), 5);
        p.r.stroke(panel, kPanelCorner, accent, 1.8);
        keep = true;
      }
      if (!keep) p.r.fill(panel, kPanelCorner, t.bg.with(0.58));
    });
  }
  const EnvLinks links = read_links(preset_, link_env_);
  const double pulse = 0.5 + 0.5 * std::sin(now_ * 6.283185307179586 * 1.1);
  const LinkTarget* hot = popover_ || menu_open() ? nullptr : target_at(targets, pointer_x_, pointer_y_);
  for (const LinkTarget& target : targets) {
    const Point q = target.at;
    if (!target.valid) {
      p.r.circle(q.x, q.y, target.radius + 2, t.well.with(0.72));
      continue;
    }
    const bool over = hot && hot->at.x == q.x && hot->at.y == q.y && hot->name == target.name;
    bool linked = false;
    for (const int param : target.params) linked = linked || find_link(links, param) >= 0;
    const double ring = target.radius + (over ? 9.0 : 4.0 + 3.0 * pulse);
    p.r.circle(q.x, q.y, ring, accent.with(over ? 0.28 : 0.10));
    p.r.arc(q.x, q.y, ring, 0, 6.283185307179586, accent.with(over ? 1.0 : 0.55 + 0.4 * (1 - pulse)), over ? 2.6 : 1.8);
    if (linked) {
      p.r.circle(q.x + target.radius, q.y - target.radius, 5.5, accent);
      p.r.arc(q.x + target.radius, q.y - target.radius, 5.5, 0, 6.283185307179586, t.text, 1.4);
    }
    if (over) {
      const double w = 16 + 6.5 * target.name.size();
      const Rect tag{std::clamp(q.x - w / 2, 6.0, size_.w - 6 - w), q.y - ring - 24, w, 20};
      p.r.fill(tag, 6, accent);
      p.label(tag.x + tag.w / 2, tag.y + 14, target.name, 10, contrast(rgb(0), accent) > 4.5 ? rgb(0x0B0B10) : rgb(0xFFFFFF),
              true, Align::Center);
    }
  }
  bar_->set_destinations_here(any);
  bar_->set_can_show_more(page() == Page::Signal && !folded_targets(0, 0).empty());
  walk(*bar_, [&](Component& c) { c.paint(p); });
}

// ---- Picture ----

void Editor::paint_grip(const Painter& p) const {
  const Rect g = grip_bounds();
  const bool hot = grip_hovered_ || grip_held_;
  const double x = g.x + g.w - 3, y = g.y + g.h - 3;
  for (int i = 1; i <= 3; ++i) {
    const Point line[2] = {{x - 4.0 * i, y}, {x, y - 4.0 * i}};
    p.r.polyline(line, 2, hot ? p.t.primary : p.t.text_dim.with(0.8), 1.4);
  }
}

void Editor::collect(StaticScene& scene, SpriteNeeds& needs) const {
  std::function<void(Component&, bool)> visit = [&](Component& c, bool scrolls) {
    if (!c.visible) return;
    c.sprite_needs(needs);
    if (scrolls) {
      StaticScene own;
      c.scene(own);
      auto size = [](const Rect& r) { return std::pair{static_cast<int>(r.w), static_cast<int>(r.h)}; };
      for (const Rect& r : own.panels) needs.cards.insert(size(r));
      for (const Rect& r : own.wells) needs.wells.insert(size(r));
    } else {
      c.scene(scene);
    }
    for (const auto& child : c.children()) visit(*child, scrolls || c.clips_children());
  };
  visit(*root_, false);
  walk(*drawer_, [&](Component& c) { c.sprite_needs(needs); });
  // The link overlays come and go; their sizes are fixed (samples of them, never shown).
  EditorModel& model = const_cast<Editor&>(*this);  // only asked for the preset
  LinkPopover popover(model, 0, {"", {0, 1, 2}, {true, true, true}, ""}, 0, 0, 0, size_, 0.0);
  LinkBar bar(model, 0, {});
  bar.set_bounds(LinkBar::rect_in(size_));
  walk(popover, [&](Component& c) { c.sprite_needs(needs); });
  for (const auto& child : bar.children()) child->sprite_needs(needs);  // hidden chips too
}

void Editor::decorate(const Painter& p) const {
  std::function<void(Component&)> visit = [&](Component& c) {
    if (!c.visible) return;
    c.decorate(p);
    if (c.clips_children()) return;
    for (const auto& child : c.children()) visit(*child);
  };
  visit(*root_);
}

// Draws a tree in order. Inside a scrolling area, what is otherwise part of the background is
// drawn first, and everything is clipped to the area.
void Editor::paint_tree(Component& c, const Painter& p, const Rect* viewport) {
  if (!c.visible || (viewport && !overlaps(c.footprint().grown(kCardPad), *viewport))) return;
  // A modal is painted as one group, so that it, and everything in it, fades as a whole.
  const auto* modal = dynamic_cast<const Modal*>(&c);
  const double alpha = modal ? modal->alpha() : 1.0;
  if (alpha < 1.0) p.r.begin_opacity();
  if (viewport) {
    StaticScene scene;
    c.scene(scene);
    for (const Rect& r : scene.panels) p.card(r);
    for (const Rect& r : scene.wells) p.well(r);
    c.decorate(p);
  }
  c.paint(p);
  const bool clips = c.clips_children();
  // The content fades towards the top and bottom of a vertical scrolling area.
  const bool fades = clips && static_cast<ScrollView&>(c).fade_depth() > 0;
  if (clips) {
    p.r.push_clip(&c.bounds(), 1);
    if (fades) p.r.begin_fade(static_cast<ScrollView&>(c).content_view(), ScrollView::kFade);
  }
  Rect storage;
  const Rect* inner = viewport_inside(c, viewport, storage);
  for (const auto& child : c.children()) paint_tree(*child, p, inner);
  if (fades) p.r.end_fade();
  if (clips) p.r.pop_clip();
  if (alpha < 1.0) p.r.end_opacity(alpha);
}

Rect Editor::drawer_bounds() const { return drawer_->bounds(); }

Component* Editor::find(const std::string& id) {
  if (special_assignment_popup_)
    if (Component* c = special_assignment_popup_->find(id)) return c;
  if (dialog_)
    if (Component* c = dialog_->find(id)) return c;
  if (browser_)
    if (Component* c = browser_->find(id)) return c;
  if (popover_)
    if (Component* c = popover_->find(id)) return c;
  if (bar_)
    if (Component* c = bar_->find(id)) return c;
  if (Component* c = root_->find(id)) return c;
  if (Component* c = drawer_->find(id)) return c;
  return menu_ && id == menu_->id ? menu_.get() : nullptr;
}

void Editor::draw(Renderer& r, const Skin& skin, bool live_only) {
  if (rebuild_wanted_) rebuild();
  // The baked background uses the default column split, not a per-editor divider position.
  // Keep using the resize draft for a custom split, including after the drag ends.
  const auto split = choices_.find("split");
  const bool custom_split = !classic_ && page_ == Page::Signal && split != choices_.end() && split->second > 0;
  const bool draft = skin.images.empty() || !(skin.size == size_) || custom_split;
  const Painter p{r, skin, draft};
  const Theme& t = skin.theme;
  // The inspector spans several independently clipped widgets. Draw the complete frame while
  // it is open; redrawing just those widgets can leave stale strips through the overlay.
  live_only = live_only && !settings_open_ && !menu_ && !dialog_ && !browser_ && !special_assignment_popup_ &&
              inspectors_.empty() && link_env_ < 0;
  // A tooltip can reach across the edge of a moving area, where a clipped repaint would not
  // be pixel-exact: paint everything while one shows.
  if (live_only) walk_shown(*root_, [&](Component& c, const Rect*) { live_only = live_only && !c.overlaying(); });
  if (live_only) {
    std::vector<Rect> moving;
    walk_shown(*root_, [&](Component& c, const Rect* viewport) {
      const std::size_t before = moving.size();
      c.live_rects(moving);
      if (!viewport) return;
      for (std::size_t i = before; i < moving.size(); ++i) {
        Rect& r = moving[i];
        const double top = std::max(r.y, viewport->y), bottom = std::min(r.y + r.h, viewport->y + viewport->h);
        const double left = std::max(r.x, viewport->x), right = std::min(r.x + r.w, viewport->x + viewport->w);
        r = {left, top, std::max(0.0, right - left), std::max(0.0, bottom - top)};
      }
    });
    if (moving.empty()) return;
    r.push_clip(moving.data(), moving.size());
  }

  const Image* back = draft ? nullptr : skin.find(page_key(page(), classic_));
  if (back) {
    r.backdrop(*back);
  } else {
    // The draft: the same panels in plain, opaque geometry (cheap to fill), over a flat
    // background. Sprites of unchanged size are still drawn from the skin, if it has them.
    r.clear(t.bg);
    StaticScene scene;
    SpriteNeeds unused;
    collect(scene, unused);
    const Color edge = mix(t.panel, t.text, 0.16);
    for (const Rect& q : scene.panels) {
      r.fill(q, kPanelCorner, edge);
      r.fill(q.grown(-1), kPanelCorner - 1, t.panel);
    }
    for (const Rect& q : scene.wells) r.fill(q, kWellCorner, t.well);
    if (!classic_) {
      p.label(18, 32, "ZAAG", 23, t.text, true);
      p.label(18, 60, "BAKER.", 23, t.primary, true);
    }
    decorate(p);
  }

  paint_tree(*root_, p, nullptr);
  if (settings_open_) {
    walk(*drawer_, [&](Component& c) { c.paint(p); });
  } else if (link_env_ >= 0 && bar_) {
    paint_linking(p);
  } else if (!browser_) {
    walk_shown(*root_, [&](Component& c, const Rect*) { c.paint_overlay(p); });
  }
  if (popover_) {
    popover_->paint(p);
    if (popover_->progress() > 0.35)
      for (const auto& child : popover_->children()) walk(*child, [&](Component& c) { c.paint(p); });
  }
  for (const auto& in : inspectors_) in->paint(p);
  if (special_assignment_popup_ && !dialog_ && !menu_ && !browser_) paint_tree(*special_assignment_popup_, p, nullptr);
  if (browser_) {
    const double opacity = browser_opacity();
    if (opacity < 1.0) r.begin_opacity();
    paint_tree(*browser_, p, nullptr);
    if (opacity < 1.0) r.end_opacity(opacity);
  }
  if (can_resize_) paint_grip(p);
  if (dialog_) paint_tree(*dialog_, p, nullptr);
  if (menu_ && menu_->modal()) menu_->paint(p);
  if (live_only) r.pop_clip();
  if (menu_ && !menu_->modal()) menu_->paint(p);
}

uint64_t Editor::signature() const {
  Hash h;
  h.add(size_.w).add(size_.h).add(page_).add(classic_).add(can_resize_).add(settings_open_).add(grip_hovered_).add(grip_held_)
      .add(page_motion_active_).add(page_motion_started_);
  if (auto split = choices_.find("split"); split != choices_.end()) h.add(split->second);
  h.add(preset_index_).add(preset_.name).add(master());
  visit_patch(preset_, [&](const auto& v) { h.add(v); });
  walk_shown(*root_, [&](Component& c, const Rect*) { c.hash(h); });
  if (settings_open_) walk(*drawer_, [&](Component& c) { c.hash(h); });
  if (menu_) menu_->hash(h);
  if (browser_) {
    h.add(browser_->built()).add(library_->revision()).add(browser_opacity()).add(library_->form_fade());
    walk_shown(*browser_, [&](Component& c, const Rect*) { c.hash(h); });
  }
  if (dialog_) {
    if (const auto* modal = dynamic_cast<const Modal*>(dialog_.get())) h.add(modal->alpha());
    walk(*dialog_, [&](Component& c) { c.hash(h); });
  }
  if (special_assignment_popup_) walk(*special_assignment_popup_, [&](Component& c) { c.hash(h); });
  h.add(link_env_);
  if (link_env_ >= 0) {
    // The rings pulse: a new picture 30 times a second while linking (it costs a full repaint).
    h.add(static_cast<long long>(now_ * 30.0)).add(pointer_x_).add(pointer_y_);
    if (bar_) walk(*bar_, [&](Component& c) { c.hash(h); });
    if (popover_) walk(*popover_, [&](Component& c) { c.hash(h); });
  }
  for (const auto& in : inspectors_) in->hash(h);
  return h.value();
}

uint64_t Editor::live_signature() const {
  Hash h;
  if (browser_) return h.value();  // nothing moving shows through the browser
  walk_shown(*root_, [&](Component& c, const Rect*) { c.live_hash(h); });
  for (const auto& in : inspectors_) in->live_hash(h);
  return h.value();
}

}  // namespace zaagbaker::ui
