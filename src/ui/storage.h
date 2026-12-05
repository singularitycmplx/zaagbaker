// Where the editor keeps its files: the settings (theme, UI scale) and the baked-skin cache.
// These are per user, not per project; the plugin's saved state does not include them.
//
//   Linux:   $XDG_CONFIG_HOME/zaagbaker/settings.json   (default ~/.config)
//            $XDG_CACHE_HOME/zaagbaker/ui/              (default ~/.cache)
//   Windows: %APPDATA%\ZAAGBAKER\settings.json
//            %LOCALAPPDATA%\ZAAGBAKER\ui\                                              .
#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <cstdio>
#include <memory>
#include <mutex>
#include <vector>

#include "ui/theme.h"
#include "ui/user_paths.h"

namespace zaagbaker::ui {

// Empty if the platform gives no usable location.
std::filesystem::path config_dir();
std::filesystem::path cache_dir();

// Diagnostic breadcrumbs, one file per plugin instance. Never write from the audio thread.
// With "verbose_logging" true in the settings file, every file is kept. Otherwise the file is
// deleted on clean shutdown; one left behind by a process that died becomes logs/crash.log,
// replacing the previous one, the next time the plugin is loaded.
class DiagnosticLog {
 public:
  DiagnosticLog() noexcept;
  ~DiagnosticLog();
  void write(const char* message) noexcept;
  DiagnosticLog(const DiagnosticLog&) = delete;
  DiagnosticLog& operator=(const DiagnosticLog&) = delete;
 private:
  std::mutex mutex_;
  std::FILE* file_ = nullptr;
  std::filesystem::path discard_;  // removed on clean shutdown; empty if the log is kept
};
// Messages must not contain paths, preset names, account details, or other user data.
void diagnostic_log(const std::shared_ptr<DiagnosticLog>& log, const char* message) noexcept;

// Reads a whole file of at most max_bytes.
bool read_file(const std::filesystem::path& path, std::vector<uint8_t>* out, std::size_t max_bytes);
// Writes to a temporary file and renames it over the target, so readers never see half a file.
bool write_file_atomic(const std::filesystem::path& path, const void* data, std::size_t size);

// Writes the settings file with defaults if there is none, and adds any hand-edited key it lacks.
void ensure_settings_file();
// Read from the settings file; false by default.
bool verbose_logging_enabled();
// Defaults if there is no settings file or it cannot be read.
Settings load_settings();
bool save_settings(const Settings& s);
// Changes when the settings file changes (another instance saved it). 0 if there is none.
int64_t settings_stamp();

}  // namespace zaagbaker::ui
