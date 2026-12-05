// Preset files (.zgbkr): the VST 2 preset container, a big-endian header and one chunk. The chunk
// is this plugin's own: "ZGF7", a little-endian base index and author byte length, UTF-8 author,
// then the patch bytes of rack/patch_io.h. Older chunks do not carry an author.
//
//   0   "CcnK"        file magic
//   4   byte size    big endian: everything after this field
//   8   "FPCh"        chunk preset
//   12  version       1
//   16  fxID          "ZGBK"
//   20  fxVersion     1
//   24  program count 1
//   28  name          28 bytes, zero padded (the patch's name)
//   56  chunk size   big endian
//   60  chunk
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "factory.h"
#include "rack/legacy.h"
#include "rack/patch_io.h"

namespace zaagbaker::fxp {

inline constexpr const char* kExtension = ".zgbkr";
inline constexpr std::size_t kHeaderSize = 60;

namespace detail {

inline void put_be(std::vector<uint8_t>& out, uint32_t v) {
  for (int s = 24; s >= 0; s -= 8) out.push_back(static_cast<uint8_t>(v >> s));
}
inline void put_le(std::vector<uint8_t>& out, uint32_t v) {
  for (int s = 0; s <= 24; s += 8) out.push_back(static_cast<uint8_t>(v >> s));
}
inline uint32_t get_be(const uint8_t* p) {
  return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | uint32_t(p[3]);
}
inline uint32_t get_le(const uint8_t* p) {
  return uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24);
}
inline bool has_tag(const uint8_t* p, const char* tag) { return std::memcmp(p, tag, 4) == 0; }

// Patch names are kept as pointers: each distinct name lives for the whole run.
inline const char* stable_name(const std::string& s) {
  static std::mutex mu;
  static std::set<std::string> names;
  std::lock_guard<std::mutex> lock(mu);
  return names.insert(s).first->c_str();
}

}  // namespace detail

struct Decoded {
  ui::Patch patch;
  int base = 0;  // the factory preset the patch was saved from
};

// The bytes of a preset file holding this patch. `base` is the factory preset its unsaved
// settings (oscillator waves and the like) come from.
inline std::vector<uint8_t> encode(const ui::Patch& patch, int base) {
  const std::string author = patch.author ? patch.author : "";
  std::vector<uint8_t> chunk{'Z', 'G', 'F', static_cast<uint8_t>(author.empty() ? '8' : '9')};
  detail::put_le(chunk, static_cast<uint32_t>(base));
  if (!author.empty()) {
    const std::size_t author_bytes = std::min<std::size_t>(author.size(), 128);
    detail::put_le(chunk, static_cast<uint32_t>(author_bytes));
    chunk.insert(chunk.end(), author.begin(), author.begin() + static_cast<std::ptrdiff_t>(author_bytes));
  }
  const std::vector<uint8_t> body = ui::write_patch(patch);
  chunk.insert(chunk.end(), body.begin(), body.end());

  std::vector<uint8_t> out{'C', 'c', 'n', 'K'};
  detail::put_be(out, static_cast<uint32_t>(kHeaderSize - 8 + chunk.size()));
  out.insert(out.end(), {'F', 'P', 'C', 'h'});
  detail::put_be(out, 1);
  out.insert(out.end(), {'Z', 'G', 'B', 'K'});
  detail::put_be(out, 1);
  detail::put_be(out, 1);
  char name[28] = {};
  const std::string full_name = patch.name ? patch.name : "";
  std::size_t name_bytes = std::min(full_name.size(), sizeof name - 1);
  if (name_bytes < full_name.size())
    while (name_bytes && (static_cast<unsigned char>(full_name[name_bytes]) & 0xc0) == 0x80) --name_bytes;
  std::memcpy(name, full_name.data(), name_bytes);
  out.insert(out.end(), name, name + sizeof name);
  detail::put_be(out, static_cast<uint32_t>(chunk.size()));
  out.insert(out.end(), chunk.begin(), chunk.end());
  return out;
}

// The patch in a preset file. Nothing if the bytes are not a file of this plugin, or are cut off
// or damaged; `why`, if given, then says which, for the user to read.
inline std::optional<Decoded> decode(const std::vector<uint8_t>& file, std::string* why = nullptr) {
  auto refuse = [why](const char* reason) -> std::optional<Decoded> {
    if (why) *why = reason;
    return std::nullopt;
  };
  constexpr const char* kForeign = "It is not a preset of this plugin.";
  constexpr const char* kCut = "The file is incomplete.";
  if (file.size() < kHeaderSize + 8) return refuse(kCut);
  const uint8_t* f = file.data();
  if (!detail::has_tag(f, "CcnK") || !detail::has_tag(f + 8, "FPCh") || !detail::has_tag(f + 16, "ZGBK"))
    return refuse(kForeign);
  const uint32_t size = detail::get_be(f + 56);
  if (size < 8 || size > file.size() - kHeaderSize) return refuse(kCut);
  const uint8_t* chunk = f + kHeaderSize;
  const bool with_author = detail::has_tag(chunk, "ZGF7") || detail::has_tag(chunk, "ZGF9");
  const int version = (detail::has_tag(chunk, "ZGF8") || detail::has_tag(chunk, "ZGF9")) ? 11
                       : detail::has_tag(chunk, "ZGF7") ? 10
                       : detail::has_tag(chunk, "ZGF6") ? 10
                       : detail::has_tag(chunk, "ZGF5") ? 9
                       : detail::has_tag(chunk, "ZGF4") ? 8
                      : detail::has_tag(chunk, "ZGF3") ? 7
                      : detail::has_tag(chunk, "ZGF2") ? 6
                      : detail::has_tag(chunk, "ZGF1") ? 5
                                                       : 0;
  if (!version) return refuse("This version of the plugin cannot read its format.");
  if (version < 7) return refuse("This preset requires an unavailable older preset bank.");
  const uint32_t base =
      std::min(detail::get_le(chunk + 4), static_cast<uint32_t>(kPresetCount - 1));

  Decoded d;
  d.base = static_cast<int>(base);
  d.patch = legacy::factory_patch(d.base);
  std::size_t body = 8;
  if (with_author) {
    if (size < 12) return refuse(kCut);
    const uint32_t length = detail::get_le(chunk + 8);
    if (length > 128 || length > size - 12) return refuse("Its author metadata is damaged.");
    const std::string author(reinterpret_cast<const char*>(chunk + 12), length);
    if (author.find('\0') != std::string::npos) return refuse("Its author metadata is damaged.");
    d.patch.author = detail::stable_name(author);
    body = 12 + length;
  }
  if (!ui::read_patch(d.patch, chunk + body, size - body, version)) return refuse("Its settings are damaged.");
  const char* name = reinterpret_cast<const char*>(f + 28);
  d.patch.name = detail::stable_name(std::string(name, strnlen(name, 28)));
  return d;
}

}  // namespace zaagbaker::fxp
