#pragma once

#include <atomic>
#include <mutex>
#include <map>
#include <string>
#include <thread>
#include <vector>
#include "ui/image.h"

namespace zaagbaker::ui {
struct UpdateMessage {
  bool release = false;
  std::string version, id, markdown, download_url, markdown_url;
  std::map<std::string, Image> images;
};
bool decode_announcement_png(const std::string& bytes, Image* image);
std::vector<UpdateMessage> parse_update_manifest(const std::string& json, const std::string& local_version,
                                                  const std::string& skipped, const std::string& dismissed);
bool newer_version(const std::string& remote, const std::string& local);
bool newer_announcement(const std::string& remote, const std::string& seen);
bool safe_https_url(const std::string& url);
std::string download_tracking_url(const std::string& url, const std::string& version);
std::string read_update_choice(bool release);
bool save_update_choice(bool release, const std::string& value);
void open_download_page(const std::string& url);

// Owned by a plugin view; the worker never accesses the editor or the audio thread.
class UpdateCheck {
 public:
  UpdateCheck();
  ~UpdateCheck();
  bool take(std::vector<UpdateMessage>* result);
 private:
  std::atomic<bool> cancel_{false};
  std::mutex mutex_;
  bool ready_ = false;
  std::vector<UpdateMessage> messages_;
  std::thread worker_;
};
}
