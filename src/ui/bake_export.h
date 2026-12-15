// Export the actual four-beat bake, excluding the interpolation guard frames.
#pragma once

#include <bit>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <limits>

#include "dsp/bake_player.h"

namespace zaagbaker::ui {

inline bool write_bake_wav(const std::filesystem::path& path, const dsp::BakeAudio& audio, int slot) {
  if (slot < 0 || slot >= dsp::kBakeSlots || !audio.keys[slot] || !std::isfinite(audio.sample_rate) ||
      audio.sample_rate < 1 || audio.sample_rate > 768000 || !std::isfinite(audio.beat) ||
      audio.beat <= 0 || audio.beats <= 0) return false;
  const double count = std::ceil(audio.beat * audio.beats);
  if (!std::isfinite(count) || count < 1 || count > (std::numeric_limits<uint32_t>::max() - 48) / 8 ||
      count > audio.keys[slot]->size() / 2) return false;
  const uint32_t frames = static_cast<uint32_t>(count), bytes = frames * 8;
  const uint32_t rate = static_cast<uint32_t>(std::lround(audio.sample_rate));
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  if (!out) return false;
  const auto u16 = [&](uint16_t v) { out.put(static_cast<char>(v)); out.put(static_cast<char>(v >> 8)); };
  const auto u32 = [&](uint32_t v) { u16(static_cast<uint16_t>(v)); u16(static_cast<uint16_t>(v >> 16)); };
  out.write("RIFF", 4); u32(48 + bytes); out.write("WAVEfmt ", 8); u32(16);
  u16(3); u16(2); u32(rate); u32(rate * 8); u16(8); u16(32);
  out.write("fact", 4); u32(4); u32(frames);
  out.write("data", 4); u32(bytes);
  for (std::size_t i = 0; i < static_cast<std::size_t>(frames) * 2; ++i)
    u32(std::bit_cast<uint32_t>((*audio.keys[slot])[i]));
  out.close();
  return static_cast<bool>(out);
}

}  // namespace zaagbaker::ui
