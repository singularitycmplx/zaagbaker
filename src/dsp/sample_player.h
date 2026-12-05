// Plays a decoded sample once per trigger. A new trigger restarts it, crossfading from the
// play it cuts off over a few milliseconds. Everything here is safe on the audio thread.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>

#include "dsp/sample_wav.h"

namespace zaagbaker::dsp {

class SamplePlayer {
 public:
  static constexpr double kFadeInSeconds = 0.0005;
  static constexpr double kFadeOutSeconds = 0.003;  // of a play that is cut off
  static constexpr double kEndSeconds = 0.002;      // the fade into the end of the file
  // Triggers closer together than this are one (a note that starts on a beat).
  static constexpr double kSameSeconds = 0.002;

  // Starts the sample from its beginning.
  void trigger(const SampleWav* wav, double velocity, double sr) {
    if (!wav || wav->samples.empty()) return;
    if (head_.wav == wav && head_.age < kSameSeconds * sr) {
      head_.velocity = velocity;
      return;
    }
    stop();
    head_ = Head{};
    head_.wav = wav;
    head_.velocity = velocity;
  }

  // Fades out what is playing.
  void stop() {
    if (!head_.wav) return;
    tail_ = head_;
    tail_.fading = 1.0;
    head_ = Head{};
  }

  // Silences at once.
  void kill() { head_ = tail_ = Head{}; }

  // Drops every play whose sample `keep` refuses (the sample is about to go away).
  template <typename F>
  void drop_unless(F&& keep) {
    if (head_.wav && !keep(head_.wav)) head_ = Head{};
    if (tail_.wav && !keep(tail_.wav)) tail_ = Head{};
  }

  bool active() const { return head_.wav || tail_.wav; }
  // The sample being played, apart from one that is fading out. Null if none.
  const SampleWav* playing() const { return head_.wav; }
  float position() const {
    if (!head_.wav) return -1.0f;
    const auto frames = head_.wav->samples.size() / head_.wav->channels;
    return frames ? static_cast<float>(head_.position / frames) : -1.0f;
  }

  // The next output sample, added to left and right. `speed` is the playback rate relative to
  // the file's own pitch.
  void render(double speed, double sr, double& left, double& right, double end = 1.0) {
    render_head(head_, speed, sr, left, right, end);
    render_head(tail_, speed, sr, left, right, end);
  }

 private:
  struct Head {
    const SampleWav* wav = nullptr;  // null: idle
    double position = 0.0;           // in frames of the file
    double age = 0.0;                // output samples since the trigger
    double velocity = 0.0;
    double fading = -1.0;            // from 1 down to 0 once cut off; -1 while not
  };

  // Four-point interpolation; beyond either end the file is silent.
  static double read(const SampleWav& w, std::size_t channel, double position) {
    const auto frames = static_cast<std::ptrdiff_t>(w.samples.size() / w.channels);
    const auto i = static_cast<std::ptrdiff_t>(position);
    const double t = position - static_cast<double>(i);
    auto at = [&](std::ptrdiff_t k) -> double {
      return k < 0 || k >= frames ? 0.0 : w.samples[static_cast<std::size_t>(k) * w.channels + channel];
    };
    if (t == 0.0) return at(i);
    const double a = at(i - 1), b = at(i), c = at(i + 1), d = at(i + 2);
    return b + 0.5 * t * (c - a + t * (2.0 * a - 5.0 * b + 4.0 * c - d + t * (3.0 * (b - c) + d - a)));
  }

  static void render_head(Head& h, double speed, double sr, double& left, double& right, double end) {
    if (!h.wav) return;
    const SampleWav& w = *h.wav;
    const double frames = static_cast<double>(w.samples.size() / w.channels) * std::clamp(end, 0.0, 1.0);
    const double step = std::clamp(speed * w.sample_rate / sr, 1e-4, 256.0);
    if (h.position >= frames) {
      h = Head{};
      return;
    }
    double gain = h.velocity;
    gain *= std::min(1.0, (h.age + 1.0) / std::max(1.0, kFadeInSeconds * sr));
    gain *= std::min(1.0, (frames - h.position) / step / std::max(1.0, kEndSeconds * sr));
    if (h.fading >= 0.0) {
      gain *= h.fading;
      h.fading -= 1.0 / std::max(1.0, kFadeOutSeconds * sr);
    }
    const double l = read(w, 0, h.position);
    const double r = w.channels > 1 ? read(w, 1, h.position) : l;
    left += l * gain;
    right += r * gain;
    h.position += step;
    h.age += 1.0;
    if (h.position >= frames || (h.fading != -1.0 && h.fading <= 0.0)) h = Head{};
  }

  Head head_, tail_;
};

}  // namespace zaagbaker::dsp
