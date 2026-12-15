// The built plugin module, end to end: saved state (the current format, the earlier ones and
// damaged ones), that edits change the sound and survive saving, and (with $DISPLAY) that mouse
// edits in the real editor window reach the synth. Linux only.
// Usage: plugin_test <path to the plugin's shared object>
#include <X11/Xlib.h>
#include <X11/keysym.h>
#include <dlfcn.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <functional>
#include <string>
#include <thread>
#include <vector>

#include "presets_generated.h"
#include "pluginterfaces/base/ibstream.h"
#include "pluginterfaces/base/ipluginbase.h"
#include "pluginterfaces/base/keycodes.h"
#include "pluginterfaces/gui/iplugview.h"
#include "pluginterfaces/vst/ivstaudioprocessor.h"
#include "pluginterfaces/vst/ivstcomponent.h"
#include "pluginterfaces/vst/ivsteditcontroller.h"
#include "pluginterfaces/vst/ivstevents.h"
#include "pluginterfaces/vst/ivstmidicontrollers.h"
#include "pluginterfaces/vst/ivstparameterchanges.h"

#include "rack/legacy.h"
#include "rack/patch_io.h"
#include "ui/editor.h"
#include "ui/modulation.h"
#include "ui/preset_library.h"
#include "ui/sample_library.h"
#include "ui/storage.h"

using namespace Steinberg;
using namespace Steinberg::Vst;
using namespace zaagbaker;
using namespace zaagbaker::ui;
namespace fs = std::filesystem;
namespace legacy = zaagbaker::legacy;

namespace {

// A populated patch for exercising legacy conversion and rack operations, not the installed bank.
Patch fixture_patch(int index) { return legacy::from_preset(kPresets[std::clamp(index, 0, kPresetCount - 1)]); }

int failures = 0;
void check(bool ok, const std::string& what) {
  std::printf("%-62s %s\n", what.c_str(), ok ? "ok" : "FAIL");
  if (!ok) ++failures;
}

// A state in memory.
struct Stream : IBStream {
  std::vector<char> data;
  std::size_t at = 0;
  tresult PLUGIN_API read(void* out, int32 n, int32* done) override {
    const std::size_t take = std::min<std::size_t>(std::max(n, 0), data.size() - at);
    if (take) std::memcpy(out, data.data() + at, take);
    at += take;
    if (done) *done = static_cast<int32>(take);
    return kResultOk;
  }
  tresult PLUGIN_API write(void* in, int32 n, int32* done) override {
    const std::size_t old = data.size();
    data.resize(old + static_cast<std::size_t>(std::max(n, 0)));
    if (n > 0) std::memcpy(data.data() + old, in, static_cast<std::size_t>(n));
    if (done) *done = n;
    return kResultOk;
  }
  tresult PLUGIN_API seek(int64, int32, int64*) override { return kResultFalse; }
  tresult PLUGIN_API tell(int64*) override { return kResultFalse; }
  tresult PLUGIN_API queryInterface(const TUID, void** o) override { *o = nullptr; return kNoInterface; }
  uint32 PLUGIN_API addRef() override { return 1; }
  uint32 PLUGIN_API release() override { return 1; }
  template <typename T>
  void put(const T& v) { write(const_cast<T*>(&v), sizeof v, nullptr); }
};

struct Events : IEventList {
  std::vector<Event> list;
  int32 PLUGIN_API getEventCount() override { return static_cast<int32>(list.size()); }
  tresult PLUGIN_API getEvent(int32 i, Event& out) override { out = list[i]; return kResultOk; }
  tresult PLUGIN_API addEvent(Event& e) override { list.push_back(e); return kResultOk; }
  tresult PLUGIN_API queryInterface(const TUID, void** o) override { *o = nullptr; return kNoInterface; }
  uint32 PLUGIN_API addRef() override { return 1; }
  uint32 PLUGIN_API release() override { return 1; }
};

struct LatencyHandler : IComponentHandler {
  int restarts = 0;
  tresult PLUGIN_API queryInterface(const TUID, void** o) override { *o = nullptr; return kNoInterface; }
  uint32 PLUGIN_API addRef() override { return 1; }
  uint32 PLUGIN_API release() override { return 1; }
  tresult PLUGIN_API beginEdit(ParamID) override { return kResultOk; }
  tresult PLUGIN_API performEdit(ParamID, ParamValue) override { return kResultOk; }
  tresult PLUGIN_API endEdit(ParamID) override { return kResultOk; }
  tresult PLUGIN_API restartComponent(int32 flags) override {
    if (flags & kLatencyChanged) ++restarts;
    return kResultOk;
  }
};

// One pitch bend automation queue, sent with a block.
struct BendQueue : IParamValueQueue {
  ParamID id = 0;
  ParamValue value = 0.5;
  ParamID PLUGIN_API getParameterId() override { return id; }
  int32 PLUGIN_API getPointCount() override { return 1; }
  tresult PLUGIN_API getPoint(int32 i, int32& offset, ParamValue& out) override {
    if (i != 0) return kResultFalse;
    offset = 0;
    out = value;
    return kResultOk;
  }
  tresult PLUGIN_API addPoint(int32, ParamValue, int32&) override { return kResultFalse; }
  tresult PLUGIN_API queryInterface(const TUID, void** o) override { *o = nullptr; return kNoInterface; }
  uint32 PLUGIN_API addRef() override { return 1; }
  uint32 PLUGIN_API release() override { return 1; }
};
struct BendChanges : IParameterChanges {
  BendQueue queue;
  int32 PLUGIN_API getParameterCount() override { return 1; }
  IParamValueQueue* PLUGIN_API getParameterData(int32 i) override { return i == 0 ? &queue : nullptr; }
  IParamValueQueue* PLUGIN_API addParameterData(const ParamID&, int32&) override { return nullptr; }
  tresult PLUGIN_API queryInterface(const TUID, void** o) override { *o = nullptr; return kNoInterface; }
  uint32 PLUGIN_API addRef() override { return 1; }
  uint32 PLUGIN_API release() override { return 1; }
};

constexpr int32 kMagicCurrent = 0x395A4730, kMagic4 = 0x345A4730, kMagic3 = 0x335A4730, kMagic2 = 0x325A4730;

// The saved state of the old formats, for the factory preset with the given edits.
Stream state_of(int preset, const PresetData& p, int32 magic = kMagicCurrent) {
  Stream s;
  s.put(magic);
  s.put(static_cast<int32>(preset));
  s.put(0.0f);
  s.put(160.0f);
  const auto bytes = write_patch(legacy::from_preset(p));
  s.put(static_cast<int32>(bytes.size()));
  s.write(const_cast<uint8_t*>(bytes.data()), static_cast<int32>(bytes.size()), nullptr);
  return s;
}

// What the plugin saves for a patch that is `p`, from the factory preset: the same bytes.
std::vector<uint8_t> expected(const PresetData& p) { return write_patch(legacy::from_preset(p)); }

// A route in saved-state numbering, as the factory presets store it: target 1-based.
void add_route(PresetData& p, int env, int index, LinkMode mode, float strength) {
  p.env[env].enabled = true;
  p.routes[p.route_count++] = {env, index + 1, mode == LinkMode::Down ? -strength : strength,
                               mode == LinkMode::Center ? 1 : 0};
}
void clear_routes(PresetData& p) { p.route_count = 0; }

// The first band of the main EQ that is off.
int free_eq_slot(const PresetData& p) {
  for (int i = 0; i < 16; ++i)
    if (!p.eq[i].enabled) return i;
  return -1;
}

struct Plugin {
  IPluginFactory* factory;
  IComponent* component = nullptr;
  FUnknownPtr<IAudioProcessor> processor{nullptr};
  FUnknownPtr<IEditController> controller{nullptr};
  explicit Plugin(IPluginFactory* f) : factory(f) {
    PClassInfo info;
    factory->getClassInfo(0, &info);
    factory->createInstance(info.cid, IComponent::iid, reinterpret_cast<void**>(&component));
    component->initialize(nullptr);
    processor = component;
    controller = component;
    ProcessSetup setup{kOffline, kSample32, 256, 48000};
    processor->setupProcessing(setup);
    component->activateBus(kAudio, kOutput, 0, true);
    component->setActive(true);
  }
  ~Plugin() {
    component->setActive(false);
    component->terminate();
    processor = nullptr;
    controller = nullptr;
    component->release();
  }
  bool load(Stream s) {
    // Test helpers build a patch-only state; supply the name and author required by GZC.
    int32 magic = 0, count = 0;
    if (s.data.size() >= 20) {
      std::memcpy(&magic, s.data.data(), 4);
      std::memcpy(&count, s.data.data() + 16, 4);
      if (magic == kMagicCurrent && count >= 0 && static_cast<std::size_t>(count) <= s.data.size() - 20) {
        const int32 current = 0x435A4730;
        std::memcpy(s.data.data(), &current, 4);
        s.data.insert(s.data.begin() + 20 + count, 128 + 129 + sizeof(int32), 0);
      }
    }
    s.at = 0;
    return component->setState(&s) == kResultOk;
  }
  // The saved part of the patch, as the plugin writes it now.
  std::vector<uint8_t> saved() {
    Stream s;
    component->getState(&s);
    int32 magic = 0, size = 0;
    std::memcpy(&magic, s.data.data(), 4);
    std::memcpy(&size, s.data.data() + 16, 4);
    if (magic != 0x435A4730) std::printf("unexpected state format\n");
    return {s.data.begin() + 20, s.data.begin() + 20 + size};
  }
  // The patch the plugin holds, parsed from what it saved.
  Patch patch(int preset) {
    const auto bytes = saved();
    Patch p = fixture_patch(preset);
    if (!read_patch(p, bytes.data(), bytes.size())) std::printf("unreadable state\n");
    return p;
  }
  // Blocks of audio; a note starts with the first.
  std::vector<float> render(int blocks, bool note = true, int pitch = 65, bool stopped_context = false) {
    std::vector<float> out;
    for (int b = 0; b < blocks; ++b) {
      float left[256] = {}, right[256] = {};
      float* channels[2] = {left, right};
      AudioBusBuffers bus;
      bus.numChannels = 2;
      bus.channelBuffers32 = channels;
      Events events;
      if (b == 0 && note) {
        Event e{};
        e.type = Event::kNoteOnEvent;
        e.noteOn.pitch = static_cast<int16>(pitch);
        e.noteOn.velocity = 1.0f;
        events.addEvent(e);
      }
      ProcessData data{};
      data.processMode = kOffline;
      data.symbolicSampleSize = kSample32;
      data.numSamples = 256;
      data.numOutputs = 1;
      data.outputs = &bus;
      data.inputEvents = &events;
      ProcessContext context{};
      context.sampleRate = 48000;
      context.state = ProcessContext::kTempoValid | ProcessContext::kProjectTimeMusicValid;
      context.tempo = 160.0;
      if (stopped_context) data.processContext = &context;
      processor->process(data);
      out.insert(out.end(), left, left + 256);
    }
    return out;
  }
  // Blocks of audio with a held note and a pitch bend sent every block (0.5 is centred).
  std::vector<float> render_bend(int blocks, double bend, int pitch = 65) {
    std::vector<float> out;
    for (int b = 0; b < blocks; ++b) {
      float left[256] = {}, right[256] = {};
      float* channels[2] = {left, right};
      AudioBusBuffers bus;
      bus.numChannels = 2;
      bus.channelBuffers32 = channels;
      Events events;
      if (b == 0) {
        Event e{};
        e.type = Event::kNoteOnEvent;
        e.noteOn.pitch = static_cast<int16>(pitch);
        e.noteOn.velocity = 1.0f;
        events.addEvent(e);
      }
      BendChanges changes;
      changes.queue.id = static_cast<ParamID>(kParamPitchBend);
      changes.queue.value = bend;
      ProcessData data{};
      data.processMode = kOffline;
      data.symbolicSampleSize = kSample32;
      data.numSamples = 256;
      data.numOutputs = 1;
      data.outputs = &bus;
      data.inputEvents = &events;
      data.inputParameterChanges = &changes;
      processor->process(data);
      out.insert(out.end(), left, left + 256);
    }
    return out;
  }
};

// The sound a preset makes, after loading the given state.
void test_state(IPluginFactory* f) {
  constexpr int kPreset = 5;  // Walrus on Espresso
  const PresetData factory = kPresets[kPreset];
  auto sound = [&](const PresetData& p) {
    Plugin plugin(f);
    check(plugin.load(state_of(kPreset, p)), "state loads");
    return plugin.render(150);
  };
  const std::vector<float> original = sound(factory);
  {
    Plugin plugin(f);
    check(plugin.load(state_of(kPreset, factory)), "stopped transport: state loads");
    check(plugin.render(150, true, 65, true) == original,
          "stopped transport: note modulation matches playback without a transport");
  }
  double energy = 0;
  for (float v : original) energy += v * v;
  check(energy > 1.0, "the preset makes sound");
  check(sound(factory) == original, "rendering is repeatable");
  {
    Plugin plugin(f);
    plugin.load(state_of(kPreset, factory));
    check(plugin.saved() == expected(factory), "an unedited preset saves unchanged");
  }
  auto differs = [&](const char* what, const std::function<void(PresetData&)>& edit) {
    PresetData p = factory;
    edit(p);
    check(sound(p) != original, std::string("changes the sound: ") + what);
    Plugin plugin(f);
    plugin.load(state_of(kPreset, p));
    check(plugin.saved() == expected(p), std::string("survives save: ") + what);
  };
  differs("an added EQ band", [](PresetData& p) { p.eq[free_eq_slot(p)] = ui::new_band(500, 30); });
  differs("a band's type", [](PresetData& p) { p.eq[0].type = 0; });
  differs("a comb band", [](PresetData& p) { p.eq[0].type = 7; });
  differs("a removed band", [](PresetData& p) { p.eq[3].enabled = false; });
  differs("a band's Q", [](PresetData& p) { p.eq[2].q *= 4; });
  differs("a bank switched off", [](PresetData& p) { p.post_on = !p.post_on; });
  differs("a shaper point", [](PresetData& p) { ui::insert_shaper_point(p.shaper, 0.3f, 0.1f); });
  differs("the shaper dry/wet", [](PresetData& p) { p.shaper.mix = 0.4f; });
  // The envelope the first route drives.
  int routed = 0;
  for (int r = 0; r < factory.route_count; ++r)
    if (factory.env[factory.routes[r].source].enabled && factory.routes[r].target > 0) {
      routed = factory.routes[r].source;
      break;
    }
  for (int type = 1; type < dsp::kSegmentTypes; ++type) {
    differs(("envelope segment type " + std::to_string(type)).c_str(), [&](PresetData& p) {
      for (int i = 0; i < p.env[routed].points; ++i) {
        p.env[routed].pts[i].type = type;
        p.env[routed].pts[i].curve = type == dsp::kSegmentSCurve ? 1.0f : -0.9f;
      }
    });
  }
  differs("an added envelope point", [&](PresetData& p) {
    EnvShape e = ui::read_env(p, routed);
    ui::insert_env_point(e, 16, 0.2f, 0.05f);
    ui::insert_env_point(e, 16, 0.3f, 0.95f);
    ui::write_env(p, routed, e);
  });
  differs("an oscillator envelope", [](PresetData& p) {
    OscData& osc = p.osc[2];
    EnvShape e;
    e.points = osc.points;
    std::copy(osc.pts, osc.pts + osc.points, e.pts);
    ui::insert_env_point(e, 12, 0.1f, 0.0f);
    std::copy(e.pts, e.pts + e.points, osc.pts);
    osc.points = e.points;
    osc.env_enabled = true;
  });

  // Modulation links: each way of modulating sounds different, and removing them too.
  {
    auto linked = [&](LinkMode mode) {
      PresetData p = factory;
      add_route(p, 2, 0, mode, 0.8f);
      return sound(p);
    };
    const auto up = linked(LinkMode::Up), down = linked(LinkMode::Down), centered = linked(LinkMode::Center);
    check(up != original && down != original && centered != original, "changes the sound: a new link");
    check(up != down && up != centered && down != centered, "up, down and centered differ");
  }
  differs("removed links", [](PresetData& p) { clear_routes(p); });
  differs("a link to the clip drive", [](PresetData& p) { add_route(p, 3, 122, LinkMode::Up, 0.9f); });
  {
    PresetData edited = factory;
    edited.eq[1].gain_db = 18.0f;
    const auto bytes = legacy::write_state(edited, 3);
    Stream old;
    old.put(kMagic3);
    old.put(static_cast<int32>(kPreset));
    old.put(0.0f);
    old.put(160.0f);
    old.put(static_cast<int32>(bytes.size()));
    old.write(const_cast<uint8_t*>(bytes.data()), static_cast<int32>(bytes.size()), nullptr);
    Plugin plugin(f);
    check(!plugin.load(old), "a removed-bank version 3 state is refused");
  }

  // The previous state formats still load, and mean the same.
  {
    PresetData edited = factory;
    edited.eq[1].freq = 900.0f;
    edited.eq[1].gain_db = 20.0f;
    const std::vector<float> fields = legacy::snapshot_fields(edited);
    Stream old;
    old.put(kMagic2);
    old.put(static_cast<int32>(kPreset));
    old.put(0.0f);
    old.put(160.0f);
    old.put(static_cast<int32>(fields.size()));
    old.write(const_cast<float*>(fields.data()), static_cast<int32>(fields.size() * 4), nullptr);
    Plugin plugin(f);
    check(!plugin.load(old), "a removed-bank version 2 state is refused");
  }
  {
    Plugin plugin(f);
    plugin.load(state_of(kPreset, factory));
    const auto before = plugin.saved();
    Stream cut = state_of(kPreset, factory, kMagicCurrent);
    cut.data.resize(cut.data.size() / 2);
    check(!plugin.load(cut), "a cut-off state is refused");
    Stream junk;
    junk.put(static_cast<int32>(0x12345678));
    check(!plugin.load(junk), "an unknown state is refused");
    Stream huge;
    huge.put(kMagicCurrent);
    huge.put(static_cast<int32>(0));
    huge.put(0.0f);
    huge.put(120.0f);
    huge.put(static_cast<int32>(0x7FFFFFFF));
    check(!plugin.load(huge), "an absurd length is refused");
    check(plugin.saved() == before, "refused states change nothing");
  }
}

// The rack: adding, moving and removing modules reach the sound and survive saving.
void test_rack(IPluginFactory* f) {
  constexpr int kPreset = 5;
  Plugin plugin(f);
  plugin.load(state_of(kPreset, kPresets[kPreset]));
  const auto base = plugin.render(120);
  Patch p = fixture_patch(kPreset);
  ModuleData clip = make_module(ModuleType::HardClip, 900);
  clip.p[0] = 90;
  // Before the waveshaper: the factory curve already holds the signal at full scale, so a clip
  // after it would change nothing.
  apply_edit(p, Edit::insert(clip, 0));
  // The rack changes through a state load (edits reach the plugin through the editor's queue,
  // which test_live_editing covers).
  Plugin loaded(f);
  Stream s;
  s.put(kMagicCurrent);
  s.put(static_cast<int32>(kPreset));
  s.put(0.0f);
  s.put(160.0f);
  const auto bytes = write_patch(p);
  s.put(static_cast<int32>(bytes.size()));
  s.write(const_cast<uint8_t*>(bytes.data()), static_cast<int32>(bytes.size()), nullptr);
  check(loaded.load(s), "a state with a clip module loads");
  check(loaded.saved() == bytes, "the rack round-trips through the plugin");
  check(loaded.render(120) != base, "an added clip changes the sound");
  Patch back = loaded.patch(kPreset);
  check(module_index(back.rack, 900) == 0, "the module is where it was put");

  // Settings the earlier formats do not hold (the flanger, the clipper, the gate, the reverb's
  // size) are saved with the rack: changing them changes the sound and the saved state.
  auto with_module = [&](int uid, const std::function<void(ModuleData&)>& change) {
    Patch q = fixture_patch(kPreset);
    ModuleData* m = find_module(q.rack, uid);
    change(*m);
    Stream state;
    state.put(kMagicCurrent);
    state.put(static_cast<int32>(kPreset));
    state.put(0.0f);
    state.put(160.0f);
    const auto body = write_patch(q);
    state.put(static_cast<int32>(body.size()));
    state.write(const_cast<uint8_t*>(body.data()), static_cast<int32>(body.size()), nullptr);
    return std::make_pair(state, body);
  };
  const std::pair<const char*, std::pair<int, std::function<void(ModuleData&)>>> edits[] = {
      {"the flanger", {legacy::kUidFlanger, [](ModuleData& m) { m.p[0] = 80; }}},
      {"the clipper drive", {legacy::kUidClipper, [](ModuleData& m) { m.p[0] = 12; }}},
      {"the gate", {legacy::kUidGate, [](ModuleData& m) { m.enabled = !m.enabled; }}},
      {"the space size", {legacy::kUidSpace, [](ModuleData& m) { m.p[1] = 1.6f; }}},
  };
  for (const auto& [what, edit] : edits) {
    Plugin plugin_a(f);
    plugin_a.load(state_of(kPreset, kPresets[kPreset]));
    const auto original_sound = plugin_a.render(120);
    auto [state, body] = with_module(edit.first, edit.second);
    Plugin changed(f);
    check(changed.load(state), std::string("a state with ") + what + " loads");
    check(changed.saved() == body, std::string("survives save: ") + what);
    check(changed.render(120) != original_sound, std::string("changes the sound: ") + what);
  }
}

// Mouse edits in the real window, through the queue, into the synth.
// The master pitch is a state tail after the patch: its semitones. It is always on, so a state
// without the tail sounds at 0 semitones. The tail must be saved back with the state.
void test_master_pitch(IPluginFactory* f) {
  const int kPreset = 0;
  const int32 kTag = 0x43544950;  // "PITC"
  Patch p = fixture_patch(kPreset);
  const auto bytes = write_patch(p);
  auto state = [&](bool with_tail, float semitones) {
    Stream s;
    s.put(kMagicCurrent);
    s.put(static_cast<int32>(kPreset));
    s.put(0.0f);
    s.put(160.0f);
    s.put(static_cast<int32>(bytes.size()));
    s.write(const_cast<uint8_t*>(bytes.data()), static_cast<int32>(bytes.size()), nullptr);
    if (with_tail) {
      s.put(kTag);
      s.put(semitones);
    }
    return s;
  };
  Plugin plain(f);
  check(plain.load(state(false, 0.0f)), "a state without the master pitch tail loads");
  const auto base = plain.render(120);
  Plugin unity(f);
  check(unity.load(state(true, 0.0f)), "a state with the master pitch at 0 loads");
  check(unity.render(120) == base, "0 semitones renders the same as a state without the tail");
  Plugin tuned(f);
  check(tuned.load(state(true, 12.0f)), "a state with the master pitch tail loads");
  check(tuned.render(120) != base, "the master pitch at +12 changes the sound");
  Stream saved;
  tuned.component->getState(&saved);
  // The A/B snapshots follow the pitch settings, so locate the tail via the patch and baseline
  // lengths rather than assuming it is a fixed distance from the end of the stream.
  auto tail_offset = [](const Stream& stream) -> std::size_t {
    if (stream.data.size() < 20) return stream.data.size();
    int32 patch_size = 0, baseline_size = 0;
    std::memcpy(&patch_size, stream.data.data() + 16, 4);
    if (patch_size < 0) return stream.data.size();
    const std::size_t baseline_at = 20 + static_cast<std::size_t>(patch_size) + 128 + 129;
    if (baseline_at + 4 > stream.data.size()) return stream.data.size();
    std::memcpy(&baseline_size, stream.data.data() + baseline_at, 4);
    if (baseline_size < 0) return stream.data.size();
    return baseline_at + 4 + (baseline_size ? static_cast<std::size_t>(baseline_size) + 128 : 0);
  };
  const auto& d = saved.data;
  int32 tag = 0;
  float st = 0.0f;
  const auto tail = tail_offset(saved);
  if (tail + 12 <= d.size()) {
    std::memcpy(&tag, d.data() + tail, 4);
    std::memcpy(&st, d.data() + tail + 4, 4);
  }
  check(tag == kTag && st == 12.0f, "the master pitch is saved with the state");
  int32 mapping = 1;
  if (tail + 12 <= d.size()) std::memcpy(&mapping, d.data() + tail + 8, 4);
  check(mapping == 1, "key mapped pitch defaults on for older states");
  Stream disabled = state(true, 12.0f);
  disabled.put(static_cast<int32>(0));
  Plugin unmapped(f);
  check(unmapped.load(disabled), "a state with key mapping disabled loads");
  Stream saved_disabled;
  unmapped.component->getState(&saved_disabled);
  if (tail_offset(saved_disabled) + 12 <= saved_disabled.data.size())
    std::memcpy(&mapping, saved_disabled.data.data() + tail_offset(saved_disabled) + 8, 4);
  check(mapping == 0, "disabled key mapping survives state save");
  Stream vocoder_state = state(true, 7.0f);
  vocoder_state.put(static_cast<int32>(1)); // key tracking
  vocoder_state.put(static_cast<int32>(1)); // vocoder
  Plugin vocoder(f);
  check(vocoder.load(vocoder_state), "phase vocoder state loads");
  Stream vocoder_saved;
  vocoder.component->getState(&vocoder_saved);
  int32 algorithm = -1;
  if (tail_offset(vocoder_saved) + 16 <= vocoder_saved.data.size())
    std::memcpy(&algorithm, vocoder_saved.data.data() + tail_offset(vocoder_saved) + 12, 4);
  check(algorithm == 1, "pitch algorithm survives state save");
  Stream advanced_state = state(true, -12.0f);
  advanced_state.put(static_cast<int32>(1));
  advanced_state.put(static_cast<int32>(2));
  Plugin advanced(f);
  check(advanced.load(advanced_state), "Signalsmith algorithm state loads");
  Stream advanced_saved;
  advanced.component->getState(&advanced_saved);
  if (tail_offset(advanced_saved) + 16 <= advanced_saved.data.size())
    std::memcpy(&algorithm, advanced_saved.data.data() + tail_offset(advanced_saved) + 12, 4);
  check(algorithm == 2, "Signalsmith algorithm survives state save");
  Stream settings_state = state(true, -12.0f);
  settings_state.put(int32{1}); settings_state.put(int32{2}); settings_state.put(int32{0x5347504d});
  settings_state.put(22.0f); settings_state.put(0.0f); settings_state.put(1400.0f); settings_state.put(-3.0f);
  Plugin configured(f);
  check(configured.load(settings_state), "master pitch settings load");
  Stream settings_saved;
  configured.component->getState(&settings_saved);
  float settings[4] = {};
  if (tail_offset(settings_saved) + 20 + sizeof(settings) <= settings_saved.data.size())
    std::memcpy(settings, settings_saved.data.data() + tail_offset(settings_saved) + 20, sizeof(settings));
  check(settings[0] == 22 && settings[1] == 0 && settings[2] == 1400 && settings[3] == -3,
        "all master pitch settings survive save");
  check(configured.render(120) != advanced.render(120), "saved master pitch settings reach the audio processor");
  // GLD1 precedes the optional LEG1 record, so the last word isn't necessarily the glide time.
  auto glide_offset = [](const Stream& stream) {
    for (const std::size_t tail : {8u, 16u}) {
      if (stream.data.size() < tail) continue;
      const auto at = stream.data.size() - tail;
      int32 tag = 0;
      std::memcpy(&tag, stream.data.data() + at, sizeof tag);
      if (tag == 0x31444c47) return at + sizeof tag;
    }
    return stream.data.size();
  };
  auto glide_of = [&](const Stream& stream) {
    float ms = -1.0f;
    const auto at = glide_offset(stream);
    if (at + sizeof ms <= stream.data.size()) std::memcpy(&ms, stream.data.data() + at, sizeof ms);
    return ms;
  };
  check(glide_of(settings_saved) == 0.0f, "states without a glide time load with no glide");
  Stream glide_state = settings_saved;
  const float glide_ms = 250.0f;
  const auto at = glide_offset(glide_state);
  if (at + sizeof glide_ms <= glide_state.data.size())
    std::memcpy(glide_state.data.data() + at, &glide_ms, sizeof glide_ms);
  glide_state.at = 0;
  Plugin gliding(f);
  check(gliding.component->setState(&glide_state) == kResultOk, "a state with a glide time loads");
  Stream glide_saved;
  gliding.component->getState(&glide_saved);
  check(glide_of(glide_saved) == glide_ms, "the glide time survives state save");
  Plugin mapped_key(f);
  check(mapped_key.load(state(false, 0.0f)), "default key mapping state loads");
  const auto mapped_audio = mapped_key.render(120, true, 84);
  check(std::all_of(mapped_audio.begin(), mapped_audio.end(), [](float v) { return v == 0.0f; }),
        "a mapped key alone does not play a note");
  const auto normal_audio = unmapped.render(120, true, 84);
  check(std::any_of(normal_audio.begin(), normal_audio.end(), [](float v) { return v != 0.0f; }),
        "the same key plays normally with mapping off");
  check(plain.saved() == bytes && tuned.saved() == bytes, "the patch itself is unchanged by the master pitch");
}

// MIDI pitch bend: the host asks the plugin which parameter receives it, and moving that parameter
// moves the audio. The editor does not show it.
void test_pitch_bend(IPluginFactory* f) {
  constexpr int kPreset = 0;
  Plugin plugin(f);
  plugin.load(state_of(kPreset, kPresets[kPreset]));
  IMidiMapping* mapping = nullptr;
  check(plugin.controller->queryInterface(IMidiMapping::iid, reinterpret_cast<void**>(&mapping)) == kResultOk,
        "the plugin exposes IMidiMapping");
  ParamID id = -1;
  check(mapping && mapping->getMidiControllerAssignment(0, 0, ControllerNumbers::kPitchBend, id) == kResultTrue,
        "MIDI pitch bend maps to a parameter");
  check(id == kParamPitchBend, "pitch bend uses the plugin's own parameter");
  ParamID other = -1;
  check(mapping && mapping->getMidiControllerAssignment(0, 0, ControllerNumbers::kCtrlVolume, other) == kResultFalse,
        "other MIDI controllers stay unmapped");
  if (mapping) mapping->release();

  const auto centred = plugin.render_bend(150, 0.5);
  const auto bent = plugin.render_bend(150, 1.0);
  check(centred != bent, "pitch bend changes the audio");
  double energy = 0.0;
  for (float v : bent) energy += v * v;
  check(energy > 1.0, "the bent note makes sound");
}

void test_rack_pitch_latency(IPluginFactory* f) {
  LatencyHandler handler;
  Plugin plugin(f);
  plugin.controller->setComponentHandler(&handler);
  const uint32 unit = plugin.processor->getLatencySamples();
  auto state = [](int count, bool enabled) {
    Patch p = fixture_patch(0);
    for (int i = 0; i < count; ++i) {
      auto module = make_module(ModuleType::PitchShift, 900 + i);
      module.enabled = enabled;
      apply_edit(p, Edit::insert(module, p.rack.count));
    }
    const auto bytes = write_patch(p);
    Stream s;
    s.put(kMagicCurrent); s.put(static_cast<int32>(0)); s.put(0.0f); s.put(120.0f);
    s.put(static_cast<int32>(bytes.size()));
    s.write(const_cast<uint8_t*>(bytes.data()), static_cast<int32>(bytes.size()), nullptr);
    return s;
  };
  check(plugin.load(state(2, true)), "two rack pitch modules load");
  check(plugin.processor->getLatencySamples() == 3 * unit, "host latency includes both rack modules");
  check(handler.restarts == 1, "host receives a latency change on state load");
  plugin.component->setActive(false);
  ProcessSetup high_rate{kOffline, kSample32, 256, 96000};
  check(plugin.processor->setupProcessing(high_rate) == kResultOk, "rack pitch accepts 96 kHz setup");
  plugin.component->setActive(true);
  check(plugin.processor->getLatencySamples() == 4096 + 2 * 8192,
        "host latency covers full grain range at 96 kHz");
  check(plugin.load(state(2, false)), "bypassed pitch modules load");
  check(plugin.processor->getLatencySamples() == 4096 + 2 * 8192 && handler.restarts == 1,
        "bypassed modules retain latency without restarting the host");
  check(plugin.load(state(0, true)), "rack without pitch modules loads");
  check(plugin.processor->getLatencySamples() == unit && handler.restarts == 2,
        "removing rack pitch modules reports lower latency");
  plugin.controller->setComponentHandler(nullptr);
}

// Adding a sampler and choosing its file in the real window, then opening the editor again.
void live_oscillators(IPluginFactory* f, Display* dpy) {
  // 0.1 s of a constant level, in the sample folder.
  std::vector<uint8_t> wav{'R', 'I', 'F', 'F', 0, 0, 0, 0, 'W', 'A', 'V', 'E', 'f', 'm', 't', ' ', 16, 0, 0, 0,
                           1, 0, 1, 0, 0x80, 0xbb, 0, 0, 0, 0x77, 1, 0, 2, 0, 16, 0, 'd', 'a', 't', 'a', 0, 0, 0, 0};
  for (int i = 0; i < 4800; ++i) wav.insert(wav.end(), {0, 0x20});
  const uint32_t riff = static_cast<uint32_t>(wav.size() - 8), data = 9600;
  std::memcpy(wav.data() + 4, &riff, 4);
  std::memcpy(wav.data() + 40, &data, 4);
  check(write_file_atomic(samples_dir() / "live.wav", wav.data(), wav.size()), "live: sample written");

  constexpr int kPreset = 5;
  Plugin plugin(f);
  plugin.load(state_of(kPreset, kPresets[kPreset]));
  plugin.render(2, false);
  auto wait = [](int ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); };
  Editor probe;  // a twin of the window's editor, to find things in it
  probe.set_patch(fixture_patch(kPreset));
  double now = 1.0;
  probe.tick(now);

  Window parent = 0, child = 0;
  IPlugView* view = nullptr;
  auto open = [&] {
    parent = XCreateSimpleWindow(dpy, DefaultRootWindow(dpy), 0, 0, kWidth, kHeight, 0, 0, 0);
    XMapWindow(dpy, parent);
    XSync(dpy, False);
    view = plugin.controller->createView("editor");
    view->attached(reinterpret_cast<void*>(parent), "X11EmbedWindowID");
    wait(900);
    Window r, p, *kids = nullptr;
    unsigned n = 0;
    XQueryTree(dpy, parent, &r, &p, &kids, &n);
    child = n ? kids[0] : 0;
  };
  auto close = [&] {
    view->removed();
    view->release();
    XDestroyWindow(dpy, parent);
  };
  // A click in the window and in the twin.
  auto click = [&](double x, double y) {
    for (const bool down : {true, false}) {
      XEvent e{};
      e.xbutton.type = down ? ButtonPress : ButtonRelease;
      e.xbutton.window = child;
      e.xbutton.x = static_cast<int>(std::lround(x));
      e.xbutton.y = static_cast<int>(std::lround(y));
      e.xbutton.button = Button1;
      e.xbutton.same_screen = True;
      XSendEvent(dpy, child, False, down ? ButtonPressMask : ButtonReleaseMask, &e);
      XFlush(dpy);
      wait(70);
    }
    probe.press(x, y, MouseButton::Left, false, false, now += 1.0);
    probe.release(x, y, MouseButton::Left);
    probe.tick(now += 0.3);
    wait(400);
    probe.tick(now += 0.3);
  };
  auto click_on = [&](const char* id) {
    Component* c = probe.find(id);
    if (!c) {
      check(false, std::string("live: no control ") + id);
      return;
    }
    const Rect b = c->bounds();
    click(b.x + b.w / 2, b.y + b.h / 2);
  };
  auto add = [&](const char* kind) {
    click_on("osc.add");
    PopupMenu* menu = probe.menu();
    for (std::size_t i = 0; menu && i < menu->items().size(); ++i) {
      if (menu->items()[i].label != kind) continue;
      const Rect row = menu->item_rect(i);
      click(row.x + row.w / 2, row.y + row.h / 2);
      return;
    }
    check(false, std::string("live: no menu item ") + kind);
  };
  auto synth = [&] {
    plugin.render(2, false);
    return plugin.patch(kPreset);
  };

  open();
  const auto before = plugin.render(40);
  add("SAMPLER");
  check(synth().osc_count == 4 && synth().osc[3].kind == OscKind::Sampler, "live: a sampler reaches the synth");
  click_on("osc3.sample");
  click_on("sample.row.0");
  check(std::string(synth().osc[3].sampler.path) == "live.wav", "live: the chosen file reaches the synth");
  check(plugin.render(40) != before, "live: and is heard");
  close();
  open();
  add("SUB");
  const Patch after = synth();
  check(after.osc_count == 5 && after.osc[4].kind == OscKind::Sub &&
            std::string(after.osc[3].sampler.path) == "live.wav",
        "live: a reopened editor carries on from the patch as it is");
  close();
}

void test_live_editing(IPluginFactory* f) {
  Display* dpy = XOpenDisplay(nullptr);
  if (!dpy) {
    std::printf("no display: the live editing check is skipped (run under xvfb-run)\n");
    return;
  }
  const fs::path root = fs::temp_directory_path() /
                        ("zaagbaker-plugin-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  setenv("XDG_CONFIG_HOME", (root / "config").c_str(), 1);
  setenv("XDG_CACHE_HOME", (root / "cache").c_str(), 1);
  constexpr int kPreset = 5;
  constexpr int kEqUid = legacy::kUidMainEq;
  const Patch browser_patch = fixture_patch(3);
  const fs::path fixture = presets_dir() / "Factory Presets" / "Folder" / "Browser Test.zgbkr";
  if (const char* source = std::getenv("ZAAGBAKER_TEST_PRESET")) {
    std::error_code ec;
    fs::create_directories(fixture.parent_path(), ec);
    fs::copy_file(source, fixture, fs::copy_options::overwrite_existing, ec);
    check(!ec, "live: existing preset fixture copied");
  } else {
    check(save_preset(fixture, browser_patch, 3), "live: preset fixture saved");
  }
  {
    Plugin plugin(f);
    plugin.load(state_of(kPreset, kPresets[kPreset]));
    plugin.render(2, false);
    Window parent = XCreateSimpleWindow(dpy, DefaultRootWindow(dpy), 0, 0, kWidth, kHeight, 0, 0, 0);
    XMapWindow(dpy, parent);
    XSync(dpy, False);
    IPlugView* view = plugin.controller->createView("editor");
    view->attached(reinterpret_cast<void*>(parent), "X11EmbedWindowID");
    auto wait = [](int ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); };
    wait(900);
    Window r, p, *kids = nullptr;
    unsigned n = 0;
    XQueryTree(dpy, parent, &r, &p, &kids, &n);
    const Window child = n ? kids[0] : 0;
    check(child != 0, "the editor window opens");
    auto button = [&](bool down, double x, double y, int which, unsigned state = 0) {
      XEvent e{};
      e.xbutton.type = down ? ButtonPress : ButtonRelease;
      e.xbutton.window = child;
      e.xbutton.x = static_cast<int>(std::lround(x));
      e.xbutton.y = static_cast<int>(std::lround(y));
      e.xbutton.button = which;
      e.xbutton.state = state;
      e.xbutton.same_screen = True;
      XSendEvent(dpy, child, False, down ? ButtonPressMask : ButtonReleaseMask, &e);
      XFlush(dpy);
      wait(70);
    };
    auto click = [&](double x, double y, int which = Button1) {
      button(true, x, y, which);
      button(false, x, y, which);
    };
    // A twin of the window's editor, to find things in it. It shows the signal page.
    Editor probe;
    probe.set_patch(fixture_patch(kPreset));
    probe.show_page(Page::Signal);
    double now = 1.0;
    probe.tick(now);
    auto centre = [&](const char* id) {
      const Rect b = probe.find(id)->bounds();
      return Point{b.x + b.w / 2, b.y + b.h / 2};
    };
    // The modules are below the oscillator cards: scroll both editors by the same twelve notches.
    const Rect rack = probe.find("scroll.rack")->bounds();
    for (int notch = 0; notch < 12; ++notch) {
      probe.wheel(rack.x + rack.w - 3, rack.y + 300, -1, false, false, now += 0.1);
      probe.tick(now);
      button(true, rack.x + rack.w - 3, rack.y + 300, Button5);
      button(false, rack.x + rack.w - 3, rack.y + 300, Button5);
    }
    wait(500);
    probe.tick(now += 0.5);

    auto& eq = static_cast<EqEditor&>(*probe.find("module." + std::to_string(kEqUid) + ".graph"));
    const Axes a = eq.axes();
    const Point spot{a.fx(300.0), a.fy(-24.0)};
    const int slot = free_eq_slot(kPresets[kPreset]);
    auto synth = [&] {
      plugin.render(1, false);
      return plugin.patch(kPreset);
    };
    click(spot.x, spot.y, Button3);
    const Patch first = synth();
    const BandData& added = find_module(first.rack, kEqUid)->eq.band[slot];
    check(added.enabled && std::fabs(added.freq - 300.0f) < 6.0f, "live: right click adds a band in the synth");
    const Point dot{std::lround(spot.x) * 1.0, std::lround(spot.y) * 1.0};
    const float q = added.q;
    button(true, dot.x + 8, dot.y, Button4);
    button(false, dot.x + 8, dot.y, Button4);
    const Patch after_wheel = synth();
    check(find_module(after_wheel.rack, kEqUid)->eq.band[slot].q > q, "live: the wheel changes Q");
    // The second menu item is MULTI PEAK.
    click(dot.x, dot.y, Button3);
    wait(300);
    const PopupMenu menu({std::vector<MenuItem>(std::size(kBandTypes) + 1)}, "t", dot.x, dot.y, {}, 0.0);
    const Rect item = menu.item_rect(1);
    click(item.x + 40, item.y + 12);
    wait(300);
    check(find_module(synth().rack, kEqUid)->eq.band[slot].type == 6, "live: choosing a type in the menu");
    wait(500);
    click(dot.x, dot.y);
    click(dot.x, dot.y);
    check(!find_module(synth().rack, kEqUid)->eq.band[slot].enabled, "live: double click removes the band");

    // An envelope point reaches the synth.
    auto& env = static_cast<EnvelopeEditor&>(*probe.find("env.1.graph"));
    const int points = read_env(fixture_patch(kPreset), 1).points;
    Point empty{env.bounds().x + env.bounds().w * 0.7, env.bounds().y + 20};
    wait(500);
    click(empty.x, empty.y, Button3);
    check(read_env(synth(), 1).points == points + 1, "live: an envelope point reaches the synth");

    // Link mode: ENV 3 onto EQ band 4, with the mouse.
    const Point link = centre("env.2.link");
    const Point band4 = eq.position(3);
    const int target = target_key(kEqUid, 9);
    auto linked = [&](const Patch& s) { return find_link(read_links(s, 2), target) >= 0; };
    check(!linked(synth()), "live: not linked yet");
    wait(500);
    click(link.x, link.y);
    wait(200);
    click(band4.x, band4.y);
    wait(400);
    check(linked(synth()), "live: the popover's preview reaches the synth");
    Window focus = 0;
    int revert = 0;
    XGetInputFocus(dpy, &focus, &revert);
    check(focus == child, "live: the editor takes the keyboard while linking");
    auto escape = [&] {
      XEvent e{};
      e.xkey.type = KeyPress;
      e.xkey.display = dpy;
      e.xkey.window = child;
      e.xkey.keycode = XKeysymToKeycode(dpy, XK_Escape);
      e.xkey.same_screen = True;
      XSendEvent(dpy, child, False, KeyPressMask, &e);
      XFlush(dpy);
      wait(200);
    };
    escape();
    check(!linked(synth()), "live: Esc cancels the popover");
    // The host's way of passing keys.
    check(view->onKeyDown(0, KEY_ESCAPE, 0) == kResultTrue, "live: onKeyDown takes Esc while linking");
    wait(300);
    check(view->onKeyDown(0, KEY_ESCAPE, 0) == kResultFalse, "live: and leaves it to the host after");
    XGetInputFocus(dpy, &focus, &revert);
    check(focus != child, "live: the keyboard is given back");

    // Find a preset in a nested folder with the browser in the actual window, by mouse and keys,
    // then check the synth's saved patch.
    auto send_key = [&](KeySym symbol) {
      XEvent e{};
      e.xkey.type = KeyPress;
      e.xkey.display = dpy;
      e.xkey.window = child;
      e.xkey.keycode = XKeysymToKeycode(dpy, symbol);
      e.xkey.same_screen = True;
      XSendEvent(dpy, child, False, KeyPressMask, &e);
      XFlush(dpy);
      wait(80);
    };
    const Point preset_name = centre("header.name");
    click(preset_name.x, preset_name.y);
    probe.press(preset_name.x, preset_name.y, MouseButton::Left, false, false, now += 1.0);
    probe.release(preset_name.x, preset_name.y, MouseButton::Left);
    probe.tick(now += 0.3);
    wait(400);
    check(probe.browser_open(), "live: the preset name opens the browser");
    XGetInputFocus(dpy, &focus, &revert);
    check(focus == child, "live: the browser takes the keyboard");
    const Point search = centre("browser.search");
    click(search.x, search.y);
    wait(200);
    for (const char c : std::string("browser test"))
      send_key(c == ' ' ? XK_space : static_cast<KeySym>(c));
    send_key(XK_Return);  // leaves the search with the first result chosen
    send_key(XK_Return);  // loads it and closes the browser
    wait(400);
    plugin.render(2, false);
    check(plugin.saved() == write_patch(browser_patch), "live: a preset found by typing loads into the synth");
    XGetInputFocus(dpy, &focus, &revert);
    check(focus != child, "live: the keyboard is given back after the browser");
    view->removed();
    view->release();
    XDestroyWindow(dpy, parent);
  }
  live_oscillators(f, dpy);
  XCloseDisplay(dpy);
  std::error_code ec;
  fs::remove_all(root, ec);
}

}  // namespace

// The oscillators' levels as modulation destinations: the envelopes linked to them are heard.
void test_level_links(IPluginFactory* f) {
  constexpr int kPreset = 5;
  const Patch factory = fixture_patch(kPreset);
  auto sound = [&](const Patch& p) {
    const auto body = write_patch(p);
    Stream s;
    s.put(kMagicCurrent);
    s.put(static_cast<int32>(kPreset));
    s.put(0.0f);
    s.put(160.0f);
    s.put(static_cast<int32>(body.size()));
    s.write(const_cast<uint8_t*>(body.data()), static_cast<int32>(body.size()), nullptr);
    Plugin plugin(f);
    check(plugin.load(s), "a current state loads");
    check(plugin.saved() == body, "and saves as it was");
    return plugin.render(150);
  };
  const auto original = sound(factory);
  auto changed = [&](const char* what, const std::function<void(Patch&)>& edit) {
    Patch p = factory;
    edit(p);
    check(sound(p) != original, std::string("changes the sound: ") + what);
  };
  // OSC A is on in this preset, and its envelope (ENV 2) is linked to its level.
  check(factory.osc[1].enabled && factory.env[1].enabled &&
            find_link(read_links(factory, 1), ui::osc_level_target(1)) >= 0,
        "test preset: OSC A has its level envelope");
  changed("the level envelope's shape", [](Patch& p) {
    EnvShape e = ui::read_env(p, 1);
    for (int i = 0; i < e.points; ++i) e.pts[i].y *= 0.5f;
    ui::write_env(p, 1, e);  // the unused points follow the end, as a saved patch has them
  });
  changed("the level link removed", [](Patch& p) { write_links(p, 1, EnvLinks{}); });
  changed("independent level endpoints", [](Patch& p) {
    EnvLinks links = read_links(p, 1);
    const int at = find_link(links, ui::osc_level_target(1));
    if (at < 0) return;
    links.routes[at].level_range = true;
    links.routes[at].lo = 0.25f;
    links.routes[at].amount = 0.375f;
    write_links(p, 1, links);
  });
  auto link = [](Patch& p, int env, LinkMode mode, float strength) {
    p.env[env].enabled = true;
    EnvLinks links = read_links(p, env);
    links.routes[links.count++] = make_route(env, ui::osc_level_target(1), mode, strength);
    write_links(p, env, links);
  };
  changed("a second envelope on the level", [&](Patch& p) { link(p, ui::kOscEnvs, LinkMode::Up, 1.0f); });
  for (const auto [osc, param] : {std::pair{0, ui::OscHighCut}, {1, ui::OscOctave}, {1, ui::OscSemitone},
                                  {1, ui::OscFine}, {1, ui::OscPhase}, {1, ui::OscBlend}, {2, ui::OscPosition}}) {
    Patch plain = factory;
    plain.osc[0].lowpass_hz = 200.0f;
    plain.osc[1].wave = 5;
    plain.osc[1].blend = 0.5f;
    const int env = ui::kOscEnvs + 2;
    plain.env[env].enabled = true;
    Patch modulated = plain;
    EnvLinks links = read_links(modulated, env);
    links.routes[links.count++] = make_route(env, ui::osc_target(osc, param), LinkMode::Down, 0.5f);
    write_links(modulated, env, links);
    check(sound(modulated) != sound(plain), "oscillator parameter " + std::to_string(param) + " changes sound");
  }
  // A switched-off envelope leaves the level alone.
  Patch off = factory;
  link(off, ui::kOscEnvs, LinkMode::Up, 1.0f);
  off.env[ui::kOscEnvs].enabled = false;
  Patch without = factory;
  without.env[ui::kOscEnvs].enabled = false;
  check(sound(off) == sound(without), "a switched-off envelope's level link is silent");
}

int main(int argc, char** argv) {
  if (argc < 2) return 2;
  void* module = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
  if (!module) {
    std::printf("%s\n", dlerror());
    return 1;
  }
  auto entry = reinterpret_cast<bool (*)(void*)>(dlsym(module, "ModuleEntry"));
  auto leave = reinterpret_cast<bool (*)()>(dlsym(module, "ModuleExit"));
  auto get = reinterpret_cast<IPluginFactory* (*)()>(dlsym(module, "GetPluginFactory"));
  if (!entry || !leave || !get) return 1;
  entry(module);
  XInitThreads();
  IPluginFactory* factory = get();
  test_state(factory);
  test_level_links(factory);
  test_rack(factory);
  test_master_pitch(factory);
  test_pitch_bend(factory);
  test_rack_pitch_latency(factory);
  test_live_editing(factory);
  factory->release();
  leave();
  dlclose(module);
  std::printf(failures == 0 ? "plugin ALL OK\n" : "%d plugin FAILURE(S)\n", failures);
  return failures == 0 ? 0 : 1;
}
