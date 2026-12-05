// Preview audio: MP3 and WAV decoding, the picture drawn from a preview, and the disk cache.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <unistd.h>
#include <filesystem>
#include <string>
#include <vector>

#include "ui/preview_audio.h"
#include "ui/preview_cache.h"
#include "ui/preview_player.h"
#include <memory>
#include "ui/storage.h"

using namespace zaagbaker;
namespace fs = std::filesystem;

static int failures = 0;
#define CHECK(x)                                                   \
  do {                                                             \
    if (!(x)) {                                                    \
      std::fprintf(stderr, "%s:%d: failed: %s\n", __FILE__, __LINE__, #x); \
      ++failures;                                                  \
    }                                                              \
  } while (0)

static std::vector<uint8_t> wav_of(const std::vector<int16_t>& stereo) {
  std::vector<uint8_t> w;
  auto text = [&](const char* s) { w.insert(w.end(), s, s + 4); };
  auto le = [&](uint32_t v, int n) {
    for (int i = 0; i < n; ++i) w.push_back(static_cast<uint8_t>(v >> (8 * i)));
  };
  const uint32_t data = static_cast<uint32_t>(stereo.size() * 2);
  text("RIFF"); le(36 + data, 4); text("WAVE"); text("fmt "); le(16, 4); le(1, 2); le(2, 2);
  le(44100, 4); le(44100 * 4, 4); le(4, 2); le(16, 2); text("data"); le(data, 4);
  for (int16_t s : stereo) le(static_cast<uint16_t>(s), 2);
  return w;
}

int main(int argc, char** argv) {
  const fs::path fixture = argc > 1 ? argv[1] : "";
  std::vector<uint8_t> mp3;
  CHECK(ui::read_file(fixture, &mp3, 1u << 20));

  // ---- MP3 ----
  dsp::SampleWav clip;
  CHECK(ui::decode_preview_audio(mp3, &clip));
  CHECK(clip.channels == 2 && clip.sample_rate == 44100);
  const std::size_t frames = clip.samples.size() / 2;
  CHECK(frames >= 22050 && frames <= 22050 + 2 * 1152 + 1105);  // half a second plus the codec's padding
  float peak = 0;
  for (float v : clip.samples) peak = std::max(peak, std::fabs(v));
  CHECK(peak > 0.055f && peak < 0.068f);  // the fixture is a sine at -24 dB (ffmpeg reads -24.3 dB)

  // Cut off in the middle of a frame: what decoded before is kept, nothing crashes.
  dsp::SampleWav partial;
  std::vector<uint8_t> cut(mp3.begin(), mp3.begin() + mp3.size() / 2 + 7);
  CHECK(ui::decode_preview_audio(cut, &partial));
  CHECK(partial.samples.size() < clip.samples.size());
  // Junk is refused and leaves the old clip alone.
  const auto before = clip.samples.size();
  CHECK(!ui::decode_preview_audio(std::vector<uint8_t>(4096, 0x5a), &clip));
  CHECK(!ui::decode_preview_audio(std::vector<uint8_t>{}, &clip));
  CHECK(!ui::decode_preview_audio(std::vector<uint8_t>(11, 0), &clip));
  CHECK(clip.samples.size() == before);

  // ---- WAV still plays (older uploads) ----
  std::vector<int16_t> pcm;
  for (int i = 0; i < 4410; ++i) pcm.push_back(1000), pcm.push_back(-1000);
  dsp::SampleWav wav;
  CHECK(ui::decode_preview_audio(wav_of(pcm), &wav));
  CHECK(wav.channels == 2 && wav.samples.size() == pcm.size());

  // ---- The picture ----
  const std::vector<uint8_t> shape = ui::preview_shape(clip);
  CHECK(shape.size() == ui::kPreviewShape);
  CHECK(*std::max_element(shape.begin(), shape.end()) > 60);
  CHECK(ui::preview_shape(dsp::SampleWav{}).empty());

  // ---- Cutting a preview to loop ----
  auto tone = [](std::size_t lead, std::size_t body, std::size_t tail, float level) {
    dsp::SampleWav c;
    c.sample_rate = 44100;
    c.channels = 2;
    c.samples.assign((lead + body + tail) * 2, 0.0f);
    for (std::size_t i = 0; i < body; ++i) c.samples[(lead + i) * 2] = c.samples[(lead + i) * 2 + 1] = level * std::sin(i * 0.05f + 1.0f);
    return c;
  };
  {
    dsp::SampleWav c = tone(0, 22050, 44100, 0.5f);  // half a second, then a second of silence
    ui::trim_preview_silence(&c);
    CHECK(c.samples.size() / 2 <= 22050 && c.samples.size() / 2 >= 22000);  // the tail is gone
    c = tone(1105, 22050, 1500, 0.5f);  // a codec's delay at the start, its padding at the end
    ui::trim_preview_silence(&c);
    CHECK(c.samples.size() / 2 <= 22050 && c.samples.size() / 2 >= 22000 && std::fabs(c.samples[0]) > 0.002f);
    c = tone(9000, 22050, 100, 0.5f);  // a start that late is the sound's own: kept
    ui::trim_preview_silence(&c);
    CHECK(c.samples.size() / 2 >= 9000 + 22000 && c.samples[0] == 0.0f);
    c = tone(0, 22050, 0, 0.01f);  // quiet music (-40 dB) is not silence
    ui::trim_preview_silence(&c);
    CHECK(c.samples.size() / 2 == 22050);
    c = tone(0, 0, 44100, 0.0f);  // nothing to go round: unchanged
    ui::trim_preview_silence(&c);
    CHECK(c.samples.size() / 2 == 44100);
    c = tone(0, 2000, 44100, 0.5f);  // too little left (under a quarter second): unchanged
    ui::trim_preview_silence(&c);
    CHECK(c.samples.size() / 2 == 2000 + 44100);
    dsp::SampleWav wav_clip;
    CHECK(ui::decode_preview_clip(mp3, &wav_clip) && wav_clip.samples.size() < clip.samples.size() + 2);
  }

  // ---- Going round ----
  {
    auto ramp = std::make_shared<dsp::SampleWav>();
    ramp->sample_rate = 44100;
    ramp->channels = 1;
    for (int i = 0; i < 1000; ++i) ramp->samples.push_back(0.001f * (i + 1));  // 0.001 .. 1.0
    ui::PreviewPlayer once, round;
    once.play(ramp);
    round.play(ramp, true);
    std::vector<float> a(512), b(512), l(512), r(512);
    bool heard_seam = true;
    int blocks = 0;
    for (; blocks < 6; ++blocks) {
      std::fill(a.begin(), a.end(), 0.0f);
      std::fill(b.begin(), b.end(), 0.0f);
      once.mix(a.data(), a.data(), 512, 44100, 1.0f);  // one pointer for both: a mono output
      round.mix(b.data(), b.data(), 512, 44100, 1.0f);
      for (int i = 0; i < 512; ++i) {
        const int at = blocks * 512 + i;  // the position in the endless run
        const float want = 0.001f * (at % 1000 + 1);
        if (std::fabs(b[i] - want) > 0.0021f && !(at % 1000 == 999)) heard_seam = false;  // 999: between 1.0 and 0.001
      }
    }
    CHECK(heard_seam);  // sample after sample the same as the clip repeated
    CHECK(round.active() && !once.active());  // one that is not looped has ended; the loop never does
    // A looped clip goes round at another output rate too, without running off its end.
    ui::PreviewPlayer odd;
    odd.play(ramp, true);
    for (int i = 0; i < 400; ++i) {
      std::fill(l.begin(), l.end(), 0.0f);
      std::fill(r.begin(), r.end(), 0.0f);
      odd.mix(l.data(), r.data(), 512, 48000, 1.0f);
      for (float v : l) CHECK(v >= 0.0f && v <= 1.0001f);
    }
    CHECK(odd.active() && odd.position() >= 0.0f && odd.position() <= 1.0f);
    odd.stop();
    std::fill(l.begin(), l.end(), 0.0f);
    odd.mix(l.data(), r.data(), 512, 48000, 1.0f);
    CHECK(!odd.active() && l[10] == 0.0f);
  }

  // ---- The cache ----
  const fs::path dir = fs::temp_directory_path() / ("zaagbaker_preview_cache_test_" + std::to_string(::getpid()));
  fs::remove_all(dir);
  {
    const ui::PreviewCache cache(dir / "previews");
    const std::string key = ui::PreviewCache::community_key(42, 3800);
    CHECK(key == "c42-3800");
    std::vector<uint8_t> got;
    CHECK(!cache.load_audio(key, &got));  // nothing yet, and no folder to trip over
    cache.store_audio(key, mp3.data(), mp3.size());
    CHECK(cache.load_audio(key, &got) && got == mp3);
    CHECK(!cache.load_audio(ui::PreviewCache::community_key(42, 3801), &got));  // rendered again: a new key
    cache.store_shape(key, shape);
    std::vector<uint8_t> back;
    CHECK(cache.load_shape(key, &back) && back == shape);
    cache.store_shape("short", std::vector<uint8_t>(10, 1));  // the wrong size is not kept
    CHECK(!cache.load_shape("short", &back));
    // Keys that are not ours never leave the folder.
    cache.store_audio("../escape", mp3.data(), mp3.size());
    CHECK(!fs::exists(dir / "escape.audio") && !fs::exists(dir / "previews" / ".." / "escape.audio"));
    // A damaged shape file is ignored.
    ui::write_file_atomic(dir / "previews" / "bad.shape", "ZPS1xx", 6);
    CHECK(!cache.load_shape("bad", &back));

    // A library preview's key follows its file.
    const fs::path file = dir / "Name.mp3";
    ui::write_file_atomic(file, mp3.data(), mp3.size());
    const std::string first = ui::PreviewCache::file_key(file);
    CHECK(!first.empty() && first[0] == 'f');
    CHECK(first == ui::PreviewCache::file_key(file));
    ui::write_file_atomic(file, mp3.data(), mp3.size() / 2);
    CHECK(ui::PreviewCache::file_key(file) != first);
    CHECK(ui::PreviewCache::file_key(dir / "missing.mp3").empty());

    // Pruning removes the oldest files and nothing but ours.
    ui::write_file_atomic(dir / "previews" / "notes.txt", "keep", 4);
    for (int i = 0; i < 6; ++i) cache.store_audio("p" + std::to_string(i), mp3.data(), 100);
    cache.prune(4, 1u << 30);
    std::size_t left = 0;
    for (const auto& e : fs::directory_iterator(dir / "previews"))
      if (e.path().extension() == ".audio" || e.path().extension() == ".shape") ++left;
    CHECK(left == 4);
    CHECK(fs::exists(dir / "previews" / "notes.txt"));
  }
  {
    const ui::PreviewCache none;  // no location: everything is a quiet no-op
    std::vector<uint8_t> got;
    none.store_audio("c1-1", mp3.data(), mp3.size());
    CHECK(!none.enabled() && !none.load_audio("c1-1", &got));
  }
  fs::remove_all(dir);

  if (failures) std::fprintf(stderr, "%d checks failed\n", failures);
  return failures ? 1 : 0;
}
