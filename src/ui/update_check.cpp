#include "ui/update_check.h"

#include <algorithm>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <sstream>
#include <string_view>

#include <curl/curl.h>
#include <cairo.h>
#include "public.sdk/source/vst/moduleinfo/json.h"
#include "ui/storage.h"
#include "ui/markdown_image.h"
#include "version.h"

#if defined(_WIN32)
#include <windows.h>
#include <shellapi.h>
#else
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace zaagbaker::ui {
namespace {
constexpr char kManifest[] = "https://singularitycmplx.com/apps/zaagbaker/manifest.php";
constexpr char kContent[] = "https://singularitycmplx.com/apps/zaagbaker/content.php?";
constexpr char kStaticContent[] = "https://singularitycmplx.com/apps/zaagbaker/announcements/";
constexpr std::size_t kLimit = 65536;
constexpr std::size_t kImageBytes = 2 * 1024 * 1024;
constexpr int kImageDimension = 1024;

bool version_parts(const std::string& s, std::vector<std::string>* out) {
  std::size_t start = 0;
  for (int i = 0; i < 3; ++i) {
    auto end = s.find('.', start);
    if ((i < 2 && end == std::string::npos) || (i == 2 && end != std::string::npos)) return false;
    if (end == std::string::npos) end = s.size();
    std::string part = s.substr(start, end - start);
    if (part.empty() || part.size() > 18 || (part.size() > 1 && part[0] == '0') ||
        part.find_first_not_of("0123456789") != std::string::npos) return false;
    out->push_back(part); start = end + 1;
  }
  return true;
}
struct ReceiveBuffer { std::string* out; std::size_t limit; };
size_t receive(char* data, size_t size, size_t count, void* ptr) {
  auto& buffer = *static_cast<ReceiveBuffer*>(ptr);
  auto& out = *buffer.out;
  if (size && count > (buffer.limit - out.size()) / size) return 0;
  const size_t n = size * count;
  out.append(data, n); return n;
}
int progress(void* p, curl_off_t, curl_off_t, curl_off_t, curl_off_t) {
  return static_cast<std::atomic<bool>*>(p)->load() ? 1 : 0;
}
bool fetch(const std::string& url, std::string* out, std::atomic<bool>* cancel, std::size_t limit = kLimit) {
  static const bool initialized = curl_global_init(CURL_GLOBAL_DEFAULT) == CURLE_OK;
  if (!initialized || !safe_https_url(url)) return false;
  CURL* c = curl_easy_init();
  if (!c) return false;
  curl_easy_setopt(c, CURLOPT_URL, url.c_str());
#if LIBCURL_VERSION_NUM >= 0x075500
  curl_easy_setopt(c, CURLOPT_PROTOCOLS_STR, "https");
#else
  curl_easy_setopt(c, CURLOPT_PROTOCOLS, CURLPROTO_HTTPS);
#endif
  curl_easy_setopt(c, CURLOPT_FOLLOWLOCATION, 0L);
  curl_easy_setopt(c, CURLOPT_CONNECTTIMEOUT_MS, 3000L);
  curl_easy_setopt(c, CURLOPT_TIMEOUT_MS, 5000L);
  curl_easy_setopt(c, CURLOPT_NOSIGNAL, 1L);
  curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, receive);
  ReceiveBuffer buffer{out, limit};
  curl_easy_setopt(c, CURLOPT_WRITEDATA, &buffer);
  curl_easy_setopt(c, CURLOPT_NOPROGRESS, 0L);
  curl_easy_setopt(c, CURLOPT_XFERINFOFUNCTION, progress);
  curl_easy_setopt(c, CURLOPT_XFERINFODATA, cancel);
  const CURLcode result = curl_easy_perform(c);
  long status = 0; curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &status);
  curl_easy_cleanup(c);
  return result == CURLE_OK && status == 200 && !out->empty();
}
json_value_s* member(json_value_s* value, const char* key) {
  auto* obj = value ? json_value_as_object(value) : nullptr;
  if (!obj) return nullptr;
  for (auto* e = obj->start; e; e = e->next)
    if (std::string_view(e->name->string, e->name->string_size) == key) return e->value;
  return nullptr;
}
std::string text(json_value_s* v) {
  auto* s = v ? json_value_as_string(v) : nullptr;
  return s ? std::string(s->string, s->string_size) : std::string();
}
std::string number(json_value_s* v) {
  auto* n = v ? json_value_as_number(v) : nullptr;
  if (!n) return {};
  std::string s(n->number, n->number_size);
  return s.empty() || s.size() > 18 || s[0] == '0' || s.find_first_not_of("0123456789") != std::string::npos ? "" : s;
}
// Limit nesting before handing untrusted data to the SDK's recursive JSON parser.
bool shallow_json(const std::string& s) {
  int depth = 0; bool quoted = false, escape = false;
  for (char c : s) {
    if (quoted) { if (escape) escape = false; else if (c == '\\') escape = true; else if (c == '"') quoted = false; }
    else if (c == '"') quoted = true;
    else if (c == '{' || c == '[') { if (++depth > 16) return false; }
    else if (c == '}' || c == ']') { if (--depth < 0) return false; }
  }
  return !quoted && depth == 0;
}
bool valid_markdown(const std::string& s) {
  for (std::size_t i = 0; i < s.size();) {
    unsigned char c = static_cast<unsigned char>(s[i]);
    if (c == 0 || (c < 32 && c != '\n' && c != '\r' && c != '\t')) return false;
    if (c < 128) { ++i; continue; }
    unsigned count = c >= 0xc2 && c <= 0xdf ? 2 : c >= 0xe0 && c <= 0xef ? 3 : c >= 0xf0 && c <= 0xf4 ? 4 : 0;
    if (!count || i + count > s.size()) return false;
    for (unsigned j = 1; j < count; ++j) if ((static_cast<unsigned char>(s[i + j]) & 0xc0) != 0x80) return false;
    unsigned char next = static_cast<unsigned char>(s[i + 1]);
    if ((c == 0xe0 && next < 0xa0) || (c == 0xed && next >= 0xa0) ||
        (c == 0xf0 && next < 0x90) || (c == 0xf4 && next >= 0x90)) return false;
    i += count;
  }
  return true;
}
bool allowed_markdown_url(const std::string& url, const char* kind) {
  if (!safe_https_url(url)) return false;
  // Older published manifests may still reference the former endpoint.
  if (url.rfind(kContent, 0) == 0) return true;
  const std::string prefix = std::string(kStaticContent) + kind + "-";
  if (url.rfind(prefix, 0) != 0 || !url.ends_with(".md")) return false;
  const std::string id = url.substr(prefix.size(), url.size() - prefix.size() - 3);
  return !id.empty() && id.size() <= 18 && id[0] != '0' && id.find_first_not_of("0123456789") == std::string::npos;
}
std::vector<UpdateMessage> check(std::atomic<bool>* cancel) {
  std::string data;
  if (!fetch(kManifest, &data, cancel)) return {};
  auto candidates = parse_update_manifest(data, zaagbaker::kVersion, read_update_choice(true), read_update_choice(false));
  std::vector<UpdateMessage> messages;
  for (auto& message : candidates) {
    if (!fetch(message.markdown_url, &message.markdown, cancel) || !valid_markdown(message.markdown)) continue;
    std::istringstream lines(message.markdown);
    std::string line, alt, url;
    unsigned attempts = 0;
    while (attempts < 4 && !cancel->load() && std::getline(lines, line)) {
      if (!markdown_image(line, &alt, &url) || message.images.count(url)) continue;
      // Restrict image requests to our own origin; remote hosts cannot track plugin users.
      if (url.rfind("https://singularitycmplx.com/", 0) != 0 || !safe_https_url(url)) continue;
      ++attempts;
      std::string bytes; Image image;
      if (fetch(url, &bytes, cancel, kImageBytes) && decode_announcement_png(bytes, &image))
        message.images.emplace(url, std::move(image));
    }
    messages.push_back(std::move(message));
  }
  return messages;
}
}

bool decode_announcement_png(const std::string& bytes, Image* image) {
  static constexpr unsigned char signature[] = {137, 80, 78, 71, 13, 10, 26, 10};
  if (!image || bytes.size() < 24 || bytes.size() > kImageBytes ||
      std::memcmp(bytes.data(), signature, 8) || std::memcmp(bytes.data() + 12, "IHDR", 4)) return false;
  auto be32 = [&](std::size_t p) {
    return (uint32_t(uint8_t(bytes[p])) << 24) | (uint32_t(uint8_t(bytes[p + 1])) << 16) |
           (uint32_t(uint8_t(bytes[p + 2])) << 8) | uint32_t(uint8_t(bytes[p + 3]));
  };
  const uint32_t w = be32(16), h = be32(20);
  if (!w || !h || w > kImageDimension || h > kImageDimension || w * h > 1024u * 1024u) return false;
  struct Reader { const std::string* bytes; std::size_t offset = 0; } reader{&bytes};
  auto read = [](void* closure, unsigned char* out, unsigned int length) -> cairo_status_t {
    auto& r = *static_cast<Reader*>(closure);
    if (length > r.bytes->size() - r.offset) return CAIRO_STATUS_READ_ERROR;
    std::memcpy(out, r.bytes->data() + r.offset, length); r.offset += length;
    return CAIRO_STATUS_SUCCESS;
  };
  cairo_surface_t* surface = cairo_image_surface_create_from_png_stream(read, &reader);
  const cairo_format_t format = cairo_image_surface_get_format(surface);
  if (cairo_surface_status(surface) != CAIRO_STATUS_SUCCESS || (format != CAIRO_FORMAT_ARGB32 && format != CAIRO_FORMAT_RGB24) ||
      cairo_image_surface_get_width(surface) != int(w) || cairo_image_surface_get_height(surface) != int(h)) {
    cairo_surface_destroy(surface); return false;
  }
  Image decoded{int(w), int(h)};
  const auto* source = cairo_image_surface_get_data(surface);
  const int stride = cairo_image_surface_get_stride(surface);
  for (uint32_t y = 0; y < h; ++y) {
    std::memcpy(decoded.row(int(y)), source + y * stride, w * sizeof(uint32_t));
    if (format == CAIRO_FORMAT_RGB24) for (uint32_t x = 0; x < w; ++x) decoded.row(int(y))[x] |= 0xff000000u;
  }
  cairo_surface_destroy(surface);
  *image = std::move(decoded); return true;
}

std::vector<UpdateMessage> parse_update_manifest(const std::string& data, const std::string& local_version,
                                                  const std::string& skipped, const std::string& dismissed) {
  std::vector<UpdateMessage> messages;
  if (data.size() > kLimit || !shallow_json(data)) return messages;
  std::unique_ptr<json_value_s, decltype(&std::free)> root(json_parse(data.data(), data.size()), &std::free);
  auto* schema = member(root.get(), "schema");
  if (number(schema) != "1") return messages;
  auto* update = member(root.get(), "update");
  auto* announcement = member(root.get(), "announcement");
  UpdateMessage u; u.release = true;
  u.version = text(member(update, "version"));
  u.download_url = text(member(update, "downloadUrl"));
  u.markdown_url = text(member(update, "markdown"));
  if (newer_version(u.version, local_version) && u.version != skipped && safe_https_url(u.download_url) &&
      allowed_markdown_url(u.markdown_url, "update")) messages.push_back(std::move(u));
  UpdateMessage a;
  a.id = number(member(announcement, "id"));
  a.markdown_url = text(member(announcement, "markdown"));
  if (newer_announcement(a.id, dismissed) && allowed_markdown_url(a.markdown_url, "announcement")) messages.push_back(std::move(a));
  return messages;
}

bool newer_version(const std::string& remote, const std::string& local) {
  std::vector<std::string> a, b;
  if (!version_parts(remote, &a) || !version_parts(local, &b)) return false;
  for (int i = 0; i < 3; ++i) {
    if (a[i].size() != b[i].size()) return a[i].size() > b[i].size();
    if (a[i] != b[i]) return a[i] > b[i];
  }
  return false;
}
bool newer_announcement(const std::string& remote, const std::string& seen) {
  if (remote.empty() || remote.size() > 18 || remote[0] == '0' || remote.find_first_not_of("0123456789") != std::string::npos) return false;
  if (seen.empty() || seen.size() > 18 || seen[0] == '0' || seen.find_first_not_of("0123456789") != std::string::npos) return true;
  return remote.size() != seen.size() ? remote.size() > seen.size() : remote > seen;
}
bool safe_https_url(const std::string& url) {
  if (url.size() > 2048 || url.rfind("https://", 0) != 0 || url.size() <= 8 || url.find_first_of("\r\n\t ") != std::string::npos || url.find('\0') != std::string::npos) return false;
  for (unsigned char c : url) if (c < 33 || c == 127 || c == '\\') return false;
  auto end = url.find_first_of("/?#", 8);
  const auto host = url.substr(8, end == std::string::npos ? end : end - 8);
  return !host.empty() && host.find('@') == std::string::npos && host[0] != '-';
}
std::string download_tracking_url(const std::string& url, const std::string& version) {
  auto hash = url.find('#');
  std::string base = url.substr(0, hash), fragment = hash == std::string::npos ? "" : url.substr(hash);
#if defined(_WIN32)
  const char* platform = "windows";
#else
  const char* platform = "linux";
#endif
  return base + (base.find('?') == std::string::npos ? "?" : "&") + "src=vst&v=" + version + "&plat=" + platform + fragment;
}
std::string read_update_choice(bool release) {
  auto file = user_paths().path(release ? UserLocation::SkippedVersion : UserLocation::DismissedAnnouncement); std::vector<uint8_t> bytes;
  if (file.empty() || !read_file(file, &bytes, 128)) return {};
  return std::string(bytes.begin(), bytes.end());
}
bool save_update_choice(bool release, const std::string& value) {
  auto file = user_paths().path(release ? UserLocation::SkippedVersion : UserLocation::DismissedAnnouncement);
  return !file.empty() && write_file_atomic(file, value.data(), value.size());
}
void open_download_page(const std::string& url) {
  if (!safe_https_url(url)) return;
#if defined(_WIN32)
  int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, url.c_str(), -1, nullptr, 0);
  if (!n) return;
  std::wstring wide(n, L'\0'); MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, url.c_str(), -1, wide.data(), n);
  ShellExecuteW(nullptr, L"open", wide.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
#else
  // The intermediate child exits immediately; the browser launcher is adopted by init.
  pid_t child = fork();
  if (child == 0) {
    pid_t grandchild = fork();
    if (grandchild == 0) { execl("/usr/bin/xdg-open", "xdg-open", url.c_str(), static_cast<char*>(nullptr)); _exit(127); }
    _exit(grandchild < 0 ? 1 : 0);
  }
  if (child > 0) { int status; while (waitpid(child, &status, 0) < 0 && errno == EINTR) {} }
#endif
}
UpdateCheck::UpdateCheck() : worker_([this] {
  auto result = check(&cancel_);
  std::lock_guard lock(mutex_); messages_ = std::move(result); ready_ = true;
}) {}
UpdateCheck::~UpdateCheck() { cancel_ = true; if (worker_.joinable()) worker_.join(); }
bool UpdateCheck::take(std::vector<UpdateMessage>* result) {
  std::lock_guard lock(mutex_);
  if (!ready_) return false;
  *result = std::move(messages_); ready_ = false; return true;
}
}
