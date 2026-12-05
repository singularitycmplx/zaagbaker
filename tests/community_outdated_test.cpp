// An answer that the service does not know the request (its API is newer than this plugin) comes
// with the address of the newest version.
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "community/community.h"

namespace c = zaagbaker::community;

class Fake final : public c::Transport {
 public:
  struct Job { c::Request request; std::function<void(c::Response)> done; };
  std::vector<Job> jobs;
  void send(c::Request request, std::function<void(c::Response)> done) override {
    jobs.push_back({std::move(request), std::move(done)});
  }
  void poll() override {}
};

int main() {
  auto transport = std::make_shared<Fake>();
  c::Community client(transport, "https://example.invalid", {});
  std::string error;
  client.sign_in("creator", "password", false, [&](const std::string& why) { error = why; });
  if (transport->jobs.empty()) return 1;
  auto done = std::move(transport->jobs.back().done);
  done({404, "{\"ok\":false,\"error\":\"unknown_route\",\"message\":\"This version of the service does not know that request.\"}"});
  if (error.find("does not know that request") == std::string::npos) return 2;
  if (error.find(std::string("Download the newest version at: ") + c::kNewestVersionUrl) == std::string::npos) return 3;

  // Other errors do not get the address.
  error.clear();
  client.sign_in("creator", "password", false, [&](const std::string& why) { error = why; });
  done = std::move(transport->jobs.back().done);
  done({401, "{\"ok\":false,\"error\":\"bad_login\",\"message\":\"Wrong username or password.\"}"});
  if (error != "Wrong username or password.") return 4;
  return 0;
}
