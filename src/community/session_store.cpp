#include "community/session_store.h"

#include <cstdint>
#include <cstdio>
#include <sstream>
#include <random>
#include <system_error>
#include <vector>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <dpapi.h>
#else
#include <fcntl.h>
#include <unistd.h>
#endif

#include "ui/storage.h"

namespace zaagbaker::community {
namespace {

#if defined(_WIN32)
std::string hex(const unsigned char* data, std::size_t size) {
  static constexpr char kDigits[] = "0123456789abcdef";
  std::string out;
  for (std::size_t i = 0; i < size; ++i) (out += kDigits[data[i] >> 4]) += kDigits[data[i] & 15];
  return out;
}

std::string protect(const std::string& token) {
  DATA_BLOB in{static_cast<DWORD>(token.size()), reinterpret_cast<BYTE*>(const_cast<char*>(token.data()))}, out{};
  if (!CryptProtectData(&in, L"ZAAGBAKER community", nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out)) return {};
  const std::string result = hex(out.pbData, out.cbData);
  LocalFree(out.pbData);
  return result;
}

std::string unprotect(const std::string& text) {
  std::vector<BYTE> bytes;
  auto digit = [](char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1; };
  for (std::size_t i = 0; i + 1 < text.size(); i += 2) {
    const int a = digit(text[i]), b = digit(text[i + 1]);
    if (a < 0 || b < 0) return {};
    bytes.push_back(static_cast<BYTE>(a << 4 | b));
  }
  DATA_BLOB in{static_cast<DWORD>(bytes.size()), bytes.data()}, out{};
  if (!CryptUnprotectData(&in, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out)) return {};
  std::string result(reinterpret_cast<char*>(out.pbData), out.cbData);
  LocalFree(out.pbData);
  return result;
}
#else
std::string protect(const std::string& token) { return token; }
std::string unprotect(const std::string& text) { return text; }
#endif

}  // namespace

// Three lines: the service, the account, the token.
Session load_session(const std::filesystem::path& file, const std::string& url) {
  std::vector<uint8_t> bytes;
  if (!ui::read_file(file, &bytes, 8192)) return {};
  std::istringstream in(std::string(bytes.begin(), bytes.end()));
  Session s;
  std::string stored;
  if (!std::getline(in, s.url) || !std::getline(in, s.username) || !std::getline(in, stored) || s.url != url) return {};
  s.token = unprotect(stored);
  if (s.token.size() != 64 || s.token.find_first_not_of("0123456789abcdef") != std::string::npos || s.username.empty())
    return {};
  return s;
}

bool save_session(const std::filesystem::path& file, const Session& session) {
  const std::string token = protect(session.token);
  if (token.empty()) return false;
  const std::string text = session.url + "\n" + session.username + "\n" + token + "\n";
#if defined(_WIN32)
  return ui::write_file_atomic(file, text.data(), text.size());
#else
  std::error_code ec;
  std::filesystem::create_directories(file.parent_path(), ec);
  // The file is private from the moment it exists.
  std::string temporary = file.string() + ".XXXXXX";
  const int fd = mkstemp(temporary.data());  // mode 0600
  if (fd < 0) return false;
  bool ok = write(fd, text.data(), text.size()) == static_cast<ssize_t>(text.size());
  ok = close(fd) == 0 && ok;
  if (ok) ok = std::rename(temporary.c_str(), file.c_str()) == 0;
  if (!ok) std::remove(temporary.c_str());
  return ok;
#endif
}

void remove_session(const std::filesystem::path& file) {
  std::error_code ec;
  std::filesystem::remove(file, ec);
}

std::string installation_id(const std::filesystem::path& file) {
  if (file.empty()) return {};
  auto read_id = [&]() {
    std::vector<uint8_t> bytes;
    if (!ui::read_file(file, &bytes, 64)) return std::string{};
    std::string id(bytes.begin(), bytes.end());
    return id.size() == 64 && id.find_first_not_of("0123456789abcdef") == std::string::npos ? id : std::string{};
  };
  if (auto id = read_id(); !id.empty()) return id;
  std::random_device random;
  static constexpr char digits[] = "0123456789abcdef";
  std::string id;
  for (int i = 0; i < 64; ++i) id += digits[random() & 15];
  std::error_code ec;
  std::filesystem::create_directories(file.parent_path(), ec);
  auto candidate = file;
  candidate += "." + id;
  if (!ui::write_file_atomic(candidate, id.data(), id.size())) return {};
  // Publishing a hard link never replaces another instance's installation ID.
  std::filesystem::create_hard_link(candidate, file, ec);
  std::filesystem::remove(candidate, ec);
  return read_id();
}

}  // namespace zaagbaker::community
