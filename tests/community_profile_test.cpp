#include <memory>
#include <string>

#include "community/community.h"

class Transport final : public zaagbaker::community::Transport {
 public:
  std::string list_url;
  void send(zaagbaker::community::Request request, std::function<void(zaagbaker::community::Response)> done) override {
    if (request.url.find("r=login") != std::string::npos) {
      done({200, "{\"token\":\"" + std::string(64, 'a') + "\",\"user\":{\"username\":\"creator\"}}"});
    } else if (request.url.find("r=session.refresh") != std::string::npos) {
      done({200, "{\"accessToken\":\"" + std::string(64, 'b') + "\",\"expiresIn\":1500}"});
    } else {
      if (request.url.find("r=presets") != std::string::npos) list_url = request.url;
      done({200, "{\"items\":[],\"more\":false,\"tags\":[]}"});
    }
  }
  void poll() override {}
};

int main() {
  namespace c = zaagbaker::community;
  auto transport = std::make_shared<Transport>();
  c::Community community(transport, "https://example.invalid", {});
  community.sign_in("creator", "password", false, [](const std::string&) {});
  if (!community.signed_in()) return 1;
  c::Query mine;
  mine.feed = c::Feed::Mine;
  community.show(mine);
  const std::string my_url = transport->list_url;
  c::Query profile;
  profile.feed = c::Feed::New;
  profile.creator = "creator";
  community.show(profile);
  if (my_url != transport->list_url || my_url.find("&creator=creator") == std::string::npos ||
      my_url.find("&mine=1") != std::string::npos) return 2;
  return 0;
}
