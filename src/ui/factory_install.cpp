#include "ui/factory_install.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <system_error>
#include <vector>

#if defined(_WIN32)
#include <windows.h>
#include <process.h>
#else
#include <unistd.h>
#endif

#include "ui/factory_assets.h"
#include "ui/storage.h"
#include "wavetables.h"

namespace zaagbaker::ui {
namespace fs = std::filesystem;
namespace {

bool install_file(const fs::path& dest, const FactoryAsset& asset) {
  std::error_code ec;
  if (fs::exists(dest, ec)) return !ec && fs::is_regular_file(dest, ec) && !ec;  // never replace existing files
  if (ec) return false;
  fs::create_directories(dest.parent_path(), ec);
  if (ec) return false;
  static std::atomic<unsigned> sequence{0};
#if defined(_WIN32)
  const auto pid = _getpid();
#else
  const auto pid = getpid();
#endif
  const auto ticks = std::chrono::steady_clock::now().time_since_epoch().count();
  fs::path temp = dest;
  temp += ".install-" + std::to_string(pid) + "-" + std::to_string(ticks) + "-" + std::to_string(sequence++);
#if defined(_WIN32)
  std::FILE* file = _wfopen(temp.c_str(), L"wbx");
#else
  std::FILE* file = std::fopen(temp.c_str(), "wbx");
#endif
  if (!file) return false;
  bool ok = true;
  for (std::size_t i = 0; i < asset.count && ok; ++i)
    ok = std::fwrite(asset.parts[i].data, 1, asset.parts[i].size, file) == asset.parts[i].size;
  ok = std::fclose(file) == 0 && ok;
  if (ok) {
#if defined(_WIN32)
    // MoveFileW fails when the destination already exists; it never replaces a user's file.
    ok = MoveFileW(temp.c_str(), dest.c_str()) != 0;
#else
    // A hard link publishes the completed file atomically and fails if another instance won.
    fs::create_hard_link(temp, dest, ec);
    ok = !ec;
#endif
    if (!ok) { ec.clear(); ok = fs::is_regular_file(dest, ec) && !ec; }
  }
  fs::remove(temp, ec);
  return ok;
}
}

bool install_wavetables(const fs::path& config_root) {
  std::size_t size = 0;
  const unsigned char* data = embedded_wavetables(size);
  if (config_root.empty() || size == 0) return false;
  const fs::path file = UserPaths::under_config(config_root, UserLocation::Wavetables);
  const FactoryAssetPart part{data, size};
  if (!install_file(file, FactoryAsset{"", &part, 1})) return false;
  std::error_code ec;
  if (fs::file_size(file, ec) != kWavetableFileSize || ec) return false;
  std::ifstream in(file, std::ios::binary);
  std::vector<char> bytes(kWavetableFileSize);
  if (!in.read(bytes.data(), static_cast<std::streamsize>(bytes.size()))) return false;
  return publish_wavetables(bytes.data(), bytes.size());
}

bool install_factory_library(const fs::path& config_root) {
  if (config_root.empty()) return false;
  const fs::path marker = UserPaths::under_config(config_root, UserLocation::FactorySetupMarker);
  std::error_code ec;
  if (fs::exists(marker, ec)) return !ec;
  if (ec) return false;
  const fs::path presets = UserPaths::under_config(config_root, UserLocation::Presets);
  const fs::path factory = presets / "Factory Presets";
  std::size_t count = 0;
  const FactoryAsset* assets = factory_assets(count);
  if (!assets || count == 0) return false;
  for (std::size_t i = 0; i < count; ++i) {
    const std::string name = assets[i].relative_path;
    const fs::path relative(std::u8string(name.begin(), name.end()));
    if (relative.empty() || relative.is_absolute() || relative.has_root_name()) return false;
    for (const auto& part : relative) if (part == ".." || part == ".") return false;
    if (!install_file(factory / relative, assets[i])) return false;
  }
  static constexpr char kDone[] = "factory-library-v1\n";
  return write_file_atomic(marker, kDone, sizeof(kDone) - 1);
}
}
