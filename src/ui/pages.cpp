// The layout of the editor. Areas are cut with row() and column(): fixed(pixels) tracks keep
// their size, flex(weight) tracks share what is left. Every panel lays itself out inside the
// rectangle it is given, so moving one is a matter of giving it another.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>

#include "ui/pages.h"
#include "ui/panels.h"
#include "ui/piano.h"
#include "ui/rack_view.h"
#include "version.h"

namespace zaagbaker::ui {
namespace {

constexpr double kHeaderHeight = 60, kClassicHeaderHeight = 70;
// The master pitch card shares the keyboard row.
constexpr double kFooterKnobRadius = 16, kPitchCardWidth = 310;

// This card follows the draggable column split, so paint its background at its live bounds.
class PitchCard : public Component {
 public:
  void paint(const Painter& p) override {
    p.r.fill(bounds_, kPanelCorner, mix(p.t.panel, p.t.text, 0.16));
    p.r.fill(bounds_.grown(-1), kPanelCorner - 1, p.t.panel);
  }
};

class KeyPitchCheckbox : public Component {
 public:
  explicit KeyPitchCheckbox(EditorModel& model) : model_(model) { id = "master.pitch.mapping"; }
  bool interactive() const override { return true; }
  bool press(const MouseEvent& e) override {
    if (e.button != MouseButton::Left) return false;
    model_.set_key_mapped_pitch(!model_.key_mapped_pitch());
    return true;
  }
  void paint(const Painter& p) override {
    const bool on = model_.key_mapped_pitch();
    const double label_width = p.r.text_width("KEY TRACKING", {8.5, p.t.text, true, Align::Left});
    const double x = bounds_.x + (bounds_.w - 17 - label_width) / 2;
    const double y = bounds_.y + (bounds_.h - 12) / 2;
    p.r.fill({x, y, 12, 12}, 2, on ? p.t.primary : p.t.text_dim);
    if (on) {
      const Point tick[] = {{x + 2.5, y + 6}, {x + 5, y + 9}, {x + 10, y + 3}};
      p.r.polyline(tick, 3, p.t.on_primary, 1.5);
    }
    p.label(x + 17, bounds_.y + bounds_.h / 2 + 3, "KEY TRACKING", 8.5, p.t.text, true);
  }
  void hash(Hash& h) const override { h.add(model_.key_mapped_pitch()); }
 private:
  EditorModel& model_;
};

// LEGATO: the key tracking glide only between overlapping notes.
class LegatoCheckbox : public Component {
 public:
  explicit LegatoCheckbox(EditorModel& model) : model_(model) { id = "master.pitch.legato"; }
  bool interactive() const override { return true; }
  bool press(const MouseEvent& e) override {
    if (e.button != MouseButton::Left) return false;
    model_.set_key_legato(!model_.key_legato());
    return true;
  }
  void paint(const Painter& p) override {
    const bool on = model_.key_legato();
    const double y = bounds_.y + (bounds_.h - 12) / 2;
    const double x = bounds_.x + 4;
    p.r.fill({x, y, 12, 12}, 2, on ? p.t.primary : p.t.text_dim);
    if (on) {
      const Point tick[] = {{x + 2.5, y + 6}, {x + 5, y + 9}, {x + 10, y + 3}};
      p.r.polyline(tick, 3, p.t.on_primary, 1.5);
    }
    p.label(x + 17, bounds_.y + bounds_.h / 2 + 3, "LEGATO", 8.5, p.t.text, true);
  }
  void hash(Hash& h) const override { h.add(model_.key_legato()); }
 private:
  EditorModel& model_;
};

class PitchSettingsButton : public Button {
 public:
  explicit PitchSettingsButton(EditorModel& model) : Button("", [&model] { model.open_pitch_settings(); }) {}
  void paint(const Painter& p) override {
    p.button_body(bounds_, state(), accent);
    const double x = bounds_.x + bounds_.w / 2, y = bounds_.y + bounds_.h / 2;
    const Color ink = hovered_ ? p.t.primary : p.t.text;
    constexpr double pi = 3.14159265358979323846;
    p.r.arc(x, y, 4.2, 0, 2 * pi, ink, 1.4);
    p.r.circle(x, y, 1.1, ink);
    for (int i = 0; i < 8; ++i) {
      const double a = i * pi / 4;
      const Point tooth[] = {{x + 4.5 * std::cos(a), y + 4.5 * std::sin(a)},
                             {x + 6 * std::cos(a), y + 6 * std::sin(a)}};
      p.r.polyline(tooth, 2, ink, 1.5);
    }
  }
};

template <typename... A>
std::string format(const char* fmt, A... a) {
  char buf[96];
  std::snprintf(buf, sizeof buf, fmt, a...);
  return buf;
}

// Modulators in a third of the width, the signal path in the rest; each scrolls on its own.
// The modulators' column is at least this wide, and the signal path at least kMinPath.
constexpr double kMinMods = 292, kMinPath = 360;

// The width of the modulators' column, as the handle leaves it.
double clamped_split(double left, const Rect& content) {
  return std::clamp(left, kMinMods, std::max(kMinMods, content.w - kGutter - kMinPath));
}

double split_width(EditorModel& m, const Rect& content) {
  const int stored = m.choice("split");  // 0: never dragged, a third of the width
  return clamped_split(stored > 0 ? stored : std::floor((content.w - kGutter) / 3), content);
}

// The master pitch card, on the keyboard row at the right. Both signal pages have it.
void add_pitch_card(Component& root, EditorModel& m) {
  auto& card = root.add<PitchCard>();
  card.id = "master.pitch.card";
  Knob& pitch = card.add<Knob>();
  pitch.id = "footer.master_pitch";
  pitch.name = "PITCH";
  pitch.norm = [&m] { return m.master_pitch(); };
  pitch.display_norm = [&m] { return m.effective_pitch(); };
  pitch.bipolar = true;
  pitch.hover_value_overlay = true;
  pitch.value = [&m] { return format("%+.0f st", -kMasterPitchRange + 2.0 * kMasterPitchRange * m.effective_pitch()); };
  pitch.set = [&m](double n) { m.set_master_pitch(n); };
  Knob& glide = card.add<Knob>();
  glide.id = "footer.key_glide";
  glide.name = "GLIDE";
  glide.norm = [&m] { return m.key_glide(); };
  glide.hover_value_overlay = true;
  glide.value = [&m] { return format("%.0f ms", kMaxKeyGlideMs * m.key_glide()); };
  glide.set = [&m](double n) { m.set_key_glide(n); };
  card.add<KeyPitchCheckbox>(m);
  card.add<LegatoCheckbox>(m);
  auto& algorithm = card.add<Button>();
  algorithm.id = "master.pitch.algorithm";
  algorithm.label = [&m] { return m.pitch_algorithm() == 0 ? "GRANULAR" : m.pitch_algorithm() == 1 ? "VOCODER" : "ADVANCED"; };
  algorithm.action = [&m, &algorithm] {
    std::vector<MenuItem> items;
    for (int i = 0; i < 3; ++i) {
      MenuItem item;
      item.label = i == 0 ? "Granular" : i == 1 ? "Phase vocoder" : "Signalsmith";
      item.action = [&m, i] { m.set_pitch_algorithm(i); };
      items.push_back(std::move(item));
    }
    // The menu opens above the button, its right edge on the button's right edge. (The menu sits 8 px
    // right of its anchor, and flips above it when it would leave the window.)
    const Rect b = algorithm.bounds();
    m.open_menu(std::move(items), "PITCH ALGORITHM", b.x + b.w - PopupMenu::kWidth - 8, b.y);
  };
  auto& settings = card.add<PitchSettingsButton>(m);
  settings.id = "master.pitch.settings";
}

void place_pitch_card(Component& root, const Rect& content) {
  const double card_x = content.x + content.w - kPitchCardWidth;
  const double card_y = content.y + content.h + kGutter - 3;
  root.find("master.pitch.card")->set_bounds({card_x, card_y, kPitchCardWidth, kPianoHeight + 6});
  static_cast<Knob*>(root.find("footer.master_pitch"))->place(card_x + 32, card_y + 32, kFooterKnobRadius);
  static_cast<Knob*>(root.find("footer.key_glide"))->place(card_x + 88, card_y + 32, kFooterKnobRadius);
  root.find("master.pitch.mapping")->set_bounds({card_x + 122, card_y + 13, 100, 22});
  root.find("master.pitch.algorithm")->set_bounds({card_x + 122, card_y + 43, 100, 24});
  root.find("master.pitch.legato")->set_bounds({card_x + 236, card_y + 13, 70, 22});
  root.find("master.pitch.settings")->set_bounds({card_x + 236, card_y + 43, 20, 20});
}

// Places the two columns, their headings and the handle between them. Moving the handle only
// moves what is there, so the page is not built again while it is dragged.
void place_signal_columns(Component& root, EditorModel& m, const Rect& content) {
  const double left = split_width(m, content);
  const Rect mods{content.x, content.y, left, content.h};
  const Rect path{content.x + left + kGutter, content.y, content.w - left - kGutter, content.h};
  auto below = [](const Rect& r) { return Rect{r.x, r.y + kColumnTitle, r.w, r.h - kColumnTitle}; };
  root.find("title.mods")->set_bounds({mods.x, mods.y, mods.w, kColumnTitle});
  root.find("title.path")->set_bounds({path.x, path.y, path.w, kColumnTitle});
  root.find("scroll.mods")->set_bounds(
      {mods.x, mods.y + kColumnTitle, mods.w,
       mods.h - kColumnTitle - EnvelopeOverrideBar::kHeight - kGutter});
  root.find("env.override")->set_bounds(
      {mods.x, mods.y + mods.h - EnvelopeOverrideBar::kHeight, mods.w, EnvelopeOverrideBar::kHeight});
  if (kHasOscillatorPage && !m.classic()) {
    // Above the path's scroll: the add row, then the column below it.
    const double row = OscAddRow::kHeight;
    root.find("oscillators.add")->set_bounds({path.x, path.y, path.w, row});
    root.find("scroll.rack")->set_bounds({path.x, path.y + row, path.w, path.h - row});
  } else {
    root.find("scroll.rack")->set_bounds(below(path));
  }
  if (kHasOscillatorPage) place_pitch_card(root, content);
  root.find("split.handle")->set_bounds({content.x + left, content.y, kGutter, content.h});
  (void)m;
}

void signal_page(Component& root, EditorModel& m, const Rect& content) {
  root.add<ColumnTitle>("MODULATORS").id = "title.mods";
  root.add<ColumnTitle>("SIGNAL PATH").id = "title.path";
  root.add<ModulatorColumn>(m);
  root.add<EnvelopeOverrideBar>(m).id = "env.override";
  // The add-oscillator row stays above the scrolling path, outside its scroll.
  RackColumn& column = root.add<RackColumn>(m);
  if (kHasOscillatorPage && !m.classic()) root.add<OscAddRow>(m, column);
  if (kHasOscillatorPage) add_pitch_card(root, m);
  // The handle's centre follows the pointer.
  root.add<ColumnSplit>([&root, &m, content](double x) {
    m.choice("split") = static_cast<int>(std::lround(clamped_split(x - content.x - kGutter / 2.0, content)));
    place_signal_columns(root, m, content);
  });
  place_signal_columns(root, m, content);
}

void oscillator_page(Component& root, EditorModel& m, const Rect& content) {
  root.add<OscRack>(m, false).set_bounds(content);
}

// A titled panel with one point editor (an EQ's bands or the waveshaper curve) filling it.
template <typename T>
void point_panel(Component& root, EditorModel& m, const char* title, const Rect& r, int uid) {
  Panel& panel = root.add<Panel>(title);
  panel.set_bounds(r);
  panel.add<T>(m, uid).set_bounds({r.x + 12, r.y + 34, r.w - 24, r.h - 46});
}

// One equalizer the classic page can show in a slot.
struct EqChoice {
  const char* button;
  const char* title;
  int uid;
};

// Which choice a slot shows: the stored one (choices are kept as 1 + index, 0 for the default).
int slot_choice(EditorModel& m, const std::string& key, int count, int default_index) {
  const int stored = m.choice(key);
  return stored == 0 ? default_index : std::clamp(stored - 1, 0, count - 1);
}

// A panel holding one of several equalizers. Its title names the one shown, and a button per
// choice flips to it. The equalizers share the plot's rectangle, so the background is the same
// whichever is shown.
class EqSlot : public Panel {
 public:
  EqSlot(EditorModel& model, std::string key, std::vector<EqChoice> choices, int default_index)
      : model_(model), key_(std::move(key)), choices_(std::move(choices)), default_(default_index) {}

  void decorate(const Painter& p) const override {
    const int shown = slot_choice(model_, key_, static_cast<int>(choices_.size()), default_);
    p.label(bounds_.x + 16, bounds_.y + 23, choices_[shown].title, 12, p.t.text, true);
  }

  EditorModel& model_;
  std::string key_;
  std::vector<EqChoice> choices_;
  int default_;
};

void eq_slot(Component& root, EditorModel& m, const Rect& r, const std::string& key, std::vector<EqChoice> choices,
             int default_index) {
  const int count = static_cast<int>(choices.size());
  const int shown = slot_choice(m, key, count, default_index);
  auto& slot = root.add<EqSlot>(m, key, choices, default_index);
  slot.set_bounds(r);
  const Rect plot{r.x + 12, r.y + 34, r.w - 24, r.h - 46};
  constexpr double kButtonWidth = 92, kButtonGap = 4, kButtonHeight = 22;
  double x = r.x + r.w - 16 - count * kButtonWidth - (count - 1) * kButtonGap;
  for (int i = 0; i < count; ++i) {
    Button& b = slot.add<Button>(choices[i].button, [&m, key, i] {
      m.choice(key) = i + 1;
      m.relayout();
    });
    b.set_bounds({x, r.y + 8, kButtonWidth, kButtonHeight});
    b.lit = [&m, key, count, default_index, i] { return slot_choice(m, key, count, default_index) == i; };
    b.id = "eq.select." + key + "." + std::to_string(i);
    x += kButtonWidth + kButtonGap;
    EqEditor& eq = slot.add<EqEditor>(m, choices[i].uid);
    eq.id = "eq.shown." + key + "." + std::to_string(i);
    eq.set_bounds(plot);
    eq.visible = i == shown;
  }
}

// The three settings the classic page's knobs show: the stereo space and the waveshaper's dry/wet.
struct StereoSetting {
  ModuleType type;
  int index;
  const char* name;
  const char* unit;
  double scale;  // how the stored value is shown: a plain number times this
};
constexpr StereoSetting kStereoSettings[3] = {
    {ModuleType::Space, kSpaceAmount, "SPACE", "%", 1.0},
    {ModuleType::Space, kSpaceSideLowCut, "SIDE LOW CUT", "Hz", 1.0},
    {ModuleType::Shaper, kShaperMix, "DRY / WET", "%", 100.0},
};

// A knob for one of those settings of the first module of its type. Missing modules read as zero.
Knob& stereo_knob(Component& parent, EditorModel& m, const StereoSetting& s, double cx, double cy) {
  const ParamInfo info = module_info(s.type).param[s.index];
  const double range = static_cast<double>(info.max) - info.min;
  Knob& k = parent.add<Knob>();
  k.place(cx, cy, 22);
  k.name = s.name;
  const ModuleData* first = first_of(m.preset().rack, s.type);
  k.key = first ? target_key(first->uid, s.index) : -1;
  k.linked = [&m, s] {
    const ModuleData* d = first_of(m.preset().rack, s.type);
    return d && links_to(m.preset(), target_key(d->uid, s.index));
  };
  k.norm = [&m, s, info, range] {
    const ModuleData* d = first_of(m.preset().rack, s.type);
    return d ? (d->p[s.index] - info.min) / range : 0.0;
  };
  k.value = [&m, s] {
    const ModuleData* d = first_of(m.preset().rack, s.type);
    return format("%.0f %s", d ? d->p[s.index] * s.scale : 0.0, s.unit);
  };
  k.set = [&m, s, info, range](double n) {
    if (const ModuleData* d = first_of(m.preset().rack, s.type))
      m.send(Edit::param(d->uid, s.index, static_cast<float>(info.min + n * range)));
  };
  return k;
}

// The classic signal page. On the left, the main and post EQs above the first four modulation
// envelopes. On the right, the waveshaper, the three stereo knobs, and the signal path (which ends
// with the clipper and the tail gate: the final stage).
void waveshaper_page(Component& root, EditorModel& m, const Rect& content) {
  constexpr double kStripWidth = 300;
  const double block_w = content.w - kStripWidth - kGutter;
  const double eq_w = std::floor((block_w - kGutter) / 2);
  const double top_h = std::floor((content.h - kGutter) / 2);
  const double bottom_y = content.y + top_h + kGutter, bottom_h = content.h - top_h - kGutter;
  const double strip_x = content.x + block_w + kGutter;

  eq_slot(root, m, {content.x, content.y, eq_w, top_h}, "eq.slot.left",
          {{"PRE", "PRE-CLIP EQ", legacy::kUidPreEq},
           {"MAIN", "MAIN EQ", legacy::kUidMainEq},
           {"MID-SIDE", "MID-SIDE EQ", legacy::kUidSideEq}},
          1);
  eq_slot(root, m, {content.x + eq_w + kGutter, content.y, eq_w, top_h}, "eq.slot.right",
          {{"POST", "POST EQ", legacy::kUidPostEq}, {"POST MID-SIDE", "POST MID-SIDE EQ", legacy::kUidPostSideEq}},
          0);
  const double cell_w = std::floor((block_w - kGutter) / 2), cell_h = std::floor((bottom_h - kGutter) / 2);
  // The first four envelopes after the oscillators' (those are on the other page).
  for (int i = 0; i < 4; ++i) {
    const Rect cell{content.x + (i % 2) * (cell_w + kGutter), bottom_y + (i / 2) * (cell_h + kGutter), cell_w, cell_h};
    const int env = kOscEnvs + i;
    root.add<EnvelopeView>(m, env, EnvelopeView::Style::Panel, "ENV " + std::to_string(env + 1)).set_bounds(cell);
  }

  // The right strip: waveshaper, knobs, signal path.
  constexpr double kKnobsHeight = 120;
  const double shaper_h = std::floor((content.h - kKnobsHeight - 2 * kGutter) * 0.4);
  const double knobs_y = content.y + shaper_h + kGutter;
  const double path_y = knobs_y + kKnobsHeight + kGutter;
  point_panel<ShaperEditor>(root, m, "WAVESHAPER", {strip_x, content.y, kStripWidth, shaper_h}, legacy::kUidShaper);
  Panel& knobs = root.add<Panel>("STEREO");
  knobs.set_bounds({strip_x, knobs_y, kStripWidth, kKnobsHeight});
  for (int i = 0; i < 3; ++i)
    stereo_knob(knobs, m, kStereoSettings[i], strip_x + kStripWidth * (i + 0.5) / 3.0, knobs_y + 62);
  root.add<ColumnTitle>("SIGNAL PATH").set_bounds({strip_x, path_y, kStripWidth, kColumnTitle});
  root.add<RackColumn>(m).set_bounds({strip_x, path_y + kColumnTitle, kStripWidth,
                                       content.y + content.h - path_y - kColumnTitle});

  if (kHasOscillatorPage) {
    add_pitch_card(root, m);
    place_pitch_card(root, content);
  }
}


}  // namespace

namespace {
// The version and build identifier, in very small text in the bottom left corner, 60 % opaque.
class BuildStamp : public Component {
 public:
  BuildStamp() {
    std::string text = std::string("ZAAGBAKER ") + zaagbaker::kVersion + " build " + zaagbaker::kBuildId;
    text_ = std::move(text);
  }
  void paint(const Painter& p) override {
    p.label(bounds_.x, bounds_.y + bounds_.h - 2, text_, 8, p.t.text.with(0.6));
  }

 private:
  std::string text_;
};
}  // namespace

void build_page(Component& root, EditorModel& model, Page page, Size window) {
  const double header_height = model.classic() ? kClassicHeaderHeight : kHeaderHeight;
  root.add<Header>(model).set_bounds({0, 0, static_cast<double>(window.w), header_height});
  // The piano runs along the bottom, above the resize grip in the corner; the page is above it.
  const double piano_top = window.h - kGripSpace - kPianoHeight;
  // The effects build has no keyboard: the page runs down to the grip.
  double bottom = piano_top;
  if (kHasOscillatorPage) {
    const double piano_width = window.w - 3 * kGutter - kPianoHeight - (page == Page::Signal ? kPitchCardWidth + kGutter : 0);
    class ToolsButton : public Button {
     public:
      explicit ToolsButton(EditorModel& m) : Button("", [&m] { m.open_zaag_tools(); }) {}
      void paint(const Painter& p) override {
        const auto s = state();
        p.button_body(bounds_, s, accent);
        p.label(bounds_.x + bounds_.w / 2, bounds_.y + bounds_.h / 2 - 2, "ZAAG", 12, p.t.text, true, Align::Center);
        p.label(bounds_.x + bounds_.w / 2, bounds_.y + bounds_.h / 2 + 14, "TOOLS", 12, p.t.text, true, Align::Center);
      }
    };
    auto& tools = root.add<ToolsButton>(model);
    tools.id = "zaag.tools";
    tools.set_bounds({kGutter, piano_top, kPianoHeight, kPianoHeight});
    root.add<Piano>(model).set_bounds({2 * kGutter + kPianoHeight, piano_top, piano_width, kPianoHeight});
  } else {
    bottom = window.h - kGripSpace;
  }
  // Under the ZAAG TOOLS button, in the strip the resize grip does not use.
  root.add<BuildStamp>().set_bounds({kGutter, window.h - kGripSpace + 4.0, 260, 12});
  const Rect content{kGutter, header_height, window.w - 2 * kGutter, bottom - kGutter - header_height};
  if (page == Page::Signal) {
    if (model.classic()) waveshaper_page(root, model, content);
    else signal_page(root, model, content);
  } else {
    oscillator_page(root, model, content);
  }
}

}  // namespace zaagbaker::ui
