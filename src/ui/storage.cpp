#include "ui/storage.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <string>
#include <system_error>
#include <thread>

#if defined(_WIN32)
#include <process.h>
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#endif

namespace zaagbaker::ui {
namespace fs = std::filesystem;
namespace {

std::FILE* open_file(const fs::path& p, bool write) {
#if defined(_WIN32)
  return _wfopen(p.c_str(), write ? L"wb" : L"rb");
#else
  return std::fopen(p.c_str(), write ? "wb" : "rb");
#endif
}

constexpr const char* kRunningPrefix = "running-";

std::string read_settings_text() {
  const fs::path file = user_paths().path(UserLocation::Settings);
  std::vector<uint8_t> bytes;
  if (file.empty() || !read_file(file, &bytes, 64 * 1024)) return {};
  return std::string(bytes.begin(), bytes.end());
}

// Moves the logs of runs that never shut down cleanly to crash.log, newest last.
// A live instance's log is left alone: it is locked (Linux) or cannot be moved (Windows).
void collect_crash_logs(const fs::path& dir) {
  std::error_code ec;
  std::vector<std::pair<fs::file_time_type, fs::path>> found;
  for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
    if (it->path().filename().string().rfind(kRunningPrefix, 0) != 0) continue;
    std::error_code entry_error;
    const auto size = it->file_size(entry_error);
    if (entry_error || size == 0) continue;
    const auto time = it->last_write_time(entry_error);
    if (!entry_error) found.emplace_back(time, it->path());
  }
  std::sort(found.begin(), found.end());
  const fs::path crash = dir / "crash.log";
  for (const auto& entry : found) {
#if defined(_WIN32)
    MoveFileExW(entry.second.c_str(), crash.c_str(), MOVEFILE_REPLACE_EXISTING);
#else
    const int fd = open(entry.second.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) continue;
    if (flock(fd, LOCK_EX | LOCK_NB) == 0) fs::rename(entry.second, crash, ec);
    close(fd);
#endif
  }
}

}  // namespace

fs::path config_dir() {
  return user_paths().path(UserLocation::Config);
}

fs::path cache_dir() {
  return user_paths().path(UserLocation::SkinCache);
}

DiagnosticLog::DiagnosticLog() noexcept {
  try {
    const fs::path dir = user_paths().path(UserLocation::Logs);
    if (dir.empty()) return;
    std::error_code ec;
    fs::create_directories(dir, ec);
    if (ec) return;
    ensure_settings_file();
    const bool verbose = verbose_logging_enabled();
    collect_crash_logs(dir);
#if defined(_WIN32)
    const auto pid = _getpid();
#else
    const auto pid = getpid();
#endif
    static std::atomic<unsigned long long> sequence{0};
    const auto now = std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
    for (int attempt = 0; attempt < 100 && !file_; ++attempt) {
      const fs::path path = dir / (std::string(verbose ? "zaagbaker-" : kRunningPrefix) + std::to_string(now) + "-" + std::to_string(pid) +
                                   "-" + std::to_string(sequence.fetch_add(1)) + ".log");
#if defined(_WIN32)
      file_ = _wfopen(path.c_str(), L"wbx");
#else
      file_ = std::fopen(path.c_str(), "wbx");
      if (file_) {
        fcntl(fileno(file_), F_SETFD, FD_CLOEXEC);
        flock(fileno(file_), LOCK_EX | LOCK_NB);  // held until closed, or until the process dies
      }
#endif
      if (file_ && !verbose) discard_ = path;
    }
  } catch (...) {
    // Diagnostics must never interfere with the host.
  }
}

DiagnosticLog::~DiagnosticLog() {
  if (!file_) return;
  std::error_code ec;
#if defined(_WIN32)
  std::fclose(file_);  // an open file cannot be removed
  if (!discard_.empty()) fs::remove(discard_, ec);
#else
  if (!discard_.empty()) fs::remove(discard_, ec);  // while still locked, so it is not collected
  std::fclose(file_);
#endif
}

void DiagnosticLog::write(const char* message) noexcept {
  try {
    if (!message || !file_) return;
    const std::lock_guard<std::mutex> lock(mutex_);
    const auto now = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
    std::fprintf(file_, "%lld %s\n", static_cast<long long>(now), message);
    std::fflush(file_);
  } catch (...) {
    // Diagnostics must never interfere with the host.
  }
}

void diagnostic_log(const std::shared_ptr<DiagnosticLog>& log, const char* message) noexcept {
  if (log) log->write(message);
}

bool read_file(const fs::path& path, std::vector<uint8_t>* out, std::size_t max_bytes) {
  std::error_code ec;
  const auto size = fs::file_size(path, ec);
  if (ec || size > max_bytes) return false;
  std::FILE* f = open_file(path, false);
  if (!f) return false;
  out->resize(static_cast<std::size_t>(size));
  const bool ok = size == 0 || std::fread(out->data(), 1, out->size(), f) == out->size();
  std::fclose(f);
  return ok;
}

bool write_file_atomic(const fs::path& path, const void* data, std::size_t size) {
  std::error_code ec;
  fs::create_directories(path.parent_path(), ec);
  // A name no other thread or instance is using.
  static std::atomic<unsigned> counter{0};
  const auto unique = std::hash<std::thread::id>{}(std::this_thread::get_id()) ^
                      reinterpret_cast<std::uintptr_t>(&counter);
  fs::path tmp = path;
  tmp += ".tmp-" + std::to_string(unique) + "-" + std::to_string(counter.fetch_add(1));
  std::FILE* f = open_file(tmp, true);
  if (!f) return false;
  bool ok = std::fwrite(data, 1, size, f) == size;
  ok = std::fclose(f) == 0 && ok;
  if (ok) {
#if defined(_WIN32)
    ok = MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING) != 0;
#else
    fs::rename(tmp, path, ec);
    ok = !ec;
#endif
  }
  if (!ok) fs::remove(tmp, ec);
  return ok;
}

void ensure_settings_file() {
  const fs::path file = user_paths().path(UserLocation::Settings);
  if (file.empty()) return;
  std::error_code ec;
  const bool exists = fs::exists(file, ec);
  if (ec) return;
  std::string json = exists ? read_settings_text() : settings_to_json(Settings{});
  if (exists && !settings_add_verbose_logging(&json)) return;
  write_file_atomic(file, json.data(), json.size());
}

bool verbose_logging_enabled() {
  return settings_verbose_logging(read_settings_text());
}

Settings load_settings() {
  Settings s;
  settings_from_json(read_settings_text(), &s);
  return s;
}

bool save_settings(const Settings& s) {
  const fs::path file = user_paths().path(UserLocation::Settings);
  if (file.empty()) return false;
  const std::string json = settings_to_json(s, verbose_logging_enabled());
  return write_file_atomic(file, json.data(), json.size());
}

int64_t settings_stamp() {
  const fs::path file = user_paths().path(UserLocation::Settings);
  if (file.empty()) return 0;
  std::error_code ec;
  const auto t = fs::last_write_time(file, ec);
  return ec ? 0 : static_cast<int64_t>(t.time_since_epoch().count());
}

}  // namespace zaagbaker::ui
