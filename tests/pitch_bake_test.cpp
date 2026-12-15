// The pitch baker: its key rules and saved form, and the real synth's baked keys, measured for
// pitch, timing, looping and release.
#include "../src/zaagbaker_synth.cpp"

#include <cmath>
#include <cstdio>
#include <memory>
#include <vector>

#define CHECK(x)                                                              \
  do {                                                                        \
    if (!(x)) {                                                               \
      std::fprintf(stderr, "pitch_bake_test:%d failed: %s\n", __LINE__, #x); \
      return 1;                                                               \
    }                                                                         \
  } while (0)

using namespace Steinberg;
using namespace Steinberg::Vst;
using namespace zaagbaker::ui;

namespace {

constexpr double kRate = 48000, kBpm = 150;
constexpr int kBeat = 19200, kBlock = 256;

// One sine whose level rises over four beats: its pitch and its timing can both be read off.
Patch ramp_patch() {
  Patch p{};
  add_oscillator(p, 0, OscKind::Sub);
  p.osc[0].wave = 0;
  p.osc[0].level = 0.5f;
  p.ideal_note = 57;  // 220 Hz
  p.bake_note = 69;
  p.mod_count = 1;
  p.mod_order[0] = 0;
  p.env[0].enabled = true;
  p.env[0].beats = 4;
  p.env[0].points = 2;
  p.env[0].pts[0] = {0, 0.2f, 0};
  p.env[0].pts[1] = {1, 1, 0};
  p.route_count = 1;
  p.routes[0] = osc_level_route(0);
  return p;
}

// Holds `note` for `held` samples, then runs on to `total`. The delay is taken off.
std::vector<float> play(const Patch& patch, int note, int held, int total) {
  auto synth = std::make_unique<ZaagBakerSynth>();
  synth->initialize(nullptr);
  ProcessSetup setup{kOffline, kSample32, kBlock, kRate};
  synth->setupProcessing(setup);
  synth->setActive(true);
  synth->test_patch(patch);
  const int skip = static_cast<int>(synth->getLatencySamples());
  std::vector<float> out;
  for (int at = 0; at < total + skip; at += kBlock) {
    float l[kBlock]{}, r[kBlock]{};
    float* channels[] = {l, r};
    AudioBusBuffers bus{};
    bus.numChannels = 2;
    bus.channelBuffers32 = channels;
    ProcessContext context{};
    context.sampleRate = kRate;
    context.tempo = kBpm;
    context.state = ProcessContext::kTempoValid;
    ProcessData data{};
    data.processMode = kOffline;
    data.symbolicSampleSize = kSample32;
    data.numSamples = kBlock;
    data.numOutputs = 1;
    data.outputs = &bus;
    data.processContext = &context;
    // The editor's note queue: notes land at the start of a block.
    if (at == 0) synth->test_notes().push({note, true, 0.8f});
    if (at == held) synth->test_notes().push({note, false, 0.0f});
    synth->process(data);
    out.insert(out.end(), l, l + kBlock);
  }
  synth->setActive(false);
  synth->terminate();
  return std::vector<float>(out.begin() + skip, out.begin() + skip + total);
}

double rms(const std::vector<float>& x, int from, int count) {
  double sum = 0;
  for (int i = from; i < from + count; ++i) sum += double(x[i]) * x[i];
  return std::sqrt(sum / count);
}

// Hz, from the rising zero crossings.
double pitch(const std::vector<float>& x, int from, int count) {
  double first = -1, last = -1;
  int periods = -1;
  for (int i = from + 1; i < from + count; ++i) {
    if (!(x[i - 1] < 0 && x[i] >= 0)) continue;
    last = i - 1 + x[i - 1] / double(x[i - 1] - x[i]);
    if (first < 0) first = last;
    ++periods;
  }
  return periods > 0 ? periods * kRate / (last - first) : 0;
}

int rules() {
  Patch p = ramp_patch();
  p.bake_note = -1;
  p.ideal_note = 57;
  CHECK(bake_block_problem(p, {69, 5, 5}) == nullptr);
  CHECK(default_bake_block(p).anchor == 69);  // an octave above
  p.ideal_note = 72;
  CHECK(default_bake_block(p).anchor == 78);  // the nearest place that fits under the pitch keys
  CHECK(bake_block_problem(p, {72, 5, 5}) != nullptr);  // covers the ideal note
  CHECK(bake_block_problem(p, {86, 0, 0}) != nullptr);  // on the pitch keys
  CHECK(bake_block_problem(p, {80, 0, 0}) == nullptr);
  CHECK(bake_block_problem(p, {2, 5, 0}) != nullptr);   // runs off the keyboard
  CHECK(bake_block_problem(p, {60, 13, 0}) != nullptr);  // more than 12 below
  CHECK(bake_block_problem(p, {60, 0, 13}) != nullptr);  // more than 12 above

  p.ideal_note = 57;
  apply_edit(p, Edit::of(EditKind::PitchBake, 60, 5, 5));  // covers 57: refused
  CHECK(p.bake_note == -1);
  apply_edit(p, Edit::of(EditKind::PitchBake, 69, 5, 5));
  CHECK(p.bake_note == 69 && p.bake_below == 5 && p.bake_above == 5);
  apply_edit(p, Edit::of(EditKind::PitchBake, 69, 2, 12));
  CHECK(p.bake_below == 2 && p.bake_above == 12);
  apply_edit(p, Edit::of(EditKind::PitchBake, 69, 2, 13));  // over 12: refused
  CHECK(p.bake_above == 12);
  apply_edit(p, Edit::of(EditKind::IdealNote, 0, 0, 70));  // inside the keys: refused
  CHECK(p.ideal_note == 57);
  apply_edit(p, Edit::of(EditKind::EnvelopeFreeze, 70, 0, 1));  // inside the keys: refused
  CHECK(p.freezes[0].note == -1);
  apply_edit(p, Edit::of(EditKind::EnvelopeFreeze, 50, 0, 1));
  CHECK(p.freezes[0].note == 50);

  // Saved and loaded with their keys.
  Patch loaded = ramp_patch();
  auto bytes = write_patch(p);
  CHECK(read_patch(loaded, bytes.data(), bytes.size()) && loaded.bake_note == 69 && loaded.bake_below == 2 &&
        loaded.bake_above == 12 && loaded.freezes[0].note == 50);
  p.bake_note = -1;
  bytes = write_patch(p);
  CHECK(read_patch(loaded, bytes.data(), bytes.size()) && loaded.bake_note == -1);
  // Keys that the preset can no longer bake from are dropped on load, not the preset.
  p.bake_note = 69;
  p.bake_below = p.bake_above = 5;
  p.ideal_note = 70;
  bytes = write_patch(p);
  CHECK(read_patch(loaded, bytes.data(), bytes.size()) && loaded.bake_note == -1 && loaded.ideal_note == 70);
  return 0;
}

// Playing live, nothing waits: the samples arrive in the background, and again after a change.
int realtime() {
  auto synth = std::make_unique<ZaagBakerSynth>();
  synth->initialize(nullptr);
  ProcessSetup setup{kRealtime, kSample32, kBlock, kRate};
  synth->setupProcessing(setup);
  synth->setActive(true);
  synth->test_patch(ramp_patch());
  auto& live = synth->test_live();
  double tempo = kBpm;
  float l[kBlock]{}, r[kBlock]{};
  const auto block = [&] {
    float* channels[] = {l, r};
    AudioBusBuffers bus{};
    bus.numChannels = 2;
    bus.channelBuffers32 = channels;
    ProcessContext context{};
    context.sampleRate = kRate;
    context.tempo = tempo;
    context.state = ProcessContext::kTempoValid;
    ProcessData data{};
    data.processMode = kRealtime;
    data.symbolicSampleSize = kSample32;
    data.numSamples = kBlock;
    data.numOutputs = 1;
    data.outputs = &bus;
    data.processContext = &context;
    synth->process(data);
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  };
  const auto all_done = [&](int below, int above) {  // the keys of the block are all made
    for (int s = 12 - below; s <= 12 + above; ++s)
      if (live.bake_progress[s].load() != 1.0f) return false;
    return true;
  };
  const auto until_ready = [&] {
    for (int i = 0; i < 60000 && !live.bake_ready.load(); ++i) block();
    return live.bake_ready.load();
  };
  CHECK(until_ready());
  CHECK(all_done(5, 5));
  synth->test_notes().push({74, true, 0.8f});
  double heard = 0;
  for (int i = 0; i < 100; ++i) {
    block();
    for (float v : l) heard = std::max(heard, std::fabs(double(v)));
  }
  CHECK(heard > 0.01 && live.key_down[74].load() && !live.note_held.load());  // the sample, not the voice
  synth->test_notes().push({74, false, 0.0f});
  block();

  // Narrowing the keys needs nothing new. Widening them makes only the keys that are new.
  live.bake_preview.store(69);
  live.bake_preview_below.store(2);
  live.bake_preview_above.store(3);
  for (int i = 0; i < 20; ++i) block();
  CHECK(live.bake_ready.load() && !live.bake_busy.load());
  live.bake_preview_above.store(12);
  block();  // the synth takes the new keys in a block: until then the flags are the old keys'
  bool grew = false;
  for (int i = 0; i < 60000 && !(live.bake_ready.load() && !live.bake_busy.load()); ++i) {
    block();
    grew = grew || live.bake_busy.load();
  }
  CHECK(grew && live.bake_ready.load() && all_done(2, 12));
  live.bake_preview.store(-1);  // back to the keys the preset has
  live.bake_preview_below.store(5);
  live.bake_preview_above.store(5);
  for (int i = 0; i < 20; ++i) block();
  CHECK(live.bake_ready.load() && !live.bake_busy.load());

  // The old samples stay until the new ones are made.
  const auto rebakes = [&] {
    bool seen = false;
    for (int i = 0; i < 400 || live.bake_busy.load(); ++i) {
      block();
      seen = seen || live.bake_busy.load();
      if (!live.bake_ready.load() || i > 60000) return -1;
    }
    return seen ? 1 : 0;
  };
  CHECK(rebakes() == 0);
  tempo = 160;
  CHECK(rebakes() == 1 && all_done(5, 5));
  synth->test_edit(Edit::of(EditKind::Oscillator, 0, kOscParamLevel, 0.4f));  // a property of the sound
  CHECK(rebakes() == 1 && all_done(5, 5));
  synth->test_edit(Edit::of(EditKind::EnvelopeFreeze, 40, 0, 1.0f));  // not one
  CHECK(rebakes() == 0);
  synth->setActive(false);  // also with a bake under way
  synth->terminate();
  return 0;
}

int audio() {
  const Patch p = ramp_patch();
  const int bar = 4 * kBeat;
  const auto live = play(p, 57, bar, bar);
  // The anchor is the ideal note's sound, moved to its own key.
  const auto middle = play(p, 69, 7 * kBeat, 8 * kBeat);
  double worst = 0, level = 0;
  for (int i = 0; i < bar - 600; ++i) {
    worst = std::max(worst, std::fabs(double(middle[i]) - live[i]));
    level = std::max(level, std::fabs(double(live[i])));
  }
  std::printf("anchor vs ideal note: worst %g of %g\n", worst, level);
  CHECK(level > 0.01 && worst < level * 0.02);

  for (int n : {-5, -1, 1, 5}) {
    const auto key = play(p, 69 + n, 7 * kBeat, 8 * kBeat);
    const double want = 220.0 * std::pow(2.0, n / 12.0);
    const double got = pitch(key, kBeat, kBeat);
    std::printf("key %+d: %.2f Hz (want %.2f), level at beats 1 3 4: %.3f %.3f %.3f\n", n, got, want,
                rms(key, kBeat / 2, 4800) / rms(middle, kBeat / 2, 4800),
                rms(key, 2 * kBeat, 4800) / rms(middle, 2 * kBeat, 4800),
                rms(key, 3 * kBeat + kBeat / 2, 4800) / rms(middle, 3 * kBeat + kBeat / 2, 4800));
    CHECK(std::fabs(got - want) < 0.5);
    for (int at : {kBeat / 2, 2 * kBeat, 3 * kBeat + kBeat / 2})  // the envelope keeps the song's time
      CHECK(std::fabs(rms(key, at, 4800) / rms(middle, at, 4800) - 1.0) < 0.04);
  }

  // Held on, the fourth beat repeats.
  for (int i = 0; i < kBeat; ++i) {
    CHECK(std::fabs(middle[4 * kBeat + i] - middle[3 * kBeat + i]) < 1e-5f);
    CHECK(std::fabs(middle[5 * kBeat + i] - middle[3 * kBeat + i]) < 1e-5f);
  }
  // Let go (at a block's start), it stops at once.
  const int released = 7 * kBeat;
  CHECK(released % kBlock == 0);
  CHECK(rms(middle, released - 960, 960) > 0.01);
  CHECK(rms(middle, released + 200, 4800) == 0.0);
  return 0;
}

}  // namespace

int main() {
  if (const int failed = rules()) return failed;
  if (const int failed = realtime()) return failed;
  return audio();
}
