// The preset library: .zgbkr files in folders, under the user's configuration directory.
//
//   Linux:   $XDG_CONFIG_HOME/zaagbaker/presets   (default ~/.config/zaagbaker/presets)
//   Windows: %APPDATA%\ZAAGBAKER\presets
//
// The "Factory Presets" folder is written by the factory_presets build step. Any other folder or
// file in the library is the user's.
#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include "rack/patch.h"

namespace zaagbaker::ui {

struct PresetFile {
  std::string name;  // the file name without ".zgbkr"
  std::filesystem::path path;
};

struct PresetFolder {
  std::string name;
  std::filesystem::path path;
  std::vector<PresetFolder> folders;  // sorted by name
  std::vector<PresetFile> files;      // sorted by name
};

// The library's root folder (it may not exist yet).
std::filesystem::path presets_dir();

// The folder tree under `root`. Hidden entries are skipped; nesting is limited to a few levels.
PresetFolder scan_presets(const std::filesystem::path& root);

// The patch in a preset file. `base`, if given, receives the factory preset it came from; `why`,
// if nothing is returned, the reason.
std::optional<Patch> read_preset(const std::filesystem::path& file, int* base = nullptr, std::string* why = nullptr);

// Where the user's saved presets go: a folder of the library.
std::filesystem::path user_presets_dir();
// Whether a file is in the factory folder. Saving never writes there.
bool is_factory_preset(const std::filesystem::path& file);
// The file for a new preset of this name in `folder`: the name, or the name with " 2", " 3", ...
// if that file is taken.
std::filesystem::path unused_preset_file(const std::filesystem::path& folder, const std::string& name);
// The patch written to a preset file, with the factory preset it came from (folders are made).
bool save_preset(const std::filesystem::path& file, const Patch& patch, int base);
// A name as a portable UTF-8 file stem, escaping filesystem-forbidden characters.
std::string preset_file_stem(const char* name);
std::filesystem::path preset_named_path(const std::filesystem::path& folder, const std::string& name);
std::string preset_name_error(const std::filesystem::path& folder, const std::string& name,
                              const std::filesystem::path& current = {});
bool save_new_preset(const std::filesystem::path& file, const Patch& patch, int base);
bool duplicate_user_preset(const Patch& patch, int base, std::filesystem::path* saved, std::string* why);
bool is_user_preset_folder(const std::filesystem::path& folder);

}  // namespace zaagbaker::ui
