// The harmonic amplitudes of the wavetable oscillator. The data is not part of this repository: a
// build embeds it from ZAAGBAKER_WAVETABLES_FILE, the instrument writes it to the user's
// configuration folder on first run and reads it from there.
//
// File layout (little endian): "ZGWT", u32 version, u32 tables, u32 frames, u32 harmonics, then
// float32 amplitudes[tables][frames][harmonics].
#pragma once

#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>

namespace zaagbaker {

inline constexpr int kWavetableCount = 12;
inline constexpr int kWavetableFrames = 33;
inline constexpr int kWavetableHarmonics = 64;
inline constexpr std::size_t kWavetableFileSize =
    20 + sizeof(float) * kWavetableCount * kWavetableFrames * kWavetableHarmonics;

struct WavetableBank {
  float amp[kWavetableCount][kWavetableFrames][kWavetableHarmonics] = {};
};

// The copy embedded in this build; size 0 when it was built without the data.
// Defined in the generated wavetable_assets_generated.cpp.
const unsigned char* embedded_wavetables(std::size_t& size);

namespace detail {
inline std::atomic<const WavetableBank*> wavetable_bank{nullptr};

// Null unless the bytes are a complete, finite table file of this layout.
inline std::unique_ptr<WavetableBank> parse_wavetables(const void* data, std::size_t size) {
  if (!data || size != kWavetableFileSize) return nullptr;
  const auto* bytes = static_cast<const unsigned char*>(data);
  const uint32_t expected[4] = {1, kWavetableCount, kWavetableFrames, kWavetableHarmonics};
  if (std::memcmp(bytes, "ZGWT", 4) != 0 || std::memcmp(bytes + 4, expected, sizeof(expected)) != 0)
    return nullptr;
  auto bank = std::make_unique<WavetableBank>();
  std::memcpy(bank->amp, bytes + 20, sizeof(bank->amp));
  for (const auto& table : bank->amp)
    for (const auto& frame : table)
      for (const float v : frame)
        if (!std::isfinite(v)) return nullptr;
  return bank;
}
}  // namespace detail

// Makes these bytes the process's tables. The first valid publication wins and is never replaced
// or freed, so audio threads can keep reading it. Returns false for invalid data.
inline bool publish_wavetables(const void* data, std::size_t size) {
  auto bank = detail::parse_wavetables(data, size);
  if (!bank) return false;
  const WavetableBank* empty = nullptr;
  if (detail::wavetable_bank.compare_exchange_strong(empty, bank.get())) bank.release();
  return true;
}

// The process's tables. If nothing was published, the embedded copy is used; a build without the
// data gets a plain sine in every table. The first call allocates: make it before audio starts.
inline const WavetableBank& wavetables() {
  if (const WavetableBank* bank = detail::wavetable_bank.load()) return *bank;
  std::size_t size = 0;
  const unsigned char* data = embedded_wavetables(size);
  if (!publish_wavetables(data, size)) {
    auto sine = std::make_unique<WavetableBank>();
    for (auto& table : sine->amp)
      for (auto& frame : table) frame[0] = 1.0f;
    const WavetableBank* empty = nullptr;
    if (detail::wavetable_bank.compare_exchange_strong(empty, sine.get())) sine.release();
  }
  return *detail::wavetable_bank.load();
}

}  // namespace zaagbaker
