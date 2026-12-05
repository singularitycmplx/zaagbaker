#include <cstring>
#include <fstream>
#include <chrono>
#include <filesystem>
#include <string>
#include <vector>

#include "ui/factory_assets.h"
#include "wavetables.h"
#include "ui/factory_install.h"
#include "ui/preset_library.h"
#include "ui/storage.h"

using namespace zaagbaker::ui;
namespace fs = std::filesystem;

int main() {
  const fs::path root = fs::temp_directory_path() /
      ("zaag-factory-test-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  std::error_code ec;
  fs::create_directories(root, ec);
  if (ec || install_factory_library({})) return 1;
  {
    // Wavetables: extracted once, loaded from the file, restored if deleted, never overwritten.
    const fs::path tables = root / "wavetable-config";
    const fs::path file = UserPaths::under_config(tables, UserLocation::Wavetables);
    if (install_wavetables({}) || !install_wavetables(tables) || fs::file_size(file) != zaagbaker::kWavetableFileSize) return 20;
    std::size_t size = 0;
    const unsigned char* data = zaagbaker::embedded_wavetables(size);
    if (std::memcmp(zaagbaker::wavetables().amp, data + 20, sizeof(zaagbaker::WavetableBank::amp)) != 0) return 21;
    fs::remove(file);
    if (!install_wavetables(tables) || !fs::exists(file)) return 22;
    std::ofstream(file, std::ios::binary | std::ios::trunc) << "damaged";
    if (install_wavetables(tables) || fs::file_size(file) != 7) return 23;
  }
  const auto factory = root / "presets" / "Factory Presets";
  const auto first = factory / "KICKS A" / "Narwhal on Adderall.zgbkr";
  const auto marker = UserPaths::under_config(root, UserLocation::FactorySetupMarker);
  if (!install_factory_library(root) || !fs::exists(marker) || !read_preset(first)) return 2;
  int presets = 0, previews = 0;
  for (const auto& file : fs::recursive_directory_iterator(factory)) {
    if (file.path().extension() == ".zgbkr") {
      ++presets;
      auto preview = file.path();
      preview.replace_extension(".mp3");
      if (!fs::is_regular_file(preview)) return 10;
    }
    if (file.path().extension() == ".mp3") ++previews;
  }
  if (presets != 80 || previews != 80) return 3;
  std::size_t asset_count = 0;
  const auto* assets = factory_assets(asset_count);
  if (!assets || asset_count != 160) return 11;
  for (std::size_t i = 0; i < asset_count; ++i) {
    const std::string name = assets[i].relative_path;
    std::vector<uint8_t> installed, embedded;
    for (std::size_t part = 0; part < assets[i].count; ++part)
      embedded.insert(embedded.end(), assets[i].parts[part].data,
                      assets[i].parts[part].data + assets[i].parts[part].size);
    if (!read_file(factory / fs::path(std::u8string(name.begin(), name.end())), &installed, 4 * 1024 * 1024) ||
        installed != embedded) return 12;
  }
  // Existing files survive a retry, and a completed setup does not recreate deleted files.
  if (!write_file_atomic(first, "user-data", 9)) return 4;
  fs::remove(marker, ec);
  if (!install_factory_library(root)) return 5;
  std::vector<uint8_t> bytes;
  if (!read_file(first, &bytes, 100) || std::string(bytes.begin(), bytes.end()) != "user-data") return 6;
  fs::remove(first, ec);
  if (!install_factory_library(root) || fs::exists(first)) return 7;
  // A destination blocked by a directory fails without writing a marker, then retries later.
  const auto second = root / "other";
  const auto blocked = second / "presets" / "Factory Presets" / "KICKS A" / "Narwhal on Adderall.zgbkr";
  fs::create_directories(blocked, ec);
  if (ec || install_factory_library(second) || fs::exists(UserPaths::under_config(second, UserLocation::FactorySetupMarker))) return 8;
  fs::remove(blocked, ec);
  if (!install_factory_library(second) || !read_preset(blocked)) return 9;
  fs::remove_all(root, ec);  // only this test's uniquely named temporary directory
  return 0;
}
