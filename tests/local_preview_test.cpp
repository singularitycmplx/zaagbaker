#include <chrono>
#include <cmath>
#include <filesystem>
#include <vector>

#include "rack/patch.h"
#include "ui/local_preview.h"
#include "ui/preview_audio.h"
#include "ui/storage.h"

int main() {
  namespace fs = std::filesystem;
  using namespace zaagbaker::ui;
  const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
  const fs::path dir = fs::temp_directory_path() / ("zaagbaker-preview-" + std::to_string(stamp));
  fs::create_directory(dir);
  const fs::path preset = dir / "Test.zgbkr", wav = dir / "Test.wav";
  Patch patch;
  if (!add_oscillator(patch, 0, OscKind::Sub)) return 6;
  if (!render_local_preview(preset, patch, 0)) return 1;
  std::vector<uint8_t> bytes;
  zaagbaker::dsp::SampleWav clip;
  if (!read_file(wav, &bytes, 4 * 1024 * 1024) || !decode_preview_audio(bytes, &clip)) return 2;
  if (clip.sample_rate != 44100 || clip.channels != 2 || clip.samples.empty()) return 3;
  float peak = 0;
  for (float sample : clip.samples) peak = std::max(peak, std::fabs(sample));
  if (peak < 0.01f) return 5;
  if (!render_local_preview(preset, patch, 0)) return 4;
  fs::remove(wav);
  fs::remove(dir);
  return 0;
}
