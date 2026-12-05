// A piano along the bottom of the editor: it shows the keys the synth holds down, and a key
// that is pressed plays its note until it is released (dragging across keys plays them one after
// another).
#pragma once

#include <string>
#include <vector>

#include "ui/component.h"
#include "ui/editor_model.h"

namespace zaagbaker::ui {

inline constexpr double kPianoHeight = 72;
inline constexpr double kGripSpace = 24;  // below the piano: the window's resize grip sits there

// The same full-width tip marker for white and black keys, at each key's own bottom edge.
inline Rect note_annotation_bounds(const Rect& key) {
  return {key.x + 1, key.y + key.h - 4, std::max(0.0, key.w - 2), 4};
}

class Piano : public Component {
 public:
  static constexpr int kLow = 36, kHigh = 108;  // C2 to C8
  static constexpr double kVelocity = 0.9;  // matches the preset audio preview

  explicit Piano(EditorModel& model);

  bool interactive() const override { return true; }
  bool press(const MouseEvent& e) override;
  void hover(double x, double y) override;
  void drag(const MouseEvent& e) override;
  void release(const MouseEvent& e) override;
  void cancel() override;
  void scene(StaticScene& s) const override { s.panels.push_back(bounds_); }
  void paint(const Painter& p) override;
  void hash(Hash& h) const override { h.add(held_).add(hovered_); }
  void live_hash(Hash& h) const override;
  void live_rects(std::vector<Rect>& out) const override { out.push_back(bounds_); }
  void tick(double now) override;

  int held() const { return held_; }  // the key the pointer holds, or -1

 private:
  // The guessed note's glowing dot: it glides to the note's key, grows with the guess's confidence,
  // and leaves a trail of sparks that fade behind it.
  struct Spark {
    double x, y, vx, vy, age, life;
  };
  double dot_x_ = -1.0, dot_y_ = 0.0, dot_radius_ = 0.0;
  double last_tick_ = -1.0, spawn_ = 0.0;
  unsigned seed_ = 1u;
  bool animating_ = false;
  std::vector<Spark> sparks_;
  double random();  // 0..1, from a fixed sequence (the sparks need no real randomness)
  void paint_dot(const Painter& p) const;

  bool down(int pitch) const;  // held by the pointer, or by the synth
  Rect key_rect(int pitch) const;
  int key_at(double x, double y) const;
  void start(int pitch);
  void stop();

  EditorModel& model_;
  int held_ = -1;
};

}  // namespace zaagbaker::ui
