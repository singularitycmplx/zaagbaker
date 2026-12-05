#pragma once

#include <atomic>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "community/transport.h"

namespace zaagbaker::community {

// HTTPS requests on a few background threads. Certificates are always checked, redirects are not
// followed, and every request has a time limit.
class CurlTransport final : public Transport {
 public:
  // `ca_file`: trust these certificates instead of the system's (for tests).
  explicit CurlTransport(std::string ca_file = {});
  ~CurlTransport() override;

  void send(Request request, std::function<void(Response)> done) override;
  void poll() override;

 private:
  struct Job {
    Request request;
    std::function<void(Response)> done;
    Response response;
  };
  void work();
  Response perform(const Request& request);

  std::string ca_file_;
  std::atomic<bool> stop_{false};
  std::mutex mutex_;
  std::condition_variable wake_;
  std::deque<Job> queued_;
  std::vector<Job> finished_;
  std::vector<std::thread> threads_;  // started with the first request
};

}  // namespace zaagbaker::community
