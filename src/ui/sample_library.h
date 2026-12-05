#pragma once

#include <filesystem>
#include <string>
#include <vector>

namespace zaagbaker::ui {

struct SampleFile {
  std::string name;
  std::filesystem::path path;
};
struct SampleFolder {
  std::string name;
  std::filesystem::path path;
  std::vector<SampleFolder> folders;
  std::vector<SampleFile> files;
};

// The WAV library lives under the user's plugin configuration directory.
std::filesystem::path samples_dir();
// Scan visible directories and WAV files, case-insensitively, with bounded nesting.
SampleFolder scan_samples(const std::filesystem::path& root);
// A stable, portable preset reference if `file` is inside the library.
std::string sample_reference(const std::filesystem::path& file);
std::filesystem::path resolve_sample_reference(const std::string& reference);

}  // namespace zaagbaker::ui
