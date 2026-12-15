// The pitch baker's samples: how a render is resampled to its pitch, and how the result plays.
// A key plays four beats and then repeats the fourth until it is let go.
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

namespace zaagbaker::dsp {

// How far a bake reaches from its anchor key, in semitones, either way. Slot i of a bake is the
// key i - kBakeMaxReach semitones from the anchor.
inline constexpr int kBakeMaxReach = 12;
inline constexpr int kBakeSlots = 2 * kBakeMaxReach + 1;

// Each slot is interleaved stereo, or null where the key is not baked yet.
struct BakeAudio {
  double sample_rate = 0.0;
  double beat = 0.0;  // frames per beat, not rounded: the loop keeps time with the host
  int beats = 0;
  std::array<std::shared_ptr<const std::vector<float>>, kBakeSlots> keys{};
};

// What the audio thread plays. It does not change once published.
struct BakeSet {
  uint64_t generation = 0;
  uint64_t epoch = 0;  // which loaded sound it belongs to
  std::shared_ptr<const BakeAudio> audio;
};

// Reads interleaved stereo `in` at `ratio` frames per output frame, through a windowed sinc that
// removes what the new rate cannot hold.
inline std::vector<float> resample_stereo(const std::vector<float>& in, double ratio, std::size_t frames) {
  constexpr int kZeros = 32, kSteps = 512;
  constexpr double kPi = 3.14159265358979323846;
  std::vector<float> out(frames * 2, 0.0f);
  const auto have = static_cast<std::ptrdiff_t>(in.size() / 2);
  if (ratio == 1.0) {  // the same audio, to the bit
    std::copy_n(in.begin(), std::min(in.size(), out.size()), out.begin());
    return out;
  }
  std::vector<double> kernel(kZeros * kSteps + 2, 0.0);  // one half, Blackman-Harris windowed
  for (int i = 0; i <= kZeros * kSteps; ++i) {
    const double x = static_cast<double>(i) / kSteps;
    const double w = kPi * x / kZeros;
    const double window = 0.35875 + 0.48829 * std::cos(w) + 0.14128 * std::cos(2 * w) + 0.01168 * std::cos(3 * w);
    kernel[i] = (i == 0 ? 1.0 : std::sin(kPi * x) / (kPi * x)) * window;
  }
  const double cutoff = std::min(1.0, 1.0 / ratio) * 0.97;
  const double reach = kZeros / cutoff;
  for (std::size_t i = 0; i < frames; ++i) {
    const double at = static_cast<double>(i) * ratio;
    const auto first = std::max<std::ptrdiff_t>(0, static_cast<std::ptrdiff_t>(std::ceil(at - reach)));
    const auto last = std::min(have - 1, static_cast<std::ptrdiff_t>(std::floor(at + reach)));
    double left = 0.0, right = 0.0;
    for (std::ptrdiff_t k = first; k <= last; ++k) {
      const double x = std::fabs(at - static_cast<double>(k)) * cutoff * kSteps;
      const auto step = static_cast<std::size_t>(x);
      if (step >= static_cast<std::size_t>(kZeros * kSteps)) continue;
      const double h = kernel[step] + (kernel[step + 1] - kernel[step]) * (x - static_cast<double>(step));
      left += in[2 * k] * h;
      right += in[2 * k + 1] * h;
    }
    out[2 * i] = static_cast<float>(left * cutoff);
    out[2 * i + 1] = static_cast<float>(right * cutoff);
  }
  return out;
}

// One key at a time. It holds no pointer into a set, so a new set can replace the old one while a
// key is down. Everything here is safe on the audio thread.
class BakePlayer {
 public:
  static constexpr double kFadeSeconds = 0.003;  // on release, retrigger and across the loop

  void start(int slot) {
    stop();
    head_ = {slot, 0.0, 1.0};
  }
  void stop() {
    if (head_.key < 0) return;
    tail_ = head_;
    head_ = Head{};
  }
  void kill() { head_ = tail_ = Head{}; }
  bool playing() const { return head_.key >= 0; }

  // The next frame, added to left and right. A key whose sample is not ready is silent, but its
  // time still runs, so it comes in at the right place.
  void render(const BakeAudio* audio, double sr, double& left, double& right) {
    if (head_.key >= 0) {
      add(audio, sr, head_, 1.0, left, right);
      head_.age += 1.0;
    }
    if (tail_.key >= 0) {
      add(audio, sr, tail_, tail_.fade, left, right);
      tail_.age += 1.0;
      tail_.fade -= 1.0 / std::max(1.0, kFadeSeconds * sr);
      if (tail_.fade <= 0.0) tail_ = Head{};
    }
  }

 private:
  struct Head {
    int key = -1;      // the slot
    double age = 0.0;  // frames since the key went down
    double fade = 1.0;
  };

  static double read(const std::vector<float>& s, double at, int channel) {
    const auto i = static_cast<std::size_t>(std::max(0.0, at));
    if (2 * (i + 1) + 1 >= s.size()) return 0.0;
    const double t = std::max(0.0, at) - static_cast<double>(i);
    return s[2 * i + channel] + (s[2 * (i + 1) + channel] - s[2 * i + channel]) * t;
  }

  static void add(const BakeAudio* audio, double sr, const Head& h, double gain, double& left, double& right) {
    if (!audio || audio->sample_rate != sr || h.key < 0 || h.key >= kBakeSlots || audio->beat <= 0.0) return;
    const auto& samples = audio->keys[static_cast<std::size_t>(h.key)];
    if (!samples) return;
    const std::vector<float>& s = *samples;
    const double beat = audio->beat, end = beat * audio->beats, loop = end - beat;
    const double at = h.age < end ? h.age : loop + std::fmod(h.age - loop, beat);
    // The end of the beat gives way to what led into it, so the jump back has no step.
    const double width = std::min(kFadeSeconds * sr, beat / 4.0);
    const double blend = std::clamp((at - (end - width)) / width, 0.0, 1.0);
    for (int c = 0; c < 2; ++c) {
      double v = read(s, at, c);
      if (blend > 0.0) v += (read(s, at - beat, c) - v) * blend;
      (c == 0 ? left : right) += v * gain;
    }
  }

  Head head_, tail_;
};

}  // namespace zaagbaker::dsp
