// The editor's browser against a running community service over HTTPS: register, share, wait for
// the preview, listen, load, save, like, and delete. For test servers only: it creates an account.
//
//   community_live_test <service url> <CA certificate file>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <functional>
#include <memory>
#include <random>
#include <string>
#include <thread>

#include "community/curl_transport.h"
#include "rack/fxp.h"
#include "rack/legacy.h"
#include "ui/editor.h"
#include "ui/storage.h"

using namespace zaagbaker;
using namespace zaagbaker::ui;
namespace community = zaagbaker::community;
namespace fs = std::filesystem;

namespace {

int failures = 0;
void check(bool ok, const std::string& what) {
  std::printf("%s %s\n", ok ? "ok  " : "FAIL", what.c_str());
  std::fflush(stdout);
  if (!ok) ++failures;
}

struct Rig {
  LiveState live;
  std::unique_ptr<EditQueue> queue = std::make_unique<EditQueue>();
  std::unique_ptr<Editor> editor;
  double start = 0.0;

  Rig(const std::string& url, const std::string& ca) {
    live.preset_index = 0;
    EditorContext ctx;
    ctx.live = &live;
    ctx.edits = queue.get();
    ctx.community = std::make_shared<community::CurlTransport>(ca);
    ctx.community_url = url;
    ctx.load_patch = [this](const Patch& p, int base) {
      live.preset_index = base;
      {
        std::lock_guard<std::mutex> lock(live.blob.mu);
        live.blob.preset = p;
      }
      live.blob.generation.fetch_add(1);
    };
    editor = std::make_unique<Editor>(ctx);
    editor->set_size({});
  }
  static double clock() {
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
  }
  BrowserModel& m() { return *editor->library(); }
  // Frames in real time until `done`, or the time is up.
  bool until(const std::function<bool()>& done, double seconds = 15.0) {
    const double end = clock() + seconds;
    do {
      queue->drain([](const Edit&) {});
      editor->tick(clock());
      if (done()) return true;
      std::this_thread::sleep_for(std::chrono::milliseconds(16));
    } while (clock() < end);
    return false;
  }
  void click(const std::string& id) {
    until([] { return true; });
    Component* c = editor->find(id);
    if (!c) return check(false, "no control " + id);
    const Rect r = c->bounds();
    const double x = r.x + std::min(r.w / 2, 60.0), y = r.y + std::min(r.h / 2, 20.0);
    until([] { return false; }, 0.45);  // frames go by: not a double click
    editor->move(x, y);
    editor->press(x, y, MouseButton::Left, false, false, clock());
    editor->release(x, y, MouseButton::Left);
    editor->tick(clock());
    editor->tick(clock());
  }
  void type(const std::string& s) {
    for (const char c : s) editor->key({Key::Char, static_cast<char32_t>(c), false, false, {}});
  }
  void key(Key k) { editor->key({k, 0, false, false, {}}); }
  const community::Card* mine(const std::string& title) {
    for (const community::Card& c : m().community().list().items)
      if (c.title == title) return &c;
    return nullptr;
  }
  std::string card_id(const std::string& title) {
    const auto& items = m().community().list().items;
    for (std::size_t i = 0; i < items.size(); ++i)
      if (items[i].title == title) return "browser.card." + std::to_string(i);
    return "browser.card.missing";
  }
};

}  // namespace

int main(int argc, char** argv) {
  if (argc != 3) {
    std::printf("usage: %s <service url> <CA certificate file>\n", argv[0]);
    return 2;
  }
  const fs::path root = fs::temp_directory_path() / ("zaagbaker-live-" + std::to_string(std::random_device{}()));
  setenv("XDG_CONFIG_HOME", (root / "config").c_str(), 1);
  setenv("XDG_CACHE_HOME", (root / "cache").c_str(), 1);
  const std::string url = argv[1], suffix = std::to_string(std::random_device{}() % 1000000);
  const std::string name = "live_" + suffix, title = "Live Kick " + suffix;
  {
    // A certificate that is not trusted: nothing is sent.
    Rig untrusting(url, {});
    untrusting.editor->open_preset_menu({});
    untrusting.m().show_feed(community::Feed::New);
    check(untrusting.until([&] { return !untrusting.m().community().list().error.empty(); }) &&
              untrusting.m().community().list().items.empty(),
          "an untrusted certificate is refused");
  }
  Rig rig(url, argv[2]);
  Editor& e = *rig.editor;
  rig.until([] { return true; });  // the editor takes up the synth's preset first
  e.send(Edit::of(EditKind::IdealNote, 0, 0, 38));
  check(e.preset().ideal_note == 38, "ideal note set");
  e.open_preset_menu({});
  rig.click("browser.share");
  check(rig.m().form() == Form::SignIn, "sharing asks to sign in");
  rig.click("browser.form.switch");
  rig.click("browser.field.0");
  rig.type(name);
  rig.key(Key::Tab);
  rig.type("a good password");
  rig.key(Key::Tab);
  rig.type("a good password");
  rig.key(Key::Enter);
  check(rig.until([&] { return rig.m().form() == Form::Share; }), "register, then straight on to sharing");
  check(rig.m().community().username() == name, "signed in");
  rig.m().input(0).set(title);
  rig.m().input(2).set("kick, live-test");
  const std::vector<uint8_t> shared = write_patch(e.preset());
  rig.click("browser.form.submit");
  check(rig.until([&] { return rig.m().form() == Form::Closed && rig.mine(title); }), "published, shown in My Presets");
  check(rig.until([&] { return rig.mine(title) && rig.mine(title)->state == "published"; }, 60),
        "the server renders it and the list updates by itself");
  const community::Card card = rig.mine(title) ? *rig.mine(title) : community::Card{};
  check(card.ideal_note == 38 && card.shape.size() == 160 && card.preview_ms == 3800 && card.mine, "ideal note and picture");

  rig.click("browser.feed.1");
  check(rig.until([&] { return rig.mine(title) != nullptr; }), "it is in New");
  rig.click(rig.card_id(title));
  rig.click("browser.detail.preview");
  check(rig.until([&] { return rig.m().playing() == card.id; }), "the preview downloads and plays");
  std::vector<float> left(4800), right(4800);
  rig.live.audio_preview.mix(left.data(), right.data(), 4800, 48000, 1.0f);
  float peak = 0;
  for (float v : left) peak = std::max(peak, std::fabs(v));
  check(peak > 0.2f, "with sound");

  e.set_patch(legacy::factory_patch(3));
  rig.click("browser.detail.load");
  check(rig.until([&] { return e.preset().ideal_note == 38 && std::string(e.preset().name) == title; }), "load");
  check(write_patch(e.preset()) == shared, "the downloaded settings are the shared ones");
  rig.click("browser.detail.save");
  check(rig.until([&] { return fs::exists(presets_dir() / "Community" / (title + ".zgbkr")); }), "save locally");

  rig.click("browser.detail.favorite");
  check(rig.until([&] { return rig.mine(title) && rig.mine(title)->favorited; }), "favorite");
  rig.click("browser.detail.like");
  check(rig.until([&] { return rig.mine(title) && rig.mine(title)->liked && rig.mine(title)->likes == 1; }), "like");
  rig.click("browser.feed.3");
  check(rig.until([&] { return rig.mine(title) != nullptr; }), "it is in Favorites");
  rig.click("browser.search");
  rig.type(suffix);
  rig.key(Key::Enter);
  check(rig.until([&] { return rig.m().community().list().loaded && rig.m().community().list().items.size() == 1; }), "search");
  rig.click(rig.card_id(title));
  rig.click("browser.detail.delete");
  rig.until([] { return false; }, 0.6);
  if (PopupMenu* menu = e.menu()) {
    const Rect r = menu->item_rect(1);
    e.press(r.x + r.w / 2, r.y + r.h / 2, MouseButton::Left, false, false, Rig::clock());
    e.release(r.x + r.w / 2, r.y + r.h / 2, MouseButton::Left);
  }
  check(rig.until([&] { return rig.m().community().list().loaded && rig.m().community().list().items.empty(); }), "delete");
  rig.click("browser.account");
  rig.click("browser.form.signout");
  check(!rig.m().community().signed_in(), "sign out");

  std::error_code ec;
  fs::remove_all(root, ec);
  std::printf(failures == 0 ? "community live ALL OK\n" : "%d community live FAILURE(S)\n", failures);
  return failures == 0 ? 0 : 1;
}
