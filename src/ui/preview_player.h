// Plays a preset's audio preview through the plugin's output. The editor hands over decoded audio;
// the audio thread picks it up without waiting, locking or allocating.
#pragma once

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <memory>
#include <mutex>
#include <vector>

#include "dsp/sample_wav.h"

namespace zaagbaker::ui {

class PreviewPlayer {
 public:
  // ---- Editor side ----
  // Starts a clip from its beginning, replacing what plays. A looping clip goes round until stop().
  void play(std::shared_ptr<const dsp::SampleWav> clip, bool loop = false) { publish(std::move(clip), loop); }
  void stop() { publish(nullptr, false); }
  // A clip has been handed over and has not played to its end.
  bool active() const {
    std::lock_guard<std::mutex> lock(mu_);
    return !items_.empty() && items_.back()->clip && ended_.load(std::memory_order_acquire) != items_.back()->generation;
  }
  // The audio thread has taken the newest hand-over: sound is being made.
  bool heard() const {
    std::lock_guard<std::mutex> lock(mu_);
    return !items_.empty() && seen_.load(std::memory_order_acquire) == items_.back()->generation;
  }
  // How far the clip is, 0..1.
  float position() const { return position_.load(std::memory_order_relaxed); }

  // ---- Audio thread ----
  void mix(float* left, float* right, int frames, double rate, float gain) {
    const Item* item = current_.load(std::memory_order_acquire);
    if (!item) return;
    if (item->generation != playing_) {
      playing_ = item->generation;
      at_ = 0.0;
      position_.store(0.0f, std::memory_order_relaxed);
      seen_.store(item->generation, std::memory_order_release);
    }
    const dsp::SampleWav* clip = item->clip.get();
    if (!clip || ended_.load(std::memory_order_relaxed) == playing_) return;
    const int channels = clip->channels;
    const std::size_t length = channels ? clip->samples.size() / channels : 0;
    const double step = rate > 0 ? clip->sample_rate / rate : 1.0;
    const bool loop = item->loop && length > 1;
    for (int i = 0; i < frames; ++i, at_ += step) {
      // Going round: the end runs on into the beginning, with the picture between them interpolated too.
      if (loop && at_ >= static_cast<double>(length)) at_ -= static_cast<double>(length) * std::floor(at_ / static_cast<double>(length));
      auto a = static_cast<std::size_t>(at_);
      if (!loop && a + 1 >= length) {
        ended_.store(playing_, std::memory_order_release);
        position_.store(1.0f, std::memory_order_relaxed);
        return;
      }
      if (a >= length) a = length - 1;
      const std::size_t b = loop ? (a + 1) % length : a + 1;
      const float t = static_cast<float>(at_ - static_cast<double>(a));
      auto read = [&](int channel) {
        const float x = clip->samples[a * channels + channel], y = clip->samples[b * channels + channel];
        return (x + (y - x) * t) * gain;
      };
      const float l = read(0), r = channels > 1 ? read(1) : l;
      if (left == right) {
        left[i] += 0.5f * (l + r);
      } else {
        left[i] += l;
        right[i] += r;
      }
    }
    position_.store(static_cast<float>(at_ / static_cast<double>(length)), std::memory_order_relaxed);
  }

 private:
  struct Item {
    uint64_t generation;
    std::shared_ptr<const dsp::SampleWav> clip;
    bool loop;
  };
  void publish(std::shared_ptr<const dsp::SampleWav> clip, bool loop) {
    std::lock_guard<std::mutex> lock(mu_);
    items_.push_back(std::make_unique<Item>(Item{++generation_, std::move(clip), loop}));
    position_.store(0.0f, std::memory_order_relaxed);
    current_.store(items_.back().get(), std::memory_order_release);
    // What the audio thread can no longer be using goes: anything older than what it last took.
    const uint64_t seen = seen_.load(std::memory_order_acquire);
    items_.erase(std::remove_if(items_.begin(), items_.end() - 1,
                                [seen](const std::unique_ptr<Item>& i) { return i->generation < seen; }),
                 items_.end() - 1);
  }

  mutable std::mutex mu_;  // between editor calls only
  std::vector<std::unique_ptr<Item>> items_;
  std::atomic<const Item*> current_{nullptr};
  std::atomic<uint64_t> seen_{0}, ended_{0};
  std::atomic<float> position_{0.0f};
  uint64_t generation_ = 0;
  uint64_t playing_ = 0;  // audio thread
  double at_ = 0.0;       // audio thread, in the clip's frames
};

}  // namespace zaagbaker::ui
