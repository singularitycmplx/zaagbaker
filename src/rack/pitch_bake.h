// The pitch baker's keys, and the patch each of their samples is rendered from.
//
// A block is an anchor key with some keys below it and some above. Each key's sample is the ideal
// note's sound resampled by its distance from the anchor, so it is rendered at the ideal note,
// through the path, and then pitched. Resampling by `ratio` also divides every duration by it, so
// the render runs at tempo / ratio with its millisecond timings multiplied by ratio.
#pragma once

#include <cmath>

#include "dsp/bake_player.h"
#include "rack/key_pitch.h"
#include "rack/patch.h"

namespace zaagbaker::ui {

inline constexpr int kBakeBeats = 4;          // the last of them repeats while a key stays down
inline constexpr int kBakeMaxReach = dsp::kBakeMaxReach;  // keys either side of the anchor
inline constexpr int kBakeDefaultReach = 5;   // keys either side, to begin with
inline constexpr int kBakeDefaultOffset = 12; // an octave above the ideal note, to begin with
inline constexpr int kBakeOffsetMin = -24, kBakeOffsetMax = 24;  // the anchor, from the ideal note

struct BakeBlock {
  int anchor = -1;  // -1: none
  int below = kBakeDefaultReach, above = kBakeDefaultReach;
  int lo() const { return anchor - below; }
  int hi() const { return anchor + above; }
  int count() const { return below + above + 1; }
  bool has(int key) const { return anchor >= 0 && key >= lo() && key <= hi(); }
  bool operator==(const BakeBlock&) const = default;
};

inline BakeBlock block_of(const Patch& p) { return {p.bake_note, p.bake_below, p.bake_above}; }

// Why the keys cannot be baked from this preset, or null when they can. A block may not cover the
// ideal note (which must always be playable), the freezer's key, or the pitch keys.
inline const char* bake_block_problem(const Patch& p, const BakeBlock& b) {
  if (p.ideal_note < 0) return "Set an ideal note first.";
  if (b.anchor < 0 || b.anchor > 127) return "Choose a key.";
  if (b.below < 0 || b.below > kBakeMaxReach || b.above < 0 || b.above > kBakeMaxReach) return "Too many keys.";
  if (b.lo() < 0 || b.hi() > 127) return "The keys run off the keyboard.";
  if (b.has(p.ideal_note)) return "The keys cover the ideal note.";
  for (const FreezeKey& k : p.freezes)
    if (k.note >= 0 && b.has(k.note)) return "The keys cover a freezer key.";
  if (b.lo() <= rack::KeyPitch::high && b.hi() >= rack::KeyPitch::low) return "The keys cover the pitch keys.";
  return nullptr;
}

// The keys for a preset that has none: an octave above the ideal note, or the nearest place that
// fits. Its anchor is -1 when there is none.
inline BakeBlock default_bake_block(const Patch& p) {
  BakeBlock fallback;
  fallback.below = fallback.above = kBakeDefaultReach;
  for (int d = 0; d <= kBakeOffsetMax - kBakeOffsetMin; ++d)
    for (int sign : {1, -1}) {
      const int offset = kBakeDefaultOffset + sign * d;
      if (offset < kBakeOffsetMin || offset > kBakeOffsetMax) continue;
      BakeBlock b = fallback;
      b.anchor = p.ideal_note + offset;
      if (!bake_block_problem(p, b)) return b;
    }
  return fallback;
}

// Whether every key of the block has its sample.
inline bool bake_covers(const dsp::BakeAudio* audio, const BakeBlock& b) {
  if (!audio || b.anchor < 0 || b.below < 0 || b.below > kBakeMaxReach || b.above < 0 || b.above > kBakeMaxReach)
    return false;
  for (int s = kBakeMaxReach - b.below; s <= kBakeMaxReach + b.above; ++s)
    if (!audio->keys[static_cast<std::size_t>(s)]) return false;
  return true;
}

inline double bake_ratio(int semitones) { return std::pow(2.0, semitones / 12.0); }

// What the samples are made from: the sound, without the key assignments or the keys.
inline Patch bake_source(const Patch& p) {
  Patch out = p;
  for (auto& k : out.freezes) k = FreezeKey{};
  out.bake_note = -1;
  out.bake_below = out.bake_above = kBakeDefaultReach;
  return out;
}

// The patch to render for the key `semitones` from the anchor. Timings are scaled; pitches and
// tone (filter frequencies, flanger, delay and grain times) go up and down with the sample.
inline Patch bake_render_patch(const Patch& p, int semitones) {
  Patch out = bake_source(p);
  const float ratio = static_cast<float>(bake_ratio(semitones));
  for (Oscillator& o : out.osc) {
    o.attack_ms *= ratio;
    o.hold_ms *= ratio;
    o.decay_ms *= ratio;
    o.release_ms *= ratio;
    // A sample that does not follow the keyboard keeps its own pitch and speed.
    if (o.kind == OscKind::Sampler && o.sampler.pitch == static_cast<int>(SamplePitch::Original))
      o.semi -= static_cast<float>(semitones);
  }
  out.pitch.attack_ms *= ratio;
  out.pitch.decay_ms *= ratio;
  out.pitch.release_ms *= ratio;
  for (int i = 0; i < out.rack.count; ++i) {
    ModuleData& m = out.rack.modules[i];
    if (m.type == ModuleType::Gate)
      for (int param = 1; param <= 3; ++param) m.p[param] *= ratio;  // attack, hold, release
    if (m.type == ModuleType::Space) m.p[4] *= ratio;                // pre-delay
  }
  return out;
}

}  // namespace zaagbaker::ui
