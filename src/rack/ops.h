// Operations on the pieces a preset is made of: EQ bands, envelopes and the waveshaper curve.
// Pure functions, shared by the editor, the synth and the tests.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

#include "dsp.h"
#include "preset_types.h"
#include "variant.h"

namespace zaagbaker::ui {

inline float finite_or(float v, float fallback) { return std::isfinite(v) ? v : fallback; }

// ---- EQ bands ----

// The band types the engine implements (dsp.h), in the order a menu lists them.
struct BandType {
  int id;
  const char* name;
};
inline constexpr BandType kBandTypes[] = {{2, "BELL"},       {6, "MULTI PEAK"}, {8, "SPREAD BELL"},
                                          {1, "LOW SHELF"},  {4, "HIGH SHELF"}, {0, "LOW CUT"},
                                          {5, "HIGH CUT"},   {3, "NOTCH"},     {7, "COMB"}};
inline const char* band_type_name(int id) {
  for (const BandType& t : kBandTypes)
    if (t.id == id) return t.name;
  return "?";
}
// Which settings a type uses.
inline bool band_has_gain(int type) { return type == 1 || type == 2 || type == 4 || type == 6 || type == 8; }
inline bool band_has_slope(int type) { return type == 0 || type == 2 || type == 5; }
inline bool band_has_spread(int type) { return type == 6 || type == 8; }

inline constexpr const char* kSpreadModeNames[dsp::kSpreadModeCount] = {"EXPONENTIAL", "LOGARITHMIC", "LINEAR"};
inline constexpr const char* kSpreadDirNames[dsp::kSpreadDirCount] = {"UP", "DOWN", "CENTERED"};

inline constexpr float kMinFreq = 20.0f, kMaxFreq = 20000.0f;
inline constexpr float kMinGain = -36.0f, kMaxGain = 48.0f;  // the range the editor shows
inline constexpr float kMinQ = 0.05f, kMaxQ = 64.0f;

// A band with the sums of the routes into its gain, frequency and Q applied:
//   gain      + mg * 24 dB, within the EQ's limit
//   frequency x 2^(5 mf), 20 Hz to 20 kHz
//   Q         x 2^(4 mq), 0.05 to 64
inline BandData modulated_band(const BandData& base, float mg, float mf, float mq, double limit) {
  BandData d = base;
  d.gain_db = static_cast<float>(std::clamp(base.gain_db + mg * 24.0, -limit, limit));
  d.freq = static_cast<float>(std::clamp(base.freq * std::exp2(std::clamp(mf * 5.0, -20.0, 20.0)), 20.0, 20000.0));
  d.q = static_cast<float>(std::clamp(base.q * std::exp2(std::clamp(mq * 4.0, -16.0, 16.0)), 0.05, 64.0));
  return d;
}

// A band that is switched off, as unused slots are.
inline BandData empty_band() { return {false, 2, 1000.0f, 0.0f, 1.0f, 1.0f, 0.35f, 0.6f, 0.5f}; }

inline BandData new_band(float freq, float gain_db) {
  return {true, 2, std::clamp(freq, kMinFreq, kMaxFreq), std::clamp(gain_db, kMinGain, kMaxGain),
          1.0f, 1.0f, 0.35f, 0.6f, 0.5f};
}

// A band's values are kept as they are when finite: the DSP clamps them where it uses them,
// and factory bands must survive unchanged.
inline void sanitize_band(BandData& b) {
  b.freq = std::clamp(finite_or(b.freq, 1000.0f), 1.0f, 96000.0f);
  b.gain_db = std::clamp(finite_or(b.gain_db, 0.0f), -120.0f, 120.0f);
  b.q = std::clamp(finite_or(b.q, 0.7071f), 0.0f, 1000.0f);
  b.slope = std::clamp(finite_or(b.slope, 1.0f), 0.0f, 4.0f);
  b.spread = std::clamp(finite_or(b.spread, 0.35f), -16.0f, 16.0f);
  b.comb_fb = std::clamp(finite_or(b.comb_fb, 0.6f), 0.0f, 1.0f);
  b.comb_mix = std::clamp(finite_or(b.comb_mix, 0.5f), 0.0f, 1.0f);
  // Older files carried only the five-peak switch; it can only mean five when no count is set.
  if (finite_or(b.extra_peaks, 0.0f) > 0.5f && b.peaks == 3) b.peaks = 5;
  b.extra_peaks = 0.0f;
  b.peaks = std::clamp(b.peaks, dsp::kMultiPeakMin, dsp::kMultiPeakMax);
  b.spread_mode = std::clamp(b.spread_mode, 0, dsp::kSpreadModeCount - 1);
  b.spread_dir = std::clamp(b.spread_dir, 0, dsp::kSpreadDirCount - 1);
}

// ---- Envelopes ----

// The instrument's first three envelopes start out as the level envelopes of its oscillators
// (each is linked to one oscillator's level), followed by a preset's eight. The effects build has
// no oscillators, so only the eight.
inline constexpr int kPresetOscs = 3;  // the oscillators of the preset data
inline constexpr int kMaxOscs = 8;     // how many a patch can hold
inline constexpr int kOscEnvs = zaagbaker::kEffectsBuild ? 0 : kPresetOscs;
inline constexpr int kPresetEnvs = 8;  // the envelopes of the preset data
inline constexpr int kLegacyModSources = kOscEnvs + kPresetEnvs;
inline constexpr int kModSources = kLegacyModSources + 8;
inline constexpr int kMaxEnvPoints = 16;

struct EnvShape {
  bool enabled = false;
  int points = 0;
  ShapePt pts[kMaxEnvPoints] = {};
};

// P is anything with an `env` array: a patch or the preset data.
template <typename P>
EnvShape read_env(const P& p, int id) {
  EnvShape e;
  e.enabled = p.env[id].enabled;
  e.points = std::clamp(p.env[id].points, 0, kMaxEnvPoints);
  std::copy(p.env[id].pts, p.env[id].pts + e.points, e.pts);
  return e;
}

template <typename P>
void write_env(P& p, int id, const EnvShape& e) {
  const int n = std::clamp(e.points, 0, kMaxEnvPoints);
  ShapePt* to = p.env[id].pts;
  std::copy(e.pts, e.pts + n, to);
  // The unused tail repeats the end, as the preset exporter writes it.
  for (int i = n; i < kMaxEnvPoints; ++i) to[i] = {1.0f, n ? e.pts[n - 1].y : 0.5f, 0.0f};
  p.env[id].enabled = e.enabled;
  p.env[id].points = n;
}

// Splits the segment under x. The new point takes over that segment's type and curve.
// Returns its index, or -1 when the envelope is full.
inline int insert_env_point(EnvShape& e, int capacity, float x, float y) {
  if (e.points >= capacity || e.points < 2) return -1;
  x = std::clamp(x, 0.0f, 1.0f);
  int at = 1;
  while (at < e.points - 1 && e.pts[at].x <= x) ++at;
  x = std::clamp(x, e.pts[at - 1].x, e.pts[at].x);
  for (int i = e.points; i > at; --i) e.pts[i] = e.pts[i - 1];
  e.pts[at] = {x, std::clamp(y, 0.0f, 1.0f), e.pts[at - 1].curve, e.pts[at - 1].type};
  ++e.points;
  return at;
}

// The first and last point stay: an envelope runs from x = 0 to 1.
inline bool env_point_removable(const EnvShape& e, int i) { return i > 0 && i < e.points - 1; }
inline bool remove_env_point(EnvShape& e, int i) {
  if (!env_point_removable(e, i)) return false;
  for (int k = i; k + 1 < e.points; ++k) e.pts[k] = e.pts[k + 1];
  --e.points;
  return true;
}

// A point cannot pass its neighbours; the end points only move up and down.
inline void move_env_point(EnvShape& e, int i, float x, float y) {
  if (i < 0 || i >= e.points) return;
  if (i > 0 && i < e.points - 1) e.pts[i].x = std::clamp(x, e.pts[i - 1].x, e.pts[i + 1].x);
  e.pts[i].y = std::clamp(y, 0.0f, 1.0f);
}

// The segment a point's type and curve belong to: the one after it; for the last point, the
// one before it.
inline int env_segment(const EnvShape& e, int i) { return i >= e.points - 1 ? std::max(0, e.points - 2) : i; }

inline bool segment_has_curve(int type) {
  return type == dsp::kSegmentCurve || type == dsp::kSegmentSCurve || type == dsp::kSegmentStairs;
}

inline void sanitize_env(EnvShape& e, int capacity) {
  e.points = std::clamp(e.points, 0, capacity);
  float last = 0.0f;
  for (int i = 0; i < e.points; ++i) {
    ShapePt& p = e.pts[i];
    p.x = std::clamp(finite_or(p.x, last), last, 1.0f);  // never going backwards
    p.y = std::clamp(finite_or(p.y, 0.5f), 0.0f, 1.0f);
    p.curve = std::clamp(finite_or(p.curve, 0.0f), -1.0f, 1.0f);
    if (p.type < 0 || p.type >= dsp::kSegmentTypes) p.type = dsp::kSegmentCurve;
    last = p.x;
  }
}

// ---- Waveshaper curve: straight lines between up to 8 points, x from 0 to 1 ----

inline constexpr int kMaxShaperPoints = 8;

inline int insert_shaper_point(ShaperData& s, float x, float y) {
  if (s.points >= kMaxShaperPoints || s.points < 2) return -1;
  x = std::clamp(x, 0.0f, 1.0f);
  int at = 1;
  while (at < s.points - 1 && s.x[at] <= x) ++at;
  x = std::clamp(x, s.x[at - 1], s.x[at]);
  for (int i = s.points; i > at; --i) {
    s.x[i] = s.x[i - 1];
    s.y[i] = s.y[i - 1];
  }
  s.x[at] = x;
  s.y[at] = std::clamp(y, 0.0f, 1.0f);
  ++s.points;
  return at;
}

inline bool shaper_point_removable(const ShaperData& s, int i) { return i > 0 && i < s.points - 1; }
inline bool remove_shaper_point(ShaperData& s, int i) {
  if (!shaper_point_removable(s, i)) return false;
  for (int k = i; k + 1 < s.points; ++k) {
    s.x[k] = s.x[k + 1];
    s.y[k] = s.y[k + 1];
  }
  --s.points;
  return true;
}

inline void move_shaper_point(ShaperData& s, int i, float x, float y) {
  if (i < 0 || i >= s.points) return;
  if (i > 0 && i < s.points - 1) s.x[i] = std::clamp(x, s.x[i - 1], s.x[i + 1]);
  s.y[i] = std::clamp(y, 0.0f, 1.0f);
}

inline void sanitize_shaper(ShaperData& s) {
  s.points = std::clamp(s.points, 0, kMaxShaperPoints);
  s.mix = std::clamp(finite_or(s.mix, 1.0f), 0.0f, 1.0f);
  float last = 0.0f;
  for (int i = 0; i < s.points; ++i) {
    s.x[i] = std::clamp(finite_or(s.x[i], last), last, 1.0f);
    s.y[i] = std::clamp(finite_or(s.y[i], 0.0f), 0.0f, 1.0f);
    last = s.x[i];
  }
}

// ---- Modulation routes: each envelope has up to four ----

inline constexpr int kLinksPerEnvelope = 4;
inline constexpr int kPresetRoutes = 32;  // the routes of the preset data
inline constexpr int kLegacyRoutes = kPresetRoutes + kOscEnvs;
inline constexpr int kMacroTargets = 64;
inline constexpr int kMaxRoutes = kLegacyRoutes + 8 * kMacroTargets;

}  // namespace zaagbaker::ui
