// The skin's disk cache and the background loader.
//
// File layout (native byte order; it is a per-machine cache):
//   "ZBSK", u32 format, u64 key, u32 count,
//   count x { u16 name length, name, u32 width, u32 height, pixels },
//   u64 checksum of everything before it.
#include <algorithm>
#include <cstring>
#include <system_error>
#include <vector>

#include "ui/assets.h"
#include "ui/editor.h"
#include "ui/skin.h"
#include "ui/storage.h"

namespace zaagbaker::ui {
namespace fs = std::filesystem;
namespace {

constexpr uint32_t kFormat = 1;
constexpr uint32_t kMaxSide = 4096, kMaxImages = 4096, kMaxName = 128;
constexpr std::size_t kMaxFile = 128u << 20;
constexpr std::size_t kKeepFiles = 8;
constexpr std::uintmax_t kKeepBytes = 128u << 20;

// FNV-1a over 8-byte words (the tail byte by byte): fast enough for tens of megabytes.
uint64_t checksum(const uint8_t* p, std::size_t n) {
  uint64_t h = 1469598103934665603ull;
  std::size_t i = 0;
  for (; i + 8 <= n; i += 8) {
    uint64_t v;
    std::memcpy(&v, p + i, 8);
    h = (h ^ v) * 1099511628211ull;
  }
  for (; i < n; ++i) h = (h ^ p[i]) * 1099511628211ull;
  return h;
}

template <typename T>
void put(std::vector<uint8_t>& out, T v) {
  const auto* p = reinterpret_cast<const uint8_t*>(&v);
  out.insert(out.end(), p, p + sizeof v);
}

struct Reader {
  const uint8_t* p;
  std::size_t left;
  bool bytes(void* out, std::size_t n) {
    if (n > left) return false;
    if (n) std::memcpy(out, p, n);
    p += n;
    left -= n;
    return true;
  }
  template <typename T>
  bool get(T* v) {
    return bytes(v, sizeof *v);
  }
};

// What the layout of this size asks the skin for: where the panels and wells are and which
// sprite sizes there are. A skin cached before the layout changed must not be used.
uint64_t layout_hash(Size size) {
  Editor layout;
  layout.set_size(size);
  Hash h;
  SpriteNeeds needs;
  for (const bool classic : build_layouts()) {
    layout.set_classic(classic);
    for (const Page page : build_pages(classic)) {
      layout.show_page(page);
      layout.tick(0.0);
      layout.finish_page_motion();
      StaticScene scene;
      SpriteNeeds unused;
      layout.collect(scene, unused);
      for (const auto* rects : {&scene.panels, &scene.wells})
        for (const Rect& r : *rects) h.add(r.x).add(r.y).add(r.w).add(r.h);
    }
  }
  collect_needs(layout, needs);
  for (const auto* sizes : {&needs.buttons, &needs.pills, &needs.cards, &needs.wells})
    for (const auto& [w, height] : *sizes) h.add(w).add(height);
  for (const auto* sizes : {&needs.knobs, &needs.bars})
    for (const int v : *sizes) h.add(v);
  return h.value();
}

}  // namespace

uint64_t skin_key(const ThemeSpec& spec, int scale, Size size) {
  const std::string id = std::to_string(kBakeVersion) + "/" + kVariantName + "/" + std::to_string(assets_hash()) +
                         "/" + std::to_string(layout_hash(size)) + "/" + settings_to_json({spec, scale, size});
  return checksum(reinterpret_cast<const uint8_t*>(id.data()), id.size());
}

fs::path skin_cache_file(const fs::path& dir, uint64_t key) {
  static constexpr char kHex[] = "0123456789abcdef";
  std::string name = "skin-";
  for (int shift = 60; shift >= 0; shift -= 4) name += kHex[key >> shift & 15];
  return dir / (name + ".zbsk");
}

bool save_skin_cache(const fs::path& file, uint64_t key, const Skin& skin) {
  std::size_t total = 32;
  for (const auto& [name, img] : skin.images) total += name.size() + 16 + img.px.size() * 4;
  std::vector<uint8_t> out;
  out.reserve(total);
  out.insert(out.end(), {'Z', 'B', 'S', 'K'});
  put(out, kFormat);
  put(out, key);
  put(out, static_cast<uint32_t>(skin.images.size()));
  for (const auto& [name, img] : skin.images) {
    put(out, static_cast<uint16_t>(name.size()));
    out.insert(out.end(), name.begin(), name.end());
    put(out, static_cast<uint32_t>(img.w));
    put(out, static_cast<uint32_t>(img.h));
    const auto* p = reinterpret_cast<const uint8_t*>(img.px.data());
    out.insert(out.end(), p, p + img.px.size() * 4);
  }
  put(out, checksum(out.data(), out.size()));
  return write_file_atomic(file, out.data(), out.size());
}

bool load_skin_cache(const fs::path& file, uint64_t key, std::map<std::string, Image>* images) {
  images->clear();
  std::vector<uint8_t> in;
  if (!read_file(file, &in, kMaxFile) || in.size() < 28) return false;
  uint64_t stored_sum;
  std::memcpy(&stored_sum, in.data() + in.size() - 8, 8);
  if (checksum(in.data(), in.size() - 8) != stored_sum) return false;
  Reader r{in.data(), in.size() - 8};
  char magic[4];
  uint32_t format = 0, count = 0;
  uint64_t stored_key = 0;
  if (!r.bytes(magic, 4) || std::memcmp(magic, "ZBSK", 4) != 0) return false;
  if (!r.get(&format) || format != kFormat || !r.get(&stored_key) || stored_key != key) return false;
  if (!r.get(&count) || count > kMaxImages) return false;
  std::map<std::string, Image> out;
  for (uint32_t i = 0; i < count; ++i) {
    uint16_t len = 0;
    uint32_t w = 0, h = 0;
    if (!r.get(&len) || len == 0 || len > kMaxName) return false;
    std::string name(len, '\0');
    if (!r.bytes(name.data(), len) || !r.get(&w) || !r.get(&h)) return false;
    if (w == 0 || h == 0 || w > kMaxSide || h > kMaxSide || static_cast<std::size_t>(w) * h * 4 > r.left) return false;
    Image img(static_cast<int>(w), static_cast<int>(h));
    if (!r.bytes(img.px.data(), img.px.size() * 4)) return false;
    out.emplace(std::move(name), std::move(img));
  }
  if (r.left != 0) return false;
  *images = std::move(out);
  return true;
}

void prune_skin_cache(const fs::path& dir, std::size_t max_files, std::uintmax_t max_bytes) {
  struct Entry {
    fs::path path;
    fs::file_time_type time;
    std::uintmax_t size;
  };
  std::vector<Entry> files;
  std::error_code ec;
  for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
    // Only our own files are ever deleted.
    const std::string name = it->path().filename().string();
    if (name.rfind("skin-", 0) != 0 || it->path().extension() != ".zbsk") continue;
    std::error_code e1, e2;
    const auto time = it->last_write_time(e1);
    const auto size = it->file_size(e2);
    if (!e1 && !e2) files.push_back({it->path(), time, size});
  }
  std::sort(files.begin(), files.end(), [](const Entry& a, const Entry& b) { return a.time > b.time; });
  std::uintmax_t bytes = 0;
  for (std::size_t i = 0; i < files.size(); ++i) {
    bytes += files[i].size;
    // The newest file always stays.
    if (i > 0 && (i >= max_files || bytes > max_bytes)) fs::remove(files[i].path, ec);
  }
}

std::shared_ptr<const Skin> load_or_bake_skin(const ThemeSpec& spec, int scale, const fs::path& dir, bool* from_cache,
                                              Size size, const Skin* reuse) {
  if (from_cache) *from_cache = false;
  if (dir.empty()) return bake_skin(spec, scale, size, reuse);
  const uint64_t key = skin_key(spec, scale, size);
  const fs::path file = skin_cache_file(dir, key);
  std::map<std::string, Image> images;
  if (load_skin_cache(file, key, &images)) {
    if (from_cache) *from_cache = true;
    std::error_code ec;
    fs::last_write_time(file, fs::file_time_type::clock::now(), ec);  // recently used: keep it
    auto skin = std::make_shared<Skin>(*flat_skin(spec, scale, size));
    skin->images = std::move(images);
    return skin;
  }
  auto skin = bake_skin(spec, scale, size, reuse);
  if (save_skin_cache(file, key, *skin)) prune_skin_cache(dir, kKeepFiles, kKeepBytes);
  return skin;
}

SkinLoader::SkinLoader() : thread_([this] { run(); }) {}

SkinLoader::~SkinLoader() {
  {
    std::lock_guard<std::mutex> lock(mu_);
    stop_ = true;
  }
  cv_.notify_one();
  thread_.join();
}

void SkinLoader::request(const ThemeSpec& spec, int scale, bool use_disk, Size size) {
  {
    std::lock_guard<std::mutex> lock(mu_);
    pending_ = Request{spec, scale, use_disk, size};
  }
  cv_.notify_one();
}

std::shared_ptr<const Skin> SkinLoader::current() {
  std::lock_guard<std::mutex> lock(mu_);
  return current_;
}

void SkinLoader::run() {
  while (true) {
    Request req{};
    std::shared_ptr<const Skin> have;
    {
      std::unique_lock<std::mutex> lock(mu_);
      cv_.wait(lock, [this] { return stop_ || pending_.has_value(); });
      if (stop_) return;
      req = *pending_;
      pending_.reset();
      have = current_;
    }
    // An exception must not leave this thread: it would take the host down.
    try {
      const fs::path dir = req.use_disk ? cache_dir() : fs::path();
      if (have && have->theme.spec == req.spec && have->scale == req.scale && have->size == req.size) {
        // Already on screen (the last preview of a drag): only save it.
        if (!dir.empty()) {
          const uint64_t key = skin_key(req.spec, req.scale, req.size);
          if (save_skin_cache(skin_cache_file(dir, key), key, *have)) prune_skin_cache(dir, kKeepFiles, kKeepBytes);
        }
        continue;
      }
      auto skin = load_or_bake_skin(req.spec, req.scale, dir, nullptr, req.size, have.get());
      std::lock_guard<std::mutex> lock(mu_);
      current_ = std::move(skin);
    } catch (...) {
    }
  }
}

}  // namespace zaagbaker::ui
