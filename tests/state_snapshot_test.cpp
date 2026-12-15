#include <algorithm>
#include <cstring>
#include <dlfcn.h>
#include <vector>

#include "pluginterfaces/base/ibstream.h"
#include "pluginterfaces/base/ipluginbase.h"
#include "pluginterfaces/vst/ivstcomponent.h"
#include "rack/fxp.h"

using namespace Steinberg;
using namespace Steinberg::Vst;
using namespace zaagbaker::ui;

struct Stream : IBStream {
  std::vector<uint8_t> bytes;
  std::size_t at = 0;
  tresult PLUGIN_API read(void* out, int32 n, int32* done) override {
    const auto count = std::min<std::size_t>(std::max(n, 0), bytes.size() - at);
    if (count) std::memcpy(out, bytes.data() + at, count);
    at += count;
    if (done) *done = static_cast<int32>(count);
    return kResultOk;
  }
  tresult PLUGIN_API write(void* in, int32 n, int32* done) override {
    const auto* p = static_cast<const uint8_t*>(in);
    if (n > 0) bytes.insert(bytes.end(), p, p + n);
    if (done) *done = n;
    return kResultOk;
  }
  tresult PLUGIN_API seek(int64, int32, int64*) override { return kResultFalse; }
  tresult PLUGIN_API tell(int64*) override { return kResultFalse; }
  tresult PLUGIN_API queryInterface(const TUID, void** out) override { *out = nullptr; return kNoInterface; }
  uint32 PLUGIN_API addRef() override { return 1; }
  uint32 PLUGIN_API release() override { return 1; }
  template <typename T> void put(T value) { write(&value, sizeof(value), nullptr); }
  template <typename T> bool get(T& value) { int32 n = 0; return read(&value, sizeof(value), &n) == kResultOk && n == sizeof(value); }
};

int main(int argc, char** argv) {
  if (argc != 2) return 1;
  void* module = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
  if (!module) return 2;
  auto entry = reinterpret_cast<bool (*)(void*)>(dlsym(module, "ModuleEntry"));
  auto leave = reinterpret_cast<bool (*)()>(dlsym(module, "ModuleExit"));
  auto get = reinterpret_cast<IPluginFactory* (*)()>(dlsym(module, "GetPluginFactory"));
  if (!entry || !leave || !get || !entry(module)) return 3;
  IPluginFactory* factory = get();
  PClassInfo info{};
  factory->getClassInfo(0, &info);
  IComponent* component = nullptr;
  if (factory->createInstance(info.cid, IComponent::iid, reinterpret_cast<void**>(&component)) != kResultOk ||
      !component || component->initialize(nullptr) != kResultOk) return 4;

  Patch working, baseline;
  working.name = "Edited"; working.author = "creator"; working.ideal_note = 70;
  baseline.name = "Original"; baseline.author = "creator"; baseline.ideal_note = 42;
  working.freezes[0].note = 36; working.freezes[0].beat = 1.25f;
  baseline.freezes[0].note = 37; baseline.freezes[0].beat = 0.5f;
  add_oscillator(working, 0, OscKind::Sub);
  add_oscillator(working, 1, OscKind::Blend);
  working.osc[0].phase_sync = true;
  working.osc[0].retrigger_mode = 2;
  const auto patch = write_patch(working);
  const auto snapshot = zaagbaker::fxp::encode(baseline, 0);
  Stream input;
  input.put<int32>(0x435A4730); input.put<int32>(0); input.put<float>(0); input.put<float>(120);
  input.put<int32>(static_cast<int32>(patch.size()));
  input.write(const_cast<uint8_t*>(patch.data()), static_cast<int32>(patch.size()), nullptr);
  char name[128] = "Edited", author[129] = "creator", baseline_name[128] = "Original";
  input.write(name, sizeof(name), nullptr); input.write(author, sizeof(author), nullptr);
  input.put<int32>(static_cast<int32>(snapshot.size()));
  input.write(const_cast<uint8_t*>(snapshot.data()), static_cast<int32>(snapshot.size()), nullptr);
  input.write(baseline_name, sizeof(baseline_name), nullptr);
  input.put<int32>(0x43544950); input.put<float>(0); input.put<int32>(1); input.put<int32>(0);
  input.put<int32>(0x5347504d);
  for (float v : {40.0f, 1.0f, 0.0f, 0.0f}) input.put(v);
  if (component->setState(&input) != kResultOk) return 5;
  Stream output;
  if (component->getState(&output) != kResultOk) return 6;
  int32 magic = 0, ignored = 0, size = 0, read = 0;
  float f = 0;
  if (!output.get(magic) || magic != 0x435A4730 || !output.get(ignored) || !output.get(f) || !output.get(f) ||
      !output.get(size) || size <= 0) return 7;
  std::vector<uint8_t> body(static_cast<std::size_t>(size));
  output.read(body.data(), size, &read);
  Patch restored;
  if (read != size || !read_patch(restored, body.data(), body.size()) || restored.ideal_note != 70 ||
      !restored.osc[0].phase_sync || restored.osc[0].retrigger_mode != 2 || restored.osc[1].phase_sync ||
      restored.freezes[0].note != 36 || restored.freezes[0].beat != 1.25f) return 8;
  output.read(name, sizeof(name), &read); if (read != sizeof(name)) return 9;
  output.read(author, sizeof(author), &read); if (read != sizeof(author)) return 10;
  if (!output.get(size) || size <= 0 || size > (1 << 20)) return 11;
  body.resize(size);
  output.read(body.data(), size, &read);
  const auto saved = zaagbaker::fxp::decode(body);
  output.read(baseline_name, sizeof(baseline_name), &read);
  if (!saved || read != sizeof(baseline_name) || saved->patch.ideal_note != 42 ||
       saved->patch.freezes[0].note != 37 || saved->patch.freezes[0].beat != 0.5f ||
      std::string(saved->patch.author) != "creator" || std::string(baseline_name) != "Original") return 12;
  working.phase_sync = true;
  working.retrigger_mode = 2;
  working.freezes[0].note = -1;
  auto old_body = write_patch(working);
  old_body.resize(old_body.size() - (4 + kMaxOscs * 5));
  Stream old;
  old.put<int32>(0x425A4730); old.put<int32>(0); old.put<float>(0); old.put<float>(120);
  old.put<int32>(static_cast<int32>(old_body.size()));
  old.write(old_body.data(), static_cast<int32>(old_body.size()), nullptr);
  old.write(name, sizeof(name), nullptr); old.write(author, sizeof(author), nullptr);
  old.put<int32>(0x43544950); old.put<float>(0); old.put<int32>(1); old.put<int32>(0);
  old.put<int32>(0x5347504d);
  for (float v : {40.0f, 1.0f, 0.0f, 0.0f}) old.put(v);
  if (component->setState(&old) != kResultOk) return 13;
  Stream migrated;
  if (component->getState(&migrated) != kResultOk || !migrated.get(magic) || !migrated.get(ignored) ||
      !migrated.get(f) || !migrated.get(f) || !migrated.get(size) || size <= 0) return 14;
  body.resize(size);
  migrated.read(body.data(), size, &read);
  if (read != size || !read_patch(restored, body.data(), body.size()) || !restored.osc[0].phase_sync ||
      !restored.osc[1].phase_sync || restored.osc[0].retrigger_mode != 2 || restored.osc[1].retrigger_mode != 2)
    return 15;
  if (restored.freezes[0].note != -1) return 16;
  component->terminate();
  component->release();
  factory->release();
  leave();
  dlclose(module);
  return 0;
}
