#include <algorithm>
#include <cmath>
#include <cstdio>

#include "dsp.h"

// Reference responses (dB) for f = 1000 Hz, gain 12 dB, Q 2, spread 0.5, 48 kHz.
struct Point {
  double f, db;
};
static const Point kSpread8Ref[] = {{500, 5.90}, {707, 11.60}, {1000, 16.42}, {1414, 11.59}, {2000, 5.87}};
static const Point kFlat3Ref[] = {{500, 0.16}, {707, 12.00}, {1000, 12.00}, {1414, 12.00}, {2000, 0.16}};
static const Point kFlat5Ref[] = {{500, 12.00}, {707, 12.00}, {1000, 12.00}, {1414, 12.00}, {2000, 12.00}};

static bool near_all(const zaagbaker::dsp::BandDesign& d, const Point* pts, int n, double tol, const char* what) {
  using namespace zaagbaker::dsp::detail;
  for (int i = 0; i < n; ++i) {
    const double got = response_db(d.s, d.count, pts[i].f, 48000.0);
    if (std::abs(got - pts[i].db) > tol) {
      std::fprintf(stderr, "%s: %.0f Hz got %.3f dB, expected %.3f dB\n", what, pts[i].f, got, pts[i].db);
      return false;
    }
  }
  return true;
}

int main() {
  using namespace zaagbaker::dsp;
  using namespace zaagbaker::dsp::detail;
  constexpr double sr = 48000, freq = 1000, q = 2, spread = 0.5, gain = 12;

  // SPREAD BELL keeps the wide base under its seven peaks.
  const BandDesign spread8 = design_band(8, freq, gain, q, 2, spread, sr);
  if (spread8.count != 8) return 1;
  if (!near_all(spread8, kSpread8Ref, 5, 0.05, "spread bell")) return 2;

  // MULTI PEAK: three peaks, nothing underneath.
  const BandDesign flat3 = design_band(6, freq, gain, q, 2, spread, sr, 3);
  if (flat3.count != 3) return 3;
  if (!near_all(flat3, kFlat3Ref, 5, 0.05, "multi peak")) return 4;

  // MULTI PEAK with five peaks.
  const BandDesign flat5 = design_band(6, freq, gain, q, 2, spread, sr, 5);
  if (flat5.count != 5) return 5;
  if (!near_all(flat5, kFlat5Ref, 5, 0.05, "five peaks")) return 6;

  // Off-peak, the five-peak design stays close to zero between the peaks.
  if (std::abs(response_db(flat5.s, flat5.count, 1189, sr) - 1.05) > 0.05) return 7;

  // Every spacing and direction still makes five peaks, and they are not the same shape.
  const BandDesign exp = design_band(6, freq, gain, q, 2, spread, sr, 5, kSpreadModeExponential, kSpreadDirCentered);
  const BandDesign log = design_band(6, freq, gain, q, 2, spread, sr, 5, kSpreadModeLogarithmic, kSpreadDirCentered);
  const BandDesign up = design_band(6, freq, gain, q, 2, spread, sr, 5, kSpreadModeLinear, kSpreadDirUp);
  const BandDesign down = design_band(6, freq, gain, q, 2, spread, sr, 5, kSpreadModeLinear, kSpreadDirDown);
  if (exp.count != 5 || log.count != 5 || up.count != 5 || down.count != 5) return 8;
  auto at = [&](const BandDesign& d, double f) { return response_db(d.s, d.count, f, sr); };
  if (std::abs(at(exp, 600) - at(log, 600)) < 0.1) return 9;
  if (std::abs(at(up, 707) - at(down, 707)) < 0.1) return 10;
  if (std::abs(at(up, freq) - gain) > 0.1 || std::abs(at(down, freq) - gain) > 0.1) return 11;
  if (at(up, 707) >= at(up, 1414) || at(down, 707) <= at(down, 1414)) return 12;

  // Every peak reaches the same height, whichever mode and direction spaces them.
  constexpr int kPeaks = 5;
  constexpr double kSpan = kPeaks - 1;
  for (int mode = 0; mode < kSpreadModeCount; ++mode) {
    for (int dir = 0; dir < kSpreadDirCount; ++dir) {
      const BandDesign d = design_band(6, freq, gain, q, 2, spread, sr, kPeaks, mode, dir);
      const double reach = dir == kSpreadDirCentered ? kSpan * 0.5 : kSpan;
      for (int i = 0; i < kPeaks; ++i) {
        const double octaves = multi_peak_shape(multi_peak_slot(i, kPeaks, dir), mode) * reach * spread;
        const double pk = std::clamp(freq * std::exp2(octaves), 20.0, 0.475 * sr);
        if (std::abs(at(d, pk) - gain) > 0.05) {
          std::fprintf(stderr, "mode %d dir %d peak %d at %.0f Hz: %.3f dB\n", mode, dir, i, pk, at(d, pk));
          return 13;
        }
      }
    }
  }

  return 0;
}
