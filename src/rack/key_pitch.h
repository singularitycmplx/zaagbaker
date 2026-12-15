#pragma once
#include <algorithm>
#include <cstdint>
#include <iterator>

namespace zaagbaker::rack {
// Notes used as momentary master-pitch controls. Consumed notes retain their identity until
// release even when mapping is switched off, so they never send a stray synth note-off.
class KeyPitch {
 public:
  static constexpr int low = 84, high = 108, center = 96;
  void enable(bool enabled) {
    enabled_ = enabled;
    if (!enabled) std::fill(std::begin(active_), std::end(active_), false);
  }
  bool event(int note, bool on) {
    if (note < low || note > high) return false;
    const int i = note - low;
    if (on) {
      if (!enabled_) return false;
      consumed_[i] = active_[i] = true;
      stamp_[i] = ++counter_;
      return true;
    }
    if (!consumed_[i]) return false;
    consumed_[i] = active_[i] = false;
    return true;
  }
  int current() const {
    int best = -1;
    for (int i = 0; i <= high - low; ++i)
      if (active_[i] && (best < 0 || stamp_[i] > stamp_[best])) best = i;
    return best < 0 ? -1 : best + low;
  }
  void reset() { *this = KeyPitch{}; }
 private:
  bool enabled_ = true, active_[high - low + 1] = {}, consumed_[high - low + 1] = {};
  std::uint64_t stamp_[high - low + 1] = {}, counter_ = 0;
};

// Portamento for key tracking. A change of the tracked note (pressing, changing or releasing it)
// slides to the new pitch over the glide time, linearly in semitones. Without such a change the
// pitch follows its target at once, so turning the pitch knob is not slowed down.
class PitchGlide {
 public:
  // Once per sample. `note` is KeyPitch::current(); `length` is the glide time in samples.
  // With legato, only a note that takes over from a held note glides. A note from silence, and the
  // release of the last note, moves at once (the release goes back to the master pitch).
  double next(double target, int note, double length, bool legato = false) {
    if (note != note_) {
      const bool between = note_ >= 0 && note >= 0;
      note_ = note;
      left_ = legato && !between ? 0.0 : length;
    }
    left_ = std::min(left_, length);
    if (left_ > 1.0) {
      current_ += (target - current_) / left_;
      left_ -= 1.0;
    } else {
      current_ = target;
      left_ = 0.0;
    }
    return current_;
  }
  void reset() { *this = PitchGlide{}; }
 private:
  double current_ = 0.0, left_ = 0.0;
  int note_ = -1;
};
}
