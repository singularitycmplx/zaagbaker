// Guesses the note that is sounding from the master output. Each note of octave 3 (MIDI 48 to 59;
// F3 is 53 in this app's naming) is scored by how much energy its harmonics carry in the newest
// block. The scores are averaged over about a second, so the peaks that keep coming back decide
// it. The note with the top score is the guess; with nothing clear playing there is none.
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <cstddef>
#include <vector>

#include "ui/spectrum.h"

namespace zaagbaker::ui {

class NoteGuess {
 public:
  static constexpr int kFirst = 48, kLast = 59;  // octave 3
  static constexpr int kFft = SampleTap::kSize;  // the newest block the tap holds (about 170 ms)
  static constexpr int kHarmonics = 8;
  static constexpr double kMaxHz = 4000.0;       // harmonics above this are not counted
  // Below this (sub, DC, rumble) nothing is used for the scale: a sub can be far louder than the
  // partials of octave 3 (which starts at 130.8 Hz), and would push them under the threshold.
  static constexpr double kBandLowHz = 100.0;
  static constexpr double kSilence = 1e-4;       // RMS below this, nothing is playing
  static constexpr double kKeep = 0.85;          // share of the old scores kept per update
  static constexpr double kMinScore = 0.3;       // a guess needs at least this much support

  NoteGuess() {
    for (int i = 0; i < kFft; ++i) window_[i] = 0.5 - 0.5 * std::cos(2.0 * 3.14159265358979323846 * i / (kFft - 1));
    scores_.fill(0.0);
  }

  // The note most like the newest block, or -1 when nothing clear is playing.
  int note() const { return note_; }
  // How sure the guess is, 0..1: how far the best note's score leads the next best, relative to it.
  double confidence() const { return confidence_; }

  // Reads the newest block from the tap and updates the guess. Call a few times a second.
  void update(const SampleTap& tap, double sample_rate) {
    std::vector<float> x(kFft);
    tap.latest(x.data(), kFft);
    double energy = 0.0;
    for (const float v : x) energy += static_cast<double>(v) * v;
    std::vector<std::complex<double>> spec(kFft);
    for (int i = 0; i < kFft; ++i) spec[i] = {x[i] * window_[i], 0.0};
    if (std::sqrt(energy / kFft) < kSilence) {
      decay();
      return;
    }
    SpectrumAnalyser::fft(spec);

    // Magnitudes, scaled so the strongest bin in the musical band is 1. Scaling by the whole
    // spectrum would let a sub or DC bin set the scale, and the notes' partials would vanish.
    const int bins = kFft / 2 + 1;
    const double bin_hz = sample_rate / kFft;
    const int band_lo = std::max(1, static_cast<int>(std::floor(kBandLowHz / bin_hz)));
    const int band_hi = std::min(bins - 1, static_cast<int>(std::ceil(kMaxHz / bin_hz)));
    std::vector<double> mag(bins, 0.0);
    double peak = 0.0;
    for (int b = band_lo; b <= band_hi; ++b) {
      mag[b] = std::abs(spec[b]);
      peak = std::max(peak, mag[b]);
    }
    if (peak <= 0.0) {
      decay();
      return;
    }
    for (double& m : mag) m = std::min(1.0, m / peak);

    for (int n = kFirst; n <= kLast; ++n) {
      const double f0 = 440.0 * std::pow(2.0, (n - 69) / 12.0);
      double frame = 0.0;
      for (int h = 1; h <= kHarmonics; ++h) {
        const double fh = h * f0;
        if (fh > kMaxHz) break;
        const int b = static_cast<int>(std::lround(fh / bin_hz));
        if (b >= 1 && b < bins) frame += mag[b] / h;  // higher partials count for less
      }
      scores_[n - kFirst] = kKeep * scores_[n - kFirst] + (1.0 - kKeep) * frame;
    }
    pick();
  }

 private:
  void decay() {
    for (double& s : scores_) s *= kKeep;
    pick();
  }

  void pick() {
    int best = 0;
    for (int i = 1; i < static_cast<int>(scores_.size()); ++i)
      if (scores_[i] > scores_[best]) best = i;
    double runner_up = 0.0;
    for (int i = 0; i < static_cast<int>(scores_.size()); ++i)
      if (i != best) runner_up = std::max(runner_up, scores_[i]);
    const double top = scores_[best];
    note_ = top >= kMinScore ? kFirst + best : -1;
    confidence_ = top > 0.0 ? std::clamp((top - runner_up) / top, 0.0, 1.0) : 0.0;
  }

  std::vector<double> window_ = std::vector<double>(kFft);
  std::array<double, kLast - kFirst + 1> scores_{};
  int note_ = -1;
  double confidence_ = 0.0;
};

}  // namespace zaagbaker::ui
