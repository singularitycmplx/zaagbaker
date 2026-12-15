// A piano along the bottom of the editor: it shows the keys the synth holds down, and a key
// that is pressed plays its note until it is released (dragging across keys plays them one after
// another). Ctrl-drag on a baked key exports its sample without playing a note.
#pragma once

#include <array>
#include <string>
#include <vector>

#include "rack/pitch_bake.h"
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
  void hash(Hash& h) const override { h.add(held_).add(hovered_).add(drag_origin_); }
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

  // While the pitch baker's samples are made again its keys fill from the bottom, each as far as
  // its own sample is, under a band of light that crosses the block. A finished key flashes.
  double bake_presence_ = 0.0;  // fades the whole effect in and out
  std::array<double, dsp::kBakeSlots> bake_fill_{}, bake_flash_{};
  std::array<bool, dsp::kBakeSlots> bake_done_{};
  bool bake_animating_ = false;
  BakeBlock bake_draft() const;  // the keys the wizard is showing, or none
  BakeBlock bake_block() const;  // the keys drawn: the draft, else the preset's
  void tick_bake(double dt);
  void paint_bake_key(const Painter& p, int pitch, const Rect& key, bool black) const;
  void paint_bake_rail(const Painter& p) const;

  bool down(int pitch) const;  // held by the pointer, or by the synth
  Rect key_rect(int pitch) const;
  int key_at(double x, double y) const;
  void start(int pitch);
  void stop();

  EditorModel& model_;
  int held_ = -1;
  int drag_origin_ = -1;
  double drag_x_ = 0.0, drag_y_ = 0.0;
};

}  // namespace zaagbaker::ui
