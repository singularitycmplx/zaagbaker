#include "ui/user_paths.h"
#include "variant.h"
#include <cstdlib>

namespace zaagbaker::ui {
namespace {
std::filesystem::path env_dir(const wchar_t* name) {
  const wchar_t* value = _wgetenv(name);
  if (!value || !*value) return {};
  std::filesystem::path path(value);
  return path.is_absolute() ? path : std::filesystem::path();
}
class WindowsUserPaths final : public UserPaths {
 public:
  std::filesystem::path config_root() const override {
    const auto base = env_dir(L"APPDATA");
    return base.empty() ? base : base / zaagbaker::kFolderWindows;
  }
  std::filesystem::path skin_cache_root() const override {
    const auto base = env_dir(L"LOCALAPPDATA");
    return base.empty() ? base : base / zaagbaker::kFolderWindows / "ui";
  }
};
}
const UserPaths& user_paths() { static const WindowsUserPaths paths; return paths; }
}
