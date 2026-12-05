// Golden renders: the built plugin's audio for a fixed set of scenarios must not change.
// Everything goes through the VST3 interface (notes, parameters, saved states), so the test
// does not depend on how the engine is put together. The sounds are the saved states
// golden/states/preset<N>.state, and the plugin runs with an empty temporary configuration.
//
//   golden_test <plugin.so> <golden dir>                  compare with <golden dir>/audio.txt
//   golden_test <plugin.so> <golden dir> --record         write audio.txt
//   golden_test <plugin.so> <golden dir> --dump <folder>  also write each render as raw f32 (L,R)
//
// The hashes are of the exact samples, so they hold for one compiler and CPU family. On a new
// toolchain, record them again from a build that is known to be right.
//
// The master pitch stage delays output by 4096 samples at the tested rates.
#include <dlfcn.h>
#include <unistd.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

#include "pluginterfaces/base/ibstream.h"
#include "pluginterfaces/base/ipluginbase.h"
#include "pluginterfaces/vst/ivstaudioprocessor.h"
#include "pluginterfaces/vst/ivstcomponent.h"
#include "pluginterfaces/vst/ivstevents.h"
#include "pluginterfaces/vst/ivstparameterchanges.h"
#include "pluginterfaces/vst/ivstprocesscontext.h"

using namespace Steinberg;
using namespace Steinberg::Vst;

namespace {

constexpr int kPresets = 12;
constexpr ParamID kMasterId = 1, kTempoId = 2, kSpaceId = 10, kLowCutId = 11, kMixId = 13;

#define NOT_REFCOUNTED                                                                    \
  tresult PLUGIN_API queryInterface(const TUID, void** o) override { *o = nullptr; return kNoInterface; } \
  uint32 PLUGIN_API addRef() override { return 1; }                                       \
  uint32 PLUGIN_API release() override { return 1; }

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
  tresult PLUGIN_API write(void*, int32, int32*) override { return kResultFalse; }
  tresult PLUGIN_API seek(int64, int32, int64*) override { return kResultFalse; }
  tresult PLUGIN_API tell(int64*) override { return kResultFalse; }
  NOT_REFCOUNTED
};

struct Events : IEventList {
  std::vector<Event> list;
  int32 PLUGIN_API getEventCount() override { return static_cast<int32>(list.size()); }
  tresult PLUGIN_API getEvent(int32 i, Event& out) override { out = list[i]; return kResultOk; }
  tresult PLUGIN_API addEvent(Event& e) override { list.push_back(e); return kResultOk; }
  NOT_REFCOUNTED
};

struct Queue : IParamValueQueue {
  ParamID id = 0;
  double value = 0.0;
  ParamID PLUGIN_API getParameterId() override { return id; }
  int32 PLUGIN_API getPointCount() override { return 1; }
  tresult PLUGIN_API getPoint(int32, int32& offset, ParamValue& v) override { offset = 0; v = value; return kResultOk; }
  tresult PLUGIN_API addPoint(int32, ParamValue, int32&) override { return kResultFalse; }
  NOT_REFCOUNTED
};

struct Changes : IParameterChanges {
  std::vector<Queue> queues;
  int32 PLUGIN_API getParameterCount() override { return static_cast<int32>(queues.size()); }
  IParamValueQueue* PLUGIN_API getParameterData(int32 i) override { return &queues[i]; }
  IParamValueQueue* PLUGIN_API addParameterData(const ParamID&, int32&) override { return nullptr; }
  NOT_REFCOUNTED
};

struct Note { int at; bool on; int pitch; float velocity; };
struct Set { int at; ParamID id; double value; };
struct Load { int at; std::string file; };

struct Scenario {
  std::string name;
  double sample_rate = 48000.0;
  bool transport = false;  // a playing host with a position and a tempo
  double tempo = 150.0;
  std::vector<int> blocks{256};  // block sizes, repeated
  int length = 96000;
  std::vector<Note> notes;
  std::vector<Set> sets;  // applied at the start of the block that holds `at`
  std::vector<Load> loads;
};

// Notes covering a plain note, legato with fall-back, an idle gap and a retrigger.
std::vector<Note> phrase(int length) {
  auto t = [&](double f) { return static_cast<int>(f * length); };
  return {{0, true, 65, 1.0f},     {t(0.25), false, 65, 0.0f}, {t(0.31), true, 53, 0.7f},  {t(0.37), true, 60, 0.9f},
          {t(0.44), false, 60, 0}, {t(0.50), false, 53, 0},    {t(0.62), true, 65, 1.0f},  {t(0.84), false, 65, 0}};
}

std::string preset_state(int i) { return "preset" + std::to_string(i) + ".state"; }

std::vector<Scenario> scenarios() {
  std::vector<Scenario> out;
  auto add = [&](std::string name, int preset) -> Scenario& {
    Scenario s;
    s.name = std::move(name);
    s.loads = {{0, preset_state(preset)}};
    s.notes = phrase(s.length);
    out.push_back(std::move(s));
    return out.back();
  };
  auto shorten = [](Scenario& s, int length) {
    s.length = length;
    s.notes = phrase(length);
  };
  for (int p = 0; p < kPresets; ++p) {
    const std::string n = std::to_string(p);
    add("preset" + n + "_48k", p);
    for (const double sr : {44100.0, 96000.0}) {
      Scenario& s = add("preset" + n + "_transport_" + std::to_string(static_cast<int>(sr)), p);
      s.sample_rate = sr;
      s.transport = true;
      shorten(s, 48000);
    }
    Scenario& s = add("preset" + n + "_blocks", p);
    s.blocks = {1, 17, 480, 64, 1024, 3, 255};
    shorten(s, 40000);
  }
  for (int p : {5, 6, 10}) {
    Scenario& s = add("automation" + std::to_string(p), p);
    s.sets.insert(s.sets.end(), {{8000, kSpaceId, 0.9},    {12000, kLowCutId, 0.1},  {16000, kMixId, 0.35},
                                 {26000, kMasterId, 0.5},  {32000, kTempoId, 0.7},   {40000, kSpaceId, 0.0},
                                 {50000, kMixId, 1.0},     {64000, kLowCutId, 0.95}, {70000, kSpaceId, 0.5}});
  }
  {
    Scenario& s = add("preset_switching", 5);
    s.notes = {{0, true, 65, 1.0f}, {30000, false, 65, 0}, {31000, true, 58, 0.8f}, {80000, false, 58, 0}};
    for (const auto& [at, preset] : {std::pair{9000, 2}, {18000, 7}, {27000, 1}, {45000, 6}, {60000, 11}})
      s.loads.push_back({at, preset_state(preset)});
  }
  {
    Scenario& s = add("preset_switching_transport", 11);
    s.transport = true;
    s.loads.push_back({20000, preset_state(8)});
    s.loads.push_back({55000, preset_state(10)});
  }
  return out;
}

struct Result {
  uint64_t hash = 1469598103934665603ull;
  double peak = 0.0, rms = 0.0;
};

bool render(IPluginFactory* factory, const Scenario& s, const std::string& dir, std::vector<float>& audio) {
  PClassInfo info;
  factory->getClassInfo(0, &info);
  IComponent* component = nullptr;
  factory->createInstance(info.cid, IComponent::iid, reinterpret_cast<void**>(&component));
  component->initialize(nullptr);
  FUnknownPtr<IAudioProcessor> processor(component);
  ProcessSetup setup{kOffline, kSample32, 1024, s.sample_rate};
  processor->setupProcessing(setup);
  component->activateBus(kAudio, kOutput, 0, true);
  component->setActive(true);

  bool ok = true;
  std::size_t block_index = 0;
  for (int start = 0; start < s.length && ok;) {
    const int n = std::min(s.blocks[block_index++ % s.blocks.size()], s.length - start);
    for (const Load& load : s.loads) {
      if (load.at < start || load.at >= start + n) continue;
      std::ifstream in(dir + "/states/" + load.file, std::ios::binary);
      Stream state;
      state.data.assign(std::istreambuf_iterator<char>(in), {});
      if (!in || component->setState(&state) != kResultOk) {
        std::printf("cannot load %s\n", load.file.c_str());
        ok = false;
      }
    }
    Changes changes;
    for (const Set& set : s.sets) {
      if (set.at < start || set.at >= start + n) continue;
      Queue q;
      q.id = set.id;
      q.value = set.value;
      changes.queues.push_back(q);
    }
    Events events;
    for (const Note& note : s.notes) {
      if (note.at < start || note.at >= start + n) continue;
      Event e{};
      e.sampleOffset = note.at - start;
      if (note.on) {
        e.type = Event::kNoteOnEvent;
        e.noteOn.pitch = static_cast<int16>(note.pitch);
        e.noteOn.velocity = note.velocity;
      } else {
        e.type = Event::kNoteOffEvent;
        e.noteOff.pitch = static_cast<int16>(note.pitch);
      }
      events.addEvent(e);
    }
    float left[1024] = {}, right[1024] = {};
    float* channels[2] = {left, right};
    AudioBusBuffers bus;
    bus.numChannels = 2;
    bus.channelBuffers32 = channels;
    ProcessContext context{};
    context.sampleRate = s.sample_rate;
    context.state = ProcessContext::kPlaying | ProcessContext::kTempoValid | ProcessContext::kProjectTimeMusicValid;
    context.tempo = s.tempo;
    context.projectTimeMusic = 3.25 + start / s.sample_rate * s.tempo / 60.0;
    ProcessData data{};
    data.processMode = kOffline;
    data.symbolicSampleSize = kSample32;
    data.numSamples = n;
    data.numOutputs = 1;
    data.outputs = &bus;
    data.inputEvents = &events;
    data.inputParameterChanges = &changes;
    // Without a transport the host gives no context at all, and the plugin runs at 48 kHz.
    data.processContext = s.transport ? &context : nullptr;
    processor->process(data);
    for (int i = 0; i < n; ++i) {
      audio.push_back(left[i]);
      audio.push_back(right[i]);
    }
    start += n;
  }
  component->setActive(false);
  component->terminate();
  processor = nullptr;
  component->release();
  return ok;
}

Result summarise(const std::vector<float>& audio) {
  Result r;
  for (float v : audio) {
    uint32_t bits;
    std::memcpy(&bits, &v, 4);
    if (v == 0.0f) bits = 0;  // -0 and 0 sound the same
    for (int b = 0; b < 4; ++b) r.hash = (r.hash ^ ((bits >> (8 * b)) & 0xFF)) * 1099511628211ull;
    r.peak = std::max(r.peak, std::fabs(static_cast<double>(v)));
    r.rms += static_cast<double>(v) * v;
  }
  r.rms = audio.empty() ? 0.0 : std::sqrt(r.rms / audio.size());
  return r;
}

}  // namespace

int main(int argc, char** argv) {
  if (argc < 3) {
    std::printf("usage: golden_test <plugin.so> <golden dir> [--record] [--dump <folder>]\n");
    return 2;
  }
  const std::string dir = argv[2];
  // Never read or write the real user's files: the plugin installs and loads presets on start.
  const auto config = std::filesystem::temp_directory_path() / ("zaagbaker-golden-" + std::to_string(getpid()));
  setenv("XDG_CONFIG_HOME", config.c_str(), 1);
  setenv("XDG_CACHE_HOME", config.c_str(), 1);
  bool record = false;
  std::string dump;
  for (int i = 3; i < argc; ++i) {
    if (std::string(argv[i]) == "--record") record = true;
    if (std::string(argv[i]) == "--dump" && i + 1 < argc) dump = argv[++i];
  }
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
  IPluginFactory* factory = get();

  std::map<std::string, std::string> expected;
  if (!record) {
    std::ifstream in(dir + "/audio.txt");
    std::string line;
    while (std::getline(in, line)) {
      std::istringstream fields(line);
      std::string name, hash;
      if (fields >> name >> hash) expected[name] = hash;
    }
    if (expected.empty()) {
      std::printf("no golden hashes in %s/audio.txt\n", dir.c_str());
      return 1;
    }
  }
  std::ostringstream recorded;
  int failures = 0, count = 0;
  for (const Scenario& s : scenarios()) {
    std::vector<float> audio;
    if (!render(factory, s, dir, audio)) ++failures;
    const Result r = summarise(audio);
    char line[256];
    std::snprintf(line, sizeof line, "%s %016llx %.9g %.9g", s.name.c_str(), static_cast<unsigned long long>(r.hash),
                  r.peak, r.rms);
    recorded << line << "\n";
    if (!dump.empty()) {
      std::ofstream out(dump + "/" + s.name + ".f32", std::ios::binary);
      out.write(reinterpret_cast<const char*>(audio.data()), static_cast<std::streamsize>(audio.size() * 4));
    }
    if (!record) {
      char hash[32];
      std::snprintf(hash, sizeof hash, "%016llx", static_cast<unsigned long long>(r.hash));
      if (expected[s.name] != hash) {
        std::printf("DIFFERS %s (peak %.9g, rms %.9g)\n", s.name.c_str(), r.peak, r.rms);
        ++failures;
      }
    }
    if (r.rms == 0.0) std::printf("note: %s is silent\n", s.name.c_str());
    ++count;
  }
  if (record) {
    std::ofstream out(dir + "/audio.txt");
    out << recorded.str();
    std::printf("recorded %d scenarios\n", count);
  } else {
    if (failures == 0) std::printf("golden ALL OK (%d scenarios)\n", count);
    else std::printf("%d golden FAILURE(S) in %d scenarios\n", failures, count);
  }
  factory->release();
  leave();
  dlclose(module);
  std::error_code ignored;
  std::filesystem::remove_all(config, ignored);
  return failures == 0 ? 0 : 1;
}
