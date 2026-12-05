// Previews kept on this machine so they are fetched, decoded and measured once:
//
//   <config>/previews/<key>.audio   the preview as it came (MP3, or WAV from older uploads)
//   <config>/previews/<key>.shape   the picture drawn for it (kPreviewShape values)
//
// Keys say what they belong to: "c<id>-<ms>" for a community preset (a preset rendered again
// changes its length, so it gets a new key), "f<hash>" for a library preset's own preview file
// (the hash covers its path, size and time). The cache is only a copy: a missing, damaged or
// unwritable folder costs time, nothing else. Without a folder every call does nothing.
#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace zaagbaker::ui {

class PreviewCache {
 public:
  static constexpr std::size_t kMaxFiles = 2000;
  static constexpr std::uintmax_t kMaxBytes = 256u << 20;
  static constexpr std::size_t kMaxAudio = 4u << 20;

  PreviewCache() = default;
  explicit PreviewCache(std::filesystem::path dir) : dir_(std::move(dir)) {}
  // <config>/previews, or empty if the platform gives no location.
  static std::filesystem::path default_dir();

  bool enabled() const { return !dir_.empty(); }
  const std::filesystem::path& dir() const { return dir_; }

  bool load_audio(const std::string& key, std::vector<uint8_t>* out) const;
  void store_audio(const std::string& key, const void* data, std::size_t size) const;
  bool load_shape(const std::string& key, std::vector<uint8_t>* out) const;
  void store_shape(const std::string& key, const std::vector<uint8_t>& shape) const;

  static std::string community_key(long long id, int preview_ms);
  // For a preview file of the library; empty if it cannot be read.
  static std::string file_key(const std::filesystem::path& file);

  // Deletes the least recently written files beyond the limits.
  void prune(std::size_t max_files = kMaxFiles, std::uintmax_t max_bytes = kMaxBytes) const;

 private:
  std::filesystem::path path(const std::string& key, const char* extension) const;
  std::filesystem::path dir_;
};

}  // namespace zaagbaker::ui
