// How the editor reaches the community service. The plugin uses CurlTransport; tests use their
// own. No call here blocks, and nothing here is used by the audio thread.
#pragma once

#include <cstddef>
#include <functional>
#include <string>

namespace zaagbaker::community {

struct Request {
  bool post = false;
  std::string url;
  std::string body;   // JSON, for a POST
  std::string token;  // sent as the sign-in, if not empty
  std::string installation_id;  // persistent pseudonymous installation identifier
  std::size_t limit = 2u << 20;  // the largest answer accepted
};

struct Response {
  int status = 0;  // 0: no answer (offline, timed out, or too large)
  std::string body;
};

class Transport {
 public:
  // Abandons what is under way; no callback runs afterwards.
  virtual ~Transport() = default;
  virtual void send(Request request, std::function<void(Response)> done) = 0;
  // Runs the callbacks of finished requests, on the calling thread.
  virtual void poll() = 0;
};

}  // namespace zaagbaker::community
