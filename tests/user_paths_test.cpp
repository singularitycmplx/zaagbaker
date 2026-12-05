#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <vector>

#include "ui/storage.h"
#include "variant.h"

using namespace zaagbaker::ui;
namespace fs = std::filesystem;

struct FakePaths final : UserPaths {
  fs::path config_root() const override { return {}; }
  fs::path skin_cache_root() const override { return {}; }
};

int main() {
  FakePaths unavailable;
  for (auto location : {UserLocation::Config, UserLocation::Settings, UserLocation::Presets,
                        UserLocation::Samples, UserLocation::Previews, UserLocation::CommunitySession,
                        UserLocation::BrowserSettings, UserLocation::Logs, UserLocation::SkinCache,
                        UserLocation::SkippedVersion, UserLocation::DismissedAnnouncement})
    if (!unavailable.path(location).empty()) return 1;
  const auto root = fs::temp_directory_path() /
      ("zaagbaker-path-test-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  const auto config = root / "config", cache = root / "cache";
#if defined(_WIN32)
  _wputenv_s(L"APPDATA", config.c_str());
  _wputenv_s(L"LOCALAPPDATA", cache.c_str());
  const auto expected = config / zaagbaker::kFolderWindows;
  const auto expected_cache = cache / zaagbaker::kFolderWindows / "ui";
#else
  setenv("XDG_CONFIG_HOME", config.c_str(), 1);
  setenv("XDG_CACHE_HOME", cache.c_str(), 1);
  const auto expected = config / zaagbaker::kFolderLinux;
  const auto expected_cache = cache / zaagbaker::kFolderLinux / "ui";
#endif
  if (config_dir() != expected || cache_dir() != expected_cache) return 2;
  if (user_paths().path(UserLocation::Presets) != expected / "presets" ||
      user_paths().path(UserLocation::Samples) != expected / "samples" ||
      user_paths().path(UserLocation::Previews) != expected / "previews" ||
      user_paths().path(UserLocation::CommunitySession) != expected / "community-session") return 3;
  const auto file = user_paths().path(UserLocation::Settings);
  if (!write_file_atomic(file, "one", 3) || !write_file_atomic(file, "two", 3)) return 4;
  std::vector<uint8_t> bytes;
  if (!read_file(file, &bytes, 32) || std::string(bytes.begin(), bytes.end()) != "two") return 5;
#if !defined(_WIN32)
  setenv("XDG_CONFIG_HOME", "relative", 1);
  setenv("XDG_CACHE_HOME", "relative", 1);
  setenv("HOME", root.c_str(), 1);
  if (config_dir() != root / ".config" / zaagbaker::kFolderLinux ||
      cache_dir() != root / ".cache" / zaagbaker::kFolderLinux / "ui") return 6;
  unsetenv("HOME");
  if (!config_dir().empty() || !cache_dir().empty()) return 7;
#endif
  std::error_code ec;
  fs::remove(file, ec);
  fs::remove(expected, ec);
  fs::remove(config, ec);
  fs::remove(root, ec);
  return 0;
}
