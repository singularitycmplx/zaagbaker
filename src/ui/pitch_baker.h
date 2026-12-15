// Makes the pitch baker's samples on a worker thread. The audio thread says which keys it wants and
// picks up the newest result without waiting or allocating; until a new one is ready the previous
// one stays.
//
// A key's sample depends only on how far it is from the anchor, and on the sound. So keys that
// are already made serve every block that reaches them: moving or widening the keys only makes the
// new ones. A change to the sound makes them all again.
#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#include "dsp/bake_player.h"
#include "rack/patch_io.h"
#include "rack/pitch_bake.h"

namespace zaagbaker::ui {

class PitchBaker {
 public:
  // Renders `frames` of interleaved stereo: `note` held at `bpm` from the first frame, with the
  // plugin's own delay taken off. `progress` goes from 0 towards 1 as it runs.
  using Render = std::function<bool(const Patch& patch, int note, double sr, double bpm, std::size_t frames,
                                    std::vector<float>& out, const std::atomic<bool>& stop,
                                    std::atomic<float>& progress)>;

  ~PitchBaker() { stop(); }

  // Not for the audio thread, as stop().
  void start(Render render) {
    if (thread_.joinable()) return;
    render_ = std::move(render);
    stop_.store(false);
    thread_ = std::thread([this] { run(); });
  }
  void stop() {
    if (!thread_.joinable()) return;
    stop_.store(true);
    wake_.notify_all();
    thread_.join();
    busy_.store(false);
  }

  // For the display: whether keys are being made, and how far each slot is (see dsp::BakeAudio).
  bool busy() const { return busy_.load(std::memory_order_relaxed); }
  float progress(int slot) const {
    return progress_[static_cast<std::size_t>(slot)].load(std::memory_order_relaxed);
  }

  // Audio thread: what is wanted now. `enabled` false drops the samples. False if the worker was
  // busy with the mailbox: ask again next block. Offline processing waits for it instead.
  bool request(const Patch& patch, const BakeBlock& block, double sr, double bpm, uint64_t epoch, bool enabled,
               bool offline) {
    std::unique_lock<std::mutex> lock(mutex_, std::defer_lock);
    if (offline) lock.lock();
    else if (!lock.try_lock()) return false;
    if (enabled) wanted_.patch = patch;
    wanted_.block = block;
    wanted_.sample_rate = sr;
    wanted_.bpm = bpm;
    wanted_.epoch = epoch;
    wanted_.enabled = enabled;
    ++asked_;
    return true;
  }

  // Audio thread, at the start of a block: the newest set, or null. Valid until the next call.
  const dsp::BakeSet* acquire() {
    const dsp::BakeSet* set = published_.load(std::memory_order_acquire);
    if (set) seen_.store(set->generation, std::memory_order_release);
    return set;
  }

  // Waits until the last request is done. For offline processing only.
  void wait() {
    std::unique_lock<std::mutex> lock(mutex_);
    if (!thread_.joinable()) return;
    ++waiting_;
    wake_.notify_all();
    done_.wait(lock, [this] { return stop_.load() || finished_ == asked_; });
    --waiting_;
  }

  // UI thread: retain a completed set only if it still matches the current editor patch and keys.
  std::shared_ptr<const dsp::BakeAudio> snapshot(const Patch& patch, const BakeBlock& block) {
    const auto source = write_patch(bake_source(patch));
    std::lock_guard<std::mutex> lock(mutex_);
    if (finished_ != asked_ || !wanted_.enabled || wanted_.block != block ||
        source != write_patch(bake_source(wanted_.patch))) return {};
    return snapshot_;
  }

 private:
  struct Request {
    Patch patch{};
    BakeBlock block;
    double sample_rate = 0.0, bpm = 0.0;
    uint64_t epoch = 0;
    bool enabled = false;
  };
  using Clock = std::chrono::steady_clock;
  using Key = std::shared_ptr<const std::vector<float>>;
  // Changes come in runs (a knob being turned): render once they stop.
  static constexpr auto kSettle = std::chrono::milliseconds(150);

  // Everything the samples depend on, except which keys are wanted.
  static std::vector<uint8_t> source_of(const Request& r) {
    std::vector<uint8_t> from = write_patch(bake_source(r.patch));
    io::put(from, static_cast<float>(r.sample_rate));
    io::put(from, static_cast<float>(r.bpm));
    return from;
  }
  static bool usable(const Request& r) {
    return r.enabled && r.sample_rate > 0.0 && r.bpm > 1.0 && bake_block_problem(r.patch, r.block) == nullptr;
  }
  static int first_slot(const BakeBlock& b) { return kBakeMaxReach - b.below; }
  static int last_slot(const BakeBlock& b) { return kBakeMaxReach + b.above; }

  void run() {
    auto job = std::make_unique<Request>();
    uint64_t taken = 0;
    Clock::time_point since{};
    bool pending = false;
    std::unique_lock<std::mutex> lock(mutex_);
    while (!stop_.load()) {
      if (asked_ != taken) {
        *job = wanted_;
        taken = asked_;
        since = Clock::now();
        pending = true;
        lock.unlock();
        mark(*job);
        lock.lock();
        continue;
      }
      if (!pending || (!waiting_ && Clock::now() - since < kSettle)) {
        wake_.wait_for(lock, std::chrono::milliseconds(20));
        continue;
      }
      lock.unlock();
      try {
        make(*job);
      } catch (...) {  // out of memory: the previous samples stay
      }
      lock.lock();
      pending = false;
      finished_ = taken;
      if (asked_ == taken) busy_.store(false);  // else the next request says
      done_.notify_all();
    }
    done_.notify_all();
  }

  // Shows at once what the request will need, before it has settled. Worker only.
  void mark(const Request& r) {
    if (!usable(r)) {
      busy_.store(false);
      return;
    }
    const bool same = source_of(r) == cache_source_;
    bool missing = false;
    for (int s = first_slot(r.block); s <= last_slot(r.block); ++s) {
      const bool have = same && cache_[static_cast<std::size_t>(s)] != nullptr;
      progress_[static_cast<std::size_t>(s)].store(have ? 1.0f : 0.0f);
      missing = missing || !have;
    }
    busy_.store(missing);
  }

  // Worker only.
  void make(const Request& r) {
    {
      std::lock_guard<std::mutex> lock(mutex_);
      snapshot_.reset();
    }
    if (!usable(r)) {
      publish(nullptr, r.epoch);
      return;
    }
    std::vector<uint8_t> from = source_of(r);
    if (from != cache_source_) {
      cache_.fill(nullptr);
      cache_source_ = std::move(from);
    }
    std::vector<int> missing;
    for (int s = first_slot(r.block); s <= last_slot(r.block); ++s)
      if (!cache_[static_cast<std::size_t>(s)]) missing.push_back(s);
    if (!missing.empty() && !render_slots(r, missing)) return;  // stopped, or failed: keep the last
    auto audio = std::make_shared<dsp::BakeAudio>();
    audio->sample_rate = r.sample_rate;
    audio->beat = r.sample_rate * 60.0 / r.bpm;
    audio->beats = kBakeBeats;
    audio->keys = cache_;
    publish(std::move(audio), r.epoch);
  }

  // Makes the keys in `slots`, shared over some of the processor. False if stopped or failed.
  bool render_slots(const Request& r, const std::vector<int>& slots) {
    const double beat = r.sample_rate * 60.0 / r.bpm;
    const auto frames = static_cast<std::size_t>(std::ceil(beat * kBakeBeats)) + 4;
    std::atomic<std::size_t> next{0};
    std::atomic<bool> failed{false};
    const auto work = [&] {
      try {
        std::vector<float> raw;
        for (std::size_t i = next++; i < slots.size() && !failed.load() && !stop_.load(); i = next++) {
          const int slot = slots[i];
          const int offset = slot - kBakeMaxReach;
          const double ratio = bake_ratio(offset);
          const auto patch = std::make_unique<Patch>(bake_render_patch(r.patch, offset));
          raw.clear();
          const auto needed = static_cast<std::size_t>(std::ceil(static_cast<double>(frames) * ratio)) + 128;
          auto& progress = progress_[static_cast<std::size_t>(slot)];
          if (!render_(*patch, r.patch.ideal_note, r.sample_rate, r.bpm / ratio, needed, raw, stop_, progress)) {
            failed = true;
          } else {
            cache_[static_cast<std::size_t>(slot)] =
                std::make_shared<const std::vector<float>>(dsp::resample_stereo(raw, ratio, frames));
            progress.store(1.0f);
          }
        }
      } catch (...) {
        failed = true;
      }
    };
    std::vector<std::thread> helpers;
    const int threads = std::clamp(static_cast<int>(std::thread::hardware_concurrency()) / 2, 1, 6);
    try {
      while (static_cast<int>(helpers.size()) < threads - 1) helpers.emplace_back(work);
    } catch (...) {  // no more threads to be had: those there are do the work
    }
    work();
    for (std::thread& t : helpers) t.join();
    return !failed.load() && !stop_.load();
  }

  // Worker only.
  void publish(std::shared_ptr<const dsp::BakeAudio> audio, uint64_t epoch) {
    {
      std::lock_guard<std::mutex> lock(mutex_);
      snapshot_ = audio;
    }
    auto set = std::make_unique<dsp::BakeSet>();
    set->generation = ++generation_;
    set->epoch = epoch;
    set->audio = std::move(audio);
    published_.store(set.get(), std::memory_order_release);
    sets_.push_back(std::move(set));
    // Sets older than the one the audio thread last took are out of its reach.
    const uint64_t seen = seen_.load(std::memory_order_acquire);
    std::erase_if(sets_, [&](const auto& s) { return s->generation < seen; });
  }

  Render render_;
  std::thread thread_;
  std::mutex mutex_;
  std::condition_variable wake_, done_;
  std::atomic<bool> stop_{false};
  Request wanted_;                                   // guarded by mutex_
  std::shared_ptr<const dsp::BakeAudio> snapshot_;   // guarded by mutex_
  uint64_t asked_ = 0, finished_ = 0;                // guarded by mutex_
  int waiting_ = 0;                                  // guarded by mutex_
  std::vector<uint8_t> cache_source_;                // worker only
  std::array<Key, dsp::kBakeSlots> cache_{};         // worker only
  std::vector<std::unique_ptr<dsp::BakeSet>> sets_;  // worker only; the last is published
  uint64_t generation_ = 0;                          // worker only
  std::atomic<const dsp::BakeSet*> published_{nullptr};
  std::atomic<uint64_t> seen_{0};
  std::atomic<bool> busy_{false};
  std::array<std::atomic<float>, dsp::kBakeSlots> progress_{};
};

}  // namespace zaagbaker::ui
