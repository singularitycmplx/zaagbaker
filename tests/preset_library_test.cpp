// The preset library: the .zgbkr container (every factory preset survives the trip, damaged files
// are refused) and the folder tree the preset menu is built from.
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

#include "presets_generated.h"
#include "factory.h"
#include "rack/fxp.h"
#include "rack/legacy.h"
#include "rack/patch_io.h"
#include "ui/editor.h"
#include "ui/preset_library.h"
#include "ui/storage.h"

using namespace zaagbaker;
using namespace zaagbaker::ui;
namespace fs = std::filesystem;

namespace {

int failures = 0;
void check(bool ok, const std::string& what) {
  if (!ok) {
    if (++failures <= 40) std::printf("FAIL: %s\n", what.c_str());
  }
}

Patch fixture_patch(int index) { return legacy::from_preset(kPresets[std::clamp(index, 0, kPresetCount - 1)]); }

// A file of this plugin for one factory preset.
std::vector<uint8_t> file_of(int preset) { return fxp::encode(fixture_patch(preset), preset); }

void set_env(const char* name, const fs::path& value) {
#if defined(_WIN32)
  _putenv_s(name, value.string().c_str());
#else
  setenv(name, value.string().c_str(), 1);
#endif
}

void write_bytes(const fs::path& path, const std::vector<uint8_t>& bytes) {
  fs::create_directories(path.parent_path());
  check(write_file_atomic(path, bytes.data(), bytes.size()), "write " + path.string());
}

void test_round_trip() {
  for (int i = 0; i < kPresetCount; ++i) {
    const Patch original = fixture_patch(i);
    const std::optional<fxp::Decoded> d = fxp::decode(file_of(i));
    const std::string at = " (" + std::string(original.name) + ")";
    check(d.has_value(), "decodes" + at);
    if (!d) continue;
    check(d->base == i, "remembers its factory preset" + at);
    check(std::string(d->patch.name) == original.name, "keeps its name" + at);
    check(write_patch(d->patch) == write_patch(original), "keeps every saved setting" + at);
    // A patch edited away from its factory values survives too.
    Patch edited = original;
    edited.output_db = 3.5f;
    edited.env[0].loop = !edited.env[0].loop;
    const std::optional<fxp::Decoded> e = fxp::decode(fxp::encode(edited, i));
    check(e && write_patch(e->patch) == write_patch(edited), "keeps edits" + at);
  }
}

void test_ideal_note() {
  const int factory_notes[] = {57, 53, 56, 57, 53, 53, 56, 51, 56, 52, 54, 53};
  for (int i = 0; i < kPresetCount && i < static_cast<int>(sizeof(factory_notes) / sizeof(*factory_notes)); ++i) {
    const auto decoded = fxp::decode(file_of(i));
    check(fixture_patch(i).ideal_note == factory_notes[i], "factory ideal note " + std::to_string(i));
    check(decoded && decoded->patch.ideal_note == factory_notes[i], "factory file ideal note " + std::to_string(i));
  }
  Patch original = fixture_patch(0);
  for (int note : {-1, 0, 60, 127}) {
    original.ideal_note = note;
    const auto decoded = fxp::decode(fxp::encode(original, 0));
    check(decoded && decoded->patch.ideal_note == note, "ideal note round trips");
  }
  // The old version has no note field. Its default remains unset even if the
  // destination patch previously had a note.
  original.mod_count = -1;
  auto old = write_patch(original);
  // Version 8 ends after the rack records, before the ideal note and newer extensions.
  io::Reader r{old.data(), old.size()};
  Patch head;
  io::visit_body(head, [&](auto& v) { r.get(v); });
  check(io::read_oscillators(head, r), "old fixture oscillator records");
  r.get(head.phase_sync); r.get(head.retrigger_mode);
  int count = 0; r.get(count);
  for (int i = 0; i < count; ++i) {
    int type = 0, uid = 0, length = 0;
    r.get(type); r.get(uid); r.get(length); r.at += static_cast<std::size_t>(length);
  }
  old.resize(r.at);
  Patch restored = original;
  check(read_patch(restored, old.data(), old.size(), 8) && restored.ideal_note == -1,
        "version 8 has no ideal note");
}

// The recommended tempo: an optional block at the end, carried only by a preset that has one.
void test_recommended_bpm() {
  for (int with_modulators : {0, 1}) {
    Patch original = fixture_patch(3);
    if (!with_modulators) original.mod_count = -1;
    original.recommended_bpm = 0;
    const std::vector<uint8_t> plain = write_patch(original);
    for (int bpm : {20, 90, 150, 400}) {
      original.recommended_bpm = bpm;
      const auto decoded = fxp::decode(fxp::encode(original, 3));
      check(decoded && decoded->patch.recommended_bpm == bpm, "the tempo round trips: " + std::to_string(bpm));
      check(decoded && decoded->patch.ideal_note == original.ideal_note, "beside the ideal note");
      const std::vector<uint8_t> with = write_patch(original);
      auto without = with;
      const uint8_t tag[] = {0x31, 0x4d, 0x50, 0x42};
      const auto pos = std::find_end(without.begin(), without.end(), std::begin(tag), std::end(tag));
      if (pos != without.end() && std::distance(pos, without.end()) >= 8) without.erase(pos, pos + 8);
      check(without == plain, "a tempo only adds its block");
    }
    // Without one, the bytes are what they always were, and it reads back as none.
    Patch back = fixture_patch(3);
    back.recommended_bpm = 77;
    check(read_patch(back, plain.data(), plain.size()) && back.recommended_bpm == 0, "no block, no tempo");
    // Out of range, cut off, or something else in its place: refused.
    original.recommended_bpm = 90;
    std::vector<uint8_t> good = write_patch(original);
    Patch target = fixture_patch(3);
    const uint8_t tag[] = {0x31, 0x4d, 0x50, 0x42};
    const auto tag_pos = std::find_end(good.begin(), good.end(), std::begin(tag), std::end(tag));
    const std::size_t tempo_at = static_cast<std::size_t>(std::distance(good.begin(), tag_pos));
    check(tempo_at + 8 <= good.size(), "tempo block exists");
    for (int bad : {0, 5, 19, 401, -3}) {
      std::vector<uint8_t> broken = good;
      std::memcpy(broken.data() + tempo_at + sizeof(int), &bad, sizeof(int));
      check(!read_patch(target, broken.data(), broken.size()), "a tempo of " + std::to_string(bad) + " is refused");
    }
    std::vector<uint8_t> cut(good.begin(), good.end() - 2);
    check(!read_patch(target, cut.data(), cut.size()), "a cut-off tempo is refused");
    std::vector<uint8_t> foreign = good;
    foreign[tempo_at] ^= 0x55;
    check(!read_patch(target, foreign.data(), foreign.size()), "another tag is refused");
    std::vector<uint8_t> extra = good;
    extra.push_back(0);
    check(!read_patch(target, extra.data(), extra.size()), "trailing bytes are refused");
  }
  // Edits: clamped, and zero clears it.
  Patch p = fixture_patch(0);
  apply_edit(p, Edit::of(EditKind::RecommendedBpm, 0, 0, 128.4f));
  check(p.recommended_bpm == 128, "rounded");
  apply_edit(p, Edit::of(EditKind::RecommendedBpm, 0, 0, 9000.0f));
  check(p.recommended_bpm == kMaxRecommendedBpm, "clamped above");
  apply_edit(p, Edit::of(EditKind::RecommendedBpm, 0, 0, 3.0f));
  check(p.recommended_bpm == kMinRecommendedBpm, "clamped below");
  apply_edit(p, Edit::of(EditKind::RecommendedBpm, 0, 0, 0.0f));
  check(p.recommended_bpm == 0, "zero clears it");
  apply_edit(p, Edit::of(EditKind::RecommendedBpm, 0, 0, 120.0f));
  apply_edit(p, Edit::of(EditKind::RecommendedBpm, 0, 0, std::nanf("")));
  check(p.recommended_bpm == 120, "not a number is ignored");
}

void test_refused() {
  const std::vector<uint8_t> good = file_of(2);
  check(!fxp::decode({}), "an empty file is refused");
  // Cut off anywhere, the file is refused.
  for (std::size_t n = 0; n < good.size(); n += 37)
    check(!fxp::decode(std::vector<uint8_t>(good.begin(), good.begin() + static_cast<std::ptrdiff_t>(n))),
          "a file cut to " + std::to_string(n) + " bytes is refused");
  auto damaged = [&](std::size_t at, uint8_t value) {
    std::vector<uint8_t> bytes = good;
    bytes[at] = value;
    return bytes;
  };
  check(!fxp::decode(damaged(0, 'X')), "a bad file magic is refused");
  check(!fxp::decode(damaged(8, 'X')), "a bad chunk preset tag is refused");
  check(!fxp::decode(damaged(16, 'X')), "a file of another plugin is refused");
  check(!fxp::decode(damaged(fxp::kHeaderSize, 'X')), "a bad chunk magic is refused");
  // Each refusal says why.
  for (const auto& bytes : {std::vector<uint8_t>{}, damaged(0, 'X'), damaged(fxp::kHeaderSize, 'X'),
                            std::vector<uint8_t>(good.begin(), good.end() - 1)}) {
    std::string why;
    check(!fxp::decode(bytes, &why) && !why.empty(), "a refusal gives its reason");
  }
  std::vector<uint8_t> short_size = good;
  short_size[59] = static_cast<uint8_t>(short_size[59] ^ 0x80);  // chunk size, big endian
  check(!fxp::decode(short_size), "a chunk size past the end is refused");
  check(!fxp::decode(std::vector<uint8_t>(good.begin(), good.end() - 1)), "a file one byte short is refused");
}

struct TempDir {
  fs::path path;
  TempDir() {
    path = fs::temp_directory_path() /
           ("zaagbaker-library-test-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(path);
  }
  ~TempDir() {
    std::error_code ec;
    fs::remove_all(path, ec);
  }
};

void test_library() {
  TempDir tmp;
  const fs::path root = tmp.path / "presets";
  // Factory Presets, and a user folder with a folder in it; a hidden folder and a text file to skip.
  write_bytes(root / "Factory Presets" / "Kick.zgbkr", file_of(0));
  write_bytes(root / "Mine" / "Deep" / "Inner.zgbkr", file_of(1));
  write_bytes(root / "Mine" / "Crunch.zgbkr", file_of(2));
  write_bytes(root / "Zeta.zgbkr", file_of(3));
  write_bytes(root / ".hidden" / "Secret.zgbkr", file_of(4));
  write_bytes(root / "Mine" / "notes.txt", {'h', 'i'});

  const PresetFolder tree = scan_presets(root);
  check(tree.files.size() == 1 && tree.files[0].name == "Zeta", "files at the top are listed");
  check(tree.folders.size() == 2, "the hidden folder is skipped");
  if (tree.folders.size() == 2) {
    check(tree.folders[0].name == "Factory Presets" && tree.folders[1].name == "Mine", "folders are sorted by name");
    const PresetFolder& factory = tree.folders[0];
    check(factory.folders.empty() && factory.files.size() == 1 && factory.files[0].name == "Kick",
          "a folder lists its files");
    const PresetFolder& mine = tree.folders[1];
    check(mine.files.size() == 1 && mine.files[0].name == "Crunch", "a text file is not a preset");
    check(mine.folders.size() == 1 && mine.folders[0].name == "Deep" && mine.folders[0].files.size() == 1 &&
              mine.folders[0].files[0].name == "Inner",
          "folders nest");
  }

  int base = -1;
  const std::optional<Patch> read = read_preset(root / "Mine" / "Crunch.zgbkr", &base);
  check(read && base == 2 && write_patch(*read) == write_patch(fixture_patch(2)), "a file is read back");
  check(!read_preset(root / "Mine" / "notes.txt"), "a text file is not read");
  check(!read_preset(root / "missing.zgbkr"), "a missing file is not read");

  const PresetFolder none = scan_presets(tmp.path / "not-there");
  check(none.folders.empty() && none.files.empty(), "a library that does not exist is empty");
}

void test_save() {
  TempDir tmp;
  const fs::path folder = tmp.path / "User Presets";
  const Patch patch = fixture_patch(4);
  const fs::path file = folder / "Saved.zgbkr";
  check(save_preset(file, patch, 4), "a preset is saved, its folder made if needed");
  int base = -1;
  const std::optional<Patch> back = read_preset(file, &base);
  check(back && base == 4 && write_patch(*back) == write_patch(patch), "a saved preset reads back as it was");
  check(save_preset(file, fixture_patch(7), 7), "a saved file is saved over");
  check(read_preset(file, &base) && base == 7, "saving over a file replaces it");

  check(unused_preset_file(folder, "Saved").filename() == "Saved 2.zgbkr", "a taken name gets a number");
  check(unused_preset_file(folder, "Fresh").filename() == "Fresh.zgbkr", "a free name is used as it is");
  check(preset_file_stem("Kick: VORTEX?") == "Kick%3A VORTEX%3F", "unsafe punctuation is encoded");
  check(preset_file_stem("   ") == "Untitled" && preset_file_stem("a/b\\c") == "a%2Fb%5Cc", "paths stay in the library");
  check(preset_file_stem("Hi! café") == "Hi! café" && preset_file_stem("CON") == "%43ON", "readable names and reserved names");
  const fs::path special = unused_preset_file(folder, preset_file_stem("What? 100%!"));
  check(save_preset(special, patch, 4) && read_preset(special), "a special-character name saves and loads");
  const PresetFolder scanned = scan_presets(folder);
  check(std::any_of(scanned.files.begin(), scanned.files.end(), [](const PresetFile& f) {
    return f.name == "What? 100%!";
  }), "the library displays special characters");

  check(is_factory_preset(presets_dir() / "Factory Presets" / "Kick.zgbkr"), "a factory file is recognised");
  check(!is_factory_preset(presets_dir() / "User Presets" / "x.zgbkr"), "a user file is not a factory file");
  check(!is_factory_preset(presets_dir() / "Factory Presets Extra" / "x.zgbkr"), "a folder with a longer name is not");
}

// A file in a chunk format that needs the removed bank.
std::vector<uint8_t> old_bank_file() {
  std::vector<uint8_t> file = file_of(2);
  file[fxp::kHeaderSize + 3] = '1';
  return file;
}

// A current file that names the factory preset `base`.
std::vector<uint8_t> file_naming(int preset, uint32_t base) {
  std::vector<uint8_t> file = file_of(preset);
  for (int i = 0; i < 4; ++i) file[fxp::kHeaderSize + 4 + i] = static_cast<uint8_t>(base >> (8 * i));
  return file;
}

// Files naming factory presets this build does not have.
void test_high_base() {
  for (const uint32_t base : {uint32_t(kPresetCount), 40u, 79u, 0xFFFFFFFFu}) {
    const std::string at = " with base " + std::to_string(base);
    std::string why;
    const auto d = fxp::decode(file_naming(3, base), &why);
    check(d.has_value(), "a current file loads" + at + " " + why);
    if (!d) continue;
    check(d->base == kPresetCount - 1, "it takes the last factory preset" + at);
    check(d->patch.rack.count == fixture_patch(3).rack.count, "with its own signal path" + at);
  }
  std::string why;
  check(!fxp::decode(old_bank_file(), &why) && why.find("older preset bank") != std::string::npos,
        "a file needing the removed bank is refused with the reason");
}

// Every preset file under `folder` decodes, and choosing it in the preset browser loads it.
int check_folder(const fs::path& folder) {
  Editor editor;
  editor.tick(1.0);
  double now = 1.0;
  int count = 0;
  editor.open_preset_menu({200, 16, 300, 28});
  BrowserModel& browser = *editor.library();
  std::function<void(const fs::path&)> choose = [&](const fs::path& shown) {
    browser.show_folder(shown);
    const std::vector<BrowserEntry> entries = browser.entries();
    for (const BrowserEntry& entry : entries) {
      if (entry.kind == BrowserEntry::Kind::Folder) {
        choose(entry.path);
        browser.show_folder(shown);
        continue;
      }
      std::string why;
      const std::optional<Patch> expected = read_preset(entry.path, nullptr, &why);
      check(expected.has_value(), entry.path.string() + " decodes: " + why);
      if (!expected) continue;
      // Start from something else, so that a load that does nothing shows.
      editor.set_patch(fixture_patch(write_patch(*expected) == write_patch(fixture_patch(0)) ? 1 : 0));
      browser.activate(entry);
      editor.tick(now += 0.1);
      check(write_patch(editor.preset()) == write_patch(*expected) &&
                std::string(editor.preset().name) == expected->name,
            "choosing " + entry.name + " loads it");
      ++count;
    }
  };
  choose(folder);
  return count;
}

// With verbose logging off: nothing is kept after a clean run, and a dead run becomes crash.log.
void test_quiet_logs() {
  const fs::path logs = config_dir() / "logs";
  const fs::path settings = config_dir() / "settings.json";
  const auto text = [](const fs::path& p) {
    std::vector<uint8_t> bytes;
    return read_file(p, &bytes, 64 * 1024) ? std::string(bytes.begin(), bytes.end()) : std::string();
  };
  const auto files = [&] {
    std::error_code ec;
    return std::distance(fs::directory_iterator(logs, ec), fs::directory_iterator());
  };
  std::error_code ec;
  fs::remove(settings, ec);
  {
    DiagnosticLog live;
    live.write("live marker");
    check(text(settings).find("\"verbose_logging\": false") != std::string::npos, "first load writes the settings file");
    DiagnosticLog other;
    check(!fs::exists(logs / "crash.log"), "a running instance is not taken for a crash");
  }
  check(files() == 0, "a clean run leaves no log");
  for (const char* run : {"first dead run", "second dead run"}) {
    write_bytes(logs / "running-1-1-0.log", std::vector<uint8_t>(run, run + std::strlen(run)));
    DiagnosticLog next;
    check(text(logs / "crash.log") == run, "a dead run replaces crash.log");
  }
  check(files() == 1, "only crash.log remains");
  const std::string old = "{\n  \"version\": 1,\n  \"scale\": 150\n}\n";
  write_file_atomic(settings, old.data(), old.size());
  ensure_settings_file();
  check(!verbose_logging_enabled() && text(settings).find("verbose_logging") != std::string::npos && load_settings().scale == 150,
        "an older settings file gains the flag and keeps its values");
}

void test_menu_loads() {
  TempDir tmp;
  set_env("XDG_CONFIG_HOME", tmp.path);
  set_env("APPDATA", tmp.path);
  const fs::path factory = presets_dir() / "Factory Presets";
  write_bytes(factory / "Low.zgbkr", file_of(2));
  write_bytes(factory / "Deep" / "High.zgbkr", file_naming(4, 40));
  write_bytes(factory / "Deep" / "Highest.zgbkr", file_naming(5, 79));
  check(check_folder(presets_dir()) == 3, "all three were chosen");

  // One that cannot be read: a message with its name and the reason, and nothing changes.
  write_bytes(factory / "Broken.zgbkr", {'n', 'o'});
  test_quiet_logs();
  const std::string verbose = settings_to_json(Settings{}, true);
  check(write_file_atomic(config_dir() / "settings.json", verbose.data(), verbose.size()), "verbose logging on");
  check(save_settings(Settings{}) && verbose_logging_enabled(), "saving settings keeps the logging flag");
  std::error_code cleared;
  fs::remove_all(config_dir() / "logs", cleared);
  EditorContext context;
  context.diagnostics = std::make_shared<DiagnosticLog>();
  Editor editor(context);
  editor.tick(1.0);
  const auto before = write_patch(editor.preset());
  editor.open_preset_menu({200, 16, 300, 28});
  editor.library()->show_folder(factory);
  bool listed = false;
  for (const BrowserEntry& entry : editor.library()->entries())
    if (entry.name == "Broken") {
      listed = true;
      editor.library()->activate(entry);
      break;
    }
  check(listed, "the broken file is listed");
  editor.tick(1.1);
  editor.tick(1.5);
  {
    const fs::path logs = config_dir() / "logs";
    std::error_code ec;
    fs::directory_iterator it(logs, ec), end;
    std::vector<uint8_t> bytes;
    const bool found = !ec && it != end && read_file(it->path(), &bytes, 2 * 1024 * 1024 + 1024);
    const std::string log(bytes.begin(), bytes.end());
    check(found && log.find("preset browser open complete") != std::string::npos &&
              log.find("preset load failed") != std::string::npos && log.find("Broken.zgbkr") == std::string::npos,
          "diagnostics record events without preset filenames");
    {
      DiagnosticLog next_run;
      next_run.write("second run marker");
    }
    int count = 0, first = 0, second = 0;
    for (const auto& entry : fs::directory_iterator(logs, ec)) {
      std::vector<uint8_t> contents;
      if (!read_file(entry.path(), &contents, 2 * 1024 * 1024)) continue;
      const std::string text(contents.begin(), contents.end());
      ++count;
      first += text.find("preset load failed") != std::string::npos;
      second += text.find("second run marker") != std::string::npos;
      check(text.find("preset load failed") == std::string::npos || text.find("second run marker") == std::string::npos,
            "runs do not share a log file");
    }
    check(!ec && count == 2 && first == 1 && second == 1, "each run keeps its own log");
  }
  PopupMenu* notice = editor.menu();
  check(notice && notice->modal() && notice->items().size() == 1, "a notice with one button");
  if (!notice) return;
  check(notice->message().find("Broken.zgbkr") != std::string::npos &&
            notice->message().find("incomplete") != std::string::npos,
        "it names the file and the reason: " + notice->message());
  check(write_patch(editor.preset()) == before, "the patch is unchanged");
  const Rect ok = notice->item_rect(0);
  editor.press(ok.x + ok.w / 2, ok.y + ok.h / 2, MouseButton::Left, false, false, 2.0);
  editor.release(ok.x + ok.w / 2, ok.y + ok.h / 2, MouseButton::Left);
  editor.tick(2.5);
  editor.tick(3.0);
  check(!editor.menu_open(), "OK dismisses it");
}

void test_browser_close_hover() {
  TempDir tmp;
  set_env("XDG_CONFIG_HOME", tmp.path);
  set_env("APPDATA", tmp.path);
  save_preset(presets_dir() / "Folder" / "Test.zgbkr", fixture_patch(0), 0);
  Editor editor;
  editor.tick(1.0);
  for (int i = 0; i < 4; ++i) {
    const double t = 2.0 + i * 2.0;
    editor.open_preset_menu({});
    editor.library()->show_folder(presets_dir() / "Folder");
    editor.tick(t);
    editor.library()->host().browser_close();
    editor.tick(t + 0.01);
    editor.move(1, 1);  // the fading browser can become hovered again
    editor.tick(t + 0.5);
    editor.move(200, 200);  // must not touch the destroyed browser
    check(!editor.browser_open(), "browser closes safely after hovering during fade");
  }
}

}  // namespace

int main() {
  test_ideal_note();
  test_recommended_bpm();
  test_round_trip();
  test_refused();
  test_library();
  test_save();
  test_high_base();
  test_menu_loads();
  test_browser_close_hover();
  // To check a real library too, name its folder. It is only read.
  if (const char* folder = std::getenv("ZAAGBAKER_PRESET_LIBRARY")) {
    TempDir tmp;
    const fs::path copy = tmp.path / "zaagbaker" / "presets";
    fs::create_directories(copy);
    fs::copy(folder, copy, fs::copy_options::recursive);
    set_env("XDG_CONFIG_HOME", tmp.path);
    set_env("APPDATA", tmp.path);
    std::size_t files = 0;
    for (const auto& entry : fs::recursive_directory_iterator(copy)) {
      if (entry.path().extension() != fxp::kExtension) continue;
      std::string why;
      check(read_preset(entry.path(), nullptr, &why).has_value(), entry.path().string() + ": " + why);
      ++files;
    }
    std::printf("%zu files decoded, %d chosen in the browser\n", files, check_folder(copy));
  }
  std::printf(failures == 0 ? "preset library ALL OK\n" : "%d preset library FAILURE(S)\n", failures);
  return failures == 0 ? 0 : 1;
}
