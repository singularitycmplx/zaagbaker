// Per-user locations. Providers select OS roots; callers use named locations, not OS paths.
#pragma once
#include <filesystem>

namespace zaagbaker::ui {

enum class UserLocation {
  Config, SkinCache, Settings, Logs, Presets, Samples, Previews,
  CommunitySession, BrowserSettings, SkippedVersion, DismissedAnnouncement, FactorySetupMarker, Wavetables
};

class UserPaths {
 public:
  virtual ~UserPaths() = default;
  virtual std::filesystem::path config_root() const = 0;
  virtual std::filesystem::path skin_cache_root() const = 0;

  // Derive paths under an explicit config root too (used by isolated browser instances).
  static std::filesystem::path under_config(const std::filesystem::path& root, UserLocation location) {
    if (root.empty()) return {};
    switch (location) {
      case UserLocation::Config: return root;
      case UserLocation::Settings: return root / "settings.json";
      case UserLocation::Logs: return root / "logs";
      case UserLocation::Presets: return root / "presets";
      case UserLocation::Samples: return root / "samples";
      case UserLocation::Previews: return root / "previews";
      case UserLocation::CommunitySession: return root / "community-session";
      case UserLocation::BrowserSettings: return root / "browser.txt";
      case UserLocation::SkippedVersion: return root / "skipped-version";
      case UserLocation::DismissedAnnouncement: return root / "dismissed-announcement";
      case UserLocation::FactorySetupMarker: return root / "factory-library-v1.done";
      case UserLocation::Wavetables: return root / "wavetables" / "wavetables-v1.bin";
      case UserLocation::SkinCache: return {};
    }
    return {};
  }
  std::filesystem::path path(UserLocation location) const {
    return location == UserLocation::SkinCache ? skin_cache_root() : under_config(config_root(), location);
  }
};

// The current OS provider. Paths are resolved on each call so environment changes made by
// hosts and tests are observed. An unavailable root always yields an empty path.
const UserPaths& user_paths();

}  // namespace zaagbaker::ui
