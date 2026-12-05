#include "ui/preview_cache.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <system_error>

#include "ui/preview_audio.h"
#include "ui/storage.h"

namespace zaagbaker::ui {
namespace fs = std::filesystem;
namespace {

constexpr char kShapeMagic[4] = {'Z', 'P', 'S', '1'};

uint64_t fnv(const std::string& text) {
  uint64_t h = 1469598103934665603ull;
  for (const unsigned char c : text) h = (h ^ c) * 1099511628211ull;
  return h;
}

bool safe_key(const std::string& key) {
  if (key.empty() || key.size() > 64) return false;
  return std::all_of(key.begin(), key.end(), [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || c == '-'; });
}

}  // namespace

fs::path PreviewCache::default_dir() {
  return user_paths().path(UserLocation::Previews);
}

fs::path PreviewCache::path(const std::string& key, const char* extension) const {
  if (dir_.empty() || !safe_key(key)) return {};
  return dir_ / (key + extension);
}

std::string PreviewCache::community_key(long long id, int preview_ms) {
  return "c" + std::to_string(id) + "-" + std::to_string(preview_ms);
}

std::string PreviewCache::file_key(const fs::path& file) {
  std::error_code ec;
  const auto size = fs::file_size(file, ec);
  if (ec) return {};
  const auto time = fs::last_write_time(file, ec);
  if (ec) return {};
  char text[40];
  const std::string where = file.lexically_normal().generic_string() + "|" + std::to_string(size) + "|" +
                            std::to_string(time.time_since_epoch().count());
  std::snprintf(text, sizeof text, "f%016llx", static_cast<unsigned long long>(fnv(where)));
  return text;
}

bool PreviewCache::load_audio(const std::string& key, std::vector<uint8_t>* out) const {
  const fs::path file = path(key, ".audio");
  return !file.empty() && read_file(file, out, kMaxAudio) && !out->empty();
}

void PreviewCache::store_audio(const std::string& key, const void* data, std::size_t size) const {
  const fs::path file = path(key, ".audio");
  if (file.empty() || !size || size > kMaxAudio) return;
  std::error_code ec;
  fs::create_directories(dir_, ec);
  if (write_file_atomic(file, data, size)) prune();
}

bool PreviewCache::load_shape(const std::string& key, std::vector<uint8_t>* out) const {
  const fs::path file = path(key, ".shape");
  std::vector<uint8_t> bytes;
  if (file.empty() || !read_file(file, &bytes, 1024)) return false;
  if (bytes.size() != sizeof kShapeMagic + kPreviewShape || std::memcmp(bytes.data(), kShapeMagic, sizeof kShapeMagic)) return false;
  out->assign(bytes.begin() + sizeof kShapeMagic, bytes.end());
  return true;
}

void PreviewCache::store_shape(const std::string& key, const std::vector<uint8_t>& shape) const {
  const fs::path file = path(key, ".shape");
  if (file.empty() || shape.size() != kPreviewShape) return;
  std::vector<uint8_t> bytes(kShapeMagic, kShapeMagic + sizeof kShapeMagic);
  bytes.insert(bytes.end(), shape.begin(), shape.end());
  std::error_code ec;
  fs::create_directories(dir_, ec);
  write_file_atomic(file, bytes.data(), bytes.size());
}

void PreviewCache::prune(std::size_t max_files, std::uintmax_t max_bytes) const {
  if (dir_.empty()) return;
  struct Entry {
    fs::path path;
    fs::file_time_type time;
    std::uintmax_t size;
  };
  std::vector<Entry> all;
  std::uintmax_t total = 0;
  std::error_code ec;
  for (fs::directory_iterator it(dir_, ec), end; !ec && it != end; it.increment(ec)) {
    std::error_code e;
    if (!it->is_regular_file(e) || e) continue;
    const std::string ext = it->path().extension().string();
    if (ext != ".audio" && ext != ".shape") continue;  // only what this cache wrote
    const auto size = it->file_size(e);
    const auto time = it->last_write_time(e);
    if (e) continue;
    all.push_back({it->path(), time, size});
    total += size;
  }
  if (all.size() <= max_files && total <= max_bytes) return;
  std::sort(all.begin(), all.end(), [](const Entry& a, const Entry& b) { return a.time < b.time; });
  std::size_t count = all.size();
  for (const Entry& e : all) {
    if (count <= max_files && total <= max_bytes) break;
    std::error_code r;
    if (fs::remove(e.path, r) && !r) {
      --count;
      total -= e.size;
    }
  }
}

}  // namespace zaagbaker::ui
