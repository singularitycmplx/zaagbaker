// Writes the factory presets as .zgbkr files into a folder of the preset library. The build step
// `factory_presets` runs it on "Factory Presets"; it reads the factory data compiled into the
// plugin (presets_generated.h in ZAAGBAKER_PRESETS_DIR).
//
//   zaagbaker_write_presets <folder>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <set>
#include <string>
#include <vector>

#include "presets_generated.h"
#include "factory.h"
#include "rack/fxp.h"
#include "rack/legacy.h"
#include "ui/preset_library.h"
#include "ui/storage.h"

namespace fs = std::filesystem;

// Manifest mode: `zaagbaker_write_presets <root> <manifest>`. Each manifest line is
// "<preset index>TAB<path relative to root>", and that preset is written to that file.
static int write_manifest(const fs::path& root, const char* manifest) {
  std::FILE* in = std::fopen(manifest, "r");
  if (!in) {
    std::fprintf(stderr, "cannot read %s\n", manifest);
    return 1;
  }
  char line[1024];
  int written = 0;
  while (std::fgets(line, sizeof line, in)) {
    std::string text(line);
    while (!text.empty() && (text.back() == '\n' || text.back() == '\r')) text.pop_back();
    if (text.empty()) continue;
    const std::size_t tab = text.find('\t');
    if (tab == std::string::npos) {
      std::fprintf(stderr, "bad manifest line: %s\n", text.c_str());
      std::fclose(in);
      return 1;
    }
    const int i = std::atoi(text.substr(0, tab).c_str());
    const fs::path rel = text.substr(tab + 1);
    if (i < 0 || i >= zaagbaker::kPresetCount || rel.is_absolute() || rel.empty() ||
        rel.string().find("..") != std::string::npos) {
      std::fprintf(stderr, "bad manifest entry: %s\n", text.c_str());
      std::fclose(in);
      return 1;
    }
    const fs::path path = root / rel;
    std::error_code ec;
    fs::create_directories(path.parent_path(), ec);
    const std::vector<uint8_t> bytes = zaagbaker::fxp::encode(zaagbaker::legacy::from_preset(zaagbaker::kPresets[i]), i);
    if (!zaagbaker::ui::write_file_atomic(path, bytes.data(), bytes.size())) {
      std::fprintf(stderr, "cannot write %s\n", path.string().c_str());
      std::fclose(in);
      return 1;
    }
    ++written;
  }
  std::fclose(in);
  std::printf("wrote %d presets under %s\n", written, root.string().c_str());
  return 0;
}

int main(int argc, char** argv) {
  const fs::path root = zaagbaker::ui::user_paths().path(zaagbaker::ui::UserLocation::Presets);
  const fs::path default_folder = root.empty() ? fs::path() : root / "Factory Presets";
  if (argc == 2 && std::string(argv[1]) == "--factory-dir") {
    if (default_folder.empty()) return 1;
    std::printf("%s\n", default_folder.string().c_str());
    return 0;
  }
  if (argc == 3) return write_manifest(argv[1], argv[2]);
  if (argc != 2) {
    std::fprintf(stderr, "usage: zaagbaker_write_presets <folder> | <root> <manifest>\n");
    return 2;
  }
  const fs::path folder = *argv[1] ? fs::path(argv[1]) : default_folder;
  if (folder.empty()) { std::fprintf(stderr, "No user preset location is available.\n"); return 1; }
  std::error_code ec;
  fs::create_directories(folder, ec);
  if (ec) {
    std::fprintf(stderr, "cannot create %s\n", folder.string().c_str());
    return 1;
  }
  std::set<std::string> used;
  for (int i = 0; i < zaagbaker::kPresetCount; ++i) {
    const zaagbaker::ui::Patch patch = zaagbaker::legacy::from_preset(zaagbaker::kPresets[i]);
    const std::string stem = zaagbaker::ui::preset_file_stem(patch.name);
    std::string candidate = stem;
    for (int n = 2;; ++n) {
      std::string key = candidate;
      for (char& c : key) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
      if (used.insert(key).second) break;
      candidate = stem + " " + std::to_string(n);
    }
    const std::string filename = candidate + zaagbaker::fxp::kExtension;
    const fs::path path = folder / fs::path(std::u8string(filename.begin(), filename.end()));
    const std::vector<uint8_t> bytes = zaagbaker::fxp::encode(patch, i);
    if (!zaagbaker::ui::write_file_atomic(path, bytes.data(), bytes.size())) {
      std::fprintf(stderr, "cannot write %s\n", path.string().c_str());
      return 1;
    }
    std::printf("%s\n", path.string().c_str());
  }
  return 0;
}
