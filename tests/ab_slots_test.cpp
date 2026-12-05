// A and B presets: switching between them, what the editor is handed, and both being saved in the
// project state and restored together. Uses the real synth without a host UI.
#include "../src/zaagbaker_synth.cpp"

#include <cstring>
#include <memory>
#include <vector>

struct TestEvents : Steinberg::Vst::IEventList {
  Steinberg::int32 PLUGIN_API getEventCount() override { return 0; }
  Steinberg::tresult PLUGIN_API getEvent(Steinberg::int32, Steinberg::Vst::Event&) override {
    return Steinberg::kResultFalse;
  }
  Steinberg::tresult PLUGIN_API addEvent(Steinberg::Vst::Event&) override { return Steinberg::kResultFalse; }
  Steinberg::tresult PLUGIN_API queryInterface(const Steinberg::TUID, void** out) override {
    *out = nullptr;
    return Steinberg::kNoInterface;
  }
  Steinberg::uint32 PLUGIN_API addRef() override { return 1; }
  Steinberg::uint32 PLUGIN_API release() override { return 1; }
};

struct Stream : Steinberg::IBStream {
  std::vector<uint8_t> bytes;
  std::size_t at = 0;
  Steinberg::tresult PLUGIN_API read(void* out, Steinberg::int32 n, Steinberg::int32* done) override {
    const auto count = std::min<std::size_t>(std::max(n, 0), bytes.size() - at);
    if (count) std::memcpy(out, bytes.data() + at, count);
    at += count;
    if (done) *done = static_cast<Steinberg::int32>(count);
    return Steinberg::kResultOk;
  }
  Steinberg::tresult PLUGIN_API write(void* in, Steinberg::int32 n, Steinberg::int32* done) override {
    const auto* p = static_cast<const uint8_t*>(in);
    if (n > 0) bytes.insert(bytes.end(), p, p + n);
    if (done) *done = n;
    return Steinberg::kResultOk;
  }
  Steinberg::tresult PLUGIN_API seek(Steinberg::int64, Steinberg::int32, Steinberg::int64*) override {
    return Steinberg::kResultFalse;
  }
  Steinberg::tresult PLUGIN_API tell(Steinberg::int64*) override { return Steinberg::kResultFalse; }
  Steinberg::tresult PLUGIN_API queryInterface(const Steinberg::TUID, void** out) override {
    *out = nullptr;
    return Steinberg::kNoInterface;
  }
  Steinberg::uint32 PLUGIN_API addRef() override { return 1; }
  Steinberg::uint32 PLUGIN_API release() override { return 1; }
};

int main() {
  using namespace Steinberg;
  using namespace Steinberg::Vst;
  using namespace zaagbaker::ui;
  ProcessSetup settings{kOffline, kSample32, 256, 48000};

  auto synth = std::make_unique<ZaagBakerSynth>();
  if (synth->initialize(nullptr) != kResultOk) return 1;
  if (synth->setupProcessing(settings) != kResultOk || synth->setActive(true) != kResultOk) return 2;
  auto& live = synth->test_live();
  auto block = [&](ZaagBakerSynth& s) {
    float l[256]{}, r[256]{};
    float* channels[] = {l, r};
    AudioBusBuffers bus{};
    bus.numChannels = 2;
    bus.channelBuffers32 = channels;
    TestEvents events;
    ProcessData data{};
    data.processMode = kOffline;
    data.symbolicSampleSize = kSample32;
    data.numSamples = 256;
    data.numOutputs = 1;
    data.outputs = &bus;
    data.inputEvents = &events;
    return s.process(data) == kResultOk;
  };

  // A is active (ideal note 60); B holds another preset (ideal note 72).
  Patch a = zaagbaker::legacy::factory_patch(0);
  a.ideal_note = 60;
  Patch b = a;
  b.ideal_note = 72;
  synth->test_patch(a);
  synth->test_set_alternate(b);
  if (live.ab_active.load() != 0) return 3;

  // Switching to B hands the editor B, and A waits in the other slot.
  live.ab_request.store(1);
  if (!block(*synth)) return 4;
  if (live.ab_active.load() != 1 || live.ab_request.load() != -1) return 5;
  if (live.blob.preset.ideal_note != 72) return 6;
  // And back to A, which comes back as it was.
  live.ab_request.store(0);
  if (!block(*synth)) return 7;
  if (live.ab_active.load() != 0 || live.blob.preset.ideal_note != 60) return 8;

  // Save with B active: both presets go into the state.
  live.ab_request.store(1);
  block(*synth);
  Stream saved;
  if (synth->getState(&saved) != kResultOk) return 9;

  // Load into a new instance: B comes back active, and A is still there to switch to.
  auto fresh = std::make_unique<ZaagBakerSynth>();
  if (fresh->initialize(nullptr) != kResultOk) return 10;
  if (fresh->setupProcessing(settings) != kResultOk || fresh->setActive(true) != kResultOk) return 11;
  auto& fresh_live = fresh->test_live();
  saved.at = 0;
  if (fresh->setState(&saved) != kResultOk) return 12;
  if (!block(*fresh)) return 13;
  if (fresh_live.ab_active.load() != 1 || fresh_live.blob.preset.ideal_note != 72) return 14;
  fresh_live.ab_request.store(0);
  if (!block(*fresh)) return 15;
  if (fresh_live.ab_active.load() != 0 || fresh_live.blob.preset.ideal_note != 60) return 16;

  // Cloning the active preset over the other leaves the active one as it was: here B (72) goes to A.
  live.ab_clone.store(1);
  if (!block(*synth)) return 17;
  if (live.ab_clone.load() != -1 || live.ab_active.load() != 1) return 18;
  live.ab_request.store(0);
  if (!block(*synth)) return 19;
  if (live.ab_active.load() != 0 || live.blob.preset.ideal_note != 72) return 20;
  // Cloning the other preset over the active one replaces it, and the editor is handed the copy.
  Patch c = a;
  c.ideal_note = 96;
  synth->test_set_alternate(c);  // B is now 96; A (active, 72) is replaced by it
  live.ab_clone.store(1);
  if (!block(*synth)) return 21;
  if (live.ab_clone.load() != -1 || live.ab_active.load() != 0 || live.blob.preset.ideal_note != 96) return 22;

  // A preview: the note sounds from the first block, and is released after 8 beats at its own
  // tempo. The host gives no tempo here, so the fallback (120) would release it 150 blocks later.
  live.preview_note.store(53);
  live.preview_bpm.store(150);
  live.preview_generation.fetch_add(1);
  int first_held = -1, released = -1;
  for (int b = 0; b < 700; ++b) {
    if (!block(*synth)) return 23;
    if (first_held < 0 && live.note_held.load()) first_held = b;
    if (first_held >= 0 && released < 0 && !live.note_held.load()) released = b;
  }
  if (first_held != 0) return 24;
  if (released < 597 || released > 603) return 25;  // 8 beats: 600 blocks of 256 samples at 150 BPM
  // A request with no note is refused, and it cuts a preview that is playing.
  live.preview_generation.fetch_add(1);
  if (!block(*synth) || !live.note_held.load()) return 26;
  live.preview_note.store(-1);
  live.preview_generation.fetch_add(1);
  if (!block(*synth) || live.note_held.load()) return 27;

  fresh->setActive(false);
  fresh->terminate();
  synth->setActive(false);
  synth->terminate();
  return 0;
}
