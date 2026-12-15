// The pitch shifter module and the master pitch: the shifted frequency, and that the master
// pitch applies after an empty path (so to every preset).
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

#include "dsp/pitch_shift.h"
#include "rack/chain.h"
#include "rack/key_pitch.h"
#include "rack/patch_io.h"

using namespace zaagbaker;

namespace {

int failures = 0;
void check(bool ok, const std::string& what) {
  if (!ok) {
    ++failures;
    std::printf("FAIL: %s\n", what.c_str());
  }
}

// Upward zero crossings per second over the samples [from, to) of a signal.
template <typename F>
double frequency(F&& sample, double sr, int from, int to) {
  int crossings = 0;
  double prev = sample(from);
  for (int n = from + 1; n < to; ++n) {
    const double v = sample(n);
    if (prev < 0.0 && v >= 0.0) ++crossings;
    prev = v;
  }
  return crossings * sr / static_cast<double>(to - from);
}

void shifter_frequency() {
  const double sr = 48000.0, f0 = 1000.0;
  const int n = static_cast<int>(sr * 2.0);
  for (double st : {-12.0, 0.0, 7.0, 12.0}) {
    dsp::PitchShifter shifter;
    shifter.prepare(sr);
    std::vector<double> out(n);
    for (int i = 0; i < n; ++i) {
      const double x = 0.5 * std::sin(2.0 * 3.14159265358979323846 * f0 * i / sr);
      out[i] = shifter.process(x, st, 40.0, 1.0);
    }
    const double want = f0 * std::pow(2.0, st / 12.0);
    const double got = frequency([&](int i) { return out[i]; }, sr, static_cast<int>(sr * 0.6), n);
    check(std::fabs(got - want) < want * 0.02,
          "shift " + std::to_string(st) + " st: want " + std::to_string(want) + " Hz, got " + std::to_string(got));
  }
}

void shifter_level() {
  // Pitch-shifted output of a steady tone keeps roughly its level (the heads' windows sum to one).
  const double sr = 48000.0;
  dsp::PitchShifter shifter;
  shifter.prepare(sr);
  double in = 0.0, out = 0.0;
  const int n = static_cast<int>(sr * 2.0);
  for (int i = 0; i < n; ++i) {
    const double x = std::sin(2.0 * 3.14159265358979323846 * 440.0 * i / sr);
    const double y = shifter.process(x, 5.0, 40.0, 1.0);
    if (i > sr) {
      in += x * x;
      out += y * y;
    }
  }
  const double ratio = std::sqrt(out / in);
  check(ratio > 0.6 && ratio < 1.4, "level kept: ratio " + std::to_string(ratio));
}

void master_applies_after_empty_path() {
  const double sr = 48000.0;
  const int n = static_cast<int>(sr * 2.0);
  auto source = [&](int i) { return 0.5 * std::sin(2.0 * 3.14159265358979323846 * 1000.0 * i / sr); };
  auto run = [&](double st) {
    rack::Chain chain;
    chain.set_rate(sr);
    ui::Patch patch;  // no modules: the path passes the source through
    chain.load(patch);
    chain.set_master_pitch(st);
    std::vector<double> out(n);
    for (int i = 0; i < n; ++i) {
      double l = 0.0, r = 0.0;
      chain.process(source(i), l, r);
      chain.process_master(l, r);
      out[i] = l;
    }
    return std::make_pair(out, chain.master_latency());
  };

  // At 0 semitones: the source, delayed by exactly the reported latency, bit for bit.
  const auto [unity, latency] = run(0.0);
  bool exact = latency > 0;
  for (int i = 0; i < n && exact; ++i) exact = unity[i] == (i >= latency ? source(i - latency) : 0.0);
  check(exact, "master at 0 st is the source delayed by " + std::to_string(latency) + " samples");

  check(latency == 4096, "master latency at 48 kHz: " + std::to_string(latency));

  const auto [shifted, unused] = run(12.0);
  const double got = frequency([&](int i) { return shifted[i]; }, sr, static_cast<int>(sr * 0.6), n);
  check(std::fabs(got - 2000.0) < 40.0, "master +12 st: got " + std::to_string(got) + " Hz");
}

void module_in_a_rack() {
  const double sr = 48000.0;
  const int n = static_cast<int>(sr * 2.0);
  ui::Patch patch;
  ui::ModuleData shift = ui::make_module(ui::ModuleType::PitchShift, 1);
  shift.p[0] = 12.0f;  // semitones
  ui::apply_edit(patch, ui::Edit::insert(shift, 0));
  rack::Chain chain;
  chain.set_rate(sr);
  chain.load(patch);
  std::vector<double> out(n);
  for (int i = 0; i < n; ++i) {
    double l = 0.0, r = 0.0;
    chain.process(0.5 * std::sin(2.0 * 3.14159265358979323846 * 1000.0 * i / sr), l, r);
    out[i] = l;
  }
  const double got = frequency([&](int i) { return out[i]; }, sr, static_cast<int>(sr * 0.6), n);
  check(std::fabs(got - 2000.0) < 40.0, "a pitch shift module in the rack: got " + std::to_string(got) + " Hz");
}

void rack_algorithms_and_latency() {
  constexpr double sr = 48000.0;
  constexpr int count = 96000;
  for (int algorithm = 0; algorithm < 3; ++algorithm) {
    ui::Patch patch;
    auto module = ui::make_module(ui::ModuleType::PitchShift, 100 + algorithm);
    module.p[0] = -12; module.p[3] = static_cast<float>(algorithm);
    ui::apply_edit(patch, ui::Edit::insert(module, 0));
    rack::Chain chain;
    chain.set_rate(sr); chain.load(patch);
    std::vector<double> samples(count);
    for (int i = 0; i < count; ++i) {
      double l = 0, r = 0;
      chain.process(std::sin(2 * 3.14159265358979323846 * 1000 * i / sr), l, r);
      samples[i] = l;
    }
    const double hz = frequency([&](int i) { return samples[i]; }, sr, 48000, count);
    check(std::fabs(hz - 500) < 12, "rack algorithm " + std::to_string(algorithm) + " shifts by a semitone value (" + std::to_string(hz) + " Hz)");
  }
  for (bool enabled : {false, true}) {
    ui::Patch patch;
    auto module = ui::make_module(ui::ModuleType::PitchShift, 1);
    module.enabled = enabled; module.p[0] = 12; module.p[2] = 0;
    ui::apply_edit(patch, ui::Edit::insert(module, 0));
    rack::Chain chain;
    chain.set_rate(sr); chain.load(patch);
    bool exact = true;
    for (int i = 0; i < 6000; ++i) {
      double l = 0, r = 0;
      chain.process(i == 0 ? 1.0 : 0.0, l, r);
      exact = exact && l == (i == 4096 ? 1.0 : 0.0) && r == l;
    }
    check(exact, enabled ? "dry rack pitch retains fixed latency" : "bypassed rack pitch retains fixed latency");
  }
  {
    ui::Patch patch;
    auto module = ui::make_module(ui::ModuleType::PitchShift, 1);
    module.p[1] = 100;
    ui::apply_edit(patch, ui::Edit::insert(module, 0));
    rack::Chain chain; chain.set_rate(96000); chain.load(patch);
    bool exact = true;
    for (int i = 0; i < 9000; ++i) {
      double l = 0, r = 0;
      chain.process(i == 0 ? 1.0 : 0.0, l, r);
      exact = exact && l == (i == 8192 ? 1.0 : 0.0);
    }
    check(exact, "100 ms grain stays aligned at 96 kHz");
  }
}

void old_rack_pitch_state() {
  ui::Patch patch;
  auto module = ui::make_module(ui::ModuleType::PitchShift, 1);
  module.p[0] = 7;
  ui::apply_edit(patch, ui::Edit::insert(module, 0));
  auto bytes = ui::write_patch(patch);
  // Older Pitch Shift bodies stored only enabled plus the first three floats.
  ui::Patch header;
  ui::io::Reader reader{bytes.data(), bytes.size()};
  ui::io::visit_body(header, [&](auto& v) { reader.get(v); });
  check(ui::io::read_oscillators(header, reader), "pitch fixture oscillators load");
  reader.get(header.phase_sync);
  reader.get(header.retrigger_mode);
  int count = 0, type = 0, uid = 0;
  reader.get(count); reader.get(type); reader.get(uid);
  const std::size_t length_offset = reader.at;
  const int old_length = 1 + 3 * sizeof(float);
  std::memcpy(bytes.data() + length_offset, &old_length, sizeof old_length);
  const auto removed = bytes.begin() + length_offset + sizeof(int) + old_length;
  bytes.erase(removed, removed + 4 * sizeof(float));
  ui::Patch restored;
  check(ui::read_patch(restored, bytes.data(), bytes.size()), "old rack pitch state loads");
  const auto* loaded = ui::find_module(restored.rack, 1);
  check(loaded && loaded->p[0] == 7 && loaded->p[3] == 0 && loaded->p[4] == 1,
        "old rack pitch keeps its shift and defaults to granular");
  module.p[3] = 2; module.p[5] = 1200; module.p[6] = -3;
  ui::Patch modern;
  ui::apply_edit(modern, ui::Edit::insert(module, 0));
  const auto modern_bytes = ui::write_patch(modern);
  ui::Patch modern_restored;
  check(ui::read_patch(modern_restored, modern_bytes.data(), modern_bytes.size()), "rack pitch settings load");
  const auto* advanced = ui::find_module(modern_restored.rack, 1);
  check(advanced && advanced->p[3] == 2 && advanced->p[5] == 1200 && advanced->p[6] == -3,
        "rack algorithm and inline settings survive save and load");
}

void rack_algorithm_settings() {
  auto render = [](int algorithm, float grain, float lock, float tonality, float formants) {
    ui::Patch patch;
    auto module = ui::make_module(ui::ModuleType::PitchShift, 1);
    module.p[0] = 7; module.p[1] = grain; module.p[3] = algorithm;
    module.p[4] = lock; module.p[5] = tonality; module.p[6] = formants;
    ui::apply_edit(patch, ui::Edit::insert(module, 0));
    rack::Chain chain; chain.set_rate(48000); chain.load(patch);
    std::vector<double> out(48000);
    for (int i = 0; i < 48000; ++i) {
      double l = 0, r = 0;
      const double t = 2 * 3.14159265358979323846 * i / 48000;
      chain.process(0.4 * std::sin(110 * t) + 0.2 * std::sin(330 * t) + 0.1 * std::sin(990 * t), l, r);
      out[i] = l;
    }
    return out;
  };
  const auto granular = render(0, 40, 1, 0, 0);
  check(granular != render(0, 70, 1, 0, 0), "rack granular grain length changes audio");
  const auto vocoder = render(1, 40, 1, 0, 0);
  check(vocoder != render(1, 40, 0, 0, 0), "rack vocoder phase lock changes audio");
  const auto advanced = render(2, 40, 1, 0, 0);
  check(advanced != render(2, 40, 1, 1200, 0), "rack Signalsmith tonality changes audio");
  check(advanced != render(2, 40, 1, 0, 5), "rack Signalsmith formants change audio");
}

void master_algorithm_settings() {
  auto render = [](int algorithm, double grain, bool lock, double tonality, double formants) {
    rack::Chain chain; chain.set_rate(48000); chain.set_master_pitch_algorithm(algorithm);
    chain.set_master_pitch(7); chain.set_master_pitch_settings(grain, lock, tonality, formants);
    std::vector<double> out(48000);
    for (int i = 0; i < 48000; ++i) {
      const double t = 2 * 3.14159265358979323846 * i / 48000;
      double l = 0.4 * std::sin(110 * t) + 0.2 * std::sin(330 * t) + 0.1 * std::sin(990 * t), r = l;
      chain.process_master(l, r); out[i] = l;
    }
    return out;
  };
  check(render(0, 20, true, 0, 0) != render(0, 40, true, 0, 0), "master grain setting changes audio");
  check(render(1, 40, false, 0, 0) != render(1, 40, true, 0, 0), "master phase lock changes audio");
  const auto advanced = render(2, 40, true, 0, 0);
  check(advanced != render(2, 40, true, 1200, 0), "master tonality changes audio");
  check(advanced != render(2, 40, true, 0, 4), "master formants change audio");
}

void vocoder_pitch() {
  constexpr int sr = 48000, n = sr * 2;
  for (double st : {-12.0, 7.0, 12.0}) {
    dsp::PhasePitch vocoder;
    vocoder.prepare(4096);
    std::vector<double> out(n);
    double energy = 0.0;
    for (int i = 0; i < n; ++i) {
      out[i] = vocoder.process(std::sin(2.0 * 3.14159265358979323846 * 110.0 * i / sr), st);
      if (i >= sr) energy += out[i] * out[i];
    }
    const double got = frequency([&](int i) { return out[i]; }, sr, sr, n);
    const double want = 110.0 * std::pow(2.0, st / 12.0);
    check(std::fabs(got - want) < 3.0, "vocoder shifts a low tone to " + std::to_string(want));
    check(std::isfinite(energy) && energy > 100.0, "vocoder output is finite and audible");
  }
}

void master_algorithm_switch() {
  constexpr int sr = 48000, n = sr * 2;
  rack::Chain chain;
  chain.set_rate(sr);
  chain.set_master_pitch_algorithm(1);
  chain.set_master_pitch(-12);
  std::vector<double> out(n);
  for (int i = 0; i < n; ++i) {
    double l = std::sin(2.0 * 3.14159265358979323846 * 110.0 * i / sr), r = l;
    chain.process_master(l, r);
    check(std::isfinite(l) && std::isfinite(r), "algorithm output is finite");
    out[i] = l;
  }
  const double got = frequency([&](int i) { return out[i]; }, sr, sr, n);
  check(std::fabs(got - 55.0) < 3.0, "master vocoder respects semitone pitch");
  check(chain.master_latency() == 4096, "vocoder and granular share a fixed latency");
}

void advanced_pitch() {
  constexpr int sr = 48000, n = sr * 2;
  for (double st : {-12.0, 7.0, 12.0}) {
    rack::Chain chain;
    chain.set_rate(sr);
    chain.set_master_pitch_algorithm(2);
    chain.set_master_pitch(st);
    std::vector<double> out(n);
    double energy = 0.0;
    for (int i = 0; i < n; ++i) {
      double l = std::sin(2.0 * 3.14159265358979323846 * 110.0 * i / sr), r = l;
      chain.process_master(l, r);
      out[i] = l;
      if (i >= sr) energy += l * l;
    }
    const double got = frequency([&](int i) { return out[i]; }, sr, sr, n);
    const double want = 110.0 * std::pow(2.0, st / 12.0);
    check(std::fabs(got - want) < 3.0, "advanced shifter reaches requested semitones");
    check(std::isfinite(energy) && energy > 100.0, "advanced shifter is finite and audible");
  }
}

}  // namespace

int main() {
  {
    rack::KeyPitch keys;
    check(keys.event(84, true) && keys.current() - keys.center == -12, "C6 maps to -12");
    check(keys.event(108, true) && keys.current() - keys.center == 12, "C8 maps to +12");
    check(keys.event(96, true) && keys.current() - keys.center == 0, "C7 maps to zero");
    check(keys.event(96, false) && keys.current() == 108, "release falls back to last held key");
    keys.enable(false);
    check(keys.current() == -1 && keys.event(108, false), "disable clears override and consumes release");
    check(!keys.event(84, true), "disabled mapped range plays normally");
  }
  {
    rack::PitchGlide glide;
    check(glide.next(3.0, -1, 100.0) == 3.0, "the pitch knob is not slowed by the glide");
    double st = 0.0;
    for (int i = 0; i < 50; ++i) st = glide.next(12.0, 108, 100.0);
    check(std::fabs(st - 7.5) < 1e-9, "half the glide time is half way to the note");
    for (int i = 0; i < 50; ++i) st = glide.next(12.0, 108, 100.0);
    check(st == 12.0, "the glide arrives at the note");
    st = glide.next(3.0, -1, 100.0);
    check(st < 12.0 && st > 3.0, "release glides back");
    check(glide.next(3.0, -1, 0.0) == 3.0, "a glide time of zero jumps");
    check(glide.next(-12.0, 84, 0.0) == -12.0, "no glide time jumps to a new note");
  }
  shifter_frequency();
  shifter_level();
  vocoder_pitch();
  master_algorithm_switch();
  advanced_pitch();
  module_in_a_rack();
  rack_algorithms_and_latency();
  old_rack_pitch_state();
  rack_algorithm_settings();
  master_algorithm_settings();
  master_applies_after_empty_path();
  if (failures == 0) std::printf("pitch ALL OK\n");
  return failures == 0 ? 0 : 1;
}
