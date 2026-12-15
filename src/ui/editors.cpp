#ifndef _USE_MATH_DEFINES
#define _USE_MATH_DEFINES
#endif

#include "ui/editors.h"

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstdio>

#include "dsp.h"
#include "ui/modulation.h"

namespace zaagbaker::ui {
namespace {

const Color kWhite = rgb(0xFFFFFF), kBlack = rgb(0x000000);

template <typename... A>
std::string format(const char* fmt, A... a) {
  char buf[128];
  std::snprintf(buf, sizeof buf, fmt, a...);
  return buf;
}

std::string hertz(double f) { return f < 1000.0 ? format("%.0f Hz", f) : format("%.2f kHz", f / 1000.0); }

// Menu drawings of the band types.
std::vector<Point> band_glyph(int type) {
  switch (type) {
    case 2: return {{0, .8}, {.3, .75}, {.45, .15}, {.55, .15}, {.7, .75}, {1, .8}};
    case 6: {
      // Five narrow peaks, as MULTI PEAK draws them.
      std::vector<Point> five = {{0, .84}};
      for (int k = 0; k < 5; ++k) {
        const double c = .1 + .2 * k;
        five.push_back({c - .055, .80});
        five.push_back({c - .030, .50});
        five.push_back({c, .26});
        five.push_back({c + .030, .50});
        five.push_back({c + .055, .80});
      }
      five.push_back({1, .84});
      return five;
    }
    case 8: return {{0, .85}, {.2, .55}, {.28, .7}, {.38, .3}, {.45, .55}, {.5, .05}, {.55, .55}, {.62, .3}, {.72, .7}, {.8, .55}, {1, .85}};
    case 1: return {{0, .2}, {.3, .22}, {.6, .78}, {1, .8}};
    case 4: return {{0, .8}, {.4, .78}, {.7, .22}, {1, .2}};
    case 0: return {{0, 1}, {.2, .6}, {.36, .34}, {.55, .27}, {1, .27}};
    case 5: return {{0, .27}, {.45, .27}, {.64, .34}, {.8, .6}, {1, 1}};
    case 3: return {{0, .25}, {.34, .27}, {.46, .5}, {.5, 1}, {.54, .5}, {.66, .27}, {1, .25}};
    default: return {{0, .8}, {.125, .2}, {.25, .8}, {.375, .2}, {.5, .8}, {.625, .2}, {.75, .8}, {.875, .2}, {1, .8}};
  }
}

constexpr const char* kSegmentNames[dsp::kSegmentTypes] = {"CURVE", "LINEAR", "S-CURVE", "HOLD", "STAIRS"};

std::vector<Point> segment_glyph(int type) {
  switch (type) {
    case dsp::kSegmentLinear: return {{0, 1}, {1, 0}};
    case dsp::kSegmentSCurve: return {{0, 1}, {.25, .93}, {.4, .75}, {.6, .25}, {.75, .07}, {1, 0}};
    case dsp::kSegmentHold: return {{0, .9}, {.9, .9}, {.9, .05}, {1, .05}};
    case dsp::kSegmentStairs: return {{0, 1}, {.33, 1}, {.33, .66}, {.66, .66}, {.66, .33}, {1, .33}, {1, 0}};
    default: return {{0, 1}, {.15, .65}, {.35, .35}, {.62, .12}, {1, 0}};
  }
}

}  // namespace

double band_response(const BandData& b, double f, double sr) {
  if (!b.enabled) return 0.0;
  if (b.type == 7) {
    // The comb as BandFilter runs it: (1 - m) + m (1 - fb) / (1 - fb z^-D).
    const double fb = std::clamp<double>(b.comb_fb, 0.0, 0.95), m = std::clamp<double>(b.comb_mix, 0.0, 1.0);
    const int delay = std::clamp(static_cast<int>(sr / std::max(20.0, static_cast<double>(b.freq))), 1,
                                 dsp::BandFilter::kCombSize - 1);
    const std::complex<double> z = std::polar(1.0, -dsp::kTwoPi * f / sr * delay);
    const std::complex<double> h = (1.0 - m) + m * (1.0 - fb) / (1.0 - fb * z);
    return 20.0 * std::log10(std::max(std::abs(h), 1e-30));
  }
  const dsp::BandDesign d = dsp::design_band(b.type, b.freq, b.gain_db, b.q, b.slope, b.spread, sr, b.peaks, b.spread_mode,
                                 b.spread_dir);
  return d.count ? dsp::detail::response_db(d.s, d.count, f, sr) : 0.0;
}

// ---- EQ ----

namespace {
// A module that is not there: for the moment between a removal and the rebuild.
const ModuleData& module_or_none(const Patch& p, int uid) {
  static const ModuleData none = make_module(ModuleType::Eq, 0);
  const ModuleData* m = find_module(p.rack, uid);
  return m ? *m : none;
}
}  // namespace

const ModuleData& EqEditor::module() const { return module_or_none(model_.preset(), uid_); }

Point EqEditor::point_of(const BandData& b) const {
  const Axes a = axes();
  const double gain = band_has_gain(b.type) ? std::clamp<double>(b.gain_db, kMinGain, kMaxGain) : 0.0;
  return {a.fx(std::clamp<double>(b.freq, kMinFreq, kMaxFreq)), a.fy(gain)};
}

Point EqEditor::position(int i) const { return point_of(band(i)); }

std::vector<EqEditor::Ghost> EqEditor::ghosts() const {
  std::vector<Ghost> out;
  const Patch& p = model_.preset();
  float env[kModSources];
  if (!module().enabled || !modulation_now(p, model_.live(), env)) return out;
  for (int i = 0; i < kEqBands; ++i) {
    const int first = band_target(module(), i);
    if (!module().eq.band[i].enabled || !moving_now(p, model_.live(), first, env, 3)) continue;
    const BandData now = band_under_modulation(p, uid_, i, env);
    out.push_back({i, now, point_of(now)});
  }
  return out;
}

void EqEditor::move_to(int i, double x, double y) {
  BandData b = band(i);
  const Axes a = axes();
  b.freq = static_cast<float>(std::clamp<double>(a.freq_at(x), kMinFreq, kMaxFreq));
  if (band_has_gain(b.type)) b.gain_db = static_cast<float>(std::clamp<double>(a.db_at(y), kMinGain, kMaxGain));
  put(i, b);
}

void EqEditor::begin_group_move(const std::set<int>& points) {
  group_start_.clear();
  for (const int i : points)
    if (present(i)) group_start_.push_back({i, band(i).freq, band(i).gain_db});
}

void EqEditor::move_group(double dx, double dy) {
  const Axes a = axes();
  // The whole group stops when its first band reaches an edge, so it keeps its shape. A band
  // that started outside the plot's range does not hold the others back.
  constexpr double kUnbounded = 1e9;
  double left = -kUnbounded, right = kUnbounded, down = -kUnbounded, up = kUnbounded;
  for (const Start& s : group_start_) {
    left = std::max(left, std::min(0.0, a.fx(kMinFreq) - a.fx(s.freq)));
    right = std::min(right, std::max(0.0, a.fx(kMaxFreq) - a.fx(s.freq)));
    if (!band_has_gain(band(s.band).type)) continue;
    down = std::max(down, std::min(0.0, static_cast<double>(kMinGain - s.gain_db)));
    up = std::min(up, std::max(0.0, static_cast<double>(kMaxGain - s.gain_db)));
  }
  // The same distance across is the same frequency ratio; the same distance up, the same dB.
  const double ratio = std::pow(1000.0, std::clamp(dx, left, right) / a.w);
  const double gain = std::clamp(a.db_at(a.y + dy) - a.db_at(a.y), down, up);
  for (const Start& s : group_start_) {
    BandData b = band(s.band);
    if (!b.enabled) continue;
    b.freq = static_cast<float>(s.freq * ratio);
    if (band_has_gain(b.type)) b.gain_db = static_cast<float>(s.gain_db + gain);
    put(s.band, b);
  }
}

int EqEditor::add_at(double x, double y) {
  const int i = free_band(model_.preset(), uid_);
  if (i < 0) return -1;
  const Axes a = axes();
  put(i, new_band(static_cast<float>(a.freq_at(x)), static_cast<float>(a.db_at(y))));
  // A bypassed EQ would not be heard.
  if (!module().enabled) model_.send(Edit::module_on(uid_, true));
  return i;
}

void EqEditor::remove(int i) {
  BandData b = band(i);
  b.enabled = false;
  put(i, b);
  // Its modulation links go with it: they would only take up the envelopes' places.
  const int first = band_target(module(), i);
  for (int env = 0; env < kModSources && first >= 0; ++env) {
    const EnvLinks links = read_links(model_.preset(), env);
    EnvLinks kept;
    for (int k = 0; k < links.count; ++k) {
      const int target = links.routes[k].target;
      if (target < first || target >= first + 3) kept.routes[kept.count++] = links.routes[k];
    }
    if (kept.count != links.count) model_.send(Edit::of_links(env, kept));
  }
}

int EqEditor::multi_peak_band() const {
  if (focus_ < 0 || focus_ >= kEqBands || !band(focus_).enabled || band(focus_).type != 6) return -1;
  return focus_;
}

bool EqEditor::press(const MouseEvent& e) {
  const int picked = pick(e.x, e.y);
  if (picked >= 0) focus_ = picked;
  return PointEditor::press(e);
}

void EqEditor::link_targets(std::vector<LinkTarget>& out) const {
  const std::string name = module_short_name(model_.preset().rack, uid_);
  for (int i = 0; i < kEqBands; ++i) {
    if (!present(i)) continue;
    LinkTarget target;
    target.at = position(i);
    target.radius = kBandDotRadius;
    target.name = name + " " + std::to_string(i + 1);
    const int first = band_target(module(), i);
    target.valid = first >= 0;
    if (target.valid) {
      const int type = band(i).type;
      target.params = {first, first + 1, first + 2};
      // A comb has neither gain nor Q.
      target.usable = {band_has_gain(type), true, type != 7};
      if (!module().enabled) target.note = "this EQ is bypassed";
    }
    out.push_back(std::move(target));
  }
}

std::vector<MenuItem> EqEditor::type_items(int i) {
  std::vector<MenuItem> items;
  for (const BandType& type : kBandTypes) {
    MenuItem item;
    item.label = type.name;
    item.glyph = band_glyph(type.id);
    item.checked = band(i).type == type.id;
    const int id = type.id;
    item.action = [this, i, id] {
      BandData b = band(i);
      b.type = id;
      if (id == 7 && b.comb_mix <= 0.0f) b.comb_mix = 0.5f;
      if (id == 7 && b.comb_fb <= 0.0f) b.comb_fb = 0.6f;
      put(i, b);
    };
    items.push_back(item);
  }
  // A band an envelope or macro moves can open its link inspector from here too.
  if (band_routed(model_.preset(), uid_, i)) {
    MenuItem link;
    link.label = "Edit Modulation Link";
    link.separator = !items.empty();
    const Point at = position(i);
    link.action = [this, i, at] {
      const int first = band_target(module(), i);
      if (first < 0) return;
      model_.open_link_inspector(module_short_name(model_.preset().rack, uid_) + " " + std::to_string(i + 1),
                                 {first, first + 1, first + 2}, at.x, at.y);
    };
    items.push_back(std::move(link));
  }
  return items;
}

bool EqEditor::adjust(int i, double steps, bool secondary, bool fine) {
  BandData b = band(i);
  const double amount = steps * (fine ? 0.25 : 1.0);
  const int notch = steps > 0 ? 1 : -1;
  if (b.type == 7) {
    float& v = secondary ? b.comb_mix : b.comb_fb;
    v = static_cast<float>(std::clamp(v + 0.03 * amount, 0.0, secondary ? 1.0 : 0.95));
  } else if (!secondary) {
    b.q = static_cast<float>(std::clamp<double>(b.q * std::exp2(0.2 * amount), kMinQ, kMaxQ));
  } else if (band_has_slope(b.type)) {
    // Slope 0 is a plain bell; for the cuts it equals slope 1.
    const int lowest = b.type == 2 ? 0 : 1;
    b.slope = static_cast<float>(std::clamp(static_cast<int>(std::lround(b.slope)) + notch, lowest, 4));
  } else if (band_has_spread(b.type)) {
    b.spread = static_cast<float>(std::clamp(b.spread + 0.05 * amount, 0.0, 3.0));
  } else {
    return false;
  }
  put(i, b);
  return true;
}

PointEditor::Readout EqEditor::describe(int i) const {
  const BandData& b = band(i);
  Readout r;
  r.title = format("BAND %d  \xC2\xB7  %s%s%s", i + 1, band_type_name(b.type),
                   band_routed(model_.preset(), uid_, i) ? "  \xC2\xB7  MOD" : "",
                   module().enabled ? "" : "  \xC2\xB7  BYPASSED");
  r.detail = hertz(b.freq);
  if (b.type == 7) {
    r.detail += format("   FEEDBACK %.2f   MIX %.2f", b.comb_fb, b.comb_mix);
    r.hint = "scroll: feedback   shift: mix   right-click: type";
    return r;
  }
  if (band_has_gain(b.type)) r.detail += format("   %+.1f dB", b.gain_db);
  r.detail += format("   Q %.2f", b.q);
  r.hint = "scroll: Q   right-click: type";
  if (band_has_slope(b.type)) {
    r.detail += format("   SLOPE %d", static_cast<int>(std::lround(b.slope)));
    r.hint = "scroll: Q   shift: slope   right-click: type";
  } else if (band_has_spread(b.type)) {
    r.detail += format("   SPREAD %.2f", b.spread);
    if (b.type == 6)
      r.detail += format("   %d PEAKS   %s", b.peaks, kSpreadModeNames[std::clamp(b.spread_mode, 0, dsp::kSpreadModeCount - 1)]);
    r.hint = "scroll: Q   shift: spread   right-click: type";
  }
  return r;
}

std::string EqEditor::full_message() const { return format("ALL %d BANDS ARE IN USE", kEqBands); }

void EqEditor::scene(StaticScene& s) const { s.wells.push_back({bounds_.x - 8, bounds_.y - 6, bounds_.w + 16, bounds_.h + 12}); }

void EqEditor::decorate(const Painter& p) const {
  const Axes a = axes();
  const Theme& t = p.t;
  for (double db = -36; db <= 48; db += 12) {
    p.r.fill({a.x, a.fy(db) - 0.5, a.w, 1}, 0, db == 0 ? t.text.with(t.grid.a * 2.2) : t.grid);
    if (db < 48) p.label(a.x + 3, a.fy(db) - 3, format("%+.0f", db), 9, t.text_faint);
  }
  // The top label would touch the next one on a short plot.
  if (a.h >= 170) p.label(a.x + 3, a.y + 9, "+48", 9, t.text_faint);
  for (double f : {50.0, 100.0, 200.0, 500.0, 1000.0, 2000.0, 5000.0, 10000.0})
    p.r.fill({a.fx(f) - 0.5, a.y, 1, a.h}, 0, t.grid);
  for (auto [f, name] : {std::pair{100.0, "100"}, {1000.0, "1k"}, {10000.0, "10k"}})
    p.label(a.fx(f) + 4, a.y + a.h - 4, name, 9, t.text_faint);
}

// Spectrum under the curve, in the FL Studio EQ2 style: soft columns that add up to an
// intensity, shown from clear through the primary colour to near white.
void EqEditor::paint_spectrum(const Painter& p) const {
  constexpr double kTop = -8.0, kFloor = -56.0;
  const Axes a = axes();
  const SpectrumAnalyser& an = model_.spectrum(uid_);
  const int cols = std::max(1, static_cast<int>(a.w * p.r.scale()));
  const int rows = std::max(2, static_cast<int>(a.h * p.r.scale()));
  std::vector<double> level(cols, 0.0);
  bool any = false;
  const int n = SpectrumAnalyser::kPoints;
  for (int k = 0; k < n; ++k) {
    // Cubed, so typical program material stays faint and only the strong peaks light up.
    const double lin = std::clamp((an.db(k) - kFloor) / (kTop - kFloor), 0.0, 1.0);
    const double v = lin * lin * lin;
    if (v <= 0.001) continue;
    any = true;
    const double spacing = (a.fx(20.0 * std::pow(1000.0, (k + 1.0) / n)) -
                            a.fx(20.0 * std::pow(1000.0, static_cast<double>(k) / n))) * cols / a.w;
    const double half = std::max(2.0, 1.5 * spacing);
    const double centre = (k + 0.5) / n * cols;
    for (int x = std::max(0, static_cast<int>(centre - half)); x < std::min(cols, static_cast<int>(centre + half) + 1); ++x)
      level[x] += v * std::max(0.0, 1.0 - std::fabs(x + 0.5 - centre) / half);
  }
  if (!any) return;
  const Theme& t = p.t;
  const Color hot = mix(t.primary, t.light ? t.text : kWhite, 0.75);
  std::vector<uint32_t> column(cols);
  for (int x = 0; x < cols; ++x) {
    const double v = std::clamp(level[x], 0.0, 1.0);
    Color c = v < 0.5 ? t.primary : mix(t.primary, hot, (v - 0.5) * 2.0);
    c.a = v < 0.5 ? v * 2.0 * 0.55 : 0.55 + (v - 0.5) * 0.7;
    column[x] = premultiplied(c);
  }
  Image img(cols, rows);
  for (int y = 0; y < rows; ++y) {
    // Fainter towards the top. All four premultiplied channels scale together.
    const uint32_t k = static_cast<uint32_t>((0.30 + 0.70 * y / (rows - 1.0)) * 256.0);
    uint32_t* out = img.row(y);
    for (int x = 0; x < cols; ++x) {
      const uint32_t px = column[x];
      out[x] = ((((px & 0x00FF00FFu) * k) >> 8) & 0x00FF00FFu) | ((((px >> 8) & 0x00FF00FFu) * k) & 0xFF00FF00u);
    }
  }
  p.r.image(img, a.x, a.y);
}

namespace {
constexpr int kCurveSteps = 1024;
}

// A dense log grid plus a point on every bare peak, so a narrow resonance is never cut short
// by landing between two samples.
std::vector<double> EqEditor::sample_frequencies() const {
  std::vector<double> freqs;
  freqs.reserve(kCurveSteps + 1 + kEqBands * 16);
  for (int i = 0; i <= kCurveSteps; ++i) freqs.push_back(20.0 * std::pow(1000.0, i / double(kCurveSteps)));
  const auto add = [&](double hz) {
    if (hz > kMinFreq && hz < kMaxFreq) freqs.push_back(hz);
  };
  for (const BandData& b : module().eq.band) {
    if (!b.enabled) continue;
    add(b.freq);
    if (b.type == 6) {
      const int peaks = std::clamp(b.peaks, dsp::kMultiPeakMin, dsp::kMultiPeakMax);
      const int span = peaks - 1;
      const double reach = b.spread_dir == dsp::kSpreadDirCentered ? span * 0.5 : static_cast<double>(span);
      for (int i = 0; i < peaks; ++i) {
        const double octaves =
            dsp::detail::multi_peak_shape(dsp::detail::multi_peak_slot(i, peaks, b.spread_dir), b.spread_mode) * reach *
            b.spread;
        add(b.freq * std::exp2(octaves));
      }
    } else if (b.type == 8) {
      for (int n = -3; n <= 3; ++n) add(b.freq * std::exp2(n * b.spread / 2.0));
    }
  }
  std::sort(freqs.begin(), freqs.end());
  freqs.erase(std::unique(freqs.begin(), freqs.end()), freqs.end());
  return freqs;
}

// Adds a band's response (dB) at each sampled frequency.
void EqEditor::add_response(const BandData& b, const std::vector<double>& freqs, std::vector<double>& db) const {
  if (!b.enabled) return;
  const double sr = model_.sample_rate();
  if (b.type == 7) {
    for (std::size_t i = 0; i < freqs.size(); ++i) db[i] += band_response(b, freqs[i], sr);
    return;
  }
  const dsp::BandDesign d = dsp::design_band(b.type, b.freq, b.gain_db, b.q, b.slope, b.spread, sr, b.peaks, b.spread_mode,
                                             b.spread_dir);
  if (!d.count) return;
  for (std::size_t i = 0; i < freqs.size(); ++i) db[i] += dsp::detail::response_db(d.s, d.count, freqs[i], sr);
}

std::vector<Point> EqEditor::to_points(const std::vector<double>& freqs, const std::vector<double>& db) const {
  const Axes a = axes();
  std::vector<Point> pts(freqs.size());
  for (std::size_t i = 0; i < freqs.size(); ++i)
    pts[i] = {a.fx(freqs[i]), a.fy(std::clamp<double>(db[i], kMinGain, kMaxGain))};
  return pts;
}

std::vector<Point> EqEditor::curve_points(const BandData* bands, int count) const {
  const std::vector<double> freqs = sample_frequencies();
  std::vector<double> db(freqs.size(), 0.0);
  for (int b = 0; b < count; ++b) add_response(bands[b], freqs, db);
  return to_points(freqs, db);
}

std::vector<Point> EqEditor::modulated_curve(const std::vector<Ghost>& moving, Still& rest) const {
  const BandData* bands = module().eq.band;
  const std::vector<double> freqs = sample_frequencies();
  std::vector<bool> moves(kEqBands, false);
  for (const Ghost& g : moving) moves[g.band] = true;
  // Only the moving bands are worked out every frame; the sum of the others is kept.
  Hash key;
  key.add(model_.sample_rate()).add(freqs.size());
  for (int i = 0; i < kEqBands; ++i) {
    const BandData& b = bands[i];
    key.add(moves[i] ? true : false).add(b.enabled).add(b.type).add(b.freq).add(b.gain_db).add(b.q).add(b.slope)
        .add(b.spread).add(b.comb_fb).add(b.comb_mix).add(b.peaks).add(b.spread_mode).add(b.spread_dir);
  }
  if (rest.db.empty() || rest.db.size() != freqs.size() || rest.key != key.value()) {
    rest.db.assign(freqs.size(), 0.0);
    rest.key = key.value();
    for (int i = 0; i < kEqBands; ++i)
      if (!moves[i]) add_response(bands[i], freqs, rest.db);
  }
  std::vector<double> db = rest.db;
  for (const Ghost& g : moving) add_response(g.now, freqs, db);
  return to_points(freqs, db);
}

void EqEditor::paint(const Painter& p) {
  const Axes a = axes();
  const Theme& t = p.t;
  if (model_.live() && !p.draft) paint_spectrum(p);

  const BandData* bands = module().eq.band;
  const int count = kEqBands;
  const bool on = module().enabled;
  const bool side = module().eq.mode == kEqSide;
  Hash content;
  content.add(side).add(on).add(model_.sample_rate());
  for (int i = 0; i < count; ++i)
    content.add(bands[i].enabled).add(bands[i].type).add(bands[i].freq).add(bands[i].gain_db).add(bands[i].q)
        .add(bands[i].slope).add(bands[i].spread).add(bands[i].comb_fb).add(bands[i].comb_mix)
        .add(bands[i].peaks).add(bands[i].spread_mode).add(bands[i].spread_dir);

  // Behind the curve: a white line showing the response as modulation has it right now.
  const Color white = t.light ? t.text : kWhite;
  const std::vector<Ghost> moving = ghosts();
  if (!moving.empty()) {
    const std::vector<Point> pts = modulated_curve(moving, still_);
    p.r.polyline(pts.data(), pts.size(), white.with(t.light ? 0.60 : 0.82), 1.6);
  }

  p.layer(layer, a.rect().grown(8), content.value(), [&](Painter& into) {
    const std::vector<Point> pts = curve_points(bands, count);
    const Color c = side ? t.secondary : t.primary;
    const double zero = a.fy(0.0);
    // A bypassed EQ is shown, faintly: its bands can still be edited.
    if (on) into.curve(pts, c, 2.0, &zero);
    else into.r.polyline(pts.data(), pts.size(), t.text_dim.with(0.55), 1.4);
  });

  // The hovered band's own response, in its colour.
  for (int i = 0; i < count; ++i) {
    const double g = glow(i);
    if (g <= 0.0 || !bands[i].enabled) continue;
    const std::vector<Point> own = curve_points(&bands[i], 1);
    const double zero = a.fy(0.0);
    const Color c = t.band(i);
    p.r.area(own.data(), own.size(), zero, c.with(0.28 * g), c.with(0.06 * g));
    p.r.polyline(own.data(), own.size(), c.with(0.9 * g), 1.5);
  }

  // Ghost points, behind the real ones.
  for (const Ghost& ghost : moving) {
    char key[32];
    std::snprintf(key, sizeof key, "dot/ghost/%d", ghost.band);
    if (p.sprite(key, ghost.at.x - kGhostRadius, ghost.at.y - kGhostRadius, kDotPad)) continue;
    const Color c = t.band(ghost.band);
    p.r.circle(ghost.at.x, ghost.at.y, kGhostHalo, c.with(0.14));
    p.r.circle(ghost.at.x, ghost.at.y, kGhostRadius, c.with(0.42));
    p.r.arc(ghost.at.x, ghost.at.y, kGhostRadius, 0, 2 * M_PI, white.with(0.78), 1.3);
  }

  for (int i = 0; i < count; ++i) {
    if (!bands[i].enabled) continue;
    const Point q = position(i);
    const Color c = t.band(i);
    const double g = glow(i);
    char key[32];
    std::snprintf(key, sizeof key, "dot/band/%d", i);
    p.dot(key, q.x, q.y, kBandDotRadius, c, g);
    if (selected(i)) p.r.arc(q.x, q.y, kBandDotRadius + 3.5, 0, 2 * M_PI, white, 1.6);
    const Color ink = contrast(kBlack, c) >= contrast(kWhite, c) ? rgb(0x0B0B10) : kWhite;
    p.label(q.x, q.y + 3.2 + 0.3 * g, format("%d", i + 1), 9 + 1.5 * g, ink, true, Align::Center);
  }
  paint_selection_box(p);
}

void EqEditor::hash(Hash& h) const {
  PointEditor::hash(h);
  h.add(uid_).add(multi_peak_band());
}

void EqEditor::live_hash(Hash& h) const {
  if (!model_.live()) return;
  for (const Ghost& g : ghosts()) h.add(g.band).add(g.now.freq).add(g.now.gain_db).add(g.now.q);
  h.add(uid_);
  // The spectrum in quarter dB; below the display's floor it all looks the same.
  for (int k = 0; k < SpectrumAnalyser::kPoints; ++k)
    h.add(static_cast<int>(std::max(model_.spectrum(uid_).db(k), -56.0) * 4.0));
}

// ---- Envelope ----

bool EnvelopeEditor::legacy() const { return env_ < kOscEnvs && model_.preset().osc[env_].legacy_adsr; }

Point EnvelopeEditor::position(int i) const {
  const EnvShape e = shape();
  return at(std::clamp<double>(e.pts[i].x, 0.0, 1.0), std::clamp<double>(e.pts[i].y, 0.0, 1.0));
}

double EnvelopeEditor::beats() const { return model_.preset().env[env_].beats; }

double EnvelopeEditor::grid_step() const {
  // Keep 64ths out of cramped plots. LINE snaps to the same subdivisions we draw.
  constexpr double thirty_second = 1.0 / 8, sixty_fourth = 1.0 / 16;
  return bounds_.w * sixty_fourth >= 4 * beats() ? sixty_fourth : thirty_second;
}

// Points snap to the ruler when it is on: a point's time moves in steps of the ruler.
void EnvelopeEditor::move_to(int i, double x, double y) {
  EnvShape e = shape();
  double fx = (x - bounds_.x) / bounds_.w;
  const int snap = snap_index(model_, env_);
  const double step = snap == 1 ? 0.0 : grid_step();
  if (step > 0.0 && beats() > 0.0) {
    const double steps = beats() / step;
    fx = std::round(fx * steps) / steps;
  }
  move_env_point(e, i, static_cast<float>(fx), static_cast<float>(1.0 - (y - bounds_.y) / bounds_.h));
  put(e);
}

int EnvelopeEditor::add_at(double x, double y) {
  EnvShape e = shape();
  double fx = (x - bounds_.x) / bounds_.w;
  const int snap = snap_index(model_, env_);
  const double step = snap == 1 ? 0.0 : grid_step();
  if (step > 0.0 && beats() > 0.0) fx = std::round(fx * beats() / step) * step / beats();
  const int i = insert_env_point(e, kMaxEnvPoints, static_cast<float>(fx),
                                 static_cast<float>(1.0 - (y - bounds_.y) / bounds_.h));
  if (i >= 0) put(e);
  return i;
}

void EnvelopeEditor::remove(int i) {
  EnvShape e = shape();
  if (remove_env_point(e, i)) put(e);
}

std::vector<MenuItem> EnvelopeEditor::type_items(int i) {
  const EnvShape e = shape();
  const int seg = env_segment(e, i);
  std::vector<MenuItem> items;
  for (int type = 0; type < dsp::kSegmentTypes; ++type) {
    MenuItem item;
    item.label = kSegmentNames[type];
    item.glyph = segment_glyph(type);
    item.checked = e.pts[seg].type == type;
    item.action = [this, seg, type] {
      EnvShape now = shape();
      ShapePt& p = now.pts[seg];
      if (p.type == type) return;
      // A curve value means something else to stairs, and an S-curve of 0 is a straight line.
      if (type == dsp::kSegmentStairs) p.curve = dsp::stair_curve(4);
      else if (p.type == dsp::kSegmentStairs) p.curve = 0.0f;
      if (type == dsp::kSegmentSCurve && p.curve == 0.0f) p.curve = 0.7f;
      p.type = type;
      put(now);
    };
    items.push_back(item);
  }
  return items;
}

bool EnvelopeEditor::adjust(int i, double steps, bool secondary, bool fine) {
  EnvShape e = shape();
  const int seg = env_segment(e, i);
  ShapePt& p = e.pts[seg];
  if (secondary || !segment_has_curve(p.type)) return false;
  if (p.type == dsp::kSegmentStairs) {
    p.curve = dsp::stair_curve(dsp::stair_count(p.curve) + (steps > 0 ? 1 : -1));
  } else {
    // Scrolling up bends a plain curve upwards on screen, whichever way the segment runs:
    // for a rising one that is a negative curve value. An S-curve just gets stronger.
    const double direction = p.type == dsp::kSegmentCurve && e.pts[seg + 1].y >= p.y ? -1.0 : 1.0;
    p.curve = static_cast<float>(std::clamp(p.curve + direction * 0.08 * steps * (fine ? 0.25 : 1.0), -1.0, 1.0));
  }
  put(e);
  return true;
}

PointEditor::Readout EnvelopeEditor::describe(int i) const {
  const EnvShape e = shape();
  const int seg = env_segment(e, i);
  const ShapePt& s = e.pts[seg];
  const int type = std::clamp(s.type, 0, dsp::kSegmentTypes - 1);
  const double beats = model_.preset().env[env_].beats;
  Readout r;
  r.title = format("POINT %d  \xC2\xB7  %s%s", i + 1, kSegmentNames[type], seg == i ? "" : " (BEFORE)");
  r.detail = format("%.2f beats   %.2f", e.pts[i].x * beats, e.pts[i].y);
  if (type == dsp::kSegmentStairs) r.detail += format("   %d STEPS", dsp::stair_count(s.curve));
  else if (segment_has_curve(type)) r.detail += format("   STRENGTH %+.2f", s.curve);
  r.hint = segment_has_curve(type) ? (type == dsp::kSegmentStairs ? "scroll: steps   " : "scroll: strength   ") : "";
  r.hint += "right-click: type";
  if (env_point_removable(e, i)) r.hint += "   double-click: delete";
  return r;
}

void EnvelopeEditor::paint(const Painter& p) {
  const EnvShape e = shape();
  const Theme& t = p.t;
  const Rect& q = bounds_;
  const Color c = line_colour(t).with(e.enabled && !legacy() ? 1.0 : 0.42);
  // A playhead and the hovered segment are drawn over the stored curve.
  // The curve between x0 and x1, with extra samples at the corners so steps stay sharp.
  auto samples = [&](double x0, double x1) {
    std::vector<double> xs;
    const int n = std::max(8, static_cast<int>(160 * (x1 - x0)));
    for (int k = 0; k <= n; ++k) xs.push_back(x0 + (x1 - x0) * k / n);
    for (int i = 0; i + 1 < e.points; ++i) {
      const double a = e.pts[i].x, b = e.pts[i + 1].x;
      const int steps = e.pts[i].type == dsp::kSegmentStairs ? dsp::stair_count(e.pts[i].curve) : 1;
      for (int k = 0; k <= steps; ++k) {
        const double edge = a + (b - a) * k / steps;
        for (const double x : {edge - 1e-5, edge + 1e-5})
          if (x > x0 && x < x1) xs.push_back(x);
      }
    }
    std::sort(xs.begin(), xs.end());
    std::vector<Point> pts;
    for (const double x : xs) {
      const Point at_x = at(x, std::clamp(dsp::shape_eval(e.pts, e.points, x), 0.0, 1.0));
      pts.push_back(at_x);
    }
    return pts;
  };
  const double step = grid_step();
  const int meter = meter_index(model_, env_);
  const int bar = kMeterNumerator[meter];
  Hash content;
  content.add(env_).add(e.enabled).add(e.points).add(c.a).add(step).add(meter).add(beats());
  for (int i = 0; i < e.points; ++i) content.add(e.pts[i].x).add(e.pts[i].y).add(e.pts[i].curve).add(e.pts[i].type);
  if (e.points > 0)
    p.layer(layer, q.grown(8), content.value(), [&](Painter& into) {
       // The finest subdivisions stay quiet; sixteenths provide the main rhythm of the grid.
       if (beats() > 0.0) {
         const int n = std::clamp(static_cast<int>(std::ceil(beats() / step)), 1, 512);
         for (int k = 1; k < n; ++k) {
           const double time = k * step;
           if (std::fabs(std::remainder(time, bar)) < 1e-6) continue;
           const double x = std::round(q.x + q.w * time / beats());
           const bool sixteenth = std::fabs(std::remainder(time, 0.25)) < 1e-6;
           const bool thirty_second = std::fabs(std::remainder(time, 0.125)) < 1e-6;
           const double opacity = sixteenth ? 0.23 : thirty_second ? 0.11 : 0.055;
           into.r.fill({x, q.y, 1, q.h}, 0, t.text.with(opacity));
        }
      }
      const double bottom = q.y + q.h;
      into.curve(samples(0.0, 1.0), c, 2.0, &bottom);
      // Show the meter even on a short envelope that never reaches the next bar.
      for (int i = 0; i < beats(); ++i) {
        const double x = std::round(q.x + q.w * i / beats());
        const bool downbeat = i % bar == 0;
        if (i > 0 && downbeat) into.r.fill({x, q.y, 1.5, q.h}, 0, t.text.with(0.30));
        into.label(x + 5, bottom - 5, format("%d/%d", i % bar + 1, bar), 8,
                   t.text.with(downbeat ? 0.78 : 0.55), false);
      }
    });

  // The segment the hovered point controls.
  const int h = hot();
  if (h >= 0 && e.points > 1) {
    const int seg = env_segment(e, h);
    const double g = glow(h);
    if (e.pts[seg + 1].x > e.pts[seg].x) {
      const std::vector<Point> pts = samples(e.pts[seg].x, e.pts[seg + 1].x);
      p.r.polyline(pts.data(), pts.size(), c.with(0.30 * g), 9);
      p.r.polyline(pts.data(), pts.size(), mix(c, t.text, 0.45).with(g), 2.6);
    }
  }

  const int k = env_slot_of(env_);
  char key[32];
  std::snprintf(key, sizeof key, "dot/env/%d", k);
  for (int i = 0; i < e.points; ++i) {
    const Point at_i = position(i);
    p.dot(key, at_i.x, at_i.y, kPointDotRadius, c, legacy() ? 0.0 : glow(i));
  }

  const LiveState* live = model_.live();
  if (e.enabled && live && (live->note_held.load(std::memory_order_relaxed) ||
                            live->macro_preview.load(std::memory_order_relaxed) == env_)) {
    // Playhead: where the envelope is in the held note, on the curve.
    const double pos = std::clamp<double>(live->env_pos[env_].load(std::memory_order_relaxed), 0.0, 1.0);
    const double val = std::clamp<double>(live->env_value[env_].load(std::memory_order_relaxed), 0.0, 1.0);
    const Point head = at(pos, val);
    p.r.fill({head.x - 0.5, q.y, 1, q.h}, 0, t.text.with(0.45));
    p.r.circle(head.x, head.y, 9, t.text.with(0.20));
    p.r.circle(head.x, head.y, 4.5, t.text);
  }
}

void EnvelopeEditor::hash(Hash& h) const {
  PointEditor::hash(h);
  h.add(env_);
}

void EnvelopeEditor::live_hash(Hash& h) const {
  const LiveState* live = model_.live();
  if (!live) return;
  const bool held = live->note_held.load(std::memory_order_relaxed) ||
                    live->macro_preview.load(std::memory_order_relaxed) == env_;
  h.add(held);
  if (held)
    h.add(live->env_pos[env_].load(std::memory_order_relaxed)).add(live->env_value[env_].load(std::memory_order_relaxed));
}

void EnvelopeEditor::live_rects(std::vector<Rect>& out) const {
  // The playhead is a dot of radius 9 on the curve.
  out.push_back(bounds_.grown(10));
}

// ---- Waveshaper ----

const ModuleData& ShaperEditor::module() const {
  static const ModuleData none = make_module(ModuleType::Shaper, 0);
  const ModuleData* m = find_module(model_.preset().rack, uid_);
  return m ? *m : none;
}

Point ShaperEditor::position(int i) const {
  const ShaperData& s = curve();
  return {bounds_.x + bounds_.w * std::clamp<double>(s.x[i], 0.0, 1.0),
          bounds_.y + bounds_.h * (1.0 - std::clamp<double>(s.y[i], 0.0, 1.0))};
}

void ShaperEditor::move_to(int i, double x, double y) {
  ShaperData s = curve();
  move_shaper_point(s, i, static_cast<float>((x - bounds_.x) / bounds_.w),
                    static_cast<float>(1.0 - (y - bounds_.y) / bounds_.h));
  put(s);
}

int ShaperEditor::add_at(double x, double y) {
  ShaperData s = curve();
  const int i = insert_shaper_point(s, static_cast<float>((x - bounds_.x) / bounds_.w),
                                    static_cast<float>(1.0 - (y - bounds_.y) / bounds_.h));
  if (i >= 0) put(s);
  return i;
}

void ShaperEditor::remove(int i) {
  ShaperData s = curve();
  if (remove_shaper_point(s, i)) put(s);
}

PointEditor::Readout ShaperEditor::describe(int i) const {
  const ShaperData& s = curve();
  Readout r;
  r.title = format("POINT %d", i + 1);
  r.detail = format("IN %.2f   OUT %.2f", s.x[i], s.y[i]);
  r.hint = removable(i) ? "double-click: delete" : "end point";
  return r;
}

void ShaperEditor::scene(StaticScene& s) const { s.wells.push_back({bounds_.x - 8, bounds_.y - 6, bounds_.w + 16, bounds_.h + 12}); }

void ShaperEditor::decorate(const Painter& p) const {
  const Rect& q = bounds_;
  for (int i = 0; i <= 4; ++i) {
    p.r.fill({q.x + q.w * i / 4 - 0.5, q.y, 1, q.h}, 0, p.t.grid);
    p.r.fill({q.x, q.y + q.h * i / 4 - 0.5, q.w, 1}, 0, p.t.grid);
  }
  const Point diagonal[2] = {{q.x, q.y + q.h}, {q.x + q.w, q.y}};
  p.r.polyline(diagonal, 2, p.t.text.with(0.28), 1);
}

void ShaperEditor::paint(const Painter& p) {
  const ShaperData& s = curve();
  const bool on = module().enabled;
  std::vector<Point> pts;
  Hash content;
  content.add(on).add(s.points);
  for (int i = 0; i < s.points; ++i) {
    pts.push_back(position(i));
    content.add(s.x[i]).add(s.y[i]);
  }
  const Color c = p.t.primary.with(on ? 1.0 : 0.42);
  p.layer(layer, bounds_.grown(8), content.value(), [&](Painter& into) {
    const double bottom = bounds_.y + bounds_.h;
    into.curve(pts, c, 2.0, &bottom);
  });
  for (int i = 0; i < s.points; ++i)
    p.dot("dot/shaper", pts[i].x, pts[i].y, kPointDotRadius + 1, c, glow(i));
}

void ShaperEditor::hash(Hash& h) const {
  PointEditor::hash(h);
  h.add(uid_);
}

}  // namespace zaagbaker::ui
