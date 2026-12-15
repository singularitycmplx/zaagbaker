#include "ui/bake_export.h"
#include "dsp/sample_wav.h"

#include <cassert>
#include <filesystem>
#include <fstream>
#include <iterator>

int main() {
  namespace dsp = zaagbaker::dsp;
  dsp::BakeAudio audio;
  audio.sample_rate = 48000;
  audio.beat = 2.25;
  audio.beats = 4;
  auto samples = std::make_shared<std::vector<float>>(26, 0.25f);
  (*samples)[1] = -0.5f;
  audio.keys[dsp::kBakeMaxReach] = samples;
  const auto path = std::filesystem::temp_directory_path() / "zaagbaker-bake-export-test.wav";
  assert(!zaagbaker::ui::write_bake_wav(path, audio, -1));
  assert(!zaagbaker::ui::write_bake_wav(path, audio, 0));
  assert(zaagbaker::ui::write_bake_wav(path, audio, dsp::kBakeMaxReach));
  std::ifstream in(path, std::ios::binary);
  std::vector<uint8_t> bytes{std::istreambuf_iterator<char>(in), {}};
  dsp::SampleWav decoded;
  assert(dsp::decode_sample_wav(bytes, &decoded));
  assert(decoded.channels == 2 && decoded.sample_rate == 48000);
  assert(decoded.samples.size() == 18 && decoded.samples[0] == 0.25f && decoded.samples[1] == -0.5f);
  std::filesystem::remove(path);
}
