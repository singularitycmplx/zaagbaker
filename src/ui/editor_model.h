// What components can see and change. The Editor implements it; tests can too.
#pragma once

#include <functional>
#include <string>
#include <vector>

#include "ui/editor_state.h"
#include "variant.h"
#include "ui/popup_menu.h"
#include "ui/sample_bank.h"
#include "ui/spectrum.h"
#include "ui/theme.h"

namespace zaagbaker::ui {
struct SpecialAssignment;

// What the editor knows of a sample file, for display.
struct SamplePreview {
  SampleStatus status = SampleStatus::Unset;
  double seconds = 0.0;
  int channels = 0;
  std::vector<std::pair<float, float>> peaks;  // lowest and highest of each stretch of the file
};

// The two pages of the classic layout, chosen with the header tabs. The standard layout has
// everything on the Signal page.
enum class Page : uint8_t { Oscillators, Signal };

// The effects build has no oscillator page: it shows the signal path only.
inline constexpr bool kHasOscillatorPage = !zaagbaker::kEffectsBuild;

// The layouts and pages this build can show, for the skin to bake and the sprites to collect.
// The standard layout is one page; the classic one has two.
inline std::vector<Page> build_pages(bool classic) {
  if (kHasOscillatorPage && classic) return {Page::Oscillators, Page::Signal};
  return {Page::Signal};
}
inline std::vector<bool> build_layouts() {
  if (zaagbaker::kEffectsBuild) return {false};
  return {false, true};
}

class EditorModel {
 public:
  virtual ~EditorModel() = default;

  // Modulation link mode: the envelope (0..7) being linked, or -1.
  virtual int linking() const = 0;
  virtual void toggle_linking(int env) = 0;

  // The actions of the header.
  virtual Page page() const = 0;
  virtual void show_page(Page page) = 0;
  virtual void open_settings() = 0;
  // The classic layout: the older header and the waveshaper page. Models without it keep the default.
  virtual bool classic() const { return false; }
  virtual void set_classic(bool) {}
  // Asks before doing something; `on_confirm` runs if the second choice is taken.
  virtual void open_confirmation(std::string, std::string, std::string, std::function<void()>) {}
  virtual void step_preset(int by) = 0;
  // Opens the preset menu under the preset button, whose bounds are `anchor`.
  virtual void open_preset_menu(Rect) {}
  virtual void open_preset_actions(Rect) {}
  virtual void set_ideal_note_mode() {}
  virtual void open_zaag_tools() {}
  virtual double master() const = 0;  // the Master parameter, normalised
  virtual void set_master(double norm) = 0;
  // The master pitch, normalised over -24..+24 semitones (0.5 is 0). Models without a synth keep
  // the default.
  virtual double master_pitch() const { return 0.5; }
  virtual void set_master_pitch(double) {}
  virtual double effective_pitch() const { return master_pitch(); }
  // The key tracking portamento time, normalised over 0..kMaxKeyGlideMs.
  virtual double key_glide() const { return 0.0; }
  virtual void set_key_glide(double) {}
  // The octave-3 note most like the master output, or -1 (see NoteGuess). The piano shows it.
  virtual int suggested_note() const { return -1; }
  virtual double suggested_confidence() const { return 0.0; }  // 0..1, how sure the guess is
  virtual bool key_mapped_pitch() const { return true; }
  virtual void set_key_mapped_pitch(bool) {}
  // Key tracking legato: the glide only between overlapping notes.
  virtual bool key_legato() const { return false; }
  virtual void set_key_legato(bool) {}
  virtual int pitch_algorithm() const { return 0; }
  virtual void set_pitch_algorithm(int) {}
  virtual float master_pitch_setting(int i) const { return kMasterSettingDefaults[i]; }
  virtual void set_master_pitch_setting(int, float) {}
  virtual void open_pitch_settings() {}
  virtual void close_pitch_settings() {}
  // The envelope override: while on, every envelope's position comes from this beat (0..4).
  virtual bool envelope_override() const { return false; }
  virtual void set_envelope_override(bool) {}
  virtual double envelope_override_beats() const { return 0.0; }
  virtual void set_envelope_override_beats(double) {}
  virtual bool envelope_override_restart() const { return false; }
  virtual void set_envelope_override_restart(bool) {}

  // The sample picker for a sampler's slot: a dialog listing the sample folder.
  virtual void open_sample_picker(int) {}
  virtual void close_sample_picker() {}
  virtual void sample_picker_changed() {}  // a folder opened or closed: lay the list out again
  // Looks at the sample folder again: new, changed and restored files.
  virtual void refresh_samples() {}
  // The file a reference names, read when first asked for.
  virtual const SamplePreview& sample_preview(const std::string&) {
    static const SamplePreview kNone;
    return kNone;
  }

  virtual const Patch& preset() const = 0;
  // Changes the editor's copy of the preset and tells the synth.
  virtual void send(const Edit& e) = 0;
  virtual int recording_macro() const { return -1; }
  virtual void record_macro(int) {}
  virtual void finish_macro(bool) {}
  // Plays one macro on the synth with no note while its play button is held; -1 stops it.
  virtual void set_macro_preview(int) {}

  // Opens the link inspector on everything one macro moves, near (x, y).
  virtual void open_macro_inspector(int /*macro*/, double /*x*/, double /*y*/) {}
  // Opens the link inspector on the links into these modulation targets, near (x, y).
  virtual bool open_link_inspector(const std::string& /*name*/, std::vector<int> /*targets*/, double /*x*/,
                                   double /*y*/) {
    return false;
  }

  virtual const LiveState* live() const = 0;  // null without a synth
  // Plays (on) or releases a note on the synth.
  virtual void play(int pitch, bool on, float velocity) = 0;
  virtual void drag_baked_key(int) {}
  // Opens an https address in the user's default web browser.
  virtual void open_url(const std::string&) {}
  virtual void open_about() {}
  // A/B: makes preset 0 (A) or 1 (B) the active one; ab_active() is which is active.
  virtual void select_ab(int) {}
  virtual int ab_active() const { return 0; }
  virtual void hover_special_assignment(int, Rect) {}
  virtual void edit_special_assignment(const SpecialAssignment&) {}
  virtual void remove_special_assignment(const SpecialAssignment&) {}
  virtual const SpectrumAnalyser& spectrum(int uid) const = 0;
  virtual double sample_rate() const = 0;

  // View settings that outlive a rebuild of the components (scroll positions, folded modules).
  virtual int& choice(const std::string& key) = 0;
  // Lays the page out again once the current event is done (a module was folded).
  virtual void relayout() = 0;

  virtual double now() const = 0;  // seconds
  virtual Size window() const = 0;
  virtual void open_menu(std::vector<MenuItem> items, std::string title, double x, double y) = 0;
  virtual bool menu_open() const = 0;
};

}  // namespace zaagbaker::ui
