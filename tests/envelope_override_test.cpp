// The envelope override: the fader's beat position holds every envelope, and switching it off
// gives the normal clocks back.
#include "../src/zaagbaker_synth.cpp"

#include <cmath>
#include <memory>
#include <vector>

using namespace Steinberg;
using namespace Steinberg::Vst;
using namespace zaagbaker::ui;

namespace {
bool near(float a, double b) { return std::abs(static_cast<double>(a) - b) < 0.002; }

struct Events : IEventList {
  std::vector<Event> events;
  int32 PLUGIN_API getEventCount() override { return static_cast<int32>(events.size()); }
  tresult PLUGIN_API getEvent(int32 i, Event& event) override { event = events[i]; return kResultOk; }
  tresult PLUGIN_API addEvent(Event& event) override { events.push_back(event); return kResultOk; }
  tresult PLUGIN_API queryInterface(const TUID, void** out) override { *out = nullptr; return kNoInterface; }
  uint32 PLUGIN_API addRef() override { return 1; }
  uint32 PLUGIN_API release() override { return 1; }
};
}  // namespace

int main() {
  auto synth = std::make_unique<ZaagBakerSynth>();
  if (synth->initialize(nullptr) != kResultOk) return 1;
  ProcessSetup settings{kOffline, kSample32, 256, 48000};
  if (synth->setupProcessing(settings) != kResultOk || synth->setActive(true) != kResultOk) return 2;

  Patch patch = zaagbaker::legacy::factory_patch(0);
  patch.ideal_note = 60;
  patch.mod_count = 3;
  for (int i = 0; i < 3; ++i) {
    patch.mod_order[i] = i;
    patch.env[i].enabled = true;
    patch.env[i].points = 2;
    patch.env[i].pts[0] = {0, 0, 0};
    patch.env[i].pts[1] = {1, 1, 0};
  }
  patch.env[0].beats = 1;
  patch.env[1].beats = 2;
  patch.env[2].beats = 4;
  patch.macro_mode[0] = 1;  // once
  patch.macro_mode[1] = 3;  // loop
  patch.macro_mode[2] = 2;  // every beat
  synth->test_patch(patch);
  auto& live = synth->test_live();

  auto block = [&](int pitch = -1, bool on = false) {
    float l[256]{}, r[256]{};
    float* channels[] = {l, r};
    AudioBusBuffers bus{};
    bus.numChannels = 2;
    bus.channelBuffers32 = channels;
    Events events;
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

  block(60, true);
  block();

  // At one beat: once is at its end, loop is halfway, every-beat has just restarted.
  live.envelope_override_on.store(true, std::memory_order_relaxed);
  live.envelope_override_beats.store(1.0f, std::memory_order_relaxed);
  block();
  if (!near(live.env_pos[0].load(), 1.0) || !near(live.env_pos[1].load(), 0.5) ||
      !near(live.env_pos[2].load(), 0.0)) return 3;

  // At two and a half beats: loop is a quarter in; every-beat is an eighth into the new beat.
  live.envelope_override_beats.store(2.5f, std::memory_order_relaxed);
  block();
  if (!near(live.env_pos[0].load(), 1.0) || !near(live.env_pos[1].load(), 0.25) ||
      !near(live.env_pos[2].load(), 0.125)) return 4;

  // The fader holds them still while the transport keeps moving underneath.
  const float held = live.env_pos[2].load();
  for (int i = 0; i < 20; ++i) block();
  if (!near(live.env_pos[2].load(), held)) return 5;

  // Off gives the normal clocks back: a one-beat once envelope has restarted from the top.
  live.envelope_override_on.store(false, std::memory_order_relaxed);
  block();
  const float first = live.env_pos[0].load();
  for (int i = 0; i < 20; ++i) block();
  if (!(live.env_pos[0].load() > first) || first >= 0.99f) return 6;

  // The host automation path lands in the same place.
  live.envelope_override_on.store(true, std::memory_order_relaxed);
  live.envelope_override_beats.store(3.25f, std::memory_order_relaxed);
  block();
  if (!near(live.env_pos[1].load(), 0.625) || !near(live.env_pos[2].load(), 0.0625)) return 7;

  block(60, false);

  // A beat-synced oscillator restarts when the fader crosses a beat line in one smooth move, if the
  // restart is on. A jump across a beat does not restart it, and nor does a fader that stays put.
  Patch beat{};
  add_oscillator(beat, 0, OscKind::Sub);
  beat.osc[0].phase_sync = true;
  beat.osc[0].retrigger_mode = 2;
  beat.mod_count = 0;
  // The biggest second difference of the output relative to its peak. The fader moves from `from`
  // to `to` over `ramp` blocks, starting at block 200.
  const auto biggest_step = [&](bool locked, bool restart, float from, float to, int ramp) {
    synth->setActive(false);
    synth->setActive(true);
    synth->test_patch(beat);
    live.envelope_override_on.store(locked, std::memory_order_relaxed);
    live.envelope_override_restart.store(restart, std::memory_order_relaxed);
    live.envelope_override_beats.store(from, std::memory_order_relaxed);
    synth->test_notes().push({34, true, 0.8f});
    std::vector<float> out;
    for (int b = 0; b < 400; ++b) {
      if (b >= 200) {
        const float t = std::min(1.0f, static_cast<float>(b - 199) / static_cast<float>(ramp));
        live.envelope_override_beats.store(from + (to - from) * t, std::memory_order_relaxed);
      }
      float l[256]{}, r[256]{};
      float* channels[] = {l, r};
      AudioBusBuffers bus{};
      bus.numChannels = 2;
      bus.channelBuffers32 = channels;
      ProcessData data{};
      data.processMode = kOffline;
      data.symbolicSampleSize = kSample32;
      data.numSamples = 256;
      data.numOutputs = 1;
      data.outputs = &bus;
      synth->process(data);
      out.insert(out.end(), l, l + 256);
    }
    float step = 0.0f, peak = 0.0f;
    for (std::size_t i = 20000; i < out.size(); ++i) {
      step = std::max(step, std::abs(out[i] - 2.0f * out[i - 1] + out[i - 2]));
      peak = std::max(peak, std::abs(out[i]));
    }
    return peak > 0.01f ? step / peak : -1.0f;
  };
  const float free_running = biggest_step(false, false, 0.25f, 0.25f, 20);
  if (free_running < 0.001f) return 9;
  if (biggest_step(true, true, 0.25f, 0.25f, 20) > 0.001f) return 8;     // a still fader
  if (biggest_step(true, true, 0.25f, 0.9f, 20) > 0.001f) return 10;      // smooth, no beat line
  const float across = biggest_step(true, true, 0.25f, 1.25f, 20);        // smooth, across beat 1
  if (across < 0.001f || across > 0.05f) return 11;
  if (biggest_step(true, false, 0.25f, 1.25f, 20) > 0.001f) return 12;   // restart switched off
  if (biggest_step(true, true, 0.25f, 1.25f, 1) > 0.001f) return 13;     // a jump across the beat

  synth->setActive(false);
  synth->terminate();
  return 0;
}
