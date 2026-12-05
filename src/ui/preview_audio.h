// Preview audio: decoding what the community and the library hold (MP3 or WAV) and the picture
// drawn from it. Decode outside the audio thread.
#pragma once

#include <cstdint>
#include <vector>

#include "dsp/sample_wav.h"

namespace zaagbaker::ui {

// WAV (see decode_sample_wav) or MP3, told apart by their first bytes. Nothing is changed on failure.
bool decode_preview_audio(const std::vector<uint8_t>& bytes, dsp::SampleWav* out);

// Cuts a preview so that it goes round without a gap: the silence at its end goes, and so does the
// codec's delay at its start (an MP3 begins with up to ~2000 frames of nothing). Real quiet music is
// left alone: only what is below -54 dB is silence, and a start that is later than the codec's delay
// is the sound's own. Too little left (under a quarter second) leaves the clip as it was.
void trim_preview_silence(dsp::SampleWav* clip);
// decode_preview_audio, then trim_preview_silence: what the browser plays and draws.
bool decode_preview_clip(const std::vector<uint8_t>& bytes, dsp::SampleWav* out);

// The picture of a preview: kPreviewShape values per stretch, how loud it is, raised where it is
// bright. The same measure the preview renderer reports for the community's presets.
inline constexpr int kPreviewShape = 160;
std::vector<uint8_t> preview_shape(const dsp::SampleWav& audio);

}  // namespace zaagbaker::ui
