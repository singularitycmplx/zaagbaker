#include "ui/local_preview.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

#include "pluginterfaces/base/ibstream.h"
#include "pluginterfaces/base/ipluginbase.h"
#include "pluginterfaces/vst/ivstaudioprocessor.h"
#include "pluginterfaces/vst/ivstcomponent.h"
#include "pluginterfaces/vst/ivstprocesscontext.h"
#include "public.sdk/source/vst/hosting/eventlist.h"
#include "rack/patch_io.h"
#include "ui/storage.h"

extern "C" Steinberg::IPluginFactory* PLUGIN_API GetPluginFactory();

namespace zaagbaker::ui {
namespace {
using namespace Steinberg;
using namespace Steinberg::Vst;
constexpr double rate = 44100.0;
constexpr int block = 512;

class Stream final : public IBStream {
 public:
  std::vector<char> data;
  std::size_t at = 0;
  tresult PLUGIN_API queryInterface(const TUID, void** obj) override { *obj = nullptr; return kNoInterface; }
  uint32 PLUGIN_API addRef() override { return 1; }
  uint32 PLUGIN_API release() override { return 1; }
  tresult PLUGIN_API read(void* p, int32 n, int32* done) override {
    const auto count = std::min(static_cast<std::size_t>(std::max<int32>(0, n)), data.size() - at);
    std::memcpy(p, data.data() + at, count); at += count;
    if (done) *done = static_cast<int32>(count);
    return kResultOk;
  }
  tresult PLUGIN_API write(void* p, int32 n, int32* done) override {
    const auto* begin = static_cast<const char*>(p); data.insert(data.end(), begin, begin + n);
    if (done) *done = n;
    return kResultOk;
  }
  tresult PLUGIN_API seek(int64, int32, int64*) override { return kNotImplemented; }
  tresult PLUGIN_API tell(int64*) override { return kNotImplemented; }
  template<class T> void put(T v) { write(&v, sizeof v, nullptr); }
};

bool render(const Patch& patch, int base, std::vector<uint8_t>* wav) {
  IPluginFactory* factory = GetPluginFactory();
  PClassInfo info{};
  if (!factory || factory->getClassInfo(0, &info) != kResultOk) return false;
  IComponent* component = nullptr;
  factory->createInstance(info.cid, IComponent::iid, reinterpret_cast<void**>(&component));
  if (!component) return false;
  if (component->initialize(nullptr) != kResultOk) { component->release(); return false; }
  IAudioProcessor* processor = nullptr;
  component->queryInterface(IAudioProcessor::iid, reinterpret_cast<void**>(&processor));
  if (!processor) { component->terminate(); component->release(); return false; }

  const int bpm = patch.recommended_bpm > 0 ? std::clamp(patch.recommended_bpm, kMinRecommendedBpm, kMaxRecommendedBpm) : 150;
  const int note = patch.ideal_note >= 0 ? patch.ideal_note : 53;
  const auto body = write_patch(patch);
  Stream state;
  state.put(int32{0x435A4730}); state.put(static_cast<int32>(base)); state.put(0.0f); state.put(static_cast<float>(bpm));
  state.put(static_cast<int32>(body.size())); state.write(const_cast<uint8_t*>(body.data()), static_cast<int32>(body.size()), nullptr);
  char name[128] = {}, author[129] = {};
  std::strncpy(name, patch.name ? patch.name : "", sizeof(name) - 1);
  std::strncpy(author, patch.author ? patch.author : "", sizeof(author) - 1);
  state.write(name, sizeof name, nullptr); state.write(author, sizeof author, nullptr);
  state.put(int32{0}); state.put(int32{0x43544950}); state.put(0.0f); state.put(int32{0}); state.put(int32{0});
  state.put(int32{0x5347504d});
  for (float v : {40.0f, 1.0f, 0.0f, 0.0f}) state.put(v);
  ProcessSetup setup{kOffline, kSample32, block, rate};
  bool ok = processor->setupProcessing(setup) == kResultOk &&
            component->activateBus(kAudio, kOutput, 0, true) == kResultOk &&
            component->setState(&state) == kResultOk && component->setActive(true) == kResultOk;
  std::vector<float> audio;
  if (ok) {
    const double beat = rate * 60.0 / bpm;
    struct Step { double beat; bool on; };
    const Step steps[] = {{0,true},{3,false},{3,true},{3.5,false},{3.5,true},{4,false},{4,true},{8,false}};
    const int latency = static_cast<int>(std::min<uint32>(processor->getLatencySamples(), 44100));
    const int length = static_cast<int>(8 * beat + rate) + latency;
    std::vector<float> left(block), right(block);
    for (int start = 0; start < length && ok; start += block) {
      const int count = std::min(block, length - start);
      EventList events(16);
      for (const auto& step : steps) {
        const int at = static_cast<int>(step.beat * beat);
        if (at < start || at >= start + count) continue;
        Event e{}; e.sampleOffset = at - start;
        if (step.on) { e.type = Event::kNoteOnEvent; e.noteOn.pitch = static_cast<int16>(note); e.noteOn.velocity = 0.9f; e.noteOn.noteId = -1; }
        else { e.type = Event::kNoteOffEvent; e.noteOff.pitch = static_cast<int16>(note); e.noteOff.noteId = -1; }
        events.addEvent(e);
      }
      float* channels[] = {left.data(), right.data()};
      AudioBusBuffers bus{}; bus.numChannels = 2; bus.channelBuffers32 = channels;
      ProcessContext context{}; context.sampleRate = rate; context.tempo = bpm; context.projectTimeMusic = start / beat;
      context.state = ProcessContext::kPlaying | ProcessContext::kTempoValid | ProcessContext::kProjectTimeMusicValid;
      ProcessData data{}; data.processMode = kOffline; data.symbolicSampleSize = kSample32; data.numSamples = count;
      data.numOutputs = 1; data.outputs = &bus; data.inputEvents = &events; data.processContext = &context;
      ok = processor->process(data) == kResultOk;
      for (int i = 0; i < count; ++i) if (start + i >= latency) {
        audio.push_back(std::isfinite(left[i]) ? left[i] : 0.0f);
        audio.push_back(std::isfinite(right[i]) ? right[i] : 0.0f);
      }
    }
    component->setActive(false);
  }
  component->terminate(); processor->release(); component->release();
  if (!ok || audio.empty()) return false;
  float peak = 0;
  for (float v : audio) peak = std::max(peak, std::fabs(v));
  const float gain = peak > 0 ? std::min(0.89f / peak, 8.0f) : 1.0f;
  std::size_t frames = audio.size() / 2;
  while (frames > rate / 4 && std::fabs(audio[2 * frames - 2]) * gain <= 0.002f && std::fabs(audio[2 * frames - 1]) * gain <= 0.002f) --frames;
  auto text = [&](const char* s) { wav->insert(wav->end(), s, s + 4); };
  auto le = [&](uint32_t v, int n) { for (int i = 0; i < n; ++i) wav->push_back(static_cast<uint8_t>(v >> (8 * i))); };
  const auto size = static_cast<uint32_t>(frames * 4);
  text("RIFF"); le(36 + size, 4); text("WAVE"); text("fmt "); le(16, 4); le(1, 2); le(2, 2);
  le(44100, 4); le(176400, 4); le(4, 2); le(16, 2); text("data"); le(size, 4);
  for (std::size_t i = 0; i < frames * 2; ++i)
    le(static_cast<uint16_t>(static_cast<int16_t>(std::lround(std::clamp(audio[i] * gain, -1.0f, 1.0f) * 32767.0f))), 2);
  return true;
}
}  // namespace

bool render_local_preview(const std::filesystem::path& preset, const Patch& patch, int base) {
  auto file = preset; file.replace_extension(".wav");
  std::vector<uint8_t> wav;
  try {
    if (render(patch, base, &wav) && write_file_atomic(file, wav.data(), wav.size())) return true;
  } catch (...) {}
  return false;
}
}  // namespace zaagbaker::ui
