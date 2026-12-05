// Beat-position calculations shared by the envelope freezer's audition and playback.
#pragma once

#include <algorithm>
#include <cmath>

#include "rack/patch.h"
#include "rack/key_pitch.h"

namespace zaagbaker::ui {

// Reserve the pitch-control range even when its mapping is temporarily disabled: it can be
// enabled later without stealing an existing freezer assignment.
inline bool freeze_note_assignable(const Patch& patch, int note) {
  return note >= 0 && note <= 127 && note != patch.ideal_note &&
         (note < rack::KeyPitch::low || note > rack::KeyPitch::high);
}

// Only envelopes present when the position is captured determine its upper bound.
inline double freeze_max_beats(const Patch& patch) {
  double longest = 0.0;
  for (int i = 0; i < mod_count(patch); ++i) {
    const int slot = mod_slot(patch, i);
    if (slot < 0 || slot >= kModSources || patch.macro[slot]) continue;
    const double beats = patch.env[slot].beats;
    if (std::isfinite(beats)) longest = std::max(longest, beats);
  }
  return std::max(0.0, longest);
}

// In retrigger mode each new note starts at the beginning of the beat. Otherwise the
// audition is one held note, and the clock continues until the longest envelope ends.
// Held audition: the time is wrapped within the longest envelope, so the stored position is the
// actual point in the cycle the audition was at (its fraction is the duty cycle shown), rather
// than the end of the cycle, which is a whole number of beats and reads as 0%.
inline double freeze_capture_beats(const Patch& patch, double elapsed, bool retrigger) {
  if (!std::isfinite(elapsed) || elapsed < 0.0) elapsed = 0.0;
  if (retrigger) elapsed -= std::floor(elapsed);
  const double longest = freeze_max_beats(patch);
  if (longest <= 0.0) return 0.0;
  return std::fmod(elapsed, longest);
}

// A saved beat position is evaluated against each envelope's current length and mode.
inline double freeze_envelope_position(double beat, double length, int mode) {
  if (!std::isfinite(beat) || beat < 0.0) beat = 0.0;
  if (!std::isfinite(length) || length < 0.001) length = 0.001;
  if (mode == 2) beat -= std::floor(beat);
  const double progress = beat / length;
  return mode == 3 ? progress - std::floor(progress) : std::min(progress, 1.0);
}

}  // namespace zaagbaker::ui
