// What the preset browser shows and does: the installed presets as their folder tree, the
// community lists, previews, the account forms and keyboard navigation. The components
// (preset_browser.h) draw it; this outlives them, so the browser reopens where it was.
#pragma once

#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include "community/community.h"
#include "rack/patch.h"
#include "ui/preset_library.h"
#include "ui/preview_cache.h"
#include "ui/modal.h"
#include "ui/preview_player.h"
#include "ui/text_input.h"

namespace zaagbaker::ui {

// What the browser needs from the editor.
class BrowserHost {
 public:
  virtual ~BrowserHost() = default;
  virtual const Patch& browser_patch() const = 0;
  virtual int browser_base() const = 0;  // the factory preset the patch comes from
  virtual std::filesystem::path browser_file() const = 0;  // its library file, or empty
  virtual void browser_load_file(const std::filesystem::path& file) = 0;
  virtual void browser_load_patch(const Patch& patch, int base) = 0;
  virtual bool browser_save(bool as_new) = 0;
  virtual std::string browser_local_name_error(const std::string&, bool) const { return "Unavailable."; }
  virtual bool browser_save_local_named(const std::string&, bool, std::string*) { return false; }
  virtual float browser_host_bpm() const = 0;  // the host's tempo, or 0 when it gives none
  virtual void browser_set_bpm(int bpm) = 0;   // the patch's recommended tempo; 0 clears it
  virtual void browser_confirm(const std::string& message, const std::string& yes, std::function<void()> act) = 0;
  virtual void browser_close() = 0;
  virtual void browser_open_url(const std::string& url) = 0;
  virtual void browser_copy(const std::string& text) = 0;
  virtual PreviewPlayer* browser_preview() = 0;  // null without a synth
  // Plays the preset's sound once, through the synth, at a note and tempo (the library's preview).
  virtual void browser_sound_preview(int note, int bpm) { (void)note; (void)bpm; }
};

enum class Form : uint8_t { Closed, SignIn, Register, Account, ChangePassword, DeleteAccount, Share, Edit, Report,
                            Save, Move, ShareCopy, NewFolder, LocalDuplicate, LocalRename, LocalNewFolder };

// A preset of the installed library as shown.
struct LocalEntry {
  std::string name, folder, author;  // `folder`: relative to the library, when it is not the one shown
  std::filesystem::path path;
  int ideal_note = -1;
};

// One thing the main area can select: a folder, an installed preset, or a community preset.
struct BrowserEntry {
  enum class Kind : uint8_t { Folder, File, Community };
  Kind kind = Kind::File;
  std::string name;
  std::filesystem::path path;
  long long id = 0;
  bool operator==(const BrowserEntry& o) const { return kind == o.kind && path == o.path && id == o.id; }
};

// A row of the folder tree.
struct TreeRow {
  std::string name;
  std::filesystem::path path;
  int depth = 0, presets = 0;
  bool folders = false, open = false;
};

class BrowserModel {
 public:
  static constexpr int kFeeds = 5;
  static const char* feed_name(community::Feed feed);

  BrowserModel(BrowserHost& host, std::shared_ptr<community::Transport> transport, std::string service,
               std::filesystem::path settings);

  void open();    // looks at the library and the sign-in again
  void closed();  // stops the preview, drops forms
  void tick(double now);
  // Changes whenever the components have to be built again.
  unsigned revision() const { return revision_ + community_.revision(); }
  void touch() { ++revision_; }
  double now() const { return now_; }
  community::Community& community() { return community_; }
  BrowserHost& host() { return host_; }

  // ---- Where one is ----
  bool in_community() const { return in_community_; }
  community::Feed feed() const { return feed_; }
  void show_feed(community::Feed feed);
  const std::filesystem::path& folder() const { return folder_; }
  void show_folder(const std::filesystem::path& folder);
  void toggle_folder(const std::filesystem::path& folder);
  bool in_user_presets() const;
  void new_local_folder();
  std::vector<TreeRow> tree() const;
  const std::string& tag() const { return tag_; }
  const std::string& creator() const { return creator_; }
  void set_tag(const std::string& tag);
  void show_creator(const std::string& creator);
  // The library's folder looked at (empty: all of it).
  const std::string& library_folder() const { return library_folder_; }
  void set_library_folder(const std::string& folder);

  // ---- The main area ----
  // The folders and presets of the folder shown; with a search, every match inside it.
  std::vector<LocalEntry> local_files() const;
  std::vector<const PresetFolder*> local_folders() const;
  std::vector<BrowserEntry> entries() const;  // in the order shown
  bool has_selection() const { return has_selection_; }
  const BrowserEntry& selection() const { return selection_; }
  bool selected(const BrowserEntry& e) const { return has_selection_ && selection_ == e; }
  void select(const BrowserEntry& e);
  void activate(const BrowserEntry& e);  // opens a folder or loads a preset
  const community::Card* selected_card() const;
  void clear_selection();
  // Set when the selection has moved and the view should bring it into sight; takes it.
  bool take_reveal() { return std::exchange(reveal_, false); }
  void set_columns(int n) { columns_ = n < 1 ? 1 : n; }

  // ---- Presets ----
  void load(long long id);  // a community preset into the synth
  void step_preset(int by);
  bool revert_current();
  std::string local_name_error() const;
  void save_locally(long long id);
  void toggle_preview(long long id);
  // A play button is held: the preview plays until stop_preview (the button is let go).
  void hold_preview(long long id);                      // a community preset
  void hold_preview_file(const std::filesystem::path& preset);  // an installed one, with its Name.mp3 beside it
  void stop_preview();
  // Plays the preset's sound once through the synth: its ideal note (F3 without one) at its tempo
  // (150 BPM without one).
  void play_share_preview();
  long long playing() const { return playing_; }
  const std::filesystem::path& playing_file() const { return playing_file_; }
  // The picture of an installed preset's preview; empty if it has none.
  const std::vector<uint8_t>& local_shape(const std::filesystem::path& preset);
  static std::filesystem::path preview_file_of(const std::filesystem::path& preset);
  const PreviewCache& cache() const { return cache_; }
  long long fetching() const { return fetching_; }  // a preview on its way
  float progress() const;
  void like(long long id);
  void favorite(long long id);
  void report(long long id);  // the report form, after signing in if need be
  void save(bool as_new);     // writes the current patch into the library
  void open_web(long long id);
  void copy_link(long long id);
  void change(long long id, const std::string& action);
  void remove(long long id);  // asks first

  // ---- Forms ----
  Form form() const { return form_; }
  // The form on screen: the open one, or the one still fading out.
  Form shown_form() const { return form_ != Form::Closed ? form_ : leaving_; }
  bool form_leaving() const { return form_ == Form::Closed && leaving_ != Form::Closed; }
  const ModalClock& form_clock() const { return form_clock_; }
  double form_fade() const { return modal_fade(form_clock_, now_); }
  void open_form(Form form, long long target = 0);
  void close_form();
  void clear_form_fields();
  void submit();
  void share();    // the share form, after signing in if need be
  void save_online();                // the form that keeps the patch in the private library
  void move_to_folder(long long id); // the form that moves a library preset to a folder
  void share_copy(long long id);     // the form that shares a copy of a library preset
  void new_folder();                 // the form that makes an empty library folder
  void delete_folder();              // removes the folder shown (asks first); its presets are kept
  static constexpr int kDefaultBpm = 150;  // what a preview plays at when no tempo is set
  static constexpr int kPreviewNote = 53;  // F3: what a preview plays when the preset has no ideal note
  void step_bpm(int by);                   // the recommended tempo of the patch, in the share form
  void account();  // the account menu, or the sign-in form
  TextInput& input(int i) { return inputs_[i]; }
  int fields() const;
  const std::string& form_error() const { return form_error_; }
  const std::string& form_notice() const { return form_notice_; }
  bool busy() const { return busy_; }
  bool report_creator() const { return report_creator_; }
  void set_report_creator(bool on) {
    report_creator_ = on;
    touch();
  }
  // Why the current patch cannot be shared, or empty.
  std::string share_problem() const;

  // ---- Typing ----
  TextInput& search() { return search_; }
  // The field being typed into: "search", "field.0" ..., or empty.
  const std::string& focus() const { return focus_; }
  void focus_on(const std::string& field);
  bool sidebar_focus() const { return sidebar_focus_; }
  bool key(const KeyEvent& e);
  bool escape();  // false: nothing left to close but the browser
  void apply_search();

  // ---- View settings ----
  bool list_view() const { return list_view_; }
  void toggle_view();
  bool motion() const { return motion_; }
  void toggle_motion();

  void toast(const std::string& message);
  const std::string& toast_text() const { return toast_; }

 private:
  community::Query query() const;
  const PresetFolder* folder_node() const;
  int ideal_note_of(const std::filesystem::path& file) const;
  void rescan();
  void sidebar_key(const KeyEvent& e);
  void move_selection(int by);
  bool need_account(std::function<void()> then);
  void with_file(long long id, std::function<void(const community::Card&, const std::string&)> use);
  void load_settings();
  void save_settings() const;
  void done(const std::string& error, const std::string& success);

  BrowserHost& host_;
  community::Community community_;
  std::filesystem::path settings_;
  bool in_community_ = false;
  community::Feed feed_ = community::Feed::Trending;
  std::filesystem::path folder_;  // empty: the library's root
  std::set<std::filesystem::path> open_folders_;
  PresetFolder library_;
  struct Seen {
    std::filesystem::file_time_type modified;
    int ideal_note;
    std::string author;
  };
  mutable std::map<std::filesystem::path, Seen> notes_;
  std::string tag_, creator_, applied_search_, library_folder_;
  TextInput search_;
  std::string focus_;
  bool sidebar_focus_ = false;
  bool has_selection_ = false, reveal_ = false;
  BrowserEntry selection_;
  int columns_ = 1;
  bool list_view_ = false, motion_ = true;

  Form form_ = Form::Closed;
  long long form_target_ = 0;
  // Backspace after a tag's separator removes that whole tag. False when it does not apply.
  bool backspace_tag();
  // Puts a copy or cut onto the clipboard.
  void copy_out(TextInput& in);
  TextInput inputs_[3];
  std::string form_error_, form_notice_;
  bool busy_ = false, report_creator_ = false;
  unsigned form_serial_ = 0;
  std::function<void()> after_sign_in_;
  Form leaving_ = Form::Closed;  // the form that is fading out, after close_form
  ModalClock form_clock_;

  static constexpr int kShapesPerTick = 6;
  void start_clip(std::shared_ptr<const dsp::SampleWav> clip, long long id, const std::filesystem::path& file);

  long long playing_ = 0, fetching_ = 0, loading_ = 0;
  long long loaded_community_ = 0;
  std::unique_ptr<Patch> loaded_community_patch_;
  int loaded_community_base_ = 0;
  int pending_step_ = 0;
  std::filesystem::path playing_file_;  // an installed preset being previewed
  double playing_since_ = 0.0;
  bool warned_silent_ = false;
  PreviewCache cache_;
  int shape_budget_ = kShapesPerTick;
  bool shapes_pending_ = false;
  std::map<std::filesystem::path, std::vector<uint8_t>> shapes_;
  std::map<std::filesystem::path, std::shared_ptr<const dsp::SampleWav>> file_clips_;
  std::map<long long, std::shared_ptr<const dsp::SampleWav>> clips_;
  std::map<long long, std::string> files_;

  std::string toast_;
  double toast_until_ = 0.0, search_due_ = 0.0, now_ = 0.0;
  unsigned revision_ = 1;
};

}  // namespace zaagbaker::ui
