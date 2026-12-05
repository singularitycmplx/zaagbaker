#define main snapshot_test_unused_main
#include "state_snapshot_test.cpp"
#undef main

#include <chrono>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>

#include "pluginterfaces/vst/ivstaudioprocessor.h"
#include "pluginterfaces/vst/ivstevents.h"

namespace {

struct OneNote : IEventList {
  bool send = false;
  int32 PLUGIN_API getEventCount() override { return send ? 1 : 0; }
  tresult PLUGIN_API getEvent(int32, Event& e) override {
    e = Event{};
    e.type = Event::kNoteOnEvent;
    e.noteOn.pitch = 48;
    e.noteOn.velocity = 1.0f;
    return kResultOk;
  }
  tresult PLUGIN_API addEvent(Event&) override { return kResultFalse; }
  tresult PLUGIN_API queryInterface(const TUID, void** o) override { *o = nullptr; return kNoInterface; }
  uint32 PLUGIN_API addRef() override { return 1; }
  uint32 PLUGIN_API release() override { return 1; }
};

// Holds a note for about two seconds; true if the output is finite and audible to the end.
bool held_note_is_heard(IComponent* component) {
  FUnknownPtr<IAudioProcessor> processor(component);
  ProcessSetup setup{kOffline, kSample32, 256, 48000};
  processor->setupProcessing(setup);
  component->activateBus(kAudio, kOutput, 0, true);
  component->setActive(true);
  double last = 0.0;
  bool finite = true;
  for (int block = 0; block < 375; ++block) {
    float left[256] = {}, right[256] = {};
    float* channels[2] = {left, right};
    AudioBusBuffers bus;
    bus.numChannels = 2;
    bus.channelBuffers32 = channels;
    OneNote events;
    events.send = block == 0;
    ProcessData data{};
    data.processMode = kOffline;
    data.symbolicSampleSize = kSample32;
    data.numSamples = 256;
    data.numOutputs = 1;
    data.outputs = &bus;
    data.inputEvents = &events;
    processor->process(data);
    for (float v : left) {
      finite = finite && std::isfinite(v);
      if (block >= 340) last = std::max(last, std::fabs(static_cast<double>(v)));
    }
  }
  component->setActive(false);
  return finite && last > 0.01;
}

}  // namespace

int main(int argc, char** argv) {
  if (argc != 2) return 1;
  namespace fs = std::filesystem;
  const auto root = fs::temp_directory_path() /
      ("zaag-startup-test-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  setenv("XDG_CONFIG_HOME", root.c_str(), 1);
  setenv("XDG_CACHE_HOME", root.c_str(), 1);
  void* module = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
  if (!module) return 2;
  auto entry = reinterpret_cast<bool (*)(void*)>(dlsym(module, "ModuleEntry"));
  auto leave = reinterpret_cast<bool (*)()>(dlsym(module, "ModuleExit"));
  auto get = reinterpret_cast<IPluginFactory* (*)()>(dlsym(module, "GetPluginFactory"));
  if (!entry || !leave || !get || !entry(module)) return 3;
  auto* factory = get();
  PClassInfo info{};
  factory->getClassInfo(0, &info);
  IComponent* component = nullptr;
  if (factory->createInstance(info.cid, IComponent::iid, reinterpret_cast<void**>(&component)) != kResultOk ||
      !component || component->initialize(nullptr) != kResultOk) return 4;
  const auto config = root / "zaagbaker";
  const auto preset = config / "presets" / "Factory Presets" / "KICKS A" / "Narwhal on Adderall.zgbkr";
  if (!fs::exists(preset) || !fs::exists(config / "factory-library-v1.done")) return 5;
  Stream output;
  if (component->getState(&output) != kResultOk) return 6;
  int32 magic = 0, ignored = 0, size = 0, read = 0;
  float f = 0;
  if (!output.get(magic) || !output.get(ignored) || !output.get(f) || !output.get(f) || !output.get(size) || size <= 0) return 7;
  std::vector<uint8_t> body(static_cast<std::size_t>(size));
  output.read(body.data(), size, &read);
  char name[128]{};
  output.read(name, sizeof(name), &read);
  if (read != sizeof(name) || std::string(name) != "Narwhal on Adderall") return 8;
  component->terminate();
  component->release();

  // With setup already done and no readable default preset, a held note must still be heard.
  for (const bool damaged : {false, true}) {
    const auto bare = root / (damaged ? "damaged" : "missing");
    const auto folder = bare / "zaagbaker" / "presets" / "Factory Presets" / "KICKS A";
    fs::create_directories(folder);
    std::ofstream(bare / "zaagbaker" / "factory-library-v1.done") << "done";
    if (damaged) std::ofstream(folder / "Narwhal on Adderall.zgbkr") << "not a preset";
    setenv("XDG_CONFIG_HOME", bare.c_str(), 1);
    if (factory->createInstance(info.cid, IComponent::iid, reinterpret_cast<void**>(&component)) != kResultOk ||
        !component || component->initialize(nullptr) != kResultOk) return 9;
    if (!held_note_is_heard(component)) return damaged ? 10 : 11;
    component->terminate();
    component->release();
  }
  factory->release();
  leave();
  dlclose(module);
  std::error_code ec;
  fs::remove_all(root, ec);  // this test's uniquely named temporary directory only
  return 0;
}
