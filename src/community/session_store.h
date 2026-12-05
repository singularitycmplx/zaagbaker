// The saved sign-in: the account name and a revocable token, never the password. On Windows the
// token is encrypted for the current user (DPAPI); elsewhere the file is readable by its owner
// only.
#pragma once

#include <filesystem>
#include <string>

namespace zaagbaker::community {

struct Session {
  std::string url, username, token;  // `url`: the service that issued the token
};

// Empty if there is none, or it was issued by another service.
Session load_session(const std::filesystem::path& file, const std::string& url);
bool save_session(const std::filesystem::path& file, const Session& session);
void remove_session(const std::filesystem::path& file);
std::string installation_id(const std::filesystem::path& file);

}  // namespace zaagbaker::community
