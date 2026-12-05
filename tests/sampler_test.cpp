// Adding and deleting oscillators, and the samplers: the beat clock and the player on their own,
// the patch (edits, saving, earlier versions), and the built plugin end to end: triggering,
// release, pitch, routing and latency, driven through the VST3 interface.
// Uses a temporary configuration directory; the user's own samples are not touched.
//
//   sampler_test <plugin.so>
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
#include <functional>
#include <string>
#include <vector>

#include "presets_generated.h"
#include "pluginterfaces/base/ibstream.h"
#include "pluginterfaces/base/ipluginbase.h"
#include "pluginterfaces/vst/ivstaudioprocessor.h"
#include "pluginterfaces/vst/ivstcomponent.h"
#include "pluginterfaces/vst/ivstevents.h"
#include "pluginterfaces/vst/ivstprocesscontext.h"

#include "dsp/beat_clock.h"
#include "dsp/sample_player.h"
#include "rack/fxp.h"
#include "rack/legacy.h"
#include "rack/patch_io.h"
#include "ui/editor_state.h"
#include "ui/sample_bank.h"
#include "ui/sample_library.h"

using namespace Steinberg;
using namespace Steinberg::Vst;
using namespace zaagbaker;
using namespace zaagbaker::ui;
namespace fs = std::filesystem;

namespace {

// A populated patch for exercising legacy conversion and rack operations, not the installed bank.
Patch fixture_patch(int index) { return legacy::from_preset(kPresets[std::clamp(index, 0, kPresetCount - 1)]); }

int failures = 0;
void check(bool ok, const std::string& what) {
  if (!ok) {
    std::printf("FAIL: %s\n", what.c_str());
    ++failures;
  }
}

std::string listed(const std::vector<int>& v) {
  std::string out = "[";
  for (const int x : v) out += std::to_string(x) + " ";
  return out + "]";
}
void check_same(const std::vector<int>& got, const std::vector<int>& want, const std::string& what) {
  check(got == want, what + ": got " + listed(got) + " want " + listed(want));
}

// ---- WAV files ----

void put_le(std::vector<uint8_t>& out, uint32_t v, int bytes) {
  for (int i = 0; i < bytes; ++i) out.push_back(static_cast<uint8_t>(v >> (8 * i)));
}
// A 32-bit float file; `extensible` uses the long format chunk.
std::vector<uint8_t> wav_bytes(const std::vector<float>& samples, int channels, uint32_t rate = 48000,
                               bool extensible = false) {
  std::vector<uint8_t> out{'R', 'I', 'F', 'F'};
  const uint32_t data = static_cast<uint32_t>(samples.size() * 4), fmt = extensible ? 40 : 16;
  put_le(out, 4 + 8 + fmt + 8 + data, 4);
  out.insert(out.end(), {'W', 'A', 'V', 'E', 'f', 'm', 't', ' '});
  put_le(out, fmt, 4);
  put_le(out, extensible ? 0xFFFE : 3, 2);
  put_le(out, channels, 2);
  put_le(out, rate, 4);
  put_le(out, rate * channels * 4, 4);
  put_le(out, channels * 4, 2);
  put_le(out, 32, 2);
  if (extensible) {
    put_le(out, 22, 2);
    put_le(out, 32, 2);
    put_le(out, 0, 4);
    put_le(out, 3, 2);  // the sub-format: float
    out.insert(out.end(), 14, 0);
  }
  out.insert(out.end(), {'d', 'a', 't', 'a'});
  put_le(out, data, 4);
  for (const float s : samples) {
    uint32_t raw;
    std::memcpy(&raw, &s, 4);
    put_le(out, raw, 4);
  }
  return out;
}
void write_wav(const fs::path& file, const std::vector<uint8_t>& bytes) {
  fs::create_directories(file.parent_path());
  std::ofstream(file, std::ios::binary).write(reinterpret_cast<const char*>(bytes.data()),
                                              static_cast<std::streamsize>(bytes.size()));
}

constexpr int kRampFrames = 48000, kClickFrames = 480;
float ramp_at(double frame) { return static_cast<float>(frame / kRampFrames * 0.8); }

// ---- The beat clock ----

struct Transport {
  double position = 0.0, bpm = 120.0, beat = 1.0, origin = 0.0;
  bool playing = true;
};
// The samples (counted from `from`) on which the clock reports a beat, over `samples` samples.
std::vector<int> beats(dsp::BeatClock& clock, Transport& t, int samples, int from = 0, double waver = 0.0) {
  std::vector<int> out;
  const double step = t.bpm / (60.0 * 48000.0);
  for (int at = 0; at < samples; at += 512) {
    const int n = std::min(512, samples - at);
    const double shake = (at / 512) % 2 ? -waver : waver;
    clock.begin_block(t.playing, t.position + shake, step, t.beat, t.origin);
    for (int s = 0; s < n; ++s)
      if (clock.next()) out.push_back(from + at + s);
    t.position += n * step;
  }
  return out;
}

void test_beat_clock() {
  {
    dsp::BeatClock c;
    Transport t;
    check_same(beats(c, t, 96000), {0, 24000, 48000, 72000}, "clock: 120 bpm in 4/4");
  }
  {
    dsp::BeatClock c;
    Transport t;
    t.beat = 0.5;
    check_same(beats(c, t, 48000), {0, 12000, 24000, 36000}, "clock: eighth-note beats in 6/8");
  }
  {
    dsp::BeatClock c;
    Transport t;
    t.position = 0.5;
    check_same(beats(c, t, 48000), {12000, 36000}, "clock: starting between beats");
    t.playing = false;
    check_same(beats(c, t, 48000), {}, "clock: stopped transport");
    t.playing = true;
    t.position = 7.25;
    check_same(beats(c, t, 24000), {18000}, "clock: restarting between beats");
    t.position = 2.0;
    check_same(beats(c, t, 100), {0}, "clock: a loop back onto a beat");
    t.position = 11.5;
    check_same(beats(c, t, 24000), {12000}, "clock: a seek between beats");
  }
  {
    dsp::BeatClock c;
    Transport t;
    t.origin = 0.25;
    check_same(beats(c, t, 48000), {6000, 30000}, "clock: beats counted from the bar");
  }
  for (const double waver : {0.0, 2e-6, -2e-6}) {
    dsp::BeatClock c;
    Transport t;
    t.bpm = 137.3;
    const int per_beat = static_cast<int>(48000 * 60 / t.bpm);
    const auto got = beats(c, t, per_beat * 64 + 200, 0, waver);
    bool even = got.size() == 65;
    for (std::size_t i = 1; i < got.size(); ++i) even = even && std::abs(got[i] - got[i - 1] - per_beat) <= 2;
    check(even, "clock: one report per beat, wavering " + std::to_string(waver) + " " + std::to_string(got.size()));
  }
}

// ---- The player ----

dsp::SampleWav ramp(int frames, uint32_t rate = 48000) {
  dsp::SampleWav w;
  w.sample_rate = rate;
  w.channels = 1;
  for (int i = 0; i < frames; ++i) w.samples.push_back(static_cast<float>(i + 1) / frames);
  return w;
}
// How many samples the player sounds for.
int sounding(dsp::SamplePlayer& p, double speed) {
  int n = 0;
  while (p.active() && n < 1000000) {
    double l = 0, r = 0;
    p.render(speed, 48000, l, r);
    n += l != 0.0;
  }
  return n;
}

void test_player() {
  const dsp::SampleWav w = ramp(4800), half = ramp(4800, 24000);
  dsp::SamplePlayer p;
  p.trigger(&w, 1.0, 48000);
  check(sounding(p, 1.0) == 4800, "player: plays the file once");
  p.trigger(&w, 1.0, 48000);
  check(sounding(p, 2.0) == 2400, "player: twice as fast");
  p.trigger(&half, 1.0, 48000);
  check(sounding(p, 1.0) == 9600, "player: follows the file's sample rate");
  p.trigger(&w, 0.5, 48000);
  double l = 0, r = 0;
  for (int i = 0; i <= 1000; ++i) {
    l = r = 0;
    p.render(1.0, 48000, l, r);
  }
  check(std::fabs(l - 0.5 * w.samples[1000]) < 1e-9 && l == r, "player: velocity, and mono on both sides");
  p.trigger(&w, 1.0, 48000);  // restart: the old play fades while the new one starts
  double jump = 0, previous = l;
  for (int i = 0; i < 400; ++i) {
    double a = 0, b = 0;
    p.render(1.0, 48000, a, b);
    jump = std::max(jump, std::fabs(a - previous));
    previous = a;
  }
  check(jump < 0.01, "player: a restart makes no step " + std::to_string(jump));
  check(std::fabs(previous - w.samples[399]) < 1e-9, "player: restarted from the beginning");
  p.kill();
  p.trigger(&w, 1.0, 48000);
  for (int i = 0; i < 10; ++i) p.render(1.0, 48000, l, r);
  p.trigger(&w, 1.0, 48000);
  check(sounding(p, 1.0) == 4790, "player: two triggers at once are one");
  p.trigger(&w, 1.0, 48000);
  check(p.position() == 0.0f, "player: cursor starts at zero");
  for (int i = 0; i < 1200; ++i) p.render(1.0, 48000, l, r, 0.5);
  check(std::fabs(p.position() - 0.25f) < 1e-6f, "player: cursor follows source frames");
  for (int i = 0; i < 1200; ++i) p.render(1.0, 48000, l, r, 0.5);
  check(!p.active() && p.position() < 0, "player: stops at trimmed end");
  p.trigger(&w, 1.0, 48000);
  p.render(1.0, 48000, l, r, 0.0);
  check(!p.active(), "player: zero end is silent");
}

// ---- The patch ----

Patch sampler_patch(const std::string& file, int route = 1, int trigger = 0, int pitch = 0, int root = 60) {
  Patch p = fixture_patch(0);
  while (p.osc_count > 0) remove_oscillator(p, p.osc_order[0]);
  p.rack = Rack{};
  sanitize_routes(p);  // none lead into the path any more
  add_oscillator(p, 0, OscKind::Sampler);
  p.osc[0].sampler.route = route;
  p.osc[0].sampler.trigger = trigger;
  p.osc[0].sampler.pitch = pitch;
  p.osc[0].sampler.root = root;
  set_sample_path(p.osc[0].sampler, file.c_str());
  return p;
}

// The patch as version 7 saved it: exactly three oscillators, without slots or kinds.
std::vector<uint8_t> version7_bytes(const Patch& p) {
  std::vector<uint8_t> out, oscillators;
  auto put = [&](const auto& v) { io::put(out, v); };
  io::visit_body(p, put);
  const std::size_t body = out.size();
  for (int i = 0; i < kPresetOscs; ++i) {
    const Oscillator& o = p.osc[i];
    put(o.enabled);
    put(o.wave);
    put(o.lowpass_hz);
    put(o.blend);
    put(o.position);
    put(o.octave);
    put(o.semi);
    put(o.fine);
    put(o.phase_deg);
    put(o.level);
  }
  io::write_oscillators(p, oscillators);
  std::vector<uint8_t> now = write_patch(p);
  const std::size_t rack_start = body + oscillators.size() + 1 + sizeof(int);
  io::Reader rack{now.data(), now.size(), rack_start};
  int count = 0;
  rack.get(count);
  for (int i = 0; i < count; ++i) {
    int type = 0, uid = 0, length = 0;
    rack.get(type); rack.get(uid); rack.get(length);
    rack.at += static_cast<std::size_t>(length);
  }
  out.insert(out.end(), now.begin() + static_cast<std::ptrdiff_t>(body + oscillators.size()),
             now.begin() + static_cast<std::ptrdiff_t>(rack.at));
  return out;
}

void test_patch() {
  Patch p = fixture_patch(5);
  check(p.osc_count == 3 && p.osc[0].kind == OscKind::Sub && p.osc[1].kind == OscKind::Blend &&
            p.osc[2].kind == OscKind::Wavetable,
        "a factory patch has its three oscillators");
  for (int slot = 3; slot < kMaxOscs; ++slot) apply_edit(p, Edit::add_osc(free_osc_slot(p), OscKind::Sampler));
  check(p.osc_count == kMaxOscs && free_osc_slot(p) < 0, "eight fit");
  apply_edit(p, Edit::add_osc(0, OscKind::Sub));
  apply_edit(p, Edit::add_osc(kMaxOscs, OscKind::Sub));
  check(p.osc_count == kMaxOscs && p.osc[0].kind == OscKind::Sub, "no ninth");
  check(osc_name(p, 3) == "SAMPLER" && osc_name(p, 4) == "SAMPLER 2" && osc_name(p, 1) == "OSC A", "names");

  // Deleting one takes its links with it and leaves the others'.
  const int before = p.route_count;
  apply_edit(p, Edit::remove_osc(1));
  check(p.osc_count == kMaxOscs - 1 && !has_osc(p, 1) && has_osc(p, 2), "one deleted, the rest stay put");
  check(p.route_count == before - 1 && read_links(p, 1).count == 0 && read_links(p, 0).count == 1 &&
            read_links(p, 2).count == 1,
        "its links went, the others stayed");
  apply_edit(p, Edit::add_osc(1, OscKind::Blend));
  check(p.osc_order[p.osc_count - 1] == 1 && read_links(p, 1).count == 0, "a new one goes last, unlinked");
  while (p.osc_count > 0) apply_edit(p, Edit::remove_osc(p.osc_order[0]));
  check(p.osc_count == 0, "all can be deleted");
  Patch empty = fixture_patch(5);
  const auto none = write_patch(p);
  check(read_patch(empty, none.data(), none.size()) && empty.osc_count == 0 && write_patch(empty) == none,
        "a patch without oscillators saves and loads");

  // Sampler settings, through edits and a save.
  Patch s = fixture_patch(2);
  apply_edit(s, Edit::remove_osc(0));
  apply_edit(s, Edit::add_osc(5, OscKind::Sampler));
  apply_edit(s, Edit::of_sample(5, "Drums/Kick one.wav"));
  apply_edit(s, Edit::of(EditKind::Oscillator, 5, kOscParamRoute, 1));
  apply_edit(s, Edit::of(EditKind::Oscillator, 5, kOscParamPitch, 1));
  apply_edit(s, Edit::of(EditKind::Oscillator, 5, kOscParamRoot, 43));
  apply_edit(s, Edit::of(EditKind::Oscillator, 5, kOscParamTrigger, 2));
  apply_edit(s, Edit::of(EditKind::Oscillator, 5, kOscParamSampleEnd, 0.4f));
  apply_edit(s, Edit::of(EditKind::Oscillator, 1, kOscParamRoute, 1));  // not a sampler
  check(s.osc[1].sampler.route == 0, "only samplers take sampler settings");
  EnvLinks links;
  links.routes[links.count++] = {0, osc_target(5, OscFine), 0.5f, 0};
  links.routes[links.count++] = {0, osc_target(5, OscPhase), 0.5f, 0};  // a sampler has no phase
  apply_edit(s, Edit::of_links(4, links));
  check(read_links(s, 4).count == 1, "a sampler's tuning can be linked, its phase cannot");
  const auto bytes = write_patch(s);
  Patch back = fixture_patch(2);
  check(read_patch(back, bytes.data(), bytes.size()) && write_patch(back) == bytes, "a sampler saves and loads");
  const SamplerData& d = back.osc[5].sampler;
  check(back.osc_count == 3 && back.osc_order[0] == 1 && back.osc_order[2] == 5 && d.route == 1 && d.pitch == 1 &&
            d.root == 43 && d.trigger == 2 && d.end == 0.4f && std::string(d.path) == "Drums/Kick one.wav",
        "with its slot, order, settings and file");
  const auto file = fxp::encode(s, 2);
  const auto decoded = fxp::decode(file);
  check(decoded && write_patch(decoded->patch) == bytes, "and in a preset file");
  apply_edit(back, Edit::of_sample(5, "Drums/Kick one.wav"));
  check(back.osc[5].sampler.end == 0.4f, "reselecting the same sample keeps its end");
  apply_edit(back, Edit::of_sample(5, "Drums/Other.wav"));
  check(back.osc[5].sampler.end == 1.0f, "choosing another sample resets its end");
  Patch old = sampler_patch("old.wav");
  std::vector<uint8_t> old_record;
  io::write_oscillators(old, old_record);
  int body_size = 0;
  std::memcpy(&body_size, old_record.data() + 12, sizeof body_size);
  body_size -= sizeof(float);
  std::memcpy(old_record.data() + 12, &body_size, sizeof body_size);
  if (old_record.size() >= sizeof(float)) old_record.erase(old_record.end() - sizeof(float), old_record.end());
  io::Reader old_reader{old_record.data(), old_record.size()};
  Patch old_loaded{};
  check(io::read_oscillators(old_loaded, old_reader) && old_loaded.osc[0].sampler.end == 1.0f &&
            std::string(old_loaded.osc[0].sampler.path) == "old.wav",
        "older sampler records default to the full file");
  for (std::size_t cut = 0; cut < bytes.size(); cut += 7) {
    Patch q = fixture_patch(2);
    check(!read_patch(q, bytes.data(), cut), "cut off at " + std::to_string(cut));
  }
  for (std::size_t i = 0; i < bytes.size(); ++i) {
    auto damaged = bytes;
    damaged[i] ^= 0xA5;
    Patch q = fixture_patch(2);
    if (!read_patch(q, damaged.data(), damaged.size())) continue;
    bool sound = q.osc_count >= 0 && q.osc_count <= kMaxOscs;
    for (int k = 0; sound && k < q.osc_count; ++k) {
      const int slot = q.osc_order[k];
      sound = has_osc(q, slot) && q.osc[slot].wave <= max_wave(q.osc[slot].kind) &&
              std::memchr(q.osc[slot].sampler.path, 0, kSamplePathBytes);
    }
    check(sound, "damaged byte " + std::to_string(i));
  }

  // The version before.
  for (int preset = 0; preset < kPresetCount; ++preset) {
    Patch edited = fixture_patch(preset);
    edited.ideal_note = -1;  // version 7 did not save the ideal note
    edited.osc[0].level = 0.25f;
    edited.osc[2].wave = 7;
    const auto old = version7_bytes(edited);
    Patch loaded = fixture_patch(preset);
    check(read_patch(loaded, old.data(), old.size(), 7) && write_patch(loaded) == write_patch(edited),
          "a version 7 patch loads as it was, preset " + std::to_string(preset));
  }
}

// ---- The files ----

void test_files() {
  dsp::SampleWav w;
  check(dsp::decode_sample_wav(wav_bytes({0.5f, -0.5f}, 2, 44100, true), &w) && w.channels == 2 && w.samples[0] == 0.5f,
        "an extensible WAV is read");
  const Patch p = sampler_patch("bank/one.wav");
  const fs::path file = samples_dir() / "bank" / "one.wav";
  SampleBank bank;
  bank.load(p);
  check(bank.acquire() == nullptr, "nothing to publish for a missing file");
  check(load_sample("bank/one.wav", &w) == SampleStatus::Missing, "missing");
  write_wav(file, {'n', 'o'});
  check(load_sample("bank/one.wav", &w) == SampleStatus::Unsupported, "not a WAV");
  write_wav(file, wav_bytes({0.1f, 0.2f}, 1));
  bank.load(p);
  const SampleSet* first = bank.acquire();
  check(first && first->find("bank/one.wav") && first->find("bank/one.wav")->samples.size() == 2, "restored");
  bank.load(p);
  check(bank.acquire() == first, "an unchanged file is not read again");
  write_wav(file, wav_bytes({0.1f, 0.2f, 0.3f}, 1));
  bank.load(p);
  const SampleSet* second = bank.acquire();
  check(second != first && second->find("bank/one.wav")->samples.size() == 3, "a changed file is");
}

// ---- The plugin ----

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

struct Note {
  int at;
  bool on;
  int pitch = 60;
};

// What the host says about its transport.
struct Host {
  bool context = true, playing = true;
  double position = 0.0;  // quarter notes, of the first sample
  double bpm = 120.0;
  int numerator = 4, denominator = 4;
  int loop_at = -1;  // the sample (on a block boundary) where playback returns to the start
};

struct Render {
  std::vector<float> left, right;
};

struct Plugin {
  IComponent* component = nullptr;
  FUnknownPtr<IAudioProcessor> processor{nullptr};
  explicit Plugin(IPluginFactory* f) {
    PClassInfo info;
    f->getClassInfo(0, &info);
    f->createInstance(info.cid, IComponent::iid, reinterpret_cast<void**>(&component));
    component->initialize(nullptr);
    processor = component;
    ProcessSetup setup{kOffline, kSample32, 256, 48000};
    processor->setupProcessing(setup);
    component->activateBus(kAudio, kOutput, 0, true);
    component->setActive(true);
  }
  ~Plugin() {
    component->setActive(false);
    component->terminate();
    processor = nullptr;
    component->release();
  }
  bool load(const Patch& p, int preset = 0) {
    Stream s;
    s.put(int32{0x435A4730});  // "0GZC"
    s.put(static_cast<int32>(preset));
    s.put(0.0f);  // master, dB
    s.put(120.0f);
    const auto body = write_patch(p);
    s.put(static_cast<int32>(body.size()));
    s.write(const_cast<uint8_t*>(body.data()), static_cast<int32>(body.size()), nullptr);
    const char metadata[128 + 129 + sizeof(int32)] = {};
    s.write(const_cast<char*>(metadata), sizeof(metadata), nullptr);
    return component->setState(&s) == kResultOk;
  }
  std::vector<uint8_t> saved() {
    Stream s;
    component->getState(&s);
    int32 size = 0;
    std::memcpy(&size, s.data.data() + 16, 4);
    return {s.data.begin() + 20, s.data.begin() + 20 + size};
  }
  int latency() { return static_cast<int>(processor->getLatencySamples()); }

  // `samples` of audio in blocks of 256, with notes at their samples.
  Render render(int samples, const std::vector<Note>& notes = {}, const Host& host = {}) {
    Render out;
    double position = host.position;
    for (int start = 0; start < samples; start += 256) {
      float left[256] = {}, right[256] = {};
      float* channels[2] = {left, right};
      AudioBusBuffers bus;
      bus.numChannels = 2;
      bus.channelBuffers32 = channels;
      Events events;
      for (const Note& n : notes) {
        if (n.at < start || n.at >= start + 256) continue;
        Event e{};
        e.type = n.on ? Event::kNoteOnEvent : Event::kNoteOffEvent;
        e.sampleOffset = n.at - start;
        if (n.on) {
          e.noteOn.pitch = static_cast<int16>(n.pitch);
          e.noteOn.velocity = 1.0f;
        } else {
          e.noteOff.pitch = static_cast<int16>(n.pitch);
        }
        events.addEvent(e);
      }
      if (start == host.loop_at) position = host.position;
      ProcessContext context{};
      context.sampleRate = 48000;
      context.state = ProcessContext::kTempoValid | ProcessContext::kProjectTimeMusicValid |
                      ProcessContext::kTimeSigValid;
      if (host.playing) context.state |= ProcessContext::kPlaying;
      context.tempo = host.bpm;
      context.projectTimeMusic = position;
      context.timeSigNumerator = host.numerator;
      context.timeSigDenominator = host.denominator;
      ProcessData data{};
      data.processMode = kOffline;
      data.symbolicSampleSize = kSample32;
      data.numSamples = 256;
      data.numOutputs = 1;
      data.outputs = &bus;
      data.inputEvents = &events;
      data.processContext = host.context ? &context : nullptr;
      processor->process(data);
      if (host.playing) position += 256 * host.bpm / (60.0 * 48000.0);
      out.left.insert(out.left.end(), left, left + 256);
      out.right.insert(out.right.end(), right, right + 256);
    }
    return out;
  }
};

// Where the click starts to sound, with the latency taken off.
std::vector<int> onsets(const Render& r, int latency) {
  std::vector<int> out;
  bool quiet = true;
  for (std::size_t i = 0; i < r.left.size(); ++i) {
    const bool sounds = std::fabs(r.left[i]) > 1e-6f;
    if (sounds && quiet) out.push_back(static_cast<int>(i) - latency);
    quiet = !sounds;
  }
  return out;
}

void test_triggers(IPluginFactory* f) {
  constexpr int kNote = 0, kBoth = 1, kBeat = 2;
  auto run = [&](int mode, const std::vector<Note>& notes, const Host& host = {}) {
    Plugin plugin(f);
    check(plugin.load(sampler_patch("click.wav", 1, mode)), "state with a sampler loads");
    return onsets(plugin.render(110000, notes, host), plugin.latency());
  };
  const std::vector<Note> held = {{12000, true}};
  check_same(run(kNote, held), {12000}, "note only");
  check_same(run(kBoth, held), {12000, 24000, 48000, 72000, 96000}, "note and beat");
  check_same(run(kBeat, held), {24000, 48000, 72000, 96000}, "beat only");
  const std::vector<Note> released = {{12000, true}, {60000, false}};
  check_same(run(kBoth, released), {12000, 24000, 48000}, "no beats after the release");
  check_same(run(kBeat, {{12000, true}, {48000, false}}), {24000}, "a release on a beat does not trigger");
  Host stopped;
  stopped.playing = false;
  check_same(run(kNote, held, stopped), {12000}, "stopped: note only");
  check_same(run(kBoth, held, stopped), {12000, 36000, 60000, 84000}, "stopped: note and beat");
  check_same(run(kBeat, held, stopped), {12000, 36000, 60000, 84000}, "stopped: beat only");
  check_same(run(kBeat, released, stopped), {12000, 36000}, "stopped: beats stop at release");
  check_same(run(kBeat, {{12000, true}, {40000, true, 62}, {70000, false, 62}, {80000, false}}, stopped),
             {12000, 36000, 40000, 64000}, "stopped: another note restarts the beat grid");
  stopped.bpm = 160.0;
  check_same(run(kBeat, held, stopped), {12000, 30000, 48000, 66000, 84000, 102000}, "stopped: host tempo");
  stopped.denominator = 8;
  check_same(run(kBeat, {{12000, true}, {40000, false}}, stopped), {12000, 21000, 30000, 39000},
             "stopped: eighth-note beats");
  Host silent;
  silent.context = false;
  check_same(run(kBeat, held, silent), {12000, 36000, 60000, 84000}, "no position: note-anchored beats");
  Host six;
  six.numerator = 6;
  six.denominator = 8;
  check_same(run(kBeat, {{6000, true}, {40000, false}}, six), {12000, 24000, 36000}, "6/8 beats are eighths");
  check_same(run(kBeat, {{24000, true}, {30000, false}}), {24000}, "a note on the beat");
  check_same(run(kBeat, {{24001, true}, {30000, false}}), {24001}, "a note just after the beat");
  check_same(run(kBeat, {{25000, true}, {50000, false}}), {48000}, "a note well after it waits");
  check_same(run(kBoth, {{24000, true}, {30000, false}}), {24000}, "note and beat together trigger once");
  Host looped;
  looped.loop_at = 256 * 150;  // 38400: back to the first beat
  check_same(run(kBeat, {{100, true}, {70000, false}}, looped), {24000, 38400, 62400}, "a loop starts the beats again");
}

void test_playback(IPluginFactory* f) {
  const Note on{0, true, 60};
  // Routed to the master out: the file itself, delayed by the latency, whatever the note does.
  {
    Plugin plugin(f);
    plugin.load(sampler_patch("ramp.wav", 1));
    const Render r = plugin.render(60000, {on, {1000, false}});
    const int l = plugin.latency();
    bool exact = true;
    for (const int n : {100, 500, 5000, 20000, 47000})
      exact = exact && std::fabs(r.left[l + n] - ramp_at(n)) < 1e-5 && std::fabs(r.right[l + n] + ramp_at(n)) < 1e-5;
    check(exact, "master out: the file in stereo, played to its end after the release");
    check(r.left[l + kRampFrames + 100] == 0.0f && r.left[l - 1] == 0.0f, "once, and not before the latency");
  }
  {
    Plugin plugin(f);
    Patch trimmed = sampler_patch("ramp.wav", 1);
    trimmed.osc[0].sampler.end = 0.25f;
    plugin.load(trimmed);
    const Render r = plugin.render(30000, {on});
    const int l = plugin.latency(), end = kRampFrames / 4;
    check(std::fabs(r.left[l + 1000] - ramp_at(1000)) < 1e-5 && r.left[l + end + 100] == 0.0f,
          "master out: trimmed playback ends at the selected point");
  }
  // Notes and tuning.
  auto at_1000 = [&](const Patch& p, int pitch) {
    Plugin plugin(f);
    plugin.load(p);
    const Render r = plugin.render(20000, {{0, true, pitch}});
    return r.left[plugin.latency() + 1000];
  };
  check(std::fabs(at_1000(sampler_patch("ramp.wav", 1, 0, 0), 72) - ramp_at(1000)) < 1e-4,
        "original pitch ignores the note");
  check(std::fabs(at_1000(sampler_patch("ramp.wav", 1, 0, 1, 60), 72) - ramp_at(2000)) < 1e-4,
        "keytracked: an octave up is twice as fast");
  check(std::fabs(at_1000(sampler_patch("ramp.wav", 1, 0, 1, 72), 72) - ramp_at(1000)) < 1e-4,
        "keytracked: the root note plays as recorded");
  {
    Patch p = sampler_patch("ramp.wav", 1);
    p.osc[0].octave = -1;
    p.osc[0].level = 0.5f;
    check(std::fabs(at_1000(p, 60) - 0.5f * ramp_at(500)) < 1e-4, "octave and level");
    p.osc[0].enabled = false;
    check(at_1000(p, 60) == 0.0f, "a switched-off sampler is silent");
  }
  // A restart on each beat.
  {
    Plugin plugin(f);
    plugin.load(sampler_patch("ramp.wav", 1, 1));
    const Render r = plugin.render(60000, {on});
    check(std::fabs(r.left[plugin.latency() + 25000] - ramp_at(1000)) < 1e-4, "a beat restarts the file");
  }
  // Into the signal path: stereo, at the oscillators' gain; around it: untouched by the modules.
  {
    auto sound = [&](Patch p, bool clip, bool pitch_module, int* latency) {
      if (clip) {
        ModuleData m = make_module(ModuleType::Clipper, 1);
        m.p[0] = 40.0f;
        insert_module(p.rack, m, 0);
      }
      if (pitch_module) insert_module(p.rack, make_module(ModuleType::PitchShift, 2), 0);
      Plugin plugin(f);
      plugin.load(p);
      *latency = plugin.latency();
      return plugin.render(70000, {on, {100, false}});
    };
    int l = 0, with_pitch = 0;
    Patch path = sampler_patch("ramp.wav", 0);
    const double gain = 0.3 * std::pow(10.0, std::clamp<double>(path.output_db, -12.0, 18.0) / 20.0);
    const Render stereo = sound(path, false, false, &l);
    check(std::fabs(stereo.left[l + 20000] - gain * ramp_at(20000)) < 1e-4 &&
              std::fabs(stereo.right[l + 20000] + gain * ramp_at(20000)) < 1e-4,
          "signal path preserves stereo channels");
    set_sample_path(path.osc[0].sampler, "mono.wav");
    const Render dry = sound(path, false, false, &l);
    check(std::fabs(dry.left[l + 20000] - gain * ramp_at(20000)) < 1e-4 && dry.left[l + 20000] == dry.right[l + 20000],
          "signal path: mono at the oscillators' gain, to the end");
    const Render clipped = sound(path, true, false, &l);
    check(std::fabs(clipped.left[l + 20000] - dry.left[l + 20000]) > 0.05, "signal path: the modules process it");
    Patch around = sampler_patch("ramp.wav", 1);
    const Render untouched = sound(around, true, false, &l);
    check(std::fabs(untouched.left[l + 20000] - ramp_at(20000)) < 1e-5, "master out: the modules do not");
    Patch clicks = sampler_patch("click.wav", 1);  // it starts at full level
    const Render delayed = sound(clicks, false, true, &with_pitch);
    check(with_pitch > l && onsets(delayed, with_pitch) == std::vector<int>{0},
          "master out stays in time with the latency of pitch modules");
    // A file shorter than the path's delay still comes out of it.
    Patch brief = sampler_patch("click.wav", 0);
    const Render late = sound(brief, false, true, &with_pitch);
    float peak = 0;
    for (const float v : late.left) peak = std::max(peak, std::fabs(v));
    check(peak > 0.01f, "a short file is not lost in the delay of the path " + std::to_string(peak));
  }
  // A missing file is silent, keeps its name, and plays once it is back.
  {
    Plugin plugin(f);
    const Patch p = sampler_patch("later.wav", 1);
    check(plugin.load(p) && plugin.saved() == write_patch(p), "a missing file keeps its reference");
    check(onsets(plugin.render(8192, {on}), plugin.latency()).empty(), "and is silent");
    fs::copy_file(samples_dir() / "click.wav", samples_dir() / "later.wav");
    plugin.component->setActive(false);
    plugin.component->setActive(true);
    check_same(onsets(plugin.render(8192, {on}), plugin.latency()), {0}, "restored, it plays");
  }
  // Another state takes the sample away.
  {
    Plugin plugin(f);
    plugin.load(sampler_patch("ramp.wav", 1));
    plugin.render(8192, {on});
    Patch gone = sampler_patch("ramp.wav", 1);
    remove_oscillator(gone, 0);
    check(plugin.load(gone), "a state without the sampler");
    plugin.render(16384);
    const Render after = plugin.render(8192);
    check(onsets(after, 0).empty(), "stops the sample");
  }
  // Oscillators beyond the third sound, and a patch without any is silent.
  {
    auto sound = [&](const Patch& p) {
      Plugin plugin(f);
      plugin.load(p);
      return plugin.render(12000, {on}).left;
    };
    Patch p = fixture_patch(5);
    const auto three = sound(p);
    add_oscillator(p, 3, OscKind::Wavetable);
    const auto four = sound(p);
    check(three != four, "a fourth oscillator is heard");
    while (p.osc_count > 0) remove_oscillator(p, p.osc_order[0]);
    p.rack = Rack{};
    const auto none = sound(p);
    check(std::all_of(none.begin(), none.end(), [](float v) { return v == 0.0f; }), "no oscillators, no sound");
  }
}

}  // namespace

int main(int argc, char** argv) {
  if (argc < 2) return 2;
  const fs::path config = fs::temp_directory_path() / ("zaagbaker-sampler-test-" + std::to_string(::getpid()));
  fs::remove_all(config);
  setenv("XDG_CONFIG_HOME", config.c_str(), 1);
  std::vector<float> stereo, mono;
  for (int i = 0; i < kRampFrames; ++i) {
    stereo.push_back(ramp_at(i));
    stereo.push_back(-ramp_at(i));
    mono.push_back(ramp_at(i));
  }
  write_wav(samples_dir() / "ramp.wav", wav_bytes(stereo, 2));
  write_wav(samples_dir() / "mono.wav", wav_bytes(mono, 1));
  write_wav(samples_dir() / "click.wav", wav_bytes(std::vector<float>(kClickFrames, 0.5f), 1));

  test_beat_clock();
  test_player();
  test_patch();
  test_files();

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
  test_triggers(factory);
  test_playback(factory);
  factory->release();
  leave();
  dlclose(module);
  fs::remove_all(config);
  std::printf(failures == 0 ? "sampler ALL OK\n" : "%d sampler FAILURE(S)\n", failures);
  return failures == 0 ? 0 : 1;
}
