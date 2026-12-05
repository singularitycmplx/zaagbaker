#include "ui/sample_library.h"

#include <algorithm>
#include <cctype>
#include <system_error>

#include "ui/storage.h"

namespace zaagbaker::ui {
namespace fs = std::filesystem;
namespace {
constexpr int kMaxDepth = 8;
std::string lower(std::string s) {
  std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return s;
}
void scan_into(const fs::path& dir, int depth, SampleFolder& out) {
  std::error_code ec;
  fs::directory_iterator it(dir, ec), end;
  if (ec) return;
  for (; it != end; it.increment(ec)) {
    if (ec) break;
    const fs::path path = it->path();
    const std::string name = path.filename().string();
    if (name.empty() || name.front() == '.') continue;
    std::error_code type_ec;
    if (it->is_directory(type_ec) && !type_ec) {
      if (depth >= kMaxDepth) continue;
      SampleFolder folder;
      folder.name = name;
      folder.path = path;
      scan_into(path, depth + 1, folder);
      if (!folder.files.empty() || !folder.folders.empty()) out.folders.push_back(std::move(folder));
    } else if (it->is_regular_file(type_ec) && !type_ec && lower(path.extension().string()) == ".wav") {
      out.files.push_back({path.stem().string(), path});
    }
  }
  const auto by_name = [](const auto& a, const auto& b) { return lower(a.name) < lower(b.name); };
  std::sort(out.folders.begin(), out.folders.end(), by_name);
  std::sort(out.files.begin(), out.files.end(), by_name);
}
}  // namespace

fs::path samples_dir() {
  return user_paths().path(UserLocation::Samples);
}
SampleFolder scan_samples(const fs::path& root) {
  SampleFolder tree;
  tree.name = root.filename().string();
  tree.path = root;
  if (!root.empty()) scan_into(root, 0, tree);
  return tree;
}
std::string sample_reference(const fs::path& file) {
  const fs::path root = samples_dir();
  if (root.empty()) return {};
  const fs::path rel = file.lexically_normal().lexically_relative(root.lexically_normal());
  if (rel.empty() || *rel.begin() == ".." || rel.is_absolute()) return {};
  return rel.generic_string();
}
fs::path resolve_sample_reference(const std::string& reference) {
  if (reference.empty()) return {};
  const fs::path rel(reference);
  if (rel.is_absolute()) return {};
  for (const auto& part : rel) if (part == "..") return {};
  const fs::path root = samples_dir();
  return root.empty() ? fs::path{} : (root / rel).lexically_normal();
}
}  // namespace zaagbaker::ui
