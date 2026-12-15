// The saved part of a patch as bytes (version 9):
//   the envelopes, the routes (an oscillator's level links among them),
//   the oscillators: a count, and per oscillator in the order shown its slot, kind, byte length
//   and settings, then the settings they share,
//   then the rack: a count, and per module its type, uid, byte length and settings.
// Version 7 held the settings of exactly three oscillators. Version 6 held none (they come from
// the factory preset). Version 5 held eight modulation envelopes, then the three oscillator
// level envelopes apart. All are still read.
//
// Each module and oscillator carries its length, so a later version can add settings at the end of one: an
// older reader skips them, and a newer reader keeps the defaults for what an older file lacks.
#pragma once

#include <cstdint>
#include <cstring>
#include <memory>
#include <type_traits>
#include <vector>

#include "rack/patch.h"
#include "rack/pitch_bake.h"

namespace zaagbaker::ui {

namespace io {

inline void put(std::vector<uint8_t>& out, bool v) { out.push_back(v ? 1 : 0); }
template <typename T>
void put(std::vector<uint8_t>& out, const T& v) {
  static_assert(sizeof v == 4 && std::is_arithmetic_v<T>);
  uint8_t bytes[4];
  std::memcpy(bytes, &v, 4);
  out.insert(out.end(), bytes, bytes + 4);
}

struct Reader {
  const uint8_t* data;
  std::size_t size, at = 0;
  bool short_read = false;
  void get(bool& v) {
    if (at + 1 > size) { short_read = true; return; }
    v = data[at++] != 0;
  }
  template <typename T>
  void get(T& v) {
    static_assert(sizeof v == 4 && std::is_arithmetic_v<T>);
    if (at + 4 > size) { short_read = true; return; }
    std::memcpy(&v, data + at, 4);
    at += 4;
  }
};

template <typename E, typename F>
void visit_env(E& e, F&& f) {
  f(e.enabled);
  f(e.loop);
  f(e.beats);
  f(e.points);
  for (auto& pt : e.pts) {
    f(pt.x);
    f(pt.y);
    f(pt.curve);
    f(pt.type);
  }
}

// The saved settings of one oscillator, in file order. The sample path follows them in a
// sampler's record.
template <typename O, typename F>
void visit_osc(O& o, F&& f) {
  f(o.enabled);
  f(o.wave);
  f(o.lowpass_hz);
  f(o.blend);
  f(o.position);
  f(o.octave);
  f(o.semi);
  f(o.fine);
  f(o.phase_deg);
  f(o.level);
  f(o.env_enabled);
  f(o.legacy_adsr);
  f(o.attack_ms);
  f(o.hold_ms);
  f(o.decay_ms);
  f(o.sustain);
  f(o.release_ms);
  f(o.pitch_env);
  if (o.kind == OscKind::Sampler) {
    f(o.sampler.route);
    f(o.sampler.pitch);
    f(o.sampler.root);
    f(o.sampler.trigger);
  }
}

inline void write_oscillators(const Patch& p, std::vector<uint8_t>& out) {
  const int count = std::clamp(p.osc_count, 0, kMaxOscs);
  put(out, count);
  for (int i = 0; i < count; ++i) {
    const int slot = p.osc_order[i];
    const Oscillator& o = p.osc[slot];
    std::vector<uint8_t> body;
    visit_osc(o, [&](const auto& v) { put(body, v); });
    if (o.kind == OscKind::Sampler) {
      const int n = static_cast<int>(strnlen(o.sampler.path, kSamplePathBytes - 1));
      put(body, n);
      body.insert(body.end(), o.sampler.path, o.sampler.path + n);
      put(body, o.sampler.end);
    }
    put(out, slot);
    put(out, static_cast<int>(o.kind));
    put(out, static_cast<int>(body.size()));
    out.insert(out.end(), body.begin(), body.end());
  }
}

// Replaces the patch's oscillators. Records of an unknown kind or an unusable slot are left out.
// False if the bytes are cut off.
inline bool read_oscillators(Patch& p, Reader& in) {
  for (Oscillator& o : p.osc) o = Oscillator{};
  p.osc_count = 0;
  std::fill(p.osc_order, p.osc_order + kMaxOscs, 0);
  int count = 0;
  in.get(count);
  if (in.short_read || count < 0 || count > 1024) return false;
  for (int i = 0; i < count; ++i) {
    int slot = 0, kind = 0, length = 0;
    in.get(slot);
    in.get(kind);
    in.get(length);
    if (in.short_read || length < 0 || static_cast<std::size_t>(length) > in.size - in.at) return false;
    Reader body{in.data + in.at, static_cast<std::size_t>(length)};
    in.at += static_cast<std::size_t>(length);
    if (kind <= 0 || kind >= kOscKinds) continue;
    Oscillator o = default_oscillator(static_cast<OscKind>(kind));
    visit_osc(o, [&](auto& v) { body.get(v); });
    if (o.kind == OscKind::Sampler) {
      int n = 0;
      body.get(n);
      if (n >= 0 && n < kSamplePathBytes && static_cast<std::size_t>(n) <= body.size - body.at) {
        std::memcpy(o.sampler.path, body.data + body.at, static_cast<std::size_t>(n));
        body.at += static_cast<std::size_t>(n);
        if (body.size - body.at >= sizeof(float)) body.get(o.sampler.end);
      }
    }
    put_oscillator(p, slot, o);
  }
  return true;
}

// The three oscillators of version 7: each takes over the factory settings of its slot, or the
// defaults where the patch no longer has that oscillator.
inline void read_oscillators_v7(Patch& p, Reader& in) {
  static constexpr OscKind kKinds[kPresetOscs] = {OscKind::Sub, OscKind::Blend, OscKind::Wavetable};
  Oscillator three[kPresetOscs];
  for (int i = 0; i < kPresetOscs; ++i) {
    Oscillator& o = three[i];
    o = p.osc[i].kind == kKinds[i] ? p.osc[i] : default_oscillator(kKinds[i]);
    in.get(o.enabled);
    in.get(o.wave);
    in.get(o.lowpass_hz);
    in.get(o.blend);
    in.get(o.position);
    in.get(o.octave);
    in.get(o.semi);
    in.get(o.fine);
    in.get(o.phase_deg);
    in.get(o.level);
  }
  if (zaagbaker::kEffectsBuild) return;  // it has no oscillators
  for (Oscillator& o : p.osc) o = Oscillator{};
  p.osc_count = 0;
  std::fill(p.osc_order, p.osc_order + kMaxOscs, 0);
  for (int i = 0; i < kPresetOscs; ++i) put_oscillator(p, i, three[i]);
}

template <typename R, typename F>
void visit_route(R& r, F&& f) {
  f(r.source);
  f(r.target);
  f(r.amount);
  f(r.centered);
}

// The fields outside the rack, in file order.
template <typename P, typename F>
void visit_body(P& p, F&& f) {
  for (int i = 0; i < kLegacyModSources; ++i) visit_env(p.env[i], f);
  f(p.route_count);
  for (int i = 0; i < kLegacyRoutes; ++i) visit_route(p.routes[i], f);
}

template <typename P, typename F>
void visit_modulators(P& p, F&& f) {
  f(p.mod_count);
  for (int i = 0; i < p.mod_count; ++i) f(p.mod_order[i]);
  for (int i = 0; i < kModSources; ++i) { f(p.macro[i]); f(p.macro_mode[i]); }
  for (int i = kLegacyModSources; i < kModSources; ++i) visit_env(p.env[i], f);
  for (int i = kLegacyRoutes; i < p.route_count; ++i) visit_route(p.routes[i], f);
}

// The fields of version 5, converted: the oscillators' envelopes go in front of the other eight,
// each linked to its oscillator's level.
inline void read_body_v5(Patch& p, Reader& in) {
  auto get = [&](auto& v) { in.get(v); };
  for (int i = 0; i < kPresetEnvs; ++i) visit_env(p.env[kOscEnvs + i], get);
  for (int o = 0; o < kPresetOscs; ++o) {
    bool on = false;
    int points = 0;
    ShapePt pts[12] = {};
    get(on);
    get(points);
    for (ShapePt& pt : pts) {
      get(pt.x);
      get(pt.y);
      get(pt.curve);
      get(pt.type);
    }
    if (o >= kOscEnvs) continue;
    p.osc[o].env_enabled = on;
    EnvShape e;
    e.enabled = on && !p.osc[o].legacy_adsr;
    e.points = std::clamp(points, 0, 12);
    std::copy(pts, pts + e.points, e.pts);
    write_env(p, o, e);
  }
  int count = 0;
  get(count);
  int n = 0;
  for (int o = 0; o < kOscEnvs; ++o)
    if (!p.osc[o].legacy_adsr) p.routes[n++] = osc_level_route(o);
  for (int i = 0; i < kPresetRoutes; ++i) {
    RouteData r{};
    visit_route(r, get);
    if (i >= count || r.source < 0 || r.source >= kPresetEnvs) continue;
    r.source += kOscEnvs;
    p.routes[n++] = r;
  }
  p.route_count = n;
  std::fill(p.routes + n, p.routes + kMaxRoutes, RouteData{0, 0, 0.0f});
}

}  // namespace io

// Calls f on every value of the patch that can change: for change detection.
template <typename P, typename F>
void visit_patch(P& p, F&& f) {
  io::visit_body(p, f);
  f(p.ideal_note);
  for (auto& k : p.freezes) { f(k.note); f(k.beat); }
  f(p.bake_note); f(p.bake_below); f(p.bake_above);
  if (p.mod_count >= 0) io::visit_modulators(p, f);
  for (int i = 0; i < std::clamp(p.route_count, 0, kMaxRoutes); ++i) {
    f(p.routes[i].lo); f(p.routes[i].curve); f(p.routes[i].level_range);
  }
  for (auto& t : p.macro_tune) { f(t.depth); f(t.position); f(t.manual); }
  f(p.osc_count);
  for (int i = 0; i < std::clamp(p.osc_count, 0, kMaxOscs); ++i) {
    const int slot = p.osc_order[i];
    auto& o = p.osc[slot];
    const int kind = static_cast<int>(o.kind);
    f(slot);
    f(kind);
    io::visit_osc(o, f);
    f(o.phase_sync); f(o.retrigger_mode);
    if (o.kind == OscKind::Sampler) {
      for (int c = 0; c < kSamplePathBytes && o.sampler.path[c]; ++c) f(o.sampler.path[c]);
      f(o.sampler.end);
    }
  }
  f(p.phase_sync); f(p.retrigger_mode);
  f(p.rack.count);
  for (int i = 0; i < std::min(p.rack.count, kMaxModules); ++i) {
    auto& m = p.rack.modules[i];
    const int type = static_cast<int>(m.type);
    f(type);
    f(m.uid);
    visit_module(m, f);
  }
}

inline std::vector<uint8_t> write_patch(const Patch& p) {
  std::vector<uint8_t> out;
  auto put = [&](const auto& v) { io::put(out, v); };
  io::visit_body(p, put);
  io::write_oscillators(p, out);
  put(p.phase_sync); put(p.retrigger_mode);
  put(p.rack.count);
  for (int i = 0; i < p.rack.count; ++i) {
    const ModuleData& m = p.rack.modules[i];
    put(static_cast<int>(m.type));
    put(m.uid);
    std::vector<uint8_t> body;
    visit_module(m, [&](const auto& v) { io::put(body, v); });
    put(static_cast<int>(body.size()));
    out.insert(out.end(), body.begin(), body.end());
  }
  put(std::clamp(p.ideal_note, -1, 127));
  if (p.mod_count >= 0) {
    put(0x4d4f4431);
    io::visit_modulators(p, put);
  }
  // Only a preset that has one carries a tempo: the others are the same bytes as before.
  if (p.recommended_bpm > 0) {
    put(0x42504d31);  // "BPM1"
    put(std::clamp(p.recommended_bpm, kMinRecommendedBpm, kMaxRecommendedBpm));
  }
  put(0x50544331);  // pitch and output, independent of any preset bank
  put(p.output_db);
  put(p.pitch.enabled); put(p.pitch.adsr); put(p.pitch.loop);
  put(p.pitch.depth); put(p.pitch.attack_ms); put(p.pitch.decay_ms); put(p.pitch.sustain);
  put(p.pitch.release_ms); put(p.pitch.beats); put(p.pitch.targets); put(p.pitch.points);
  for (const auto& pt : p.pitch.pts) { put(pt.x); put(pt.y); put(pt.curve); put(pt.type); }
  put(0x4f534331);  // per-oscillator phase and retrigger settings
  for (const auto& osc : p.osc) { put(osc.phase_sync); put(osc.retrigger_mode); }
  for (const FreezeKey& k : p.freezes) {  // one entry per freezer
    if (k.note < 0 || k.note > 127 || !std::isfinite(k.beat) || k.beat < 0) continue;
    put(0x46525a31);  // envelope freezer
    put(k.note);
    put(k.beat);
  }
  if (p.bake_note >= 0 && p.bake_note <= 127) {
    put(0x424b4532);  // "BKE2": pitch baker keys
    put(p.bake_note);
    put(p.bake_below);
    put(p.bake_above);
  }
  for (int i = 0; i < kModSources; ++i) {  // a macro's depth and manual position, where they are not the default
    const MacroTune& t = p.macro_tune[i];
    if (!p.macro[i] || (t.depth == 1.0f && !t.manual && t.position == 0.0f)) continue;
    put(0x4d544e31);  // "MTN1"
    put(i);
    put(t.depth);
    put(t.position);
    put(t.manual);
  }
  // A route's floor and curve, for the routes that have one: the others are the same bytes as before.
  for (int i = 0; i < std::clamp(p.route_count, 0, kMaxRoutes); ++i) {
    const RouteData& r = p.routes[i];
    if (r.lo == 0.0f && r.curve == 0.0f && !r.level_range) continue;
    put(r.level_range ? 0x52545832 : 0x52545831);  // RTX2: explicit oscillator level factors
    put(i);
    put(r.lo);
    put(r.curve);
  }
  return out;
}

inline constexpr int kPatchVersion = 12;

// Applies saved bytes to a factory patch. False (and no change) if they are cut off or do not
// make sense. Values are brought into range, so a damaged file cannot upset the engine.
// Modules of an unknown type, or more than the rack can hold, are left out.
inline bool read_patch(Patch& patch, const uint8_t* data, std::size_t size, int version = kPatchVersion) {
  auto next = std::make_unique<Patch>(patch);
  io::Reader in{data, size};
  if (version == 5) io::read_body_v5(*next, in);
  else io::visit_body(*next, [&](auto& v) { in.get(v); });
  if (version >= 7) {
    if (version == 7) io::read_oscillators_v7(*next, in);
    else if (!io::read_oscillators(*next, in)) return false;
    in.get(next->phase_sync);
    in.get(next->retrigger_mode);
    next->retrigger_mode = std::clamp(next->retrigger_mode, 0, 2);
  }
  int count = 0;
  in.get(count);
  if (in.short_read || count < 0 || count > 1024) return false;
  next->rack = Rack{};
  for (int i = 0; i < count; ++i) {
    int type = 0, uid = 0, length = 0;
    in.get(type);
    in.get(uid);
    in.get(length);
    if (in.short_read || length < 0 || static_cast<std::size_t>(length) > size - in.at) return false;
    io::Reader body{data + in.at, static_cast<std::size_t>(length)};
    in.at += static_cast<std::size_t>(length);
    if (type < 0 || type >= kModuleTypes || uid <= 0 || uid > kMaxUid || module_index(next->rack, uid) >= 0) continue;
    ModuleData m = make_module(static_cast<ModuleType>(type), uid);
    visit_module(m, [&](auto& v) { body.get(v); });
    sanitize_module(m);
    insert_module(next->rack, m, next->rack.count);
  }
  next->ideal_note = -1;
  if (version >= 9) {
    in.get(next->ideal_note);
    if (in.short_read || next->ideal_note < -1 || next->ideal_note > 127) return false;
  }
  next->mod_count = -1;
  std::fill_n(next->macro, kModSources, false);
  std::fill_n(next->macro_mode, kModSources, 0);
  if (next->route_count < 0 || next->route_count > kMaxRoutes) return false;
  // What may follow, each led by its tag: the modulators, then the recommended tempo.
  int following = 0;
  {
    auto look = in;
    look.get(following);
    if (look.short_read) following = 0;
  }
  if (version >= 8 && in.at < size && following == 0x4d4f4431) {
    int tag = 0;
    in.get(tag);
    if (tag != 0x4d4f4431) return false;
    // Validate the variable-size prefix before visiting the extension.
    auto probe = in;
    int count = 0;
    probe.get(count);
    if (count < 0 || count > kModSources) return false;
    io::visit_modulators(*next, [&](auto& v) { in.get(v); });
    bool seen[kModSources] = {};
    for (int i = 0; i < count; ++i) {
      const int slot = next->mod_order[i];
      if (slot < 0 || slot >= kModSources || seen[slot]) return false;
      seen[slot] = true;
    }
    for (int i = 0; i < kModSources; ++i)
      next->macro_mode[i] = next->macro[i] ? std::clamp(next->macro_mode[i], 1, 3)
                                          : std::clamp(next->macro_mode[i], 0, 3);
  } else if (next->route_count > kLegacyRoutes) return false;
  next->recommended_bpm = 0;
  following = 0;
  { auto look = in; look.get(following); if (look.short_read) following = 0; }
  if (in.at < size && following == 0x42504d31) {
    int tag = 0, bpm = 0;
    in.get(tag);
    in.get(bpm);
    if (in.short_read || tag != 0x42504d31 || bpm < kMinRecommendedBpm || bpm > kMaxRecommendedBpm) return false;
    next->recommended_bpm = bpm;
  }
  if (version >= 10) {
    int tag = 0;
    in.get(tag);
    if (tag != 0x50544331) return false;
    in.get(next->output_db);
    in.get(next->pitch.enabled); in.get(next->pitch.adsr); in.get(next->pitch.loop);
    in.get(next->pitch.depth); in.get(next->pitch.attack_ms); in.get(next->pitch.decay_ms);
    in.get(next->pitch.sustain); in.get(next->pitch.release_ms); in.get(next->pitch.beats);
    in.get(next->pitch.targets); in.get(next->pitch.points);
    for (auto& pt : next->pitch.pts) { in.get(pt.x); in.get(pt.y); in.get(pt.curve); in.get(pt.type); }
    if (next->pitch.points < 0 || next->pitch.points > 12) return false;
    if (!std::isfinite(next->output_db) || !std::isfinite(next->pitch.depth) ||
        !std::isfinite(next->pitch.attack_ms) || !std::isfinite(next->pitch.decay_ms) ||
        !std::isfinite(next->pitch.sustain) || !std::isfinite(next->pitch.release_ms) ||
        !std::isfinite(next->pitch.beats)) return false;
    for (const auto& pt : next->pitch.pts)
      if (!std::isfinite(pt.x) || !std::isfinite(pt.y) || !std::isfinite(pt.curve)) return false;
  }
  if (version >= 11) {
    int tag = 0;
    in.get(tag);
    if (tag != 0x4f534331) return false;
    for (auto& osc : next->osc) {
      in.get(osc.phase_sync);
      in.get(osc.retrigger_mode);
      if (osc.retrigger_mode < 0 || osc.retrigger_mode > 2) return false;
    }
  } else {
    for (auto& osc : next->osc) {
      osc.phase_sync = next->phase_sync;
      osc.retrigger_mode = next->retrigger_mode;
    }
  }
  for (auto& r : next->routes) { r.lo = r.curve = 0.0f; r.level_range = false; }
  for (auto& t : next->macro_tune) t = MacroTune{};
  for (auto& k : next->freezes) k = FreezeKey{};
  next->bake_note = -1;
  next->bake_below = next->bake_above = kBakeDefaultReach;
  // The saved freezer record(s), each led by its tag.
  while (version >= 11 && in.at < size && !in.short_read) {
    int tag = 0;
    in.get(tag);
    if (tag == 0x46525a31) {
      FreezeKey k;
      in.get(k.note);
      in.get(k.beat);
      if (in.short_read || k.note < 0 || k.note > 127 || !std::isfinite(k.beat) || k.beat < 0.0f) return false;
      const int slot = freeze_free_index(*next);
      if (slot < 0 || freeze_index(*next, k.note) >= 0) return false;
      next->freezes[slot] = k;
    } else if ((tag == 0x424b4531 || tag == 0x424b4532) && next->bake_note < 0) {
      int note = -1, below = kBakeDefaultReach, above = kBakeDefaultReach;  // BKE1 had no reach
      in.get(note);
      if (tag == 0x424b4532) {
        in.get(below);
        in.get(above);
      }
      if (in.short_read || note < 0 || note > 127 || below < 0 || below > kBakeMaxReach || above < 0 ||
          above > kBakeMaxReach) return false;
      next->bake_note = note;
      next->bake_below = below;
      next->bake_above = above;
    } else if (tag == 0x4d544e31) {
      int slot = -1;
      MacroTune t;
      in.get(slot);
      in.get(t.depth);
      in.get(t.position);
      in.get(t.manual);
      if (in.short_read || slot < 0 || slot >= kModSources || !std::isfinite(t.depth) || !std::isfinite(t.position))
        return false;
      t.depth = std::clamp(t.depth, kMacroMinDepth, kMacroMaxDepth);
      t.position = std::clamp(t.position, 0.0f, 1.0f);
      next->macro_tune[slot] = t;
    } else if (tag == 0x52545831 || tag == 0x52545832) {
      int at = -1;
      float lo = 0.0f, curve = 0.0f;
      in.get(at);
      in.get(lo);
      in.get(curve);
      if (in.short_read || at < 0 || at >= next->route_count || !std::isfinite(lo) || !std::isfinite(curve)) return false;
      next->routes[at].lo = lo;
      next->routes[at].level_range = tag == 0x52545832;
      next->routes[at].curve = curve;
    } else {
      return false;
    }
  }
  // Keys the preset cannot bake from are dropped, not the preset.
  if (next->bake_note >= 0 && bake_block_problem(*next, block_of(*next))) {
    next->bake_note = -1;
    next->bake_below = next->bake_above = kBakeDefaultReach;
  }
  if (in.short_read || in.at != size) return false;
  for (int id = 0; id < kModSources; ++id) {
    EnvShape e = read_env(*next, id);
    sanitize_env(e, kMaxEnvPoints);
    write_env(*next, id, e);
  }
  for (auto& e : next->env) e.beats = finite_or(e.beats, 1.0f);
  sanitize_routes(*next);
  patch = *next;
  return true;
}

}  // namespace zaagbaker::ui
