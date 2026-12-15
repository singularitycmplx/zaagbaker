// A patch: the sound as it is played and saved. The oscillators and envelopes, the signal path
// (a rack of effect modules, run from first to last) and the modulation routes into it.
//
// Everything that differs between module types is described here, in kModules. The DSP of each
// type is in rack/chain.h.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <type_traits>

#include "preset_types.h"
#include "rack/ops.h"
#include "rack/oscillator.h"

namespace zaagbaker::ui {

// ---- Module types ----

// The values are saved: add new types at the end.
enum class ModuleType : uint8_t {
  Eq, Shaper, Flanger, Space, Saturator, HardClip, Phaser, Delay, TubeSat, Clipper, Gate, PitchShift,
  // One distortion with a mode: the saturator, the tube saturator or the hard clip. New modules use
  // it; the three above are the older separate modules, which saved presets still use.
  Distortion,
  // Narrow resonant peaks tuned to a chord, across the spectrum.
  ChordResonator
};
inline constexpr int kModuleTypes = 14;

// One setting of a module. mod_scale is how far a modulation amount of 1 moves it; 0 means it
// cannot be modulated.
struct ParamInfo {
  const char* name;
  const char* unit;
  float min, max, def;
  double mod_scale;
  int decimals;
};
inline constexpr int kMaxParams = 10;

struct ModuleInfo {
  const char* name;
  int cap;  // how many a rack can hold
  int params;
  ParamInfo param[kMaxParams];
};

// In the order of ModuleType. The defaults are what a newly added module starts with.
inline constexpr ModuleInfo kModules[kModuleTypes] = {
    {"EQ", 8, 0, {}},
    {"WAVESHAPER", 4, 1, {{"DRY / WET", "%", 0, 1, 1, 0, 1}}},
    {"FLANGER", 4, 3,
     {{"WET", "%", 0, 100, 50, 100.0, 1}, {"TIME", "ms", 0.2f, 8, 4, 7.8, 2},
      {"FEEDBACK", "", -0.95f, 0.95f, 0.55f, 1.9, 2}}},
    {"SPACE", 4, 6,
     {{"SPACE", "%", 0, 100, 35, 0, 1}, {"SIZE", "x", 0.5f, 2, 1, 0, 2}, {"DECAY", "%", 0, 100, 0, 0, 1},
      {"DAMPING", "%", 0, 100, 0, 0, 1}, {"PRE-DELAY", "ms", 0, 80, 0, 0, 1},
      {"SIDE LOW CUT", "Hz", 0, 400, 300, 0, 0}}},
    {"SATURATOR", 4, 1, {{"DRIVE", "%", 0, 100, 25, 100.0, 1}}},
    {"HARD CLIP", 4, 1, {{"DRIVE", "%", 0, 100, 25, 100.0, 1}}},
    {"PHASER", 4, 3,
     {{"MIX", "%", 0, 100, 50, 100.0, 1}, {"DEPTH", "%", 0, 100, 50, 0, 1}, {"FEEDBACK", "%", 0, 100, 50, 0, 1}}},
    {"DELAY", 4, 3,
     {{"MIX", "%", 0, 100, 50, 100.0, 1}, {"TIME", "ms", 0.2f, 8, 4, 7.8, 2},
      {"FEEDBACK", "", -0.95f, 0.95f, 0.55f, 1.9, 2}}},
    {"TUBE SATURATOR", 4, 1, {{"DRIVE", "%", 0, 100, 25, 100.0, 1}}},
    {"CLIPPER", 4, 3,
     {{"DRIVE", "dB", 0, 40, 0, 0, 1}, {"CEILING", "dB", -12, 0, 0, 0, 1}, {"KNEE", "dB", -60, 0, -6, 0, 1}}},
    {"TAIL GATE", 4, 4,
     {{"THRESHOLD", "dB", -90, -6, -48, 0, 1}, {"ATTACK", "ms", 0.1f, 30, 1, 0, 1}, {"HOLD", "ms", 0, 500, 40, 0, 0},
      {"RELEASE", "ms", 5, 1000, 80, 0, 0}}},
    {"PITCH SHIFT", 4, 7,
     {{"SEMITONES", "st", -24, 24, 0, 12.0, 1}, {"GRAIN", "ms", 10, 100, 40, 0, 0},
      {"MIX", "%", 0, 100, 100, 100.0, 1}, {"ALGORITHM", "", 0, 2, 0, 0, 0},
      {"PHASE LOCK", "", 0, 1, 1, 0, 0}, {"TONALITY", "Hz", 0, 20000, 0, 0, 0},
      {"FORMANTS", "st", -12, 12, 0, 0, 1}}},
    // p[0] is the drive, as in the separate modules; p[1] is the mode: 0 saturator, 1 tube, 2 hard clip.
    {"DISTORTION", 4, 2, {{"DRIVE", "%", 0, 100, 25, 100.0, 1}, {"MODE", "", 0, 2, 0, 0, 0}}},
    // p[0] is the chord (an index into dsp::kChords, the last being custom), p[1] is whether the root
    // follows the note that is played, p[2] is the root (0 C .. 11 B) when it does not, p[7] the peak
    // shape, p[8] the waterfall and p[9] the custom note mask. Of these, 0 to 2 and 7 to 9 are menus.
    {"CHORD RESONATOR", 4, 10,
     {{"CHORD", "", 0, 14, 0, 0, 0}, {"FOLLOW", "", 0, 1, 1, 0, 0}, {"ROOT", "", 0, 11, 0, 0, 0},
      {"RESONANCE", "%", 0, 100, 70, 100.0, 1}, {"GAIN", "dB", -24, 24, 0, 24.0, 1},
      {"MIX", "%", 0, 100, 60, 100.0, 1}, {"LOW CUT", "Hz", 20, 400, 120, 0, 0},
      {"SHAPE", "", 0, 1, 0, 0, 0}, {"WATERFALL", "ms", 0, 50, 0, 0, 0}, {"MASK", "", 0, 4095, 0, 0, 0}}},
};
inline const ModuleInfo& module_info(ModuleType t) { return kModules[static_cast<int>(t)]; }

// Parameter indices used by name.
inline constexpr int kShaperMix = 0;
inline constexpr int kChordParam = 0, kChordFollow = 1, kChordRoot = 2, kChordResonance = 3, kChordGain = 4,
                     kChordMix = 5, kChordLowCut = 6, kChordShape = 7, kChordWaterfall = 8, kChordMask = 9;
inline constexpr int kSpaceAmount = 0, kSpaceSideLowCut = 5;

// ---- Module data ----

inline constexpr int kEqBands = 16;
inline constexpr int kEqStereo = 0, kEqSide = 1;  // what an EQ filters: both channels, or the side signal

// What an EQ is called. The roles are the factory path's five equalisers.
enum class EqRole : int { Plain, Main, PreClip, Post, Side, PostSide };
inline constexpr int kEqRoles = 6;

struct EqData {
  BandData band[kEqBands];
  int mode = kEqStereo;
  int mod_bands = 7;             // bands 0..mod_bands-1 can be modulated
  float mod_gain_limit = 96.0f;  // dB, either way
  bool single_precision = false;  // rounds its output to float, as the side EQ does
  int role = 0;                   // EqRole
};

struct ModuleData {
  ModuleType type = ModuleType::Eq;
  bool enabled = true;
  int uid = 0;  // 1 and up; stays with the module when it moves
  float p[kMaxParams] = {};
  EqData eq{};          // ModuleType::Eq
  ShaperData shaper{};  // ModuleType::Shaper: the curve (its enabled and mix are not used)
};

inline constexpr int kMaxModules = 32;
struct Rack {
  int count = 0;
  ModuleData modules[kMaxModules];  // in signal order
};

// The range of a preset's recommended tempo.
inline constexpr int kMinRecommendedBpm = 20, kMaxRecommendedBpm = 400;

// A freezer: a key, and the beat its envelopes hold at. A key of -1 is a free slot.
struct FreezeKey {
  int note = -1;
  float beat = 0.0f;  // captured position measured in quarter-note beats
};
inline constexpr int kMaxFreezes = 8;

// How a macro is played, besides its curve. `depth` scales everything the macro moves (negative
// inverts, up to 2 overdrives). While `manual`, the macro rests at `position` (0..1 along its curve)
// instead of following notes: a knob that sweeps the whole recorded move.
struct MacroTune {
  float depth = 1.0f;
  float position = 0.0f;
  bool manual = false;
};
inline constexpr float kMacroMinDepth = -1.0f, kMacroMaxDepth = 2.0f;

struct Patch {
  const char* name = "";
  const char* author = "";  // community creator, retained in local copies
  int ideal_note = -1;  // MIDI pitch 0..127, or -1 when not specified
  int recommended_bpm = 0;  // tempo the preset is meant for, 20..400, or 0 when not specified
  FreezeKey freezes[kMaxFreezes];  // the envelope freezers, in the order they were set
  int bake_note = -1;        // the pitch baker's anchor key (rack/pitch_bake.h), or -1
  int bake_below = 5, bake_above = 5;  // keys under and over the anchor
  Oscillator osc[kMaxOscs]{};  // by slot
  int osc_count = 0;           // how many slots are in use,
  int osc_order[kMaxOscs]{};   // and which, in the order shown
  PitchEnvData pitch{};
  float output_db = 0.0f;
  bool phase_sync = false;
  int retrigger_mode = 0;
  EnvData env[kModSources]{};
  int mod_count = -1;  // -1: the default set, in its standard order
  int mod_order[kModSources]{};
  bool macro[kModSources]{};
  int macro_mode[kModSources]{};  // 0: legacy envelope behavior; 1: once, 2: beat, 3: loop
  MacroTune macro_tune[kModSources]{};
  // A route's target is a module parameter, see target_key(). 0 is no target.
  int route_count = 0;
  RouteData routes[kMaxRoutes]{};
  Rack rack;
};

inline int mod_count(const Patch& p) { return p.mod_count < 0 ? kLegacyModSources : p.mod_count; }
inline int mod_playback_mode(const Patch& p, int slot) {
  const int mode = p.macro_mode[slot];
  return mode >= 1 && mode <= 3 ? mode : (p.env[slot].loop ? 3 : 1);
}
inline int mod_slot(const Patch& p, int at) { return p.mod_count < 0 ? at : p.mod_order[at]; }
inline bool has_mod(const Patch& p, int id) {
  if (id < 0 || id >= kModSources) return false;
  for (int i = 0; i < mod_count(p); ++i) if (mod_slot(p, i) == id) return true;
  return false;
}
inline void materialize_mods(Patch& p) {
  if (p.mod_count >= 0) return;
  p.mod_count = kLegacyModSources;
  for (int i = 0; i < p.mod_count; ++i) p.mod_order[i] = i;
}
inline int free_mod_slot(const Patch& p) {
  // The oscillator slots are reserved for the classic/ADSR integrations.
  for (int i = kOscEnvs; i < kModSources; ++i) if (!has_mod(p, i)) return i;
  return -1;
}

// Calls f on every saved field of a module that its type uses, in file order.
template <typename M, typename F>
void visit_module(M& m, F&& f) {
  f(m.enabled);
  for (int i = 0; i < module_info(m.type).params; ++i) f(m.p[i]);
  if (m.type == ModuleType::Eq) {
    f(m.eq.mode);
    f(m.eq.mod_bands);
    f(m.eq.mod_gain_limit);
    f(m.eq.single_precision);
    f(m.eq.role);
    for (auto& d : m.eq.band) {
      f(d.enabled);
      f(d.type);
      f(d.freq);
      f(d.gain_db);
      f(d.q);
      f(d.slope);
      f(d.spread);
      f(d.comb_fb);
      f(d.comb_mix);
    }
    // Added in later versions: these go at the end of the module, so older bodies still line up.
    for (auto& d : m.eq.band) f(d.extra_peaks);
    for (auto& d : m.eq.band) f(d.peaks);
    for (auto& d : m.eq.band) f(d.spread_mode);
    for (auto& d : m.eq.band) f(d.spread_dir);
  }
  if (m.type == ModuleType::Shaper) {
    f(m.shaper.points);
    for (auto& v : m.shaper.x) f(v);
    for (auto& v : m.shaper.y) f(v);
  }
}

inline bool same_band(const BandData& a, const BandData& b) {
  return a.enabled == b.enabled && a.type == b.type && a.freq == b.freq && a.gain_db == b.gain_db && a.q == b.q &&
         a.slope == b.slope && a.spread == b.spread && a.comb_fb == b.comb_fb && a.comb_mix == b.comb_mix &&
         a.extra_peaks == b.extra_peaks && a.peaks == b.peaks && a.spread_mode == b.spread_mode &&
         a.spread_dir == b.spread_dir;
}

// The same type and settings (the uid is not compared).
inline bool same_module(const ModuleData& a, const ModuleData& b) {
  if (a.type != b.type) return false;
  // Both are visited in the same order, so the fields pair up.
  double values[2][5 + kMaxParams + kEqBands * 13 + 20] = {};
  int n[2] = {0, 0};
  const ModuleData* both[2] = {&a, &b};
  for (int k = 0; k < 2; ++k) visit_module(*both[k], [&](const auto& v) { values[k][n[k]++] = static_cast<double>(v); });
  return n[0] == n[1] && std::equal(values[0], values[0] + n[0], values[1]);
}

// A new module of a type, with its default settings.
inline ModuleData make_module(ModuleType type, int uid, int eq_mode = kEqStereo) {
  ModuleData m;
  m.type = type;
  m.uid = uid;
  const ModuleInfo& info = module_info(type);
  for (int i = 0; i < info.params; ++i) m.p[i] = info.param[i].def;
  for (BandData& b : m.eq.band) b = empty_band();
  m.eq.mode = eq_mode;
  m.shaper = {true, 1.0f, 2, {0.0f, 1.0f}, {0.0f, 1.0f}};  // a straight line: nothing changes
  return m;
}

// ---- Finding and changing modules ----

inline int module_index(const Rack& r, int uid) {
  for (int i = 0; i < r.count; ++i)
    if (r.modules[i].uid == uid) return i;
  return -1;
}
inline ModuleData* find_module(Rack& r, int uid) {
  const int i = module_index(r, uid);
  return i < 0 ? nullptr : &r.modules[i];
}
inline const ModuleData* find_module(const Rack& r, int uid) { return find_module(const_cast<Rack&>(r), uid); }
// The first module of a type in signal order, or null.
inline const ModuleData* first_of(const Rack& r, ModuleType type) {
  for (int i = 0; i < r.count; ++i)
    if (r.modules[i].type == type) return &r.modules[i];
  return nullptr;
}
inline int count_of(const Rack& r, ModuleType type) {
  int n = 0;
  for (int i = 0; i < r.count; ++i) n += r.modules[i].type == type;
  return n;
}
inline bool can_add(const Rack& r, ModuleType type) {
  return r.count < kMaxModules && count_of(r, type) < module_info(type).cap;
}
inline int next_uid(const Rack& r) {
  int top = 0;
  for (int i = 0; i < r.count; ++i) top = std::max(top, r.modules[i].uid);
  return top + 1;
}

inline bool move_module(Rack& r, int uid, int to) {
  const int from = module_index(r, uid);
  if (from < 0) return false;
  to = std::clamp(to, 0, r.count - 1);
  if (from < to) std::rotate(r.modules + from, r.modules + from + 1, r.modules + to + 1);
  else std::rotate(r.modules + to, r.modules + from, r.modules + from + 1);
  return true;
}

// Puts a module at position `at`. A module with the same uid is replaced (and moved there).
// False if there is no room for it.
inline bool insert_module(Rack& r, const ModuleData& m, int at) {
  if (m.uid <= 0 || static_cast<int>(m.type) >= kModuleTypes) return false;
  const int old = module_index(r, m.uid);
  if (old >= 0) {
    if (r.modules[old].type != m.type) return false;
    r.modules[old] = m;
    return move_module(r, m.uid, at);
  }
  if (!can_add(r, m.type)) return false;
  at = std::clamp(at, 0, r.count);
  for (int i = r.count; i > at; --i) r.modules[i] = r.modules[i - 1];
  r.modules[at] = m;
  ++r.count;
  return true;
}

// ---- Names ----

inline const char* module_base_name(const ModuleData& m) {
  if (m.type != ModuleType::Eq) return module_info(m.type).name;
  static constexpr const char* kRoles[kEqRoles] = {"EQ",      "MAIN EQ", "PRE-CLIP EQ",
                                                   "POST EQ", "SIDE EQ", "POST SIDE EQ"};
  if (m.eq.role <= 0 || m.eq.role >= kEqRoles) return m.eq.mode == kEqSide ? "SIDE EQ" : "EQ";
  return kRoles[m.eq.role];
}
// The short form, for link destinations.
inline const char* module_short_base(const ModuleData& m) {
  switch (m.type) {
    case ModuleType::Eq: {
      static constexpr const char* kRoles[kEqRoles] = {"EQ", "EQ", "PRE", "POST", "SIDE", "P.SIDE"};
      if (m.eq.role <= 0 || m.eq.role >= kEqRoles) return m.eq.mode == kEqSide ? "SIDE" : "EQ";
      return kRoles[m.eq.role];
    }
    case ModuleType::Saturator: return "SAT";
    case ModuleType::TubeSat: return "TUBE";
    case ModuleType::HardClip: return "CLIP";
    case ModuleType::Distortion: return "DIST";
    default: return module_info(m.type).name;
  }
}
// Which of the modules with the same name this one is: 1 for the first in signal order.
template <typename NameOf>
int name_ordinal(const Rack& r, int uid, NameOf name_of) {
  const ModuleData* self = find_module(r, uid);
  if (!self) return 1;
  int n = 0;
  for (int i = 0; i < r.count; ++i) {
    n += std::string(name_of(r.modules[i])) == name_of(*self);
    if (r.modules[i].uid == uid) break;
  }
  return n;
}
// "MAIN EQ", "WAVESHAPER 2".
inline std::string module_name(const Rack& r, int uid) {
  const ModuleData* m = find_module(r, uid);
  if (!m) return "";
  const int n = name_ordinal(r, uid, module_base_name);
  std::string name = module_base_name(*m);
  if (n > 1) name += " " + std::to_string(n);
  return name;
}
inline std::string module_short_name(const Rack& r, int uid) {
  const ModuleData* m = find_module(r, uid);
  if (!m) return "";
  const int n = name_ordinal(r, uid, module_short_base);
  std::string name = module_short_base(*m);
  if (n > 1) name += "#" + std::to_string(n);
  return name;
}

// ---- Modulation targets ----

// A target is one parameter of one module. For an EQ the parameter is band * 3 + (0 gain,
// 1 frequency, 2 Q).
inline constexpr int kTargetSpan = 64;
inline constexpr int kMaxModParams = kEqBands * 3;
static_assert(kMaxModParams <= kTargetSpan);
inline constexpr int target_key(int uid, int param) { return uid * kTargetSpan + param; }
inline constexpr int target_uid(int target) { return target / kTargetSpan; }
inline constexpr int target_param(int target) { return target % kTargetSpan; }
inline constexpr int kMaxUid = 0xFFFF;

// An oscillator's level is a destination too. Its "uid" is above every module's.
inline constexpr int kOscUidBase = kMaxUid + 1;
inline constexpr int osc_level_target(int osc) { return target_key(kOscUidBase + osc, 0); }
// Continuous oscillator destinations; waveform and table selection stay discrete.
enum OscTarget { OscLevel, OscOctave, OscSemitone, OscFine, OscPhase, OscHighCut, OscBlend, OscPosition, kOscTargets };
inline constexpr int osc_target(int osc, int param) { return target_key(kOscUidBase + osc, param); }
inline bool has_osc(const Patch& p, int slot) {
  return slot >= 0 && slot < kMaxOscs && p.osc[slot].kind != OscKind::Empty;
}
// Which settings of a kind of oscillator an envelope can move.
inline bool osc_param_usable(OscKind kind, int param) {
  if (kind == OscKind::Empty || param < 0 || param >= kOscTargets) return false;
  if (kind == OscKind::Sampler) return param <= OscFine;
  if (param == OscHighCut) return kind == OscKind::Sub;
  if (param == OscBlend) return kind == OscKind::Blend;
  if (param == OscPosition) return kind == OscKind::Wavetable;
  return true;
}
// The slot of the oscillator a target moves, or -1 if the patch has no such destination.
inline int osc_target_index(const Patch& p, int target) {
  const int osc = target_uid(target) - kOscUidBase;
  if (zaagbaker::kEffectsBuild || !has_osc(p, osc) || !osc_param_usable(p.osc[osc].kind, target_param(target)))
    return -1;
  return osc;
}
inline constexpr ParamInfo kOscTargetInfo[kOscTargets] = {
  {"LEVEL", "%", 0, 1, 1, 1, 1}, {"OCTAVE", "oct", -3, 3, 0, 3, 2},
  {"SEMITONE", "st", -12, 12, 0, 12, 2}, {"FINE", "ct", -100, 100, 0, 100, 1},
  {"PHASE", "deg", 0, 360, 0, 360, 1}, {"HIGH CUT", "oct", 20, 20000, 20000, 5, 2},
  {"BLEND", "%", 0, 1, 0, 1, 1}, {"WT POSITION", "%", 0, 1, 0, 1, 1}
};
// The oscillator slot a target is the level of, or -1.
inline constexpr int target_osc(int target) {
  const int osc = target_uid(target) - kOscUidBase;
  return !zaagbaker::kEffectsBuild && target_param(target) == 0 && osc >= 0 && osc < kMaxOscs ? osc : -1;
}
// What a kind of oscillator is called on its card, and the name its oscillators go by.
inline const char* osc_type_name(OscKind k) {
  static constexpr const char* kNames[kOscKinds] = {"EMPTY", "SUB", "BLEND", "WAVETABLE", "SAMPLER"};
  return kNames[std::clamp(static_cast<int>(k), 0, kOscKinds - 1)];
}
inline const char* osc_base_name(OscKind k) {
  static constexpr const char* kNames[kOscKinds] = {"OSC", "SUB", "OSC A", "OSC B", "SAMPLER"};
  return kNames[std::clamp(static_cast<int>(k), 0, kOscKinds - 1)];
}
// "SUB", "OSC B 2", "SAMPLER": numbered in the order shown when there are several of a kind.
inline std::string osc_name(const Patch& p, int slot) {
  if (!has_osc(p, slot)) return "OSC";
  const OscKind kind = p.osc[slot].kind;
  int n = 0;
  for (int i = 0; i < std::min(p.osc_count, kMaxOscs); ++i) {
    n += p.osc[p.osc_order[i]].kind == kind;
    if (p.osc_order[i] == slot) break;
  }
  std::string name = osc_base_name(kind);
  if (n > 1) name += " " + std::to_string(n);
  return name;
}
// The first free slot, or -1 if the patch is full.
inline int free_osc_slot(const Patch& p) {
  if (zaagbaker::kEffectsBuild) return -1;
  for (int i = 0; i < kMaxOscs; ++i)
    if (p.osc[i].kind == OscKind::Empty) return i;
  return -1;
}
// Puts an oscillator into a free slot, last in the order.
inline bool put_oscillator(Patch& p, int slot, const Oscillator& o) {
  if (zaagbaker::kEffectsBuild || slot < 0 || slot >= kMaxOscs || p.osc[slot].kind != OscKind::Empty) return false;
  const int kind = static_cast<int>(o.kind);
  if (kind <= 0 || kind >= kOscKinds || p.osc_count < 0 || p.osc_count >= kMaxOscs) return false;
  p.osc[slot] = o;
  sanitize_oscillator(p.osc[slot], slot);
  p.osc_order[p.osc_count++] = slot;
  return true;
}
inline bool add_oscillator(Patch& p, int slot, OscKind kind) {
  Oscillator o = default_oscillator(kind);
  // A new one follows the pitch envelope only if that envelope moves everything.
  o.pitch_env = kind != OscKind::Sampler && p.pitch.targets == 0;
  return put_oscillator(p, slot, o);
}
// Empties a slot. The routes into it are left for the caller (see remove_oscillator).
inline bool clear_oscillator(Patch& p, int slot) {
  if (!has_osc(p, slot)) return false;
  int n = 0;
  for (int i = 0; i < std::min(p.osc_count, kMaxOscs); ++i)
    if (p.osc_order[i] != slot) p.osc_order[n++] = p.osc_order[i];
  std::fill(p.osc_order + n, p.osc_order + kMaxOscs, 0);
  p.osc_count = n;
  p.osc[slot] = Oscillator{};
  return true;
}
// The preset's own pitch envelope, if it can be heard once switched on.
inline bool has_pitch_envelope(const Patch& p) {
  if (p.pitch.depth == 0.0f) return false;
  bool moves = p.pitch.adsr;
  for (int i = 0; i < std::clamp(p.pitch.points, 0, 12); ++i) moves = moves || p.pitch.pts[i].y != 0.5f;
  for (int i = 0; moves && i < std::min(p.osc_count, kMaxOscs); ++i) {
    const Oscillator& o = p.osc[p.osc_order[i]];
    if (o.pitch_env && is_synth_kind(o.kind)) return true;
  }
  return false;
}

// The link every oscillator starts with: its level follows its envelope completely.
inline RouteData osc_level_route(int osc) { return {osc, osc_level_target(osc), 1.0f, 0}; }

// A route into a level scales it by (1 - d) + d x, where d is the strength (up to 1) and x
// follows the envelope: as it is (UP), upside down (DOWN) or around the setting (CENTER).
enum class LevelMode : uint8_t { Up, Down, Center };
inline LevelMode level_mode(const RouteData& r) {
  return r.centered ? LevelMode::Center : (r.amount < 0 ? LevelMode::Down : LevelMode::Up);
}
inline double level_depth(const RouteData& r) { return std::min(1.0, std::fabs(static_cast<double>(r.amount))); }
inline double level_factor(LevelMode mode, double depth, double env) {
  const double x = mode == LevelMode::Up ? env : (mode == LevelMode::Down ? 1.0 - env : env + 0.5);
  return (1.0 - depth) + depth * x;
}
inline double level_endpoint(const RouteData& r, bool end) {
  return r.level_range ? static_cast<double>(r.lo) + (end ? r.amount : 0.0)
                       : level_factor(level_mode(r), level_depth(r), end ? 1.0 : 0.0);
}
inline constexpr double kMaxLevelFactor = 1.5;  // also the upper end of the legacy CENTER mode

inline bool modulatable(const ModuleData& m, int param) {
  if (param < 0) return false;
  if (m.type == ModuleType::Eq) return param < 3 * std::clamp(m.eq.mod_bands, 0, kEqBands);
  return param < module_info(m.type).params && module_info(m.type).param[param].mod_scale != 0.0;
}
inline bool valid_target(const Patch& p, int target) {
  if (target <= 0) return false;
  if (osc_target_index(p, target) >= 0) return true;
  const ModuleData* m = find_module(p.rack, target_uid(target));
  return m && modulatable(*m, target_param(target));
}

// The first modulation target of a band (gain, frequency and Q follow), or -1 if the band
// cannot be modulated.
inline int band_target(const ModuleData& m, int band) {
  if (m.type != ModuleType::Eq || band < 0 || !modulatable(m, 3 * band)) return -1;
  return target_key(m.uid, 3 * band);
}
inline bool band_routed(const Patch& p, int uid, int band) {
  const ModuleData* m = find_module(p.rack, uid);
  const int first = m ? band_target(*m, band) : -1;
  if (first < 0) return false;
  for (int r = 0; r < p.route_count; ++r)
    if (p.routes[r].target >= first && p.routes[r].target < first + 3) return true;
  return false;
}

// What one route adds to its target, for the value (0..1) of its source envelope:
//   plain:    value * amount          (a positive amount modulates up, a negative one down)
//   centered: (value - 0.5) * amount  (around the setting; this plugin's addition)
// A switched-off envelope adds nothing.
//
// Every route also has a floor, `lo`, added to either form (what the route adds with its source at
// the bottom, for a plain route), and a `curve` (-1..1) that bends the source first: above 0 it
// starts late, below 0 early. With lo = 0 and curve = 0 a route is exactly the plain or centered
// form above. The link inspector edits a route as its minimum and maximum, min = lo and
// max = lo + amount, in the units of the destination.
inline constexpr float kModIdle = -1.0f;  // as a source's value: it is not playing, so it moves nothing
inline float route_curve(float x, float curve) {
  if (curve == 0.0f) return x;
  return std::pow(std::clamp(x, 0.0f, 1.0f), std::exp2(curve * 2.0f));
}
inline float route_shape(const RouteData& route, float value) {
  const float x = route_curve(value, route.curve);
  return (route.centered ? x - 0.5f : x) * route.amount + route.lo;
}
// What the route adds with its source at the bottom and at the top.
inline float route_min(const RouteData& r) { return r.lo + (r.centered ? -0.5f * r.amount : 0.0f); }
inline float route_max(const RouteData& r) { return route_min(r) + r.amount; }
// A route that can move its target.
inline bool route_live(const RouteData& r) { return r.amount != 0.0f || r.lo != 0.0f; }
inline float route_offset(const Patch& p, const RouteData& route, float value) {
  if (value < 0.0f) return 0.0f;
  if (p.macro[route.source])
    return p.env[route.source].enabled ? route_shape(route, value) * p.macro_tune[route.source].depth : 0.0f;
  if (!route.centered) return route_shape(route, value);
  return p.env[route.source].enabled ? route_shape(route, value) : 0.0f;
}

// The sum of the routes into one target.
inline float mod_amount(const Patch& p, const float (&env)[kModSources], int target) {
  float sum = 0.0f;
  for (int r = 0; r < p.route_count; ++r) {
    const RouteData& route = p.routes[r];
    if (route.target == target && route.source >= 0 && route.source < kModSources)
      sum += route_offset(p, route, env[route.source]);
  }
  return sum;
}

// A band as the envelope values `env` have it.
inline BandData band_under_modulation(const Patch& p, int uid, int band, const float (&env)[kModSources]) {
  const ModuleData* m = find_module(p.rack, uid);
  if (!m || m->type != ModuleType::Eq || band < 0 || band >= kEqBands) return empty_band();
  const BandData& base = m->eq.band[band];
  const int first = band_target(*m, band);
  if (first < 0 || !base.enabled || !band_routed(p, uid, band)) return base;
  return modulated_band(base, mod_amount(p, env, first), mod_amount(p, env, first + 1), mod_amount(p, env, first + 2),
                        m->eq.mod_gain_limit);
}

// True if a switched-on envelope moves this target or one of the `span` - 1 after it.
inline bool target_moves(const Patch& p, int first, int span = 1) {
  for (int r = 0; r < p.route_count; ++r) {
    const RouteData& route = p.routes[r];
    if (route.target >= first && route.target < first + span && route.source >= 0 && route.source < kModSources &&
        route_live(route) && p.env[route.source].enabled)
      return true;
  }
  return false;
}
inline bool band_moves(const Patch& p, int uid, int band) {
  const ModuleData* m = find_module(p.rack, uid);
  const int first = m ? band_target(*m, band) : -1;
  return first >= 0 && m->eq.band[band].enabled && target_moves(p, first, 3);
}

// A slot for a new band of an EQ: unused, preferably one no envelope is routed to. -1 if all
// are used.
inline int free_band(const Patch& p, int uid) {
  const ModuleData* m = find_module(p.rack, uid);
  if (!m || m->type != ModuleType::Eq) return -1;
  int routed = -1;
  for (int i = 0; i < kEqBands; ++i) {
    if (m->eq.band[i].enabled) continue;
    if (!band_routed(p, uid, i)) return i;
    if (routed < 0) routed = i;
  }
  return routed;
}

// ---- The links of one envelope (its routes) ----

struct EnvLinks {
  int count = 0;
  RouteData routes[kLinksPerEnvelope] = {};
};

// Brings a route's numbers into range; false if the amount is not a number.
inline bool sanitize_route_values(RouteData& r) {
  if (!std::isfinite(r.amount)) return false;
  r.amount = std::clamp(r.amount, -16.0f, 16.0f);
  r.lo = std::isfinite(r.lo) ? std::clamp(r.lo, -16.0f, 16.0f) : 0.0f;
  r.curve = std::isfinite(r.curve) ? std::clamp(r.curve, -1.0f, 1.0f) : 0.0f;
  r.centered = r.centered != 0;
  if (r.level_range) {
    const double a = std::clamp(level_endpoint(r, false), 0.0, kMaxLevelFactor);
    const double b = std::clamp(level_endpoint(r, true), 0.0, kMaxLevelFactor);
    r.lo = static_cast<float>(a);
    r.amount = static_cast<float>(b - a);
    r.centered = 0;
  }
  return true;
}

// Slots without a destination are not links.
inline EnvLinks read_links(const Patch& p, int env) {
  EnvLinks out;
  for (int r = 0; r < std::min(p.route_count, kMaxRoutes) && out.count < kLinksPerEnvelope; ++r)
    if (p.routes[r].source == env && p.routes[r].target >= 1) out.routes[out.count++] = p.routes[r];
  return out;
}

// Replaces the envelope's routes, where its first one was. The other routes keep their order.
inline void write_links(Patch& p, int env, const EnvLinks& links) {
  RouteData out[kMaxRoutes] = {};
  int n = 0;
  bool placed = false;
  auto place = [&] {
    for (int i = 0; i < std::clamp(links.count, 0, kLinksPerEnvelope) && n < kMaxRoutes; ++i) {
      RouteData r = links.routes[i];
      r.source = env;
      if (!valid_target(p, r.target) || !sanitize_route_values(r)) continue;
      out[n++] = r;
    }
    placed = true;
  };
  for (int r = 0; r < std::min(p.route_count, kMaxRoutes); ++r) {
    if (p.routes[r].source == env) {
      if (!placed) place();
    } else if (n < kMaxRoutes) {
      out[n++] = p.routes[r];
    }
  }
  if (!placed) place();
  std::copy(out, out + kMaxRoutes, p.routes);
  p.route_count = n;
  if (n > kLegacyRoutes) materialize_mods(p);
}

// Brings routes into range, dropping impossible ones (such as those of a removed module).
inline void sanitize_routes(Patch& p) {
  int n = 0;
  for (int r = 0; r < std::clamp(p.route_count, 0, kMaxRoutes); ++r) {
    RouteData route = p.routes[r];
    if (route.source < 0 || route.source >= kModSources || !has_mod(p, route.source) || !valid_target(p, route.target) ||
        !sanitize_route_values(route))
      continue;
    p.routes[n++] = route;
  }
  p.route_count = n;
  std::fill(p.routes + n, p.routes + kMaxRoutes, RouteData{0, 0, 0.0f});
}

// Removes a module and the routes into it.
inline bool remove_module(Patch& p, int uid) {
  const int at = module_index(p.rack, uid);
  if (at < 0) return false;
  for (int i = at; i + 1 < p.rack.count; ++i) p.rack.modules[i] = p.rack.modules[i + 1];
  p.rack.modules[--p.rack.count] = ModuleData{};
  sanitize_routes(p);
  return true;
}

// Deletes an oscillator and the routes into it.
inline bool remove_oscillator(Patch& p, int slot) {
  if (!clear_oscillator(p, slot)) return false;
  sanitize_routes(p);
  return true;
}

// Brings a module's settings from outside (a saved state, an edit) into range. Values are only
// limited generously: the DSP clamps them where it uses them.
inline void sanitize_module(ModuleData& m) {
  const ModuleInfo& info = module_info(m.type);
  for (int i = 0; i < info.params; ++i) m.p[i] = std::clamp(finite_or(m.p[i], info.param[i].def), -1e5f, 1e5f);
  if (m.type == ModuleType::Eq) {
    m.eq.mode = m.eq.mode == kEqSide ? kEqSide : kEqStereo;
    m.eq.mod_bands = std::clamp(m.eq.mod_bands, 0, kEqBands);
    m.eq.mod_gain_limit = std::clamp(finite_or(m.eq.mod_gain_limit, 96.0f), 0.0f, 120.0f);
    m.eq.role = m.eq.role < 0 || m.eq.role >= kEqRoles ? 0 : m.eq.role;
    for (BandData& b : m.eq.band) sanitize_band(b);
  }
  if (m.type == ModuleType::Shaper) sanitize_shaper(m.shaper);
}

// The freezer on a key, its slot, or a free slot (-1 when there is none).
inline int freeze_index(const Patch& patch, int note) {
  if (note < 0) return -1;
  for (int i = 0; i < kMaxFreezes; ++i)
    if (patch.freezes[i].note == note) return i;
  return -1;
}
inline int freeze_free_index(const Patch& patch) {
  for (int i = 0; i < kMaxFreezes; ++i)
    if (patch.freezes[i].note < 0) return i;
  return -1;
}
inline const FreezeKey* freeze_of(const Patch& patch, int note) {
  const int i = freeze_index(patch, note);
  return i < 0 ? nullptr : &patch.freezes[i];
}
}  // namespace zaagbaker::ui
