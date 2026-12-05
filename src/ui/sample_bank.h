// The samples a synth's samplers play. Files are read and decoded by whoever changes the patch
// (the editor, a state load); the audio thread picks up the result without waiting, locking or
// allocating.
#pragma once

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "dsp/sample_wav.h"
#include "rack/patch.h"

namespace zaagbaker::ui {

// The largest file a sampler reads.
inline constexpr std::size_t kMaxSampleBytes = 64u << 20;

enum class SampleStatus { Unset, Ready, Missing, Unsupported };

// Reads the file a reference names in the sample folder. `out` receives the audio if Ready.
SampleStatus load_sample(const std::string& reference, dsp::SampleWav* out);

struct LoadedSample {
  std::string reference;
  std::uintmax_t size = 0;
  std::filesystem::file_time_type modified{};
  dsp::SampleWav wav;
};

// The samples of one patch. It does not change once published.
struct SampleSet {
  uint64_t generation = 0;
  std::vector<std::shared_ptr<const LoadedSample>> samples;

  // Null if the file could not be loaded.
  const dsp::SampleWav* find(const char* reference) const {
    for (const auto& s : samples)
      if (s->reference == reference) return &s->wav;
    return nullptr;
  }
  bool holds(const dsp::SampleWav* wav) const {
    for (const auto& s : samples)
      if (&s->wav == wav) return true;
    return false;
  }
};

class SampleBank {
 public:
  // Publishes the samples this patch's samplers name, reading those that are new or whose file
  // has changed. A file that was missing is looked for again. Any thread but the audio thread.
  void load(const Patch& patch);

  // Audio thread, at the start of a block: the newest set, or null before the first load. It
  // stays valid until the next call; anything taken from an earlier set must be checked with
  // holds() and dropped if that is false.
  const SampleSet* acquire() {
    const SampleSet* set = published_.load(std::memory_order_acquire);
    if (set) seen_.store(set->generation, std::memory_order_release);
    return set;
  }

 private:
  std::mutex mu_;  // between loaders
  std::vector<std::unique_ptr<const SampleSet>> sets_;  // oldest first; the last is published
  std::atomic<const SampleSet*> published_{nullptr};
  std::atomic<uint64_t> seen_{0};  // the generation the audio thread last took
  uint64_t generation_ = 0;
};

}  // namespace zaagbaker::ui
