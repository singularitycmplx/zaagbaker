#include "ui/theme_editor.h"

#include <algorithm>

namespace zaagbaker::ui {

void ThemeEditor::load(const Settings& s) {
  settings_ = s;
  sync_picker();
}

Color& ThemeEditor::stored(int slot) {
  ThemeSpec& t = settings_.theme;
  switch (slot) {
    case 0: return t.background;
    case 1: return t.primary;
    case 2: return t.secondary;
    default: return t.tertiary;
  }
}

Color ThemeEditor::slot_color(int slot) const {
  if (slot == 3 && settings_.theme.auto_tertiary) return derive_theme(settings_.theme).tertiary;
  return const_cast<ThemeEditor*>(this)->stored(slot);
}

void ThemeEditor::sync_picker() {
  const Hsv next = to_hsv(slot_color(slot_));
  // A grey has no hue, and black no saturation: keep the picker where it was.
  const double h = next.s > 0.0 && next.v > 0.0 ? next.h : hsv_.h;
  const double s = next.v > 0.0 ? next.s : hsv_.s;
  hsv_ = {h, s, next.v};
}

void ThemeEditor::write_picker() {
  if (slot_ == 3) settings_.theme.auto_tertiary = false;
  // Round to what the settings file stores, so a saved theme equals the live one.
  Color c;
  parse_hex(to_hex(from_hsv(hsv_)), &c);
  stored(slot_) = c;
}

void ThemeEditor::select_slot(int slot) {
  slot_ = std::clamp(slot, 0, kSlots - 1);
  sync_picker();
}

void ThemeEditor::apply_builtin(int index) {
  settings_.theme = builtin_themes()[std::clamp(index, 0, kThemeCount - 1)].spec;
  sync_picker();
}

void ThemeEditor::set_sv(double s, double v) {
  hsv_.s = std::clamp(s, 0.0, 1.0);
  hsv_.v = std::clamp(v, 0.0, 1.0);
  write_picker();
}

void ThemeEditor::set_hue(double h) {
  hsv_.h = std::clamp(h, 0.0, 0.9999);
  write_picker();
}

void ThemeEditor::toggle_auto_tertiary() {
  ThemeSpec& t = settings_.theme;
  if (t.auto_tertiary) {
    // Keep the colour on screen when switching to manual.
    parse_hex(to_hex(derive_theme(t).tertiary), &t.tertiary);
  }
  t.auto_tertiary = !t.auto_tertiary;
  sync_picker();
}

void ThemeEditor::set_scale(int option) { settings_.scale = kScales[std::clamp(option, 0, 2)]; }

void ThemeEditor::reset_theme() { apply_builtin(0); }

}  // namespace zaagbaker::ui
