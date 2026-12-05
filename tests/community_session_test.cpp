#include <algorithm>
#include <functional>
#include <memory>
#include <filesystem>
#include <random>
#include <string>
#include <vector>

#include "community/community.h"

namespace c = zaagbaker::community;

class Fake final : public c::Transport {
 public:
  struct Job { c::Request request; std::function<void(c::Response)> done; };
  std::vector<Job> jobs;
  std::vector<c::Request> sent;
  void send(c::Request request, std::function<void(c::Response)> done) override {
    sent.push_back(request);
    jobs.push_back({std::move(request), std::move(done)});
  }
  void poll() override {}
  bool reply(const std::string& route, int status, const std::string& body) {
    const std::string match = "r=" + route;
    const auto at = std::find_if(jobs.begin(), jobs.end(), [&](const Job& job) { return job.request.url.find(match) != std::string::npos; });
    if (at == jobs.end()) return false;
    auto done = std::move(at->done);
    jobs.erase(at);
    done({status, body});
    return true;
  }
  int count(const std::string& route) const {
    return static_cast<int>(std::count_if(sent.begin(), sent.end(), [&](const c::Request& r) {
      return r.url.find("r=" + route) != std::string::npos;
    }));
  }
};

int main() {
  auto transport = std::make_shared<Fake>();
  c::Community client(transport, "https://example.invalid", {});
  bool refused = false;
  client.preview(1, [&](std::string, const std::string& error) { refused = !error.empty(); });
  if (!refused || !transport->sent.empty()) return 1;
  client.show({});
  if (!transport->sent.empty()) return 2;
  client.sign_in("creator", "password", false, [](const std::string&) {});
  if (!transport->reply("login", 200, "{\"token\":\"" + std::string(64, 'a') + "\",\"user\":{\"username\":\"creator\"}}")) return 3;
  if (!client.signed_in() || transport->count("session.refresh") != 1 || transport->count("presets") != 0) return 4;
  if (!transport->reply("session.refresh", 200, "{\"accessToken\":\"" + std::string(64, 'b') + "\",\"expiresIn\":1500}")) return 5;
  for (const auto& request : transport->sent)
    if ((request.url.find("r=presets") != std::string::npos || request.url.find("r=tags") != std::string::npos) &&
        request.token != std::string(64, 'b')) return 6;
  if (!transport->reply("presets", 200, "{\"items\":[],\"more\":false}") ||
      !transport->reply("tags", 200, "{\"tags\":[]}")) return 7;
  client.poll(1199);
  if (transport->count("session.refresh") != 1) return 8;
  client.poll(1200);
  if (transport->count("session.refresh") != 2) return 9;
  bool delivered = false;
  client.preview(5, [&](std::string bytes, const std::string& error) { delivered = error.empty() && bytes == "audio"; });
  if (!transport->reply("session.refresh", 200, "{\"accessToken\":\"" + std::string(64, 'c') + "\",\"expiresIn\":1500}")) return 10;
  if (!transport->reply("preview", 401, "{\"error\":\"access_expired\",\"message\":\"Expired\"}")) return 11;
  if (transport->count("preview") != 2 || transport->sent.back().token != std::string(64, 'c')) return 12;
  if (!transport->reply("preview", 200, "audio") || !delivered || !client.signed_in()) return 13;
  client.favorite(5, true, [](const std::string&) {});
  if (transport->sent.back().token != std::string(64, 'c') || !transport->reply("favorite", 200, "{\"ok\":true}"))
    return 16;
  c::Query newer;
  newer.feed = c::Feed::New;
  client.show(newer);
  client.sign_out();
  if (!transport->reply("presets", 200, "{\"items\":[{\"id\":99,\"title\":\"stale\"}],\"more\":false}") ||
      !client.list().items.empty()) return 15;
  const auto before = transport->sent.size();
  refused = false;
  client.download(4, [&](std::string, const std::string& error) { refused = !error.empty(); });
  if (!refused || transport->sent.size() != before) return 14;
  auto broken = std::make_shared<Fake>();
  c::Community offline(broken, "https://example.invalid", {});
  offline.sign_in("creator", "password", false, [](const std::string&) {});
  if (!broken->reply("login", 200, "{\"token\":\"" + std::string(64, 'a') + "\",\"user\":{\"username\":\"creator\"}}")) return 17;
  bool failed = false;
  offline.download(8, [&](std::string bytes, const std::string& error) { failed = bytes.empty() && !error.empty(); });
  if (!broken->reply("session.refresh", 200, "{\"accessToken\":\"invalid\",\"expiresIn\":1500}") ||
      !failed || broken->count("download") != 0 || !offline.signed_in()) return 18;
  offline.poll(14);
  if (broken->count("session.refresh") != 1) return 19;
  offline.poll(15);
  if (broken->count("session.refresh") != 2) return 20;
  const auto dir = std::filesystem::temp_directory_path() / ("zaagbaker-guest-test-" + std::to_string(std::random_device{}()));
  auto guests = std::make_shared<Fake>();
  c::Community guest(guests, "https://example.invalid", dir / "session");
  guest.show({});
  guest.poll(0);
  if (guests->count("guest.start") != 1 || guests->sent.back().installation_id.size() != 64) return 21;
  if (!guests->reply("guest.start", 201, "{\"token\":\"" + std::string(64, 'd') + "\"}")) return 22;
  if (guest.signed_in() || guests->count("session.refresh") != 1) return 23;
  if (!guests->reply("session.refresh", 200, "{\"accessToken\":\"" + std::string(64, 'e') + "\",\"expiresIn\":1500}")) return 24;
  if (guests->count("presets") != 1 || guests->sent.back().token != std::string(64, 'e')) return 25;
  if (!guests->reply("presets", 200, "{\"items\":[],\"more\":false}")) return 26;
  guest.poll(1200);
  if (guests->count("session.refresh") != 2) return 27;
  std::error_code ec;
  std::filesystem::remove(dir / "community-guest-session", ec);
  std::filesystem::remove(dir / "community-installation-id", ec);
  std::filesystem::remove(dir, ec);
  return 0;
}
