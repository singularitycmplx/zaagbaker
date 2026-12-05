// Finds the host's beats, sample by sample. Positions are in quarter notes, as the host gives
// them. A beat is the time signature's: an eighth note in 6/8, a quarter note in 4/4.
#pragma once

#include <algorithm>
#include <cmath>

namespace zaagbaker::dsp {

class BeatClock {
 public:
  void reset() { running_ = have_previous_ = false; }

  // Once per block, before its samples. `running`: the transport plays and the position is
  // known. `position` is that of the first sample, `step` the quarter notes per sample, and
  // `origin` any position that has a beat (the start of a bar).
  void begin_block(bool running, double position, double step, double beat_length, double origin) {
    running_ = running && std::isfinite(position) && step > 0.0 && beat_length > 0.0 && std::isfinite(origin);
    if (!running_) {
      have_previous_ = false;
      return;
    }
    // A position far from where the last block led is a seek or a loop: start afresh.
    if (have_previous_ && std::fabs(position - (previous_ + step_)) > std::max(kJump, 4.0 * step)) have_previous_ = false;
    position_ = position;
    step_ = step;
    length_ = beat_length;
    origin_ = origin;
  }

  // Once per sample: true on the first sample at or after a beat.
  bool next() {
    if (!running_) return false;
    const double position = position_;
    position_ += step_;
    const double beat = origin_ + std::floor((position - origin_ + kSlack) / length_) * length_;
    bool crossed;
    if (have_previous_) {
      // Passed since the sample before, and not the one just reported (a host position that
      // wavers backwards).
      crossed = beat > previous_ + kSlack && beat > last_beat_ + 0.5 * length_;
    } else {
      crossed = position - beat <= step_;  // playback starts, or jumps, onto a beat
    }
    if (crossed) last_beat_ = beat;
    else if (!have_previous_) last_beat_ = -1e300;  // what came before a jump does not count
    previous_ = position;
    have_previous_ = true;
    return crossed;
  }

  bool running() const { return running_; }

 private:
  static constexpr double kSlack = 1e-7;  // for rounding in the host's positions
  static constexpr double kJump = 0.02;   // quarter notes

  bool running_ = false, have_previous_ = false;
  double position_ = 0.0, previous_ = 0.0, step_ = 0.0, length_ = 1.0, origin_ = 0.0;
  double last_beat_ = -1e300;
};

// A note-anchored beat grid for auditioning when the host has no running position.
// The note itself is the first beat; next() reports subsequent beats only.
class NoteBeatClock {
 public:
  void reset() { phase_ = 0.0; }

  bool next(double step, double length) {
    if (!std::isfinite(step) || !std::isfinite(length) || step <= 0.0 || length <= 0.0) return false;
    const bool beat = phase_ + 1e-9 >= length;
    if (beat) phase_ = std::max(0.0, phase_ - length);
    phase_ += step;
    return beat;
  }

 private:
  double phase_ = 0.0;
};

}  // namespace zaagbaker::dsp
