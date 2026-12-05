#include "ui/theme.h"

#include "rack/ops.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>

namespace zaagbaker::ui {
namespace {

double to_linear(double v) { return v <= 0.04045 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4); }
double from_linear(double v) {
  v = std::clamp(v, 0.0, 1.0);
  return v <= 0.0031308 ? v * 12.92 : 1.055 * std::pow(v, 1.0 / 2.4) - 0.055;
}

struct Lab {
  double L, a, b;
};

Lab to_oklab(const Color& c) {
  const double r = to_linear(c.r), g = to_linear(c.g), b = to_linear(c.b);
  const double l = std::cbrt(0.4122214708 * r + 0.5363325363 * g + 0.0514459929 * b);
  const double m = std::cbrt(0.2119034982 * r + 0.6806995451 * g + 0.1073969566 * b);
  const double s = std::cbrt(0.0883024619 * r + 0.2817188376 * g + 0.6299787005 * b);
  return {0.2104542553 * l + 0.7936177850 * m - 0.0040720468 * s,
          1.9779984951 * l - 2.4285922050 * m + 0.4505937099 * s,
          0.0259040371 * l + 0.7827717662 * m - 0.8086757660 * s};
}

Color from_oklab(const Lab& c, double alpha) {
  const double l_ = c.L + 0.3963377774 * c.a + 0.2158037573 * c.b;
  const double m_ = c.L - 0.1055613458 * c.a - 0.0638541728 * c.b;
  const double s_ = c.L - 0.0894841775 * c.a - 1.2914855480 * c.b;
  const double l = l_ * l_ * l_, m = m_ * m_ * m_, s = s_ * s_ * s_;
  return {from_linear(4.0767416621 * l - 3.3077115913 * m + 0.2309699292 * s),
          from_linear(-1.2684380046 * l + 2.6097574011 * m - 0.3413193965 * s),
          from_linear(-0.0041960863 * l - 0.7034186147 * m + 1.7076147010 * s), alpha};
}

// The value that follows "key": in a flat JSON object, as raw text (without quotes).
bool json_value(const std::string& json, const char* key, std::string* out) {
  const std::string quoted = std::string("\"") + key + "\"";
  std::size_t p = json.find(quoted);
  if (p == std::string::npos) return false;
  p += quoted.size();
  auto skip = [&] {
    while (p < json.size() && (json[p] == ' ' || json[p] == '\t' || json[p] == '\r' || json[p] == '\n')) ++p;
  };
  skip();
  if (p >= json.size() || json[p] != ':') return false;
  ++p;
  skip();
  if (p >= json.size()) return false;
  if (json[p] == '"') {
    const std::size_t end = json.find('"', p + 1);
    if (end == std::string::npos) return false;
    *out = json.substr(p + 1, end - p - 1);
    return true;
  }
  std::size_t end = p;
  while (end < json.size() && json[end] != ',' && json[end] != '}' && json[end] != '\n' && json[end] != ' ' &&
         json[end] != '\r')
    ++end;
  *out = json.substr(p, end - p);
  return !out->empty();
}

}  // namespace

bool parse_hex(const std::string& s, Color* out) {
  const std::size_t start = (!s.empty() && s[0] == '#') ? 1 : 0;
  if (s.size() - start != 6) return false;
  uint32_t v = 0;
  for (std::size_t i = start; i < s.size(); ++i) {
    const char c = s[i];
    int d;
    if (c >= '0' && c <= '9') d = c - '0';
    else if (c >= 'a' && c <= 'f') d = c - 'a' + 10;
    else if (c >= 'A' && c <= 'F') d = c - 'A' + 10;
    else return false;
    v = (v << 4) | static_cast<uint32_t>(d);
  }
  *out = rgb(v);
  return true;
}

std::string to_hex(const Color& c) {
  auto byte = [](double v) { return static_cast<int>(std::lround(std::clamp(v, 0.0, 1.0) * 255.0)); };
  char buf[8];
  std::snprintf(buf, sizeof buf, "#%02X%02X%02X", byte(c.r), byte(c.g), byte(c.b));
  return buf;
}

Color mix(const Color& a, const Color& b, double t) {
  return {a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t, a.b + (b.b - a.b) * t, a.a + (b.a - a.a) * t};
}

double luminance(const Color& c) {
  return 0.2126 * to_linear(c.r) + 0.7152 * to_linear(c.g) + 0.0722 * to_linear(c.b);
}

double contrast(const Color& a, const Color& b) {
  const double la = luminance(a), lb = luminance(b);
  return (std::max(la, lb) + 0.05) / (std::min(la, lb) + 0.05);
}

Color lighten(const Color& c, double delta) {
  Lab lab = to_oklab(c);
  lab.L = std::clamp(lab.L + delta, 0.0, 1.0);
  return from_oklab(lab, c.a);
}

Color ensure_contrast(const Color& fg, const Color& bg, double min_ratio) {
  if (contrast(fg, bg) >= min_ratio) return fg;
  // Head for whichever end (black or white) can give the most contrast against bg.
  const bool up = contrast(rgb(0xFFFFFF), bg) >= contrast(rgb(0x000000), bg);
  Lab lab = to_oklab(fg);
  Color best = fg;
  for (int i = 1; i <= 50; ++i) {
    Lab t = lab;
    const double u = i / 50.0;
    t.L = lab.L + ((up ? 1.0 : 0.0) - lab.L) * u;
    // Near the ends the chroma has to fall away, or the colour cannot get there.
    const double keep = 1.0 - u * u * u;
    t.a *= keep;
    t.b *= keep;
    best = from_oklab(t, fg.a);
    if (contrast(best, bg) >= min_ratio) break;
  }
  return best;
}

Hsv to_hsv(const Color& c) {
  const double hi = std::max({c.r, c.g, c.b}), lo = std::min({c.r, c.g, c.b}), d = hi - lo;
  Hsv out{0.0, hi > 0 ? d / hi : 0.0, hi};
  if (d > 0) {
    if (hi == c.r) out.h = std::fmod((c.g - c.b) / d + 6.0, 6.0);
    else if (hi == c.g) out.h = (c.b - c.r) / d + 2.0;
    else out.h = (c.r - c.g) / d + 4.0;
    out.h /= 6.0;
  }
  return out;
}

Color from_hsv(const Hsv& in) {
  const double h = std::fmod(std::clamp(in.h, 0.0, 1.0), 1.0) * 6.0;
  const double s = std::clamp(in.s, 0.0, 1.0), v = std::clamp(in.v, 0.0, 1.0);
  auto channel = [&](double n) {
    const double k = std::fmod(n + h, 6.0);
    return v - v * s * std::max(0.0, std::min({k, 4.0 - k, 1.0}));
  };
  return {channel(5.0), channel(3.0), channel(1.0), 1.0};
}

const std::array<NamedTheme, kThemeCount>& builtin_themes() {
  static const std::array<NamedTheme, kThemeCount> themes = {{
      {"Zaag Pink", ThemeSpec{}},
      {"Night City", {rgb(0x0A0B13), rgb(0xFCEE0A), rgb(0x00F0FF), rgb(0xFF2A6D), false}},
      {"Ice", {rgb(0xE8EEF6), rgb(0x2563EB), rgb(0x0E9384), rgb(0x7C3AED), false}},
      {"Mono", {rgb(0x101113), rgb(0xE6E8EC), rgb(0x9AA4B2), rgb(0x6C7686), false}},
  }};
  return themes;
}

Theme derive_theme(const ThemeSpec& spec) {
  Theme t;
  t.spec = spec;
  t.bg = spec.background.with(1.0);
  const Color white = rgb(0xFFFFFF), black = rgb(0x000000);
  t.light = contrast(black, t.bg) > contrast(white, t.bg);
  t.shine = white;
  t.panel = mix(t.bg, white, t.light ? 0.55 : 0.06);
  t.well = t.light ? mix(t.bg, white, 0.82) : mix(t.bg, black, 0.42);
  t.shadow = black.with(t.light ? 0.16 : 0.48);

  const Color ink = t.light ? mix(black, t.bg, 0.10) : mix(white, t.bg, 0.07);
  t.text = ensure_contrast(ink, t.panel, 7.0);
  t.text_dim = ensure_contrast(mix(t.text, t.panel, 0.38), t.panel, 4.5);
  t.text_faint = ensure_contrast(mix(t.text, t.panel, 0.60), t.panel, 2.4);
  t.grid = t.text.with(t.light ? 0.12 : 0.09);

  Color tertiary = spec.tertiary;
  if (spec.auto_tertiary) {
    // The secondary's lightness and chroma, with the hue turned by 75 degrees.
    const Lab s = to_oklab(spec.secondary);
    const double chroma = std::hypot(s.a, s.b), hue = std::atan2(s.b, s.a) + 75.0 * 3.14159265358979323846 / 180.0;
    tertiary = from_oklab({s.L, chroma * std::cos(hue), chroma * std::sin(hue)}, 1.0);
  }
  t.primary = ensure_contrast(spec.primary.with(1.0), t.panel, 3.0);
  t.secondary = ensure_contrast(spec.secondary.with(1.0), t.panel, 3.0);
  t.tertiary = ensure_contrast(tertiary.with(1.0), t.panel, 3.0);
  const Color dark = mix(black, t.primary, 0.12), pale = white;
  t.on_primary = contrast(dark, t.primary) >= contrast(pale, t.primary) ? dark : pale;
  return t;
}

Color Theme::band(int i) const {
  static constexpr double kShift[6] = {0.0, 0.11, -0.12, 0.19, -0.06, 0.06};
  const Color c = lighten(accent(i), kShift[(i / 3) % 6]);
  return ensure_contrast(c, well, 2.2);
}

int env_slot_of(int env) {
  static constexpr int kOscSlot[kPresetOscs] = {1, 2, 0};  // SUB, OSC A, OSC B
  return env < kOscEnvs ? kOscSlot[std::max(0, env)] : (env - kOscEnvs) % 4;
}

Color Theme::env_slot(int k) const {
  if (k % 4 < 3) return accent(k % 4);
  return ensure_contrast(mix(primary, text, 0.55), well, 3.0);
}

Color Theme::env(int i) const { return env_slot(env_slot_of(i)); }

Size clamp_size(Size s) {
  return {std::clamp(s.w, kMinWidth, kMaxWidth), std::clamp(s.h, kMinHeight, kMaxHeight)};
}

std::string settings_to_json(const Settings& s, bool verbose_logging) {
  std::string out = "{\n  \"version\": 1,\n";
  out += std::string("  \"verbose_logging\": ") + (verbose_logging ? "true" : "false") + ",\n";
  out += "  \"background\": \"" + to_hex(s.theme.background) + "\",\n";
  out += "  \"primary\": \"" + to_hex(s.theme.primary) + "\",\n";
  out += "  \"secondary\": \"" + to_hex(s.theme.secondary) + "\",\n";
  out += "  \"tertiary\": \"" + to_hex(s.theme.tertiary) + "\",\n";
  out += std::string("  \"auto_tertiary\": ") + (s.theme.auto_tertiary ? "true" : "false") + ",\n";
  out += "  \"scale\": " + std::to_string(s.scale) + ",\n";
  out += "  \"width\": " + std::to_string(s.size.w) + ",\n";
  out += "  \"height\": " + std::to_string(s.size.h) + "\n}\n";
  return out;
}

bool settings_verbose_logging(const std::string& json) {
  std::string v;
  return json_value(json, "verbose_logging", &v) && v == "true";
}

bool settings_add_verbose_logging(std::string* json) {
  std::string v;
  Settings ignored;
  if (!settings_from_json(*json, &ignored) || json_value(*json, "verbose_logging", &v)) return false;
  const std::size_t open = json->find('{');
  const std::size_t next = json->find_first_not_of(" \t\r\n", open + 1);
  json->insert(open + 1, std::string("\n  \"verbose_logging\": false") + ((*json)[next] == '}' ? "\n" : ","));
  return true;
}

bool settings_from_json(const std::string& json, Settings* out) {
  const std::size_t first = json.find_first_not_of(" \t\r\n");
  const std::size_t last = json.find_last_not_of(" \t\r\n");
  if (first == std::string::npos || json[first] != '{' || json[last] != '}') return false;
  Settings s;
  std::string v;
  if (json_value(json, "background", &v)) parse_hex(v, &s.theme.background);
  if (json_value(json, "primary", &v)) parse_hex(v, &s.theme.primary);
  if (json_value(json, "secondary", &v)) parse_hex(v, &s.theme.secondary);
  if (json_value(json, "tertiary", &v)) parse_hex(v, &s.theme.tertiary);
  if (json_value(json, "auto_tertiary", &v)) s.theme.auto_tertiary = v == "true";
  if (json_value(json, "scale", &v)) {
    const int n = std::atoi(v.c_str());
    if (std::find(kScales.begin(), kScales.end(), n) != kScales.end()) s.scale = n;
  }
  if (json_value(json, "width", &v) && std::atoi(v.c_str()) > 0) s.size.w = std::atoi(v.c_str());
  if (json_value(json, "height", &v) && std::atoi(v.c_str()) > 0) s.size.h = std::atoi(v.c_str());
  s.size = clamp_size(s.size);
  *out = s;
  return true;
}

}  // namespace zaagbaker::ui
