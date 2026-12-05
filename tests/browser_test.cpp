// The preset browser without a window: the installed folder tree, saving, the community lists and
// accounts against a stand-in service, previews, sharing, keyboard use, and random input.
// Uses a temporary directory for every file; the user's own settings are not touched.
//
//   browser_test [--png <folder>] [--steps <random steps>]
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <random>
#include <string>
#include <vector>

#include "rack/fxp.h"
#include "rack/legacy.h"
#include "community/session_store.h"
#include "ui/editor.h"
#include "ui/renderer_cairo.h"
#include "ui/preview_audio.h"
#include "ui/skin.h"
#include "ui/storage.h"

using namespace zaagbaker;
using namespace zaagbaker::ui;
using legacy::factory_patch;
namespace community = zaagbaker::community;
namespace fs = std::filesystem;

namespace {

int failures = 0;
void check(bool ok, const std::string& what) {
  if (!ok) {
    std::printf("FAIL: %s\n", what.c_str());
    ++failures;
  }
}

void set_env(const char* name, const fs::path& value) {
#if defined(_WIN32)
  _putenv_s(name, value.string().c_str());
#else
  setenv(name, value.string().c_str(), 1);
#endif
}

std::string base64(const std::vector<uint8_t>& in) {
  static constexpr char kDigits[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string out;
  for (std::size_t i = 0; i < in.size(); i += 3) {
    const std::size_t left = in.size() - i;
    const uint32_t v = in[i] << 16 | (left > 1 ? in[i + 1] << 8 : 0) | (left > 2 ? in[i + 2] : 0);
    out += kDigits[v >> 18];
    out += kDigits[v >> 12 & 63];
    out += left > 1 ? kDigits[v >> 6 & 63] : '=';
    out += left > 2 ? kDigits[v & 63] : '=';
  }
  return out;
}

std::vector<uint8_t> a_wav(std::size_t frames) {
  std::vector<uint8_t> out;
  auto text = [&](const char* s) { out.insert(out.end(), s, s + 4); };
  auto le = [&](uint32_t v, int n) {
    for (int i = 0; i < n; ++i) out.push_back(static_cast<uint8_t>(v >> (8 * i)));
  };
  text("RIFF"), le(static_cast<uint32_t>(36 + frames * 4), 4), text("WAVE"), text("fmt "), le(16, 4), le(1, 2), le(2, 2);
  le(44100, 4), le(176400, 4), le(4, 2), le(16, 2), text("data"), le(static_cast<uint32_t>(frames * 4), 4);
  for (std::size_t i = 0; i < frames * 2; ++i) le(8192, 2);
  return out;
}

std::vector<uint8_t> g_mp3;  // a real MP3 preview (--fixture), or empty

// A community preset's file: a factory patch with an ideal note, and a sampler that names a file.
Patch shared_patch() {
  Patch p = factory_patch(4);
  p.ideal_note = 41;
  const int slot = free_osc_slot(p);
  apply_edit(p, Edit::add_osc(slot, OscKind::Sampler));
  apply_edit(p, Edit::of_sample(slot, "someone/else.wav"));
  p.osc[slot].enabled = false;
  return p;
}

const char* kTitles[] = {"Rotterdam Furnace", "Zaag Cathedral", "Piep of Doom",   "Night City Gabber", "Chrome Kick",
                         "Afterburner",       "Soggy Toast II", "Maelstrom Lead", "Industrial Sunrise"};
const char* kCreators[] = {"vik_t0r", "lucy", "maine", "dorio", "kiwi", "falco", "pilar", "rebecca", "sasha"};

std::string card_json(int i, bool mine, const std::string& state, bool liked, bool favorited) {
  std::vector<uint8_t> shape(160);
  for (int k = 0; k < 160; ++k) {
    const double u = k / 160.0, hit = std::fmod(u * (4 + i % 3), 1.0);
    shape[k] = state == "published"
                   ? static_cast<uint8_t>(30 + 215 * std::fabs((1 - hit * 0.8) * std::cos(u * (11 + i * 3))))
                   : 0;
  }
  return "{\"id\":" + std::to_string(i + 1) + ",\"title\":\"" + kTitles[i % 9] + "\",\"creator\":\"" + kCreators[i % 9] +
         "\",\"description\":\"Hard, dry and loud. Built for the drop at 150 BPM; push the clipper for more bite.\\nPlay it "
         "low.\",\"tags\":[\"kick\",\"zaag\",\"hard\"],\"idealNote\":" +
         std::to_string(i % 4 == 3 ? -1 : 36 + i) + ",\"likes\":" + std::to_string(1240 / (i + 1)) +
         ",\"downloads\":" + std::to_string(5400 / (i + 1)) + ",\"liked\":" + (liked ? "true" : "false") +
         ",\"favorited\":" + (favorited ? "true" : "false") + ",\"mine\":" + (mine ? "true" : "false") + ",\"state\":\"" +
         state + "\",\"published\":\"2026-11-2" + std::to_string(i % 9) + "\",\"peaks\":\"" +
         (state == "published" ? base64(shape) : std::string()) + "\",\"previewMs\":3800,\"url\":\"https://example.test/p?id=" +
         std::to_string(i + 1) + "\"}";
}

// The service, answering when polled.
class FakeService final : public community::Transport {
 public:
  std::vector<community::Request> log;
  std::deque<std::pair<community::Request, std::function<void(community::Response)>>> waiting;
  bool offline = false, hold = false, expire = false;
  int cards = 9;
  std::string mine_state = "published";

  void send(community::Request r, std::function<void(community::Response)> done) override {
    log.push_back(r);
    waiting.emplace_back(std::move(r), std::move(done));
  }
  void poll() override {
    if (hold) return;
    auto now = std::move(waiting);
    waiting.clear();
    for (auto& [request, done] : now) done(answer(request));
  }
  static bool route(const community::Request& r, const std::string& name) {
    return r.url.find("api.php?r=" + name + "&") != std::string::npos || r.url.ends_with("api.php?r=" + name);
  }
  const community::Request* last(const std::string& name) const {
    for (auto it = log.rbegin(); it != log.rend(); ++it)
      if (route(*it, name)) return &*it;
    return nullptr;
  }
  community::Response answer(const community::Request& r) {
    if (offline) return {};
    if (expire && !r.token.empty()) {
      if (!route(r, "session.refresh")) return {401, "{\"error\":\"access_expired\",\"message\":\"Expired.\"}"};
      return {401, "{\"error\":\"session_expired\",\"message\":\"Your sign-in has ended. Sign in again.\"}"};
    }
    const std::string token(64, 'a');
    if (route(r, "guest.start")) return {201, "{\"token\":\"" + std::string(64, 'c') + "\"}"};
    if (route(r, "session.refresh"))
      return {200, "{\"accessToken\":\"" + std::string(64, 'b') + "\",\"expiresIn\":1500}"};
    if (route(r, "register") || route(r, "login")) {
      if (r.body.find("wrong-password") != std::string::npos)
        return {401, "{\"error\":\"bad_login\",\"message\":\"Wrong username or password.\"}"};
      return {200, "{\"token\":\"" + token + "\",\"user\":{\"username\":\"rebecca\",\"role\":\"user\"}}"};
    }
    if (route(r, "presets") && r.url.find("&library=1") != std::string::npos) {
      std::string items;
      for (int i = 0; i < 3; ++i) {
        std::string card = card_json(i, true, "private", false, false);
        card.pop_back();
        items += (i ? "," : "") + card + ",\"folder\":\"" + (i ? "Basses" : "") + "\"}";
      }
      return {200, "{\"items\":[" + items + "],\"page\":0,\"more\":false,\"quota\":{\"private\":{\"used\":42,\"max\":100},"
                   "\"public\":{\"used\":7,\"max\":200}},\"folders\":[{\"name\":\"\",\"count\":1},{\"name\":\"Basses\",\"count\":2}]}"};
    }
    if (route(r, "presets")) {
      const bool mine = r.url.find("&mine=1") != std::string::npos || r.url.find("&creator=rebecca") != std::string::npos;
      std::string items;
      const int n = r.url.find("nothing") != std::string::npos ? 0 : cards;
      for (int i = 0; i < n; ++i)
        items += (i ? "," : "") + card_json(i, mine, mine ? mine_state : "published", false, i == 1);
      const bool first = r.url.find("&page=0") != std::string::npos;
      return {200, "{\"items\":[" + (first ? items : card_json(20, false, "published", false, false)) +
                       "],\"page\":0,\"more\":" + (first && n >= 9 ? "true" : "false") + "}"};
    }
    if (route(r, "tags")) return {200, "{\"tags\":[\"kick\",\"zaag\",\"hard\",\"lead\",\"piep\",\"industrial\"]}"};
    if (route(r, "download")) {
      const auto file = fxp::encode(shared_patch(), 4);
      return {200, std::string(file.begin(), file.end())};
    }
    if (route(r, "preview")) {
      if (!g_mp3.empty() && r.url.find("&id=3") != std::string::npos) return {200, std::string(g_mp3.begin(), g_mp3.end())};
      const auto wav = a_wav(4410);
      return {200, std::string(wav.begin(), wav.end())};
    }
    if (route(r, "like")) return {200, "{\"ok\":true,\"likes\":999}"};
    return {200, "{\"ok\":true}"};
  }
};

struct Host : EditorHost {
  std::vector<std::string> urls, copies;
  void settings_changed(bool) override {}
  void scale_chosen() override {}
  void resize_to(Size) override {}
  void resize_finished() override {}
  void open_url(const std::string& url) override { urls.push_back(url); }
  void copy_text(const std::string& text) override { copies.push_back(text); }
};

struct Rig {
  LiveState live;
  std::unique_ptr<EditQueue> queue = std::make_unique<EditQueue>();
  std::shared_ptr<FakeService> service = std::make_shared<FakeService>();
  Host window;
  Patch audio = factory_patch(0);
  int loads = 0;
  std::unique_ptr<Editor> editor;
  double now = 10.0;

  explicit Rig(Size size = {}) {
    live.preset_index = 0;
    EditorContext ctx;
    ctx.live = &live;
    ctx.edits = queue.get();
    ctx.community = service;
    ctx.community_url = "https://example.test/community";
    ctx.load_patch = [this](const Patch& p, int base) {
      ++loads;
      audio = p;
      live.preset_index = base;
      {
        std::lock_guard<std::mutex> lock(live.blob.mu);
        live.blob.preset = p;
      }
      live.blob.generation.fetch_add(1);
    };
    editor = std::make_unique<Editor>(ctx, &window);
    editor->set_size(size);
    wait(0.2);
  }
  Editor& e() { return *editor; }
  BrowserModel& m() { return *editor->library(); }
  void wait(double seconds) {
    for (double t = 0; t < seconds; t += 1.0 / 60) {
      queue->drain([](const Edit&) {});
      e().tick(now += 1.0 / 60);
    }
  }
  bool has(const std::string& id) { return e().find(id) != nullptr; }
  bool click(const std::string& id, bool twice = false) {
    Component* c = e().find(id);
    if (!c) {
      check(false, "no control " + id);
      return false;
    }
    const Rect r = c->bounds();
    // The middle of a card holds nothing else; its play button is to the right.
    const double x = r.x + std::min(r.w / 2, 60.0), y = r.y + std::min(r.h / 2, 20.0);
    now += 1.0;
    for (int i = 0; i < (twice ? 2 : 1); ++i) {
      e().move(x, y);
      e().press(x, y, MouseButton::Left, false, false, now + i * 0.05);
      e().release(x, y, MouseButton::Left);
    }
    wait(0.15);
    return true;
  }
  // A button held down: pressed at a point (the middle of a control by default), let go by let_go().
  double held_x = 0, held_y = 0;
  bool held = false;
  void hold_at(double x, double y) {
    now += 1.0;
    held_x = x, held_y = y, held = true;
    e().move(x, y);
    e().press(x, y, MouseButton::Left, false, false, now);
    wait(0.15);
  }
  bool hold(const std::string& id) {
    Component* c = e().find(id);
    if (!c) {
      check(false, "no control " + id);
      return false;
    }
    const Rect r = c->bounds();
    hold_at(r.x + std::min(r.w / 2, 60.0), r.y + std::min(r.h / 2, 20.0));
    return true;
  }
  void let_go() {
    if (!held) return;
    held = false;
    e().release(held_x, held_y, MouseButton::Left);
    wait(0.15);
  }
  int asked(const std::string& name) const {
    int n = 0;
    for (const auto& r : service->log) n += FakeService::route(r, name) ? 1 : 0;
    return n;
  }
  void confirm(int button) {
    PopupMenu* menu = e().menu();
    if (!menu) return check(false, "no question to answer");
    wait(0.4);
    const Rect r = menu->item_rect(button);
    e().press(r.x + r.w / 2, r.y + r.h / 2, MouseButton::Left, false, false, now += 1.0);
    e().release(r.x + r.w / 2, r.y + r.h / 2, MouseButton::Left);
    wait(0.5);
  }
  void key(Key k, char32_t ch = 0, bool shift = false, bool ctrl = false) {
    e().key({k, ch, shift, ctrl, {}});
    wait(0.05);
  }
  void type(const std::string& s) {
    for (const char c : s) e().key({Key::Char, static_cast<char32_t>(c), false, false, {}});
    wait(0.05);
  }
  void open() { wait(0.5); click("header.name"); }
  void draw(const std::string& png = {}, std::shared_ptr<const Skin> skin = {}) {
    const Size s = e().window();
    if (!skin) skin = flat_skin({}, 100, s);
    cairo_surface_t* surface = cairo_image_surface_create(CAIRO_FORMAT_RGB24, s.w, s.h);
    {
      CairoRenderer r(surface, 1.0);
      e().signature();
      e().draw(r, *skin);
      cairo_surface_flush(surface);
      if (!png.empty()) cairo_surface_write_to_png(surface, png.c_str());
    }
    cairo_surface_destroy(surface);
  }
};

void library() {
  const fs::path root = presets_dir();
  fs::remove_all(root);
  const char* factory[] = {"Kick VORTEX", "Clipped BULLDOZER", "Modulated QUARTZ", "Kick PADDLE", "SOGGY TOAST",
                           "Walrus on Espresso", "BOOP C", "DING DONG"};
  for (int i = 0; i < 8; ++i) {
    Patch p = factory_patch(i);
    p.name = factory[i];
    if (i % 2) p.ideal_note = 38 + i;
    save_preset(root / "Factory Presets" / (std::string(factory[i]) + ".zgbkr"), p, i);
  }
  Patch lead = factory_patch(9);
  lead.output_db = -3.0f;
  save_preset(root / "Factory Presets" / "Leads" / "Deep" / "Buried Lead.zgbkr", lead, 9);
  save_preset(root / "User Presets" / "My Zaag.zgbkr", factory_patch(2), 2);
}

void test_installed() {
  library();
  Rig rig;
  const auto before = write_patch(rig.e().preset());
  rig.open();
  check(rig.e().browser_open() && rig.has("browser.folder.0") && rig.has("browser.feed.0"), "the preset name opens the browser");
  check(rig.asked("presets") == 0, "installed presets do not fetch community lists");
  // The tree: All Installed, Factory Presets, User Presets; Factory unfolds, and folds again.
  check(rig.has("browser.folder.2") && !rig.has("browser.folder.3"), "folders start closed");
  rig.click("browser.folder.1");
  check(rig.m().folder().filename() == "Factory Presets", "a folder is shown");
  Component* row = rig.e().find("browser.folder.1");
  // Its arrow.
  rig.e().press(row->bounds().x + 20, row->bounds().y + 10, MouseButton::Left, false, false, rig.now += 1.0);
  rig.e().release(row->bounds().x + 20, row->bounds().y + 10, MouseButton::Left);
  rig.wait(0.1);
  check(rig.has("browser.folder.3"), "the arrow unfolds a folder");
  rig.click("browser.folder.2");
  check(rig.m().folder().filename() == "Leads", "a nested folder is shown");
  check(rig.m().local_folders().size() == 1 && rig.m().local_files().empty(), "with its folders");
  rig.click("browser.card.0");
  check(rig.m().folder().filename() == "Deep" && rig.m().local_files().size() == 1, "a folder card opens it");
  rig.click("browser.card.0");
  check(rig.loads == 1 && rig.m().selection().name == "Buried Lead" && rig.e().browser_open(),
        "a click loads an installed preset and keeps the browser open");
  check(write_patch(rig.audio) == write_patch(rig.e().preset()), "the synth has it");
  check(write_patch(rig.e().preset()) != before, "it is another preset");
  rig.click("browser.card.0", true);
  check(!rig.e().browser_open(), "a double click loads and closes");
  rig.open();
  check(rig.m().folder().filename() == "Deep", "it opens at the preset in use");

  // Search looks through the folder and what is inside it.
  rig.click("browser.folder.0");
  rig.click("browser.search");
  rig.type("buried");
  check(rig.m().local_files().size() == 1 && rig.m().local_files()[0].name == "Buried Lead", "search finds nested presets");
  rig.key(Key::Escape);
  check(rig.m().search().text.empty() && rig.e().browser_open(), "Esc clears the search first");

  // Saving: a new file for a factory preset, then over it.
  rig.click("browser.save_new");
  const fs::path saved = user_presets_dir() / (preset_file_stem(rig.e().preset().name) + ".zgbkr");
  check(fs::exists(saved), "save as new writes into User Presets");
  rig.e().send(Edit::of(EditKind::IdealNote, 0, 0, 50));
  rig.wait(0.1);
  rig.click("browser.save");
  const auto again = read_preset(saved);
  check(again && again->ideal_note == 50, "save writes the same file again");
  rig.click("browser.close");
  check(!rig.e().browser_open(), "close");

  // A file that cannot be read says why and changes nothing.
  write_file_atomic(user_presets_dir() / "Broken.zgbkr", "no", 2);
  const auto kept = write_patch(rig.e().preset());
  rig.open();
  rig.m().show_folder(user_presets_dir());
  rig.wait(0.2);
  rig.click("browser.search");
  rig.type("broken");
  rig.click("browser.card.0");
  check(rig.e().menu() && rig.e().menu()->message().find("Broken.zgbkr") != std::string::npos, "a broken file says so");
  check(write_patch(rig.e().preset()) == kept, "and changes nothing");
  rig.confirm(0);
  check(!rig.e().menu_open() && rig.e().browser_open(), "OK goes back to the browser");
  fs::remove(user_presets_dir() / "Broken.zgbkr");
}

void test_keyboard() {
  library();
  Rig rig;
  rig.open();
  rig.click("browser.folder.1");
  rig.key(Key::Right);
  check(rig.m().has_selection() && rig.m().selection().kind == BrowserEntry::Kind::Folder, "an arrow selects the first entry");
  rig.key(Key::Right);
  check(rig.m().selection().kind == BrowserEntry::Kind::File && rig.loads == 0, "moving does not load");
  const std::string first = rig.m().selection().name;
  rig.key(Key::Down);
  check(rig.m().selection().name != first, "down moves by a row");
  rig.key(Key::Up);
  check(rig.m().selection().name == first, "and up back");
  rig.key(Key::Enter);
  check(rig.loads == 1 && !rig.e().browser_open() && std::string(rig.e().preset().name) == first,
        "Enter loads and closes");

  rig.open();
  rig.key(Key::Char, '/');
  check(rig.m().focus() == "search", "/ goes to the search");
  rig.type("ding");
  rig.key(Key::Enter);
  check(rig.m().focus().empty() && rig.m().has_selection() && rig.m().selection().name == "DING DONG", "Enter leaves it on a result");
  rig.key(Key::Escape);  // nothing to close but the browser
  check(!rig.e().browser_open(), "Esc closes the browser");

  rig.open();
  rig.m().search().clear();
  rig.m().community().sign_in("rebecca", "password", false, [](const std::string&) {});
  rig.wait(0.5);
  rig.key(Key::Tab);
  check(rig.m().sidebar_focus(), "Tab moves to the sidebar");
  rig.m().show_folder({});
  rig.key(Key::Tab);
  rig.key(Key::Tab);
  rig.key(Key::Up);
  check(rig.m().in_community() && rig.m().feed() == community::Feed::Mine, "the sidebar goes up into the community");
  check(rig.m().form() == Form::Closed, "without asking to sign in");
  rig.key(Key::Up);
  rig.key(Key::Up);
  rig.key(Key::Up);
  rig.key(Key::Up);
  check(rig.m().feed() == community::Feed::Trending, "up to Trending");
  rig.key(Key::Tab);
  rig.key(Key::Right);
  check(rig.m().selected_card() && rig.has("browser.detail"), "arrows select community presets");
  rig.key(Key::Char, ' ');
  check(rig.m().playing() == rig.m().selection().id, "space plays the preview");
  rig.key(Key::Char, ' ');
  check(rig.m().playing() == 0, "and stops it");
  rig.key(Key::Escape);
  check(!rig.m().selected_card() && rig.e().browser_open(), "Esc closes the details first");
  rig.key(Key::Char, 'q');
  check(rig.m().focus() == "search" && rig.m().search().text == "q", "typing starts a search");
  rig.wait(0.7);
  check(rig.service->last("presets") && rig.service->last("presets")->url.find("&q=q") != std::string::npos, "searched after a pause");

  // Text editing keeps characters whole.
  TextInput in;
  in.limit = 4;
  in.insert("a\xC3\xA9\nbcdef");
  check(in.text == "a\xC3\xA9 b", "the limit counts characters, line breaks become spaces");
  in.key({Key::Left});
  in.key({Key::Left});
  in.key({Key::Backspace});
  check(in.text == "a b", "backspace removes a whole character");
  in.insert("\xff\x01\xC2\x85");
  check(in.text == "a b", "bad and control characters are left out");
}

// Installed presets with a Name.mp3 beside them: a waveform, a play button that is held, and a
// picture that is measured once and kept in the config folder.
void test_local_previews() {
  library();
  if (g_mp3.empty()) return check(false, "needs --fixture");
  const fs::path factory = presets_dir() / "Factory Presets";
  for (const char* name : {"Kick VORTEX", "BOOP C"}) write_file_atomic(factory / (std::string(name) + ".mp3"), g_mp3.data(), g_mp3.size());
  // A PCM WAV sidecar uses the same browser and player as an MP3 preview.
  std::vector<uint8_t> wav;
  auto text = [&](const char* s) { wav.insert(wav.end(), s, s + 4); };
  auto le = [&](unsigned v, int n) { for (int i = 0; i < n; ++i) wav.push_back(static_cast<uint8_t>(v >> (8 * i))); };
  constexpr unsigned frames = 44100;
  text("RIFF"); le(36 + frames * 2, 4); text("WAVE"); text("fmt "); le(16, 4);
  le(1, 2); le(1, 2); le(44100, 4); le(88200, 4); le(2, 2); le(16, 2);
  text("data"); le(frames * 2, 4);
  for (unsigned i = 0; i < frames; ++i) le(i % 100 < 50 ? 16000 : 49536, 2);
  write_file_atomic(factory / "DING DONG.wav", wav.data(), wav.size());
  Rig rig;
  rig.open();
  rig.click("browser.folder.1");
  rig.wait(0.3);
  const fs::path vortex = factory / "Kick VORTEX.zgbkr", dding = factory / "DING DONG.zgbkr";
  check(!rig.m().local_shape(vortex).empty() && rig.m().local_shape(vortex).size() == kPreviewShape, "a preset with a preview has a picture");
  check(rig.m().local_shape(dding).size() == kPreviewShape, "a WAV preview has a picture");
  rig.m().hold_preview_file(dding);
  check(rig.m().playing_file() == dding && rig.live.audio_preview.active(), "a WAV preview plays");
  rig.m().stop_preview();
  const std::string key = PreviewCache::file_key(factory / "Kick VORTEX.mp3");
  check(!key.empty() && fs::exists(config_dir() / "previews" / (key + ".shape")), "the picture is kept in the config folder");

  // Held on the card's play button: it plays until let go. Cards: the folder Leads, then the presets.
  int index = -1, n = static_cast<int>(rig.m().local_folders().size());
  for (const LocalEntry& f : rig.m().local_files()) {
    if (f.path == vortex) index = n;
    ++n;
  }
  Component* card = index < 0 ? nullptr : rig.e().find("browser.card." + std::to_string(index));
  check(card != nullptr, "the card is there");
  if (!card) return;
  const Rect r = card->bounds();
  rig.hold_at(r.x + r.w - 33, r.y + 79);
  check(rig.m().playing_file() == vortex && rig.live.audio_preview.active(), "held on the play button, it plays");
  check(rig.loads == 0, "without loading the preset");
  float heard = 0.0f;
  for (int i = 0; i < 16; ++i) {
    float l[512] = {}, rr[512] = {};
    rig.live.audio_preview.mix(l, rr, 512, 44100, 1.0f);
    for (int k = 0; k < 512; ++k) heard = std::max(heard, std::fabs(l[k]));
  }
  check(heard > 0.03f, "with sound");
  rig.let_go();
  check(rig.m().playing_file().empty(), "let go, it stops");
  fs::remove(config_dir() / "previews" / (key + ".shape"));
  rig.m().open();  // measures again
  rig.wait(0.3);
  check(rig.m().local_shape(vortex).size() == kPreviewShape, "a lost picture is made again");
}

void test_community() {
  library();
  fs::remove(config_dir() / "community-session");
  Rig rig;
  rig.open();
  rig.service->hold = true;
  rig.click("browser.feed.0");
  check(rig.m().community().list().loading && rig.service->last("presets"), "a list is asked for");
  check(rig.service->last("presets") && rig.service->last("presets")->token.size() == 64 &&
            rig.service->last("presets")->url.find("&sort=trending") != std::string::npos,
        "guest access, sorted by trend");
  rig.draw();
  rig.service->hold = false;
  rig.wait(0.2);
  check(rig.m().community().list().items.size() == 9 && rig.has("browser.card.0") && rig.has("browser.tag.0"),
        "the presets arrive with tags");
  rig.m().community().sign_in("rebecca", "password", false, [](const std::string&) {});
  rig.wait(0.5);
  rig.click("browser.feed.1");
  check(rig.service->last("presets") && rig.service->last("presets")->url.find("&sort=new") != std::string::npos, "New");
  rig.click("browser.feed.2");
  check(rig.service->last("presets") && rig.service->last("presets")->url.find("&sort=top") != std::string::npos, "Top");
  rig.click("browser.tag.1");
  check(rig.service->last("presets") && rig.service->last("presets")->url.find("&tag=zaag") != std::string::npos, "a tag filters");
  rig.click("browser.tag.0");
  check(rig.service->last("presets") && rig.service->last("presets")->url.find("&tag=") == std::string::npos, "and can be switched off");
  rig.click("browser.more");
  check(rig.service->last("presets") && rig.service->last("presets")->url.find("&page=1") != std::string::npos &&
            rig.m().community().list().items.size() == 10,
        "load more appends");

  rig.service->offline = true;
  rig.click("browser.feed.0");
  check(!rig.m().community().list().error.empty() && rig.has("browser.message_action"), "offline shows an error to retry");
  rig.service->offline = false;
  rig.click("browser.message_action");
  check(rig.m().community().list().items.size() == 9, "retry");

  // Details, preview, loading and saving.
  rig.click("browser.card.0");
  check(rig.has("browser.detail") && rig.has("browser.detail.keys") && rig.loads == 0, "a click shows details with the keys");
  rig.hold("browser.detail.preview");
  check(rig.m().playing() == 1 && rig.live.audio_preview.active(),
        "the preview plays while the button is held");
  float left[512] = {}, right[512] = {};
  rig.live.audio_preview.mix(left, right, 512, 48000, 1.0f);
  check(left[100] > 0.2f && right[100] > 0.2f && rig.live.audio_preview.heard(), "into the output");
  check(rig.live.audio_preview.position() > 0.05f, "with its position");
  check(rig.loads == 0, "playing a preview does not load the preset");
  for (int i = 0; i < 20; ++i) rig.live.audio_preview.mix(left, right, 512, 48000, 1.0f);
  rig.wait(0.1);
  check(rig.m().playing() == 1 && rig.live.audio_preview.active(), "held, it goes round and round (the clip is far shorter)");
  check(rig.live.audio_preview.position() >= 0.0f && rig.live.audio_preview.position() <= 1.0f, "within its length");
  rig.let_go();
  // Held again: from memory, with no second download. Let go: it stops at once.
  const int downloads = rig.asked("preview");
  rig.hold("browser.detail.preview");
  check(rig.m().playing() == 1 && rig.live.audio_preview.active(), "held again, it plays again");
  rig.let_go();
  std::fill(left, left + 512, 0.0f);
  rig.live.audio_preview.mix(left, right, 512, 48000, 1.0f);
  check(rig.m().playing() == 0 && left[100] == 0.0f, "let go, it stops");
  check(rig.asked("preview") == downloads, "a preview is downloaded once");
  check(fs::exists(config_dir() / "previews" / "c1-3800.audio"), "and kept in the config folder");
  // A click that is let go before the preview arrives plays nothing, and still keeps it.
  rig.service->hold = true;
  rig.click("browser.card.1");
  rig.hold("browser.detail.preview");
  check(rig.m().fetching() == 2 && rig.m().playing() == 0, "a preview on its way");
  rig.let_go();
  rig.service->hold = false;
  rig.wait(0.3);
  check(rig.m().playing() == 0 && rig.m().fetching() == 0 && !rig.live.audio_preview.active(), "let go before it arrived: silence");
  check(fs::exists(config_dir() / "previews" / "c2-3800.audio"), "yet it is kept for next time");
  // Esc cancels a held preview.
  rig.click("browser.card.0");
  rig.hold("browser.detail.preview");
  check(rig.m().playing() == 1, "held");
  rig.key(Key::Escape);
  check(rig.m().playing() == 0, "Esc stops a held preview");
  rig.let_go();
  // A new session finds it on disk.
  {
    Rig again;
    again.open();
    again.click("browser.feed.0");
    again.wait(0.5);
    again.click("browser.card.0");
    again.hold("browser.detail.preview");
    check(again.m().playing() == 1 && again.asked("preview") == 0, "the next session plays it from the config folder");
    again.let_go();
  }
  // The service also serves MP3 (preset 3 here): it plays the same way.
  if (!g_mp3.empty()) {
    rig.click("browser.card.2");
    rig.hold("browser.detail.preview");
    check(rig.m().playing() == 3 && rig.live.audio_preview.active(), "an MP3 preview plays");
    // An MP3 starts with a few hundred samples of the codec's delay: listen to the first 8000.
    float heard = 0.0f;
    for (int i = 0; i < 16; ++i) {
      float l[512] = {}, r[512] = {};
      rig.live.audio_preview.mix(l, r, 512, 44100, 1.0f);
      for (int k = 0; k < 512; ++k) heard = std::max(heard, std::fabs(l[k]) + std::fabs(r[k]));
    }
    check(heard > 0.05f, "with sound");
    rig.let_go();
  }
  rig.click("browser.card.0");
  rig.key(Key::Char, ' ');
  check(rig.live.audio_preview.active(), "space plays");
  rig.click("browser.close");
  check(!rig.live.audio_preview.active(), "closing the browser stops the preview");
  rig.wait(0.3);  // the browser fades out, and takes no clicks meanwhile
  rig.open();
  rig.click("browser.card.0");
  rig.click("browser.detail.load");
  rig.wait(0.2);
  check(rig.loads == 1 && rig.e().preset().ideal_note == 41 && std::string(rig.e().preset().name) == "Rotterdam Furnace",
        "load takes the preset, its ideal note and its title");
  for (const Oscillator& o : rig.audio.osc) check(o.kind != OscKind::Sampler || !o.sampler.path[0], "no file names from outside");
  const fs::path local = presets_dir() / "Community" / "Rotterdam Furnace.zgbkr";
  check(!fs::exists(local), "loading saves nothing");
  rig.click("browser.detail.save");
  rig.wait(0.2);
  const auto saved = read_preset(local);
  check(saved && saved->ideal_note == 41, "save locally writes into the Community folder");
  rig.click("browser.detail.save");
  check(!fs::exists(presets_dir() / "Community" / "Rotterdam Furnace 2.zgbkr"), "once");
  bool listed = false;
  for (const TreeRow& row : rig.m().tree()) listed = listed || row.name == "Community";
  check(listed, "which appears in the installed tree");
  rig.click("browser.detail.web");
  rig.click("browser.detail.copy");
  check(rig.window.urls.size() == 1 && rig.window.copies.size() == 1 && rig.window.copies[0] == "https://example.test/p?id=1",
        "web page and link");
  rig.click("browser.detail.creator");
  check(rig.service->last("presets") && rig.service->last("presets")->url.find("&creator=vik_t0r") != std::string::npos, "a creator's presets");
}

void test_accounts() {
  library();
  fs::remove(config_dir() / "community-session");
  Rig rig;
  rig.open();
  rig.click("browser.feed.0");
  rig.click("browser.card.0");
  rig.click("browser.detail.like");
  check(rig.m().form() == Form::SignIn && !rig.service->last("like"), "liking asks to sign in");
  rig.click("browser.form.switch");
  check(rig.m().form() == Form::Register && rig.has("browser.field.2") && !rig.has("browser.field.3"),
        "registration has a username and two passwords, no email");
  rig.type("re");
  rig.key(Key::Enter);
  check(!rig.m().form_error().empty() && !rig.service->last("register"), "a short name is refused here");
  rig.type("becca");
  rig.key(Key::Tab);
  rig.type("choomba-1234");
  rig.key(Key::Tab);
  rig.type("choomba-9999");
  rig.key(Key::Enter);
  check(rig.m().form_error().find("match") != std::string::npos, "passwords must match");
  rig.click("browser.form.switch");
  check(rig.m().input(0).text == "rebecca" && rig.m().input(1).text.empty(), "switching keeps the name, not the password");
  // The wish to like did not survive switching; ask again.
  rig.click("browser.form.cancel");
  rig.click("browser.detail.like");
  rig.type("rebecca");
  rig.key(Key::Tab);
  rig.type("wrong-password");
  rig.click("browser.form.submit");
  check(rig.m().form() == Form::SignIn && rig.m().form_error() == "Wrong username or password.", "the service's reason is shown");
  rig.click("browser.field.1");
  rig.key(Key::Char, 'a', false, true);
  rig.type("choomba-1234");
  rig.draw();
  rig.key(Key::Enter);
  rig.wait(0.3);
  check(rig.m().form() == Form::Closed && rig.m().community().signed_in() && rig.m().community().username() == "rebecca",
        "signed in");
  const auto* login = rig.service->last("login");
  check(login && login->post && login->token.empty() &&
            login->body == "{\"username\":\"rebecca\",\"password\":\"choomba-1234\"}",
        "with just those two fields");
  const auto* like = rig.service->last("like");
  check(like && like->token.size() == 64 && like->body == "{\"id\":1,\"value\":true}", "then the like happens");
  const fs::path session = config_dir() / "community-session";
  check(fs::exists(session), "the sign-in is kept");
#if !defined(_WIN32)
  check((fs::status(session).permissions() & (fs::perms::group_all | fs::perms::others_all)) == fs::perms::none,
        "readable by its owner only");
#endif
  std::vector<uint8_t> bytes;
  read_file(session, &bytes, 4096);
  check(std::string(bytes.begin(), bytes.end()).find("choomba") == std::string::npos, "the password is not stored");
  {
    Rig other;
    other.open();
    check(other.m().community().signed_in(), "another window is signed in too");
  }

  rig.click("browser.detail.report");
  check(rig.m().form() == Form::Report, "report");
  rig.click("browser.form.reason0");
  rig.type("selling stuff");
  rig.click("browser.form.target.creator");
  rig.click("browser.form.submit");
  check(rig.service->last("report") && rig.service->last("report")->body == "{\"id\":1,\"creator\":true,\"reason\":\"Spam: selling stuff\"}", "report body");
  rig.wait(0.5);  // The report dialog finishes fading out before the next action.

  // Sharing: the current preset's ideal note is read-only, and the tempo the
  // host is at offered as the recommended one.
  check(rig.e().preset().recommended_bpm == 0, "a preset starts without a tempo");
  const int shared_note = rig.e().preset().ideal_note;
  rig.live.host_bpm.store(128.4f);
  rig.click("browser.share");
  check(rig.m().form() == Form::Share && rig.m().input(0).text == rig.e().preset().name, "share is filled in with the name");
  check(rig.e().preset().recommended_bpm == 128, "the host's tempo is offered");
  rig.click("browser.form.bpm_up10");
  rig.click("browser.form.bpm_down1");
  check(rig.e().preset().recommended_bpm == 137 && rig.m().form() == Form::Share, "the tempo can be changed in the form");
  rig.live.host_bpm.store(90.0f);
  check(!rig.has("browser.form.ideal") && rig.e().preset().ideal_note == shared_note,
        "ideal note cannot be changed in the share form");
  rig.click("browser.field.2");
  rig.type("Kick, #zaag kick");
  rig.click("browser.field.1");
  rig.type("a \"quoted\" description");
  rig.service->mine_state = "processing";
  rig.click("browser.form.submit");
  rig.wait(0.3);
  const auto* publish = rig.service->last("publish");
  check(publish && publish->body.find("\"tags\":[\"kick\",\"zaag\"]") != std::string::npos, "tags are tidied");
  check(publish && publish->body.find("a \\\"quoted\\\" description") != std::string::npos, "text is escaped");
  if (publish) {
    const std::size_t from = publish->body.find("\"file\":\"") + 8;
    const std::string sent = publish->body.substr(from, publish->body.find('"', from) - from);
    const auto expected = fxp::encode(rig.e().preset(), 0);
    check(sent == base64(expected) && fxp::decode(expected)->patch.ideal_note == shared_note, "the file carries the preset's ideal note");
    check(fxp::decode(expected)->patch.recommended_bpm == 137, "and the recommended tempo");
  }
  check(rig.m().feed() == community::Feed::Mine && rig.m().form() == Form::Closed, "then My Presets");
  const std::size_t asked = rig.service->log.size();
  rig.service->mine_state = "published";
  rig.wait(4.5);
  check(rig.service->log.size() > asked && !rig.m().community().list().items.empty() && rig.m().community().list().items[0].state == "published",
        "a rendering preset is looked at again");

  // One's own preset.
  rig.click("browser.card.0");
  check(rig.has("browser.detail.edit") && !rig.has("browser.detail.report"), "own presets can be edited, not reported");
  rig.click("browser.detail.edit");
  rig.m().input(0).set("Renamed");
  rig.click("browser.form.submit");
  check(rig.service->last("edit") && rig.service->last("edit")->body.find("\"title\":\"Renamed\"") != std::string::npos, "edit");
  rig.wait(0.5);
  rig.click("browser.detail.state");
  check(rig.service->last("unpublish") != nullptr, "unpublish");
  rig.click("browser.detail.delete");
  check(rig.e().menu() && rig.e().menu()->modal() && !rig.service->last("delete"), "deleting asks first");
  rig.confirm(0);
  check(!rig.service->last("delete"), "cancel");
  rig.click("browser.detail.delete");
  rig.confirm(1);
  check(rig.service->last("delete") != nullptr, "delete");

  rig.click("browser.account");
  rig.click("browser.form.password");
  rig.type("choomba-1234");
  rig.key(Key::Tab);
  rig.type("choomba-5678");
  rig.key(Key::Tab);
  rig.type("choomba-5678");
  rig.key(Key::Enter);
  rig.wait(0.2);
  check(rig.service->last("account.password") && rig.service->last("account.password")->body == "{\"current\":\"choomba-1234\",\"new\":\"choomba-5678\"}",
        "change password");
  rig.click("browser.account");
  rig.click("browser.form.delete");
  rig.type("choomba-5678");
  rig.click("browser.form.submit");
  rig.wait(0.2);
  check(rig.service->last("account.delete") && !rig.m().community().signed_in() && !fs::exists(session), "delete account");

  rig.click("browser.account");
  rig.type("rebecca");
  rig.key(Key::Tab);
  rig.type("choomba-1234");
  rig.key(Key::Enter);
  rig.wait(0.2);
  rig.service->expire = true;
  rig.click("browser.feed.1");
  rig.wait(0.2);
  check(!rig.m().community().signed_in() && !fs::exists(session), "an ended sign-in is forgotten");
  rig.service->expire = false;
  rig.click("browser.account");
  rig.type("rebecca");
  rig.key(Key::Tab);
  rig.type("choomba-1234");
  rig.key(Key::Enter);
  rig.wait(0.2);
  rig.click("browser.account");
  rig.click("browser.form.signout");
  check(rig.service->last("logout") && !rig.m().community().signed_in() && !fs::exists(session), "sign out");
  // A token is only for the service that gave it.
  community::save_session(session, {"https://other.test", "rebecca", std::string(64, 'b')});
  Rig fresh;
  fresh.open();
  check(!fresh.m().community().signed_in(), "another service's token is not used");
  fs::remove(session);
}

// Modals fade out before they are taken down, and take no input while they do.
void test_fades() {
  library();
  fs::remove(config_dir() / "community-session");
  Rig rig;
  rig.open();
  rig.m().open_form(Form::NewFolder);
  rig.wait(0.3);
  check(rig.m().form_fade() == 1.0 && rig.has("browser.field.0"), "a form opens in full");
  rig.m().input(0).set("Pads");
  rig.m().close_form();
  rig.wait(0.05);
  const double fading = rig.m().form_fade();
  check(rig.m().form() == Form::Closed && rig.m().form_leaving() && fading > 0.1 && fading < 0.95,
        "closing fades the form out, it does not vanish");
  check(rig.m().input(0).text == "Pads", "its fields stay until it has gone");
  rig.click("browser.close");
  check(rig.e().browser_open(), "a form fading out takes no clicks");
  rig.wait(0.3);
  check(!rig.m().form_leaving() && rig.m().input(0).text.empty(), "gone, and its fields are cleared");

  // The pitch settings: a dialog, closed by DONE, fades before it is removed.
  rig.e().open_pitch_settings();
  rig.wait(0.3);
  check(rig.has("master.pitch.dialog.close"), "the dialog opens");
  rig.click("master.pitch.dialog.close");
  check(rig.has("master.pitch.dialog.close"), "and is still there while it fades out");
  rig.wait(0.3);
  check(!rig.has("master.pitch.dialog.close"), "then it is taken down");
}

// The private library: its list and quota, saving into a folder, moving, sharing a copy.
void test_library() {
  library();
  fs::remove(config_dir() / "community-session");
  Rig rig;
  rig.open();
  rig.m().show_feed(community::Feed::Library);
  check(rig.m().form() == Form::SignIn, "the library asks to sign in");
  rig.m().close_form();
  rig.m().community().sign_in("rebecca", "choomba-1234", false, [](const std::string&) {});
  rig.wait(0.3);
  check(rig.m().community().signed_in(), "signed in");
  rig.m().show_feed(community::Feed::Library);
  rig.wait(0.3);
  const auto* list = rig.service->last("presets");
  check(list && list->url.find("&library=1") != std::string::npos && list->url.find("&folder=") == std::string::npos,
        "the library is asked for");
  const community::List& found = rig.m().community().list();
  check(found.items.size() == 3 && found.items[1].state == "private" && found.items[1].folder == "Basses", "private cards");
  check(found.private_used == 42 && found.private_max == 100 && found.public_used == 7 && found.public_max == 200,
        "the quota is read");
  check(found.folders.size() == 2 && found.folders[0].name.empty() && found.folders[1].name == "Basses" && found.folders[1].count == 2,
        "and the folders, with the unfiled ones");
  rig.m().set_library_folder("Basses");
  rig.wait(0.3);
  list = rig.service->last("presets");
  check(list && list->url.find("&folder=Basses") != std::string::npos, "a folder is asked for by name");
  rig.m().set_library_folder("Basses");
  check(rig.m().library_folder().empty(), "and chosen again, let go");
  rig.m().set_library_folder(community::kUnfiled);
  rig.wait(0.3);
  list = rig.service->last("presets");
  check(list && list->url.find("&folder=%2F") != std::string::npos, "the unfiled ones are asked for as such");
  rig.draw();
  check(rig.has("browser.libfolder.0") && rig.has("browser.libfolder.1") && rig.has("browser.newfolder") &&
            !rig.has("browser.deletefolder"),
        "the folders, Unfiled included, are chips; the unfiled view has nothing to delete");
  rig.m().set_library_folder("Basses");
  rig.wait(0.3);
  rig.draw();
  check(rig.has("browser.deletefolder"), "a folder can be deleted");
  rig.click("browser.deletefolder");
  rig.confirm(1);
  const auto* removed = rig.service->last("folder.remove");
  check(removed && removed->body == "{\"name\":\"Basses\"}" && rig.m().library_folder().empty(), "after asking, it is removed");
  rig.m().new_folder();
  check(rig.m().form() == Form::NewFolder, "a new folder has its own form");
  rig.m().input(0).set("a/b");
  rig.m().submit();
  check(rig.m().form() == Form::NewFolder && !rig.m().form_error().empty() && !rig.service->last("folder.make"),
        "a slash is refused here");
  rig.m().input(0).set("Pads");
  rig.m().submit();
  rig.wait(0.3);
  const auto* made = rig.service->last("folder.make");
  check(made && made->body == "{\"name\":\"Pads\"}" && rig.m().form() == Form::Closed, "an empty folder is made");

  rig.m().save_online();
  check(rig.m().form() == Form::Save && rig.m().input(0).text == rig.e().preset().name, "saving offers the patch's name");
  rig.m().input(1).set("Basses");
  rig.m().submit();
  rig.wait(0.3);
  const auto* save = rig.service->last("save");
  check(save && save->post && save->body.find("\"folder\":\"Basses\"") != std::string::npos &&
            save->body.find("\"file\":\"") != std::string::npos,
        "the preset and its folder are sent");
  check(rig.m().form() == Form::Closed && rig.m().feed() == community::Feed::Library, "then the library is shown");

  rig.m().move_to_folder(2);
  check(rig.m().form() == Form::Move && rig.m().input(0).text == "Basses", "moving starts at the folder it is in");
  rig.m().input(0).set("Leads");
  rig.m().submit();
  rig.wait(0.3);
  const auto* move = rig.service->last("move");
  check(move && move->body == "{\"id\":2,\"folder\":\"Leads\"}", "the move is sent");

  rig.m().share_copy(2);
  check(rig.m().form() == Form::ShareCopy && rig.m().input(0).text == found.items[1].title, "a copy is shared under its title");
  rig.m().submit();
  rig.wait(0.3);
  const auto* share = rig.service->last("share");
  check(share && share->body.find("\"id\":2") != std::string::npos && share->body.find("\"file\"") == std::string::npos,
        "only the number goes up, not the file");

  rig.m().show_feed(community::Feed::Library);
  rig.wait(0.3);
  rig.m().select({BrowserEntry::Kind::Community, found.items[1].title, {}, 2});
  rig.wait(0.2);
  rig.draw();
  check(rig.has("browser.detail.move") && rig.has("browser.detail.sharecopy") && !rig.has("browser.detail.like"),
        "a private preset can be moved and shared, not liked");
}

void test_surroundings() {
  library();
  Rig rig;
  rig.open();
  rig.click("browser.feed.0");
  rig.click("browser.card.2");
  rig.e().set_size({1800, 1100});
  rig.wait(0.2);
  check(rig.e().browser_open() && rig.e().find("browser")->bounds().w == 1800 && rig.m().selected_card(),
        "a resize keeps the browser and what is chosen");
  rig.e().set_size({});
  // The host loads another state.
  {
    std::lock_guard<std::mutex> lock(rig.live.blob.mu);
    rig.live.blob.preset = factory_patch(7);
  }
  rig.live.preset_index = 7;
  rig.live.blob.generation.fetch_add(1);
  rig.wait(0.2);
  check(rig.e().browser_open() && write_patch(rig.e().preset()) == write_patch(factory_patch(7)), "a host state load goes on beneath");
  check(rig.e().wants_text() && rig.e().wants_escape(), "the keyboard is wanted while it is open");
  // Clicking beside the panel closes it.
  rig.e().press(5, 400, MouseButton::Left, false, false, rig.now += 1.0);
  rig.e().release(5, 400, MouseButton::Left);
  rig.wait(0.2);
  check(!rig.e().browser_open() && !rig.e().wants_text(), "a click beside it closes it");
  check(!rig.e().key({Key::Char, 'x'}), "and keys are the host's again");
  // Closing the editor with requests under way.
  Rig leaving;
  leaving.open();
  leaving.service->hold = true;
  leaving.click("browser.feed.0");
  leaving.editor.reset();
}

// Random clicks, keys, wheel turns, answers and resizes: nothing may crash.
void test_random(int steps) {
  library();
  std::mt19937 rng(2077);
  auto pick = [&](int n) { return static_cast<int>(rng() % static_cast<unsigned>(n)); };
  auto rig = std::make_unique<Rig>();
  rig->open();
  for (int i = 0; i < steps; ++i) {
    Editor& e = rig->e();
    if (!e.browser_open() && !e.menu_open()) rig->open();
    const Size s = e.window();
    const double x = pick(s.w), y = pick(s.h);
    switch (pick(16)) {
      case 0: case 1: case 2: case 3: case 4: case 5:
        rig->now += pick(2) ? 1.0 : 0.05;
        e.move(x, y);
        e.press(x, y, MouseButton::Left, false, false, rig->now);
        if (pick(5) == 0) e.drag(x + pick(60) - 30, y + pick(200) - 100, false, false);
        if (pick(8)) e.release(x, y, MouseButton::Left);
        break;
      case 6: {
        const Key keys[] = {Key::Enter, Key::Escape, Key::Backspace, Key::Delete, Key::Left, Key::Right, Key::Up,
                            Key::Down, Key::Home, Key::End, Key::Tab, Key::PageUp, Key::PageDown};
        e.key({keys[pick(13)], 0, pick(2) == 0, false, {}});
        break;
      }
      case 7: e.key({Key::Char, static_cast<char32_t>(pick(3) ? 'a' + pick(26) : " /#,"[pick(4)]), false, pick(12) == 0, {}}); break;
      case 8: e.wheel(x, y, pick(2) ? 1 : -3, false, false, rig->now); break;
      case 9: rig->service->offline = pick(5) == 0; break;
      case 10: rig->service->hold = pick(3) == 0; break;
      case 11: rig->service->expire = pick(8) == 0; break;
      case 12: if (pick(6) == 0) e.set_size({kMinWidth + pick(700), kMinHeight + pick(400)}); break;
      case 13: {
        static const char* ids[] = {"browser.feed.0", "browser.feed.4", "browser.folder.0", "browser.folder.1",
                                    "browser.card.0", "browser.card.1", "browser.share", "browser.account",
                                    "browser.view", "browser.motion", "browser.form.submit", "browser.detail.like",
                                    "browser.detail.save", "browser.detail.preview", "browser.detail.load"};
        const char* id = ids[pick(15)];
        if (rig->has(id)) rig->click(id);
        break;
      }
      case 14: rig->service->cards = pick(4) ? 9 : 0; break;
      case 15: if (pick(40) == 0) { rig = std::make_unique<Rig>(); rig->open(); } break;
    }
    rig->wait(0.02 * pick(4));
    if (i % 7 == 0) rig->draw();
  }
  check(true, "random input");
}

// Pictures of the browser, for looking at.
void pictures(const fs::path& out) {
  library();
  fs::remove(config_dir() / "community-session");
  fs::remove(config_dir() / "browser.txt");
  if (!g_mp3.empty())
    for (const char* name : {"Kick VORTEX", "BOOP C", "DING DONG", "SOGGY TOAST"})
      write_file_atomic(presets_dir() / "Factory Presets" / (std::string(name) + ".mp3"), g_mp3.data(), g_mp3.size());
  Rig rig;
  const auto skin = bake_skin(ThemeSpec{}, 100, Size{});
  rig.open();
  rig.click("browser.folder.1");
  rig.wait(0.4);
  rig.draw((out / "installed.png").string(), skin);
  rig.click("browser.feed.0");
  rig.wait(0.5);
  rig.draw((out / "trending.png").string(), skin);
  rig.click("browser.card.1");
  rig.hold("browser.detail.preview");
  float l[512] = {}, r[512] = {};
  for (int i = 0; i < 4; ++i) rig.live.audio_preview.mix(l, r, 512, 48000, 1.0f);
  rig.wait(0.5);
  rig.draw((out / "detail.png").string(), skin);
  rig.let_go();
  rig.click("browser.view");
  rig.wait(0.3);
  rig.draw((out / "list.png").string(), skin);
  rig.click("browser.view");
  rig.click("browser.account");
  rig.click("browser.form.switch");
  rig.type("rebecca");
  rig.key(Key::Tab);
  rig.type("choomba-1234");
  rig.wait(0.3);
  rig.draw((out / "register.png").string(), skin);
  rig.key(Key::Tab);
  rig.type("choomba-1234");
  rig.key(Key::Enter);
  rig.wait(0.3);
  rig.e().send(Edit::of(EditKind::IdealNote, 0, 0, 41));
  rig.click("browser.share");
  rig.click("browser.field.1");
  rig.type("A short description of the preset, long enough to wrap onto a second line in the field.");
  rig.click("browser.field.2");
  rig.type("kick, zaag");
  rig.wait(5.0);
  rig.draw((out / "share.png").string(), skin);
  rig.click("browser.form.cancel");
  rig.service->hold = true;
  rig.click("browser.feed.1");
  rig.draw((out / "loading.png").string(), skin);
  rig.service->hold = false;
  rig.wait(0.3);

  // The private library: the list with its folders and quota, a folder open, and the forms.
  rig.m().show_feed(community::Feed::Library);
  rig.wait(0.5);
  rig.draw((out / "library.png").string(), skin);
  rig.click("browser.libfolder.1");
  rig.wait(0.4);
  rig.draw((out / "library-folder.png").string(), skin);
  rig.click("browser.card.1");
  rig.wait(0.3);
  rig.draw((out / "library-detail.png").string(), skin);
  rig.m().save_online();
  rig.wait(0.2);
  rig.draw((out / "library-save-form.png").string(), skin);
  rig.m().close_form();
  rig.m().move_to_folder(2);
  rig.wait(0.2);
  rig.draw((out / "library-move-form.png").string(), skin);
  rig.m().close_form();
}

}  // namespace

int main(int argc, char** argv) {
  const fs::path root = fs::temp_directory_path() /
                        ("zaagbaker-browser-test-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  fs::create_directories(root);
  set_env("XDG_CONFIG_HOME", root / "config");
  set_env("XDG_CACHE_HOME", root / "cache");
  set_env("APPDATA", root / "config");
  set_env("LOCALAPPDATA", root / "cache");
  fs::path png;
  std::string only;
  int steps = 1500;
  for (int i = 1; i + 1 < argc; i += 2) {
    if (std::string(argv[i]) == "--png") png = argv[i + 1];
    if (std::string(argv[i]) == "--steps") steps = std::atoi(argv[i + 1]);
    if (std::string(argv[i]) == "--fixture") read_file(argv[i + 1], &g_mp3, 1u << 20);
    if (std::string(argv[i]) == "--only") only = argv[i + 1];  // run just one of the tests below
  }
  if (!png.empty()) {
    fs::create_directories(png);
    pictures(png);
  } else {
    auto run = [&only](const char* name, const std::function<void()>& test) {
      if (!only.empty() && only != name) return;
      const int before = failures;
      test();
      std::printf("%-14s %s\n", name, failures == before ? "ok" : "FAIL");
      std::fflush(stdout);
    };
    run("installed", test_installed);
    run("previews", test_local_previews);
    run("keyboard", test_keyboard);
    run("community", test_community);
    run("accounts", test_accounts);
    run("library", test_library);
    run("fades", test_fades);
    run("surroundings", test_surroundings);
    run("random", [&] { test_random(steps); });
  }
  std::error_code ec;
  fs::remove_all(root, ec);
  std::printf(failures == 0 ? "browser ALL OK\n" : "%d browser FAILURE(S)\n", failures);
  return failures == 0 ? 0 : 1;
}
