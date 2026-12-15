// Exercise the real synth's sample-offset event handling and envelope clocks without a host UI.
#include "../src/zaagbaker_synth.cpp"

#include <cmath>
#include <memory>
#include <vector>

struct TestEvents : Steinberg::Vst::IEventList {
  std::vector<Steinberg::Vst::Event> events;
  Steinberg::int32 PLUGIN_API getEventCount() override { return static_cast<Steinberg::int32>(events.size()); }
  Steinberg::tresult PLUGIN_API getEvent(Steinberg::int32 i, Steinberg::Vst::Event& event) override { event = events[i]; return Steinberg::kResultOk; }
  Steinberg::tresult PLUGIN_API addEvent(Steinberg::Vst::Event& event) override { events.push_back(event); return Steinberg::kResultOk; }
  Steinberg::tresult PLUGIN_API queryInterface(const Steinberg::TUID, void** out) override { *out = nullptr; return Steinberg::kNoInterface; }
  Steinberg::uint32 PLUGIN_API addRef() override { return 1; }
  Steinberg::uint32 PLUGIN_API release() override { return 1; }
};

int main() {
  using namespace Steinberg;
  using namespace Steinberg::Vst;
  using namespace zaagbaker::ui;
  auto synth = std::make_unique<ZaagBakerSynth>();
  if (synth->initialize(nullptr) != kResultOk) return 1;
  ProcessSetup settings{kOffline, kSample32, 256, 48000};
  if (synth->setupProcessing(settings) != kResultOk || synth->setActive(true) != kResultOk) return 2;
  auto patch = zaagbaker::legacy::factory_patch(0);
  patch.ideal_note = 60;
  patch.mod_count = 1;
  patch.mod_order[0] = 0;
  patch.env[0].enabled = true;
  patch.env[0].loop = false;
  patch.env[0].beats = 2;
  patch.env[0].points = 2;
  patch.env[0].pts[0] = {0, 0, 0};
  patch.env[0].pts[1] = {1, 1, 0};
  synth->test_patch(patch);
  auto& live = synth->test_live();
  auto block = [&](int pitch = -1, bool on = false) {
    float l[256]{}, r[256]{};
    float* channels[] = {l, r};
    AudioBusBuffers bus{};
    bus.numChannels = 2;
    bus.channelBuffers32 = channels;
    TestEvents events;
    if (pitch >= 0) {
      Event e{};
      e.type = on ? Event::kNoteOnEvent : Event::kNoteOffEvent;
      if (on) { e.noteOn.pitch = static_cast<int16>(pitch); e.noteOn.velocity = 0.8f; }
      else e.noteOff.pitch = static_cast<int16>(pitch);
      events.events.push_back(e);
    }
    ProcessData data{};
    data.processMode = kOffline;
    data.symbolicSampleSize = kSample32;
    data.numSamples = 256;
    data.numOutputs = 1;
    data.outputs = &bus;
    data.inputEvents = &events;
    return synth->process(data) == kResultOk;
  };
  live.freeze_setup.store(2);
  for (int i = 0; i < 20; ++i) if (!block()) return 3;
  if (!live.note_held.load()) return 4;  // audition starts without a key press
  block(60, true); block(60, false);
  if (live.freeze_capture.load() || live.freeze_rejected_note.load() != 60) return 5;
  block(84, true); block(84, false);
  if (live.freeze_capture.load() || live.freeze_rejected_note.load() != 84) return 6;
  block(70, true);
  const auto captured = live.freeze_capture.load();
  if (freeze_capture_note(captured) != 70 || !live.freeze_preview_held.load()) return 7;
  const float held_position = live.env_pos[0].load();
  for (int i = 0; i < 20; ++i) block();
  if (std::abs(live.env_pos[0].load() - held_position) > 0.001f) return 8;
  block(70, false);
  for (int i = 0; i < 20; ++i) block();
  // The clock advanced during the 20 frozen blocks as well as the 20 unfrozen blocks.
  if (live.freeze_preview_held.load() || live.freeze_capture.load() != captured ||
      live.env_pos[0].load() <= held_position + 0.17f) return 9;
  live.freeze_audition_mode.store(kFreezeAuditionOff);
  block();
  block(71, true); block(71, false);
  if (live.freeze_capture.load() != captured || live.freeze_rejected_note.load() != 71) return 10;
  live.freeze_audition_mode.store(1);
  for (int i = 0; i < 80; ++i) block();
  const float before_retrigger = live.env_pos[0].load();
  for (int i = 0; i < 30; ++i) block();
  if (live.env_pos[0].load() >= before_retrigger) return 15;
  block(72, true);
  const auto next = live.freeze_capture.load();
  if (freeze_capture_note(next) != 72 || freeze_capture_beat(next) >= 1.0f) return 11;
  block(72, false);
  live.freeze_setup.store(0);
  block();
  patch.freezes[0].note = 72;
  patch.freezes[0].beat = 0.36f;
  patch.freezes[1] = {73, 0.02f};
  synth->test_patch(patch);
  block(60, true);
  for (int i = 0; i < 20; ++i) block();
  block(72, true);
  const float runtime_position = live.env_pos[0].load();
  if (std::abs(runtime_position - freeze_envelope_position(patch.freezes[0].beat, 2, 1)) > 0.001) return 12;
  for (int i = 0; i < 20; ++i) block();
  if (std::abs(live.env_pos[0].load() - runtime_position) > 0.001f) return 13;
  block(73, true);
  if (std::abs(live.env_pos[0].load() - 0.01f) > 0.001f) return 17;
  block(73, false);
  if (std::abs(live.env_pos[0].load() - runtime_position) > 0.001f) return 18;
  block(73, true);
  block(72, false);
  if (std::abs(live.env_pos[0].load() - 0.01f) > 0.001f) return 19;
  block(73, false);
  for (int i = 0; i < 20; ++i) block();
  if (live.env_pos[0].load() <= runtime_position) return 14;
  // Removing an assignment while its control is held must consume its pending release,
  // and the same key must become an ordinary playable note afterwards.
  block(72, true);
  patch.freezes[0].note = -1;
  synth->test_patch(patch);
  block(72, false);
  block(72, true);
  for (int i = 0; i < 2; ++i) block();
  if (!live.note_held.load() || synth->test_voice_pitch() != 72) return 16;
  block(72, false);
  synth->setActive(false);
  synth->terminate();
  return 0;
}
