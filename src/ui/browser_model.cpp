#include "ui/browser_model.h"

#include <algorithm>
#include <cctype>
#include <sstream>
#include <system_error>
#include <utility>

#include "rack/fxp.h"
#include "ui/preview_audio.h"
#include "ui/storage.h"

namespace zaagbaker::ui {
namespace fs = std::filesystem;
using community::Card;
using community::Feed;

namespace {

constexpr std::size_t kClipsKept = 12, kFilesKept = 32;

std::string lower(std::string s) {
  std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return s;
}

std::string utf8_name(const fs::path& p) {
  const auto s = p.u8string();
  return {s.begin(), s.end()};
}

// A downloaded preset as it is loaded or saved: named as shared, and naming no files of this
// computer.
std::optional<fxp::Decoded> decode_download(const std::string& bytes, const std::string& title,
                                             const std::string& creator) {
  auto decoded = fxp::decode(std::vector<uint8_t>(bytes.begin(), bytes.end()));
  if (!decoded) return decoded;
  for (Oscillator& o : decoded->patch.osc)
    if (o.kind == OscKind::Sampler) std::fill(std::begin(o.sampler.path), std::end(o.sampler.path), '\0');
  decoded->patch.name = fxp::detail::stable_name(title);
  decoded->patch.author = fxp::detail::stable_name(creator);
  return decoded;
}

std::string trimmed(const std::string& text) {
  const auto first = text.find_first_not_of(' ');
  return first == std::string::npos ? std::string() : text.substr(first, text.find_last_not_of(' ') - first + 1);
}

std::vector<std::string> split_tags(const std::string& text) {
  std::vector<std::string> out;
  std::string word;
  for (const char c : text + " ") {
    if (c == ' ' || c == ',' || c == '#') {
      if (!word.empty() && std::find(out.begin(), out.end(), word) == out.end()) out.push_back(word);
      word.clear();
    } else {
      word += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
  }
  return out;
}

bool valid_username(const std::string& s) {
  return s.size() >= 3 && s.size() <= 32 &&
         std::all_of(s.begin(), s.end(), [](unsigned char c) { return std::isalnum(c) || c == '_'; });
}

void count_presets(const PresetFolder& folder, int& n) {
  n += static_cast<int>(folder.files.size());
  for (const PresetFolder& sub : folder.folders) count_presets(sub, n);
}

const PresetFolder* find_folder(const PresetFolder& in, const fs::path& path) {
  if (in.path == path) return &in;
  for (const PresetFolder& sub : in.folders)
    if (const PresetFolder* f = find_folder(sub, path)) return f;
  return nullptr;
}

}  // namespace

const char* BrowserModel::feed_name(Feed feed) {
  switch (feed) {
    case Feed::Trending: return "TRENDING";
    case Feed::New: return "NEW";
    case Feed::Top: return "TOP";
    case Feed::Favorites: return "FAVORITES";
    case Feed::Library: return "MY LIBRARY";
    default: return "MY PRESETS";
  }
}

BrowserModel::BrowserModel(BrowserHost& host, std::shared_ptr<community::Transport> transport, std::string service,
                           fs::path settings)
    : host_(host),
      community_(std::move(transport), std::move(service),
                 UserPaths::under_config(settings, UserLocation::CommunitySession)),
      settings_(std::move(settings)),
      cache_(settings_.empty() ? PreviewCache() : PreviewCache(UserPaths::under_config(settings_, UserLocation::Previews))) {
  search_.limit = 60;
  load_settings();
}

void BrowserModel::load_settings() {
  std::vector<uint8_t> bytes;
  if (settings_.empty() || !read_file(UserPaths::under_config(settings_, UserLocation::BrowserSettings), &bytes, 256)) return;
  const std::string text(bytes.begin(), bytes.end());
  list_view_ = text.find("list=1") != std::string::npos;
  motion_ = text.find("motion=0") == std::string::npos;
}

void BrowserModel::save_settings() const {
  if (settings_.empty()) return;
  const std::string text = std::string("list=") + (list_view_ ? "1" : "0") + "\nmotion=" + (motion_ ? "1" : "0") + "\n";
  write_file_atomic(UserPaths::under_config(settings_, UserLocation::BrowserSettings), text.data(), text.size());
}

void BrowserModel::toggle_view() {
  list_view_ = !list_view_;
  reveal_ = true;
  save_settings();
  touch();
}

void BrowserModel::toggle_motion() {
  motion_ = !motion_;
  save_settings();
  touch();
}

void BrowserModel::rescan() {
  const fs::path user = user_presets_dir();
  if (!user.empty()) { std::error_code ec; fs::create_directories(user, ec); }
  library_ = scan_presets(presets_dir());
  shapes_.clear();  // a preview file may have changed; the disk cache keeps this cheap
  file_clips_.clear();
  if (!folder_.empty() && !find_folder(library_, folder_)) folder_.clear();
  touch();
}

void BrowserModel::open() {
  rescan();
  community_.reload_session();
  focus_.clear();
  sidebar_focus_ = false;
  // The preset in use is selected and shown in its folder.
  const fs::path current = host_.browser_file();
  if (!in_community_ && !current.empty() && find_folder(library_, current.parent_path())) {
    folder_ = current.parent_path() == library_.path ? fs::path() : current.parent_path();
    for (fs::path p = folder_; !p.empty() && p != library_.path && p != p.parent_path(); p = p.parent_path())
      open_folders_.insert(p);
    selection_ = {BrowserEntry::Kind::File, utf8_name(current.stem()), current, 0};
    has_selection_ = reveal_ = true;
  }
  if (in_community_) community_.refresh();
  touch();
}

void BrowserModel::closed() {
  stop_preview();
  close_form();
  clear_form_fields();  // the browser is going: no password stays behind it
  focus_.clear();
}

void BrowserModel::tick(double now) {
  now_ = now;
  if (form_leaving() && now_ - form_clock_.closed >= kModalCloseSeconds) {
    clear_form_fields();
    leaving_ = Form::Closed;
    touch();
  }
  community_.poll(now);
  if (pending_step_ && !community_.list().loading) {
    const int step = std::exchange(pending_step_, 0);
    if (community_.list().error.empty()) step_preset(step);
  }
  if (!toast_.empty() && now_ >= toast_until_) {
    toast_.clear();
    touch();
  }
  if (search_due_ > 0 && now_ >= search_due_) apply_search();
  // A session that ended while a signed-in form was open.
  if ((form_ == Form::Account || form_ == Form::ChangePassword || form_ == Form::DeleteAccount) && !community_.signed_in())
    close_form();
  // Previews of the library are measured a few per tick; the cards are built again when more are ready.
  shape_budget_ = kShapesPerTick;
  if (std::exchange(shapes_pending_, false)) touch();
  if (playing_ || !playing_file_.empty()) {
    PreviewPlayer* player = host_.browser_preview();
    if (!player || !player->active()) {
      playing_ = 0;
      playing_file_.clear();
      touch();
    } else if (!warned_silent_ && !player->heard() && now_ - playing_since_ > 1.2) {
      warned_silent_ = true;
      toast("To hear previews, the host's audio engine must be running.");
    }
  }
}

void BrowserModel::toast(const std::string& message) {
  toast_ = message;
  toast_until_ = now_ + 4.5;
  touch();
}

void BrowserModel::done(const std::string& error, const std::string& success) {
  if (!error.empty()) toast(error);
  else if (!success.empty()) toast(success);
  touch();
}

// ---- Where one is ----

community::Query BrowserModel::query() const {
  return {feed_, applied_search_, tag_, creator_, feed_ == Feed::Library ? library_folder_ : std::string()};
}

void BrowserModel::show_feed(Feed feed) {
  pending_step_ = 0;
  loading_ = 0;
  const bool need = !community_.signed_in() && feed != Feed::Trending && feed != Feed::Top;
  in_community_ = true;
  feed_ = feed;
  creator_.clear();
  tag_.clear();
  library_folder_.clear();
  clear_selection();
  applied_search_ = search_.text;
  community_.show(query());
  if (need) {
    after_sign_in_ = [this, feed] { show_feed(feed); };
    open_form(Form::SignIn);
    form_notice_ = "Sign in to browse and download community presets.";
  }
  touch();
}

void BrowserModel::show_folder(const fs::path& folder) {
  pending_step_ = 0;
  loading_ = 0;
  in_community_ = false;
  folder_ = folder == library_.path ? fs::path() : folder;
  clear_selection();
  stop_preview();
  rescan();
}

void BrowserModel::toggle_folder(const fs::path& folder) {
  if (!open_folders_.erase(folder)) open_folders_.insert(folder);
  touch();
}

std::vector<TreeRow> BrowserModel::tree() const {
  std::vector<TreeRow> rows;
  const PresetFolder* user = find_folder(library_, user_presets_dir());
  int total = 0;
  count_presets(library_, total);
  int user_total = 0;
  if (user) count_presets(*user, user_total);
  total -= user_total;
  rows.push_back({"All Installed", library_.path, 0, total, false, true});
  std::function<void(const PresetFolder&, int, bool)> add = [&](const PresetFolder& folder, int depth, bool installed) {
    for (const PresetFolder& sub : folder.folders) {
      if (installed && sub.path == user_presets_dir()) continue;
      int n = 0;
      count_presets(sub, n);
      const bool open = open_folders_.count(sub.path) != 0;
      rows.push_back({sub.name, sub.path, depth, n, !sub.folders.empty(), open});
      if (open) add(sub, depth + 1, false);
    }
  };
  add(library_, 1, true);
  const fs::path user_path = user_presets_dir();
  if (!user_path.empty()) {
    const bool open = open_folders_.count(user_path) != 0;
    rows.push_back({"User Presets", user_path, 0, user_total, user && !user->folders.empty(), open});
    if (open && user) add(*user, 1, false);
  }
  return rows;
}

bool BrowserModel::in_user_presets() const {
  return !in_community_ && is_user_preset_folder(folder_);
}

void BrowserModel::new_local_folder() {
  if (in_user_presets()) open_form(Form::LocalNewFolder);
}

void BrowserModel::set_tag(const std::string& tag) {
  tag_ = tag_ == tag ? std::string() : tag;
  clear_selection();
  community_.show(query());
  touch();
}

void BrowserModel::show_creator(const std::string& creator) {
  pending_step_ = 0;
  loading_ = 0;
  in_community_ = true;
  feed_ = Feed::New;
  creator_ = creator;
  tag_.clear();
  search_.clear();
  applied_search_.clear();
  clear_selection();
  community_.show(query());
  touch();
}

void BrowserModel::set_library_folder(const std::string& folder) {
  library_folder_ = library_folder_ == folder ? std::string() : folder;
  clear_selection();
  community_.show(query());
  touch();
}

void BrowserModel::apply_search() {
  search_due_ = 0;
  applied_search_ = search_.text;
  if (in_community_) {
    const auto before = community_.query();
    if (!(before == query())) {
      clear_selection();
      community_.show(query());
    }
  }
  touch();
}

// ---- The main area ----

const PresetFolder* BrowserModel::folder_node() const {
  if (folder_.empty()) return &library_;
  const PresetFolder* f = find_folder(library_, folder_);
  return f ? f : &library_;
}

int BrowserModel::ideal_note_of(const fs::path& file) const {
  std::error_code ec;
  const auto modified = fs::last_write_time(file, ec);
  if (ec) return -1;
  const auto known = notes_.find(file);
  if (known != notes_.end() && known->second.modified == modified) return known->second.ideal_note;
  const std::optional<Patch> patch = read_preset(file);
  const int note = patch ? patch->ideal_note : -1;
  notes_[file] = {modified, note, patch && patch->author ? patch->author : ""};
  return note;
}

std::vector<const PresetFolder*> BrowserModel::local_folders() const {
  std::vector<const PresetFolder*> out;
  if (!search_.text.empty()) return out;
  for (const PresetFolder& sub : folder_node()->folders)
    if (!folder_.empty() || sub.path != user_presets_dir()) out.push_back(&sub);
  return out;
}

std::vector<LocalEntry> BrowserModel::local_files() const {
  std::vector<LocalEntry> out;
  const PresetFolder* shown = folder_node();
  const std::string wanted = lower(search_.text);
  std::function<void(const PresetFolder&, const std::string&)> add = [&](const PresetFolder& folder,
                                                                        const std::string& where) {
    for (const PresetFile& file : folder.files) {
      if (!wanted.empty() && lower(file.name).find(wanted) == std::string::npos) continue;
      const int note = ideal_note_of(file.path);
      const auto seen = notes_.find(file.path);
      out.push_back({file.name, where, seen == notes_.end() ? std::string() : seen->second.author, file.path, note});
    }
    if (!wanted.empty())
      for (const PresetFolder& sub : folder.folders) {
        if (folder_.empty() && sub.path == user_presets_dir()) continue;
        add(sub, where.empty() ? sub.name : where + " / " + sub.name);
      }
  };
  add(*shown, {});
  return out;
}

std::vector<BrowserEntry> BrowserModel::entries() const {
  std::vector<BrowserEntry> out;
  if (in_community_) {
    for (const Card& c : const_cast<BrowserModel*>(this)->community_.list().items)
      out.push_back({BrowserEntry::Kind::Community, c.title, {}, c.id});
  } else {
    for (const PresetFolder* f : local_folders()) out.push_back({BrowserEntry::Kind::Folder, f->name, f->path, 0});
    for (const LocalEntry& f : local_files()) out.push_back({BrowserEntry::Kind::File, f.name, f.path, 0});
  }
  return out;
}

void BrowserModel::select(const BrowserEntry& e) {
  selection_ = e;
  has_selection_ = true;
  sidebar_focus_ = false;
  focus_.clear();
  touch();
}

void BrowserModel::clear_selection() {
  has_selection_ = false;
  touch();
}

const Card* BrowserModel::selected_card() const {
  if (!in_community_ || !has_selection_ || selection_.kind != BrowserEntry::Kind::Community) return nullptr;
  return const_cast<BrowserModel*>(this)->community_.find(selection_.id);
}

void BrowserModel::activate(const BrowserEntry& e) {
  switch (e.kind) {
    case BrowserEntry::Kind::Folder:
      open_folders_.insert(e.path.parent_path());
      show_folder(e.path);
      break;
    case BrowserEntry::Kind::File:
      select(e);
      loaded_community_ = 0;
      loading_ = 0;
      host_.browser_load_file(e.path);
      break;
    case BrowserEntry::Kind::Community:
      select(e);
      load(e.id);
      break;
  }
}

void BrowserModel::move_selection(int by) {
  const std::vector<BrowserEntry> all = entries();
  if (all.empty()) return;
  int at = -1;
  for (std::size_t i = 0; i < all.size(); ++i)
    if (selected(all[i])) at = static_cast<int>(i);
  at = at < 0 ? 0 : std::clamp(at + by, 0, static_cast<int>(all.size()) - 1);
  select(all[static_cast<std::size_t>(at)]);
  reveal_ = true;
  if (in_community_ && at >= static_cast<int>(all.size()) - 1) community_.load_more();
}

// ---- Presets ----

void BrowserModel::step_preset(int by) {
  if (!by) return;
  if (!in_community_) rescan();
  std::vector<BrowserEntry> items;
  if (in_community_) {
    for (const BrowserEntry& e : entries())
      if (e.kind != BrowserEntry::Kind::Folder) items.push_back(e);
  } else {
    const bool user = in_user_presets();
    const PresetFolder* root = user ? find_folder(library_, user_presets_dir()) : &library_;
    std::function<void(const PresetFolder&)> collect = [&](const PresetFolder& folder) {
      for (const PresetFile& file : folder.files)
        items.push_back({BrowserEntry::Kind::File, file.name, file.path, 0});
      for (const PresetFolder& child : folder.folders) {
        if (!user && child.path == user_presets_dir()) continue;
        collect(child);
      }
    };
    if (root) collect(*root);
  }
  int at = -1;
  for (std::size_t i = 0; i < items.size(); ++i) {
    if ((items[i].kind == BrowserEntry::Kind::File && items[i].path == host_.browser_file()) ||
        (items[i].kind == BrowserEntry::Kind::Community && items[i].id == loaded_community_))
      at = static_cast<int>(i);
  }
  if (in_community_ && community_.list().more &&
      ((by > 0 && at == static_cast<int>(items.size()) - 1) || (by < 0 && at <= 0))) {
    pending_step_ = by;
    community_.load_more();
    return;
  }
  if (items.empty()) return;
  const int count = static_cast<int>(items.size());
  const int next = at < 0 ? (by > 0 ? 0 : count - 1) : (at + (by > 0 ? 1 : count - 1)) % count;
  if (!in_community_) show_folder(items[static_cast<std::size_t>(next)].path.parent_path());
  activate(items[static_cast<std::size_t>(next)]);
}

bool BrowserModel::revert_current() {
  if (!host_.browser_file().empty()) { host_.browser_load_file(host_.browser_file()); return true; }
  if (loaded_community_ && loaded_community_patch_) {
    host_.browser_load_patch(*loaded_community_patch_, loaded_community_base_);
    return true;
  }
  return false;
}

std::string BrowserModel::local_name_error() const {
  if (form_ != Form::LocalDuplicate && form_ != Form::LocalRename) return {};
  return host_.browser_local_name_error(inputs_[0].text, form_ == Form::LocalRename);
}

// The preset's file, from memory or the service.
void BrowserModel::with_file(long long id, std::function<void(const Card&, const std::string&)> use) {
  const Card* card = community_.find(id);
  if (!card) return;
  const auto known = files_.find(id);
  if (known != files_.end()) {
    use(*card, known->second);
    return;
  }
  const Card copy = *card;
  community_.download(id, [this, id, copy, use](std::string bytes, const std::string& error) {
    if (!error.empty()) {
      toast(error);
      return;
    }
    if (files_.size() >= kFilesKept) files_.erase(files_.begin());
    files_[id] = bytes;
    use(copy, bytes);
  });
}

void BrowserModel::load(long long id) {
  loading_ = id;
  with_file(id, [this, id](const Card& card, const std::string& bytes) {
    if (loading_ != id) return;  // another was chosen since
    loading_ = 0;
    const auto decoded = decode_download(bytes, card.title, card.creator);
    if (!decoded) {
      toast("This preset can't be read. It may need a newer plugin version.");
      return;
    }
    host_.browser_load_patch(decoded->patch, decoded->base);
    loaded_community_ = id;
    loaded_community_patch_ = std::make_unique<Patch>(decoded->patch);
    loaded_community_base_ = decoded->base;
    toast("Loaded " + card.title + ". Save it locally to keep it.");
  });
}

void BrowserModel::save_locally(long long id) {
  with_file(id, [this](const Card& card, const std::string& bytes) {
    const auto decoded = decode_download(bytes, card.title, card.creator);
    if (!decoded) {
      toast("This preset can't be read. It may need a newer plugin version.");
      return;
    }
    const fs::path folder = presets_dir() / "Community";
    const std::vector<uint8_t> file = fxp::encode(decoded->patch, decoded->base);
    const std::string stem = preset_file_stem(card.title.c_str());
    // Already there, byte for byte: nothing to add.
    std::vector<uint8_t> there;
    if (read_file(folder / (stem + fxp::kExtension), &there, 4u << 20) && there == file) {
      toast("Already saved in Installed > Community.");
      return;
    }
    const fs::path path = unused_preset_file(folder, stem);
    if (presets_dir().empty() || !write_file_atomic(path, file.data(), file.size())) {
      toast("The preset could not be saved.");
      return;
    }
    rescan();
    toast("Saved to Installed > Community as " + utf8_name(path.stem()) + ".");
  });
}

void BrowserModel::stop_preview() {
  const bool was_fetching = fetching_ != 0;
  fetching_ = 0;
  if (!playing_ && playing_file_.empty()) {
    if (was_fetching) touch();
    return;
  }
  playing_ = 0;
  playing_file_.clear();
  if (PreviewPlayer* player = host_.browser_preview()) player->stop();
  touch();
}

void BrowserModel::play_share_preview() {
  const Patch& p = host_.browser_patch();
  const int note = p.ideal_note >= 0 && p.ideal_note <= 127 ? p.ideal_note : kPreviewNote;
  const int bpm = p.recommended_bpm > 0
                      ? std::clamp(static_cast<int>(p.recommended_bpm), kMinRecommendedBpm, kMaxRecommendedBpm)
                      : kDefaultBpm;
  host_.browser_sound_preview(note, bpm);
}

void BrowserModel::toggle_preview(long long id) {
  if (playing_ == id || fetching_ == id) {
    stop_preview();
    return;
  }
  hold_preview(id);
}

namespace {
std::shared_ptr<dsp::SampleWav> decode_clip(const std::vector<uint8_t>& bytes) {
  auto clip = std::make_shared<dsp::SampleWav>();
  return decode_preview_clip(bytes, clip.get()) ? clip : nullptr;
}
}  // namespace

// Plays a clip from its start, as what the browser is previewing.
void BrowserModel::start_clip(std::shared_ptr<const dsp::SampleWav> clip, long long id, const fs::path& file) {
  PreviewPlayer* player = host_.browser_preview();
  if (!player) return;
  player->play(std::move(clip), true);  // goes round until the button is let go
  playing_ = id;
  playing_file_ = file;
  playing_since_ = now_;
  touch();
}

// The preview of a community preset, for as long as it is held. It comes from memory, from this
// machine's cache or, once, from the service.
void BrowserModel::hold_preview(long long id) {
  stop_preview();
  if (!host_.browser_preview()) return;
  const auto known = clips_.find(id);
  if (known != clips_.end()) {
    start_clip(known->second, id, {});
    return;
  }
  const Card* card = community_.find(id);
  if (!card) return;
  const std::string key = PreviewCache::community_key(id, card->preview_ms);
  std::vector<uint8_t> stored;
  if (cache_.load_audio(key, &stored)) {
    if (auto clip = decode_clip(stored)) {
      if (clips_.size() >= kClipsKept) clips_.erase(clips_.begin());
      clips_[id] = clip;
      start_clip(clip, id, {});
      return;
    }
  }
  fetching_ = id;
  touch();
  community_.preview(id, [this, id, key](std::string bytes, const std::string& error) {
    // Kept even if the button was let go meanwhile: the next press is instant.
    std::shared_ptr<dsp::SampleWav> clip;
    if (error.empty()) {
      clip = decode_clip(std::vector<uint8_t>(bytes.begin(), bytes.end()));
      if (clip) cache_.store_audio(key, bytes.data(), bytes.size());
    }
    if (fetching_ != id) return;
    fetching_ = 0;
    if (!clip) {
      toast(error.empty() ? "The preview could not be read." : error);
      return;
    }
    if (clips_.size() >= kClipsKept) clips_.erase(clips_.begin());
    clips_[id] = clip;
    start_clip(clip, id, {});
  });
}

// A library preview sits beside its preset. Prefer WAV when both formats are present.
fs::path BrowserModel::preview_file_of(const fs::path& preset) {
  fs::path audio = preset;
  audio.replace_extension(".wav");
  std::error_code ec;
  if (fs::is_regular_file(audio, ec)) return audio;
  return audio.replace_extension(".mp3");
}

void BrowserModel::hold_preview_file(const fs::path& preset) {
  stop_preview();
  if (!host_.browser_preview()) return;
  const auto known = file_clips_.find(preset);
  if (known != file_clips_.end()) {
    start_clip(known->second, 0, preset);
    return;
  }
  std::vector<uint8_t> bytes;
  const auto clip = read_file(preview_file_of(preset), &bytes, PreviewCache::kMaxAudio) ? decode_clip(bytes) : nullptr;
  if (!clip) {
    toast("This preset has no preview.");
    return;
  }
  if (file_clips_.size() >= kClipsKept) file_clips_.erase(file_clips_.begin());
  file_clips_[preset] = clip;
  start_clip(clip, 0, preset);
}

// The picture of a library preset's preview file: kept in memory and on this machine, so the
// file is decoded once. Empty if there is no preview. A few are made per tick; the rest follow.
const std::vector<uint8_t>& BrowserModel::local_shape(const fs::path& preset) {
  static const std::vector<uint8_t> none;
  const auto known = shapes_.find(preset);
  if (known != shapes_.end()) return known->second;
  const fs::path audio = preview_file_of(preset);
  std::error_code ec;
  if (!fs::is_regular_file(audio, ec)) return shapes_[preset];  // nothing to draw, and nothing to ask again
  if (shape_budget_ <= 0) {
    shapes_pending_ = true;
    return none;
  }
  --shape_budget_;
  std::vector<uint8_t> shape;
  const std::string key = PreviewCache::file_key(audio);
  if (!key.empty() && !cache_.load_shape(key, &shape)) {
    std::vector<uint8_t> bytes;
    dsp::SampleWav clip;
    if (read_file(audio, &bytes, PreviewCache::kMaxAudio) && decode_preview_clip(bytes, &clip)) {
      shape = preview_shape(clip);
      cache_.store_shape(key, shape);
    }
  }
  return shapes_[preset] = std::move(shape);
}

float BrowserModel::progress() const {
  PreviewPlayer* player = const_cast<BrowserModel*>(this)->host_.browser_preview();
  return (playing_ || !playing_file_.empty()) && player ? std::clamp(player->position(), 0.0f, 1.0f) : 0.0f;
}

bool BrowserModel::need_account(std::function<void()> then) {
  if (community_.signed_in()) return false;
  open_form(Form::SignIn);
  after_sign_in_ = std::move(then);
  form_notice_ = "Sign in or create an account to continue. No email needed.";
  return true;
}

void BrowserModel::like(long long id) {
  const Card* card = community_.find(id);
  if (!card) return;
  // After signing in the list is fetched again, so the wish is carried out by number.
  if (need_account([this, id] { community_.like(id, true, [this](const std::string& e) { done(e, "Liked."); }); })) return;
  community_.like(id, !card->liked, [this](const std::string& e) { done(e, {}); });
}

void BrowserModel::favorite(long long id) {
  const Card* card = community_.find(id);
  if (!card) return;
  if (need_account([this, id] {
        community_.favorite(id, true, [this](const std::string& e) { done(e, "Added to favorites."); });
      }))
    return;
  const bool value = !card->favorited;
  community_.favorite(id, value, [this, value](const std::string& e) {
    done(e, value ? "Added to favorites." : "Removed from favorites.");
  });
}

void BrowserModel::report(long long id) {
  if (need_account([this, id] { open_form(Form::Report, id); })) return;
  open_form(Form::Report, id);
}

void BrowserModel::save(bool as_new) {
  const bool ok = host_.browser_save(as_new);
  rescan();
  toast(ok ? "Preset saved." : "The preset could not be saved.");
}

void BrowserModel::open_web(long long id) {
  if (const Card* c = community_.find(id)) {
    host_.browser_open_url(c->url);
    toast("Opening the preset's page in your browser.");
  }
}

void BrowserModel::copy_link(long long id) {
  if (const Card* c = community_.find(id)) {
    host_.browser_copy(c->url);
    toast("Link copied.");
  }
}

void BrowserModel::change(long long id, const std::string& action) {
  community_.change(id, action, [this, action](const std::string& e) {
    done(e, action == "delete" ? "Deleted." : action == "unpublish" ? "Unpublished. Only you can see it now."
                                      : action == "republish" ? "Published again." : "Trying the preview again.");
  });
}

void BrowserModel::remove(long long id) {
  const Card* card = community_.find(id);
  if (!card) return;
  const std::string from = card->state == "private" ? "your library" : "the community";
  host_.browser_confirm("Delete \"" + card->title + "\" from " + from + "? This cannot be undone.", "Delete", [this, id] {
    clear_selection();
    change(id, "delete");
  });
}

// ---- Forms ----

int BrowserModel::fields() const {
  switch (form_) {
    case Form::SignIn: return 2;
    case Form::Register: return 3;
    case Form::ChangePassword: return 3;
    case Form::DeleteAccount: return 1;
    case Form::Share:
    case Form::Edit: return 3;
    case Form::Report: return 1;
    case Form::Save: return 2;
    case Form::Move:
    case Form::NewFolder: return 1;
    case Form::LocalDuplicate:
    case Form::LocalRename: return 1;
    case Form::LocalNewFolder: return 1;
    case Form::ShareCopy: return 3;
    default: return 0;
  }
}

void BrowserModel::open_form(Form form, long long target) {
  ++form_serial_;
  form_ = form;
  leaving_ = Form::Closed;
  form_clock_ = {now_, -1.0};
  form_target_ = target;
  form_error_.clear();
  form_notice_.clear();
  busy_ = false;
  report_creator_ = false;
  for (TextInput& in : inputs_) in = TextInput{};
  switch (form) {
    case Form::SignIn:
    case Form::Register:
      inputs_[0].limit = 32;
      inputs_[1].limit = inputs_[2].limit = 128;
      break;
    case Form::ChangePassword:
    case Form::DeleteAccount:
      for (TextInput& in : inputs_) in.limit = 128;
      break;
    case Form::Save:
      inputs_[0].limit = 60;
      inputs_[1].limit = 40;
      inputs_[0].set(host_.browser_patch().name);
      if (library_folder_ != community::kUnfiled) inputs_[1].set(library_folder_);
      break;
    case Form::NewFolder: inputs_[0].limit = 40; break;
    case Form::LocalNewFolder: inputs_[0].limit = 100; break;
    case Form::LocalDuplicate:
    case Form::LocalRename:
      inputs_[0].limit = 100;
      inputs_[0].set(std::string(host_.browser_patch().name) + (form == Form::LocalDuplicate ? " copy" : ""));
      break;
    case Form::Move:
      inputs_[0].limit = 40;
      if (const Card* card = community_.find(target)) inputs_[0].set(card->folder);
      break;
    case Form::Share:
    case Form::ShareCopy:
    case Form::Edit: {
      inputs_[0].limit = 60;
      inputs_[1].limit = 500;
      inputs_[2].limit = 130;
      if (form == Form::Share) {
        inputs_[0].set(host_.browser_patch().name);
      } else if (const Card* card = community_.find(target)) {  // an edit, or sharing a library preset
        inputs_[0].set(card->title);
        inputs_[1].set(card->description);
        std::string tags;
        for (const std::string& t : card->tags) tags += (tags.empty() ? "" : ", ") + t;
        inputs_[2].set(tags);
      }
      break;
    }
    case Form::Report: inputs_[0].limit = 500; break;
    default: break;
  }
  focus_ = fields() ? "field.0" : "";
  touch();
}

// The form fades out first; its fields are cleared once it has gone (see tick).
void BrowserModel::close_form() {
  if (form_ == Form::Closed) return;
  ++form_serial_;
  leaving_ = form_;
  form_ = Form::Closed;
  form_clock_.closed = now_;
  busy_ = false;
  after_sign_in_ = nullptr;
  focus_.clear();
  touch();
}

void BrowserModel::clear_form_fields() {
  // Passwords do not stay in memory.
  for (TextInput& in : inputs_) {
    std::fill(in.text.begin(), in.text.end(), '\0');
    in.clear();
  }
}

std::string BrowserModel::share_problem() const {
  const Patch& p = host_.browser_patch();
  for (int i = 0; i < p.osc_count; ++i) {
    const Oscillator& o = p.osc[p.osc_order[i]];
    if (o.kind == OscKind::Sampler && o.enabled && o.sampler.path[0])
      return "Presets that play sample files can't be shared yet. Switch the sampler off to share it.";
  }
  return {};
}

void BrowserModel::share() {
  if (need_account([this] { share(); })) return;
  // A preset without a tempo is offered the host's, so a producer shares what they are working at.
  if (host_.browser_patch().recommended_bpm == 0) {
    const int host = static_cast<int>(std::lround(host_.browser_host_bpm()));
    if (host >= kMinRecommendedBpm && host <= kMaxRecommendedBpm) host_.browser_set_bpm(host);
  }
  open_form(Form::Share);
}

void BrowserModel::save_online() {
  if (need_account([this] { save_online(); })) return;
  open_form(Form::Save);
}

void BrowserModel::new_folder() { open_form(Form::NewFolder); }

void BrowserModel::delete_folder() {
  const std::string name = library_folder_;
  if (name.empty() || name == community::kUnfiled) return;
  host_.browser_confirm("Delete the folder \"" + name + "\"? Its presets are kept, without a folder.", "Delete", [this, name] {
    library_folder_.clear();
    clear_selection();
    community_.remove_folder(name, [this](const std::string& e) { done(e, "Folder deleted."); });
  });
}

void BrowserModel::move_to_folder(long long id) { open_form(Form::Move, id); }

void BrowserModel::share_copy(long long id) { open_form(Form::ShareCopy, id); }

void BrowserModel::step_bpm(int by) {
  const int now = host_.browser_patch().recommended_bpm;
  host_.browser_set_bpm(std::clamp((now > 0 ? now : kDefaultBpm) + by, kMinRecommendedBpm, kMaxRecommendedBpm));
  touch();
}

void BrowserModel::account() {
  after_sign_in_ = nullptr;
  open_form(community_.signed_in() ? Form::Account : Form::SignIn);
}

void BrowserModel::submit() {
  if (busy_ || form_ == Form::Closed) return;
  const unsigned serial = form_serial_;
  auto fail = [this](const std::string& why) {
    form_error_ = why;
    touch();
  };
  // The answer is only for the form that asked.
  auto finish = [this, serial](std::function<void()> then) {
    return community::Done([this, serial, then](const std::string& error) {
      if (serial != form_serial_) return;
      busy_ = false;
      if (!error.empty()) form_error_ = error;
      else then();
      touch();
    });
  };
  auto start = [this] {
    busy_ = true;
    form_error_.clear();
    touch();
  };
  const std::string a = inputs_[0].text, b = inputs_[1].text, c = inputs_[2].text;
  switch (form_) {
    case Form::LocalNewFolder: {
      if (!in_user_presets()) return fail("Choose a folder inside User Presets.");
      if (a.find_first_not_of(' ') == std::string::npos) return fail("Give the folder a name.");
      const std::string stem = preset_file_stem(a.c_str());
      if (stem.size() > 240) return fail("The folder name is too long.");
      const fs::path dest = folder_ / fs::path(std::u8string(stem.begin(), stem.end()));
      std::error_code ec;
      if (!fs::create_directory(dest, ec))
        return fail(ec ? "The folder could not be created." : "A folder with that name already exists.");
      open_folders_.insert(folder_);
      close_form();
      show_folder(dest);
      toast("Folder created.");
      break;
    }
    case Form::LocalDuplicate:
    case Form::LocalRename: {
      const std::string problem = local_name_error();
      if (!problem.empty()) return fail(problem);
      std::string why;
      if (!host_.browser_save_local_named(a, form_ == Form::LocalRename, &why)) return fail(why);
      close_form();
      rescan();
      toast("Preset saved locally.");
      break;
    }
    case Form::SignIn:
    case Form::Register: {
      const bool create = form_ == Form::Register;
      if (!valid_username(a)) return fail("Usernames are 3 to 32 letters, numbers or underscores.");
      if (b.size() < 8) return fail("Passwords are at least 8 characters.");
      if (create && b != c) return fail("The passwords do not match.");
      start();
      community_.sign_in(a, b, create, finish([this, create] {
        auto then = std::move(after_sign_in_);
        close_form();
        toast((create ? "Welcome, " : "Signed in as ") + community_.username() + ".");
        if (then) then();
      }));
      break;
    }
    case Form::ChangePassword:
      if (b.size() < 8) return fail("Passwords are at least 8 characters.");
      if (b != c) return fail("The new passwords do not match.");
      start();
      community_.change_password(a, b, finish([this] {
        close_form();
        toast("Password changed. Other sign-ins have ended.");
      }));
      break;
    case Form::DeleteAccount:
      if (a.empty()) return fail("Enter your password.");
      start();
      community_.delete_account(a, finish([this] {
        close_form();
        toast("Your account and shared presets were deleted.");
      }));
      break;
    case Form::Save: {
      if (a.find_first_not_of(' ') == std::string::npos) return fail("Give the preset a title.");
      if (!share_problem().empty()) return fail(share_problem());
      Patch patch = host_.browser_patch();
      patch.name = fxp::detail::stable_name(a);
      const std::string folder = trimmed(b);
      if (folder.find('/') != std::string::npos) return fail("Folder names cannot contain a slash.");
      start();
      community_.save(a, folder, fxp::encode(patch, host_.browser_base()), finish([this, folder] {
        close_form();
        library_folder_ = folder;
        show_feed(Feed::Library);
        library_folder_ = folder;
        community_.show(query());
        toast("Saved to your library. Only you can see it.");
      }));
      break;
    }
    case Form::NewFolder:
      if (trimmed(a).empty() || trimmed(a).find('/') != std::string::npos) return fail("Give the folder a name without slashes.");
      start();
      community_.make_folder(trimmed(a), finish([this, name = trimmed(a)] {
        close_form();
        toast("Folder \"" + name + "\" made.");
      }));
      break;
    case Form::Move:
      start();
      if (trimmed(a).find('/') != std::string::npos) return fail("Folder names cannot contain a slash.");
      community_.move(form_target_, trimmed(a), finish([this] {
        close_form();
        toast("Moved.");
      }));
      break;
    case Form::Share:
    case Form::ShareCopy:
    case Form::Edit: {
      if (a.find_first_not_of(' ') == std::string::npos) return fail("Give the preset a title.");
      const std::vector<std::string> tags = split_tags(c);
      if (tags.size() > 5) return fail("Use at most 5 tags.");
      for (const std::string& t : tags)
        if (t.size() < 2 || t.size() > 24 || t[0] == '-' ||
            !std::all_of(t.begin(), t.end(), [](unsigned char ch) { return (ch >= 'a' && ch <= 'z') || ch == '-'; }))
          return fail("Tags are 2 to 24 lowercase letters or dashes.");
      if (form_ == Form::Edit) {
        start();
        community_.edit(form_target_, a, b, tags, finish([this] {
          close_form();
          toast("Changes saved.");
        }));
        break;
      }
      if (form_ == Form::ShareCopy) {
        start();
        community_.share_copy(form_target_, a, b, tags, finish([this] {
          close_form();
          toast("Shared a copy. It appears for everyone once its preview is rendered.");
        }));
        break;
      }
      if (!share_problem().empty()) return fail(share_problem());
      Patch patch = host_.browser_patch();
      patch.name = fxp::detail::stable_name(a);
      start();
      community_.publish(a, b, tags, fxp::encode(patch, host_.browser_base()), finish([this] {
        close_form();
        show_feed(Feed::Mine);
        community_.refresh();
        toast("Shared. It appears for everyone once its preview is rendered.");
      }));
      break;
    }
    case Form::Report:
      if (TextInput::characters(a) < 3) return fail("Say what is wrong.");
      start();
      community_.report(form_target_, report_creator_, a, finish([this] {
        close_form();
        toast("Report sent to the moderators.");
      }));
      break;
    default: break;
  }
}

// ---- Typing and keys ----

// A copy or cut puts its text on the clipboard, once.
void BrowserModel::copy_out(TextInput& in) {
  if (in.copied.empty()) return;
  host_.browser_copy(in.copied);
  in.copied.clear();
}

// Tags are lowercase letters and dashes. A space or comma between them starts the next tag, so
// those are kept too. Upper case is lowered. Returns false when nothing is left to type.
static bool tag_text_kept(KeyEvent& e) {
  const auto lower = [](char32_t c) { return c >= 'A' && c <= 'Z' ? c + ('a' - 'A') : c; };
  const auto allowed = [](char32_t c) { return (c >= 'a' && c <= 'z') || c == '-' || c == ' ' || c == ','; };
  if (e.key == Key::Char) {
    if (e.ctrl) return true;  // shortcuts such as select all and paste
    e.ch = lower(e.ch);
    return allowed(e.ch);
  }
  if (e.key == Key::Text) {
    std::string kept;
    for (const char c : e.text) {
      const char32_t l = static_cast<char32_t>(lower(static_cast<unsigned char>(c)));
      if (allowed(l)) kept += static_cast<char>(l);
    }
    e.text = kept;
    return !kept.empty();
  }
  return true;
}

bool BrowserModel::backspace_tag() {
  TextInput& in = inputs_[2];
  if (in.selected() || in.text.empty() || in.caret != in.text.size()) return false;
  if (in.text.back() != ' ' && in.text.back() != ',') return false;
  // The tag ends at the separator before it, or at the start of the text.
  const std::size_t sep = in.text.size() < 2 ? std::string::npos : in.text.find_last_of(" ,#", in.text.size() - 2);
  in.text.erase(sep == std::string::npos ? 0 : sep + 1);
  in.caret = in.text.size();
  return true;
}

void BrowserModel::focus_on(const std::string& field) {
  focus_ = field;
  sidebar_focus_ = false;
  touch();
}

bool BrowserModel::escape() {
  if (form_ != Form::Closed) {
    close_form();
    return true;
  }
  if (focus_ == "search" && !search_.text.empty()) {
    search_.clear();
    apply_search();
    return true;
  }
  if (!focus_.empty()) {
    focus_.clear();
    touch();
    return true;
  }
  if (selected_card()) {
    clear_selection();
    return true;
  }
  return false;
}

void BrowserModel::sidebar_key(const KeyEvent& e) {
  // The community's five lists, then the folder tree.
  const std::vector<TreeRow> rows = tree();
  int at = 0;
  if (in_community_) {
    at = static_cast<int>(feed_);
  } else {
    const fs::path shown = folder_.empty() ? library_.path : folder_;
    for (std::size_t i = 0; i < rows.size(); ++i)
      if (rows[i].path == shown) at = kFeeds + static_cast<int>(i);
  }
  auto go = [&](int to) {
    to = std::clamp(to, 0, kFeeds + static_cast<int>(rows.size()) - 1);
    if (to < kFeeds) {
      // Moving does not ask anyone to sign in.
      const Feed feed = static_cast<Feed>(to);
      show_feed(feed);
      close_form();
    } else {
      show_folder(rows[static_cast<std::size_t>(to - kFeeds)].path);
    }
    sidebar_focus_ = true;
  };
  const TreeRow* row = !in_community_ && at >= kFeeds ? &rows[static_cast<std::size_t>(at - kFeeds)] : nullptr;
  if (e.key == Key::Up) go(at - 1);
  else if (e.key == Key::Down) go(at + 1);
  else if (e.key == Key::Right && row && row->folders && !row->open) toggle_folder(row->path);
  else if (e.key == Key::Left && row && row->folders && row->open) toggle_folder(row->path);
  else if (e.key == Key::Left && row && row->depth > 0) go(kFeeds), show_folder(row->path.parent_path()), sidebar_focus_ = true;
  else if (e.key == Key::Enter) sidebar_focus_ = false, move_selection(0);
}

bool BrowserModel::key(const KeyEvent& e) {
  if (e.key == Key::Escape) return escape();
  if (form_leaving()) return true;
  if (form_ != Form::Closed) {
    const int n = fields();
    const int at = focus_.rfind("field.", 0) == 0 ? focus_[6] - '0' : -1;
    const bool tags = at == 2 && (form_ == Form::Share || form_ == Form::ShareCopy || form_ == Form::Edit);
    KeyEvent typed = e;
    if (e.key == Key::Tab && n) {
      focus_on("field." + std::to_string(at < 0 ? 0 : (at + (e.shift ? n - 1 : 1)) % n));
    } else if (e.key == Key::Enter) {
      submit();
    } else if (tags && e.key == Key::Backspace && !busy_ && backspace_tag()) {
      form_error_.clear();
      touch();
    } else if (tags && !busy_ && !tag_text_kept(typed)) {
      // Nothing allowed in a tag was typed or pasted.
    } else if (at >= 0 && at < n && !busy_ && inputs_[at].key(typed)) {
      form_error_.clear();
      copy_out(inputs_[at]);
      touch();
    }
    return true;
  }
  if (e.key == Key::Char && e.ctrl && e.ch == 'f') {
    focus_on("search");
    search_.select_all();
    return true;
  }
  if (focus_ == "search") {
    if (e.key == Key::Enter || e.key == Key::Down || e.key == Key::Tab) {
      apply_search();
      focus_.clear();
      if (e.key != Key::Tab) move_selection(0);
      return true;
    }
    const std::string before = search_.text;
    const bool handled = search_.key(e);
    copy_out(search_);
    if (handled) {
      if (search_.text != before) {
        // Installed presets filter as one types; the service is asked after a pause.
        if (in_community_) search_due_ = now_ + 0.45;
        else clear_selection();
      }
      touch();
    }
    return true;
  }
  if (e.key == Key::Tab) {
    sidebar_focus_ = !sidebar_focus_;
    touch();
    return true;
  }
  if (sidebar_focus_) {
    sidebar_key(e);
    return true;
  }
  const int row = list_view_ ? 1 : columns_;
  switch (e.key) {
    case Key::Left: move_selection(-1); break;
    case Key::Right: move_selection(1); break;
    case Key::Up: move_selection(-row); break;
    case Key::Down: move_selection(row); break;
    case Key::PageUp: move_selection(-row * 4); break;
    case Key::PageDown: move_selection(row * 4); break;
    case Key::Home: move_selection(-1000000); break;
    case Key::End: move_selection(1000000); break;
    case Key::Backspace:
      if (!in_community_ && !folder_.empty()) show_folder(folder_.parent_path());
      break;
    case Key::Enter:
      if (has_selection_) {
        const BrowserEntry chosen = selection_;
        activate(chosen);
        if (chosen.kind == BrowserEntry::Kind::File) host_.browser_close();
      }
      break;
    case Key::Char:
      if (e.ch == ' ') {
        if (has_selection_ && selection_.kind == BrowserEntry::Kind::Community) toggle_preview(selection_.id);
      } else if (e.ch == '/') {
        focus_on("search");
      } else if (!e.ctrl) {
        focus_on("search");
        search_.set({});
        return key(e);
      }
      break;
    case Key::Text:
      focus_on("search");
      return key(e);
    default: break;
  }
  return true;
}

}  // namespace zaagbaker::ui
