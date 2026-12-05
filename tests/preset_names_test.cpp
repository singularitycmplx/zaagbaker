#include <chrono>
#include <filesystem>
#include <string>

#include "ui/preset_library.h"

int main() {
  namespace fs = std::filesystem;
  using namespace zaagbaker::ui;
  const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
  const fs::path folder = fs::temp_directory_path() / ("zaagbaker-names-" + std::to_string(stamp));
  fs::create_directory(folder);
  Patch patch;
  const std::string name = "A/B: 100% ✨ very long preset name here";
  patch.name = name.c_str();
  const fs::path file = preset_named_path(folder, name);
  bool ok = file.parent_path() == folder && preset_name_error(folder, name).empty();
  ok = ok && save_new_preset(file, patch, 0);
  const auto loaded = read_preset(file);
  ok = ok && loaded && loaded->name == name;
  ok = ok && !preset_name_error(folder, name).empty();
  ok = ok && !save_new_preset(file, patch, 0);
  const std::string special = ".CON / end. ";
  const auto other = preset_named_path(folder, special);
  patch.name = special.c_str();
  ok = ok && save_new_preset(other, patch, 0);
  const auto read = read_preset(other);
  ok = ok && read && read->name == special;
  fs::remove(file);
  fs::remove(other);
  fs::remove(folder);
  return ok ? 0 : 1;
}
