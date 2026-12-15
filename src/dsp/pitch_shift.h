// A granular pitch shifter for one channel.
//
// The input goes into a delay line. Two read heads, half a grain apart, read it back. A head's
// delay sweeps across one grain, so the head moves through the line at the pitch ratio. A Hann
// window on each head hides the place where its sweep wraps (its window is zero there), and the
// two windows sum to one. Latency is a few milliseconds up to one grain.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <vector>

namespace zaagbaker::dsp {

class PitchShifter {
 public:
  static constexpr double kMaxGrainMs = 100.0;
  static constexpr double kMinDelay = 2.0;  // samples; the heads never read the newest sample

  // Sizes the delay line for a sample rate. Not for the audio thread.
  void prepare(double sr) {
    sr_ = sr;
    std::size_t n = 1;
    const auto need = static_cast<std::size_t>(std::ceil(sr * kMaxGrainMs * 0.001)) + 64;
    while (n < need) n <<= 1;
    line_.assign(n, 0.0);
    mask_ = n - 1;
    smooth_ = 1.0 - std::exp(-1.0 / (0.02 * sr));  // the shift and grain follow in 20 ms
    reset();
  }

  void reset() {
    std::fill(line_.begin(), line_.end(), 0.0);
    write_ = 0;
    phase_ = 0.0;
    ratio_ = -1.0;  // set from the first call
    grain_ = 0.0;
    unity_ = -1.0;
  }

  // Jumps to a new shift at once, without the usual smoothing. Used when key tracking changes
  // with no glide: the note itself is discrete, so the pitch must be too.
  void snap(double semitones) {
    const double clamped = std::clamp(semitones, -48.0, 48.0);
    ratio_ = std::pow(2.0, clamped / 12.0);
    unity_ = clamped == 0.0 ? 1.0 : 0.0;
  }

  // The delay in whole samples that the output has at unity (0 semitones) for a grain.
  // Reported as the plugin's latency, so the host can compensate for it.
  static int latency_samples(double grain_ms, double sr) {
    return static_cast<int>(std::ceil(kMinDelay + 0.5 * std::clamp(grain_ms, 1.0, kMaxGrainMs) * sr * 0.001));
  }

  // One sample. `semitones` is the shift, `grain_ms` the grain length and `mix` 0..1 (0 gives
  // the input, delayed like the wet path). At 0 semitones the output is the input, delayed by
  // latency_samples() and otherwise untouched.
  double process(double x, double semitones, double grain_ms, double mix) {
    if (line_.empty()) return x;
    const double clamped = std::clamp(semitones, -48.0, 48.0);
    const double target_ratio = std::pow(2.0, clamped / 12.0);
    const double target_grain = std::clamp(grain_ms, 1.0, kMaxGrainMs) * sr_ * 0.001;
    if (ratio_ < 0.0) {
      ratio_ = target_ratio;
      grain_ = target_grain;
      unity_ = clamped == 0.0 ? 1.0 : 0.0;
    }
    ratio_ += smooth_ * (target_ratio - ratio_);
    grain_ += smooth_ * (target_grain - grain_);
    const double unity_target = clamped == 0.0 ? 1.0 : 0.0;
    unity_ += smooth_ * (unity_target - unity_);
    if (std::fabs(unity_target - unity_) < 1e-9) unity_ = unity_target;

    // Unity: the exact, whole-sample delayed input. Elsewhere the two heads.
    double out = 0.0;
    if (unity_ > 0.0) {
      const double delayed = read(static_cast<double>(latency_samples(grain_ms, sr_)));
      out += unity_ * delayed;
    }
    if (unity_ < 1.0) {
      const double second = wrap(phase_ + 0.5);
      const double wet = window(phase_) * read(kMinDelay + grain_ * phase_) +
                         window(second) * read(kMinDelay + grain_ * second);
      const double dry = read(kMinDelay + 0.5 * grain_);
      out += (1.0 - unity_) * ((1.0 - mix) * dry + mix * wet);
    }

    line_[write_] = x;
    write_ = (write_ + 1) & mask_;
    // The read speed relative to the write speed is the ratio, so the delay changes by (1 - ratio)
    // per sample, which is (1 - ratio) / grain of a grain per sample.
    phase_ = wrap(phase_ + (1.0 - ratio_) / grain_);
    return out;
  }

 private:
  static double wrap(double p) { return p - std::floor(p); }
  static double window(double p) { return 0.5 - 0.5 * std::cos(2.0 * 3.14159265358979323846 * p); }

  // The delay line at a fractional delay, linearly interpolated (exact at a whole delay).
  double read(double delay) const {
    const double at = static_cast<double>(write_) - delay;
    const double base = std::floor(at);
    const auto i = static_cast<long long>(base);
    const std::size_t a = static_cast<std::size_t>(i) & mask_;
    const std::size_t b = (a + 1) & mask_;
    const double frac = at - base;
    return line_[a] + (line_[b] - line_[a]) * frac;
  }

  std::vector<double> line_;
  std::size_t mask_ = 0, write_ = 0;
  double sr_ = 48000.0, smooth_ = 0.0;
  double phase_ = 0.0;  // 0..1: where the first head is in its sweep
  double ratio_ = -1.0, grain_ = 0.0;
  double unity_ = -1.0;  // 1 at 0 semitones, 0 when shifting; eases between them
};

}  // namespace zaagbaker::dsp
