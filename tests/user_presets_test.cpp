#include <chrono>
#include <cstdlib>
#include <filesystem>

#include "ui/editor.h"
#include "ui/storage.h"

int main() {
  using namespace zaagbaker::ui;
  namespace fs = std::filesystem;
  const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
  const fs::path base = fs::temp_directory_path() / ("zaagbaker-user-presets-" + std::to_string(stamp));
  fs::create_directory(base);
#if defined(_WIN32)
  _putenv_s("APPDATA", base.string().c_str());
#else
  setenv("XDG_CONFIG_HOME", base.string().c_str(), 1);
#endif
  Patch patch;
  patch.name = "Bass / Kick";
  patch.author = "original_creator";
  fs::path files[5];
  for (int i = 0; i < 4; ++i) {
    if (!duplicate_user_preset(patch, 0, &files[i], nullptr)) return 1;
    const auto saved = read_preset(files[i]);
    const std::string expected = std::string("Bass / Kick") + (i ? " (" + std::to_string(i + 1) + ")" : "");
    if (!saved || saved->name != expected || std::string(saved->author) != "original_creator" ||
        files[i].parent_path() != user_presets_dir()) return 2;
  }
  const auto previous = read_preset(files[3]);
  if (!previous || !duplicate_user_preset(*previous, 0, &files[4], nullptr)) return 7;
  const auto fifth = read_preset(files[4]);
  if (!fifth || std::string(fifth->name) != "Bass / Kick (5)") return 8;
  {
    int renders = 0;
    EditorContext ctx;
    ctx.render_local_preview = [&](const fs::path& preset, const Patch&, int) {
      ++renders;
      auto wav = preset; wav.replace_extension(".wav");
      const char data[] = "preview";
      return write_file_atomic(wav, data, sizeof data);
    };
    Editor editor(ctx);
    editor.open_preset_menu({});
    auto* browser = editor.library();
    browser->open_form(Form::LocalDuplicate);
    browser->input(0).set("Preview test");
    browser->submit();
    const fs::path first = user_presets_dir() / "Preview test.zgbkr";
    const fs::path first_wav = user_presets_dir() / "Preview test.wav";
    if (renders != 1 || !fs::exists(first) || !fs::exists(first_wav)) return 17;
    browser->save(false);
    if (renders != 2 || !fs::exists(first_wav)) return 18;
    browser->open_form(Form::LocalRename);
    browser->input(0).set("Preview renamed");
    browser->submit();
    const fs::path renamed = user_presets_dir() / "Preview renamed.zgbkr";
    const fs::path renamed_wav = user_presets_dir() / "Preview renamed.wav";
    if (renders != 2 || fs::exists(first_wav) || !fs::exists(renamed_wav)) return 19;
    fs::remove(renamed); fs::remove(renamed_wav);
  }
  {
    Editor editor;
    editor.open_preset_menu({});
    BrowserModel* browser = editor.library();
    if (!browser) return 3;
    const auto rows = browser->tree();
    bool user_root = false;
    for (const auto& row : rows)
      if (row.path == user_presets_dir() && row.name == "User Presets" && row.depth == 0 && row.presets == 5)
        user_root = true;
    if (!user_root) return 4;
    browser->show_folder(user_presets_dir());
    for (const auto& file : browser->local_files())
      if (file.author != "original_creator") return 9;
    browser->new_local_folder();
    browser->input(0).set("Bass / Heavy");
    browser->submit();
    const fs::path child = user_presets_dir() / "Bass %2F Heavy";
    if (!fs::is_directory(child) || browser->folder() != child || !browser->in_user_presets()) return 5;
    bool found = false;
    for (const auto& row : browser->tree())
      if (row.path == child && row.name == "Bass / Heavy" && row.depth == 1) found = true;
    if (!found) return 6;
    const fs::path nested = child / "Z.zgbkr";
    if (!save_preset(nested, patch, 0)) return 10;
    browser->activate({BrowserEntry::Kind::File, "Bass / Kick (5)", files[4], 0});
    editor.tick(1.0);
    browser->step_preset(1);
    editor.tick(2.0);
    if (std::string(editor.preset().name) != "Z") return 11;
    browser->step_preset(1);
    editor.tick(3.0);
    if (std::string(editor.preset().name) != "Bass / Kick") return 12;
    browser->step_preset(-1);
    editor.tick(4.0);
    if (std::string(editor.preset().name) != "Z") return 13;
    const fs::path installed_a = presets_dir() / "Factory Presets" / "A";
    const fs::path installed_b = presets_dir() / "Factory Presets" / "B";
    const fs::path file_a = installed_a / "First.zgbkr", file_b = installed_b / "Second.zgbkr";
    if (!save_preset(file_a, patch, 0) || !save_preset(file_b, patch, 0)) return 14;
    browser->show_folder(installed_a);
    browser->activate({BrowserEntry::Kind::File, "First", file_a, 0});
    editor.tick(5.0);
    browser->step_preset(1);
    editor.tick(6.0);
    if (std::string(editor.preset().name) != "Second") return 15;
    browser->step_preset(1);
    editor.tick(7.0);
    if (std::string(editor.preset().name) != "First") return 16;
    fs::remove(file_a); fs::remove(file_b);
    fs::remove(installed_a); fs::remove(installed_b); fs::remove(installed_a.parent_path());
    fs::remove(nested);
    fs::remove(child);
  }
  for (const auto& file : files) fs::remove(file);
  fs::remove(user_presets_dir());
  fs::remove(presets_dir());
  fs::remove(config_dir() / "community-installation-id");
  fs::remove(config_dir());
  fs::remove(base);
  return 0;
}
