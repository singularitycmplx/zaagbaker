// A graph with draggable points: the shared behaviour of the EQ, envelope and waveshaper
// editors.
//
//   hover                 the nearest point within the pick radius grows and shows its values
//   left drag             moves it (it keeps its offset to the pointer, so it does not jump)
//   double click          removes it
//   right click, empty    adds a point there; keep holding to place it
//   right click, point    a menu: its types, and delete
//   scroll                changes the point's main setting; with Shift the second one
//                         (Ctrl: in finer steps)
//
// Where the points can be selected (selectable()):
//   left drag, empty      draws a box and selects the points in it
//   left drag, selected   moves all selected points together
// A left click elsewhere in the graph, or adding or deleting a point, ends the selection.
//
// A subclass says what its points are by implementing the functions under "The points".
#pragma once

#include <map>
#include <set>
#include <string>

#include "ui/component.h"
#include "ui/editor_model.h"

namespace zaagbaker::ui {

class PointEditor : public Component {
 public:
  static constexpr double kGlowSeconds = 0.12;  // hover animation

  explicit PointEditor(EditorModel& model) : model_(model) {}

  // ---- The points ----
  virtual int slots() const = 0;  // indices run from 0 to slots() - 1
  virtual bool present(int i) const = 0;
  virtual Point position(int i) const = 0;  // logical pixels
  virtual void move_to(int i, double x, double y) = 0;
  virtual int add_at(double x, double y) = 0;  // the new point's index, or -1 if there is no room
  virtual bool removable(int i) const = 0;
  virtual void remove(int i) = 0;
  // The types a point can have; choosing an item applies it.
  virtual std::vector<MenuItem> type_items(int i) {
    (void)i;
    return {};
  }
  // A scroll of `steps` notches. False if the point has no such setting.
  virtual bool adjust(int i, double steps, bool secondary, bool fine) {
    (void)i;
    (void)steps;
    (void)secondary;
    (void)fine;
    return false;
  }
  struct Readout {
    std::string title, detail, hint;
  };
  virtual Readout describe(int i) const = 0;
  virtual Color colour(const Theme& t, int i) const = 0;
  virtual std::string full_message() const { return "NO ROOM FOR ANOTHER POINT"; }
  virtual bool editable() const { return true; }
  virtual double pick_radius() const { return 18.0; }
  // Moving several points at once. begin_group_move() remembers where they are;
  // move_group() puts them that far (logical pixels) from there, all by the same amount.
  virtual bool selectable() const { return false; }
  virtual void begin_group_move(const std::set<int>& points) { (void)points; }
  virtual void move_group(double dx, double dy) {
    (void)dx;
    (void)dy;
  }

  // The point under the pointer: the nearest within the pick radius, or -1.
  int pick(double x, double y) const;
  // The point being shown as active (dragged, in a menu, or hovered), or -1.
  int hot() const;
  // How far point i's hover animation is, 0..1.
  double glow(int i) const;
  int dragged() const { return drag_; }
  bool selected(int i) const { return selected_.count(i) != 0; }

  // ---- Component ----
  bool interactive() const override { return editable(); }
  bool hit(double x, double y) const override { return bounds_.contains(x, y) || pick(x, y) >= 0; }
  bool press(const MouseEvent& e) override;
  void drag(const MouseEvent& e) override;
  void release(const MouseEvent& e) override;
  bool wheel(const WheelEvent& e) override;
  void hover(double x, double y) override;
  void leave() override;
  void cancel() override {
    forget();
    hovered_ = false;
  }
  void tick(double now) override;
  void paint_overlay(const Painter& p) override;
  bool overlaying() const override { return !notice_.empty() || (hot() >= 0 && glow(hot()) > 0.0); }
  void hash(Hash& h) const override;

 protected:
  void paint_selection_box(const Painter& p) const;

  EditorModel& model_;

 private:
  void open_point_menu(int i, double x, double y);
  void forget();  // point indices have changed

  int hover_ = -1, drag_ = -1, menu_point_ = -1;
  bool moved_ = false;
  std::set<int> selected_;
  bool boxing_ = false, group_ = false;  // a selection box or the selection is being dragged
  double box_x_ = 0, box_y_ = 0;         // the box's corner under the pointer
  double press_x_ = 0, press_y_ = 0, offset_x_ = 0, offset_y_ = 0;
  std::map<int, double> glow_;
  double last_tick_ = -1.0;
  std::string notice_;  // a short message at the pointer
  double notice_until_ = 0.0, notice_x_ = 0, notice_y_ = 0;
};

}  // namespace zaagbaker::ui
