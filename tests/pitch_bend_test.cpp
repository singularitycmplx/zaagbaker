// Pitch bend and per-note tuning reach the oscillators themselves, before the signal path:
// a host's bend moves every oscillator by the same amount, on top of its own semitone settings.
#include "../src/zaagbaker_synth.cpp"

#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

#include "rack/oscillator.h"

using namespace Steinberg;
using namespace Steinberg::Vst;
using namespace zaagbaker::ui;

namespace {

int failures = 0;
void check(bool ok, const std::string& what) {
  if (!ok) {
    ++failures;
    std::printf("FAIL: %s\n", what.c_str());
  }
}

struct Events : IEventList {
  std::vector<Event> events;
  int32 PLUGIN_API getEventCount() override { return static_cast<int32>(events.size()); }
  tresult PLUGIN_API getEvent(int32 i, Event& event) override { event = events[i]; return kResultOk; }
  tresult PLUGIN_API addEvent(Event& event) override { events.push_back(event); return kResultOk; }
  tresult PLUGIN_API queryInterface(const TUID, void** out) override { *out = nullptr; return kNoInterface; }
  uint32 PLUGIN_API addRef() override { return 1; }
  uint32 PLUGIN_API release() override { return 1; }
};

struct ValueQueue : IParamValueQueue {
  ParamID id = 0;
  std::vector<int32> offsets;
  std::vector<ParamValue> values;
  ParamID PLUGIN_API getParameterId() override { return id; }
  int32 PLUGIN_API getPointCount() override { return static_cast<int32>(values.size()); }
  tresult PLUGIN_API getPoint(int32 i, int32& offset, ParamValue& value) override {
    if (i < 0 || i >= getPointCount()) return kResultFalse;
    offset = offsets[static_cast<std::size_t>(i)];
    value = values[static_cast<std::size_t>(i)];
    return kResultOk;
  }
  tresult PLUGIN_API addPoint(int32 offset, ParamValue value, int32& index) override {
    index = getPointCount();
    offsets.push_back(offset);
    values.push_back(value);
    return kResultOk;
  }
  tresult PLUGIN_API queryInterface(const TUID, void** out) override { *out = nullptr; return kNoInterface; }
  uint32 PLUGIN_API addRef() override { return 1; }
  uint32 PLUGIN_API release() override { return 1; }
};

struct Params : IParameterChanges {
  std::vector<ValueQueue*> queues;
  int32 PLUGIN_API getParameterCount() override { return static_cast<int32>(queues.size()); }
  IParamValueQueue* PLUGIN_API getParameterData(int32 i) override {
    return i >= 0 && i < getParameterCount() ? queues[static_cast<std::size_t>(i)] : nullptr;
  }
  IParamValueQueue* PLUGIN_API addParameterData(const ParamID& id, int32& index) override {
    auto* q = new ValueQueue;
    q->id = id;
    index = getParameterCount();
    queues.push_back(q);
    return q;
  }
  tresult PLUGIN_API queryInterface(const TUID, void** out) override { *out = nullptr; return kNoInterface; }
  uint32 PLUGIN_API addRef() override { return 1; }
  uint32 PLUGIN_API release() override { return 1; }
};

Patch test_patch() {
  Patch patch;
  patch.osc_count = 1;
  patch.osc_order[0] = 0;
  Oscillator osc = default_oscillator(OscKind::Sub);
  osc.wave = 4;  // a sine, so the zero crossings measure the oscillator itself
  osc.level = 1.0f;
  osc.semi = 0.0f;
  osc.fine = 0.0f;
  osc.octave = 0.0f;
  osc.lowpass_hz = 20000.0f;
  patch.osc[0] = osc;
  patch.pitch.enabled = false;
  patch.output_db = 0.0f;
  return patch;
}

// The oscillator's frequency over the last second of a two-second held note. `bend` is the
// parameter's normalized value (0.5 is centred); `tuning` is the note-on tuning in cents.
double frequency(double bend, double tuning, float semitone = 0.0f) {
  auto synth = std::make_unique<ZaagBakerSynth>();
  if (synth->initialize(nullptr) != kResultOk) return -1.0;
  ProcessSetup setup{kOffline, kSample32, 256, 48000};
  if (synth->setupProcessing(setup) != kResultOk || synth->setActive(true) != kResultOk) return -1.0;
  Patch patch = test_patch();
  patch.osc[0].semi = semitone;
  synth->test_patch(patch);

  constexpr int kBlock = 256, kBlocks = 375;  // two seconds at 48 kHz
  std::vector<float> out;
  out.reserve(kBlocks * kBlock);
  for (int b = 0; b < kBlocks; ++b) {
    float left[kBlock]{}, right[kBlock]{};
    float* channels[] = {left, right};
    AudioBusBuffers bus{};
    bus.numChannels = 2;
    bus.channelBuffers32 = channels;
    Events events;
    if (b == 0) {
      Event note{};
      note.type = Event::kNoteOnEvent;
      note.noteOn.pitch = 69;  // A4
      note.noteOn.velocity = 1.0f;
      note.noteOn.tuning = static_cast<float>(tuning);
      events.events.push_back(note);
    }
    ValueQueue bend_queue;
    bend_queue.id = kPitchBendId;
    int32 point_index = 0;
    bend_queue.addPoint(0, bend, point_index);
    Params params;
    params.queues.push_back(&bend_queue);
    ProcessData data{};
    data.processMode = kOffline;
    data.symbolicSampleSize = kSample32;
    data.numSamples = kBlock;
    data.numOutputs = 1;
    data.outputs = &bus;
    data.inputEvents = &events;
    data.inputParameterChanges = &params;
    if (synth->process(data) != kResultOk) return -1.0;
    out.insert(out.end(), left, left + kBlock);
  }
  int crossings = 0;
  for (std::size_t i = 48000 + 1; i < out.size(); ++i)
    if (out[i - 1] < 0.0f && out[i] >= 0.0f) ++crossings;
  return static_cast<double>(crossings);
}

bool near(double got, double want, double slack) { return std::fabs(got - want) < slack; }

}  // namespace

int main() {
  const double a4 = 440.0, up1 = a4 * std::pow(2.0, 1.0 / 12.0), up2 = a4 * std::pow(2.0, 2.0 / 12.0);
  check(near(frequency(0.5, 0.0), a4, 3.0), "centred bend leaves the oscillator at A4");
  check(near(frequency(0.75, 0.0), up1, 3.0), "a host bend of +1 semitone raises the oscillator one semitone");
  check(near(frequency(0.25, 0.0), a4 * std::pow(2.0, -1.0 / 12.0), 3.0),
        "a host bend of -1 semitone lowers the oscillator one semitone");
  check(near(frequency(1.0, 0.0), up2, 3.0), "full deflection is +2 semitones");
  check(near(frequency(0.75, 0.0, 12.0f), up1 * 2.0, 5.0),
        "the bend adds to the oscillator's own semitone setting");
  check(near(frequency(0.5, 100.0), up1, 3.0), "note-on tuning moves the oscillator");
  check(near(frequency(0.75, -100.0), a4, 3.0), "note tuning and bend combine");
  check(near(frequency(0.5, 0.0, 7.0f), a4 * std::pow(2.0, 7.0 / 12.0), 4.0),
        "a bare oscillator setting still works with bend centred");
  if (failures == 0) std::printf("pitch bend ALL OK\n");
  return failures == 0 ? 0 : 1;
}
