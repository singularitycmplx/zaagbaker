// The oscillators of a patch. Each has a slot, which is its identity: modulation routes and the
// synth's per-oscillator state refer to the slot, so adding or deleting one leaves the others
// alone. The order they are shown (and saved) in is kept apart from the slots.
#pragma once

#include <algorithm>
#include <cstring>

#include "preset_types.h"
#include "rack/ops.h"

namespace zaagbaker::ui {

// What an oscillator is. The values are saved: add new kinds at the end.
enum class OscKind : int { Empty, Sub, Blend, Wavetable, Sampler };
inline constexpr int kOscKinds = 5;

inline bool is_synth_kind(OscKind k) { return k == OscKind::Sub || k == OscKind::Blend || k == OscKind::Wavetable; }

// ---- Sampler settings. The enum values are saved. ----

enum class SampleRoute : int { Chain, Master };  // into the signal path, or around it to the output
enum class SamplePitch : int { Original, Keytracked };
enum class SampleTrigger : int { Note, NoteAndBeat, Beat };

inline constexpr int kSamplePathBytes = 256;  // with the terminating zero

struct SamplerData {
  int route = 0;    // SampleRoute
  int pitch = 0;    // SamplePitch
  int root = 60;    // the MIDI note the file was recorded at (keytracked)
  int trigger = 0;  // SampleTrigger
  float end = 1.0f; // fraction of the file played
  // The file, relative to the sample folder, with '/' between folders. Empty: none chosen.
  char path[kSamplePathBytes] = {};
};

struct Oscillator : OscData {
  OscKind kind = OscKind::Empty;  // Empty: the slot is free
  bool pitch_env = true;         // the preset's pitch envelope moves it
  bool phase_sync = false;
  int retrigger_mode = 0;
  SamplerData sampler;
};

// Sets a sample path. A path that does not fit is refused (the old one stays).
inline bool set_sample_path(SamplerData& s, const char* path) {
  const std::size_t n = path ? std::strlen(path) : 0;
  if (n >= kSamplePathBytes) return false;
  char next[kSamplePathBytes] = {};
  if (n) std::memcpy(next, path, n);
  std::memcpy(s.path, next, sizeof next);
  return true;
}

inline int max_wave(OscKind k) { return k == OscKind::Wavetable ? 11 : 7; }

// A newly added oscillator of a kind.
inline Oscillator default_oscillator(OscKind kind) {
  Oscillator o{};
  o.kind = kind;
  o.enabled = true;
  o.wave = kind == OscKind::Blend ? 2 : 0;
  o.level = kind == OscKind::Sampler ? 1.0f : 0.5f;
  o.lowpass_hz = 20000.0f;
  o.attack_ms = 10.0f;
  o.decay_ms = 350.0f;
  o.sustain = 0.7f;
  o.release_ms = 450.0f;
  o.beats = 1.0f;
  return o;
}

// Brings settings from outside (a saved state, an edit) into range.
inline void sanitize_oscillator(Oscillator& o, int slot) {
  o.retrigger_mode = std::clamp(o.retrigger_mode, 0, 2);
  o.wave = std::clamp(o.wave, 0, max_wave(o.kind));
  o.lowpass_hz = std::clamp(finite_or(o.lowpass_hz, 20000.0f), 20.0f, 20000.0f);
  o.blend = std::clamp(finite_or(o.blend, 0.0f), 0.0f, 1.0f);
  o.position = std::clamp(finite_or(o.position, 0.0f), 0.0f, 1.0f);
  o.octave = std::clamp(finite_or(o.octave, 0.0f), -3.0f, 3.0f);
  o.semi = std::clamp(finite_or(o.semi, 0.0f), -12.0f, 12.0f);
  o.fine = std::clamp(finite_or(o.fine, 0.0f), -100.0f, 100.0f);
  o.phase_deg = std::clamp(finite_or(o.phase_deg, 0.0f), 0.0f, 360.0f);
  o.level = std::clamp(finite_or(o.level, 0.0f), 0.0f, 1.0f);
  o.attack_ms = std::clamp(finite_or(o.attack_ms, 10.0f), 0.0f, 60000.0f);
  o.hold_ms = std::clamp(finite_or(o.hold_ms, 0.0f), 0.0f, 60000.0f);
  o.decay_ms = std::clamp(finite_or(o.decay_ms, 350.0f), 0.0f, 60000.0f);
  o.sustain = std::clamp(finite_or(o.sustain, 0.7f), 0.0f, 1.0f);
  o.release_ms = std::clamp(finite_or(o.release_ms, 450.0f), 0.0f, 60000.0f);
  // ADSR settings stand in the place of an oscillator's own envelope: only the first slots have one.
  if (slot >= kOscEnvs || o.kind == OscKind::Sampler) o.legacy_adsr = false;
  o.sampler.route = std::clamp(o.sampler.route, 0, 1);
  o.sampler.pitch = std::clamp(o.sampler.pitch, 0, 1);
  o.sampler.root = std::clamp(o.sampler.root, 0, 127);
  o.sampler.trigger = std::clamp(o.sampler.trigger, 0, 2);
  o.sampler.end = std::clamp(finite_or(o.sampler.end, 1.0f), 0.0f, 1.0f);
  o.sampler.path[kSamplePathBytes - 1] = 0;
}

}  // namespace zaagbaker::ui
