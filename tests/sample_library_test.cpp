#include "ui/sample_library.h"

#include <cassert>
#include <cstdlib>
#include <filesystem>
#include <fstream>

int main() {
  namespace fs = std::filesystem;
  const fs::path base = fs::temp_directory_path() / "zaagbaker-sample-library-test";
  fs::remove_all(base);
  fs::create_directories(base / "zaagbaker" / "samples" / "Drums");
#if defined(_WIN32)
  _putenv_s("XDG_CONFIG_HOME", "");
  _putenv_s("APPDATA", base.string().c_str());
#else
  setenv("XDG_CONFIG_HOME", base.c_str(), 1);
#endif
  const fs::path root = zaagbaker::ui::samples_dir();
  fs::create_directories(root / "Drums");
  std::ofstream(root / "Drums" / "Kick.WAV").put('x');
  std::ofstream(root / "ignore.txt").put('x');
  std::ofstream(root / ".hidden.wav").put('x');
  const auto tree = zaagbaker::ui::scan_samples(root);
  assert(tree.folders.size() == 1 && tree.folders[0].files.size() == 1);
  assert(tree.folders[0].files[0].name == "Kick");
  const auto ref = zaagbaker::ui::sample_reference(root / "Drums" / "Kick.WAV");
  assert(ref == "Drums/Kick.WAV");
  assert(zaagbaker::ui::resolve_sample_reference(ref) == root / "Drums" / "Kick.WAV");
  assert(zaagbaker::ui::resolve_sample_reference("../outside.wav").empty());
  fs::remove_all(base);
}
