#include "ui/sample_bank.h"

#include <algorithm>
#include <new>
#include <system_error>

#include "ui/sample_library.h"
#include "ui/storage.h"

namespace zaagbaker::ui {
namespace fs = std::filesystem;

SampleStatus load_sample(const std::string& reference, dsp::SampleWav* out) {
  if (reference.empty()) return SampleStatus::Unset;
  const fs::path file = resolve_sample_reference(reference);
  std::error_code ec;
  if (file.empty() || !fs::is_regular_file(file, ec)) return SampleStatus::Missing;
  // Running out of memory must not take the host down.
  try {
    std::vector<uint8_t> bytes;
    if (!read_file(file, &bytes, kMaxSampleBytes) || !dsp::decode_sample_wav(bytes, out))
      return SampleStatus::Unsupported;
  } catch (const std::bad_alloc&) {
    return SampleStatus::Unsupported;
  }
  return SampleStatus::Ready;
}

void SampleBank::load(const Patch& patch) {
  std::lock_guard<std::mutex> lock(mu_);
  const SampleSet* last = sets_.empty() ? nullptr : sets_.back().get();
  auto next = std::make_unique<SampleSet>();
  for (int i = 0; i < std::clamp(patch.osc_count, 0, kMaxOscs); ++i) {
    const Oscillator& o = patch.osc[patch.osc_order[i]];
    if (o.kind != OscKind::Sampler || !o.sampler.path[0] || next->find(o.sampler.path)) continue;
    const std::string reference = o.sampler.path;
    const fs::path file = resolve_sample_reference(reference);
    std::error_code size_error, time_error;
    const std::uintmax_t size = fs::file_size(file, size_error);
    const fs::file_time_type modified = fs::last_write_time(file, time_error);
    if (size_error || time_error) continue;
    std::shared_ptr<const LoadedSample> sample;
    if (last)
      for (const auto& have : last->samples)
        if (have->reference == reference && have->size == size && have->modified == modified) sample = have;
    if (!sample) {
      auto read = std::make_shared<LoadedSample>();
      read->reference = reference;
      read->size = size;
      read->modified = modified;
      if (load_sample(reference, &read->wav) != SampleStatus::Ready) continue;
      sample = std::move(read);
    }
    next->samples.push_back(std::move(sample));
  }
  if (last ? last->samples == next->samples : next->samples.empty()) return;
  next->generation = ++generation_;
  published_.store(next.get(), std::memory_order_release);
  sets_.push_back(std::move(next));
  // Sets older than the one the audio thread has taken are no longer in anyone's hands.
  const uint64_t seen = seen_.load(std::memory_order_acquire);
  sets_.erase(std::remove_if(sets_.begin(), sets_.end(),
                             [seen](const auto& set) { return set->generation < seen; }),
              sets_.end());
}

}  // namespace zaagbaker::ui
