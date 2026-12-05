// Theme: the user picks a background, a primary and one or two contrast colours; every other
// colour in the editor is derived from those four. Also the settings file format.
#pragma once

#include <array>
#include <cstdint>
#include <string>

namespace zaagbaker::ui {

struct Color {
  double r = 0, g = 0, b = 0, a = 1;
  Color with(double alpha) const { return {r, g, b, alpha}; }
  bool operator==(const Color&) const = default;
};

// 0xRRGGBB.
constexpr Color rgb(uint32_t v) {
  return {((v >> 16) & 255) / 255.0, ((v >> 8) & 255) / 255.0, (v & 255) / 255.0, 1.0};
}

// "#RRGGBB" (the '#' is optional). Returns false and leaves `out` alone for anything else.
bool parse_hex(const std::string& s, Color* out);
std::string to_hex(const Color& c);

Color mix(const Color& a, const Color& b, double t);
// WCAG relative luminance and contrast ratio (1..21).
double luminance(const Color& c);
double contrast(const Color& a, const Color& b);
// Moves the OKLab lightness of `c` by `delta` (-1..1), keeping its hue.
Color lighten(const Color& c, double delta);
// `fg`, or a lighter / darker version of it that reaches `min_ratio` against `bg`.
Color ensure_contrast(const Color& fg, const Color& bg, double min_ratio);

struct Hsv {
  double h = 0, s = 0, v = 0;  // all 0..1
};
Hsv to_hsv(const Color& c);
Color from_hsv(const Hsv& hsv);

// The user's choice: the only colours that are stored.
struct ThemeSpec {
  Color background = rgb(0x0E0F16);
  Color primary = rgb(0xFF5C8A);
  Color secondary = rgb(0x4CD9F2);
  Color tertiary = rgb(0x9A80F2);
  bool auto_tertiary = false;  // derive the tertiary colour from the secondary
  bool operator==(const ThemeSpec&) const = default;
};

struct NamedTheme {
  const char* name;
  ThemeSpec spec;
};

inline constexpr int kThemeCount = 4;
const std::array<NamedTheme, kThemeCount>& builtin_themes();

// Everything the editor draws with.
struct Theme {
  ThemeSpec spec;
  bool light = false;  // light background
  Color bg;
  Color panel;  // opaque stand-in for a glass panel (contrast checks and the fallback skin)
  Color well;   // plot areas and value fields
  Color text, text_dim, text_faint;
  Color grid;
  Color shine;   // tint and highlights on glass
  Color shadow;  // drop shadows
  Color primary, secondary, tertiary;
  Color on_primary;  // text on a primary fill

  Color accent(int i) const { return i % 3 == 0 ? primary : (i % 3 == 1 ? secondary : tertiary); }
  Color band(int i) const;  // EQ band dot: shades of the three accents
  Color env(int i) const;        // envelope i
  Color env_slot(int k) const;   // one of the four envelope colours
};

Theme derive_theme(const ThemeSpec& spec);

inline constexpr std::array<int, 3> kScales = {100, 125, 150};

// The editor's size in logical pixels (before the UI scale): the design size, and the limits
// of resizing.
inline constexpr int kWidth = 1200, kHeight = 800;
inline constexpr int kMinWidth = 1100, kMinHeight = 800;
inline constexpr int kMaxWidth = 2000, kMaxHeight = 1300;

struct Size {
  int w = kWidth, h = kHeight;
  bool operator==(const Size&) const = default;
};

// The nearest size within the limits.
// Which of the four colours envelope i has: the oscillators' envelopes have their oscillator's.
int env_slot_of(int env);

Size clamp_size(Size s);

struct Settings {
  ThemeSpec theme;
  int scale = 100;  // percent, one of kScales
  Size size;        // the window's last size
  bool operator==(const Settings&) const = default;
};

// verbose_logging is only ever edited by hand, so it is not part of Settings: the editor
// cannot overwrite it with a stale copy.
std::string settings_to_json(const Settings& s, bool verbose_logging = false);
// True only if the text sets "verbose_logging" to true.
bool settings_verbose_logging(const std::string& json);
// Adds "verbose_logging": false to a settings object that lacks it, keeping everything else.
// Returns false if nothing needed adding or the text is not a settings object.
bool settings_add_verbose_logging(std::string* json);
// Reads the keys it understands; missing or malformed values keep their defaults.
// Returns false if the text is not a settings object at all.
bool settings_from_json(const std::string& json, Settings* out);

}  // namespace zaagbaker::ui
