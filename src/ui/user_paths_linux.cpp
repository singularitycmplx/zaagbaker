#include "ui/user_paths.h"
#include "variant.h"
#include <cstdlib>

namespace zaagbaker::ui {
namespace {
std::filesystem::path env_dir(const char* name) {
  const char* value = std::getenv(name);
  if (!value || !*value) return {};
  std::filesystem::path path(value);
  return path.is_absolute() ? path : std::filesystem::path();
}
class LinuxUserPaths final : public UserPaths {
 public:
  std::filesystem::path config_root() const override {
    auto base = env_dir("XDG_CONFIG_HOME");
    if (base.empty()) { base = env_dir("HOME"); if (base.empty()) return {}; base /= ".config"; }
    return base / zaagbaker::kFolderLinux;
  }
  std::filesystem::path skin_cache_root() const override {
    auto base = env_dir("XDG_CACHE_HOME");
    if (base.empty()) { base = env_dir("HOME"); if (base.empty()) return {}; base /= ".cache"; }
    return base / zaagbaker::kFolderLinux / "ui";
  }
};
}
const UserPaths& user_paths() { static const LinuxUserPaths paths; return paths; }
}
