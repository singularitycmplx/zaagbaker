// Generic spectrum analyser for the editor: an audio-side tap that copies samples into a lock-free
// ring buffer, and an editor-side analyser that turns the newest block into a smoothed log-frequency
// magnitude curve. The EQ editors draw it (EqEditor::paint_spectrum in editors.cpp).
#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <complex>
#include <cstddef>
#include <vector>

namespace zaagbaker::ui {

// Audio thread writes, editor thread reads. Single producer, single consumer, no allocation.
class SampleTap {
 public:
  static constexpr std::size_t kSize = 8192;  // power of two

  // Called from the audio thread for each mono sample (the sum of both output channels).
  void push(float v) {
    const std::size_t w = write_.load(std::memory_order_relaxed);
    buf_[w & (kSize - 1)].store(v, std::memory_order_relaxed);
    write_.store(w + 1, std::memory_order_release);
  }

  // Audio thread only. Older samples are ignored until the new stream fills the ring.
  void reset() { write_.store(0, std::memory_order_release); }

  // Copies the newest `n` samples (n <= kSize) into out, oldest first.
  void latest(float* out, std::size_t n) const {
    const std::size_t w = write_.load(std::memory_order_acquire);
    const std::size_t available = std::min(n, w);
    std::fill(out, out + n - available, 0.0f);
    for (std::size_t i = 0; i < available; ++i)
      out[n - available + i] = buf_[(w - available + i) & (kSize - 1)].load(std::memory_order_relaxed);
  }

 private:
  std::array<std::atomic<float>, kSize> buf_{};
  std::atomic<std::size_t> write_{0};
};

// Turns the newest samples into a magnitude curve (dB) on a fixed log-frequency grid.
class SpectrumAnalyser {
 public:
  static constexpr int kFftSize = 4096;
  static constexpr int kBins = kFftSize / 2 + 1;
  static constexpr int kPoints = 160;  // log-spaced display points, 20 Hz .. 20 kHz

  SpectrumAnalyser() {
    for (int i = 0; i < kFftSize; ++i)
      window_[i] = 0.5 - 0.5 * std::cos(2.0 * 3.14159265358979323846 * i / (kFftSize - 1));
    for (int p = 0; p < kPoints; ++p) db_[p] = -120.0;
  }

  void reset() { db_.fill(-120.0); }

  // Reads the newest block from the tap and updates the curve. Peak-holds the falling edge a
  // little (fast attack, slow release) so the display reads like a meter, not a flicker.
  void update(const SampleTap& tap, double sample_rate, const SampleTap* right = nullptr) {
    std::array<float, kFftSize> x{};
    tap.latest(x.data(), kFftSize);
    std::vector<std::complex<double>> spec(kFftSize);
    for (int i = 0; i < kFftSize; ++i) spec[i] = {x[i] * window_[i], 0.0};
    fft(spec);
    std::vector<std::complex<double>> spec_right;
    if (right) {
      right->latest(x.data(), kFftSize);
      spec_right.resize(kFftSize);
      for (int i = 0; i < kFftSize; ++i) spec_right[i] = {x[i] * window_[i], 0.0};
      fft(spec_right);
    }
    // Power per bin, then averaged into the log-frequency points.
    const double norm = 2.0 / (0.5 * kFftSize);  // window gain and one-sided spectrum
    for (int p = 0; p < kPoints; ++p) {
      const double f0 = 20.0 * std::pow(1000.0, static_cast<double>(p) / kPoints);
      const double f1 = 20.0 * std::pow(1000.0, static_cast<double>(p + 1) / kPoints);
      const int b0 = std::max(1, static_cast<int>(std::floor(f0 * kFftSize / sample_rate)));
      const int b1 = std::min(kBins - 1, std::max(b0, static_cast<int>(std::ceil(f1 * kFftSize / sample_rate))));
      // Average the power over the bins in this slice (at least one bin, so low points still show).
      double power = 0.0;
      for (int b = b0; b <= b1; ++b)
        power += right ? 0.5 * (std::norm(spec[b]) + std::norm(spec_right[b])) : std::norm(spec[b]);
      power /= (b1 - b0 + 1);
      const double db = 10.0 * std::log10(power * norm * norm + 1e-18);
      const double prev = db_[p];
      db_[p] = db > prev ? db : prev + (db - prev) * 0.25;  // fast rise, slower fall
    }
  }

  // Display value at point p, in dB. A full-scale sine reads about -6 dB (the window's gain).
  double db(int p) const { return db_[p]; }

 public:
  // Iterative radix-2 FFT, in place. Its size must be a power of two.
  static void fft(std::vector<std::complex<double>>& a) {
    const int n = static_cast<int>(a.size());
    for (int i = 1, j = 0; i < n; ++i) {
      int bit = n >> 1;
      for (; j & bit; bit >>= 1) j ^= bit;
      j ^= bit;
      if (i < j) std::swap(a[i], a[j]);
    }
    for (int len = 2; len <= n; len <<= 1) {
      const double ang = -2.0 * 3.14159265358979323846 / len;
      const std::complex<double> wl(std::cos(ang), std::sin(ang));
      for (int i = 0; i < n; i += len) {
        std::complex<double> w(1.0, 0.0);
        for (int j = 0; j < len / 2; ++j) {
          const std::complex<double> u = a[i + j], v = a[i + j + len / 2] * w;
          a[i + j] = u + v;
          a[i + j + len / 2] = u - v;
          w *= wl;
        }
      }
    }
  }

 private:
  std::array<double, kFftSize> window_{};
  std::array<double, kPoints> db_{};
};

}  // namespace zaagbaker::ui
