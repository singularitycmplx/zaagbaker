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
}
