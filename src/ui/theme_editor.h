// The settings drawer's model: the settings being edited and the colour picker's position.
#pragma once

#include "ui/theme.h"

namespace zaagbaker::ui {

class ThemeEditor {
 public:
  static constexpr int kSlots = 4;  // background, primary, secondary, tertiary

  void load(const Settings& s);
  const Settings& settings() const { return settings_; }
  int slot() const { return slot_; }
  const Hsv& picker() const { return hsv_; }
  // The colour a slot shows: an automatic tertiary shows the derived colour.
  Color slot_color(int slot) const;

  void select_slot(int slot);
  void apply_builtin(int index);
  void set_sv(double s, double v);
  void set_hue(double h);
  void toggle_auto_tertiary();
  void set_scale(int option);
  void set_size(Size size) { settings_.size = clamp_size(size); }
  void reset_theme();  // back to the first built-in theme; the scale stays

 private:
  Color& stored(int slot);
  void sync_picker();
  void write_picker();

  Settings settings_;
  int slot_ = 1;
  Hsv hsv_{};
};

}  // namespace zaagbaker::ui
