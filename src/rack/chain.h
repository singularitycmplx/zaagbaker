// The signal path at work: the DSP of every module type, and the chain that runs a patch's
// rack over the oscillator mix.
//
//   - Modules run from first to last, processing both channels throughout the path.
//   - Every module comes from a pool built up front, so changing the rack allocates nothing.
//   - A module keeps its state (its uid) when it moves. A change of the path fades the output
//     out and in over a few milliseconds.
//   - Tail gates listen to the oscillator mix wherever they sit.
//
// The factory rack's output is pinned bit for bit by the golden renders (tests/golden_test.cpp).
#pragma once

#include <algorithm>
#include <memory>
#include <utility>
#include <vector>

#include "dsp.h"
#include "dsp/chord_bank.h"
#include "dsp/pitch_shift.h"
#include "dsp/phase_pitch.h"
#include "../../third_party/signalsmith-stretch/signalsmith-stretch.h"
#include "rack/patch.h"
#include "ui/editor_state.h"

namespace zaagbaker::rack {

using ui::Edit;
using ui::EditKind;
using ui::ModuleData;
using ui::ModuleType;
using ui::Patch;

struct Frame {
  double l = 0.0, r = 0.0;
  bool stereo = false;  // false: only l carries the signal
};

// Transfer curve of the waveshaper. The factory curves only define the positive side (x in
// 0..1), so the negative side mirrors it (odd symmetry).
inline double shape(double x, const ShaperData& s) {
  const double mag = std::min(std::fabs(x), 1.0);
  double y = mag;
  for (int i = 0; i + 1 < s.points; ++i) {
    if (mag <= s.x[i + 1] || i + 2 == s.points) {
      const double span = s.x[i + 1] - s.x[i];
      const double t = span != 0.0 ? (mag - s.x[i]) / span : 0.0;
      y = s.y[i] + (s.y[i + 1] - s.y[i]) * std::clamp(t, 0.0, 1.0);
      break;
    }
  }
  return x < 0.0 ? -y : y;
}

constexpr int kBandRampSamples = 48;  // modulated EQ bands: the band-write ramp

// One module's DSP. The settings stay in the rack; `d` is passed in.
struct Module {
  float mod[ui::kMaxModParams] = {};  // the routes' sums, per modulation target
  bool was_stereo = false;
  double fade = 1.0;  // 0: bypassed, 1: fully in
  int note = -1;      // the MIDI note being played, or -1 before the first one

  virtual ~Module() = default;
  // Sets up for `d` at a sample rate, as on a preset change.
  virtual void prepare(const ModuleData& d, double sr) {}
  // Silences the state, as when the last note has ended.
  virtual void reset(const ModuleData& d, double sr) {}
  // Settings were edited.
  virtual void changed(const ModuleData& before, const ModuleData& now, double sr) {}
  // New modulation values (every control period).
  virtual void control(const ModuleData& d, double sr) {}
  // Gives the second channel the first one's state, when the signal becomes stereo.
  virtual void split() {}
  virtual void process(const ModuleData& d, Frame& f) = 0;

  // A modulated setting.
  double value(const ModuleData& d, int i) const {
    return d.p[i] + mod[i] * ui::module_info(d.type).param[i].mod_scale;
  }
};

// A module that treats each channel on its own: S is the state of one channel.
template <typename S>
struct PerChannel : Module {
  S ch[2];
  void split() override { ch[1] = ch[0]; }
  template <typename F>
  void each(Frame& f, F&& run) {
    f.l = run(ch[0], f.l);
    if (f.stereo) f.r = run(ch[1], f.r);
  }
};

struct EqModule final : Module {
  dsp::BandFilter filter[2][ui::kEqBands];  // [1] only in stereo mode
  bool modulated[ui::kEqBands] = {};        // an envelope route moves this band

  void prepare(const ModuleData& d, double sr) override {
    for (auto& channel : filter)
      for (int b = 0; b < ui::kEqBands; ++b) channel[b].configure(d.eq.band[b], sr);
  }
  void reset(const ModuleData&, double) override {
    for (auto& channel : filter)
      for (auto& f : channel) f.reset();
  }
  // Puts one band's filters on a setting at once.
  void set(int b, const BandData& band, double sr, bool restart) {
    for (auto& channel : filter) channel[b].configure(band, sr, restart);
  }
  void changed(const ModuleData& before, const ModuleData& now, double sr) override {
    for (int b = 0; b < ui::kEqBands; ++b) {
      const BandData& was = before.eq.band[b];
      const BandData& is = now.eq.band[b];
      if (ui::same_band(was, is)) continue;
      // A band that appears or changes its structure starts from silence; a moved one keeps
      // its state, so dragging does not click.
      set(b, is, sr, is.enabled != was.enabled || is.type != was.type || is.slope != was.slope);
    }
  }
  // Which bands the routes move. A band that loses its routes goes back to its setting; with
  // `restore` (the routes themselves changed), so do all the ones moved so far.
  void route(const ModuleData& d, const RouteData* routes, int count, double sr, bool restore) {
    bool was[ui::kEqBands];
    std::copy(std::begin(modulated), std::end(modulated), std::begin(was));
    if (restore)
      for (int b = 0; b < ui::kEqBands; ++b)
        if (modulated[b]) set(b, d.eq.band[b], sr, false);
    for (bool& m : modulated) m = false;
    for (int r = 0; r < count; ++r) {
      if (ui::target_uid(routes[r].target) != d.uid || !ui::modulatable(d, ui::target_param(routes[r].target))) continue;
      const int band = ui::target_param(routes[r].target) / 3;
      if (d.eq.band[band].enabled) modulated[band] = true;
    }
    // Routes can also go with a change of the rack, which does not ask to restore.
    if (!restore)
      for (int b = 0; b < ui::kEqBands; ++b)
        if (was[b] && !modulated[b]) set(b, d.eq.band[b], sr, false);
  }
  void control(const ModuleData& d, double sr) override {
    const int channels = d.eq.mode == ui::kEqSide ? 1 : 2;
    for (int b = 0; b < ui::kEqBands; ++b) {
      if (!modulated[b]) continue;
      const BandData moved =
          ui::modulated_band(d.eq.band[b], mod[3 * b], mod[3 * b + 1], mod[3 * b + 2], d.eq.mod_gain_limit);
      for (int c = 0; c < channels; ++c) filter[c][b].retarget(moved, sr, kBandRampSamples);
    }
  }
  void split() override {
    for (int b = 0; b < ui::kEqBands; ++b) filter[1][b] = filter[0][b];
  }
  double run(int channel, double v) {
    for (auto& f : filter[channel])
      if (f.active) {
        f.ramp_tick();
        v = f.process(v);
      }
    return v;
  }
  void process(const ModuleData& d, Frame& f) override {
    if (d.eq.mode != ui::kEqSide) {
      f.l = run(0, f.l);
      if (f.stereo) f.r = run(1, f.r);
      return;
    }
    if (!f.stereo) return;  // a mono signal has no side
    // The mid/side split at 0.5, the side filtered, and
    // the sum and difference put back together.
    if (d.eq.single_precision) {
      const float l = static_cast<float>(f.l), r = static_cast<float>(f.r);
      const double mid = 0.5 * (static_cast<double>(l) + r);
      const double side = run(0, 0.5 * (static_cast<double>(l) - r));
      f.l = static_cast<float>(mid + side);
      f.r = static_cast<float>(mid - side);
    } else {
      const double mid = 0.5 * (f.l + f.r);
      const double side = run(0, 0.5 * (f.l - f.r));
      f.l = mid + side;
      f.r = mid - side;
    }
  }
};

struct ShaperModule final : Module {
  void process(const ModuleData& d, Frame& f) override {
    const float mix = d.p[ui::kShaperMix];
    auto run = [&](double v) { return mix * shape(v, d.shaper) + (1.0 - mix) * v; };
    f.l = run(f.l);
    if (f.stereo) f.r = run(f.r);
  }
};

// The FX2 flanger and the delay are the same feedback delay.
struct DelayModule final : PerChannel<dsp::DelayStage> {
  void prepare(const ModuleData&, double sr) override {
    for (auto& c : ch) c.prepare(sr);
  }
  void reset(const ModuleData&, double) override {
    for (auto& c : ch) c.reset();
  }
  void process(const ModuleData& d, Frame& f) override {
    const double wet = value(d, 0), time = value(d, 1), feedback = value(d, 2);
    each(f, [&](dsp::DelayStage& s, double v) { return s.process(v, wet, time, feedback); });
  }
};

struct SpaceModule final : Module {
  dsp::SpaceReverb reverb;
  void load(const ModuleData& d) {
    reverb.amount = d.p[0];
    reverb.size = d.p[1];
    reverb.decay = d.p[2];
    reverb.damping = d.p[3];
    reverb.pre_delay_ms = d.p[4];
    reverb.side_low_cut = d.p[5];
    reverb.bypassed = false;  // the chain bypasses modules
  }
  void prepare(const ModuleData& d, double sr) override {
    load(d);
    reverb.prepare(sr);
  }
  void reset(const ModuleData& d, double sr) override { prepare(d, sr); }
  void changed(const ModuleData&, const ModuleData& now, double) override { load(now); }
  void process(const ModuleData&, Frame& f) override {
    float l = static_cast<float>(f.l), r = f.stereo ? static_cast<float>(f.r) : l;
    reverb.process(l, r);
    f.l = l;
    f.r = r;
    f.stereo = true;
  }
};

template <int Mode>  // 0: tanh, 1: atan
struct SaturatorModule final : PerChannel<dsp::Saturator> {
  void prepare(const ModuleData&, double sr) override {
    for (auto& c : ch) {
      c.mode = Mode;
      c.prepare(sr);
    }
  }
  void reset(const ModuleData&, double) override {
    for (auto& c : ch) c.reset();
  }
  void process(const ModuleData& d, Frame& f) override {
    const double drive = value(d, 0);
    each(f, [&](dsp::Saturator& s, double v) { return s.process(v, drive); });
  }
};

struct HardClipModule final : PerChannel<dsp::ColourClip> {
  void prepare(const ModuleData&, double sr) override {
    for (auto& c : ch) c.prepare(sr);
  }
  void reset(const ModuleData&, double) override {
    for (auto& c : ch) c.reset();
  }
  void process(const ModuleData& d, Frame& f) override {
    const double drive = value(d, 0);
    each(f, [&](dsp::ColourClip& s, double v) { return s.process(v, drive); });
  }
};

// One distortion with a mode (p[1]): the tanh saturator, the tube saturator or the hard clip. Each
// runs as its separate module does, with its own state per channel, so a mode sounds the same as the
// old module of that name.
struct DistortionModule final : Module {
  dsp::Saturator tanh[2], tube[2];
  dsp::ColourClip clip[2];

  static int mode_of(const ModuleData& d) { return std::clamp(static_cast<int>(std::round(d.p[1])), 0, 2); }
  void prepare(const ModuleData&, double sr) override {
    for (int c = 0; c < 2; ++c) {
      tanh[c].mode = 0;
      tanh[c].prepare(sr);
      tube[c].mode = 1;
      tube[c].prepare(sr);
      clip[c].prepare(sr);
    }
  }
  void reset(const ModuleData&, double) override {
    for (int c = 0; c < 2; ++c) {
      tanh[c].reset();
      tube[c].reset();
      clip[c].reset();
    }
  }
  void split() override {
    tanh[1] = tanh[0];
    tube[1] = tube[0];
    clip[1] = clip[0];
  }
  void process(const ModuleData& d, Frame& f) override {
    const int mode = mode_of(d);
    const double drive = value(d, 0);
    auto run = [&](int c, double v) -> double {
      switch (mode) {
        case 0: return tanh[c].process(v, drive);
        case 1: return tube[c].process(v, drive);
        default: return clip[c].process(v, drive);
      }
    };
    f.l = run(0, f.l);
    if (f.stereo) f.r = run(1, f.r);
  }
};

struct PhaserModule final : PerChannel<dsp::ColourPhaser> {
  void prepare(const ModuleData&, double sr) override {
    for (auto& c : ch) c.prepare(sr);
  }
  void reset(const ModuleData&, double) override {
    for (auto& c : ch) c.reset();
  }
  void process(const ModuleData& d, Frame& f) override {
    const double mix = value(d, 0);
    each(f, [&](dsp::ColourPhaser& s, double v) { return s.process(v, mix, d.p[1], d.p[2]); });
  }
};

struct ClipperModule final : Module {
  void process(const ModuleData& d, Frame& f) override {
    f.l = dsp::FinalClipper::process(f.l, d.p[0], d.p[1], d.p[2]);
    if (f.stereo) f.r = dsp::FinalClipper::process(f.r, d.p[0], d.p[1], d.p[2]);
  }
};

// The detector runs on the oscillator mix every sample (detect); the gain is applied where the
// module sits. Switching it off slews the gain back to 1, so it needs no bypass fade.
struct GateModule final : Module {
  dsp::TailGate gate;
  double gain = 1.0;
  ui::GateTrace* trace = nullptr;
  int trace_uid = 0, samples = 0, interval = 240;
  double low = 0, high = 0, input_peak = 0, output_peak = 0, gain_sum = 0;
  void load(const ModuleData& d, double sr) {
    gate.configure({d.enabled, false, d.p[0], d.p[1], d.p[2], d.p[3]}, sr);
    interval = std::max(1, static_cast<int>(sr * 0.005));
  }
  // The detector's state carries over a preset change; a gate new to the chain is cleared first.
  void prepare(const ModuleData& d, double sr) override { load(d, sr); }
  void reset(const ModuleData&, double) override {
    gate.reset();
    gain = 1.0;
    samples = 0; low = high = input_peak = output_peak = gain_sum = 0;
  }
  void changed(const ModuleData&, const ModuleData& now, double sr) override { load(now, sr); }
  void detect(double x) {
    double unused = 1.0;
    gate.step(x, gain, unused);
    if (trace) { low = std::min(low, x); high = std::max(high, x); }
  }
  void process(const ModuleData&, Frame& f) override {
    if (trace) input_peak = std::max(input_peak, std::max(std::abs(f.l), f.stereo ? std::abs(f.r) : 0.0));
    f.l *= gain;
    if (f.stereo) f.r *= gain;
    if (trace) {
      output_peak = std::max(output_peak, std::max(std::abs(f.l), f.stereo ? std::abs(f.r) : 0.0));
      gain_sum += gain;
      if (++samples >= interval) {
        trace->push(trace_uid, static_cast<float>(low), static_cast<float>(high), static_cast<float>(input_peak),
                    static_cast<float>(output_peak), static_cast<float>(gain_sum / samples));
        samples = 0; low = high = input_peak = output_peak = gain_sum = 0;
      }
    }
  }
};

// The master pitch: a stage after the end of every preset's path, always on. It is not part of
// the rack, so it stays out of the editor's rack scroll and applies to every preset. At 0
// semitones it is transparent: the input, delayed by latency(), and nothing else.
class MasterPitch {
 public:
  static constexpr double kGrainMs = 40.0;  // fixed, so the latency is too

  static int latency_for(double sr, double max_grain_ms = kGrainMs) {
    int latency = 4096;
    while (latency < dsp::PitchShifter::latency_samples(max_grain_ms, sr)) latency *= 2;
    return latency;
  }
  void prepare(double sr, bool rack = false) {
    if (prepared_ && sr_ == sr && rack_ == rack) return;
    prepared_ = true;
    rack_ = rack;
    sr_ = sr;
    for (auto& c : ch_) c.prepare(sr);
    latency_ = latency_for(sr, rack ? dsp::PitchShifter::kMaxGrainMs : kGrainMs);
    for (auto& c : vocoder_) c.prepare(latency_);
    advanced_.configure(2, 3072, 768, true);
    const int advanced_extra = latency_ - advanced_.inputLatency() - advanced_.outputLatency();
    advanced_extra_ = std::max(0, advanced_extra);
    for (auto& d : advanced_delay_) d.assign(std::max(1, advanced_extra_), 0.0);
    advanced_pos_ = 0;
    last_semitones_ = 1e9;
    for (auto& d : delay_) d.assign(latency_, 0.0);
    pos_ = 0;
    for (int i = 0; i < 3; ++i) weights_[i] = algorithm_ == i ? 1.0 : 0.0;
    step_ = 1.0 / std::max(1.0, sr * 0.03);
    zero_ = 1.0;
  }
  void set(double semitones) { semitones_ = semitones; }
  // A key-tracked note landed with no glide: move the whole stage there now.
  void snap(double semitones) {
    semitones_ = semitones;
    zero_ = std::fabs(semitones_) < 1e-9 ? 1.0 : 0.0;
    for (auto& c : ch_) c.snap(semitones);
    last_semitones_ = 1e9;  // the next process call refreshes the advanced algorithm
  }
  void set_algorithm(int algorithm) { algorithm_ = std::clamp(algorithm, 0, 2); }
  void settings(double grain, bool lock, double tonal_hz, double formants) {
    grain_ms_ = std::clamp(grain, 10.0, std::min(100.0, (latency_ - 2.0) * 2000.0 / sr_));
    for (auto& v : vocoder_) v.set_phase_lock(lock);
    if (tonal_hz_ != tonal_hz || formants_ != formants) {
      tonal_hz_ = tonal_hz;
      formants_ = formants;
      advanced_.setFormantSemitones(formants_);
      last_semitones_ = 1e9;
    }
  }
  // Empties the delay line (on activation: nothing from before may play).
  void clear() {
    for (auto& c : ch_) c.reset();
    for (auto& c : vocoder_) c.reset();
    advanced_.reset();
    for (auto& d : advanced_delay_) std::fill(d.begin(), d.end(), 0.0);
    advanced_pos_ = 0;
    last_semitones_ = 1e9;
    for (auto& d : delay_) std::fill(d.begin(), d.end(), 0.0);
    pos_ = 0;
    for (int i = 0; i < 3; ++i) weights_[i] = algorithm_ == i ? 1.0 : 0.0;
    zero_ = 1.0;
  }
  // The delay the output has at 0 semitones, in samples.
  int latency() const { return latency_; }
  void process(double& l, double& r) {
    double* samples[] = {&l, &r};
    for (int i = 0; i < 3; ++i) weights_[i] += step_ * ((algorithm_ == i ? 1.0 : 0.0) - weights_[i]);
    const double zero_target = std::fabs(semitones_) < 1e-9 ? 1.0 : 0.0;
    zero_ += step_ * (zero_target - zero_);
    if (std::fabs(zero_ - zero_target) < 1e-9) zero_ = zero_target;
    if (semitones_ != last_semitones_) {
      advanced_.setTransposeSemitones(semitones_, std::clamp(tonal_hz_ / sr_, 0.0, 0.49));
      last_semitones_ = semitones_;
    }
    const double input[] = {l, r};
    double advanced_out[2] = {};
    const double* inputs[] = {&input[0], &input[1]};
    double* outputs[] = {&advanced_out[0], &advanced_out[1]};
    advanced_.process(inputs, 1, outputs, 1);
    for (int i = 0; i < 2; ++i) {
      const double granular = ch_[i].process(input[i], semitones_, grain_ms_, 1.0);
      const int extra = latency_ - dsp::PitchShifter::latency_samples(grain_ms_, sr_);
      const double delayed = extra ? delay_[i][(pos_ + latency_ - extra) % latency_] : granular;
      delay_[i][pos_] = granular;
      const double vocoder = vocoder_[i].process(input[i], semitones_);
      const double advanced = advanced_extra_ ? advanced_delay_[i][advanced_pos_] : advanced_out[i];
      if (advanced_extra_) advanced_delay_[i][advanced_pos_] = advanced_out[i];
      *samples[i] = delayed + (1.0 - zero_) *
                    (weights_[1] * (vocoder - delayed) + weights_[2] * (advanced - delayed));
    }
    if (++pos_ == latency_) pos_ = 0;
    if (advanced_extra_ && ++advanced_pos_ == advanced_extra_) advanced_pos_ = 0;
  }

 private:
  dsp::PitchShifter ch_[2];
  dsp::PhasePitch vocoder_[2];
  signalsmith::stretch::SignalsmithStretch<double> advanced_{1L};
  std::vector<double> delay_[2];
  std::vector<double> advanced_delay_[2];
  int advanced_extra_ = 0, advanced_pos_ = 0;
  double last_semitones_ = 1e9;
  int latency_ = 4096, pos_ = 0, algorithm_ = 0;
  bool prepared_ = false;
  bool rack_ = false;
  double grain_ms_ = kGrainMs, tonal_hz_ = 0.0, formants_ = 0.0;
  double weights_[3] = {1.0, 0.0, 0.0}, step_ = 0.0, zero_ = 1.0;
  double sr_ = 48000.0, semitones_ = 0.0;
};

// The rack version has the same fixed-latency algorithms, but its own mix and no key tracking.
// Dry and bypassed signals are delayed by the same amount as the shifted signal.
struct PitchShiftModule final : Module {
  MasterPitch pitch;
  std::vector<double> dry[2];
  int pos = 0, latency = 0;
  double mix = 1.0, step = 0.0, rate = 0.0;
  void prepare(const ModuleData& d, double sr) override {
    if (rate != sr || dry[0].empty()) {
      pitch.prepare(sr, true);
      latency = pitch.latency();
      for (auto& channel : dry) channel.assign(latency, 0.0);
      rate = sr;
    }
    step = 1.0 / std::max(1.0, sr * 0.003);
    mix = d.enabled ? std::clamp(value(d, 2) * 0.01, 0.0, 1.0) : 0.0;
  }
  void reset(const ModuleData&, double) override {
    pitch.clear();
    for (auto& channel : dry) std::fill(channel.begin(), channel.end(), 0.0);
    pos = 0;
  }
  void process(const ModuleData& d, Frame& f) override {
    pitch.set(std::clamp(value(d, 0), -24.0, 24.0));
    pitch.set_algorithm(std::clamp(static_cast<int>(std::round(d.p[3])), 0, 2));
    pitch.settings(d.p[1], d.p[4] >= 0.5f, d.p[5], d.p[6]);
    const double target = d.enabled ? std::clamp(value(d, 2) * 0.01, 0.0, 1.0) : 0.0;
    mix += std::clamp(target - mix, -step, step);
    const double in[2] = {f.l, f.stereo ? f.r : f.l};
    double l = in[0], r = in[1];
    pitch.process(l, r);
    f.l = dry[0][pos] + mix * (l - dry[0][pos]);
    f.r = dry[1][pos] + mix * (r - dry[1][pos]);
    dry[0][pos] = in[0]; dry[1][pos] = in[1];
    if (++pos == latency) pos = 0;
  }
};

// Resonant peaks at the notes of a chord, in every octave. With FOLLOW on, the root is the note
// being played (the chord type stays); when no note has been played yet, or with FOLLOW off, it is
// the ROOT setting. The last played root is kept after the note ends, so the sound rings out in tune.
struct ChordResonatorModule final : Module {
  dsp::ChordBank bank;
  int followed = -1;  // pitch class of the last note played, or -1

  // The root the chord is built on now.
  int root_of(const ModuleData& d) {
    if (d.p[ui::kChordFollow] >= 0.5f && note >= 0) followed = dsp::pitch_class(note);
    if (d.p[ui::kChordFollow] >= 0.5f && followed >= 0) return followed;
    return dsp::pitch_class(static_cast<int>(std::lround(d.p[ui::kChordRoot])));
  }
  void prepare(const ModuleData&, double sr) override { bank.prepare(sr); }
  void reset(const ModuleData&, double) override {
    bank.reset();
    followed = -1;
  }
  void split() override { bank.split(); }
  void process(const ModuleData& d, Frame& f) override {
    const int root = root_of(d);
    const int chord = dsp::clamp_chord(static_cast<int>(std::lround(d.p[ui::kChordParam])));
    const int mask = dsp::sounding_mask(static_cast<int>(std::lround(d.p[ui::kChordMask])), chord,
                                        d.p[ui::kChordFollow] >= 0.5f, root,
                                        dsp::pitch_class(static_cast<int>(std::lround(d.p[ui::kChordRoot]))));
    const int shape = d.p[ui::kChordShape] >= 0.5f ? 1 : 0;
    const double waterfall = std::clamp(static_cast<double>(d.p[ui::kChordWaterfall]), 0.0, 50.0);
    bank.set(root, chord, mask, value(d, ui::kChordLowCut), std::clamp(value(d, ui::kChordResonance) * 0.01, 0.0, 1.0),
             dsp::db_to_lin(std::clamp(value(d, ui::kChordGain), -24.0, 24.0)), shape, waterfall);
    const double mix = std::clamp(value(d, ui::kChordMix) * 0.01, 0.0, 1.0);
    const double wet_l = bank.process(0, f.l);
    f.l += mix * (wet_l - f.l);
    if (f.stereo) {
      const double wet_r = bank.process(1, f.r);
      f.r += mix * (wet_r - f.r);
    }
  }
};

class Chain {
 public:
  // The note being played (-1 for none); the modules that follow the pitch read it.
  void set_note(int note) { note_ = note; }
  void set_gate_traces(ui::GateTrace* traces) { gate_traces_ = traces; }
  void set_eq_taps(ui::LiveState::EqTap* taps) { eq_taps_ = taps; }
  Chain() {
    for (int t = 0; t < ui::kModuleTypes; ++t) {
      const ModuleType type = static_cast<ModuleType>(t);
      // One spare of each type, for a module that replaces another during a fade.
      for (int i = 0; i <= ui::module_info(type).cap; ++i) pool_[t].push_back(make(type));
    }
    set_rate(48000.0);
  }

  // The sample rate. Load a patch afterwards.
  void set_rate(double sr) {
    sr_ = sr;
    duck_step_ = 1.0 / std::max(16.0, sr * 0.004);
    fade_step_ = 1.0 / std::max(16.0, sr * 0.003);
    master_.prepare(sr);
    // Every pooled module sets up its buffers now, not on the audio thread later.
    for (int t = 0; t < ui::kModuleTypes; ++t) {
      const ModuleData d = ui::make_module(static_cast<ModuleType>(t), 1);
      for (auto& m : pool_[t]) {
        if (!in_use(m.get())) {
          m->prepare(d, sr);
          m->reset(d, sr);
        }
      }
    }
  }

  // A new preset or state: the path switches at once and every module is set up afresh.
  void load(const Patch& p) {
    Path& next = path_[1 - current_];
    pending_ = false;
    next.count = 0;
    if (!plan(p, next)) {
      path_[current_].count = 0;  // every pooled module is free again
      plan(p, next);
    }
    for (int i = 0; i < next.count; ++i) next.node[i].prepare = true;
    current_ = 1 - current_;
    duck_ = 1.0;
    start(p);
  }

  // Silences every module (the last note has ended).
  void reset() {
    if (pending_) commit();
    duck_ = 1.0;
    Path& now = path_[current_];
    for (int i = 0; i < now.count; ++i) now.node[i].module->reset(now.node[i].data, sr_);
    // The master pitch is not cleared: its delay still holds the tail that has yet to play out.
  }

  // The master pitch after the end of the path, for every preset.
  void set_master_pitch(double semitones) { master_.set(semitones); }
  void snap_master_pitch(double semitones) { master_.snap(semitones); }
  void set_master_pitch_algorithm(int algorithm) { master_.set_algorithm(algorithm); }
  void set_master_pitch_settings(double grain, bool phase_lock, double tonality, double formants) {
    master_.settings(grain, phase_lock, tonality, formants);
  }
  void clear_master_pitch() { master_.clear(); }
  // Applied by the plugin after its output level, so a level change lands on the audio as it is
  // generated; the pitch stage delays that audio and nothing else.
  void process_master(double& left, double& right) { master_.process(left, right); }
  // The latency the master pitch adds, in samples (constant for a sample rate).
  int master_latency() const { return master_.latency(); }

  // Follows an edit that has been applied to the patch.
  void apply(const Patch& after, const Edit& e) {
    copy_routes(after);
    if (e.kind >= EditKind::ModAdd) {
      if (e.kind == EditKind::ModRemove || e.kind == EditKind::MacroCapture) route_eqs(true);
      want_control_ = true;
      return;
    }
    if (e.changes_layout()) {
      Path& next = path_[1 - current_];
      if (plan(after, next)) {
        pending_ = true;
      } else {  // out of spare modules: switch without a fade
        load(after);
      }
      want_control_ = true;
      return;
    }
    switch (e.kind) {
      case EditKind::Param:
      case EditKind::Band:
      case EditKind::ModuleOn:
      case EditKind::Curve: {
        const ModuleData* now = ui::find_module(after.rack, e.uid);
        if (!now) return;
        Module* done = nullptr;
        for_each_node([&](Node& n) {
          // During a fade the old path can still hold a removed module whose uid is in use again.
          if (n.data.uid != e.uid || n.data.type != now->type) return;
          if (n.module != done) n.module->changed(n.data, *now, sr_);
          done = n.module;
          n.data = *now;
        });
        if (e.kind == EditKind::Band) {
          route_eqs();
          want_control_ = true;
        }
        break;
      }
      case EditKind::Links:
      case EditKind::RouteSet:
        route_eqs(true);
        want_control_ = true;
        break;
      default:
        break;  // envelopes are read straight from the patch
    }
  }

  // True once after a change that needs the modulation brought up to date at once.
  bool take_control_request() { return std::exchange(want_control_, false); }

  // Adds up the routes for the envelope values and redesigns what they move.
  void control(const Patch& p, const float (&env)[ui::kModSources]) {
    for_each_node([&](Node& n) { std::fill(std::begin(n.module->mod), std::end(n.module->mod), 0.0f); });
    for (int r = 0; r < p.route_count; ++r) {
      const RouteData& route = p.routes[r];
      if (route.target <= 0 || route.source < 0 || route.source >= ui::kModSources) continue;
      const int uid = ui::target_uid(route.target), param = ui::target_param(route.target);
      const float offset = ui::route_offset(p, route, env[route.source]);
      Module* done = nullptr;
      for_each_node([&](Node& n) {
        if (n.data.uid != uid || n.module == done || !ui::modulatable(n.data, param)) return;
        n.module->mod[param] += offset;
        done = n.module;
      });
    }
    Path& now = path_[current_];
    for (int i = 0; i < now.count; ++i) now.node[i].module->control(now.node[i].data, sr_);
  }

  // One sample: the oscillator mix in, the end of the path out.
  void process(double source, double& left, double& right) {
    advance();
    detect(source);
    Frame f{source, source, true};
    finish(f, left, right);
  }

  // One sample of a stereo input (the effects build). With no modules it comes out unchanged.
  void process_stereo(double in_left, double in_right, double& left, double& right) {
    advance();
    detect(0.5 * (in_left + in_right));
    Frame f{in_left, in_right, true};
    finish(f, left, right);
  }

 private:
  // Carries a path change through the fade, and commits it when the output is silent.
  void advance() {
    if (pending_) {
      duck_ -= duck_step_;
      if (duck_ <= 0.0) {
        duck_ = 0.0;
        commit();
      }
    } else if (duck_ < 1.0) {
      duck_ = std::min(1.0, duck_ + duck_step_);
    }
  }

  // The gates listen to the input, wherever they sit.
  void detect(double source) {
    Path& now = path_[current_];
    int slot = 0;
    for (int i = 0; i < now.count; ++i) {
      if (now.node[i].data.type != ModuleType::Gate) continue;
      auto* gate = static_cast<GateModule*>(now.node[i].module);
      gate->trace = gate_traces_ && slot < 4 ? &gate_traces_[slot] : nullptr;
      gate->trace_uid = now.node[i].data.uid;
      ++slot;
      gate->detect(source);
    }
  }

  void finish(Frame& f, double& left, double& right) {
    Path& now = path_[current_];
    int eq_slot = 0;
    for (int i = 0; i < now.count; ++i) {
      Node& node = now.node[i];
      run(node, f);
      // A module with a spectrum shows its output: the EQs and the chord resonator.
      if (eq_taps_ && (node.data.type == ModuleType::Eq || node.data.type == ModuleType::ChordResonator)) {
        auto& tap = eq_taps_[eq_slot++];
        if (tap.uid.load(std::memory_order_relaxed) != node.data.uid) {
          tap.uid.store(0, std::memory_order_release);
          tap.left.reset();
          tap.right.reset();
          tap.uid.store(node.data.uid, std::memory_order_release);
        }
        tap.left.push(static_cast<float>(f.l));
        tap.right.push(static_cast<float>(f.stereo ? f.r : f.l));
      }
    }
    if (eq_taps_)
      for (; eq_slot < ui::kMaxModules; ++eq_slot) eq_taps_[eq_slot].uid.store(0, std::memory_order_relaxed);
    left = f.l;
    right = f.stereo ? f.r : f.l;
    if (duck_ < 1.0) {
      left *= duck_;
      right *= duck_;
    }
  }

  struct Node {
    Module* module = nullptr;
    bool prepare = false;  // set up when the path takes over
    ModuleData data;
  };
  struct Path {
    int count = 0;
    Node node[ui::kMaxModules];
  };

  static std::unique_ptr<Module> make(ModuleType type) {
    switch (type) {
      case ModuleType::Eq: return std::make_unique<EqModule>();
      case ModuleType::Shaper: return std::make_unique<ShaperModule>();
      case ModuleType::Flanger:
      case ModuleType::Delay: return std::make_unique<DelayModule>();
      case ModuleType::Space: return std::make_unique<SpaceModule>();
      case ModuleType::Saturator: return std::make_unique<SaturatorModule<0>>();
      case ModuleType::TubeSat: return std::make_unique<SaturatorModule<1>>();
      case ModuleType::HardClip: return std::make_unique<HardClipModule>();
      case ModuleType::Distortion: return std::make_unique<DistortionModule>();
      case ModuleType::Phaser: return std::make_unique<PhaserModule>();
      case ModuleType::Clipper: return std::make_unique<ClipperModule>();
      case ModuleType::PitchShift: return std::make_unique<PitchShiftModule>();
      case ModuleType::ChordResonator: return std::make_unique<ChordResonatorModule>();
      default: return std::make_unique<GateModule>();
    }
  }

  template <typename F>
  void for_each_node(F&& f) {
    Path& now = path_[current_];
    for (int i = 0; i < now.count; ++i) f(now.node[i]);
    if (!pending_) return;
    Path& next = path_[1 - current_];
    for (int i = 0; i < next.count; ++i) f(next.node[i]);
  }

  bool in_use(const Module* m) {
    bool used = false;
    for_each_node([&](Node& n) { used = used || n.module == m; });
    return used;
  }

  // Lays out a path for the patch's rack in `next` (the path not playing). A module already in
  // the chain under the same uid and type is kept. False if the pool has run out.
  bool plan(const Patch& p, Path& next) {
    const Path& now = path_[current_];
    // What `next` held while it was waiting to take over.
    const Path waiting = pending_ ? next : Path{};
    next.count = 0;
    auto find = [](const Path& path, const ModuleData& d) -> const Node* {
      for (int i = 0; i < path.count; ++i)
        if (path.node[i].data.uid == d.uid && path.node[i].data.type == d.type) return &path.node[i];
      return nullptr;
    };
    for (int i = 0; i < p.rack.count; ++i) {
      const ModuleData& d = p.rack.modules[i];
      Node n;
      n.data = d;
      if (const Node* old = find(waiting, d)) {
        n.module = old->module;
        n.prepare = old->prepare || !ui::same_module(old->data, d);
      } else if (const Node* playing = find(now, d)) {
        n.module = playing->module;
        n.prepare = !ui::same_module(playing->data, d);
      } else {
        for (auto& candidate : pool_[static_cast<int>(d.type)]) {
          bool used = false;
          for (const Path* path : {&now, &waiting, static_cast<const Path*>(&next)})
            for (int k = 0; k < path->count; ++k) used = used || path->node[k].module == candidate.get();
          if (!used) {
            n.module = candidate.get();
            break;
          }
        }
        if (!n.module) return false;
        n.module->reset(d, sr_);  // it may hold a removed module's state
        n.prepare = true;
      }
      next.node[next.count++] = n;
    }
    return true;
  }

  void commit() {
    pending_ = false;
    current_ = 1 - current_;
    start_prepared();
  }

  void start(const Patch& p) {
    copy_routes(p);
    start_prepared();
  }

  void start_prepared() {
    Path& now = path_[current_];
    for (int i = 0; i < now.count; ++i) {
      Node& n = now.node[i];
      if (!n.prepare) continue;
      n.prepare = false;
      n.module->prepare(n.data, sr_);
      n.module->was_stereo = false;
      n.module->fade = n.data.enabled || n.data.type == ModuleType::Gate || n.data.type == ModuleType::PitchShift ? 1.0 : 0.0;
      std::fill(std::begin(n.module->mod), std::end(n.module->mod), 0.0f);
    }
    route_eqs();
    want_control_ = true;
  }

  void copy_routes(const Patch& p) {
    route_count_ = std::clamp(p.route_count, 0, ui::kMaxRoutes);
    std::copy(p.routes, p.routes + route_count_, routes_);
  }

  void route_eqs(bool restore = false) {
    Module* done[ui::kMaxModules * 2];
    int n_done = 0;
    for_each_node([&](Node& n) {
      if (n.data.type != ModuleType::Eq || std::find(done, done + n_done, n.module) != done + n_done) return;
      done[n_done++] = n.module;
      static_cast<EqModule*>(n.module)->route(n.data, routes_, route_count_, sr_, restore);
    });
  }

  void run(Node& n, Frame& f) {
    Module& m = *n.module;
    const bool gate = n.data.type == ModuleType::Gate || n.data.type == ModuleType::PitchShift;
    const double target = gate || n.data.enabled ? 1.0 : 0.0;
    if (target == 0.0 && m.fade <= 0.0) return;
    if (m.fade <= 0.0) {  // coming back: nothing stale rings out
      m.prepare(n.data, sr_);
      m.reset(n.data, sr_);
      if (n.data.type == ModuleType::Eq) route_eqs();
      m.was_stereo = false;
      want_control_ = true;
    }
    m.note = note_;
    if (f.stereo && !m.was_stereo) m.split();
    m.was_stereo = f.stereo;
    if (m.fade == target) {
      m.process(n.data, f);
      return;
    }
    m.fade = target > m.fade ? std::min(target, m.fade + fade_step_) : std::max(target, m.fade - fade_step_);
    const Frame dry = f;
    m.process(n.data, f);
    const double dry_r = dry.stereo ? dry.r : dry.l;
    if (!f.stereo) f.r = f.l;
    f.l = dry.l + (f.l - dry.l) * m.fade;
    f.r = dry_r + (f.r - dry_r) * m.fade;
  }

  std::vector<std::unique_ptr<Module>> pool_[ui::kModuleTypes];
  Path path_[2];
  int current_ = 0;
  bool pending_ = false;  // the other path takes over when the output has faded out
  bool want_control_ = false;
  int note_ = -1;
  ui::GateTrace* gate_traces_ = nullptr;
  ui::LiveState::EqTap* eq_taps_ = nullptr;
  double sr_ = 48000.0, duck_ = 1.0, duck_step_ = 0.005, fade_step_ = 0.007;
  RouteData routes_[ui::kMaxRoutes] = {};
  int route_count_ = 0;
  MasterPitch master_;
};

}  // namespace zaagbaker::rack
