#include "ui/preset_library.h"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <system_error>
#include <vector>

#include "rack/fxp.h"
#include "ui/storage.h"

namespace zaagbaker::ui {
namespace {

namespace fs = std::filesystem;

std::string utf8(const fs::path& path) {
  const auto s = path.u8string();
  return std::string(s.begin(), s.end());
}

constexpr int kMaxDepth = 6;
constexpr std::size_t kMaxFileBytes = 4 * 1024 * 1024;

std::string lower(std::string s) {
  std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return s;
}

std::string display_stem(const std::string& stem) {
  std::string out;
  auto hex = [](char c) -> int {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
  };
  for (std::size_t i = 0; i < stem.size(); ++i) {
    if (stem[i] == '%' && i + 2 < stem.size()) {
      const int hi = hex(stem[i + 1]), lo = hex(stem[i + 2]);
      if (hi >= 0 && lo >= 0) {
        const char c = static_cast<char>(hi * 16 + lo);
        if (c != '\0') {
          out.push_back(c);
          i += 2;
          continue;
        }
      }
    }
    out.push_back(stem[i]);
  }
  return out;
}

void scan_into(const fs::path& dir, int depth, PresetFolder& out) {
  std::error_code ec;
  fs::directory_iterator it(dir, ec), end;
  if (ec) return;
  for (; it != end; it.increment(ec)) {
    if (ec) break;
    const fs::path path = it->path();
    const std::string name = utf8(path.filename());
    if (name.empty() || name[0] == '.') continue;
    std::error_code type_ec;
    if (it->is_directory(type_ec) && !type_ec) {
      if (depth >= kMaxDepth) continue;
      PresetFolder sub;
      sub.name = display_stem(name);
      sub.path = path;
      scan_into(path, depth + 1, sub);
      out.folders.push_back(std::move(sub));
    } else if (it->is_regular_file(type_ec) && !type_ec && path.extension() == fxp::kExtension) {
      out.files.push_back({display_stem(utf8(path.stem())), path});
    }
  }
  std::sort(out.folders.begin(), out.folders.end(),
             [](const PresetFolder& a, const PresetFolder& b) {
               const auto x = lower(a.name), y = lower(b.name);
               return x == y ? a.path < b.path : x < y;
             });
  std::sort(out.files.begin(), out.files.end(),
             [](const PresetFile& a, const PresetFile& b) {
               const auto x = lower(a.name), y = lower(b.name);
               return x == y ? a.path < b.path : x < y;
             });
}

}  // namespace

fs::path presets_dir() {
  return user_paths().path(UserLocation::Presets);
}

PresetFolder scan_presets(const fs::path& root) {
  PresetFolder tree;
  tree.name = utf8(root.filename());
  tree.path = root;
  if (!root.empty()) scan_into(root, 0, tree);
  return tree;
}

fs::path user_presets_dir() {
  const fs::path root = presets_dir();
  return root.empty() ? root : root / "User Presets";
}

bool is_user_preset_folder(const fs::path& folder) {
  const fs::path root = user_presets_dir();
  if (root.empty() || folder.empty()) return false;
  std::error_code ec;
  const fs::path base = fs::weakly_canonical(root, ec);
  if (ec) return false;
  const fs::path actual = fs::weakly_canonical(folder, ec);
  if (ec) return false;
  const fs::path relative = actual.lexically_relative(base);
  return !relative.empty() && *relative.begin() != "..";
}

bool is_factory_preset(const fs::path& file) {
  const fs::path rel = file.lexically_normal().lexically_relative((presets_dir() / "Factory Presets").lexically_normal());
  return !rel.empty() && *rel.begin() != "..";
}

fs::path unused_preset_file(const fs::path& folder, const std::string& name) {
  const std::string stem = name.empty() ? "Untitled" : name;
  for (int n = 1;; ++n) {
    const std::string candidate = n == 1 ? stem : stem + " " + std::to_string(n);
    const std::string filename = candidate + fxp::kExtension;
    const fs::path file = folder / fs::path(std::u8string(filename.begin(), filename.end()));
    std::error_code ec;
    if (!fs::exists(file, ec)) return file;
  }
}

bool save_preset(const fs::path& file, const Patch& patch, int base) {
  std::error_code ec;
  fs::create_directories(file.parent_path(), ec);
  if (ec) return false;
  const std::vector<uint8_t> bytes = fxp::encode(patch, base);
  return write_file_atomic(file, bytes.data(), bytes.size());
}

std::string preset_file_stem(const char* name) {
  std::string out;
  constexpr char hex[] = "0123456789ABCDEF";
  const char* first = name ? name : "";
  for (const char* c = first; *c; ++c) {
    const unsigned char u = static_cast<unsigned char>(*c);
    if (u < 32 || *c == '%' || *c == '<' || *c == '>' || *c == ':' || *c == '"' ||
        *c == '/' || *c == '\\' || *c == '|' || *c == '?' || *c == '*' ||
        (c == first && *c == '.') || ((*c == ' ' || *c == '.') && c[1] == '\0')) {
      out.push_back('%');
      out.push_back(hex[u >> 4]);
      out.push_back(hex[u & 15]);
    } else {
      out.push_back(*c);
    }
  }
  if (std::string(first).find_first_not_of(' ') == std::string::npos) return "Untitled";
  const std::string device = lower(out.substr(0, out.find('.')));
  if (device == "con" || device == "prn" || device == "aux" || device == "nul" ||
      (device.size() == 4 && (device.substr(0, 3) == "com" || device.substr(0, 3) == "lpt") &&
       device[3] >= '1' && device[3] <= '9')) {
    const unsigned char c = static_cast<unsigned char>(out[0]);
    out.replace(0, 1, std::string("%") + hex[c >> 4] + hex[c & 15]);
  }
  return out;
}

fs::path preset_named_path(const fs::path& folder, const std::string& name) {
  const std::string filename = preset_file_stem(name.c_str()) + fxp::kExtension;
  return folder / fs::path(std::u8string(filename.begin(), filename.end()));
}

std::string preset_name_error(const fs::path& folder, const std::string& name, const fs::path& current) {
  if (folder.empty()) return "The preset folder is unavailable.";
  if (name.find_first_not_of(' ') == std::string::npos) return "Enter a preset name.";
  const fs::path path = preset_named_path(folder, name);
  const std::string filename = utf8(path.filename());
  if (filename.size() > 240) return "The name is too long for a filename.";
  std::error_code ec;
  fs::directory_iterator it(folder, ec), end;
  if (ec == std::errc::no_such_file_or_directory) return {};
  if (ec && ec != std::errc::no_such_file_or_directory) return "The preset folder cannot be read.";
  for (; !ec && it != end; it.increment(ec)) {
    if (lower(utf8(it->path().filename())) != lower(filename)) continue;
    if (!current.empty() && it->path() == current && it->path() == path) return "Choose a different name.";
    return "A preset with that filename already exists in this folder.";
  }
  return ec ? "The preset folder cannot be read." : std::string();
}

bool save_new_preset(const fs::path& file, const Patch& patch, int base) {
  std::error_code ec;
  fs::create_directories(file.parent_path(), ec);
  if (ec) return false;
#if defined(_WIN32)
  std::FILE* f = _wfopen(file.c_str(), L"wbx");
#else
  std::FILE* f = std::fopen(file.c_str(), "wbx");
#endif
  if (!f) return false;
  const auto bytes = fxp::encode(patch, base);
  bool ok = std::fwrite(bytes.data(), 1, bytes.size(), f) == bytes.size();
  ok = std::fclose(f) == 0 && ok;
  if (!ok) fs::remove(file, ec);
  return ok;
}

bool duplicate_user_preset(const Patch& patch, int base, fs::path* saved, std::string* why) {
  const fs::path folder = user_presets_dir();
  if (folder.empty()) { if (why) *why = "The preset folder is unavailable."; return false; }
  std::string name = patch.name && *patch.name ? patch.name : "Untitled";
  std::string stem = name;
  uint64_t first_suffix = 2;
  const auto bracket = name.rfind(" (");
  if (bracket != std::string::npos && name.back() == ')' && bracket + 2 < name.size() - 1 &&
      std::all_of(name.begin() + static_cast<std::ptrdiff_t>(bracket + 2), name.end() - 1,
                  [](unsigned char c) { return std::isdigit(c); })) {
    const std::string number = name.substr(bracket + 2, name.size() - bracket - 3);
    if (number.size() <= 9) {
      const unsigned long value = std::stoul(number);
      if (value >= 2) { stem.erase(bracket); first_suffix = value + 1; }
    }
  }
  for (uint64_t n = 1; n != 0; n = n == 1 ? first_suffix : n + 1) {
    const std::string candidate = n == 1 ? name : stem + " (" + std::to_string(n) + ")";
    const std::string error = preset_name_error(folder, candidate);
    if (!error.empty()) {
      if (error == "A preset with that filename already exists in this folder.") continue;
      if (why) *why = error;
      return false;
    }
    const fs::path target = preset_named_path(folder, candidate);
    Patch copy = patch;
    copy.name = fxp::detail::stable_name(candidate);
    if (save_new_preset(target, copy, base)) {
      if (saved) *saved = target;
      return true;
    }
    if (preset_name_error(folder, candidate) == "A preset with that filename already exists in this folder.")
      continue;  // another writer won
    if (why) *why = "The duplicate could not be saved.";
    return false;
  }
  if (why) *why = "No available duplicate name.";
  return false;
}

std::optional<Patch> read_preset(const fs::path& file, int* base, std::string* why) {
  std::vector<uint8_t> bytes;
  if (!read_file(file, &bytes, kMaxFileBytes)) {
    if (why) *why = "The file cannot be read, or is too large.";
    return std::nullopt;
  }
  std::optional<fxp::Decoded> decoded = fxp::decode(bytes, why);
  if (!decoded) return std::nullopt;
  decoded->patch.name = fxp::detail::stable_name(display_stem(utf8(file.stem())));
  if (base) *base = decoded->base;
  return std::move(decoded->patch);
}

}  // namespace zaagbaker::ui
