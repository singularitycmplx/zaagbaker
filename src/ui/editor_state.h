// State shared between the editor (GUI thread) and the synth (audio thread).
//
// The editor changes its own copy of the patch and sends the same edit down a lock-free
// queue; the audio thread applies it to its copy. Both use apply_edit(), so they stay equal.
// Live values (envelope positions, preset index, master level) go the other way, as atomics.
#pragma once

#include <memory>

#include <algorithm>
#include <array>
#include <bit>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <mutex>

#include "community/community.h"
#include "factory.h"
#include "rack/legacy.h"
#include "rack/patch.h"
#include "rack/envelope_freeze.h"
#include "rack/pitch_bake.h"
#include "ui/preview_player.h"
#include "ui/spectrum.h"

namespace zaagbaker::ui {
class DiagnosticLog;

enum class EditKind : uint8_t {
  // Settings of one module or envelope. An edit replaces one whole item, so applying it twice,
  // or skipping an older one of the same item, leaves both sides equal.
  Param,     // uid, index, value
  Band,      // uid (an EQ), index = band
  ModuleOn,  // uid, value 0 or 1
  Curve,     // uid (a waveshaper): its curve
  Envelope,  // uid = envelope id
  EnvelopeBeats, // uid = envelope id, value = length in quarter-note beats
  Links,     // uid = envelope id: its routes
  Oscillator, // uid = oscillator slot, index = parameter (OscParam)
  OscSample,  // uid = a sampler's slot: its file
  OscGlobal,  // index = shared parameter
  IdealNote,  // value = MIDI pitch, or -1
  RecommendedBpm,  // value = tempo, or 0 when not specified
  EnvelopeFreeze,  // uid = MIDI key; index 0 sets/replaces, 1 removes; value = position in beats
  PitchBake,       // uid = middle key of the baked block (-1 removes it)
  RouteSet,        // uid = source, index = target: links.routes[0] replaces that route; value 1 removes it
  MacroTune,       // uid = macro, index 0 sets its depth, 1 its manual position, 2 manual on/off (value 0 or 1)
  // Changes of the signal path. They are applied in order and never skipped.
  Insert,    // module, index = position (a module with this uid is replaced and moved)
  Remove,    // uid
  Move,      // uid, index = new position
  InitRack,  // the clean signal path, and no routes but the oscillators' level links
  OscAdd,    // uid = a free slot, index = OscKind
  OscRemove, // uid = slot: the oscillator and the routes into it
  ModAdd, ModRemove, ModMove, MacroMode, MacroCapture, OscPlayback,
  PitchEnvOn  // value 0 or 1
};

// The settings of an EditKind::Oscillator edit. The last four are a sampler's.
enum OscParam : int {
  kOscParamOn, kOscParamWave, kOscParamHighCut, kOscParamBlend, kOscParamPosition, kOscParamOctave,
  kOscParamSemitone, kOscParamFine, kOscParamPhase, kOscParamLevel, kOscParamRoute, kOscParamPitch,
  kOscParamRoot, kOscParamTrigger, kOscParamSampleEnd
};

struct Edit {
  EditKind kind = EditKind::Param;
  int uid = 0;
  int index = 0;
  float value = 0.0f;
  BandData band{};      // EditKind::Band
  EnvShape env{};       // EditKind::Envelope
  ShaperData shaper{};  // EditKind::Curve
  EnvLinks links{};     // EditKind::Links
  int macro_count = 0;
  RouteData macro_routes[kMacroTargets]{};
  ModuleData module{};  // EditKind::Insert
  char sample[kSamplePathBytes] = {};  // EditKind::OscSample

  static Edit of(EditKind kind, int uid, int index = 0, float value = 0.0f) {
    Edit e;
    e.kind = kind;
    e.uid = uid;
    e.index = index;
    e.value = value;
    return e;
  }
  static Edit param(int uid, int index, float value) { return of(EditKind::Param, uid, index, value); }
  static Edit module_on(int uid, bool on) { return of(EditKind::ModuleOn, uid, 0, on ? 1.0f : 0.0f); }
  static Edit of_band(int uid, int index, const BandData& band) {
    Edit e = of(EditKind::Band, uid, index);
    e.band = band;
    return e;
  }
  static Edit of_curve(int uid, const ShaperData& curve) {
    Edit e = of(EditKind::Curve, uid);
    e.shaper = curve;
    return e;
  }
  static Edit of_env(int id, const EnvShape& env) {
    Edit e = of(EditKind::Envelope, id);
    e.env = env;
    return e;
  }
  static Edit of_links(int env, const EnvLinks& links) {
    Edit e = of(EditKind::Links, env);
    e.links = links;
    return e;
  }
  // Sets one route (found by its source and target), or removes it.
  static Edit of_route(const RouteData& route) {
    Edit e = of(EditKind::RouteSet, route.source, route.target);
    e.links.count = 1;
    e.links.routes[0] = route;
    return e;
  }
  static Edit remove_route(int source, int target) {
    Edit e = of(EditKind::RouteSet, source, target, 1.0f);
    return e;
  }
  static Edit insert(const ModuleData& module, int at) {
    Edit e = of(EditKind::Insert, module.uid, at);
    e.module = module;
    return e;
  }
  static Edit remove(int uid) { return of(EditKind::Remove, uid); }
  static Edit move(int uid, int to) { return of(EditKind::Move, uid, to); }
  static Edit init_rack() { return of(EditKind::InitRack, 0); }
  static Edit add_osc(int slot, OscKind kind) { return of(EditKind::OscAdd, slot, static_cast<int>(kind)); }
  static Edit remove_osc(int slot) { return of(EditKind::OscRemove, slot); }
  // A path that is too long gives an empty one (no file).
  static Edit of_sample(int slot, const char* path) {
    Edit e = of(EditKind::OscSample, slot);
    if (path && std::strlen(path) < kSamplePathBytes) std::strcpy(e.sample, path);
    return e;
  }

  bool changes_layout() const { return kind >= EditKind::Insert; }
  // True if applying `newer` makes this edit pointless.
  bool superseded_by(const Edit& newer) const {
    return !changes_layout() && kind == newer.kind && uid == newer.uid && index == newer.index;
  }
};

// Whether an oscillator's blend does anything: only the two blend waves of a blend oscillator
// ("SUB SINE / BLEND" and "INIT SAW / BLEND") use it.
inline bool wave_uses_blend(const Oscillator& o) {
  return o.kind == OscKind::Blend && (o.wave == 4 || o.wave == 5);
}

// Applies one edit to a patch. Used by both threads. Impossible edits are ignored.
inline void apply_edit(Patch& p, const Edit& e) {
  ModuleData* m = find_module(p.rack, e.uid);
  switch (e.kind) {
    case EditKind::EnvelopeFreeze:  // uid = the key; index 0 sets its freezer at value (beats), 1 removes it
      if (e.index == 1) {
        if (const int i = freeze_index(p, e.uid); i >= 0) p.freezes[i] = FreezeKey{};
        break;
      }
      if (std::isfinite(e.value) && e.value >= 0.0f && freeze_can_assign(p, e.uid)) {
        int i = freeze_index(p, e.uid);
        if (i < 0) i = freeze_free_index(p);
        p.freezes[i] = FreezeKey{e.uid, e.value};
      }
      break;
    case EditKind::PitchBake: {  // uid = anchor (-1 removes), index = keys below, value = keys above
      if (e.uid == -1) {
        p.bake_note = -1;
        break;
      }
      if (!std::isfinite(e.value)) break;
      const BakeBlock b{e.uid, e.index, static_cast<int>(std::lround(e.value))};
      if (bake_block_problem(p, b)) break;
      p.bake_note = b.anchor;
      p.bake_below = b.below;
      p.bake_above = b.above;
      break;
    }
    case EditKind::IdealNote:
      if (std::isfinite(e.value)) {
        const int note = static_cast<int>(std::clamp(e.value, -1.0f, 127.0f));
        if (note < 0 || (freeze_index(p, note) < 0 && !block_of(p).has(note))) p.ideal_note = note;
        if (p.ideal_note < 0) p.bake_note = -1;  // the samples are made from it
      }
      break;
    case EditKind::RecommendedBpm:
      if (std::isfinite(e.value))
        p.recommended_bpm = e.value < 1.0f ? 0 : static_cast<int>(std::clamp(std::lround(e.value), long(kMinRecommendedBpm), long(kMaxRecommendedBpm)));
      break;
    case EditKind::Param:
      if (m && e.index >= 0 && e.index < module_info(m->type).params && std::isfinite(e.value)) m->p[e.index] = e.value;
      break;
    case EditKind::Band: {
      if (!m || m->type != ModuleType::Eq || e.index < 0 || e.index >= kEqBands) break;
      BandData band = e.band;
      sanitize_band(band);
      m->eq.band[e.index] = band;
      break;
    }
    case EditKind::ModuleOn:
      if (m) m->enabled = e.value > 0.5f;
      break;
    case EditKind::Curve: {
      if (!m || m->type != ModuleType::Shaper) break;
      ShaperData s = e.shaper;
      sanitize_shaper(s);
      m->shaper = s;
      break;
    }
    case EditKind::Envelope: {
      if (e.uid < 0 || e.uid >= kModSources) break;
      EnvShape env = e.env;
      sanitize_env(env, kMaxEnvPoints);
      write_env(p, e.uid, env);
      break;
    }
    case EditKind::EnvelopeBeats:
      if (e.uid >= 0 && e.uid < kModSources && std::isfinite(e.value))
        p.env[e.uid].beats = std::clamp(e.value, 1.0f, 4.0f);
      break;
    case EditKind::Links:
      if (e.uid >= 0 && e.uid < kModSources) write_links(p, e.uid, e.links);
      break;
    case EditKind::MacroTune:
      if (has_mod(p, e.uid) && p.macro[e.uid] && std::isfinite(e.value)) {
        MacroTune& t = p.macro_tune[e.uid];
        if (e.index == 0) t.depth = std::clamp(e.value, kMacroMinDepth, kMacroMaxDepth);
        if (e.index == 1) t.position = std::clamp(e.value, 0.0f, 1.0f);
        if (e.index == 2) t.manual = e.value > 0.5f;
      }
      break;
    case EditKind::RouteSet: {
      int at = -1;
      for (int i = 0; i < std::min(p.route_count, kMaxRoutes) && at < 0; ++i)
        if (p.routes[i].source == e.uid && p.routes[i].target == e.index) at = i;
      if (at < 0) break;
      if (e.value > 0.5f) {
        for (int i = at; i + 1 < p.route_count; ++i) p.routes[i] = p.routes[i + 1];
        p.routes[--p.route_count] = RouteData{0, 0, 0.0f};
        break;
      }
      RouteData route = e.links.routes[0];
      route.source = e.uid;
      route.target = e.index;
      if (sanitize_route_values(route)) p.routes[at] = route;
      break;
    }
    case EditKind::Oscillator: {
      if (!has_osc(p, e.uid) || !std::isfinite(e.value)) break;
      auto& o = p.osc[e.uid];
      const bool sampler = o.kind == OscKind::Sampler;
      const int whole = static_cast<int>(std::clamp(e.value, -1000.0f, 1000.0f));
      switch (e.index) {
        case kOscParamOn: o.enabled = e.value > 0.5f; break;
        case kOscParamWave: o.wave = std::clamp(whole, 0, max_wave(o.kind)); break;
        case kOscParamHighCut: o.lowpass_hz = std::clamp(e.value, 20.0f, 20000.0f); break;
        case kOscParamBlend: o.blend = std::clamp(e.value, 0.0f, 1.0f); break;
        case kOscParamPosition: o.position = std::clamp(e.value, 0.0f, 1.0f); break;
        case kOscParamOctave: o.octave = std::clamp(e.value, -3.0f, 3.0f); break;
        case kOscParamSemitone: o.semi = std::clamp(e.value, -12.0f, 12.0f); break;
        case kOscParamFine: o.fine = std::clamp(e.value, -100.0f, 100.0f); break;
        case kOscParamPhase: o.phase_deg = std::clamp(e.value, 0.0f, 360.0f); break;
        case kOscParamLevel: o.level = std::clamp(e.value, 0.0f, 1.0f); break;
        case kOscParamRoute: if (sampler) o.sampler.route = std::clamp(whole, 0, 1); break;
        case kOscParamPitch: if (sampler) o.sampler.pitch = std::clamp(whole, 0, 1); break;
        case kOscParamRoot: if (sampler) o.sampler.root = std::clamp(whole, 0, 127); break;
        case kOscParamTrigger: if (sampler) o.sampler.trigger = std::clamp(whole, 0, 2); break;
        case kOscParamSampleEnd: if (sampler) o.sampler.end = std::clamp(e.value, 0.0f, 1.0f); break;
      }
      // A wave with no blend keeps none: the blend is forced to 0 (and its slider greyed out).
      if (!wave_uses_blend(o)) o.blend = 0.0f;
      break;
    }
    case EditKind::OscSample:
      if (has_osc(p, e.uid) && p.osc[e.uid].kind == OscKind::Sampler && std::memchr(e.sample, 0, sizeof e.sample)) {
        if (std::strcmp(p.osc[e.uid].sampler.path, e.sample) != 0) p.osc[e.uid].sampler.end = 1.0f;
        set_sample_path(p.osc[e.uid].sampler, e.sample);
      }
      break;
    case EditKind::OscAdd:
      add_oscillator(p, e.uid, static_cast<OscKind>(e.index));
      break;
    case EditKind::OscRemove:
      remove_oscillator(p, e.uid);
      break;
    case EditKind::OscGlobal:
      if (!std::isfinite(e.value)) break;
      if (e.index == 0) p.phase_sync = e.value > 0.5f;
      if (e.index == 1) p.retrigger_mode = std::clamp(static_cast<int>(e.value), 0, 2);
      break;
    case EditKind::PitchEnvOn:
      p.pitch.enabled = e.value > 0.5f;
      break;
    case EditKind::OscPlayback:
      if (has_osc(p, e.uid) && std::isfinite(e.value)) {
        if (e.index == 0) p.osc[e.uid].phase_sync = e.value > 0.5f;
        if (e.index == 1) p.osc[e.uid].retrigger_mode = std::clamp(static_cast<int>(e.value), 0, 2);
      }
      break;
    case EditKind::Insert: {
      if (static_cast<int>(e.module.type) >= kModuleTypes || e.module.uid > kMaxUid) break;
      ModuleData module = e.module;
      sanitize_module(module);
      if (insert_module(p.rack, module, e.index)) sanitize_routes(p);
      break;
    }
    case EditKind::Remove:
      remove_module(p, e.uid);
      break;
    case EditKind::Move:
      move_module(p.rack, e.uid, e.index);
      break;
    case EditKind::InitRack: {
      p.rack = init_rack();
      int n = 0;
      for (int r = 0; r < std::min(p.route_count, kMaxRoutes); ++r)
        if (target_osc(p.routes[r].target) >= 0) p.routes[n++] = p.routes[r];
      p.route_count = n;
      sanitize_routes(p);
      break;
    }
    case EditKind::ModAdd: {
      if (e.uid != free_mod_slot(p) || e.uid < 0) break;
      materialize_mods(p);
      p.mod_order[p.mod_count++] = e.uid;
      p.macro[e.uid] = e.index != 0;
      p.macro_mode[e.uid] = e.index != 0 ? 1 : 0;
      p.macro_tune[e.uid] = MacroTune{};
      p.env[e.uid] = {};
      p.env[e.uid].enabled = true;
      p.env[e.uid].beats = 1;
      p.env[e.uid].points = 2;
      p.env[e.uid].pts[0] = {0, 0, 0, dsp::kSegmentLinear};
      p.env[e.uid].pts[1] = {1, 1, 0, dsp::kSegmentLinear};
      write_env(p, e.uid, read_env(p, e.uid));  // the unused points as a loaded state has them
      break;
    }
    case EditKind::ModRemove:
    case EditKind::ModMove: {
      if (!has_mod(p, e.uid)) break;
      materialize_mods(p);
      auto* at = std::find(p.mod_order, p.mod_order + p.mod_count, e.uid);
      if (e.kind == EditKind::ModRemove) {
        std::move(at + 1, p.mod_order + p.mod_count, at);
        --p.mod_count;
        p.macro[e.uid] = false;
        p.macro_tune[e.uid] = MacroTune{};
        p.env[e.uid].enabled = false;
        sanitize_routes(p);
      } else {
        auto* to = p.mod_order + std::clamp(e.index, 0, p.mod_count - 1);
        if (to < at) std::rotate(to, at, at + 1);
        else if (to > at) std::rotate(at, at + 1, to + 1);
      }
      break;
    }
    case EditKind::MacroMode:
      if (has_mod(p, e.uid)) {
        materialize_mods(p);
        p.macro_mode[e.uid] = std::clamp(e.index, 1, 3);
        if (!p.macro[e.uid]) p.env[e.uid].loop = p.macro_mode[e.uid] == 3;
      }
      break;
    case EditKind::MacroCapture: {
      if (!has_mod(p, e.uid) || !p.macro[e.uid]) break;
      int n = 0;
      for (int i = 0; i < p.route_count; ++i)
        if (p.routes[i].source != e.uid) p.routes[n++] = p.routes[i];
      for (int i = 0; i < std::clamp(e.macro_count, 0, kMacroTargets) && n < kMaxRoutes; ++i)
        p.routes[n++] = e.macro_routes[i];
      p.route_count = n;
      sanitize_routes(p);
      break;
    }
  }
}

// Single producer (editor), single consumer (audio). Drops edits when full.
class EditQueue {
 public:
  bool push(const Edit& e) {
    const std::size_t h = head_.load(std::memory_order_relaxed);
    const std::size_t next = (h + 1) % kSize;
    if (next == tail_.load(std::memory_order_acquire)) return false;
    buf_[h] = e;
    head_.store(next, std::memory_order_release);
    return true;
  }

  template <typename F>
  void drain(F&& f) {
    std::size_t t = tail_.load(std::memory_order_relaxed);
    const std::size_t h = head_.load(std::memory_order_acquire);
    while (t != h) {
      f(buf_[t]);
      t = (t + 1) % kSize;
    }
    tail_.store(t, std::memory_order_release);
  }

 private:
  static constexpr std::size_t kSize = 512;
  std::array<Edit, kSize> buf_{};
  std::atomic<std::size_t> head_{0};
  std::atomic<std::size_t> tail_{0};
};

// A note the editor's piano plays: the synth plays it like a note from the host.
struct NoteEvent {
  int pitch = 60;
  bool on = true;
  float velocity = 0.8f;
};

// Single producer (editor), single consumer (audio). Drops notes when full.
class NoteQueue {
 public:
  bool push(const NoteEvent& e) {
    const std::size_t h = head_.load(std::memory_order_relaxed);
    const std::size_t next = (h + 1) % kSize;
    if (next == tail_.load(std::memory_order_acquire)) return false;
    buf_[h] = e;
    head_.store(next, std::memory_order_release);
    return true;
  }
  template <typename F>
  void drain(F&& f) {
    std::size_t t = tail_.load(std::memory_order_relaxed);
    const std::size_t h = head_.load(std::memory_order_acquire);
    while (t != h) {
      f(buf_[t]);
      t = (t + 1) % kSize;
    }
    tail_.store(t, std::memory_order_release);
  }

 private:
  static constexpr std::size_t kSize = 256;
  std::array<NoteEvent, kSize> buf_{};
  std::atomic<std::size_t> head_{0};
  std::atomic<std::size_t> tail_{0};
};

// ---- Host parameters ----

// Parameter ids the editor sets. They match the synth's ids.
inline constexpr int kParamPreset = 0;
inline constexpr int kParamMaster = 1;
inline constexpr int kParamSpaceAmount = 10;  // 0..100 %
inline constexpr int kParamSideLowCut = 11;   // 0..400 Hz
inline constexpr int kParamClipColour = 12;   // retired: kept so that old automation still has a target
inline constexpr int kParamShaperMix = 13;    // 0..1
// The master pitch, after every preset's path. Not a module, so it is not in the rack. Always on;
// 0 semitones is transparent. (Id 14 was its on/off switch, now gone.)
inline constexpr int kParamMasterPitch = 15;  // -24..+24 semitones, normalised over that range
inline constexpr int kParamKeyMappedPitch = 16;
inline constexpr int kParamPitchAlgorithmLegacy = 17;  // previous two-choice automation
inline constexpr int kParamPitchAlgorithm = 18;
inline constexpr int kParamMasterGrain = 19, kParamMasterPhaseLock = 20;
inline constexpr int kParamMasterTonality = 21, kParamMasterFormants = 22;
inline constexpr int kParamKeyGlide = 23;  // key tracking portamento, 0..kMaxKeyGlideMs
inline constexpr int kParamEnvelopeOverride = 24;    // 0..4 quarter-note beats
inline constexpr int kParamEnvelopeOverrideOn = 25;  // 0 or 1
inline constexpr int kParamEnvelopeOverrideRestart = 26;  // 0 or 1: a smooth fader crossing restarts oscillators
// MIDI pitch bend, mapped by the host (IMidiMapping): -2..+2 semitones, 0 at the centre. It moves
// every oscillator's pitch before the signal path and is not shown in the editor.
inline constexpr int kParamPitchBend = 27;
// Key tracking legato: 0 or 1. With it on, the key tracking glide only happens between notes that
// overlap; a note from silence starts at once and the release goes straight back to the master pitch.
inline constexpr int kParamKeyLegato = 28;
inline constexpr double kMaxKeyGlideMs = 1000.0;
inline constexpr int kMasterPitchSettings = 4;
inline constexpr int kMasterSettingIds[kMasterPitchSettings] = {
    kParamMasterGrain, kParamMasterPhaseLock, kParamMasterTonality, kParamMasterFormants};
inline constexpr float kMasterSettingDefaults[kMasterPitchSettings] = {40.0f, 1.0f, 0.0f, 0.0f};
inline constexpr double kMasterPitchRange = 24.0;  // semitones either way

// Module settings that are also host parameters. Each belongs to the first module of its type
// in the signal path.
struct HostBinding {
  int id;
  ModuleType type;
  int index;
  float max;  // the plain range is 0..max
};
inline constexpr int kHostBindings = 3;
inline constexpr HostBinding kHostBinding[kHostBindings] = {
    {kParamSpaceAmount, ModuleType::Space, kSpaceAmount, 100.0f},
    {kParamSideLowCut, ModuleType::Space, kSpaceSideLowCut, 400.0f},
    {kParamShaperMix, ModuleType::Shaper, kShaperMix, 1.0f},
};

// The binding of a module's setting, or -1.
inline int host_binding(const Rack& r, int uid, int index) {
  for (int i = 0; i < kHostBindings; ++i) {
    const ModuleData* m = first_of(r, kHostBinding[i].type);
    if (m && m->uid == uid && kHostBinding[i].index == index) return i;
  }
  return -1;
}
inline double host_normalise(int binding, float plain) {
  return std::clamp<double>(plain / kHostBinding[binding].max, 0.0, 1.0);
}
inline float host_plain(int binding, double normalised) {
  return static_cast<float>(std::clamp(normalised, 0.0, 1.0) * kHostBinding[binding].max);
}

// A loaded state, published by the host thread. The editor reads it when `generation` changes.
struct StateBlob {
  std::mutex mu;
  Patch preset{};
  Patch baseline{};
  bool has_baseline = false;
  std::atomic<unsigned> generation{0};
};

// Decimated gate telemetry. Each point covers a short interval on the audio thread.
class GateTrace {
 public:
  static constexpr int kPoints = 128;
  struct Point { int uid; float low, high, input, output, gain; };
  void push(int uid, float low, float high, float input, float output, float gain) {
    const unsigned n = written_.load(std::memory_order_relaxed);
    Slot& s = slots_[n % kPoints];
    s.uid.store(uid, std::memory_order_relaxed);
    s.low.store(low, std::memory_order_relaxed);
    s.high.store(high, std::memory_order_relaxed);
    s.input.store(input, std::memory_order_relaxed);
    s.output.store(output, std::memory_order_relaxed);
    s.gain.store(gain, std::memory_order_relaxed);
    written_.store(n + 1, std::memory_order_release);
  }
  unsigned revision() const { return written_.load(std::memory_order_acquire); }
  void latest(Point* out) const {
    const unsigned end = revision();
    const unsigned count = std::min(end, static_cast<unsigned>(kPoints));
    for (unsigned i = 0; i < kPoints; ++i) {
      if (i < kPoints - count) { out[i] = {}; continue; }
      const Slot& s = slots_[(end - kPoints + i) % kPoints];
      out[i] = {s.uid.load(std::memory_order_relaxed), s.low.load(std::memory_order_relaxed),
                s.high.load(std::memory_order_relaxed), s.input.load(std::memory_order_relaxed),
                s.output.load(std::memory_order_relaxed), s.gain.load(std::memory_order_relaxed)};
    }
  }
 private:
  struct Slot {
    std::atomic<int> uid{0};
    std::atomic<float> low{0}, high{0}, input{0}, output{0}, gain{1};
  };
  Slot slots_[kPoints];
  std::atomic<unsigned> written_{0};
};

// Written by the audio thread, read by the editor.
struct LiveState {
  std::atomic<int> preset_index{0};
  StateBlob blob;
  SampleTap output_tap;  // the synth's output (mono sum), for note detection
  struct EqTap {
    std::atomic<int> uid{0};
    SampleTap left, right;
  };
  std::unique_ptr<EqTap[]> eq_taps = std::make_unique<EqTap[]>(kMaxModules);
  GateTrace gate_trace[4];
  std::atomic<float> master_norm{0.8f};  // the Master parameter, normalised (0.8 = 0 dB)
  std::atomic<float> master_pitch_norm{0.5f};  // the master pitch, normalised over -24..+24 st
  std::atomic<float> effective_pitch_norm{0.5f};
  std::atomic<bool> key_mapped_pitch{true};
  std::atomic<bool> key_legato{false};
  std::atomic<float> key_glide_norm{0.0f};  // over 0..kMaxKeyGlideMs
  std::atomic<int> pitch_algorithm{0};
  std::array<std::atomic<float>, kMasterPitchSettings> pitch_settings{40.0f, 1.0f, 0.0f, 0.0f};
  // Envelope override: while on, every envelope's position comes from this beat (0..4).
  std::atomic<bool> envelope_override_on{false};
  std::atomic<float> envelope_override_beats{0.0f};
  std::atomic<bool> envelope_override_restart{false};
  std::array<std::atomic<float>, kModSources> env_value{};  // current envelope value, 0..1
  std::array<std::atomic<float>, kModSources> env_pos{};  // position within the envelope since the note-on, 0..1
  std::atomic<int> macro_preview{-1};  // the macro whose play button is held, or -1
  std::atomic<bool> note_held{false};             // a note is held: the envelope playheads move
  std::array<std::atomic<float>, kMaxOscs> osc_env_gain{};  // each oscillator's level envelope as a gain, 0..1
  // Negative means idle; otherwise the position in the full sample, 0..1.
  std::array<std::atomic<float>, kMaxOscs> sample_pos;
  LiveState() { for (auto& pos : sample_pos) pos.store(-1.0f, std::memory_order_relaxed); }
  // The host-parameter settings as the audio side holds them, and the module each is in (0: none).
  std::array<std::atomic<float>, kHostBindings> host_value{};
  std::array<std::atomic<int>, kHostBindings> host_uid{};
  // The keys the synth holds down, from any source (the host or the piano).
  std::array<std::atomic<bool>, 128> key_down{};
  std::atomic<int> played_note{-1};  // the note the voice is playing (the last one pressed), or -1 before any
  PreviewPlayer audio_preview;  // community previews, mixed into the output
  // -2 idle, -1 armed, 0..127 captured. Shared between GUI and audio threads.
  std::atomic<int> ideal_note_capture{-2};
  // Freezer setup: 0 idle, 2 auditioning. Mode: 0 held, 1 every beat, 2 off.
  std::atomic<int> freeze_setup{0};
  std::atomic<int> freeze_audition_mode{0}, freeze_rejected_note{-1};
  std::atomic<bool> freeze_preview_held{false};
  // The wizard's duty cycle slider, in beats: where a key pressed in the wizard is set.
  std::atomic<float> freeze_slider_beat{0.0f};
  // A coherent capture, written once per key-down by the audio thread: high 32 bits are
  // MIDI note + 1; low 32 bits are the float beat. Zero means no capture.
  std::atomic<std::uint64_t> freeze_capture{0};
  // The pitch baker's wizard: the middle key it is trying (-1 when closed), which the synth plays
  // as the block; and whether the samples are ready.
  std::atomic<int> bake_preview{-1};
  std::atomic<int> bake_preview_below{5}, bake_preview_above{5};
  std::atomic<bool> bake_ready{false};
  // Samples are being made again, and how far each key of the block is, 0..1.
  std::atomic<bool> bake_busy{false};
  std::array<std::atomic<float>, dsp::kBakeSlots> bake_progress{};
  // The host's tempo as of the last block, or 0 when it gives none. Offered as a preset's recommended tempo.
  std::atomic<float> host_bpm{0.0f};
  std::atomic<unsigned> latency_generation{0};
  // A/B: the editor asks for preset 0 (A) or 1 (B) with ab_request (-1 when none is pending); the
  // synth reports the active one in ab_active.
  std::atomic<int> ab_request{-1};
  std::atomic<int> ab_active{0};
  // A/B clone: the editor asks for a copy of preset 0 (A) or 1 (B) over the other, with ab_clone
  // (-1 when none is pending).
  std::atomic<int> ab_clone{-1};
  // A preview of the preset's sound: the audio thread plays it from each new preview_generation,
  // at preview_note and preview_bpm (the preset's own note and tempo), as the library's previews are made.
  std::atomic<int> preview_note{-1}, preview_bpm{150};
  std::atomic<unsigned> preview_generation{0};
};

inline std::uint64_t pack_freeze_capture(int note, float beat) {
  return (std::uint64_t(note + 1) << 32) | std::bit_cast<std::uint32_t>(beat);
}
inline int freeze_capture_note(std::uint64_t capture) { return static_cast<int>(capture >> 32) - 1; }
inline float freeze_capture_beat(std::uint64_t capture) { return std::bit_cast<float>(static_cast<std::uint32_t>(capture)); }

// The modulation envelopes' values for display. False when nothing is to be shown: no synth,
// or neither a note held nor a macro previewed (the same rule as for the playheads). A
// switched-off envelope reads 0; in a preview without a note, all but that macro are idle.
inline bool modulation_now(const Patch& p, const LiveState* live, float (&env)[kModSources]) {
  if (!live) return false;
  const bool held = live->note_held.load(std::memory_order_relaxed);
  const int preview = live->macro_preview.load(std::memory_order_relaxed);
  // A macro on manual moves with its position knob, with no note.
  auto manual = [&](int i) { return p.macro[i] && p.macro_tune[i].manual && p.env[i].enabled; };
  bool any_manual = false;
  for (int i = 0; i < kModSources; ++i) any_manual = any_manual || manual(i);
  if (!held && preview < 0 && !any_manual) return false;
  for (int i = 0; i < kModSources; ++i) {
    if (!held && i != preview && !manual(i)) env[i] = kModIdle;
    else env[i] = p.env[i].enabled ? live->env_value[i].load(std::memory_order_relaxed) : 0.0f;
  }
  return true;
}

// True if a route in the patch goes into this target (linked or not playing): a knob or slider
// that has one is tinted.
inline bool links_to(const Patch& p, int target) {
  if (target <= 0) return false;
  for (int r = 0; r < p.route_count; ++r)
    if (p.routes[r].target == target && p.routes[r].source >= 0 && p.routes[r].source < kModSources) return true;
  return false;
}

// True if something playing now moves this target or one of the `span` - 1 after it. Fills `env`.
inline bool moving_now(const Patch& p, const LiveState* live, int target, float (&env)[kModSources], int span = 1) {
  if (target <= 0 || !modulation_now(p, live, env)) return false;
  for (int r = 0; r < p.route_count; ++r) {
    const RouteData& route = p.routes[r];
    if (route.target >= target && route.target < target + span && route.source >= 0 && route.source < kModSources &&
        route_live(route) && p.env[route.source].enabled && env[route.source] >= 0.0f)
      return true;
  }
  return false;
}

// Hooks the editor uses to talk to the host (parameter edits) and to the synth.
struct EditorContext {
  std::shared_ptr<DiagnosticLog> diagnostics;
  EditQueue* edits = nullptr;
  NoteQueue* notes = nullptr;
  LiveState* live = nullptr;
  // Sets a parameter by id to a normalised value (the host sees it as a user edit).
  std::function<void(int param_id, double normalised)> set_param;
  std::function<void(int pitch_modules)> set_rack_latency;
  std::function<void()> notify_latency_change;
  // Loads a whole patch into the synth, as a host state load does. `base` is the factory preset
  // the patch came from. Without it the editor keeps the patch to itself.
  std::function<void(const Patch& patch, int base)> load_patch;
  std::function<void(const Patch& patch)> set_baseline;
  // Reads the files the patch's samplers name, so the synth can play them. Not for the audio
  // thread.
  std::function<void(const Patch& patch)> load_samples;
  std::function<std::shared_ptr<const dsp::BakeAudio>(const Patch&, const BakeBlock&)> bake_snapshot;
  // Render a local preset's audio sidecar without using the live synth.
  std::function<bool(const std::filesystem::path&, const Patch&, int)> render_local_preview;
  // The connection to the community service; without it the browser shows installed presets only.
  std::shared_ptr<community::Transport> community;
  std::string community_url = community::kServiceUrl;
};

}  // namespace zaagbaker::ui
