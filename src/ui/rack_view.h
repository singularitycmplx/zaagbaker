// The signal path page: a column of modulators, and a column showing the rack from the
// oscillators to the output, one card per module in the order the sound passes through them.
#pragma once

#include <string>
#include <map>
#include <vector>

#include "ui/panels.h"
#include "ui/scroll.h"

namespace zaagbaker::ui {

inline constexpr double kCardHeader = 40;   // a module's title bar, and its height when folded
inline constexpr double kConnector = 32;    // between two modules: the wire and the add button
inline constexpr double kEndCard = 52;      // the oscillators and the output
inline constexpr double kEnvCard = 176;     // a modulation envelope
inline constexpr double kFixedCard = 64;    // movement that is not a modulator: beat restart, pitch envelope
inline constexpr double kColumnTitle = 16;  // the headings above the two columns
inline constexpr double kRail = 48;         // connector position measured from the lane's left edge
inline constexpr double kBeside = 56;       // the wire and the add button between two modules in a row

// The height of a module's card.
double card_height(const ModuleData& m, bool folded);
// The width a card needs: its settings and its title with the switches, centred in the lane.
double card_width(const ModuleData& m);
// What a new rack would need to show every kind of module: for baking the skin.
Patch showroom_patch();

// The modulation envelopes.
class ModulatorColumn : public ScrollView {
 public:
  explicit ModulatorColumn(EditorModel& model);
  // Reordering by each card's grip. Only the order changes; the modulators keep their settings.
  void begin_drag(int index);
  void drag_to(double dy);  // dy: how far the grip has moved from where it was pressed
  void drop();
  void cancel_drag();
  void paint(const Painter& p) override;
  void hash(Hash& h) const override;

 protected:
  double content_length() const override;
  void place_content(const Rect& area) override;

 private:
  struct ModCard { EnvelopeView* env; Button* trash; Button* record; Button* cancel; Component* grip = nullptr; Button* play = nullptr;
                 Button* tune = nullptr; };
  Button* add_;
  int drag_from_ = -1, drop_at_ = -1;  // the card being moved, and where it would land
  std::vector<ModCard> envs_;
  std::vector<Component*> fixed_;  // above the modulators
};

class RackColumn;

// One module: its title bar (drag it to move the module), switches, and controls.
class ModuleCard : public Component {
 public:
  ModuleCard(EditorModel& model, RackColumn& column, int uid);
  int uid() const { return uid_; }
  bool folded() const { return folded_; }

  void on_layout() override;
  void tick(double now) override;
  void scene(StaticScene& s) const override;
  void sprite_needs(SpriteNeeds& n) const override;
  void decorate(const Painter& p) const override;
  void paint(const Painter& p) override;
  void hash(Hash& h) const override;
  bool interactive() const override { return true; }
  bool hit(double x, double y) const override;  // the title bar
  bool press(const MouseEvent& e) override;
  void drag(const MouseEvent& e) override;
  void release(const MouseEvent& e) override;
  bool wheel(const WheelEvent&) override { return false; }
  void cancel() override;
  bool dragging() const override;

 private:
  const ModuleData& data() const;
  void open_menu(double x, double y);

  EditorModel& model_;
  RackColumn& column_;
  int uid_;
  bool folded_;
  Button *on_, *fold_, *more_;
  Button* algorithm_ = nullptr;
  EqEditor* eq_ = nullptr;
  Component* multi_peak_ = nullptr;  // shown while a MULTI PEAK band is picked
  ShaperEditor* shaper_ = nullptr;
  Component* gate_scope_ = nullptr;
  Component* distortion_plot_ = nullptr;
  Component* chord_plot_ = nullptr;  // the chord resonator's peaks and keys
  // The chord resonator's menus and switch.
  Button *chord_ = nullptr, *follow_ = nullptr, *root_ = nullptr, *chord_shape_ = nullptr, *chord_waterfall_ = nullptr;
  Slider* mix_ = nullptr;
  std::vector<Knob*> knobs_;
  Component* shade_ = nullptr;  // dims the controls of a switched-off module
};

// The oscillators' cards side by side, scrolling horizontally: as many in view as fit, up to
// three, each as wide as that makes it.
class OscStrip : public ScrollView {
 public:
  static constexpr double kMinCard = 216;
  static constexpr double kMinimapHeight = 41;  // 35 px minimap, with 3 px above and below
  // `compact`: the cards of the standard layout. Otherwise those of the classic page.
  OscStrip(EditorModel& model, bool compact);
  static double card_width(double view);
  std::vector<Point> visible_outputs() const;
  // Include off-screen cards at the nearest edge, so their bus remains connected.
  std::vector<Point> bus_outputs() const;
  void paint(const Painter& p) override;
  void hash(Hash& h) const override;

 protected:
  double bar_space() const override { return kMinimapHeight; }
  double content_length() const override;
  void place_content(const Rect& area) override;

 private:
  std::vector<OscPanel*> cards_;  // in the order shown
};

// The button that adds an oscillator: it offers the kinds.
class AddOscillatorButton : public Button {
 public:
  static constexpr double kWidth = 140;
  explicit AddOscillatorButton(EditorModel& model);
  double fade = 1.0;  // 0..1: how far it has scrolled out of sight
  void paint(const Painter& p) override;
  void hash(Hash& h) const override;

 private:
  void open_menu();
  EditorModel& model_;
};

// "3 / 8", or that no more fit.
std::string oscillator_count_text(const Patch& p);

// A tinted container holding the strip of oscillators. On the classic page it has the add button
// above it; in the standard layout that is in the block's bar.
class OscRack : public Component {
 public:
  static constexpr double kAddRow = 36, kInset = 10, kTop = 4, kBottom = 8;
  OscRack(EditorModel& model, bool compact);
  static double height_for(double card) { return kTop + OscStrip::kMinimapHeight + card + kBottom; }
  Rect container() const {
    const double above = add_ ? kAddRow : 0.0;
    return {bounds_.x, bounds_.y + above, bounds_.w, bounds_.h - above};
  }
  std::vector<Point> visible_outputs() const { return strip_->visible_outputs(); }
  std::vector<Point> bus_outputs() const { return strip_->bus_outputs(); }
  int scroll_offset() const { return strip_->offset(); }
  void on_layout() override;
  void paint(const Painter& p) override;
  void hash(Hash& h) const override;

 private:
  EditorModel& model_;
  Button* add_ = nullptr;
  OscStrip* strip_;
  bool compact_ = false;  // inside the standard layout: its block draws the branches
};

// The oscillators at the top of the standard layout's path, inside its scroll.
class OscBlock : public Component {
 public:
  explicit OscBlock(EditorModel& model);
  static double height_for(double lane);
  void on_layout() override;
  void paint(const Painter& p) override;
  void hash(Hash& h) const override;
  // The add row fades over this much scrolling, as the block's bottom leaves the path.
  static constexpr double kFadeBand = 24;

 private:
  EditorModel& model_;
  OscRack* rack_;
};

// The add-oscillator button and the oscillator count. They sit above the scrolling path, outside
// its scroll, and fade out as the oscillators scroll out of view.
class OscAddRow : public Component {
 public:
  static constexpr double kHeight = 26;
  OscAddRow(EditorModel& model, const RackColumn& column);
  void on_layout() override;
  void tick(double now) override;
  void paint(const Painter& p) override;
  void hash(Hash& h) const override;
  void live_hash(Hash& h) const override;
  void live_rects(std::vector<Rect>& out) const override { out.push_back(bounds_); }

 private:
  EditorModel& model_;
  const RackColumn& column_;
  AddOscillatorButton* add_;
  double fade_ = 1.0, last_tick_ = -1.0;
};

// The top of the path where there are no oscillator cards (the input, or the classic layout's
// oscillators), and the output at its end.
class EndCard : public Component {
 public:
  EndCard(EditorModel& model, bool output);
  void on_layout() override;
  void scene(StaticScene& s) const override { s.panels.push_back(bounds_); }
  void sprite_needs(SpriteNeeds&) const override {}
  void decorate(const Painter& p) const override;
  void paint(const Painter& p) override;
  void hash(Hash& h) const override;

 private:
  std::string summary() const;
  EditorModel& model_;
  bool output_;
  Button* edit_ = nullptr;
};

// The wire between two modules, with the button that adds one there.
class Connector : public Component {
 public:
  Connector(EditorModel& model, int position);
  // Between two modules of a row: a short horizontal wire, with the button on it.
  void set_beside(bool beside) { beside_ = beside; }
  void set_wrapped(bool wrapped) { wrapped_ = wrapped; }
  void on_layout() override;
  void paint(const Painter& p) override;
  void hash(Hash& h) const override { h.add(beside_).add(wrapped_); }

 private:
  bool beside_ = false;
  bool wrapped_ = false;
  void open_menu(double x, double y);
  EditorModel& model_;
  int position_;
  Button* add_;
};

// The modules of one row of the rack, left to right, and the height of the row.
struct Row {
  std::vector<std::size_t> cards;  // indices into the rack, in signal order
  double width = 0, height = 0;    // with the wires between the modules
};

// The handle between the two columns: drag it to set the width of the modulators.
class ColumnSplit : public Component {
 public:
  explicit ColumnSplit(std::function<void(double x)> move) : move_(std::move(move)) { id = "split.handle"; }
  bool interactive() const override { return true; }
  Rect grip() const { return {bounds_.x + bounds_.w / 2 - 2.5, bounds_.y + bounds_.h / 2 - 22, 5, 44}; }
  bool hit(double x, double y) const override { return grip().contains(x, y); }
  bool press(const MouseEvent& e) override {
    if (e.button != MouseButton::Left) return false;
    held_ = true;
    move_(e.x);
    return true;
  }
  void drag(const MouseEvent& e) override {
    if (held_) move_(e.x);
  }
  void release(const MouseEvent&) override { held_ = false; }
  void cancel() override { held_ = hovered_ = false; }
  void paint(const Painter& p) override;
  void hash(Hash& h) const override { h.add(held_).add(hovered_); }

 private:
  std::function<void(double x)> move_;
  bool held_ = false;
};

class RackColumn : public ScrollView {
 public:
  explicit RackColumn(EditorModel& model);
  // The rows the modules flow into in a lane of this width: as many modules side by side as fit.
  std::vector<Row> pack(double lane) const;

  // Moving a module by its title bar.
  void begin_drag(int uid, double x, double y);
  void drag_to(double x, double y);
  void drop();
  void cancel_drag() { drag_uid_ = 0; }
  int dragged() const { return moved_ ? drag_uid_ : 0; }
  int drop_position() const;  // where the dragged module would go
  double card_width_at(std::size_t i) const;  // the width card i wants (not wider than the lane)
  double card_height_at(std::size_t i) const;
  double lane() const { return bounds_.w - kBarSpace; }
  double source_height(double lane) const { return oscillators_ ? OscBlock::height_for(lane) : kEndCard; }
  // 1 while the oscillators are in view, falling to 0 as they scroll out of the top of the path.
  double oscillator_fade() const { return osc_fade_; }

  void tick(double now) override;
  std::map<int, Rect> card_positions() const;
  void animate_move_from(const std::map<int, Rect>& previous, double now);
  void paint_overlay(const Painter& p) override;
  bool overlaying() const override { return dragged() != 0; }
  void hash(Hash& h) const override;

 protected:
  double content_length() const override;
  void place_content(const Rect& area) override;

 private:
  std::vector<ModuleCard*> cards_;
  std::vector<Connector*> connectors_;  // connectors_[i] is before module i; the last is after all
  std::vector<Component*> wrap_wires_;
  Component* source_;  // the oscillator cards, or an EndCard
  EndCard* output_;
  OscBlock* oscillators_ = nullptr;
  double osc_fade_ = 1.0;  // see oscillator_fade()
  int drag_uid_ = 0;
  bool moved_ = false;
  double press_x_ = 0, press_y_ = 0, x_ = 0, y_ = 0, last_tick_ = -1.0;
  struct CardMotion { Rect from, to; std::size_t order = 0; };
  std::map<int, CardMotion> motions_;
  double motion_started_ = 0.0, motion_progress_ = 1.0;
  void apply_card_motion();
};

// A heading above a column.
class ColumnTitle : public Component {
 public:
  explicit ColumnTitle(std::string text) : text_(std::move(text)) {}
  void paint(const Painter& p) override {
    p.label(bounds_.x + bounds_.w - 4, bounds_.y + 12, text_, 10, p.t.text_dim, true, Align::Right);
  }

 private:
  std::string text_;
};

}  // namespace zaagbaker::ui
