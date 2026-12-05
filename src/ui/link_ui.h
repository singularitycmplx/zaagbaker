// The two overlays of modulation link mode: the bar that says what is being linked and lists the
// envelope's links, and the popover that sets how a chosen destination is modulated.
#pragma once

#include <functional>
#include <map>
#include <string>
#include <vector>

#include "ui/editor_model.h"
#include "ui/modulation.h"
#include "ui/widgets.h"

namespace zaagbaker::ui {

// What a popover is about: one thing on screen (or in the "more" menu) and the parameters of it
// that can be modulated.
struct LinkChoice {
  std::string name;           // "EQ 3"
  std::vector<int> targets;   // modulation targets
  std::vector<bool> usable;   // false: the parameter does nothing here (a cut has no gain)
  std::string note;           // a remark, e.g. that the bank is bypassed
};

// Sets the link from an envelope to a destination: which parameter, up, down or centred, and how
// strong. Changes are heard and seen at once; Cancel puts the envelope's links back.
class LinkPopover : public Component {
 public:
  enum class Result { Open, Done, Cancelled, Removed };
  static constexpr double kWidth = 260, kOpenSeconds = 0.12;

  LinkPopover(EditorModel& model, int env, LinkChoice choice, int selected, double x, double y, Size window,
              double now);

  void begin();  // starts the preview
  void commit();
  void cancel();
  void remove();
  Result result() const { return result_; }

  int env() const { return env_; }
  int selected() const { return selected_; }
  bool full() const;  // the envelope has no link left for the selected parameter
  LinkMode mode() const { return draft(selected_).mode; }
  float strength() const { return draft(selected_).strength; }
  double progress() const { return open_; }
  std::string range_text() const;  // where the destination travels

  bool interactive() const override { return true; }
  bool press(const MouseEvent&) override { return true; }  // clicks on it stay in it
  bool wheel(const WheelEvent& e) override;
  void tick(double now) override;
  void paint(const Painter& p) override;
  void hash(Hash& h) const override;

 private:
  struct Draft {
    LinkMode mode;
    float strength;
  };
  Draft draft(int target) const;
  Destination destination() const { return destination_of(model_.preset(), selected_); }
  // The links as they would be saved now.
  EnvLinks working() const;
  void preview() { model_.send(Edit::of_links(env_, working())); }
  void select(int target);
  void set_mode(LinkMode mode);
  void set_strength(float strength);
  void refresh();  // which buttons work
  std::string note() const;

  EditorModel& model_;
  int env_;
  LinkChoice choice_;
  int selected_;
  EnvLinks before_;               // the links when the popover opened
  std::map<int, Draft> changed_;  // parameters the user has set
  Result result_ = Result::Open;
  double open_ = 0.0, last_tick_;
  std::vector<Button*> params_;
  Button* modes_[3];
  Slider* strength_;
  Button *remove_, *cancel_, *done_;
};

// Across the top while linking: what to do, the envelope's links (click one to change it) and
// the destinations that have no point on screen.
class LinkBar : public Component {
 public:
  struct Actions {
    std::function<void(int target, double x, double y)> edit;  // a link was clicked
    std::function<void(double x, double y)> more;
    std::function<void()> cancel;  // CANCEL: leaves link mode
    std::function<void(double x, double y)> moved;  // the grip was dragged: the bar's new top-left
  };
  LinkBar(EditorModel& model, int env, Actions actions);
  void set_can_show_more(bool more) { more_here_ = more; }  // some module's destinations are folded away
  static Rect rect_in(Size window) { return {200, 46, window.w - 212.0, 44}; }

  void set_destinations_here(bool here) { here_ = here; }  // whether this page shows any
  void on_layout() override;
  void tick(double now) override;
  bool interactive() const override { return true; }
  // The grip at the left edge moves the bar; the rest of it only takes the press.
  bool press(const MouseEvent& e) override;
  void drag(const MouseEvent& e) override;
  void release(const MouseEvent&) override { dragging_ = false; }
  bool dragging() const override { return dragging_; }
  void cancel() override { dragging_ = false; }
  Rect grip() const { return {bounds_.x + 8, bounds_.y + 8, 14, bounds_.h - 16}; }
  void paint(const Painter& p) override;
  void hash(Hash& h) const override;

 private:
  EditorModel& model_;
  int env_;
  Actions actions_;
  bool here_ = true, more_here_ = false;
  bool dragging_ = false;
  double grab_x_ = 0, grab_y_ = 0;  // where the grip was pressed, within the bar
  Button* chips_[kLinksPerEnvelope];
  Button* more_;
  Button* cancel_;
};

}  // namespace zaagbaker::ui
