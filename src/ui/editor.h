// ZAAGBAKER editor, without a window: the state shown, the component tree of the current page
// and the overlays above it, input routing and drawing. The plugin window, the PNG preview, the
// skin baker and the tests all use this class.
#pragma once

#include "rack/pitch_bake.h"
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "ui/link_inspector.h"
#include "ui/link_ui.h"
#include "ui/preset_browser.h"
#include "ui/preset_library.h"
#include "ui/panels.h"
#include "ui/rack_view.h"
#include "ui/note_guess.h"
#include "ui/spectrum.h"

namespace zaagbaker::ui {

// What the editor asks of its window.
class EditorHost {
 public:
  virtual ~EditorHost() = default;
  virtual void settings_changed(bool commit) = 0;  // false: preview a colour being dragged
  virtual void scale_chosen() = 0;
  virtual void resize_to(Size logical) = 0;  // the resize grip is being dragged
  virtual void resize_finished() = 0;
  virtual void open_url(const std::string&) {}   // in the user's web browser
  virtual void copy_text(const std::string&) {}  // to the clipboard
  virtual void drag_baked_key(int, std::shared_ptr<const dsp::BakeAudio>, int) {}
};

class Editor final : public EditorModel, private BrowserHost {
 public:
  explicit Editor(EditorContext ctx = {}, EditorHost* host = nullptr);
  ~Editor() override;

  // ---- State ----
  void set_size(Size logical);  // lays the page out again
  void set_preset(const PresetData& preset);  // without a synth: tools and tests
  void set_patch(const Patch& patch);
  // The standard layout is one page; only the classic one has the other.
  Page page() const override { return classic_ ? page_ : Page::Signal; }
  void show_page(Page page) override;
  ThemeEditor& theme() { return theme_; }
  bool settings_open() const { return settings_open_; }
  void set_settings_open(bool open);
  void set_can_resize(bool can) { can_resize_ = can; }  // the host lets us resize: show the grip
  void set_note(std::string note) { note_ = std::move(note); }  // under the settings
  bool resizing_by_grip() const { return grip_held_; }
  bool animating_menu() const { return menu_ != nullptr; }
  bool can_show_announcement() const {
    return !menu_ && !dialog_ && !popover_ && inspectors_.empty() && !browser_ && !special_assignment_popup_;
  }
  void show_announcement(std::string title, std::string markdown, std::vector<MenuItem> items,
                         std::map<std::string, Image> images = {});

  // Once per frame: follows the synth (preset, host values, spectrum), sends edits that are
  // waiting, and advances animations to `now` (seconds).
  void tick(double now);
  // Builds a page that is waiting and ends its slide at once, so that the components rest where
  // they are drawn (for the skin, which reads the layout).
  void finish_page_motion();

  // ---- Input, in logical pixels ----
  void press(double x, double y, MouseButton button, bool shift, bool ctrl, double now);
  void drag(double x, double y, bool shift, bool ctrl);
  void drag_baked_key(int pitch) override;
  void release(double x, double y, MouseButton button);
  void move(double x, double y);
  void leave();
  void wheel(double x, double y, double steps, bool shift, bool ctrl, double now);
  void wheel_across(double x, double y, double steps);  // a sideways wheel; positive: to the left
  // The Esc key: closes a menu, cancels the popover, or leaves link mode. False if none.
  bool escape();
  bool wants_escape() const {
    return browser_ || dialog_ || special_assignment_popup_ || macro_start_ || link_env_ >= 0 || popover_ ||
           !inspectors_.empty() || menu_open() || (captured_ && captured_->dragging());
  }
  // Any other key. False if nothing here takes it.
  bool key(const KeyEvent& e);
  // The preset browser or a typed link value has the keyboard.
  bool wants_text() const;
  bool editing_link() const;

  // ---- Picture ----
  // Draws the whole editor with the skin's theme. A skin baked for another size (during a
  // resize), or with no images (before the first bake), gives a draft: the same layout and
  // colours with plain panels, cheap enough to repeat for every step of a drag.
  //
  // live_only: the target already holds this picture except that the spectrum and the playheads
  // have moved; only their areas are repainted.
  void draw(Renderer& r, const Skin& skin, bool live_only = false);
  uint64_t signature() const;       // changes when anything but the moving parts does
  uint64_t live_signature() const;  // changes when the spectrum or a playhead does

  // ---- For the skin ----
  // The classic layout has its own header and waveshaper page, so its pictures are kept apart.
  static std::string page_key(Page page, bool classic = false) {
    return std::string(classic ? "classic/" : "static/") + (page == Page::Signal ? "signal" : "osc");
  }
  // Of the current page and the drawer: what is baked into the page's background (`scene`), and
  // the sprites needed, which include the panels that scroll.
  void collect(StaticScene& scene, SpriteNeeds& needs) const;
  void decorate(const Painter& p) const;  // what does not scroll
  Rect drawer_bounds() const;

  // ---- For tests and tools ----
  Component* find(const std::string& id);
  Component& root() { return *root_; }
  Component& drawer() { return *drawer_; }
  PopupMenu* menu() { return menu_.get(); }
  bool browser_open() const { return browser_ != nullptr && !browser_closing_; }
  BrowserModel* library() { return library_.get(); }  // null until the browser has been opened
  LinkPopover* popover() { return popover_.get(); }
  // The last inspector opened is the topmost one. Pinned inspectors stay when others open.
  LinkInspector* inspector() { return inspectors_.empty() ? nullptr : inspectors_.back().get(); }
  // Right click on a knob or slider that something moves: opens its link inspector. False if nothing does.
  bool open_inspector(double x, double y);
  void open_macro_inspector(int macro, double x, double y) override;
  bool open_link_inspector(const std::string& name, std::vector<int> targets, double x, double y) override;
  // What can be linked on this page, as drawn in link mode.
  std::vector<LinkTarget> link_targets() const;
  Rect grip_bounds() const { return {size_.w - 18.0, size_.h - 18.0, 18, 18}; }
  bool pointer_cursor() const {
    const Component* c = captured_ ? captured_ : hovered_;
    return grip_held_ || grip_hovered_ || (c && c->pointer_cursor(pointer_x_, pointer_y_));
  }

  // ---- EditorModel ----
  const Patch& preset() const override { return preset_; }
  void send(const Edit& e) override;
  int recording_macro() const override { return macro_recording_; }
  void record_macro(int slot) override;
  void finish_macro(bool commit) override;
  void set_macro_preview(int slot) override;
  const LiveState* live() const override { return ctx_.live; }
  void play(int pitch, bool on, float velocity) override;
  void open_url(const std::string& url) override { browser_open_url(url); }
  void select_ab(int slot) override;
  // Copies preset `from` over the other one, after the user confirms.
  void confirm_clone_ab(int from);
  void clone_ab(int from);
  int ab_active() const override { return ctx_.live ? ctx_.live->ab_active.load(std::memory_order_relaxed) : 0; }
  void hover_special_assignment(int note, Rect key) override;
  void edit_special_assignment(const SpecialAssignment& assignment) override;
  void remove_special_assignment(const SpecialAssignment& assignment) override;
  const SpectrumAnalyser& spectrum(int uid) const override {
    for (int i = 0; i < kMaxModules; ++i)
      if (spectrum_uids_[i] == uid && uid != 0) return spectra_[i];
    return empty_spectrum_;
  }
  double sample_rate() const override { return 48000.0; }
  int& choice(const std::string& key) override { return choices_[key]; }
  void relayout() override { rebuild_wanted_ = true; }
  double now() const override { return now_; }
  Size window() const override { return size_; }
  void open_menu(std::vector<MenuItem> items, std::string title, double x, double y) override;
  bool menu_open() const override { return menu_ && !menu_->closing(); }
  void open_confirmation(std::string message, std::string cancel, std::string confirm,
                         std::function<void()> on_confirm) override;
  bool classic() const override { return classic_; }
  void set_classic(bool on) override;
  void open_settings() override { set_settings_open(true); }
  int linking() const override { return link_env_; }
  void toggle_linking(int env) override;
  void step_preset(int by) override;
  void open_preset_menu(Rect anchor) override;
  void open_preset_actions(Rect anchor) override;
  void set_ideal_note_mode() override;
  void open_zaag_tools() override;
  void start_envelope_freezer();
  double freezer_beat() const;            // the wizard's duty cycle slider, in beats
  void set_freezer_beat(double beats);
  void start_pitch_baker();
  BakeBlock pitch_baker_draft() const;                          // the keys the wizard shows
  std::string set_pitch_baker_draft(const BakeBlock& block);  // "" if taken, else why not
  void close_zaag_tools(bool commit);
  double master() const override;
  void set_master(double norm) override;
  double master_pitch() const override;
  void set_master_pitch(double norm) override;
  double key_glide() const override;
  void set_key_glide(double norm) override;
  bool envelope_override() const override;
  void set_envelope_override(bool on) override;
  bool envelope_override_restart() const override;
  void set_envelope_override_restart(bool on) override;
  double envelope_override_beats() const override;
  void set_envelope_override_beats(double beats) override;
  double effective_pitch() const override;
  int suggested_note() const override { return note_guess_.note(); }
  double suggested_confidence() const override { return note_guess_.confidence(); }
  bool key_mapped_pitch() const override;
  void set_key_mapped_pitch(bool enabled) override;
  bool key_legato() const override;
  void set_key_legato(bool enabled) override;
  int pitch_algorithm() const override;
  void set_pitch_algorithm(int algorithm) override;
  float master_pitch_setting(int i) const override;
  void set_master_pitch_setting(int i, float value) override;
  void open_pitch_settings() override;
  void close_pitch_settings() override;
  void open_sample_picker(int slot) override;
  void close_sample_picker() override { dialog_close_requested_ = true; }
  void sample_picker_changed() override { dialog_rebuild_requested_ = true; }
  void refresh_samples() override;
  const SamplePreview& sample_preview(const std::string& reference) override;

 private:
  void rebuild();
  void sync_preset();
  void load_samples();  // asks the synth to read the files the patch names
  void show_dialog(std::unique_ptr<Component> dialog);
  void drop_dialog();
  void follow_dialog();  // closes or rebuilds it, once the event that asked is done
  std::map<std::string, SamplePreview> previews_;
  void pull_host_values();
  void pull_override_values();
  uint64_t path_shape() const;  // changes when the page needs other components
  void follow_path();           // rebuilds if it does
  void flush_edits();
  void report_rack_latency_if_ready();
  Component* overlay_root() const;  // the drawer if it is open, else the page
  Component* hover_target(double x, double y) const;
  void set_hovered(Component* c, double x, double y);
  void drop_input();  // forgets what is held or hovered (the components are about to change)
  void drop_special_assignment_popup();
  bool over_special_assignment_zone(double x, double y) const;
  void show_envelope_freezer(int note = -1);
  void show_pitch_baker();
  void paint_grip(const Painter& p) const;
  void paint_tree(Component& c, const Painter& p, const Rect* viewport);
  std::vector<MenuItem> folded_targets(double x, double y);
  void paint_linking(const Painter& p);
  const LinkTarget* target_at(const std::vector<LinkTarget>& targets, double x, double y) const;
  void make_link_bar();
  void place_link_bar(double x, double y);  // keeps the bar inside the window
  Point link_bar_at_{200, 46};              // its top-left, as the user left it
  void open_popover(LinkChoice choice, int selected, double x, double y);
  void edit_link(int target, double x, double y);  // from the bar
  void open_more(double x, double y);
  void finish_popover();  // takes down a popover that is done
  LinkInspector* inspector_at(double x, double y) const;  // the topmost one under the pointer
  void raise_inspector(LinkInspector* inspector);
  void close_inspector();             // all of them
  void close_unpinned_inspectors();   // the ones a click away takes down
  void close_top_inspector();
  void close_popover();   // keeps its changes
  void stop_linking();
  void release_pointers(Component& going);  // forgets pointers into a tree about to go
  // The preset browser and what it asks of the editor.
  const Patch& browser_patch() const override { return preset_; }
  int browser_base() const override;
  std::filesystem::path browser_file() const override { return library_path_; }
  void browser_load_file(const std::filesystem::path& file) override;
  void browser_load_patch(const Patch& patch, int base) override;
  bool browser_save(bool as_new) override;
  std::string browser_local_name_error(const std::string& name, bool rename) const override;
  bool browser_save_local_named(const std::string& name, bool rename, std::string* why) override;
  float browser_host_bpm() const override { return ctx_.live ? ctx_.live->host_bpm.load(std::memory_order_relaxed) : 0.0f; }
  void browser_set_bpm(int bpm) override { send(Edit::of(EditKind::RecommendedBpm, 0, 0, static_cast<float>(bpm))); }
  void browser_confirm(const std::string& message, const std::string& yes, std::function<void()> act) override;
  void browser_close() override;
  void browser_open_url(const std::string& url) override;
  void browser_copy(const std::string& text) override;
  PreviewPlayer* browser_preview() override;
  void browser_sound_preview(int note, int bpm) override;
  void follow_browser();  // builds it again once it has changed
  void build_browser();
  void drop_browser();
  double browser_opacity() const;
  void apply_loaded(const Patch& patch, int base, const std::filesystem::path& file);
  void load_preset_file(const std::filesystem::path& path);
  void open_about() override;
  void open_notice(std::string title, std::string message);  // a message to be dismissed
  // Work that must wait until the menu that asked for it is off the stack (it cannot be replaced
  // inside its own action). Done at the next tick.
  void defer(std::function<void()> work) { deferred_.push_back(std::move(work)); }
  std::vector<std::function<void()>> deferred_;
  // The library file the current patch was loaded from or saved to (empty if none), and a load
  // on its way to the synth (it becomes the current file once the synth has it).
  std::filesystem::path library_path_, pending_path_;
  bool save_preset_to(const std::filesystem::path& file);  // writes, and makes it the current file
  void save_local_preview(const std::filesystem::path& file, const Patch& patch, int base);
  bool save_as_new();
  void remember_baseline(const Patch& patch);

  EditorContext ctx_;
  std::unique_ptr<Patch> baseline_;
  unsigned latency_generation_ = 0;
  int pending_rack_latency_ = -1;
  EditorHost* host_;

  Patch preset_;
  bool capturing_ideal_note_ = false;
  std::unique_ptr<Patch> macro_start_;
  int macro_recording_ = -1;
  int preset_index_ = -1;
  unsigned blob_generation_ = 0;
  double master_ = 0.8;
  double master_pitch_ = 0.5;
  double key_glide_ = 0.0;
  bool envelope_override_ = false;
  bool envelope_override_restart_ = false;
  double envelope_override_beats_ = 0.0;
  bool key_mapped_pitch_ = true;
  bool key_legato_ = false;
  int pitch_algorithm_ = 0;
  float pitch_settings_[kMasterPitchSettings] = {40.0f, 1.0f, 0.0f, 0.0f};
  Page page_ = kHasOscillatorPage ? Page::Oscillators : Page::Signal;
  bool classic_ = false;
  std::map<std::string, int> choices_;
  std::map<int, Rect> pending_module_positions_;
  Size size_;
  bool settings_open_ = false, can_resize_ = false;
  std::string note_;
  ThemeEditor theme_;
  std::unique_ptr<SpectrumAnalyser[]> spectra_ = std::make_unique<SpectrumAnalyser[]>(kMaxModules);
  std::array<int, kMaxModules> spectrum_uids_{};
  SpectrumAnalyser empty_spectrum_;
  NoteGuess note_guess_;
  double next_guess_ = 0.0;  // when the note guess is next updated (about four times a second)
  std::vector<Edit> waiting_;  // edits the queue had no room for
  uint64_t built_shape_ = 0;
  ScrollView* wheeled_ = nullptr;  // the view the wheel last scrolled
  double wheeled_at_ = -10.0;

  std::unique_ptr<Component> root_;
  std::unique_ptr<Component> special_assignment_popup_;
  Rect special_assignment_key_{};
  int special_assignment_note_ = -1;
  std::unique_ptr<BrowserModel> library_;
  std::unique_ptr<PresetBrowser> browser_;
  bool browser_closing_ = false;
  double browser_fade_started_ = 0.0, browser_fade_from_ = 0.0;
  std::unique_ptr<SettingsDrawer> drawer_;
  std::unique_ptr<PopupMenu> menu_;
  std::unique_ptr<Component> dialog_;
  bool dialog_rebuild_requested_ = false;
  bool dialog_close_requested_ = false;
  bool rebuild_wanted_ = false, menu_opened_ = false;

  Component* captured_ = nullptr;  // gets the drags and the release
  MouseButton captured_button_ = MouseButton::Left;
  Component* hovered_ = nullptr;
  bool grip_hovered_ = false, grip_held_ = false;
  int link_env_ = -1;
  std::unique_ptr<LinkBar> bar_;
  std::unique_ptr<LinkPopover> popover_;
  std::vector<std::unique_ptr<LinkInspector>> inspectors_;  // in drawing order: the back is on top
  double pointer_x_ = -100, pointer_y_ = -100;
  double grip_dx_ = 0, grip_dy_ = 0;
  double now_ = 0.0, last_click_time_ = -10.0, last_click_x_ = 0, last_click_y_ = 0;
  struct PageMotion { Component* component = nullptr; Rect from, to; };
  std::vector<PageMotion> page_motions_;
  double page_motion_started_ = 0.0;
  bool page_motion_active_ = false;
  bool page_motion_requested_ = false;
  double page_motion_direction_ = 1.0;
};

}  // namespace zaagbaker::ui
