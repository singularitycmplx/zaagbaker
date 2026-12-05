#include "ui/preview_audio.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <memory>

#define MINIMP3_IMPLEMENTATION
#define MINIMP3_ONLY_MP3
#include "minimp3.h"

namespace zaagbaker::ui {
namespace {

// A decoded preview is a few seconds; anything much longer is not one.
constexpr std::size_t kMaxFrames = 44100u * 60u;

bool decode_mp3(const std::vector<uint8_t>& bytes, dsp::SampleWav* out) {
  auto dec = std::make_unique<mp3dec_t>();
  mp3dec_init(dec.get());
  dsp::SampleWav decoded;
  std::vector<mp3d_sample_t> pcm(MINIMP3_MAX_SAMPLES_PER_FRAME);
  std::size_t at = 0;
  while (at < bytes.size()) {
    mp3dec_frame_info_t info{};
    const int frames = mp3dec_decode_frame(dec.get(), bytes.data() + at, static_cast<int>(bytes.size() - at), pcm.data(), &info);
    if (info.frame_bytes <= 0) break;  // nothing but junk left
    at += static_cast<std::size_t>(info.frame_bytes);
    if (frames <= 0) continue;  // a tag or a skipped frame
    if ((info.channels != 1 && info.channels != 2) || info.hz <= 0) return false;
    if (!decoded.channels) {
      decoded.channels = static_cast<uint16_t>(info.channels);
      decoded.sample_rate = static_cast<uint32_t>(info.hz);
    } else if (decoded.channels != info.channels || decoded.sample_rate != static_cast<uint32_t>(info.hz)) {
      return false;  // the format may not change midway
    }
    if (decoded.samples.size() / decoded.channels + frames > kMaxFrames) return false;
    const int n = frames * info.channels;
    for (int i = 0; i < n; ++i) decoded.samples.push_back(pcm[i] / 32768.0f);
  }
  if (decoded.samples.empty()) return false;
  *out = std::move(decoded);
  return true;
}

}  // namespace

bool decode_preview_audio(const std::vector<uint8_t>& bytes, dsp::SampleWav* out) {
  if (!out || bytes.size() < 12) return false;
  if (!std::memcmp(bytes.data(), "RIFF", 4)) return dsp::decode_sample_wav(bytes, out);
  return decode_mp3(bytes, out);
}

bool decode_preview_clip(const std::vector<uint8_t>& bytes, dsp::SampleWav* out) {
  dsp::SampleWav clip;
  if (!decode_preview_audio(bytes, &clip)) return false;
  trim_preview_silence(&clip);
  *out = std::move(clip);
  return true;
}

void trim_preview_silence(dsp::SampleWav* clip) {
  constexpr float kSilence = 0.002f;           // -54 dB
  constexpr std::size_t kCodecDelay = 2400;    // frames: an MP3 encoder's delay and the decoder's, with room
  const std::size_t channels = clip->channels, frames = channels ? clip->samples.size() / channels : 0;
  if (!frames) return;
  auto loud = [&](std::size_t f) {
    for (std::size_t c = 0; c < channels; ++c)
      if (std::fabs(clip->samples[f * channels + c]) > kSilence) return true;
    return false;
  };
  std::size_t first = 0, last = frames;
  while (first < frames && !loud(first)) ++first;
  if (first == frames) return;  // all silent: nothing to go round
  while (last > first + 1 && !loud(last - 1)) --last;
  if (first > kCodecDelay) first = 0;  // a late start belongs to the sound
  if (last - first < clip->sample_rate / 4) return;
  clip->samples.erase(clip->samples.begin() + static_cast<std::ptrdiff_t>(last * channels), clip->samples.end());
  clip->samples.erase(clip->samples.begin(), clip->samples.begin() + static_cast<std::ptrdiff_t>(first * channels));
}

std::vector<uint8_t> preview_shape(const dsp::SampleWav& audio) {
  const std::size_t channels = audio.channels, frames = channels ? audio.samples.size() / channels : 0;
  if (!frames) return {};
  auto mono = [&](std::size_t f) {
    double sum = 0.0;
    for (std::size_t c = 0; c < channels; ++c) sum += audio.samples[f * channels + c];
    return sum / static_cast<double>(channels);
  };
  std::vector<double> loud(kPreviewShape), bright(kPreviewShape);
  for (int i = 0; i < kPreviewShape; ++i) {
    const std::size_t from = i * frames / kPreviewShape, to = (i + 1) * frames / kPreviewShape;
    double square = 0.0, level = 0.0, change = 0.0, last = 0.0;
    for (std::size_t f = from; f < to; ++f) {
      const double v = mono(f);
      square += v * v;
      level += std::fabs(v);
      if (f > from) change += std::fabs(v - last);
      last = v;
    }
    loud[i] = std::sqrt(square / static_cast<double>(std::max<std::size_t>(1, to - from)));
    bright[i] = level > 1e-6 ? change / level : 0.0;
  }
  const double loudest = std::max(1e-9, *std::max_element(loud.begin(), loud.end()));
  const double brightest = std::max(1e-9, *std::max_element(bright.begin(), bright.end()));
  std::vector<uint8_t> shape(kPreviewShape);
  for (int i = 0; i < kPreviewShape; ++i) {
    const double v = loud[i] / loudest * (0.3 + 0.7 * std::sqrt(bright[i] / brightest));
    shape[i] = static_cast<uint8_t>(std::lround(std::clamp(v, 0.0, 1.0) * 255.0));
  }
  return shape;
}

}  // namespace zaagbaker::ui
