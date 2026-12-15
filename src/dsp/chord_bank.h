// A bank of narrow resonant peaks tuned to a set of notes.
//
// Every note of the chord is placed at each of its octaves between a low and a high limit, so a
// C major chord gives peaks at every C, E and G across the spectrum. A custom chord takes its notes
// from a 12-bit mask instead. Each peak is either a band-pass filter or a short feedback comb, and
// they all run in parallel: whatever lies near a peak rings, the rest is dropped.
//
// The peaks glide to a new place when the chord, root or note set changes, so nothing clicks and
// what is ringing carries on through it. A waterfall delays each note of the chord a little more
// than the one before it, so the notes sound one after another.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <iterator>
#include <vector>

namespace zaagbaker::dsp {

// ---- Chords ----

inline constexpr int kChordTypes = 14;            // the named chords
inline constexpr int kChordCustom = kChordTypes;  // the notes switched on in the module's mask
inline constexpr int kChordMaxTones = 12;         // a custom chord can hold every note
inline constexpr int kChordMaskBits = 0xFFF;      // one bit per pitch class, C first

struct ChordInfo {
  const char* name;
  int tones;
  int semitones[5];  // above the root (named chords only)
};

// The values are saved (by index): add new chords before the custom one, and keep it last.
inline constexpr ChordInfo kChords[kChordTypes + 1] = {
    {"Major", 3, {0, 4, 7}},
    {"Minor", 3, {0, 3, 7}},
    {"Sus2", 3, {0, 2, 7}},
    {"Sus4", 3, {0, 5, 7}},
    {"Diminished", 3, {0, 3, 6}},
    {"Augmented", 3, {0, 4, 8}},
    {"Dominant 7", 4, {0, 4, 7, 10}},
    {"Major 7", 4, {0, 4, 7, 11}},
    {"Minor 7", 4, {0, 3, 7, 10}},
    {"Add 9", 4, {0, 4, 7, 14}},
    {"Major 9", 5, {0, 4, 7, 11, 14}},
    {"Minor 9", 5, {0, 3, 7, 10, 14}},
    {"Sixth", 4, {0, 4, 7, 9}},
    {"Power", 2, {0, 7}},
    {"Custom", 0, {}},
};

inline int clamp_chord(int chord) { return std::clamp(chord, 0, kChordCustom); }
inline int pitch_class(int note) { return ((note % 12) + 12) % 12; }

inline const char* note_name(int pc) {
  static constexpr const char* kNames[12] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
  return kNames[pitch_class(pc)];
}

inline double midi_to_hz(double note) { return 440.0 * std::pow(2.0, (note - 69.0) / 12.0); }

// A mask turned by `by` semitones: bit n moves to bit n + by (mod 12).
inline int rotate_mask(int mask, int by) {
  mask &= kChordMaskBits;
  by = pitch_class(by);
  return ((mask << by) | (mask >> (12 - by))) & kChordMaskBits;
}

// The pitch classes a chord sounds, lowest first. Returns how many.
inline int chord_pitch_classes(int root, int chord, int mask, int (&out)[kChordMaxTones]) {
  chord = clamp_chord(chord);
  int n = 0;
  if (chord == kChordCustom) {
    for (int pc = 0; pc < 12; ++pc)
      if ((mask >> pc) & 1) out[n++] = pc;
    return n;
  }
  const ChordInfo& c = kChords[chord];
  for (int t = 0; t < c.tones; ++t) out[n++] = pitch_class(root + c.semitones[t]);
  return n;
}

// The mask a custom chord sounds. With FOLLOW on, its notes move with the played root, by the same
// distance the played root is from the ROOT setting; the notes then keep their shape.
inline int sounding_mask(int mask, int chord, bool follow, int root_played, int root_setting) {
  mask &= kChordMaskBits;
  if (clamp_chord(chord) != kChordCustom || !follow) return mask;
  return rotate_mask(mask, pitch_class(root_played) - pitch_class(root_setting));
}

// ---- Where the peaks go ----

inline constexpr int kChordOctaves = 10;  // octaves one note can fill between 20 Hz and 12 kHz
inline constexpr int kChordSlots = kChordMaxTones * kChordOctaves;

// The frequency of every peak of a chord between low and high (Hz). A note's octaves fill
// consecutive slots from the lowest; a slot that is not used holds 0.
inline void chord_slots(int root, int chord, int mask, double low, double high, double (&freq)[kChordSlots]) {
  std::fill(std::begin(freq), std::end(freq), 0.0);
  int pcs[kChordMaxTones];
  const int tones = chord_pitch_classes(root, chord, mask, pcs);
  low = std::max(low, 1.0);
  const int lowest = static_cast<int>(std::ceil(69.0 + 12.0 * std::log2(low / 440.0) - 1e-9));
  for (int t = 0; t < tones; ++t) {
    int note = lowest + pitch_class(pcs[t] - lowest);
    for (int o = 0; o < kChordOctaves; ++o, note += 12) {
      const double hz = midi_to_hz(note);
      if (hz > high) break;
      freq[t * kChordOctaves + o] = hz;
    }
  }
}

// ---- The bank ----

// The sample `delay` samples before `pos` in a ring of `len`, interpolated.
inline double ring_read(const double* ring, int len, int pos, double delay) {
  double at = pos - delay;
  at -= std::floor(at / len) * len;
  int i0 = static_cast<int>(at);
  i0 = std::min(i0, len - 1);
  const int i1 = i0 + 1 == len ? 0 : i0 + 1;
  const double f = at - i0;
  return ring[i0] + f * (ring[i1] - ring[i0]);
}

class ChordBank {
 public:
  static constexpr double kMaxWaterfallMs = 50.0;  // the most a note is delayed, per step
  static constexpr double kCombMinHz = 60.0;       // lower peaks are tuned to this, as a comb

  // Resonance 0..1 as a Q, from broad (2) to very narrow (500).
  static double q_of(double resonance) { return 2.0 * std::pow(250.0, std::clamp(resonance, 0.0, 1.0)); }

  void prepare(double sr) {
    sr_ = sr;
    block_gain_ = 1.0 - std::exp(-static_cast<double>(kBlock) / (std::max(sr, 8000.0) * 0.003));
    comb_len_ = static_cast<int>(sr / kCombMinHz) + 8;
    comb_[0].assign(static_cast<std::size_t>(kChordSlots) * comb_len_, 0.0);
    comb_[1] = comb_[0];
    int hist = 1;
    while (hist < static_cast<int>(0.6 * sr) + 64) hist <<= 1;  // room for the whole waterfall
    hist_len_ = hist;
    hist_[0].assign(static_cast<std::size_t>(hist_len_), 0.0);
    hist_[1] = hist_[0];
    reset();
    for (double& f : target_freq_) f = 0.0;
    for (Peak& p : peak_) p = Peak{};
    configured_ = false;
  }

  // Silences the ringing. The peaks stay where they are.
  void reset() {
    for (auto& channel : state_)
      for (auto& s : channel) s = State{};
    for (int c = 0; c < 2; ++c) {
      std::fill(comb_[c].begin(), comb_[c].end(), 0.0);
      std::fill(hist_[c].begin(), hist_[c].end(), 0.0);
      comb_pos_[c] = hist_pos_[c] = 0;
    }
    std::fill(std::begin(comb_live_), std::end(comb_live_), false);
    counter_ = 0;
    active_ = 0;
  }

  // The second channel takes the first one's ringing, when the signal turns stereo.
  void split() {
    std::copy(std::begin(state_[0]), std::end(state_[0]), std::begin(state_[1]));
    comb_[1] = comb_[0];
    hist_[1] = hist_[0];
    comb_pos_[1] = comb_pos_[0];
    hist_pos_[1] = hist_pos_[0];
  }

  // The chord (or the custom mask), the root and the sound of the peaks. gain is linear and
  // applies to the wet signal. shape: 0 band-pass peaks, 1 combs. waterfall_ms: the delay between
  // one note of the chord and the next. The same arguments change nothing.
  void set(int root, int chord, int mask, double low_hz, double resonance, double gain, int shape, double waterfall_ms) {
    root = pitch_class(root);
    chord = clamp_chord(chord);
    mask &= kChordMaskBits;
    const double high = std::min(12000.0, 0.45 * sr_);
    low_hz = std::clamp(low_hz, 20.0, 0.45 * high);
    resonance = std::clamp(resonance, 0.0, 1.0);
    shape = shape ? 1 : 0;
    waterfall_ms = std::clamp(waterfall_ms, 0.0, kMaxWaterfallMs);
    if (configured_ && root == root_ && chord == chord_ && mask == mask_ && low_hz == low_ &&
        resonance == resonance_ && gain == gain_ && shape == shape_ && waterfall_ms == waterfall_ms_)
      return;
    const bool first = !configured_;
    const bool new_shape = !first && shape != shape_;
    configured_ = true;
    root_ = root, chord_ = chord, mask_ = mask, low_ = low_hz, resonance_ = resonance, gain_ = gain;
    shape_ = shape, waterfall_ms_ = waterfall_ms;
    wf_samples_ = waterfall_ms * 0.001 * sr_;
    comb_g_ = 0.55 + 0.44 * resonance;
    double freq[kChordSlots];
    chord_slots(root, chord, mask, low_hz, high, freq);
    q_target_ = q_of(resonance);
    // A narrow peak passes less of a broad sound; this keeps the level of a noisy input the same
    // whatever the resonance, so only a tone on a peak is louder for it.
    double compensate = std::sqrt(q_target_ / 8.0) * gain;
    // Combs are not narrow: every one passes a share of the input at its harmonics too. Their
    // level is shared between the peaks, so a chord of many notes is not louder than a few.
    int peaks = 0;
    for (const double f : freq) peaks += f > 0.0;
    if (shape && peaks > 0) compensate /= std::sqrt(static_cast<double>(peaks));
    for (int i = 0; i < kChordSlots; ++i) {
      target_freq_[i] = freq[i];
      Peak& p = peak_[i];
      // A slot that was off starts where its peak is, so it fades in and does not sweep up.
      if (freq[i] > 0.0 && (p.freq <= 0.0 || first)) p.freq = freq[i];
      const double tilt = freq[i] > 2000.0 ? std::sqrt(2000.0 / freq[i]) : 1.0;  // eases the top
      target_amp_[i] = freq[i] > 0.0 ? compensate * tilt : 0.0;
    }
    if (first || new_shape) {
      // A new kind of peak starts from silence: its state is not the other kind's.
      reset();
      q_ = q_target_;
      for (int i = 0; i < kChordSlots; ++i) {
        peak_[i].amp = 0.0;
        design(peak_[i]);
      }
    }
  }

  // One sample of one channel (0 or 1), the wet signal only.
  double process(int channel, double x) {
    if (channel == 0 && counter_-- <= 0) {
      counter_ = kBlock - 1;
      update();
    }
    const int hmask = hist_len_ - 1;
    int& hp = hist_pos_[channel];
    double* hist = hist_[channel].data();
    hist[hp] = x;
    double* comb = comb_[channel].data();
    const int cp = comb_pos_[channel];
    double out = 0.0;
    State* s = state_[channel];
    for (int i = 0; i < active_; ++i) {
      const int slot = order_[i];
      const Peak& p = peak_[slot];
      // The waterfall: a note's peaks hear the input as it was a little while ago.
      const int tone = slot / kChordOctaves;
      const int lag = std::min(hmask, static_cast<int>(std::lround(tone * wf_samples_)));
      const double xin = hist[(hp - lag) & hmask];
      if (shape_ == 0) {
        State& st = s[slot];
        const double v3 = xin - st.ic2;
        const double v1 = p.a1 * st.ic1 + p.a2 * v3;
        const double v2 = st.ic2 + p.a2 * st.ic1 + p.a3 * v3;
        st.ic1 = 2.0 * v1 - st.ic1;
        st.ic2 = 2.0 * v2 - st.ic2;
        out += p.amp * p.k * v1;
      } else {
        // A feedback comb: its delay is one period of the peak.
        const double delay = std::clamp(sr_ / p.freq, 2.0, comb_len_ - 3.0);
        double* ring = comb + static_cast<std::size_t>(slot) * comb_len_;
        const double y = xin + comb_g_ * ring_read(ring, comb_len_, cp, delay);
        ring[cp] = y;
        out += p.amp * (1.0 - comb_g_) * y;
      }
    }
    hp = (hp + 1) & hmask;
    comb_pos_[channel] = (cp + 1) % comb_len_;
    return out;
  }

  // The peaks as they are now (for drawing): frequency in Hz, or 0 where a slot is unused.
  double slot_freq(int i) const { return target_freq_[i]; }
  double q() const { return q_target_; }

 private:
  static constexpr int kBlock = 16;  // samples between coefficient updates
  static constexpr double kSnap = 1e-9;  // how near a glide gets before it lands exactly

  struct Peak {
    double freq = 0.0, amp = 0.0;
    double k = 1.0, a1 = 0.0, a2 = 0.0, a3 = 0.0;
  };
  struct State {
    double ic1 = 0.0, ic2 = 0.0;
  };

  // A topology-preserving state-variable filter: its state stays valid while the frequency moves.
  void design(Peak& p) const {
    if (p.freq <= 0.0) return;
    const double g = std::tan(3.14159265358979323846 * std::min(p.freq, 0.49 * sr_) / sr_);
    p.k = 1.0 / q_;
    p.a1 = 1.0 / (1.0 + g * (g + p.k));
    p.a2 = g * p.a1;
    p.a3 = g * p.a2;
  }

  // Moves the peaks a step toward their targets, and picks the ones that still sound.
  void update() {
    q_ += (q_target_ - q_) * block_gain_;
    if (std::fabs(q_target_ - q_) < kSnap * q_target_) q_ = q_target_;
    active_ = 0;
    for (int i = 0; i < kChordSlots; ++i) {
      Peak& p = peak_[i];
      const double want = target_freq_[i];
      if (want > 0.0 && p.freq > 0.0 && p.freq != want) {
        p.freq *= std::pow(want / p.freq, block_gain_);
        if (std::fabs(p.freq - want) < kSnap * want) p.freq = want;
      }
      p.amp += (target_amp_[i] - p.amp) * block_gain_;
      if (std::fabs(target_amp_[i] - p.amp) < kSnap * std::max(target_amp_[i], 1e-3)) p.amp = target_amp_[i];
      if (shape_ == 1) {
        // A comb sounds while it has a level. Its line starts empty when it comes back.
        const bool on = p.freq > 0.0 && p.amp > 0.0;
        if (on && !comb_live_[i]) {
          for (int c = 0; c < 2; ++c)
            std::fill(comb_[c].begin() + static_cast<std::ptrdiff_t>(i) * comb_len_,
                      comb_[c].begin() + static_cast<std::ptrdiff_t>(i + 1) * comb_len_, 0.0);
        }
        comb_live_[i] = on;
        if (!on) continue;
        order_[active_++] = i;
        continue;
      }
      bool ringing = false;
      for (auto& channel : state_) {
        State& st = channel[i];
        if (std::fabs(st.ic1) + std::fabs(st.ic2) < 1e-18) st = State{};  // no denormals
        else ringing = true;
      }
      if (p.freq <= 0.0 || (p.amp == 0.0 && !ringing)) continue;
      design(p);
      order_[active_++] = i;
    }
  }

  double sr_ = 48000.0, block_gain_ = 0.01;
  bool configured_ = false;
  int root_ = 0, chord_ = 0, mask_ = 0, shape_ = 0;
  double low_ = 0.0, resonance_ = 0.0, gain_ = 0.0, waterfall_ms_ = 0.0;
  double q_ = 8.0, q_target_ = 8.0;
  double comb_g_ = 0.6, wf_samples_ = 0.0;
  Peak peak_[kChordSlots];
  double target_freq_[kChordSlots] = {};
  double target_amp_[kChordSlots] = {};
  State state_[2][kChordSlots];
  std::vector<double> comb_[2];
  std::vector<double> hist_[2];
  int comb_len_ = 1, hist_len_ = 1;
  int comb_pos_[2] = {0, 0}, hist_pos_[2] = {0, 0};
  bool comb_live_[kChordSlots] = {};
  int order_[kChordSlots] = {};
  int active_ = 0, counter_ = 0;
};

}  // namespace zaagbaker::dsp
