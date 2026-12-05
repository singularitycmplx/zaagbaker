#pragma once

#include <cstddef>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <utility>
#include <vector>

namespace zaagbaker::dsp {

// Decoded interleaved audio. Decode outside the audio thread.
struct SampleWav {
  uint32_t sample_rate = 0;
  uint16_t channels = 0;
  std::vector<float> samples;
};

// Decode ordinary little-endian PCM and IEEE-float WAV files. Reject malformed or
// unsupported files instead of exposing partially decoded audio to the player.
inline bool decode_sample_wav(const std::vector<uint8_t>& bytes, SampleWav* out) {
  if (!out || bytes.size() < 12 || std::memcmp(bytes.data(), "RIFF", 4) ||
      std::memcmp(bytes.data() + 8, "WAVE", 4)) return false;
  auto u16 = [&](size_t p) { return uint16_t(bytes[p]) | uint16_t(bytes[p + 1]) << 8; };
  auto u32 = [&](size_t p) {
    return uint32_t(bytes[p]) | uint32_t(bytes[p + 1]) << 8 | uint32_t(bytes[p + 2]) << 16 |
           uint32_t(bytes[p + 3]) << 24;
  };
  const uint64_t end = uint64_t(u32(4)) + 8;
  if (end < 12 || end > bytes.size()) return false;
  uint16_t format = 0, channels = 0, bits = 0, align = 0;
  uint32_t rate = 0;
  size_t data = 0, data_size = 0;
  bool have_fmt = false, have_data = false;
  for (size_t p = 12; p + 8 <= end;) {
    const uint32_t n = u32(p + 4);
    if (uint64_t(p) + 8 + n > end) return false;
    // A chunk of odd length is padded; some writers leave the pad off the last one.
    const uint64_t next = uint64_t(p) + 8 + n + (n & 1);
    if (!std::memcmp(bytes.data() + p, "fmt ", 4)) {
      if (n < 16) return false;
      format = u16(p + 8); channels = u16(p + 10); rate = u32(p + 12);
      align = u16(p + 20); bits = u16(p + 22); have_fmt = true;
      // WAVE_FORMAT_EXTENSIBLE: the sample format leads the sub-format identifier.
      if (format == 0xFFFE) {
        if (n < 40) return false;
        format = u16(p + 32);
      }
    } else if (!std::memcmp(bytes.data() + p, "data", 4) && !have_data) {
      data = p + 8; data_size = n; have_data = true;
    }
    p = static_cast<size_t>(next);
  }
  if (!have_fmt || !have_data || !rate || (channels != 1 && channels != 2) ||
      !((format == 1 && (bits == 8 || bits == 16 || bits == 24 || bits == 32)) ||
        (format == 3 && bits == 32)) || align != channels * (bits / 8) || data_size % align)
    return false;
  SampleWav decoded;
  decoded.sample_rate = rate;
  decoded.channels = channels;
  decoded.samples.reserve(data_size / (bits / 8));
  for (size_t p = data; p < data + data_size; p += bits / 8) {
    float v = 0;
    if (format == 3) {
      const uint32_t raw = u32(p);
      std::memcpy(&v, &raw, sizeof(v));
      if (!std::isfinite(v)) return false;
    } else if (bits == 8) {
      v = (int(bytes[p]) - 128) / 128.0f;
    } else {
      uint32_t raw = 0;
      for (unsigned i = 0; i < bits / 8; ++i) raw |= uint32_t(bytes[p + i]) << (8 * i);
      const int64_t signed_value = (raw & (uint32_t(1) << (bits - 1)))
                                       ? int64_t(raw) - (int64_t(1) << bits) : raw;
      v = static_cast<float>(signed_value / double(uint64_t(1) << (bits - 1)));
    }
    decoded.samples.push_back(v);
  }
  *out = std::move(decoded);
  return true;
}

}  // namespace zaagbaker::dsp
