// The chord resonator: where its peaks fall, how loud they are, custom note sets, following the
// played note, the comb shape, the waterfall, retuning without clicks, stability, and saving.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <random>
#include <vector>

#include "dsp/chord_bank.h"
#include "rack/chain.h"
#include "rack/legacy.h"
#include "rack/patch.h"
#include "rack/patch_io.h"
#include "ui/editor.h"
#include "ui/rack_view.h"

using namespace zaagbaker;
using namespace zaagbaker::ui;

namespace {
constexpr double kRate = 48000.0;
constexpr double kPi = 3.14159265358979323846;
constexpr int kC = 1, kE = 16, kG = 128;  // mask bits for C, E and G (bit n is pitch class n)

int failures = 0;
void check(bool ok, const char* what) {
  if (!ok) {
    std::printf("FAIL: %s\n", what);
    ++failures;
  }
}

ModuleData module_with(int chord, bool follow, int root, double resonance, double gain_db, double mix, double low_cut,
                       int mask = 0, int shape = 0, int waterfall = 0) {
  ModuleData m = make_module(ModuleType::ChordResonator, 1);
  m.p[kChordParam] = static_cast<float>(chord);
  m.p[kChordFollow] = follow ? 1.0f : 0.0f;
  m.p[kChordRoot] = static_cast<float>(root);
  m.p[kChordResonance] = static_cast<float>(resonance);
  m.p[kChordGain] = static_cast<float>(gain_db);
  m.p[kChordMix] = static_cast<float>(mix);
  m.p[kChordLowCut] = static_cast<float>(low_cut);
  m.p[kChordShape] = static_cast<float>(shape);
  m.p[kChordWaterfall] = static_cast<float>(waterfall);
  m.p[kChordMask] = static_cast<float>(mask);
  return m;
}

// A chain holding the module, ready to run.
struct Rig {
  rack::Chain chain;
  Patch patch;
  explicit Rig(const ModuleData& m) {
    patch = legacy::factory_patch(0);
    patch.rack = Rack{};
    insert_module(patch.rack, m, 0);
    chain.set_rate(kRate);
    chain.load(patch);
    chain.reset();
  }
  double run(double in) {
    double l = 0.0, r = 0.0;
    chain.process_stereo(in, in, l, r);
    return l;
  }
};

// The level (RMS) of a steady sine after the peaks have settled.
double response(Rig& rig, double hz, int samples = 24000) {
  double sum = 0.0;
  int count = 0;
  for (int i = 0; i < samples; ++i) {
    const double out = rig.run(0.25 * std::sin(2.0 * kPi * hz * i / kRate));
    if (i >= samples / 2) {
      sum += out * out;
      ++count;
    }
  }
  return std::sqrt(sum / count);
}

// The peaks' frequencies, and how many there are, for a chord.
int peaks_of(int root, int chord, int mask, double (&freq)[dsp::kChordSlots]) {
  dsp::chord_slots(root, chord, mask, 60.0, 12000.0, freq);
  int n = 0;
  for (const double f : freq) n += f > 0.0;
  return n;
}

bool has_note(const double (&freq)[dsp::kChordSlots], int midi) {
  for (const double f : freq)
    if (std::fabs(f - dsp::midi_to_hz(midi)) < 0.01) return true;
  return false;
}
}  // namespace

int main() {
  // ---- Where the peaks fall ----
  {
    double freq[dsp::kChordSlots];
    dsp::chord_slots(0, 0, 0, 60.0, 12000.0, freq);  // C major
    int found_c = 0, found_e = 0, found_g = 0, other = 0;
    for (const double f : freq) {
      if (f <= 0.0) continue;
      const double note = 69.0 + 12.0 * std::log2(f / 440.0);
      const int pc = dsp::pitch_class(static_cast<int>(std::lround(note)));
      check(std::fabs(note - std::round(note)) < 1e-6, "every peak is exactly on a note");
      check(f >= 60.0 - 1e-6 && f <= 12000.0, "every peak is inside the limits");
      if (pc == 0) ++found_c;
      else if (pc == 4) ++found_e;
      else if (pc == 7) ++found_g;
      else ++other;
    }
    check(other == 0, "only the notes of the chord have peaks");
    check(found_c >= 7 && found_e >= 7 && found_g >= 7, "each note has peaks in every octave");
    check(has_note(freq, 60), "middle C is one of the peaks");
    double again[dsp::kChordSlots];
    dsp::chord_slots(12, 0, 0, 60.0, 12000.0, again);
    check(std::equal(std::begin(freq), std::end(freq), std::begin(again)), "a root an octave up is the same chord");
    dsp::chord_slots(0, 1, 0, 60.0, 12000.0, freq);  // C minor
    check(has_note(freq, 63) && !has_note(freq, 64), "C minor has an E flat and no E");
    for (int c = 0; c < dsp::kChordCustom; ++c) {
      dsp::chord_slots(5, c, 0, 20.0, 12000.0, freq);
      int n = 0;
      for (const double f : freq) n += f > 0.0;
      check(n >= dsp::kChords[c].tones * 7 && n <= dsp::kChordSlots, "every named chord fills its slots");
    }
    check(dsp::clamp_chord(99) == dsp::kChordCustom && dsp::clamp_chord(-4) == 0, "chords are clamped");
  }

  // ---- The custom mask and its rotation ----
  {
    check(dsp::rotate_mask(kC | kE, 2) == ((1 << 2) | (1 << 6)), "a mask turns by semitones");
    check(dsp::rotate_mask(kC, -1) == (1 << 11), "a mask turns the other way too");
    check(dsp::rotate_mask(kG, 5) == (1 << 0), "a mask wraps round the octave");
    double freq[dsp::kChordSlots];
    int pcs[dsp::kChordMaxTones];
    check(dsp::chord_pitch_classes(0, dsp::kChordCustom, kC | kE, pcs) == 2, "a custom chord has the notes of its mask");
    check(peaks_of(0, dsp::kChordCustom, kC | kE, freq) > 0, "a custom chord has peaks");
    check(has_note(freq, 64) && has_note(freq, 60) && !has_note(freq, 67), "a custom chord has its mask's notes only");
    check(peaks_of(0, dsp::kChordCustom, 0, freq) == 0, "an empty custom chord has no peaks");
    // With FOLLOW, the notes move with the played root; without it, they stay.
    check(dsp::sounding_mask(kC | kE, dsp::kChordCustom, true, 2, 0) == dsp::rotate_mask(kC | kE, 2),
          "a following custom chord moves with the played root");
    check(dsp::sounding_mask(kC | kE, dsp::kChordCustom, false, 2, 0) == (kC | kE),
          "a custom chord with FOLLOW off does not move");
    check(dsp::sounding_mask(kC | kE, 0, true, 2, 0) == (kC | kE), "a named chord ignores the mask");
  }

  // ---- A tone on a peak rings; one between peaks does not ----
  {
    Rig rig(module_with(0, false, 0, 85, 0, 100, 60));
    const double on_c = response(rig, 523.2511);  // C5
    Rig rig_e(module_with(0, false, 0, 85, 0, 100, 60));
    const double on_e = response(rig_e, 659.2551);  // E5
    Rig rig_g(module_with(0, false, 0, 85, 0, 100, 60));
    const double on_g = response(rig_g, 783.9909);  // G5
    Rig rig_off(module_with(0, false, 0, 85, 0, 100, 60));
    const double off = response(rig_off, 587.3295);  // D5: between E and C
    std::printf("C %.4f  E %.4f  G %.4f  D %.6f\n", on_c, on_e, on_g, off);
    check(on_c > 0.05 && on_e > 0.05 && on_g > 0.05, "the chord's notes pass");
    check(on_c > off * 30.0 && on_e > off * 30.0 && on_g > off * 30.0, "a note off the chord is at least 30 dB down");
  }

  // ---- A custom chord sounds its own notes ----
  {
    // A fresh chain for each tone: the peaks ring for a while, and that would be heard in the next.
    Rig rig(module_with(dsp::kChordCustom, false, 0, 85, 0, 100, 60, kC));  // C alone
    const double c = response(rig, 523.2511);
    Rig rig_e(module_with(dsp::kChordCustom, false, 0, 85, 0, 100, 60, kC));
    const double e = response(rig_e, 659.2551);
    check(c > 0.05 && c > e * 30.0, "a custom chord with C passes C and not E");
  }

  // ---- More resonance is a narrower peak ----
  {
    Rig narrow(module_with(0, false, 0, 100, 0, 100, 60));
    Rig broad(module_with(0, false, 0, 20, 0, 100, 60));
    const double hz = 523.2511 * std::pow(2.0, 0.5 / 12.0);
    const double wide = response(broad, hz), thin = response(narrow, hz);
    check(wide > thin * 3.0, "a narrow peak rejects what is a little off it");
  }

  // ---- Gain and mix ----
  {
    Rig quiet(module_with(0, false, 0, 85, -12, 100, 60));
    Rig loud(module_with(0, false, 0, 85, 12, 100, 60));
    const double a = response(quiet, 523.2511), b = response(loud, 523.2511);
    check(std::fabs(20.0 * std::log10(b / a) - 24.0) < 0.5, "gain moves the peaks by that many dB");
    Rig dry(module_with(0, false, 0, 85, 12, 0, 60));  // no wet: the input as it is
    const double d = response(dry, 587.3295);
    check(std::fabs(d - 0.25 / std::sqrt(2.0)) < 1e-3, "no mix passes the input untouched");
  }

  // ---- Following the played note ----
  {
    Rig follow(module_with(0, true, 6, 85, 0, 100, 60));
    follow.chain.set_note(0);
    const double c = response(follow, 523.2511);
    Rig follow_fs(module_with(0, true, 6, 85, 0, 100, 60));
    follow_fs.chain.set_note(0);
    const double fs = response(follow_fs, 739.9888);
    check(c > fs * 30.0, "following a C puts the peaks on C, not on F sharp");
    Rig before(module_with(0, true, 6, 85, 0, 100, 60));
    check(response(before, 739.9888) > 0.05, "before a note, FOLLOW uses the ROOT setting");
    Rig octave(module_with(0, true, 6, 85, 0, 100, 60));
    octave.chain.set_note(36);
    check(response(octave, 523.2511) > fs * 30.0, "a C two octaves down is the same root");
    Rig fixed(module_with(0, false, 6, 85, 0, 100, 60));
    fixed.chain.set_note(0);
    check(response(fixed, 739.9888) > 0.05, "with FOLLOW off the played note changes nothing");
    // A custom chord that follows moves its notes with the root: a C mask, with D played, sounds D.
    Rig custom_d(module_with(dsp::kChordCustom, true, 0, 85, 0, 100, 60, kC));
    custom_d.chain.set_note(2);
    const double d_on = response(custom_d, 587.3295);
    Rig custom_c(module_with(dsp::kChordCustom, true, 0, 85, 0, 100, 60, kC));
    custom_c.chain.set_note(2);
    const double c_off = response(custom_c, 523.2511);
    check(d_on > 0.05 && d_on > c_off * 30.0, "a following custom chord moves its notes with the played root");
  }

  // ---- The comb shape rings at its notes, and at a level like the peaks ----
  {
    Rig comb(module_with(0, false, 0, 85, 0, 100, 60, 0, 1));
    const double on = response(comb, 523.2511);
    Rig comb_off(module_with(0, false, 0, 85, 0, 100, 60, 0, 1));
    const double off = response(comb_off, 587.3295);
    std::printf("comb C %.4f  D %.6f\n", on, off);
    check(on > 0.2 && on < 2.0, "a comb rings at a chord note, at a sensible level");
    // A comb is less selective than a peak (its harmonics are passed too), but a note on it still wins.
    check(on > off * 1.2, "a comb rings more on its notes than between them");
  }

  // ---- The waterfall changes the sound; without it nothing is delayed ----
  {
    Rig plain(module_with(0, false, 0, 85, 0, 100, 60));
    Rig fall(module_with(0, false, 0, 85, 0, 100, 60, 0, 0, 20));
    double diff = 0.0;
    for (int i = 0; i < 24000; ++i) {
      const double in = 0.25 * std::sin(2.0 * kPi * 523.2511 * i / kRate);
      diff = std::max(diff, std::fabs(plain.run(in) - fall.run(in)));
    }
    check(diff > 1e-3, "a waterfall changes the output");
    Rig zero(module_with(0, false, 0, 85, 0, 100, 60, 0, 0, 0));
    double same = 0.0;
    Rig zero_again(module_with(0, false, 0, 85, 0, 100, 60, 0, 0, 0));
    for (int i = 0; i < 4800; ++i) {
      const double in = 0.25 * std::sin(i * 0.1);
      same = std::max(same, std::fabs(zero.run(in) - zero_again.run(in)));
    }
    check(same < 1e-12, "no waterfall is the same every time");
  }

  // ---- A new note moves the peaks without a click, and what rings carries on ----
  {
    Rig rig(module_with(0, true, 0, 80, 0, 100, 60));
    rig.chain.set_note(0);
    double previous = 0.0;
    for (int i = 0; i < 24000; ++i) previous = rig.run(0.25 * std::sin(2.0 * kPi * 523.2511 * i / kRate));
    rig.chain.set_note(6);
    double worst = 0.0, peak = 0.0;
    for (int i = 0; i < 12000; ++i) {
      const double out = rig.run(0.25 * std::sin(2.0 * kPi * 523.2511 * (i + 24000) / kRate));
      worst = std::max(worst, std::fabs(out - previous));
      peak = std::max(peak, std::fabs(out));
      previous = out;
    }
    std::printf("retune: biggest step %.4f, peak %.4f\n", worst, peak);
    check(peak > 0.0 && worst < 0.35 * std::max(peak, 0.1), "retuning does not click");
  }

  // ---- Stable, finite and bounded at the narrowest, on noise, on every chord and shape ----
  {
    std::mt19937 rng(3);
    std::uniform_real_distribution<double> noise(-1.0, 1.0);
    for (int shape = 0; shape < 2; ++shape)
      for (int chord = 0; chord <= dsp::kChordCustom; ++chord) {
        Rig rig(module_with(chord, true, 0, 100, 24, 100, 20, 0x5AB, shape, 40));
        double peak = 0.0;
        bool finite = true;
        for (int i = 0; i < 96000; ++i) {
          if (i % 12000 == 0) rig.chain.set_note(static_cast<int>(rng() % 128));
          const double out = rig.run(0.3 * noise(rng));
          finite = finite && std::isfinite(out);
          peak = std::max(peak, std::fabs(out));
        }
        check(finite, "output stays finite");
        check(peak < 200.0, "output stays bounded at maximum resonance and gain");
      }
    // After the input stops, the ringing dies away and stays silent (nothing stuck in denormals).
    for (int shape = 0; shape < 2; ++shape) {
      Rig rig(module_with(0, false, 0, 100, 0, 100, 60, 0, shape));
      for (int i = 0; i < 24000; ++i) rig.run(0.3 * noise(rng));
      double tail = 0.0;
      for (int i = 0; i < 48000 * 30; ++i) tail = rig.run(0.0);
      check(std::fabs(tail) < 1e-6, "it rings out to silence");
    }
  }

  // ---- Disabled, it passes the signal ----
  {
    ModuleData off = module_with(0, false, 0, 85, 12, 100, 60);
    off.enabled = false;
    Rig rig(off);
    double worst = 0.0;
    for (int i = 0; i < 4800; ++i) {
      const double in = 0.3 * std::sin(2.0 * kPi * 700.0 * i / kRate);
      worst = std::max(worst, std::fabs(rig.run(in) - in));
    }
    check(worst < 1e-9, "a disabled module changes nothing");
  }

  // ---- It is saved and loaded, and wild settings are still safe ----
  {
    Patch saved = legacy::factory_patch(0);
    saved.rack = Rack{};
    insert_module(saved.rack, module_with(9, true, 7, 66, -5, 40, 200, 0xA5A, 1, 30), 0);
    const auto bytes = write_patch(saved);
    Patch loaded = legacy::factory_patch(0);
    check(read_patch(loaded, bytes.data(), bytes.size()) && loaded.rack.count == 1, "the module loads");
    const ModuleData& back = loaded.rack.modules[0];
    check(back.type == ModuleType::ChordResonator && back.p[kChordParam] == 9.0f && back.p[kChordFollow] == 1.0f &&
              back.p[kChordRoot] == 7.0f && back.p[kChordResonance] == 66.0f && back.p[kChordGain] == -5.0f &&
              back.p[kChordMix] == 40.0f && back.p[kChordLowCut] == 200.0f && back.p[kChordMask] == 0xA5A &&
              back.p[kChordShape] == 1.0f && back.p[kChordWaterfall] == 30.0f,
          "its settings are saved");
    Rig wild(module_with(99, false, 40, 900, 900, 900, -5, -7, 9, 900));
    bool finite = true;
    for (int i = 0; i < 4800; ++i) finite = finite && std::isfinite(wild.run(0.2 * std::sin(i * 0.1)));
    check(finite, "wild settings still give a finite sound");
  }

  // ---- Its card ----
  {
    Editor editor(EditorContext{});
    const int uid = next_uid(editor.preset().rack);
    const auto module = make_module(ModuleType::ChordResonator, uid);
    editor.send(Edit::insert(module, 0));
    RackColumn column(editor);
    ModuleCard card(editor, column, uid);
    card.set_bounds({0, 0, card_width(module), card_height(module, false)});
    const auto* graph = card.find(card.id + ".graph");
    const auto* chord = card.find(card.id + ".chord");
    const auto* follow = card.find(card.id + ".follow");
    const auto* root = card.find(card.id + ".root");
    const auto* shape = card.find(card.id + ".shape");
    const auto* waterfall = card.find(card.id + ".waterfall");
    check(graph && chord && follow && root && shape && waterfall, "the card has its graph, menus, switch and shape");
    check(!card.find(card.id + ".p0") && !card.find(card.id + ".p1") && !card.find(card.id + ".p2") &&
              !card.find(card.id + ".p7") && !card.find(card.id + ".p8") && !card.find(card.id + ".p9"),
          "the menus, switch and mask are not knobs");
    check(card.find(card.id + ".p3") && card.find(card.id + ".p4") && card.find(card.id + ".p5") &&
              card.find(card.id + ".p6"),
          "the other four settings are knobs");
    if (graph && chord && follow && root && shape && waterfall) {
      const Rect c = chord->bounds(), g = graph->bounds(), r = root->bounds(), f = follow->bounds();
      const Rect s = shape->bounds(), w = waterfall->bounds();
      check(c.y + c.h <= g.y && c.x + c.w <= f.x && f.x + f.w <= r.x && r.x + r.w <= s.x && s.x + s.w <= w.x,
            "the controls sit in a row above the graph, not on each other");
      check(w.x + w.w <= card_width(module), "the row fits the card");
      const double bottom = g.y + g.h;
      const auto* knob = card.find(card.id + ".p3");
      check(knob && knob->bounds().y >= bottom - 1, "the knobs sit below the graph");
      check(knob && knob->bounds().y + knob->bounds().h <= card_height(module, false), "the knobs fit in the card");
    }
  }

  if (failures) return 1;
  std::printf("chord resonator ok\n");
  return 0;
}
