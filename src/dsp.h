// DSP building blocks for the ZAAGBAKER engine.
//
// DSP building blocks for the synthesis engine; no plug-in SDK dependency.

#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <complex>
#include <vector>

#include "preset_types.h"
#include "wavetables.h"

namespace zaagbaker::dsp {

constexpr double kTwoPi = 6.28318530717958647692;

inline double db_to_lin(double db) { return std::pow(10.0, db / 20.0); }

// ---------------------------------------------------------------------------
// Shape envelopes (y = 0..1 against x = 0..1) with a type and a curve per segment.
// For a segment from point a to point b, t is the progress between them, c = a.curve
// clamped to +-1, and y = a.y + (b.y - a.y) * t', clamped to 0..1. a.type picks t':
//
//   kSegmentCurve (0), the curve every factory preset uses:
//     c < 0: t' = t - ((1 - (1 - t)^4) - t) * c      (fast start)
//     c > 0: t' = t + (t^4 - t) * c                  (slow start)
//
// Additional stages used by this plugin:
//   kSegmentLinear: t' = t
//   kSegmentSCurve: a blend by |c| from t towards smoothstep (c > 0: eases both ends) or
//                   towards its inverse (c < 0: steep at both ends)
//   kSegmentHold:   holds a.y, jumps to b.y at the end
//   kSegmentStairs: stair_count(c) flat steps from a.y to b.y
// ---------------------------------------------------------------------------
enum SegmentType : int { kSegmentCurve, kSegmentLinear, kSegmentSCurve, kSegmentHold, kSegmentStairs, kSegmentTypes };

// 2..16 steps for a curve value of -1..1, and the curve value for a step count.
inline int stair_count(double c) { return 2 + static_cast<int>(std::lround((std::clamp(c, -1.0, 1.0) + 1.0) * 7.0)); }
inline float stair_curve(int steps) { return static_cast<float>((std::clamp(steps, 2, 16) - 2) / 7.0 - 1.0); }

inline double segment_shape(int type, double t, double c) {
  c = std::clamp(c, -1.0, 1.0);
  switch (type) {
    case kSegmentLinear: break;
    case kSegmentSCurve: {
      const double target = c >= 0.0 ? t * t * (3.0 - 2.0 * t)
                                     : 0.5 - std::sin(std::asin(std::clamp(1.0 - 2.0 * t, -1.0, 1.0)) / 3.0);
      t += (target - t) * std::fabs(c);
      break;
    }
    case kSegmentHold: return t >= 1.0 ? 1.0 : 0.0;
    case kSegmentStairs: {
      const int n = stair_count(c);
      return std::min(std::floor(t * n), n - 1.0) / (n - 1.0);
    }
    default:
      if (c < 0.0) {
        t = t - ((1.0 - std::pow(1.0 - t, 4.0)) - t) * c;
      } else if (c > 0.0) {
        t = t + (std::pow(t, 4.0) - t) * c;
      }
      break;
  }
  return t;
}

inline double shape_eval(const ShapePt* pts, int n, double x) {
  if (n <= 0) return 0.0;
  x = std::clamp(x, 0.0, 1.0);
  if (x <= pts[0].x) return std::clamp(static_cast<double>(pts[0].y), 0.0, 1.0);
  for (int j = 1; j < n; ++j) {
    if (x <= pts[j].x) {
      const ShapePt& a = pts[j - 1];
      const ShapePt& b = pts[j];
      const double den = std::max(static_cast<double>(b.x - a.x), 1e-7);
      const double t = segment_shape(a.type, std::clamp((x - a.x) / den, 0.0, 1.0), a.curve);
      return std::clamp(a.y + (b.y - a.y) * t, 0.0, 1.0);
    }
  }
  return std::clamp(static_cast<double>(pts[n - 1].y), 0.0, 1.0);
}

// ---------------------------------------------------------------------------
// Saturator. Two instances run in the chain: mode 0 (tanh) driven by dist.clip and
// mode 1 (atan) driven by dist.tube.
//
//   amount a = clamp(drive * 0.01, 0, 1), smoothed with a 4 ms one-pole
//   gain   g = 2^(6a) in tanh mode, 2^(4a) in atan mode
//   4x oversampled (linear interpolation), then per sub-sample:
//     tanh mode: v = tanh(hp * g + 0.18) - tanh(0.18)   (hp: 120 Hz one-pole high-pass)
//     atan mode: v = atan(u * g * pi/2) * 2/pi          (u: the interpolated input)
//   two cascaded one-pole low-passes, then an 18 Hz DC blocker on the result
//   output = (1 - a) * dry + a * wet                    (the amount is also the mix)
//   Input is clamped to +-64. If a is 0 and fully smoothed down, it is bypassed.
// ---------------------------------------------------------------------------
struct Saturator {
  static double drive_gain(int mode, double amount) { return std::exp2((mode == 0 ? 6.0 : 4.0) * amount); }
  static double shape(int mode, double x, double gain) {
    constexpr double kBias = 0.18;
    if (mode == 0) return std::tanh(x * gain + kBias) - std::tanh(kBias);
    return std::atan(x * gain * 1.5707963267948966) * 0.6366197723675814;
  }

  int mode = 0;
  double c_smooth = 0.0, c_hp = 0.0, c_lp = 0.0, c_dc = 0.0;
  double smoothed = 0.0, cached_amount = -1.0, gain = 1.0;
  double x_prev = 0.0, hp_y = 0.0, u_prev = 0.0, lp1 = 0.0, lp2 = 0.0, dc_y = 0.0, lp2_prev = 0.0;

  void prepare(double sr_in) {
    const double sr = std::max(1000.0, sr_in);
    c_smooth = 1.0 - std::exp(-1.0 / (sr * 0.004));
    c_hp = std::exp(-kTwoPi * 120.0 / (4.0 * sr));
    c_lp = 1.0 - std::exp(-kTwoPi * std::min(0.2 * sr, 6500.0) / (4.0 * sr));
    c_dc = std::exp(-kTwoPi * 18.0 / sr);
    reset();
  }

  void reset() {
    smoothed = 0.0;
    cached_amount = -1.0;
    x_prev = hp_y = u_prev = lp1 = lp2 = dc_y = lp2_prev = 0.0;
  }

  double process(double dry, double drive) {
    const double target = std::clamp(drive * 0.01, 0.0, 1.0);
    if (target == 0.0 && smoothed < 1e-7) {
      reset();
      return dry;
    }
    smoothed += (target - smoothed) * c_smooth;
    if (smoothed != cached_amount) {
      cached_amount = smoothed;
      gain = drive_gain(mode, smoothed);
    }
    const double x = std::clamp(dry, -64.0, 64.0);
    for (int k = 1; k <= 4; ++k) {
      const double u = x_prev + (k * 0.25) * (x - x_prev);
      hp_y = (hp_y + u - u_prev) * c_hp;
      u_prev = u;
      const double v = shape(mode, mode == 0 ? hp_y : u, gain);
      lp1 += (v - lp1) * c_lp;
      lp2 += (lp1 - lp2) * c_lp;
    }
    x_prev = x;
    dc_y = c_dc * dc_y + (lp2 - lp2_prev);
    lp2_prev = lp2;
    if (smoothed < 1e-7) return dry;
    return (1.0 - smoothed) * dry + smoothed * dc_y;
  }
};

// ---------------------------------------------------------------------------
// Final clipper.
//   x *= 10^(drive_db / 20)          drive clamped to 0..40 dB
//   knee k = 10^(-6 / 20); above k:  m = k + (1 - exp(-0.956 t)) (1 - k) / 0.956,
//                                    t = (|x| - k) / (1 - k)
//   then a hard clamp at the ceiling (10^(ceiling_db / 20), ceiling clamped -12..0 dB).
// The clipper also has an optional wavefolder and a bypass crossfade; the fold flag
// is off by default and no factory preset turns it on.
// ---------------------------------------------------------------------------
struct FinalClipper {
  // knee_db: the knee threshold (-60..0 dB). A file without a kneeThreshold attribute loads it as
  // 0 dB (a hard clip); newer files store -6 or 0.
  static double process(double x, double drive_db, double ceiling_db, double knee_db = -6.0) {
    const double g = db_to_lin(std::clamp(drive_db, 0.0, 40.0));
    const double c = db_to_lin(std::clamp(ceiling_db, -12.0, 0.0));
    const double k = db_to_lin(std::clamp(knee_db, -60.0, 0.0));
    const double xd = x * g;
    double m = std::fabs(xd);
    if (m > k) {
      const double t = (m - k) / (1.0 - k);
      m = k + (-std::expm1(-0.956 * t)) * (1.0 - k) / 0.956;
    }
    m = std::min(m, c);
    return std::copysign(m, xd);
  }
};

// ---------------------------------------------------------------------------
// Colour block stages.
//
// After saturator 1 the signal crossfades between the dry signal and one of several
// alternative stages, chosen by a mode:
//   phaser enabled           -> phaser (ColourPhaser)
//   else dist.mode > 0.5     -> feedback delay (DelayStage, with colour.delay / feedback)
//   else character < 0.5     -> off (dry)
//   else int(character) + 1  -> 2: hard clip (ColourClip), 3: not modelled
// The drive argument is the same value as saturator 1's (dist.clip plus modulation).
// ---------------------------------------------------------------------------

// Mode 2: a drive-controlled hard clip. s follows a = clamp(drive / 100, 0, 1) with a
// 4 ms one-pole; gain = 2^(8 s); y = x + s * (clip(x * gain / (1 - 0.75 s)) - x).
struct ColourClip {
  static double drive_gain(double amount) { return std::exp2(amount * 8.0); }
  static double transfer(double x, double amount, double gain) {
    const double v = std::clamp(x * gain / (1.0 - amount * 0.75), -1.0, 1.0);
    return x + amount * (v - x);
  }

  double c = 1.0, s = 0.0, cached = -1.0, gain = 1.0;
  void prepare(double sr) {
    c = 1.0 - std::exp(-1.0 / (std::max(1000.0, sr) * 0.004));
    s = 0.0;
    cached = -1.0;
    gain = 1.0;
  }
  void reset() { s = 0.0; cached = -1.0; }
  double process(double x, double drive) {
    const double a = std::clamp(drive * 0.01, 0.0, 1.0);
    s += (a - s) * c;
    if (s < 1e-7 && a == 0.0) s = 0.0;
    if (s != cached) {
      cached = s;
      gain = drive_gain(s);
    }
    if (s == 0.0) return x;
    return transfer(x, s, gain);
  }
};

// Phaser: six first-order all-passes with feedback. The all-pass frequency is
// min(0.4 sr, 80 * 100^depth) Hz with depth = clamp(depth / 100, 0, 1); feedback is
// clamp(feedback * 0.0095, 0, 0.95); mix = clamp(drive / 100, 0, 1); all smoothed with
// a 15 ms one-pole. Output: x + 0.5 * mix * (allpass_out - x).
struct ColourPhaser {
  double sr = 48000.0, c = 0.0, mix = 0.0, a = 0.0, fb = 0.0, last = 0.0;
  double st[6] = {};
  void prepare(double sr_in) {
    sr = std::max(1000.0, sr_in);
    c = 1.0 - std::exp(-1.0 / (sr * 0.015));
    reset();
  }
  void reset() {
    mix = a = fb = last = 0.0;
    for (double& v : st) v = 0.0;
  }
  double process(double x, double drive, double depth, double feedback) {
    const double target_mix = std::clamp(drive * 0.01, 0.0, 1.0);
    const double d = std::clamp(depth * 0.01, 0.0, 1.0);
    const double f = std::min(sr * 0.4, 80.0 * std::pow(100.0, d));
    const double t = std::tan(3.14159265358979323846 * f / sr);
    const double target_a = (1.0 - t) / (1.0 + t);
    const double target_fb = std::clamp(feedback * 0.0095, 0.0, 0.95);
    mix += (target_mix - mix) * c;
    a += (target_a - a) * c;
    fb += (target_fb - fb) * c;
    double u = (1.0 - fb) * x + fb * last;
    for (double& state : st) {
      const double v = state - a * u;
      state = v * a + u;
      u = v;
    }
    last = u;
    return x + 0.5 * mix * (u - x);
  }
};

// Feedback delay used for the dist.mode variant and for the FX2 flanger: a ring buffer
// with linear interpolation. wet = clamp(param, 0, 100) / 100, delay in ms = clamp(param,
// 0.2, 8), feedback = clamp(param, -0.95, 0.95), each smoothed with a 15 ms one-pole.
// out = (1 - 0.5 wet) x + 0.225 wet * delayed; the buffer holds x + delayed * feedback.
struct DelayStage {
  static constexpr int kMax = 4096;
  double sr = 48000.0, c = 0.0, wet = 0.0, delay_ms = 0.0, fb = 0.0;
  int n = 600, w = 0;
  std::array<double, kMax> buf{};
  void prepare(double sr_in) {
    sr = std::max(1000.0, sr_in);
    c = 1.0 - std::exp(-1.0 / (sr * 0.015));
    n = std::clamp(static_cast<int>(sr * 0.0125) + 8, 16, kMax);
    reset();
  }
  void reset() {
    wet = delay_ms = fb = 0.0;
    w = 0;
    buf.fill(0.0);
  }
  double process(double x, double wet_param, double delay_param, double fb_param) {
    wet += (std::clamp(wet_param, 0.0, 100.0) * 0.01 - wet) * c;
    delay_ms += (std::clamp(delay_param, 0.2, 8.0) - delay_ms) * c;
    fb += (std::clamp(fb_param, -0.95, 0.95) - fb) * c;
    double pos = w - delay_ms * 0.001 * sr;
    while (pos < 0.0) pos += n;
    const int i0 = static_cast<int>(pos) % n;
    const int i1 = (i0 + 1) % n;
    const double frac = pos - std::floor(pos);
    const double delayed = buf[i0] + (buf[i1] - buf[i0]) * frac;
    buf[w] = x + delayed * fb;
    w = (w + 1) % n;
    return (1.0 - 0.5 * wet) * x + 0.225 * wet * delayed;
  }
};

// ---------------------------------------------------------------------------
// EQ band designs. Each returns a cascade of biquads (coefficients normalised with
// a0 = 1).
//
//  type 0  low cut: Butterworth of order 2L (RBJ sections), the highest-Q section
//          scaled by q / 0.7071 (resonance). L = {2, 3, 4, 8} for slope 1..4.
//  type 1  low shelf   (RBJ)          type 3  notch (RBJ)       type 4  high shelf (RBJ)
//  type 2  bell: Orfanidis-style Butterworth parametric EQ of L sections; the peak
//          gain at the centre equals the gain exactly and DC / Nyquist are unity.
//  type 5  high cut, same structure as type 0.
//  type 6  MULTI PEAK: RBJ bells (Q = 8 q) fanned out around f, or above / below it, with a
//          configurable count and spacing; the centre gain is solved so the peaks reach the gain.
//  type 8  one matched wide section plus seven narrow RBJ bells (Q = 4 q) at
//          f * 2^(n * spread / 2), n = -3..3, with gains 0.3 * G * exp(-0.18 n^2).
//  type 7  comb filter; handled in the time domain by BandFilter.
// ---------------------------------------------------------------------------
struct Section {
  double b0 = 1.0, b1 = 0.0, b2 = 0.0, a1 = 0.0, a2 = 0.0;
};
constexpr int kMaxSections = 9;
struct BandDesign {
  int count = 0;
  Section s[kMaxSections];
};

// The MULTI PEAK band's spread: how many peaks, how the gaps between them grow, and which way
// they fan out from the band's frequency.
constexpr int kMultiPeakMin = 2, kMultiPeakMax = kMaxSections;
constexpr int kSpreadModeExponential = 0, kSpreadModeLogarithmic = 1, kSpreadModeLinear = 2;
constexpr int kSpreadModeCount = 3;
constexpr int kSpreadDirUp = 0, kSpreadDirDown = 1, kSpreadDirCentered = 2;
constexpr int kSpreadDirCount = 3;

namespace detail {

inline int order_for_slope(double slope) {
  static const int kOrder[5] = {2, 2, 3, 4, 8};  // slope 0 uses the minimum
  return kOrder[std::clamp(static_cast<int>(std::lround(slope)), 0, 4)];
}

inline Section rbj_peak(double f, double gdb, double q, double sr) {
  const double A = std::pow(10.0, gdb / 40.0);
  const double w0 = kTwoPi * f / sr;
  const double al = std::sin(w0) / (2.0 * std::max(0.01, q));
  const double cw = std::cos(w0);
  const double a0 = 1.0 + al / A;
  return {(1.0 + al * A) / a0, -2.0 * cw / a0, (1.0 - al * A) / a0, -2.0 * cw / a0, (1.0 - al / A) / a0};
}
inline Section rbj_hp(double f, double q, double sr) {
  const double w0 = kTwoPi * f / sr, al = std::sin(w0) / (2.0 * std::max(0.01, q)), cw = std::cos(w0);
  const double a0 = 1.0 + al;
  return {(1.0 + cw) / 2.0 / a0, -(1.0 + cw) / a0, (1.0 + cw) / 2.0 / a0, -2.0 * cw / a0, (1.0 - al) / a0};
}
inline Section rbj_lp(double f, double q, double sr) {
  const double w0 = kTwoPi * f / sr, al = std::sin(w0) / (2.0 * std::max(0.01, q)), cw = std::cos(w0);
  const double a0 = 1.0 + al;
  return {(1.0 - cw) / 2.0 / a0, (1.0 - cw) / a0, (1.0 - cw) / 2.0 / a0, -2.0 * cw / a0, (1.0 - al) / a0};
}
inline Section rbj_highshelf(double f, double gdb, double q, double sr) {
  const double A = std::pow(10.0, gdb / 40.0), w0 = kTwoPi * f / sr;
  const double al = std::sin(w0) / (2.0 * std::max(0.01, q)), cw = std::cos(w0), sq = 2.0 * std::sqrt(A) * al;
  const double a0 = (A + 1) - (A - 1) * cw + sq;
  return {A * ((A + 1) + (A - 1) * cw + sq) / a0, -2.0 * A * ((A - 1) + (A + 1) * cw) / a0,
          A * ((A + 1) + (A - 1) * cw - sq) / a0, 2.0 * ((A - 1) - (A + 1) * cw) / a0,
          ((A + 1) - (A - 1) * cw - sq) / a0};
}
inline Section rbj_lowshelf(double f, double gdb, double q, double sr) {
  const double A = std::pow(10.0, gdb / 40.0), w0 = kTwoPi * f / sr;
  const double al = std::sin(w0) / (2.0 * std::max(0.01, q)), cw = std::cos(w0), sq = 2.0 * std::sqrt(A) * al;
  const double a0 = (A + 1) + (A - 1) * cw + sq;
  return {A * ((A + 1) - (A - 1) * cw + sq) / a0, 2.0 * A * ((A - 1) - (A + 1) * cw) / a0,
          A * ((A + 1) - (A - 1) * cw - sq) / a0, -2.0 * ((A - 1) + (A + 1) * cw) / a0,
          ((A + 1) + (A - 1) * cw - sq) / a0};
}
inline Section rbj_notch(double f, double q, double sr) {
  const double w0 = kTwoPi * f / sr, al = std::sin(w0) / (2.0 * std::max(0.01, q)), cw = std::cos(w0);
  const double a0 = 1.0 + al;
  return {1.0 / a0, -2.0 * cw / a0, 1.0 / a0, -2.0 * cw / a0, (1.0 - al) / a0};
}

inline double response_db(const Section* s, int n, double f, double sr) {
  const std::complex<double> z = std::polar(1.0, kTwoPi * f / sr);
  std::complex<double> h = 1.0;
  for (int i = 0; i < n; ++i) {
    h *= (s[i].b0 + s[i].b1 / z + s[i].b2 / (z * z)) / (1.0 + s[i].a1 / z + s[i].a2 / (z * z));
  }
  return 20.0 * std::log10(std::max(std::abs(h), 1e-30));
}

// Roots of the order-L Butterworth bell, mapped to the z-plane (see the notes above).
inline int bell_roots(int L, double scale, double delta, double beta, std::complex<double>* out) {
  int n = 0;
  for (int i = 0; i < L; ++i) {
    const double th = 3.14159265358979323846 * (L + 1 + 2 * i) / (2.0 * L);
    const std::complex<double> p = scale * delta * std::complex<double>(std::cos(th), std::sin(th));
    const std::complex<double> d = std::sqrt(p * p - 4.0 * beta * beta);
    for (const std::complex<double> r : {0.5 * (p + d), 0.5 * (p - d)}) {
      const std::complex<double> z = (1.0 + r) / (1.0 - r);
      if (z.imag() > 1e-12 && n < L) out[n++] = z;
    }
  }
  return n;
}

inline void design_bell(double f, double gdb, double q, double slope, double sr, BandDesign& out) {
  const int L = order_for_slope(slope);
  const double beta = std::tan(3.14159265358979323846 * f / sr);
  const double delta = beta / std::max(0.01, q);
  const double A = std::pow(10.0, gdb / (40.0 * L));
  std::complex<double> zeros[kMaxSections], poles[kMaxSections];
  const int nz = bell_roots(L, A, delta, beta, zeros);
  const int np = bell_roots(L, 1.0 / A, delta, beta, poles);
  if (nz != L || np != L) {
    // Real roots (A / Q > 2) are not handled; no factory band reaches this case. Fall back to a
    // single RBJ bell so modulation extremes stay stable.
    out.count = 1;
    out.s[0] = rbj_peak(f, gdb, q, sr);
    return;
  }
  out.count = L;
  for (int i = 0; i < L; ++i) {
    const std::complex<double>& t = zeros[i];
    const std::complex<double>& s = poles[i];
    const double a1 = -2.0 * s.real(), a2 = std::norm(s);
    const double b0 = (1.0 + a1 + a2) / (1.0 - 2.0 * t.real() + std::norm(t));
    out.s[i] = {b0, b0 * (-2.0 * t.real()), b0 * std::norm(t), a1, a2};
  }
}

inline void design_cut(bool high_pass, double f, double q, double slope, double sr, BandDesign& out) {
  const int L = order_for_slope(slope);
  out.count = L;
  for (int k = 1; k <= L; ++k) {
    double qk = 1.0 / (2.0 * std::sin((2.0 * k - 1.0) * 3.14159265358979323846 / (4.0 * L)));
    if (k == 1) qk *= q / 0.70710678118654752;  // resonance acts on the highest-Q section
    out.s[k - 1] = high_pass ? rbj_hp(f, qk, sr) : rbj_lp(f, qk, sr);
  }
}

inline Section matched_main(double f, double gdb, double sr) {
  const double A = std::pow(10.0, gdb / 40.0), G = std::pow(10.0, gdb / 20.0);
  const double w0 = kTwoPi * f / sr, cw = std::cos(w0), sw = std::sin(w0);
  const double al = sw / (2.0 * 0.70710678118654752 * A);
  const double a0 = 1.0 + al, a1 = -2.0 * cw / a0, a2 = (1.0 - al) / a0;
  const double S = 1.0 + a2;
  const double dre = S * cw + a1, dim = (1.0 - a2) * sw;
  const double delta = std::sqrt(std::max((G * G * (dre * dre + dim * dim) - (S * cw + a1) * (S * cw + a1)) / (sw * sw), 0.0));
  return {(S + delta) / 2.0, a1, (S - delta) / 2.0, a1, a2};
}

inline void design_spread8(double f, double gdb, double q, double spread, double sr, BandDesign& out) {
  out.count = 8;
  out.s[0] = matched_main(f, gdb, sr);
  for (int n = -3; n <= 3; ++n) {
    const double g = 0.3 * gdb * std::exp(-0.18 * n * n);
    out.s[n + 4] = rbj_peak(std::clamp(f * std::exp2(n * spread / 2.0), 20.0, 0.475 * sr), g, 4.0 * q, sr);
  }
}

// A peak's place along the spread, from -1 (the lowest) to +1 (the highest), for direction and
// index: the spacing between adjacent peaks then follows the mode.
inline double multi_peak_slot(int i, int peaks, int direction) {
  const double span = std::max(1, peaks - 1);
  switch (direction) {
    case kSpreadDirUp: return i / span;
    case kSpreadDirDown: return -i / span;
    default: return 2.0 * i / span - 1.0;
  }
}

// How the peaks are distributed across that span: exponential gathers them near the band's
// frequency, logarithmic toward its edges, and linear spaces them evenly.
inline double multi_peak_shape(double t, int mode) {
  const double s = t < 0.0 ? -1.0 : 1.0, a = std::abs(t);
  switch (mode) {
    case kSpreadModeExponential: return s * std::expm1(2.0 * a) / std::expm1(2.0);
    case kSpreadModeLogarithmic: return s * std::log1p(8.0 * a) / std::log(9.0);
    default: return t;
  }
}

// A fan of `peaks` bells at f * 2^(octaves), with the spacing shaped by the spread mode. Each
// bell's gain is solved so that the combined response reaches the set gain at that peak: with
// the same height on every peak, only the spacing changes between modes.
inline void design_flat6(double f, double gdb, double q, double spread, int peaks, int spread_mode, int direction,
                         double sr, BandDesign& out) {
  const double Q = std::min(8.0 * q, 64.0);  // the narrow-bell Q is clamped
  const double fmax = 0.475 * sr;  // neighbour bells are limited to 22.8 kHz at 48 kHz
  peaks = std::clamp(peaks, kMultiPeakMin, kMultiPeakMax);
  const int span = peaks - 1;
  const double reach = direction == kSpreadDirCentered ? span * 0.5 : static_cast<double>(span);
  double centres[kMaxSections], gains[kMaxSections], errors[kMaxSections];
  Section s[kMaxSections];
  // Peaks that land on top of each other add up, so begin below the target and let each one find
  // its own gain. The step is bounded: a clash at the frequency limits must not blow it up.
  const double start = gdb - 20.0 * std::log10(static_cast<double>(peaks));
  for (int i = 0; i < peaks; ++i) {
    const double octaves = multi_peak_shape(multi_peak_slot(i, peaks, direction), spread_mode) * reach * spread;
    centres[i] = std::clamp(f * std::exp2(octaves), 20.0, fmax);
    gains[i] = start;
  }
  for (int it = 0; it < 160; ++it) {
    for (int i = 0; i < peaks; ++i) s[i] = rbj_peak(centres[i], gains[i], Q, sr);
    for (int i = 0; i < peaks; ++i) errors[i] = gdb - response_db(s, peaks, centres[i], sr);
    for (int i = 0; i < peaks; ++i)
      gains[i] = std::clamp(gains[i] + std::clamp(errors[i] * 0.5, -6.0, 6.0), -120.0, 120.0);
  }
  out.count = peaks;
  for (int i = 0; i < peaks; ++i) out.s[i] = rbj_peak(centres[i], gains[i], Q, sr);
}

}  // namespace detail

// Designs the cascade for one band. Types 7 (comb) and unknown types return count 0.
inline BandDesign design_band(int type, double freq, double gain_db, double q, double slope, double spread, double sr,
                              int peaks = 3, int spread_mode = kSpreadModeLinear,
                              int direction = kSpreadDirCentered) {
  BandDesign d;
  const double f = std::clamp(freq, 10.0, 0.475 * sr);
  q = std::clamp(q, 0.05, 64.0);
  switch (type) {
    case 0: detail::design_cut(true, f, q, slope, sr, d); break;
    case 5: detail::design_cut(false, f, q, slope, sr, d); break;
    case 1: d.count = 1; d.s[0] = detail::rbj_lowshelf(f, gain_db, q, sr); break;
    case 3: d.count = 1; d.s[0] = detail::rbj_notch(f, q, sr); break;
    case 4: d.count = 1; d.s[0] = detail::rbj_highshelf(f, gain_db, q, sr); break;
    case 2:
      if (slope < 0.5) {
        d.count = 1;
        d.s[0] = detail::rbj_peak(f, gain_db, q, sr);
      } else {
        detail::design_bell(f, gain_db, q, slope, sr, d);
      }
      break;
    case 6: detail::design_flat6(f, gain_db, q, spread, peaks, spread_mode, direction, sr, d); break;
    case 8:
    case 9: detail::design_spread8(f, gain_db, q, spread, sr, d); break;
    default: break;
  }
  return d;
}

// A band as it runs in the audio chain: a cascade of transposed direct-form II sections,
// or a feedback comb for type 7.
struct BandFilter {
  static constexpr int kCombSize = 8192;
  bool active = false;
  int type = 2;
  int count = 0;
  Section sec[kMaxSections];
  double z1[kMaxSections] = {}, z2[kMaxSections] = {};
  bool comb = false;
  double comb_fb = 0.0, comb_mix = 0.0;
  int comb_delay = 1, comb_pos = 0;
  std::array<double, kCombSize> comb_buf{};

  // Modulated bands: the new design is reached over `ramp_len` samples, linearly per coefficient
  // Comb bands and
  // changes in section count are switched at once.
  Section ramp_tgt[kMaxSections];
  Section ramp_step[kMaxSections];
  int ramp_left = 0;

  void retarget(const zaagbaker::BandData& d, double sr, int ramp_len) {
    // A scratch filter is reused: a fresh BandFilter carries an 8192-entry comb buffer.
    static thread_local BandFilter tmp;
    tmp.configure(d, sr, false);
    if (!tmp.comb && !comb && tmp.active && active && tmp.count == count && count > 0 && ramp_len > 0) {
      for (int k = 0; k < count; ++k) {
        ramp_tgt[k] = tmp.sec[k];
        ramp_step[k].b0 = (tmp.sec[k].b0 - sec[k].b0) / ramp_len;
        ramp_step[k].b1 = (tmp.sec[k].b1 - sec[k].b1) / ramp_len;
        ramp_step[k].b2 = (tmp.sec[k].b2 - sec[k].b2) / ramp_len;
        ramp_step[k].a1 = (tmp.sec[k].a1 - sec[k].a1) / ramp_len;
        ramp_step[k].a2 = (tmp.sec[k].a2 - sec[k].a2) / ramp_len;
      }
      ramp_left = ramp_len;
      return;
    }
    configure(d, sr, false);
    ramp_left = 0;
  }

  // One sample of the ramp (call before process).
  void ramp_tick() {
    if (ramp_left <= 0) return;
    for (int k = 0; k < count; ++k) {
      sec[k].b0 += ramp_step[k].b0;
      sec[k].b1 += ramp_step[k].b1;
      sec[k].b2 += ramp_step[k].b2;
      sec[k].a1 += ramp_step[k].a1;
      sec[k].a2 += ramp_step[k].a2;
    }
    if (--ramp_left == 0)
      for (int k = 0; k < count; ++k) sec[k] = ramp_tgt[k];
  }

  void configure(const zaagbaker::BandData& d, double sr, bool reset_state = true) {
    active = d.enabled;
    type = d.type;
    comb = false;
    count = 0;
    ramp_left = 0;  // a pending modulation ramp belongs to the old design
    if (!active) return;
    if (d.type == 7) {
      comb = true;
      comb_fb = std::clamp(static_cast<double>(d.comb_fb), 0.0, 0.95);
      comb_mix = std::clamp(static_cast<double>(d.comb_mix), 0.0, 1.0);
      comb_delay = std::clamp(static_cast<int>(sr / std::max(20.0, static_cast<double>(d.freq))), 1, kCombSize - 1);
    } else {
      const BandDesign design =
          design_band(d.type, d.freq, d.gain_db, d.q, d.slope, d.spread, sr, d.peaks, d.spread_mode, d.spread_dir);
      if (design.count == 0) {
        active = false;  // unmodelled type
        return;
      }
      count = design.count;
      for (int i = 0; i < count; ++i) sec[i] = design.s[i];
    }
    if (reset_state) reset();
  }

  double process(double x) {
    for (int i = 0; i < count; ++i) {
      const Section& s = sec[i];
      const double y = s.b0 * x + z1[i];
      z1[i] = s.b1 * x - s.a1 * y + z2[i];
      z2[i] = s.b2 * x - s.a2 * y;
      x = y;
    }
    if (comb) {
      const int read = (comb_pos - comb_delay + kCombSize) % kCombSize;
      const double y = x + comb_fb * comb_buf[read];
      comb_buf[comb_pos] = y;
      comb_pos = (comb_pos + 1) % kCombSize;
      x = (1.0 - comb_mix) * x + comb_mix * y * (1.0 - comb_fb);
    }
    return x;
  }

  void reset() {
    for (int i = 0; i < kMaxSections; ++i) z1[i] = z2[i] = 0.0;
    comb_buf.fill(0.0);
    comb_pos = 0;
  }
};


// ---------------------------------------------------------------------------
// Stereo space reverb.
// Mid/side design: the mid signal runs through a pre-delay and two parallel chains of two
// damped allpass stages; the difference of the chains is added to the side signal, which is
// high-passed by "side low cut" (two one-pole sections). Smoothing time is 20 ms.
// ---------------------------------------------------------------------------
struct SpaceReverb {
  struct Stage {
    std::vector<float> buf;
    long idx = 0;
    float gain = 0.5f;
    int base = 1;
    float state = 0.0f;
  };

  // Targets (what the preset stores)
  float size = 1.0f, decay = 0.0f, damping = 0.0f, pre_delay_ms = 0.0f;
  float amount = 35.0f, side_low_cut = 300.0f;
  bool bypassed = false;
  // Modulation offsets (added to the targets; the FX2 modulation matrix writes these)
  float mod_amount = 0.0f;

  double sr = 48000.0;
  float k = 0.0f, bypass_step = 0.0f;
  // Smoothed values
  float s_size = 1.0f, s_decay = 0.0f, s_damp = 0.0f, s_pre = 0.0f, s_amount = 0.0f, s_side = 300.0f;
  float bypass_amt = 0.0f;
  float damp_target_seen = -1.0f, damp_coef = 0.0f;
  float side_seen = -1.0f, side_coef = 0.0f;
  std::vector<float> pre_buf;
  long pre_idx = 0;
  Stage st[4];
  float hp_x1 = 0, hp_y1 = 0, hp_x2 = 0, hp_y2 = 0;

  void prepare(double sample_rate) {
    sr = std::max(sample_rate, 1000.0);
    const double ms[4] = {7.3, 13.1, 9.7, 16.9};
    const float gains[4] = {0.58f, 0.51f, 0.55f, 0.49f};
    for (int i = 0; i < 4; ++i) {
      st[i].base = std::max(1, static_cast<int>(std::round(sr * ms[i] * 0.001)));
      st[i].buf.assign(static_cast<size_t>(st[i].base) * 2 + 4, 0.0f);
      st[i].idx = 0;
      st[i].gain = gains[i];
      st[i].state = 0.0f;
    }
    pre_buf.assign(static_cast<size_t>(sr * 0.081) + 4, 0.0f);
    pre_idx = 0;
    k = static_cast<float>(1.0 - std::exp(-1.0 / (sr * 0.02)));
    bypass_step = 1.0f / static_cast<float>(std::max(16, static_cast<int>(sr * 0.003)));
    s_size = size; s_decay = decay; s_damp = damping; s_pre = pre_delay_ms;
    s_amount = amount * 0.01f;
    s_side = side_low_cut;
    bypass_amt = bypassed ? 1.0f : 0.0f;
    damp_target_seen = -1.0f; side_seen = -1.0f;
    hp_x1 = hp_y1 = hp_x2 = hp_y2 = 0.0f;
  }

  static float finite_or_zero(float v) { return std::isfinite(v) ? v : 0.0f; }

  float run_stage(Stage& s, float x, float fb) const {
    const double n = static_cast<double>(s.buf.size());
    double rp = static_cast<double>(s.idx) - static_cast<double>(s.base) * static_cast<double>(s_size);
    while (rp < 0.0) rp += n;
    const long i0 = static_cast<long>(rp);
    const float frac = static_cast<float>(rp - static_cast<double>(i0));
    const long i1 = (i0 + 1 == static_cast<long>(s.buf.size())) ? 0 : i0 + 1;
    float v = (s.buf[i1] - s.buf[i0]) * frac + s.buf[i0];
    float g = fb * s.gain;
    g = (g >= 0.0f) ? (g <= 0.95f ? g : 0.95f) : 0.0f;
    const float lp = v * (1.0f - damp_coef) + damp_coef * s.state;
    s.state = lp;
    const float y = lp - g * x;
    s.buf[s.idx] = y * g + x;
    if (++s.idx == static_cast<long>(s.buf.size())) s.idx = 0;
    s.state = 0.0f;  // the state store is overwritten each sample
    return finite_or_zero(y);
  }

  void process(float& l, float& r) {
    auto smooth = [&](float cur, float target) { return (target - cur) * k + cur; };
    s_amount = smooth(s_amount, std::clamp(amount + mod_amount, 0.0f, 100.0f) * 0.01f);
    s_side = smooth(s_side, std::clamp(side_low_cut, 0.0f, 400.0f));
    const float bt = bypassed ? 1.0f : 0.0f;
    bypass_amt = (bt > bypass_amt) ? std::min(bypass_amt + bypass_step, bt) : std::max(bypass_amt - bypass_step, bt);
    const float in_l = finite_or_zero(l), in_r = finite_or_zero(r);
    const float mid = (in_r + in_l) * 0.5f, side = (in_l - in_r) * 0.5f;
    s_size = smooth(s_size, std::clamp(size, 0.5f, 2.0f));
    s_decay = smooth(s_decay, std::clamp(decay, 0.0f, 100.0f));
    s_damp = smooth(s_damp, std::clamp(damping, 0.0f, 100.0f));
    s_pre = smooth(s_pre, std::clamp(pre_delay_ms, 0.0f, 80.0f));

    pre_buf[pre_idx] = mid;
    const double pn = static_cast<double>(pre_buf.size());
    double prp = static_cast<double>(pre_idx) - static_cast<double>(s_pre) * sr * 0.001;
    while (prp < 0.0) prp += pn;
    const long p0 = static_cast<long>(prp);
    const long p1 = (p0 + 1 == static_cast<long>(pre_buf.size())) ? 0 : p0 + 1;
    const float pf = static_cast<float>(prp - static_cast<double>(p0));
    const float pd = (pre_buf[p1] - pre_buf[p0]) * pf + pre_buf[p0];
    if (++pre_idx == static_cast<long>(pre_buf.size())) pre_idx = 0;

    const float fb = s_decay * 1.4f * 0.01f + 0.3f;
    if (s_damp != damp_target_seen) {
      damp_coef = (0.001f > s_damp) ? 0.0f
          : std::exp(static_cast<float>(std::pow(0.02, s_damp * 0.01f)) * -125663.7f / static_cast<float>(sr));
      damp_target_seen = s_damp;
    }
    float a = pd, b = pd;
    a = run_stage(st[0], a, fb);
    a = run_stage(st[1], a, fb);
    b = run_stage(st[2], b, fb);
    b = run_stage(st[3], b, fb);

    float wet = (a - b) * (s_amount * 0.5f) + side;
    float sd;
    if (s_side >= 1.0f) {
      if (s_side != side_seen) {
        side_coef = std::exp(s_side * -6.2831855f / static_cast<float>(sr));
        side_seen = s_side;
      }
      float y1 = (wet + hp_y1 - hp_x1) * side_coef;
      y1 = finite_or_zero(y1);
      hp_x1 = wet; hp_y1 = y1;
      float y2 = (y1 + hp_y2 - hp_x2) * side_coef;
      y2 = finite_or_zero(y2);
      hp_x2 = y1; hp_y2 = y2;
      sd = y2;
    } else {
      hp_x1 = hp_y1 = hp_x2 = wet;
      sd = wet;
    }
    float out_l = sd + mid, out_r = mid - sd;
    if (bypass_amt < 1.0f) {
      out_l = (in_l - out_l) * bypass_amt + out_l;
      out_r = (in_r - out_r) * bypass_amt + out_r;
    } else {
      out_l = in_l;
      out_r = in_r;
    }
    l = out_l;
    r = out_r;
  }
};

// Oscillator waveforms (decoded; see the native README).
// `ph` is 0..1, `dt` the phase increment per sample.
inline double blep(double t, double dt) {
  if (t < dt) { t /= dt; return t + t - t * t - 1.0; }
  if (t > 1.0 - dt) { t = (t - 1.0) / dt; return t * t + t + t + 1.0; }
  return 0.0;
}
inline double fract1(double x) { return x - std::floor(x); }

inline double general_wave(int type, double ph, double dt, double blend) {
  const double b = std::clamp(blend, 0.0, 1.0);
  switch (type) {
    case 0: return std::sin(kTwoPi * ph);
    case 1: {
      double sum = 0.0;
      for (int h = 1; h <= 31; h += 2) {
        if (0.48 > h * dt) sum += std::sin(kTwoPi * h * ph) * (((h & 3) == 1) ? 1.0 : -1.0) / (double(h) * h);
      }
      return sum * 8.0 / 9.869604401089358;
    }
    case 2: return 2.0 * ph - 1.0 - blep(ph, dt);
    case 4: {
      static const double hs[3][2] = {{2, 0.4}, {3, 0.25}, {5, 0.12}};
      double sum = std::sin(kTwoPi * ph), norm = 1.0;
      for (auto& e : hs) {
        if (0.48 > e[0] * dt) { const double w = b * e[1]; sum += w * std::sin(kTwoPi * e[0] * ph); norm += w; }
      }
      return sum / norm;
    }
    case 5: {
      const double p2 = fract1(ph + 0.5);
      const double saw = (2.0 * p2 - 1.0 - blep(p2, dt)) * (1.0 - 0.5 * b);
      const double sq = (0.5 > ph ? 1.0 : -1.0) + blep(ph, dt) - blep(p2, dt);
      return saw + sq * 0.5 * b;
    }
    case 6: {
      double s0 = 0.0, s1 = 0.0;
      for (int h = 1; h <= 4; ++h) {
        if (0.48 > h * dt) { s1 += 1.0 / h; s0 += std::sin(kTwoPi * h * ph) / h; }
      }
      return s1 > 0.0 ? s0 / s1 : 0.0;
    }
    default:  // 3 and everything unrecognised: PolyBLEP square
      return (0.5 > ph ? 1.0 : -1.0) + blep(ph, dt) - blep(fract1(ph + 0.5), dt);
  }
}

// OSC A's own wrapper: type 4 is a near-sine with a faint third, 5 is a 25 % pulse.
inline double osc_a_wave(int type, double ph, double dt, double blend) {
  if (type == 4) {
    double v = std::sin(kTwoPi * ph);
    if (0.48 > dt * 3.0) v = (9.0 * v + std::sin(3.0 * kTwoPi * ph)) * 0.125;
    return v;
  }
  if (type == 5)
    return (0.25 > ph ? 1.0 : -1.0) + blep(ph, dt) - blep(fract1(ph + 0.75), dt);
  return general_wave(type, ph, dt, 0.0);
}

// The third oscillator: an additive wavetable. The table index is the wave number (0..11);
// `position` (0..1) picks one of 33 frames (frame = min(31, int(position * 32))) and blends
// linearly with the next one. A frame holds the amplitudes of harmonics 1..N (N = 24 for
// tables 0..3, 64 for the rest). The sample is the sum of amp[h-1] * sin(2 pi h phase) over
// the harmonics with h * dt < 0.48. The tables come from wavetables.h.
inline double wavetable_wave(int table, double position, double ph, double dt) {
  table = std::clamp(table, 0, kWavetableCount - 1);
  const float x = static_cast<float>(std::clamp(position, 0.0, 1.0)) * 32.0f;
  const int k = std::min(31, static_cast<int>(x));
  const float frac = x - static_cast<float>(k);
  const int count = table < 4 ? 24 : kWavetableHarmonics;
  const WavetableBank& bank = wavetables();
  const float* a = bank.amp[table][k];
  const float* b = bank.amp[table][k + 1];
  const double w = kTwoPi * ph;
  const double sn = std::sin(w), cs = std::cos(w);
  double s = sn, c = cs, sum = 0.0;
  for (int h = 1; h <= count; ++h) {
    if (!(h * dt < 0.48)) break;
    const float amp = frac * b[h - 1] + (1.0f - frac) * a[h - 1];
    sum += static_cast<double>(amp) * s;
    const double ns = s * cs + c * sn;
    c = c * cs - s * sn;
    s = ns;
  }
  return sum;
}



// Tail gate (TAIL_GATE), placed before the main EQ.
//
// The detector is a peak follower with a 10 ms release. A level above the threshold opens the
// gate (attack ramp, 1 ms default); a level below it holds for `hold` ms (while the gate is open
// it keeps ramping up), then closes with the release ramp. Closing uses a threshold 6 dB lower
// than opening. The gate value G runs 0..1 and is shaped by a smoothstep, (3 - 2G) G^2. Two
// weights slew over 5 ms: `pre` (enabled and not post) and `post` (enabled and post). Each gain
// is 1 + w * (shaped - 1), so a weight of 0 is a bypass (gain 1). `pre` applies after the main EQ,
// `post` after the final clipper.
struct TailGate {
  bool enabled = false, post = false;
  double threshold = 0.00398107, attack_rate = 0.0, release_rate = 0.0, level_coef = 0.0,
         slew_rate = 0.0;
  int hold_len = 0;
  // state
  double env = 0.0, g = 0.0, w_pre = 0.0, w_post = 0.0, s_pre = 0.0, s_post = 0.0;
  int hold = 0;
  bool open = false;

  // Setup: clamped settings, then coefficients.
  void configure(const zaagbaker::GateData& d, double sr) {
    enabled = d.enabled;
    post = d.post;
    const double thr_db = std::clamp<double>(d.threshold_db, -90.0, -6.0);
    const double attack_ms = std::clamp<double>(d.attack_ms, 0.1, 30.0);
    const double hold_ms = std::clamp<double>(d.hold_ms, 0.0, 500.0);
    const double release_ms = std::clamp<double>(d.release_ms, 5.0, 1000.0);
    threshold = std::pow(10.0, thr_db / 20.0);
    attack_rate = 1.0 / (attack_ms * sr * 0.001);
    release_rate = 1.0 / (release_ms * sr * 0.001);
    hold_len = static_cast<int>(hold_ms * sr * 0.001);
    level_coef = std::exp(-1.0 / (sr * 0.01));
    slew_rate = 1.0 / (sr * 0.005);
    w_pre = (enabled && !post) ? 1.0 : 0.0;
    w_post = (enabled && post) ? 1.0 : 0.0;
  }

  void reset() { env = g = s_pre = s_post = 0.0; hold = 0; open = false; }

  // One sample. `x` is the signal before the main EQ. Returns the pre and post gains.
  void step(double x, double& gain_pre, double& gain_post) {
    env = std::max(std::fabs(x), env * level_coef);
    const double thr = open ? threshold * 0.5011872 : threshold;
    double step;
    if (env >= thr) {
      open = true;
      hold = hold_len;
      step = attack_rate;
    } else if (hold > 0) {
      --hold;
      step = open ? attack_rate : -release_rate;
    } else {
      open = false;
      step = -release_rate;
    }
    g = std::clamp(g + step, 0.0, 1.0);
    const double shaped = (3.0 - 2.0 * g) * g * g;
    s_pre += std::clamp(w_pre - s_pre, -slew_rate, slew_rate);
    s_post += std::clamp(w_post - s_post, -slew_rate, slew_rate);
    gain_pre = 1.0 + s_pre * (shaped - 1.0);
    gain_post = 1.0 + s_post * (shaped - 1.0);
  }
};


// An EQ group with smoothed parameter updates:
// - each band has a record (target gain, frequency, Q); the group's update runs every fourth
//   block (a countdown), and at each update the smoothed gain, frequency and Q move toward the
//   records by k = 1 - exp(-8000 / sr);
// - the sections are designed from the smoothed values, and the coefficients then move linearly
//   toward them over the next blocks, once per block (not per sample);
// - the coefficients are applied per block, so a change is heard in steps at block boundaries.
// `ramp_blocks` is the number of blocks a change takes to arrive (see the test).
struct EqGroupPort {
  static constexpr bool kStepOnUpdateBlock = false;  // see the test
  static constexpr int kMaxBands = 8;
  static constexpr int kChannels = 2;
  int count = 0;
  double sr = 44100.0;
  double k = 0.0;
  int ramp_blocks = 3;
  int countdown = 0;
  BandData record[kMaxBands];
  double sg[kMaxBands] = {}, sf[kMaxBands] = {}, sq[kMaxBands] = {};
  Section cur[kMaxBands][kMaxSections];
  Section step[kMaxBands][kMaxSections];
  int nsec[kMaxBands] = {};
  int ramp_left[kMaxBands] = {};
  BandFilter filt[kMaxBands][kChannels];

  void prepare(double sample_rate, int bands) {
    sr = sample_rate;
    count = std::min(bands, kMaxBands);
    k = 1.0 - std::exp(-8000.0 / sr);
    countdown = 0;
  }

  // Records are set by the host side; the change arrives at the next update.
  void set_record(int band, const BandData& d) { record[band] = d; pending[band] = true; }
  bool pending[kMaxBands] = {};  // the band's dirty counter changed (stamp check)
  double exp_rate = 0.0;         // test option: per-sample one-pole rate (0 = linear ramp)
  bool pending_only = false;     // test option: smooth only bands written since the last update

  // The group's forced design (the first design after prepare): the smoothed values
  // start at the records, and the sections are set directly.
  void initialise() {
    for (int b = 0; b < count; ++b) {
      sg[b] = record[b].gain_db;
      sf[b] = record[b].freq;
      sq[b] = record[b].q;
      int n = 0;
      design(record[b], sg[b], sf[b], sq[b], cur[b], n);
      nsec[b] = n;
      ramp_left[b] = 0;
    }
    countdown = 0;
  }

  // Designs the band from the given settings and returns its sections.
  void design(const BandData& base, double gain, double freq, double q, Section* out, int& n) {
    BandData d = base;
    d.gain_db = static_cast<float>(gain);
    d.freq = static_cast<float>(freq);
    d.q = static_cast<float>(q);
    BandFilter f;
    f.configure(d, sr, /*reset_state=*/true);
    n = f.count;
    for (int i = 0; i < n; ++i) out[i] = f.sec[i];
  }

  bool instant_next = false;  // the next update takes the records at once (test option)

  void update() {
    for (int b = 0; b < count; ++b) {
      if (pending_only && !pending[b]) continue;
      pending[b] = false;
      const BandData& r = record[b];
      const double kk = instant_next ? 1.0 : k;
      sg[b] += kk * (r.gain_db - sg[b]);
      sf[b] += kk * (r.freq - sf[b]);
      sq[b] += kk * (r.q - sq[b]);
      Section target[kMaxSections];
      int n = 0;
      design(r, sg[b], sf[b], sq[b], target, n);
      if (n != nsec[b] || instant_next) {
        // A new section count: start from the new design.
        for (int i = 0; i < n; ++i) cur[b][i] = target[i];
        nsec[b] = n;
        ramp_left[b] = 0;
        continue;
      }
      for (int i = 0; i < n; ++i) {
        step[b][i].b0 = (target[i].b0 - cur[b][i].b0) / ramp_blocks;
        step[b][i].b1 = (target[i].b1 - cur[b][i].b1) / ramp_blocks;
        step[b][i].b2 = (target[i].b2 - cur[b][i].b2) / ramp_blocks;
        step[b][i].a1 = (target[i].a1 - cur[b][i].a1) / ramp_blocks;
        step[b][i].a2 = (target[i].a2 - cur[b][i].a2) / ramp_blocks;
        tgt_[b][i] = target[i];
      }
      ramp_left[b] = ramp_blocks;
    }
  }
  Section tgt_[kMaxBands][kMaxSections];

  // Called once per block, before its samples: the countdown and, when it runs out, an update.
  void begin_block() {
    if (countdown <= 0) {
      update();
      instant_next = false;
      countdown = 3;
    } else {
      --countdown;
    }
    for (int b = 0; b < count; ++b) {
      for (int c = 0; c < kChannels; ++c) {
        filt[b][c].count = nsec[b];
        filt[b][c].active = true;
      }
    }
  }

  // One sample of coefficient ramp for band b (the increments are added per sample).
  void ramp_step(int b) {
    if (ramp_left[b] <= 0) return;
    if (exp_rate > 0.0) {  // test option: one-pole per sample toward the target
      for (int i = 0; i < nsec[b]; ++i) {
        cur[b][i].b0 += exp_rate * (tgt_[b][i].b0 - cur[b][i].b0);
        cur[b][i].b1 += exp_rate * (tgt_[b][i].b1 - cur[b][i].b1);
        cur[b][i].b2 += exp_rate * (tgt_[b][i].b2 - cur[b][i].b2);
        cur[b][i].a1 += exp_rate * (tgt_[b][i].a1 - cur[b][i].a1);
        cur[b][i].a2 += exp_rate * (tgt_[b][i].a2 - cur[b][i].a2);
      }
      for (int c = 0; c < kChannels; ++c)
        for (int i = 0; i < nsec[b]; ++i) filt[b][c].sec[i] = cur[b][i];
      if (--ramp_left[b] == 0) for (int i = 0; i < nsec[b]; ++i) cur[b][i] = tgt_[b][i];
      return;
    }
    for (int i = 0; i < nsec[b]; ++i) {
      cur[b][i].b0 += step[b][i].b0;
      cur[b][i].b1 += step[b][i].b1;
      cur[b][i].b2 += step[b][i].b2;
      cur[b][i].a1 += step[b][i].a1;
      cur[b][i].a2 += step[b][i].a2;
    }
    if (--ramp_left[b] == 0) {
      for (int i = 0; i < nsec[b]; ++i) cur[b][i] = tgt_[b][i];
    }
    for (int c = 0; c < kChannels; ++c)
      for (int i = 0; i < nsec[b]; ++i) filt[b][c].sec[i] = cur[b][i];
  }

  // Processes one block of one channel pair in place.
  void process(float* left, float* right, int n) {
    begin_block();
    for (int b = 0; b < count; ++b)
      for (int c = 0; c < kChannels; ++c)
        for (int i = 0; i < nsec[b]; ++i) filt[b][c].sec[i] = cur[b][i];
    for (int i = 0; i < n; ++i) {
      for (int b = 0; b < count; ++b) ramp_step(b);
      double l = left[i], r = right[i];
      for (int b = 0; b < count; ++b) {
        l = filt[b][0].process(l);
        r = filt[b][1].process(r);
      }
      left[i] = static_cast<float>(l);
      right[i] = static_cast<float>(r);
    }
  }
};

}  // namespace zaagbaker::dsp
