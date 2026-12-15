// The editor's panels. Each places its children relative to its own bounds, so it can go
// anywhere (pages.cpp), and each can be used more than once.
#pragma once

#include <functional>
#include <string>
#include <vector>

#include "ui/editors.h"
#include "ui/theme_editor.h"
#include "ui/widgets.h"

namespace zaagbaker::ui {

// A glass panel with an optional title in its top left corner.
class Panel : public Component {
 public:
  explicit Panel(std::string title = {}) : title_(std::move(title)) {}
  void scene(StaticScene& s) const override { s.panels.push_back(bounds_); }
  void decorate(const Painter& p) const override;

 protected:
  std::string title_;
};

// One envelope with its title and ON switch: as a panel of its own, or inset in another.
class EnvelopeView : public Component {
 public:
  enum class Style { Panel, Inset };
  EnvelopeView(EditorModel& model, int env, Style style, std::string title);
  EnvelopeEditor& editor() { return *editor_; }
  static Rect curve_rect(const Rect& box) { return {box.x + 12, box.y + 32, box.w - 24, box.h - 44}; }
  // Keeps a strip at the bottom free, for buttons that sit inside the card.
  void set_bottom_strip(double h) { bottom_strip_ = h; }
  Rect curve_area() const {
    Rect c = curve_rect(bounds_);
    c.h -= bottom_strip_;
    return c;
  }
  void on_layout() override;
  void scene(StaticScene& s) const override;
  void decorate(const Painter& p) const override;
  void paint(const Painter& p) override;

 private:
  EditorModel& model_;
  int env_;
  Style style_;
  std::string title_;
  EnvelopeEditor* editor_;
  Button* on_;
  Button* link_ = nullptr;  // modulation envelopes only
  Button* snap_ = nullptr;
  Button* beats_ = nullptr;
  Button* meter_ = nullptr;
  Button* playback_ = nullptr;
  double bottom_strip_ = 0.0;
};

// The envelope override: a fixed footer under the modulators. While on, every envelope's
// position comes from the fader, which spans four quarter-note beats in quarters.
class OverrideFader;

class EnvelopeOverrideBar : public Component {
 public:
  static constexpr double kHeight = 60;
  explicit EnvelopeOverrideBar(EditorModel& model);
  void on_layout() override;
  void paint(const Painter& p) override;

 private:
  EditorModel& model_;
  Button* toggle_;
  OverrideFader* fader_;
  Component* restart_;
};

// The top of the window: preset, page tabs, toolbar and master.
class Header : public Component {
 public:
  explicit Header(EditorModel& model);
  void on_layout() override;
  void decorate(const Painter& p) const override;

 private:
  EditorModel& model_;
  Button *prev_, *next_, *preset_actions_, *osc_tab_, *signal_tab_;
  Field* name_;
  std::vector<std::pair<Button*, double>> tools_;  // with widths
  Knob* master_;
};

// One oscillator or sampler, in the slot `osc`, with its switch and a button to delete it.
// Envelopes can be linked to its level and its knobs. `compact`: a card without the envelope,
// which is in the modulators' column. Otherwise (the classic page) the panel holds the
// oscillator's own envelope too, if it is one that has one.
class OscPanel : public Panel {
 public:
  static constexpr double kCompactHeight = 340;
  OscPanel(EditorModel& model, int osc, bool compact = false);
  void on_layout() override;
  void scene(StaticScene& s) const override;
  void decorate(const Painter& p) const override;
  void paint(const Painter& p) override;
  void hash(Hash& h) const override;

 private:
  void layout_compact();
  void layout_sampler();
  void build_sampler();
  void open_delete_menu();
  void open_choices(Button& from, const char* title, std::vector<std::string> names, int param, int current);
  std::string sample_status() const;
  EditorModel& model_;
  int osc_, accent_;
  bool compact_;
  double shift_ = 0.0;  // how far a taller panel pushes the controls under the preview down
  Component *view_ = nullptr, *stack_ = nullptr, *shade_ = nullptr;  // view_: none for a wavetable
  Button *on_, *remove_, *settings_ = nullptr;
  OscKind kind_;
  // A sampler's: its file, then its routing, trigger, pitch and root note.
  Field* file_ = nullptr;
  Button *route_ = nullptr, *trigger_ = nullptr, *pitch_ = nullptr, *root_ = nullptr;
  std::vector<Button*> waves_;
  Button *table_prev_ = nullptr, *table_next_ = nullptr;
  Field* table_ = nullptr;
  Slider* slider_ = nullptr;
  Knob* knobs_[5] = {};  // octave, semitone, fine, phase (not a sampler's), level
  EnvelopeView* env_ = nullptr;
};

// What the settings drawer needs from its owner.
struct DrawerLinks {
  ThemeEditor* theme;
  std::function<void(bool commit)> changed;  // false: a live preview
  std::function<void()> scale_chosen;
  std::function<void()> close;
  std::function<std::string()> note;
  std::function<uint64_t()> behind;  // changes when what is behind the drawer does
  std::function<Size()> window;
};

class SettingsDrawer : public Component {
 public:
  explicit SettingsDrawer(DrawerLinks links);
  void on_layout() override;
  void tick(double now) override;
  void set_open(bool open, double now);
  void reset_closed();
  bool target_open() const { return target_open_; }
  bool settled_closed() const { return !target_open_ && !animating_; }
  void sprite_needs(SpriteNeeds&) const override {}  // its background is baked by the skin
  void paint(const Painter& p) override;
  void hash(Hash& h) const override;
  bool interactive() const override { return true; }
  bool press(const MouseEvent&) override { return true; }  // clicks on the empty drawer stay in it
  static Rect rect_in(Size window) { return {window.w - 372.0, 8, 364, window.h - 16.0}; }

 private:
  DrawerLinks links_;
  Button* close_;
  std::vector<Button*> themes_, swatches_, scales_;
  Button *auto_, *reset_;
  Component *sv_, *hue_;
  Rect open_bounds_, motion_from_, motion_to_;
  double motion_start_ = 0.0;
  bool target_open_ = false, animating_ = false;
};

}  // namespace zaagbaker::ui
