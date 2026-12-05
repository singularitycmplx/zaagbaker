#include "dsp/sample_wav.h"

#include <cassert>
#include <vector>

int main() {
  using namespace zaagbaker::dsp;
  // Two mono 16-bit PCM samples: full negative and near full positive.
  std::vector<uint8_t> wav = {
      'R','I','F','F',40,0,0,0,'W','A','V','E',
      'f','m','t',' ',16,0,0,0,1,0,1,0,0x44,0xac,0,0,
      0x88,0x58,1,0,2,0,16,0,'d','a','t','a',4,0,0,0,0,0x80,0xff,0x7f};
  SampleWav sample;
  assert(decode_sample_wav(wav, &sample));
  assert(sample.sample_rate == 44100 && sample.channels == 1 && sample.samples.size() == 2);
  assert(sample.samples[0] == -1.0f && sample.samples[1] > 0.999f);
  wav.pop_back();
  assert(!decode_sample_wav(wav, &sample));
  assert(sample.samples.size() == 2);  // failure leaves the previous sample intact
}
