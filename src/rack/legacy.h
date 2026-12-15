// Factory presets and the saved states of earlier versions describe a fixed signal path
// (PresetData). This file reads those states and turns the data into a patch with a rack:
// the one place that knows how the fixed path maps onto modules.
//
//   "0GZ2"  a flat list of values
//   "0GZ3"  bands, envelopes, shaper and three controls
//   "0GZ4"  the same, then the modulation routes
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <type_traits>
#include <vector>

#include "factory.h"
#include "rack/patch.h"

namespace zaagbaker::legacy {

// ---- The fixed path's EQ groups ----

enum class Bank : uint8_t { Pre, Eq, Post, Side, PostSide };
inline constexpr int kBankCount = 5;
inline constexpr int bank_size(Bank b) { return b == Bank::Eq ? 16 : 8; }
inline BandData* bank_bands(PresetData& p, Bank b) {
  switch (b) {
    case Bank::Pre: return p.pre;
    case Bank::Eq: return p.eq;
    case Bank::Post: return p.post;
    case Bank::Side: return p.side;
    default: return p.post_side;
  }
}
inline bool& bank_on(PresetData& p, Bank b) {
  switch (b) {
    case Bank::Pre: return p.pre_on;
    case Bank::Eq: return p.eq_on;
    case Bank::Post: return p.post_on;
    case Bank::Side: return p.side_on;
    default: return p.post_side_on;
  }
}

inline constexpr int kModTargetCount = 388;  // the size of the saved modulation table

// ---- State formats ----

inline constexpr int kStateVersion = 6;

// Calls f on every saved field (bool&, int& or float&), in file order.
template <typename F>
void visit_state(PresetData& p, F&& f, int version = kStateVersion) {
  for (int b = 0; b < kBankCount; ++b) {
    const Bank bank = static_cast<Bank>(b);
    for (int i = 0; i < bank_size(bank); ++i) {
      BandData& d = bank_bands(p, bank)[i];
      f(d.enabled);
      f(d.type);
      f(d.freq);
      f(d.gain_db);
      f(d.q);
      f(d.slope);
      f(d.spread);
      f(d.comb_fb);
      f(d.comb_mix);
      if (version >= 6) {
        f(d.peaks);
        f(d.spread_mode);
        f(d.spread_dir);
        d.extra_peaks = 0.0f;  // the old switch is gone in this format
      } else if (version >= 5) {
        // The old five-peak switch: on means five, off the original three.
        float extra = d.peaks == 5 ? 1.0f : 0.0f;
        f(extra);
        d.peaks = extra > 0.5f ? 5 : 3;
      }
    }
    f(bank_on(p, bank));
  }
  auto points = [&](ShapePt* pts, int n) {
    for (int i = 0; i < n; ++i) {
      f(pts[i].x);
      f(pts[i].y);
      f(pts[i].curve);
      f(pts[i].type);
    }
  };
  for (auto& e : p.env) {
    f(e.enabled);
    f(e.loop);
    f(e.beats);
    f(e.points);
    points(e.pts, 16);
  }
  for (auto& o : p.osc) {
    f(o.env_enabled);
    f(o.points);
    points(o.pts, 12);
  }
  f(p.shaper.enabled);
  f(p.shaper.mix);
  f(p.shaper.points);
  for (float& v : p.shaper.x) f(v);
  for (float& v : p.shaper.y) f(v);
  f(p.space.amount);
  f(p.space.side_low_cut);
  f(p.colour.character);
  if (version < 4) return;
  f(p.route_count);
  for (auto& r : p.routes) {
    f(r.source);
    f(r.target);
    f(r.amount);
    f(r.centered);
  }
}

inline std::vector<uint8_t> write_state(const PresetData& preset, int version = kStateVersion) {
  PresetData copy = preset;
  std::vector<uint8_t> out;
  visit_state(copy, [&](auto& v) {
    if constexpr (std::is_same_v<std::remove_reference_t<decltype(v)>, bool>) {
      out.push_back(v ? 1 : 0);
    } else {
      static_assert(sizeof v == 4);
      uint8_t bytes[4];
      std::memcpy(bytes, &v, 4);
      out.insert(out.end(), bytes, bytes + 4);
    }
  }, version);
  return out;
}

// Brings routes from a saved state into range, dropping impossible ones. Targets are 1-based
// entries of the saved modulation table; 0 is none.
inline void sanitize_routes(PresetData& p) {
  int n = 0;
  for (int r = 0; r < std::clamp(p.route_count, 0, ui::kPresetRoutes); ++r) {
    RouteData route = p.routes[r];
    if (route.source < 0 || route.source >= ui::kPresetEnvs || route.target < 0 || route.target > kModTargetCount ||
        !std::isfinite(route.amount))
      continue;
    route.amount = std::clamp(route.amount, -16.0f, 16.0f);
    route.centered = route.centered != 0;
    p.routes[n++] = route;
  }
  p.route_count = n;
  std::fill(p.routes + n, p.routes + ui::kPresetRoutes, RouteData{0, 0, 0.0f});
}

// Brings values loaded over `factory` into range, so that a damaged file cannot upset the
// engine.
inline void sanitize(PresetData& p, const PresetData& factory) {
  using ui::finite_or;
  for (int b = 0; b < kBankCount; ++b)
    for (int i = 0; i < bank_size(static_cast<Bank>(b)); ++i) ui::sanitize_band(bank_bands(p, static_cast<Bank>(b))[i]);
  for (int id = 0; id < ui::kPresetEnvs; ++id) {
    ui::EnvShape e = ui::read_env(p, id);
    ui::sanitize_env(e, ui::kMaxEnvPoints);
    ui::write_env(p, id, e);
  }
  for (OscData& o : p.osc) {
    ui::EnvShape e;
    e.points = std::clamp(o.points, 0, 12);
    std::copy(o.pts, o.pts + e.points, e.pts);
    ui::sanitize_env(e, 12);
    std::copy(e.pts, e.pts + e.points, o.pts);
    // The unused tail repeats the end, as the preset exporter writes it.
    for (int i = e.points; i < 12; ++i) o.pts[i] = {1.0f, e.points ? e.pts[e.points - 1].y : 0.5f, 0.0f};
    o.points = e.points;
  }
  for (auto& e : p.env) e.beats = finite_or(e.beats, 1.0f);
  ui::sanitize_shaper(p.shaper);
  p.space.amount = finite_or(p.space.amount, factory.space.amount);
  p.space.side_low_cut = finite_or(p.space.side_low_cut, factory.space.side_low_cut);
  p.colour.character = finite_or(p.colour.character, factory.colour.character);
}

// Applies saved bytes to a factory preset. False (and no change) if the length is wrong.
// Values are brought into range.
inline bool read_state(PresetData& preset, const uint8_t* data, std::size_t size, int version = kStateVersion) {
  // States saved before the MULTI PEAK fields (version 5) carry only the old five-peak switch;
  // they are read with that layout.
  if (version == kStateVersion && size != write_state(preset, version).size() &&
      size == write_state(preset, kStateVersion - 1).size())
    version = kStateVersion - 1;
  if (size != write_state(preset, version).size()) return false;
  PresetData next = preset;
  std::size_t at = 0;
  visit_state(next, [&](auto& v) {
    if constexpr (std::is_same_v<std::remove_reference_t<decltype(v)>, bool>) {
      v = data[at++] != 0;
    } else {
      std::memcpy(&v, data + at, 4);
      at += 4;
    }
  }, version);
  if (version >= 4) sanitize_routes(next);
  sanitize(next, preset);
  preset = next;
  return true;
}

// The fields of "0GZ2": the oldest list ends before the mid/side bands. The order is fixed.
template <typename F>
void visit_legacy_fields(PresetData& p, F&& f) {
  for (auto& b : p.eq) { f(b.freq); f(b.gain_db); }
  for (auto& b : p.post) { f(b.freq); f(b.gain_db); }
  f(p.space.amount);
  f(p.space.side_low_cut);
  f(p.shaper.mix);
  f(p.colour.character);
  for (auto& e : p.env)
    for (int i = 0; i < e.points; ++i) f(e.pts[i].y);
}
template <typename F>
void visit_fields(PresetData& p, F&& f) {
  visit_legacy_fields(p, f);
  for (auto& b : p.side) { f(b.freq); f(b.gain_db); }
  for (auto& b : p.post_side) { f(b.freq); f(b.gain_db); }
}
inline std::vector<float> snapshot_fields(const PresetData& p) {
  PresetData copy = p;
  std::vector<float> out;
  visit_fields(copy, [&](float& v) { out.push_back(v); });
  return out;
}
// Writes a flat list back into a preset. Accepts the full list or the legacy list; any other
// length is ignored.
inline void apply_fields(PresetData& p, const std::vector<float>& values) {
  std::size_t n_all = 0, n_legacy = 0;
  visit_fields(p, [&](float&) { ++n_all; });
  visit_legacy_fields(p, [&](float&) { ++n_legacy; });
  if (values.size() != n_all && values.size() != n_legacy) return;
  std::size_t i = 0;
  visit_fields(p, [&](float& v) {
    if (i < values.size()) v = values[i];
    ++i;
  });
}

// ---- The fixed path as a rack ----

// The uids the factory path's modules get, in every converted preset.
enum FactoryUid : int {
  kUidMainEq = 1, kUidGate, kUidShaper, kUidFlanger, kUidSpace, kUidSideEq, kUidPreEq, kUidDistortion, kUidPostEq,
  kUidPostSideEq, kUidTube, kUidClipper
};

// Which exclusive distortion stage the fixed path runs; a mode picks one, all driven by dist.clip.
inline ui::ModuleType distortion_of(const ColourData& c) {
  if (c.phaser_on) return ui::ModuleType::Phaser;
  if (c.dist_mode > 0.5f) return ui::ModuleType::Delay;
  if (c.character < 0.5f) return ui::ModuleType::Saturator;
  // Mode 3 is not modelled: the saturator runs.
  return std::clamp(static_cast<int>(c.character) + 1, 2, 3) == 2 ? ui::ModuleType::HardClip : ui::ModuleType::Saturator;
}

// The module parameter an entry (0-based) of the saved modulation table moves, or 0.
inline int convert_target(const ui::Patch& patch, int index) {
  const ui::Rack& rack = patch.rack;
  struct Range { int first, uid, band, bands; };
  static constexpr Range kRanges[] = {{0, kUidMainEq, 0, 7},      {21, kUidPostEq, 0, 4},    {101, kUidSideEq, 0, 7},
                                      {124, kUidPostEq, 4, 1},    {127, kUidPostSideEq, 0, 5}, {223, kUidPreEq, 0, 7}};
  int target = 0;
  for (const Range& r : kRanges)
    if (index >= r.first && index < r.first + 3 * r.bands) target = ui::target_key(r.uid, 3 * r.band + index - r.first);
  const ui::ModuleData* dist = ui::find_module(rack, kUidDistortion);
  if (index == 122) target = ui::target_key(kUidDistortion, 0);
  if (index == 123) target = ui::target_key(kUidTube, 0);
  if (index >= 146 && index <= 148) target = ui::target_key(kUidFlanger, index - 146);
  if ((index == 165 || index == 166) && dist && dist->type == ui::ModuleType::Delay)
    target = ui::target_key(kUidDistortion, index - 164);
  return ui::valid_target(patch, target) ? target : 0;
}

// The signal path of this plugin, filled with a preset's settings:
//   main EQ, [gate], waveshaper, flanger, space, side EQ, pre-clip EQ, distortion, post EQ,
//   post side EQ, tube saturator, clipper, [gate]
// The gate sits after the main EQ or after the clipper, as the preset says.
inline ui::Patch from_preset(const PresetData& d) {
  using ui::ModuleData;
  using ui::ModuleType;
  ui::Patch p;
  p.name = d.name;
  p.ideal_note = d.ideal_note;
  p.pitch = d.pitch;
  if (!zaagbaker::kEffectsBuild) {
    static constexpr ui::OscKind kKinds[ui::kPresetOscs] = {ui::OscKind::Sub, ui::OscKind::Blend,
                                                            ui::OscKind::Wavetable};
    for (int o = 0; o < ui::kPresetOscs; ++o) {
      static_cast<OscData&>(p.osc[o]) = d.osc[o];
      p.osc[o].kind = kKinds[o];
      p.osc[o].pitch_env = d.pitch.targets == 0 || ((d.pitch.targets >> o) & 1) != 0;
      p.osc_order[o] = o;
    }
    p.osc_count = ui::kPresetOscs;
  }
  p.output_db = d.output_db;
  p.phase_sync = d.phase_sync;
  p.retrigger_mode = d.retrigger_mode;
  for (auto& osc : p.osc) { osc.phase_sync = d.phase_sync; osc.retrigger_mode = d.retrigger_mode; }
  // The oscillators' level envelopes come first, each looping and linked to its oscillator's
  // level; the preset's eight envelopes follow. An oscillator with ADSR settings keeps those.
  for (int o = 0; o < ui::kOscEnvs; ++o) {
    const OscData& osc = d.osc[o];
    ui::EnvShape e;
    e.enabled = osc.env_enabled && !osc.legacy_adsr;
    e.points = std::clamp(osc.points, 0, 12);
    std::copy(osc.pts, osc.pts + e.points, e.pts);
    ui::write_env(p, o, e);
    p.env[o].loop = true;
    p.env[o].beats = osc.beats;
    if (!osc.legacy_adsr) p.routes[p.route_count++] = ui::osc_level_route(o);
  }
  std::copy(std::begin(d.env), std::end(d.env), p.env + ui::kOscEnvs);

  auto add = [&](const ModuleData& m) { ui::insert_module(p.rack, m, p.rack.count); };
  auto module = [](ModuleType type, int uid, bool enabled, std::initializer_list<float> values) {
    ModuleData m = ui::make_module(type, uid);
    m.enabled = enabled;
    int i = 0;
    for (const float v : values) m.p[i++] = v;
    return m;
  };
  auto eq = [&](int uid, ui::EqRole role, const BandData* bands, int count, bool on, int mode, int mod_bands,
                float limit) {
    ModuleData m = ui::make_module(ModuleType::Eq, uid, mode);
    m.enabled = on;
    std::copy(bands, bands + count, m.eq.band);
    m.eq.mod_bands = mod_bands;
    m.eq.mod_gain_limit = limit;
    m.eq.role = static_cast<int>(role);
    m.eq.single_precision = role == ui::EqRole::Side;
    return m;
  };
  const ModuleData gate = module(ModuleType::Gate, kUidGate, d.gate.enabled,
                                 {d.gate.threshold_db, d.gate.attack_ms, d.gate.hold_ms, d.gate.release_ms});

  add(eq(kUidMainEq, ui::EqRole::Main, d.eq, 16, d.eq_on, ui::kEqStereo, 7, 96.0f));
  if (!d.gate.post) add(gate);
  ModuleData shaper = module(ModuleType::Shaper, kUidShaper, d.shaper.enabled, {d.shaper.mix});
  shaper.shaper = d.shaper;
  add(shaper);
  add(module(ModuleType::Flanger, kUidFlanger, true,
             {d.colour.fx2_flanger, d.colour.fx2_delay, d.colour.fx2_feedback}));
  add(module(ModuleType::Space, kUidSpace, !d.space.bypassed,
             {d.space.amount, d.space.size, d.space.decay, d.space.damping, d.space.pre_delay_ms,
              d.space.side_low_cut}));
  add(eq(kUidSideEq, ui::EqRole::Side, d.side, 8, d.side_on, ui::kEqSide, 7, 96.0f));
  add(eq(kUidPreEq, ui::EqRole::PreClip, d.pre, 8, d.pre_on, ui::kEqStereo, 7, 96.0f));
  switch (distortion_of(d.colour)) {
    case ModuleType::Phaser:
      add(module(ModuleType::Phaser, kUidDistortion, true,
                 {d.clip.dist_clip, d.colour.phaser_depth, d.colour.phaser_feedback}));
      break;
    case ModuleType::Delay:
      add(module(ModuleType::Delay, kUidDistortion, true, {d.clip.dist_clip, d.colour.delay_ms, d.colour.feedback}));
      break;
    default:
      add(module(distortion_of(d.colour), kUidDistortion, true, {d.clip.dist_clip}));
      break;
  }
  add(eq(kUidPostEq, ui::EqRole::Post, d.post, 8, d.post_on, ui::kEqStereo, 5, 30.0f));
  add(eq(kUidPostSideEq, ui::EqRole::PostSide, d.post_side, 8, d.post_side_on, ui::kEqSide, 5, 30.0f));
  add(module(ModuleType::TubeSat, kUidTube, true, {d.clip.dist_tube}));
  add(module(ModuleType::Clipper, kUidClipper, !d.clip.bypassed,
             {d.clip.drive_db, d.clip.ceiling_db, d.clip.knee_db}));
  if (d.gate.post) add(gate);

  for (int r = 0; r < std::min(d.route_count, ui::kPresetRoutes); ++r) {
    RouteData route = d.routes[r];
    if (route.target < 1) continue;
    route.target = convert_target(p, route.target - 1);
    if (!route.target || route.source < 0 || route.source >= ui::kPresetEnvs) continue;
    route.source += ui::kOscEnvs;
    p.routes[p.route_count++] = route;
  }
  return p;
}

// The effects build's only preset: no envelopes and no signal path, so the sound goes straight
// through. Every envelope is switched off and holds a plain line, ready to be edited.
inline ui::Patch effects_init_patch() {
  ui::Patch p;
  p.name = "Init";
  for (EnvData& e : p.env) {
    e.enabled = false;
    e.loop = false;
    e.beats = 1.0f;
    e.points = 2;
    e.pts[0] = {0.0f, 0.0f, 0.0f, dsp::kSegmentLinear};
    e.pts[1] = {1.0f, 1.0f, 0.0f, dsp::kSegmentLinear};
  }
  // Use the same canonical unused point values as the state reader.
  for (int id = 0; id < ui::kModSources; ++id) ui::write_env(p, id, ui::read_env(p, id));
  return p;
}

inline ui::Patch factory_patch(int preset) {
  (void)preset;
  return effects_init_patch();
}

}  // namespace zaagbaker::legacy

namespace zaagbaker::ui {

// The signal path with nothing in it that changes the sound: flat equalisers, a straight
// waveshaper and every effect at zero or off. What INIT PRESET loads.
inline Rack init_rack() {
#ifdef ZAAGBAKER_EFFECTS
  return Rack{};  // the effects build starts with no signal path at all
#endif
  PresetData d{};
  for (BandData* bank : {d.pre, d.post, d.side, d.post_side})
    for (int i = 0; i < 8; ++i) bank[i] = empty_band();
  for (BandData& b : d.eq) b = empty_band();
  d.pre_on = d.eq_on = d.post_on = d.side_on = d.post_side_on = true;
  d.shaper = {true, 1.0f, 2, {0.0f, 1.0f}, {0.0f, 1.0f}};
  d.colour = {0.0f, 0.0f, 4.0f, 0.55f, false, 50.0f, 50.0f, 0.0f, 4.0f, 0.55f};
  d.space = {0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 300.0f, false};
  d.clip = {0.0f, 0.0f, 0.0f, 0.0f, 0.0f, false};
  d.gate = {false, true, -48.0f, 1.0f, 40.0f, 80.0f};
  d.route_count = 0;
  return legacy::from_preset(d).rack;
}

// What the instrument plays when its default preset cannot be read: Init has no sound source,
// so this adds one oscillator that sounds for as long as a note is held, into a clean path.
inline Patch fallback_patch() {
  Patch p = legacy::effects_init_patch();
  p.rack = init_rack();
  EnvData& level = p.env[0];
  level.enabled = true;
  level.loop = true;
  level.pts[0].y = 1.0f;
  write_env(p, 0, read_env(p, 0));
  add_oscillator(p, 0, OscKind::Sub);
  p.routes[p.route_count++] = osc_level_route(0);
  return p;
}

}  // namespace zaagbaker::ui
