// Streaming phase-vocoder pitch shifter with spectral-peak phase locking.
#pragma once
#include <algorithm>
#include <cmath>
#include <complex>
#include <vector>

namespace zaagbaker::dsp {
class PhasePitch {
 public:
  static constexpr double pi = 3.14159265358979323846;
  void prepare(int size) {
    n_ = size; hop_ = n_ / 8; pos_ = count_ = 0;
    input_.assign(n_, 0); output_.assign(n_, 0); spec_.assign(n_, {}); shifted_.assign(n_, {});
    previous_.assign(n_ / 2 + 1, 0); phase_.assign(n_ / 2 + 1, 0);
    magnitude_.assign(n_ / 2 + 1, 0); analysis_phase_.assign(n_ / 2 + 1, 0);
    frequency_.assign(n_ / 2 + 1, 0); peaks_.assign(n_ / 2 + 1, 0);
  }
  void reset() {
    std::fill(input_.begin(), input_.end(), 0); std::fill(output_.begin(), output_.end(), 0);
    std::fill(previous_.begin(), previous_.end(), 0); std::fill(phase_.begin(), phase_.end(), 0);
    pos_ = count_ = 0;
  }
  void set_phase_lock(bool enabled) { phase_lock_ = enabled; }
  double process(double in, double semitones) {
    input_[pos_] = in;
    const double out = output_[pos_];
    output_[pos_] = 0;
    pos_ = (pos_ + 1) % n_;
    if (++count_ == hop_) { count_ = 0; frame(semitones); }
    return out;
  }
 private:
  static void fft(std::vector<std::complex<double>>& a, bool inverse) {
    const int n = static_cast<int>(a.size());
    for (int i = 1, j = 0; i < n; ++i) {
      int bit = n >> 1; for (; j & bit; bit >>= 1) j ^= bit; j ^= bit;
      if (i < j) std::swap(a[i], a[j]);
    }
    for (int len = 2; len <= n; len <<= 1) {
      const double a0 = (inverse ? 2 : -2) * pi / len;
      const std::complex<double> step(std::cos(a0), std::sin(a0));
      for (int i = 0; i < n; i += len) {
        std::complex<double> w(1, 0);
        for (int j = 0; j < len / 2; ++j) {
          const auto u = a[i+j], v = a[i+j+len/2] * w;
          a[i+j] = u+v; a[i+j+len/2] = u-v; w *= step;
        }
      }
    }
    if (inverse) for (auto& x : a) x /= n;
  }
  void frame(double semitones) {
    const int half = n_ / 2;
    const double ratio = std::pow(2.0, std::clamp(semitones, -24.0, 24.0) / 12.0);
    for (int i = 0; i < n_; ++i) {
      const double w = 0.5 - 0.5 * std::cos(2 * pi * i / n_);
      spec_[i] = input_[(pos_ + i) % n_] * w;
    }
    fft(spec_, false);
    for (int k = 0; k <= half; ++k) {
      const double a = std::arg(spec_[k]);
      const double expected = 2 * pi * k * hop_ / n_;
      const double delta = std::remainder(a - previous_[k] - expected, 2 * pi);
      previous_[k] = analysis_phase_[k] = a;
      magnitude_[k] = std::abs(spec_[k]);
      frequency_[k] = (expected + delta) * ratio;
      phase_[k] = std::remainder(phase_[k] + frequency_[k], 2 * pi);
    }
    // Assign each bin to its nearest spectral peak. Nearby bins keep their relative analysis
    // phase to the peak, preserving local waveform shape instead of drifting independently.
    int count = 0;
    for (int k = 1; k < half; ++k)
      if (magnitude_[k] > magnitude_[k-1] && magnitude_[k] >= magnitude_[k+1]) peaks_[count++] = k;
    std::fill(shifted_.begin(), shifted_.end(), std::complex<double>{});
    int nearest = 0;
    for (int k = 1; k < half; ++k) {
      while (nearest + 1 < count && std::abs(peaks_[nearest+1] - k) < std::abs(peaks_[nearest] - k)) ++nearest;
      const int peak = count ? peaks_[nearest] : k;
      const double locked = phase_lock_ ? phase_[peak] + std::remainder(analysis_phase_[k] - analysis_phase_[peak], 2*pi)
                                        : phase_[k];
      const double dest = k * ratio;
      const int j = static_cast<int>(dest);
      const auto value = std::polar(magnitude_[k], locked);
      if (j > 0 && j < half) shifted_[j] += value * (1.0 - (dest - j));
      if (j + 1 < half && j + 1 > 0) shifted_[j+1] += value * (dest - j);
    }
    for (int k = 1; k < half; ++k) shifted_[n_ - k] = std::conj(shifted_[k]);
    fft(shifted_, true);
    for (int i = 0; i < n_; ++i) {
      const double w = 0.5 - 0.5 * std::cos(2 * pi * i / n_);
      output_[(pos_ + i) % n_] += shifted_[i].real() * w / 3.0; // 8 Hann overlaps: sum(w^2)=3
    }
  }
  int n_ = 0, hop_ = 0, pos_ = 0, count_ = 0;
  bool phase_lock_ = true;
  std::vector<double> input_, output_, previous_, phase_, magnitude_, analysis_phase_, frequency_;
  std::vector<int> peaks_;
  std::vector<std::complex<double>> spec_, shifted_;
};
}
