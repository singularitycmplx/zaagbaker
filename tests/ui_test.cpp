// The editor without a window: theme derivation, settings, skin baking and its disk cache,
// the layout of the component tree, the two scrolling columns of the signal path, every mouse
// interaction (editing, adding, removing, reordering and folding modules, linking), that the
// editor and the synth stay equal, and that cached layers never show stale content.
// Uses a temporary directory for every file; the user's own settings are not touched.
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <map>
#include <memory>
#include <filesystem>
#include <random>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "presets_generated.h"
#include "rack/chain.h"
#include "rack/fxp.h"
#include "rack/legacy.h"
#include "rack/patch_io.h"
#include "ui/assets.h"
#include "ui/editor.h"
#include "ui/link_ui.h"
#include "ui/piano.h"
#include "ui/preset_library.h"
#include "ui/rack_view.h"
#include "ui/modulation.h"
#include "ui/renderer_cairo.h"
#include "ui/sample_library.h"
#include "ui/skin.h"
#include "ui/storage.h"

using namespace zaagbaker;
using namespace zaagbaker::ui;
// Populated patches to test with, built from the preset data. Unused envelope points hold the same
// values as in a loaded state, as the plugin's own factory patch does.
Patch factory_patch(int index) {
  Patch p = legacy::from_preset(kPresets[std::clamp(index, 0, kPresetCount - 1)]);
  for (int id = 0; id < kModSources; ++id) write_env(p, id, read_env(p, id));
  return p;
}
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

// The most contrast any colour can have against bg.
double best_contrast(const Color& bg) { return std::max(contrast(rgb(0xFFFFFF), bg), contrast(rgb(0), bg)); }

void test_theme() {
  std::mt19937 rng(7);
  std::vector<ThemeSpec> specs;
  for (const NamedTheme& t : builtin_themes()) specs.push_back(t.spec);
  for (int i = 0; i < 500; ++i) specs.push_back({rgb(rng()), rgb(rng()), rgb(rng()), rgb(rng()), (rng() & 1) != 0});
  // The nasty ones: everything the same colour.
  for (uint32_t c : {0x000000u, 0xFFFFFFu, 0x777777u, 0xFF0000u})
    specs.push_back({rgb(c), rgb(c), rgb(c), rgb(c), false});
  int bad = 0;
  for (const ThemeSpec& s : specs) {
    const Theme t = derive_theme(s);
    const double best = best_contrast(t.panel) - 0.05;
    if (contrast(t.text, t.panel) < std::min(7.0, best)) ++bad;
    if (contrast(t.text_dim, t.panel) < std::min(4.5, best)) ++bad;
    for (int i = 0; i < 3; ++i)
      if (contrast(t.accent(i), t.panel) < std::min(3.0, best)) ++bad;
    if (contrast(t.on_primary, t.primary) < 3.0) ++bad;
  }
  check(bad == 0, "derived colours keep their contrast (" + std::to_string(bad) + " misses)");

  Color c;
  check(parse_hex("#a1B2c3", &c) && to_hex(c) == "#A1B2C3", "hex round trip");
  check(!parse_hex("#12345", &c) && !parse_hex("12345G", &c) && !parse_hex("", &c), "bad hex rejected");
  for (int i = 0; i < 200; ++i) {
    const Color in = rgb(rng());
    check(to_hex(from_hsv(to_hsv(in))) == to_hex(in), "HSV round trip " + to_hex(in));
  }
}

void test_settings() {
  Settings s;
  s.theme = builtin_themes()[2].spec;
  s.theme.auto_tertiary = true;
  s.scale = 150;
  s.size = {1444, 932};
  Settings back;
  check(settings_from_json(settings_to_json(s), &back) && back == s, "settings JSON round trip");
  Settings untouched = s;
  for (const char* junk : {"", "   ", "nonsense", "{\"scale\": 1", "[1,2]"})
    check(!settings_from_json(junk, &untouched) && untouched == s, std::string("junk rejected: ") + junk);
  Settings partial;
  check(settings_from_json("{\"primary\":\"#010203\",\"scale\":999,\"background\":\"red\"}", &partial) &&
            to_hex(partial.theme.primary) == "#010203" && partial.scale == 100 &&
            partial.theme.background == ThemeSpec{}.background,
        "bad values keep defaults");

  Settings sized;
  check(settings_from_json("{\"width\": 12, \"height\": 999999}", &sized) &&
            sized.size == Size{kMinWidth, kMaxHeight},
        "stored sizes are clamped");

  check(load_settings() == Settings{}, "no file gives defaults");
  check(settings_stamp() == 0, "no file has no stamp");
  check(save_settings(s) && load_settings() == s && settings_stamp() != 0, "settings save and load");
}

bool has_ink(const Image& img) {
  for (uint32_t p : img.px)
    if (p >> 24) return true;
  return false;
}

// Every component under `c`, in drawing order.
void collect_all(Component& c, std::vector<Component*>& out) {
  out.push_back(&c);
  for (const auto& child : c.children()) collect_all(*child, out);
}

std::vector<std::string> sprite_keys(const SpriteNeeds& n) {
  std::vector<std::string> keys;
  for (const auto& [w, h] : n.buttons)
    for (const char* state : {"n", "h", "p", "on", "off", "offon0", "offon1", "offon2"})
      keys.push_back("btn/" + std::to_string(w) + "x" + std::to_string(h) + "/" + state);
  for (const auto& [w, h] : n.pills) keys.push_back("pill/" + std::to_string(w) + "x" + std::to_string(h));
  for (int r : n.knobs)
    for (const char* part : {"body", "body_off", "ptr", "ptr_off", "arc0", "arc2", "arcoff1"})
      keys.push_back("knob/" + std::to_string(r) + "/" + part);
  for (int w : n.bars)
    for (const char* part : {"track", "fill0", "off2"}) keys.push_back("bar/" + std::to_string(w) + "/" + part);
  for (const auto& [w, h] : n.cards) keys.push_back("card/" + std::to_string(w) + "x" + std::to_string(h));
  for (const auto& [w, h] : n.wells) keys.push_back("well/" + std::to_string(w) + "x" + std::to_string(h));
  return keys;
}

void check_sprites(const Skin& skin, Size size, const std::string& at) {
  Editor e;
  e.set_size(size);
  auto need_all = [&](const std::string& what) {
    StaticScene scene;
    SpriteNeeds needs;
    e.collect(scene, needs);
    for (const auto& key : sprite_keys(needs)) check(skin.find(key) != nullptr, "missing sprite " + key + what + at);
    return needs;
  };
  for (const bool classic : {false, true})
  for (const Page page : {Page::Oscillators, Page::Signal}) {
    e.set_classic(classic);
    e.show_page(page);
    e.tick(0.0);
    for (int preset = 0; preset < kPresetCount; ++preset) {
      e.set_preset(kPresets[preset]);
      e.tick(0.0);
      need_all("");
    }
    // Every kind of module, open and folded.
    for (const bool folded : {false, true}) {
      const Patch show = showroom_patch();
      for (int i = 0; i < show.rack.count; ++i) e.choice("fold." + std::to_string(show.rack.modules[i].uid)) = folded;
      e.set_patch(factory_patch(0));
      e.set_patch(show);
      e.relayout();
      e.tick(0.0);
      const SpriteNeeds needs = need_all(folded ? " (folded)" : " (showroom)");
      // The classic page has no scrolling rack.
      if (page == Page::Signal && !classic)
        check(!needs.cards.empty() && (folded ? true : !needs.wells.empty()), "scrolling panels ask for sprites" + at);
    }
  }
  for (const char* icon : {"left", "right", "down", "more", "close", "gear"})
    for (const char* state : {"n", "on", "off"})
      check(skin.find(std::string("icon/") + icon + "/" + state) != nullptr, "missing icon" + at);
}

void test_skin() {
  for (const int scale : kScales) {
    const auto skin = bake_skin(ThemeSpec{}, scale);
    const std::string at = " at " + std::to_string(scale);
    for (const char* key : {"static/signal", "classic/osc", "classic/signal"}) {
      const Image* img = skin->find(key);
      check(img && img->w == kWidth * scale / 100 && img->h == kHeight * scale / 100, std::string(key) + at);
      if (img) {
        bool opaque = true;
        for (uint32_t p : img->px) opaque = opaque && (p >> 24) == 255;
        check(opaque, std::string(key) + " is opaque" + at);
      }
    }
    for (const auto& [name, img] : skin->images) check(has_ink(img), "empty sprite " + name + at);
    // Glows fade out inside their margins: nothing visible is left at a sprite's edge.
    for (const auto& [name, img] : skin->images) {
      if (name.rfind("btn/", 0) != 0 && name.rfind("dot/", 0) != 0 && name.rfind("thumb/", 0) != 0 &&
          name.rfind("bar/", 0) != 0)
        continue;
      uint32_t strongest = 0;
      for (int x = 0; x < img.w; ++x) strongest = std::max({strongest, img.row(0)[x] >> 24, img.row(img.h - 1)[x] >> 24});
      for (int y = 0; y < img.h; ++y) strongest = std::max({strongest, img.row(y)[0] >> 24, img.row(y)[img.w - 1] >> 24});
      check(strongest <= 4, "sprite fades out before its edge: " + name + at + " (" + std::to_string(strongest) + ")");
    }
    check_sprites(*skin, {}, at);
  }
  std::string out;
  check(!expand_asset("button", Vars{}, &out), "unfilled template is refused");
  check(!expand_asset("no_such_asset", Vars{}, &out), "unknown template is refused");
}

void test_cache(const fs::path& root) {
  const fs::path dir = root / "skins";
  const ThemeSpec spec = builtin_themes()[1].spec;
  bool hit = true;
  const auto first = load_or_bake_skin(spec, 100, dir, &hit);
  check(!hit, "first load bakes");
  const auto second = load_or_bake_skin(spec, 100, dir, &hit);
  check(hit, "second load comes from disk");
  bool same = first->images.size() == second->images.size();
  for (const auto& [name, img] : first->images) {
    const Image* other = second->find(name);
    same = same && other && other->w == img.w && other->h == img.h && other->px == img.px;
  }
  check(same, "cached images are identical");

  const uint64_t key = skin_key(spec, 100);
  check(key != skin_key(spec, 125) && key != skin_key(ThemeSpec{}, 100), "key depends on theme and scale");
  const fs::path file = skin_cache_file(dir, key);
  std::map<std::string, Image> images;
  check(load_skin_cache(file, key, &images), "cache file loads");
  check(!load_skin_cache(file, key + 1, &images) && images.empty(), "wrong key refused");

  std::vector<uint8_t> bytes;
  check(read_file(file, &bytes, 128u << 20), "read cache file");
  const fs::path bad = dir / "bad.bin";
  for (const std::size_t at : {std::size_t{0}, std::size_t{9}, std::size_t{21}, bytes.size() / 2, bytes.size() - 1}) {
    auto copy = bytes;
    copy[at] ^= 0x5A;
    write_file_atomic(bad, copy.data(), copy.size());
    check(!load_skin_cache(bad, key, &images), "flipped byte refused at " + std::to_string(at));
  }
  for (const std::size_t size : {std::size_t{0}, std::size_t{5}, std::size_t{30}, bytes.size() / 3, bytes.size() - 1}) {
    write_file_atomic(bad, bytes.data(), size);
    check(!load_skin_cache(bad, key, &images), "truncated file refused at " + std::to_string(size));
  }
  // A damaged file is replaced by a fresh bake.
  write_file_atomic(file, bytes.data(), bytes.size() / 2);
  load_or_bake_skin(spec, 100, dir, &hit);
  check(!hit && load_skin_cache(file, key, &images), "damaged cache is rebaked");

  // Pruning removes the oldest skins and nothing else.
  const fs::path many = root / "prune";
  const char data[4] = {1, 2, 3, 4};
  for (int i = 0; i < 6; ++i) {
    const fs::path p = many / ("skin-" + std::to_string(i) + ".zbsk");
    write_file_atomic(p, data, sizeof data);
    fs::last_write_time(p, fs::file_time_type::clock::now() - std::chrono::hours(10 - i));
  }
  write_file_atomic(many / "keep.txt", data, sizeof data);
  prune_skin_cache(many, 3, 1000);
  check(fs::exists(many / "keep.txt") && fs::exists(many / "skin-5.zbsk") && fs::exists(many / "skin-3.zbsk") &&
            !fs::exists(many / "skin-2.zbsk") && !fs::exists(many / "skin-0.zbsk"),
        "prune by count");
  prune_skin_cache(many, 3, 1);
  check(fs::exists(many / "skin-5.zbsk") && !fs::exists(many / "skin-4.zbsk"), "prune by size keeps the newest");
}

std::shared_ptr<const Skin> wait_for(SkinLoader& loader, const ThemeSpec& spec) {
  for (int i = 0; i < 1000; ++i) {
    auto skin = loader.current();
    if (skin && skin->theme.spec == spec) return skin;
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  return nullptr;
}

void test_loader() {
  const ThemeSpec spec = builtin_themes()[3].spec;
  const fs::path file = skin_cache_file(cache_dir(), skin_key(spec, 100));
  {
    SkinLoader loader;
    loader.request(spec, 100, false);
    check(wait_for(loader, spec) != nullptr, "loader delivers a preview");
    check(!fs::exists(file), "a preview is not written to disk");
    loader.request(spec, 100, true);  // the commit at the end of a drag
  }
  // The destructor may drop a request that had not started; ask again and wait for the file.
  {
    SkinLoader loader;
    loader.request(spec, 100, true);
    check(wait_for(loader, spec) != nullptr, "loader delivers a saved skin");
    for (int i = 0; i < 500 && !fs::exists(file); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    check(fs::exists(file), "a commit is written to disk");
  }
  for (int i = 0; i < 20; ++i) {  // closing while a bake is running must be safe
    SkinLoader loader;
    loader.request(ThemeSpec{}, 150, false);
    std::this_thread::sleep_for(std::chrono::milliseconds(i));
  }
}

// Window sizes for the resizing tests: the limits, the design size, and awkward ones.
const std::vector<Size> kSizes = {{kMinWidth, kMinHeight}, {kWidth, kHeight},     {kMaxWidth, kMaxHeight},
                                  {kMinWidth, kMaxHeight}, {kMaxWidth, kMinHeight}, {1103, 801},
                                  {1357, 903},             {1998, 1297}};

std::string name_of(Size s) { return std::to_string(s.w) + "x" + std::to_string(s.h); }
std::string at_rect(const Rect& r) {
  return "(" + std::to_string(r.x) + "," + std::to_string(r.y) + " " + std::to_string(r.w) + "x" + std::to_string(r.h) + ")";
}

bool inside(const Rect& in, const Rect& out) {
  return in.x >= out.x && in.y >= out.y && in.x + in.w <= out.x + out.w && in.y + in.h <= out.y + out.h;
}
bool overlap(const Rect& a, const Rect& b) {
  return std::min(a.x + a.w, b.x + b.w) - std::max(a.x, b.x) > 0.5 &&
         std::min(a.y + a.h, b.y + b.h) - std::max(a.y, b.y) > 0.5;
}

// ---- Helpers on a patch ----

constexpr int kMain = legacy::kUidMainEq, kShaperUid = legacy::kUidShaper, kFlangerUid = legacy::kUidFlanger,
              kSpaceUid = legacy::kUidSpace, kSideUid = legacy::kUidSideEq, kPostUid = legacy::kUidPostEq,
              kClipperUid = legacy::kUidClipper;

const ModuleData& module_of(const Patch& p, int uid) {
  const ModuleData* m = find_module(p.rack, uid);
  if (!m) {
    std::printf("no module %d\n", uid);
    std::exit(1);
  }
  return *m;
}
const BandData& band_of(const Patch& p, int uid, int band) { return module_of(p, uid).eq.band[band]; }
std::vector<int> order_of(const Patch& p) {
  std::vector<int> out;
  for (int i = 0; i < p.rack.count; ++i) out.push_back(p.rack.modules[i].uid);
  return out;
}
bool same_bytes(const Patch& a, const Patch& b) { return write_patch(a) == write_patch(b); }
std::string module_id(int uid, const std::string& part = {}) {
  return "module." + std::to_string(uid) + (part.empty() ? "" : "." + part);
}

// Nothing about a patch that should hold after any sequence of edits is broken.
void check_patch(const Patch& p, const std::string& at) {
  check(p.rack.count >= 0 && p.rack.count <= kMaxModules, "rack size " + at);
  std::set<int> uids;
  for (int i = 0; i < p.rack.count; ++i) {
    const ModuleData& m = p.rack.modules[i];
    check(m.uid > 0 && uids.insert(m.uid).second, "uids are unique " + at);
    for (int k = 0; k < module_info(m.type).params; ++k) check(std::isfinite(m.p[k]), "finite setting " + at);
    if (m.type == ModuleType::Shaper) {
      const ShaperData& s = m.shaper;
      check(s.points >= 2 && s.points <= kMaxShaperPoints && s.x[0] == 0.0f && s.x[s.points - 1] == 1.0f,
            "shaper ends " + at);
    }
  }
  for (int t = 0; t < kModuleTypes; ++t)
    check(count_of(p.rack, static_cast<ModuleType>(t)) <= kModules[t].cap, "module cap " + at);
  check(p.route_count >= 0 && p.route_count <= kMaxRoutes, "route count " + at);
  for (int r = 0; r < std::clamp(p.route_count, 0, kMaxRoutes); ++r)
    check(valid_target(p, p.routes[r].target) && p.routes[r].source >= 0 && p.routes[r].source < kModSources,
          "every route has a destination " + at);
  for (int env = 0; env < kModSources; ++env) {
    int n = 0;
    for (int k = 0; k < p.route_count; ++k) n += p.routes[k].source == env && p.routes[k].target >= 1;
    check(n <= kLinksPerEnvelope, "at most four links " + at);
  }
}

// The scrolling area a component is in, or null.
ScrollView* view_of(Component& c, const Component* wanted, ScrollView* current = nullptr, bool* found = nullptr) {
  bool here = false;
  if (!found) found = &here;
  if (&c == wanted) {
    *found = true;
    return current;
  }
  ScrollView* inner = c.clips_children() ? static_cast<ScrollView*>(&c) : current;
  for (const auto& child : c.children()) {
    ScrollView* v = view_of(*child, wanted, inner, found);
    if (*found) return v;
  }
  return nullptr;
}

// The scrolling areas a component is in, outermost first.
std::vector<ScrollView*> views_over(Component& root, const Component* wanted) {
  std::vector<ScrollView*> chain;
  std::function<bool(Component&)> find = [&](Component& c) {
    if (&c == wanted) return true;
    if (c.clips_children()) chain.push_back(static_cast<ScrollView*>(&c));
    for (const auto& child : c.children())
      if (find(*child)) return true;
    if (c.clips_children()) chain.pop_back();
    return false;
  };
  find(root);
  return chain;
}

// An editor with a stand-in synth: the audio side's copy of the patch and its chain, fed by the
// queue and by host parameter changes, in the order the plugin takes them in a block.
struct Rig {
  LiveState live;
  std::unique_ptr<EditQueue> queue = std::make_unique<EditQueue>();
  std::unique_ptr<NoteQueue> notes = std::make_unique<NoteQueue>();
  Patch audio = factory_patch(0);
  std::unique_ptr<rack::Chain> chain = std::make_unique<rack::Chain>();
  std::vector<std::pair<int, double>> host;     // every parameter call of the editor
  std::vector<std::pair<int, double>> pending;  // those the audio side has not had yet
  std::vector<int> latency_requests;
  double phase = 0.0;
  int loaded = -1;  // the factory preset the audio side's patch came from
  struct Host : EditorHost {
    int previews = 0, commits = 0, scales = 0, finished = 0;
    std::vector<Size> sizes;
    void settings_changed(bool commit) override { ++(commit ? commits : previews); }
    void scale_chosen() override { ++scales; }
    void resize_to(Size s) override { sizes.push_back(s); }
    void resize_finished() override { ++finished; }
  } window;
  std::unique_ptr<Editor> editor;
  double now = 10.0;

  explicit Rig(int preset = 0, Page page = Page::Signal, Size size = {}) {
    load(preset);
    EditorContext ctx;
    ctx.edits = queue.get();
    ctx.notes = notes.get();
    ctx.live = &live;
    ctx.set_param = [this](int id, double v) {
      host.push_back({id, v});
      pending.push_back({id, v});
      // The synth reports the master pitch back to the editor once the host has passed it on.
      if (id == kParamMasterPitch) live.master_pitch_norm = static_cast<float>(v);
      if (id == kParamPitchAlgorithm) live.pitch_algorithm = static_cast<int>(std::round(v * 2));
      if (id >= kParamMasterGrain && id <= kParamMasterFormants) {
        static constexpr float lo[] = {10, 0, 0, -12}, hi[] = {40, 1, 20000, 12};
        const int i = id - kParamMasterGrain;
        live.pitch_settings[i] = lo[i] + static_cast<float>(v) * (hi[i] - lo[i]);
      }
      if (id == kParamEnvelopeOverrideOn) live.envelope_override_on = v >= 0.5;
      if (id == kParamEnvelopeOverrideRestart) live.envelope_override_restart = v >= 0.5;
      if (id == kParamEnvelopeOverride) live.envelope_override_beats = static_cast<float>(v * kEnvelopeOverrideBeats);
    };
    ctx.set_rack_latency = [this](int count) { latency_requests.push_back(count); };
    // The synth's side of a preset from the library: the same hand-over as a state load.
    ctx.load_patch = [this](const Patch& p, int base) {
      take_edits();
      loaded = base;
      live.preset_index = 0;  // the plugin clamps to its one-entry factory list
      {
        std::lock_guard<std::mutex> lock(live.blob.mu);
        live.blob.preset = p;
      }
      audio = p;
      chain->load(audio);
      publish();
      live.blob.generation.fetch_add(1);
    };
    editor = std::make_unique<Editor>(ctx, &window);
    editor->set_size(size);
    if (page == Page::Oscillators && kHasOscillatorPage) editor->set_classic(true);
    editor->show_page(page);
    wait(0.5);
    // The standard layout opens on the oscillator cards. The tests of the modules below start
    // scrolled past them, with the first module where the path would otherwise begin.
    if (auto* block = editor->find("oscillators"); block && size == Size{}) {
      view("scroll.rack").scroll_to(kPastOscillators);
      wait(0.05);
    }
  }
  static constexpr int kPastOscillators = 360;
  Editor& e() { return *editor; }

  // ---- The audio side ----
  void publish() {
    for (int i = 0; i < kHostBindings; ++i) {
      const ModuleData* m = first_of(audio.rack, kHostBinding[i].type);
      live.host_value[i] = m ? m->p[kHostBinding[i].index] : 0.0f;
      live.host_uid[i] = m ? m->uid : 0;
    }
  }
  void apply(const Edit& e) {
    apply_edit(audio, e);
    chain->apply(audio, e);
    publish();
  }
  // What the editor has queued, applied: a block takes it before anything else.
  void take_edits() {
    queue->drain([&](const Edit& edit) { apply(edit); });
  }
  // A preset change on the audio side. Selecting the current one again keeps the edits (to go
  // back to the factory data, load it as a state).
  void load(int preset) {
    take_edits();
    if (preset != loaded) audio = factory_patch(preset);
    loaded = preset;
    live.preset_index = 0;  // like the plugin, whose factory list has one entry
    {
      std::lock_guard<std::mutex> lock(live.blob.mu);
      live.blob.preset = audio;
    }
    live.blob.generation.fetch_add(1);
    chain->load(audio);
    publish();
  }
  // A state the host loads, as the plugin publishes it.
  void state_load(const Patch& p) {
    take_edits();
    {
      std::lock_guard<std::mutex> lock(live.blob.mu);
      live.blob.preset = p;
    }
    audio = p;
    chain->load(audio);
    publish();
    live.blob.generation.fetch_add(1);
    wait(0.1);
  }
  // A host parameter change arriving at the audio side.
  void automate(int id, double normalised) {
    for (int i = 0; i < kHostBindings; ++i) {
      const HostBinding& b = kHostBinding[i];
      if (b.id != id) continue;
      if (const ModuleData* m = first_of(audio.rack, b.type))
        apply(Edit::param(m->uid, b.index, host_plain(i, normalised)));
    }
    if (id == kParamEnvelopeOverrideOn) live.envelope_override_on = normalised >= 0.5;
    if (id == kParamEnvelopeOverrideRestart) live.envelope_override_restart = normalised >= 0.5;
    if (id == kParamEnvelopeOverride)
      live.envelope_override_beats = static_cast<float>(normalised * kEnvelopeOverrideBeats);
  }
  void sound(int samples) {
    float env[kModSources];
    for (float& v : env) v = 0.5f;
    if (chain->take_control_request()) chain->control(audio, env);
    bool finite = true;
    for (int i = 0; i < samples; ++i) {
      double l = 0, r = 0;
      chain->process(0.3 * std::sin(phase += 0.07), l, r);
      finite = finite && std::isfinite(l) && std::isfinite(r);
    }
    chain->control(audio, env);
    if (!finite) {
      check(false, "the stand-in synth's output stays finite");
      chain->load(audio);
    }
  }
  // One block: the editor's edits first, then the parameter changes.
  void drain() {
    take_edits();
    for (const auto& [id, v] : pending) automate(id, v);
    pending.clear();
    sound(16);
  }
  // Lets everything arrive, then: do both sides hold the same patch?
  bool in_step() {
    for (int i = 0; i < 60; ++i) {
      drain();
      editor->tick(now += 1.0 / 60);
    }
    return same_bytes(audio, editor->preset());
  }

  // ---- The window ----
  // Time passes in frames.
  void wait(double seconds) {
    for (double t = 0; t < seconds; t += 1.0 / 60) editor->tick(now += 1.0 / 60);
  }
  Component& peek(const std::string& id) {
    Component* c = editor->find(id);
    if (!c) {
      std::printf("no component %s\n", id.c_str());
      std::exit(1);
    }
    return *c;
  }
  bool has(const std::string& id) { return editor->find(id) != nullptr; }
  ScrollView& view(const std::string& id) { return dynamic_cast<ScrollView&>(peek(id)); }
  // Scrolls a component into sight, if it is in a scrolling column.
  Component& reveal(const std::string& id) {
    editor->tick(now += 1.0 / 60);
    Component& c = peek(id);
    for (ScrollView* v : views_over(editor->root(), &c)) {
      const Rect f = c.footprint(), box = v->bounds();
      const bool across = v->horizontal();
      // Clear of the faded edges.
      const double fade = v->fade_depth();
      const double start = across ? f.x : f.y, length = across ? f.w : f.h;
      const double lo = (across ? box.x : box.y) + fade, hi = (across ? box.x + box.w : box.y + box.h) - fade;
      if (start < lo) v->scroll_to(v->offset() - (lo - start) - 4);
      else if (start + length > hi) v->scroll_to(v->offset() + std::min(start + length - hi + 4, start - lo));
      editor->tick(now += 1.0 / 60);
      const Rect g = c.footprint();
      const double at = across ? g.x : g.y;
      check(at >= lo - 0.01 && (at + length <= hi + 0.01 || length > hi - lo),
            "can be scrolled into sight, clear of the fade: " + id);
    }
    return c;
  }
  PointEditor& graph(const std::string& id) {
    auto* g = dynamic_cast<PointEditor*>(&reveal(id));
    if (!g) {
      std::printf("no graph %s\n", id.c_str());
      std::exit(1);
    }
    return *g;
  }
  Point centre(const std::string& id) {
    const Rect r = reveal(id).bounds();
    return {r.x + r.w / 2, r.y + r.h / 2};
  }
  // Where a module card is gripped (by the dots left of its name), after scrolling to it.
  Point title(int uid) {
    Component& card = reveal(module_id(uid));
    // The top of a tall card must be in sight, not just some of it.
    ScrollView& v = view("scroll.rack");
    const double lo = v.bounds().y + ScrollView::kFade;
    if (card.bounds().y < lo) v.scroll_to(v.offset() - (lo - card.bounds().y) - 4);
    editor->tick(now += 1.0 / 60);
    return {card.bounds().x + 24, card.bounds().y + 20};
  }
  void down(Point q, MouseButton b = MouseButton::Left) { editor->press(q.x, q.y, b, false, false, now); }
  void drag(Point q) {
    editor->drag(q.x, q.y, false, false);
    editor->tick(now += 1.0 / 60);
  }
  void up(Point q, MouseButton b = MouseButton::Left) {
    editor->release(q.x, q.y, b);
    editor->tick(now += 1.0 / 60);
  }
  void click(Point q, MouseButton b = MouseButton::Left) {
    now += 1.0;  // not part of a double click
    down(q, b);
    up(q, b);
  }
  void click_on(const std::string& id) { click(centre(id)); }
  void click(const char* id) { click(centre(id)); }
  void double_click(Point q) {
    click(q);
    now += 0.1;
    down(q);
    up(q);
  }
  void wheel(Point q, double steps, bool shift = false, bool ctrl = false) {
    editor->wheel(q.x, q.y, steps, shift, ctrl, now);
  }
  // A wheel event well after the last one, so that no scroll keeps hold of it.
  void wheel_apart(Point q, double steps, bool shift = false, bool ctrl = false) {
    now += 1.0;
    wheel(q, steps, shift, ctrl);
    editor->tick(now += 1.0 / 60);
  }
  // A vertical drag of a control.
  void turn(const std::string& id, double up_by) {
    const Point c = centre(id);
    now += 1.0;
    down(c);
    drag({c.x, c.y - up_by});
    up({c.x, c.y - up_by});
  }
  std::vector<std::string> menu_labels() {
    std::vector<std::string> out;
    for (PopupMenu* menu = editor->menu(); menu && editor->menu_open(); menu = menu->submenu())
      for (const MenuItem& item : menu->items()) out.push_back(item.label);
    return out;
  }
  // Chooses a menu item by its label.
  bool choose(const std::string& label) {
    wait(0.3);
    PopupMenu* menu = editor->menu();
    if (!menu) return false;
    for (; menu; menu = menu->submenu()) for (std::size_t i = 0; i < menu->items().size(); ++i) {
      if (menu->items()[i].label != label) continue;
      const Rect r = menu->item_rect(i);
      click({r.x + r.w / 2, r.y + r.h / 2});
      wait(0.3);
      return true;
    }
    return false;
  }
  void open(const std::string& button) {
    click_on(button);
    wait(0.3);
  }
  // The theme settings are an entry of the preset actions menu, in the header.
  void open_settings_drawer() {
    open("header.preset_actions");
    check(choose("Theme Settings"), "the preset actions menu offers the theme settings");
  }
  // Draws a frame, as the window does all the time (the link bar learns what to offer from it).
  void show() {
    const Size s = editor->window();
    cairo_surface_t* surface = cairo_image_surface_create(CAIRO_FORMAT_RGB24, s.w, s.h);
    {
      CairoRenderer r(surface, 1.0);
      editor->draw(r, *flat_skin(ThemeSpec{}, 100, s));
    }
    cairo_surface_destroy(surface);
    wait(0.05);
  }
};

void test_split() {
  const auto r = row({10, 0, 100, 5}, {fixed(20), flex(), flex(2)}, 4);
  check(r.size() == 3 && r[0].x == 10 && r[0].w == 20 && r[1].x == 34 && r[1].w == 24 && r[2].x == 62 && r[2].w == 48,
        "row split");
  const auto c = column({0, 10, 5, 101}, {flex(), flex()}, 12);
  check(c[0].h == 44 && c[1].y == 66 && c[1].h == 45 && c[1].y + c[1].h == 111, "column split takes up the rounding");
}

// Components stay inside the window and clear of each other at every size, wherever the columns
// are scrolled to.
Rect clipped(const Rect& a, const Rect& b) {
  const double x = std::max(a.x, b.x), y = std::max(a.y, b.y);
  return {x, y, std::max(0.0, std::min(a.x + a.w, b.x + b.w) - x), std::max(0.0, std::min(a.y + a.h, b.y + b.h) - y)};
}

void check_geometry(Rig& rig, Size size, const std::string& at) {
  Editor& e = rig.e();
  const Rect window{0, 0, static_cast<double>(size.w), static_cast<double>(size.h)};
  StaticScene scene;
  SpriteNeeds needs;
  e.collect(scene, needs);
  for (std::size_t i = 0; i < scene.panels.size(); ++i) {
    check(inside(scene.panels[i], window), "panel inside the window" + at);
    for (std::size_t j = i + 1; j < scene.panels.size(); ++j)
      check(!overlap(scene.panels[i], scene.panels[j]), "panels do not overlap" + at);
  }
  for (const Rect& well : scene.wells) {
    int holders = 0;
    for (const Rect& panel : scene.panels) holders += inside(well, panel) ? 1 : 0;
    check(holders == 1 && well.w > 60 && well.h > 60, "well inside its panel " + at_rect(well) + at);
  }

  // The scrolling columns, and what moves inside them.
  std::vector<Component*> all;
  collect_all(e.root(), all);
  std::vector<ScrollView*> views, strips;
  for (Component* c : all)
    if (c->clips_children()) {
      auto* v = static_cast<ScrollView*>(c);
      (v->horizontal() ? strips : views).push_back(v);
    }
  // A column's own content: what a strip inside it scrolls sideways is the strip's.
  std::function<void(Component&, std::vector<Component*>&)> own_content = [&](Component& c, std::vector<Component*>& out) {
    out.push_back(&c);
    for (const auto& child : c.children()) {
      auto* v = dynamic_cast<ScrollView*>(child.get());
      if (!v || !v->horizontal()) own_content(*child, out);
    }
  };
  for (ScrollView* strip : strips) {
    const Rect box = strip->bounds();
    check(box.x >= 0 && box.x + box.w <= window.w && box.w >= 216, "strip inside the window " + at_rect(box) + at);
    check(strip->offset() >= 0 && strip->offset() <= strip->max_offset() && strip->offset() % 4 == 0 &&
              strip->max_offset() % 4 == 0,
          "strip offset in range and in steps of 4" + at);
    const Rect content{box.x - strip->offset(), box.y + ScrollView::kBarSpace, box.w + strip->max_offset(),
                       box.h - ScrollView::kBarSpace};
    StaticScene own;
    std::vector<Component*> below;
    collect_all(*strip, below);
    for (std::size_t k = 1; k < below.size(); ++k) below[k]->scene(own);
    for (std::size_t a = 0; a < own.panels.size(); ++a) {
      check(inside(own.panels[a], content), "card inside its strip " + at_rect(own.panels[a]) + at);
      check(own.panels[a].x == std::floor(own.panels[a].x), "cards sit on whole pixels" + at);
      for (std::size_t b = a + 1; b < own.panels.size(); ++b)
        check(!overlap(own.panels[a], own.panels[b]), "cards do not overlap" + at);
    }
    for (const Rect& well : own.wells) {
      int holders = 0;
      for (const Rect& panel : own.panels) holders += inside(well, panel) ? 1 : 0;
      check(holders == 1 && well.w > 60 && well.h > 20, "card well inside its panel " + at_rect(well) + at);
    }
  }
  for (std::size_t i = 0; i < views.size(); ++i) {
    const Rect box = views[i]->bounds();
    check(inside(box, window) && box.y >= 76 && box.w > 300 && box.h > 400, "column inside the window " + at_rect(box) + at);
    for (std::size_t j = i + 1; j < views.size(); ++j) check(!overlap(box, views[j]->bounds()), "columns apart" + at);
    for (const Rect& panel : scene.panels) check(!overlap(box, panel), "column clear of fixed panels" + at);
    check(views[i]->offset() >= 0 && views[i]->offset() <= views[i]->max_offset() && views[i]->offset() % 4 == 0 &&
              views[i]->max_offset() % 4 == 0,
          "scroll offset in range and in steps of 4" + at);
    const Rect content{box.x, box.y - views[i]->offset(), box.w - ScrollView::kBarSpace, 1e9};
    std::vector<Component*> below;
    own_content(*views[i], below);
    StaticScene own;
    for (std::size_t k = 1; k < below.size(); ++k) below[k]->scene(own);
    for (std::size_t a = 0; a < own.panels.size(); ++a) {
      check(inside(own.panels[a], content), "scrolled panel inside its column " + at_rect(own.panels[a]) + at);
      check(own.panels[a].x == std::floor(own.panels[a].x) && own.panels[a].y == std::floor(own.panels[a].y),
            "scrolled panels sit on whole pixels" + at);
      for (std::size_t b = a + 1; b < own.panels.size(); ++b)
        check(!overlap(own.panels[a], own.panels[b]), "scrolled panels do not overlap" + at);
    }
    // Cards are as wide as they need (within the lane), and each row is centred as a group.
    std::map<long long, std::pair<double, double>> rows;  // top y -> left and right edge of the row
    for (std::size_t k = 1; k < below.size(); ++k) {
      auto* card = dynamic_cast<ModuleCard*>(below[k]);
      if (!card) continue;
      const ModuleData& m = module_of(e.preset(), card->uid());
      const Rect c = card->bounds();
      check(c.w == std::min(card_width(m), content.w) && c.x >= content.x && c.x + c.w <= content.x + content.w,
            "a card is as wide as it needs, inside the lane " + at_rect(c) + at);
      check(c.h == card_height(m, card->folded()), "a card is as tall as its kind" + at);
      auto it = rows.find(std::llround(c.y));
      if (it == rows.end()) rows[std::llround(c.y)] = {c.x, c.x + c.w};
      else {
        it->second.first = std::min(it->second.first, c.x);
        it->second.second = std::max(it->second.second, c.x + c.w);
      }
    }
    for (const auto& [top, edges] : rows)
      check(std::fabs(edges.first - content.x) <= 1, "a row of cards starts at the lane edge" + at);
    for (const Rect& well : own.wells) {
      int holders = 0;
      for (const Rect& panel : own.panels) holders += inside(well, panel) ? 1 : 0;
      check(holders == 1 && well.w > 60 && well.h > 60, "scrolled well inside its panel " + at_rect(well) + at);
    }
  }

  struct Control {
    Component* c;
    std::vector<ScrollView*> views;  // outermost first
  };
  for (const bool drawer : {false, true}) {
    e.set_settings_open(drawer);
    std::vector<Component*> every;
    collect_all(drawer ? e.drawer() : e.root(), every);
    std::vector<Control> controls;
    auto add = [&](Component* c) {
      controls.push_back({c, drawer ? std::vector<ScrollView*>{} : views_over(e.root(), c)});
    };
    for (Component* c : every)
      if (c->visible && c->children().empty() && !c->id.empty() && c->bounds().w > 0) add(c);
    for (Component* c : every)  // unnamed controls count too
      if (c->children().empty() && c->id.empty() && c->interactive()) add(c);
    for (std::size_t i = 0; i < controls.size(); ++i) {
      const Rect a = controls[i].c->footprint();
      ScrollView* v = controls[i].views.empty() ? nullptr : controls[i].views.back();
      const std::string& id = controls[i].c->id;
      if (v && v->horizontal()) {
        const Rect box = v->bounds();
        check(a.x >= box.x - v->offset() && a.x + a.w <= box.x - v->offset() + box.w + v->max_offset() &&
                  a.y >= box.y + ScrollView::kBarSpace && a.y + a.h <= box.y + box.h,
              "'" + id + "' inside its strip's content " + at_rect(a) + at);
      } else if (v) {
        const Rect box = v->bounds();
        // At one end of the scroll or the other it can be brought clear of the fade.
        check(a.x >= box.x && a.x + a.w <= box.x + box.w - ScrollView::kBarSpace &&
                  a.y >= box.y - v->offset() + ScrollView::kFade &&
                  a.y + a.h <= box.y - v->offset() + box.h + v->max_offset() - ScrollView::kFade,
              "'" + id + "' inside its column's content " + at_rect(a) + at);
      } else {
        check(inside(a, drawer ? e.drawer_bounds() : window), id + " inside " + at_rect(a) + at);
      }
      // What of a control is in sight, through the areas from `from` inwards.
      auto sight = [](Rect r, const std::vector<ScrollView*>& over, std::size_t from) {
        for (std::size_t k = from; k < over.size(); ++k) r = clipped(r, over[k]->bounds());
        return r;
      };
      const Rect shown_a = sight(a, controls[i].views, 0);
      for (std::size_t j = i + 1; j < controls.size(); ++j) {
        const Rect b = controls[j].c->footprint();
        // Within the same areas the whole content counts; across them only what is in sight.
        std::size_t shared = 0;
        while (shared < controls[i].views.size() && shared < controls[j].views.size() &&
               controls[i].views[shared] == controls[j].views[shared])
          ++shared;
        const Rect here = sight(a, controls[i].views, shared), there = sight(b, controls[j].views, shared);
        const bool hidden = here.w <= 0 || here.h <= 0 || there.w <= 0 || there.h <= 0;
        // A sampler's root note is a button drawn on its waveform on purpose.
        const std::string& other = controls[j].c->id;
        const bool root_on_wave = (id.find(".sample.view") != std::string::npos && other.find(".root") != std::string::npos) ||
                                  (other.find(".sample.view") != std::string::npos && id.find(".root") != std::string::npos);
        // The column headings are right-aligned text, sharing their row with a control at the left.
        const bool heading = (id == "header.site" && other == "title.mods") || (id == "title.path" && other == "osc.add");
        check(hidden || root_on_wave || heading || !overlap(here, there), "'" + id + "' overlaps '" + other + "' " + at_rect(a) + at);
      }
      if (!drawer && shown_a.w > 0 && shown_a.h > 0)
        check(!overlap(shown_a, e.grip_bounds()), "grip is clear of " + id + at);
    }
  }
  e.set_settings_open(false);

  // Hovering a control's centre hovers that control, so nothing covers it.
  for (const bool drawer : {false, true}) {
    e.set_settings_open(drawer);
    std::vector<Component*> every;
    collect_all(drawer ? e.drawer() : e.root(), every);
    for (Component* c : every) {
      const bool card = dynamic_cast<ModuleCard*>(c) != nullptr;
      if (!c->visible || !c->interactive() || dynamic_cast<PointEditor*>(c) || c->clips_children() ||
          (!c->children().empty() && !card) || (drawer && c == &e.drawer()))
        continue;
      Point q{c->bounds().x + c->bounds().w / 2, c->bounds().y + c->bounds().h / 2};
      if (!drawer && !c->id.empty()) rig.reveal(c->id);
      if (!drawer && c->id.empty()) {
        if (ScrollView* v = view_of(e.root(), c)) v->scroll_to(v->offset() + c->bounds().y - v->bounds().y - 40);
        rig.wait(0.02);
      }
      q = {c->bounds().x + c->bounds().w / 2, c->bounds().y + c->bounds().h / 2};
      if (card) q = {c->bounds().x + 24, c->bounds().y + 20};  // its title bar
      e.leave();
      e.move(q.x, q.y);
      if (!c->hovered() && c->id == "footer.master_pitch")
      check(c->hovered(), "control answers at its centre: " + c->id + at);
    }
  }
  e.set_settings_open(false);
  e.leave();
}

void test_layout() {
  Rig base(0);
  base.view("scroll.rack").scroll_to(0);
  base.wait(0.05);
  // The design size is the layout the editor was drawn for.
  auto rect = [&](const char* id) { return base.peek(id).bounds(); };
  auto same = [](const Rect& a, const Rect& b) { return a.x == b.x && a.y == b.y && a.w == b.w && a.h == b.h; };
  auto expect = [&](const char* id, const Rect& r) {
    check(same(rect(id), r), std::string("design layout: ") + id + " " + at_rect(rect(id)));
  };
  expect("scroll.mods", {12, 76, 388, 544});
  expect("scroll.rack", {412, 86, 776, 606});
  expect("env.0", {12, 124, 378, 176});
  expect("env.3", {12, 688, 378, 176});
  expect("env.0.graph", {24, 156, 354, 80});
  expect("oscillators", {412, 102, 766, 425});
  expect("module.1", {412, 559, 600, 296});  // left-aligned with the lane
  expect("module.1.graph", {428, 605, 568, 234});

  std::vector<Size> sizes = kSizes;
  std::mt19937 rng(11);
  for (int i = 0; i < 60; ++i)
    sizes.push_back({kMinWidth + static_cast<int>(rng() % (kMaxWidth - kMinWidth + 1)),
                     kMinHeight + static_cast<int>(rng() % (kMaxHeight - kMinHeight + 1))});
  int n = 0;
  for (const Size size : sizes) {
    const std::string at = " at " + name_of(size);
    {
      Rig rig(0, Page::Oscillators, size);
      rig.e().set_can_resize(true);
      check_geometry(rig, size, at);
    }
    // The factory rack, or every kind of module; open, some folded; at the top, middle and end.
    Rig rig(n % kPresetCount, Page::Signal, size);
    rig.e().set_can_resize(true);
    if (n % 2) rig.state_load(showroom_patch());
    if (n % 3 == 2)
      for (int i = 0; i < rig.e().preset().rack.count; i += 2) {
        rig.e().choice("fold." + std::to_string(rig.e().preset().rack.modules[i].uid)) = 1;
        rig.e().relayout();
      }
    rig.wait(0.05);
    ++n;
    for (const double where : {0.0, 0.5, 1.0}) {
      for (const char* id : {"scroll.mods", "scroll.rack"}) {
        ScrollView& v = rig.view(id);
        v.scroll_to(where * v.max_offset());
      }
      check_geometry(rig, size, at + " scrolled " + std::to_string(where));
    }
  }
}

void test_point_hover() {
  Rig rig(5);
  PointEditor& eq = rig.graph("module.1.graph");
  const Point dot = eq.position(2);  // band 3 has no neighbour close by
  check(eq.pick(dot.x + 17, dot.y) == 2, "picked from 17 px away");
  check(eq.pick(dot.x + 12, dot.y + 12) == 2, "picked diagonally");
  check(eq.pick(dot.x + 19, dot.y) != 2, "not from 19 px");
  const uint64_t before = rig.e().signature();
  rig.e().move(dot.x + 10, dot.y);
  check(eq.hot() == 2 && eq.glow(2) < 0.01, "hover starts dark");
  rig.e().tick(rig.now += 0.05);
  check(eq.glow(2) > 0.2 && eq.glow(2) < 0.9 && rig.e().signature() != before, "hover animates");
  rig.wait(0.3);
  check(eq.glow(2) == 1.0, "hover settles");
  const uint64_t settled = rig.e().signature();
  rig.wait(0.2);
  check(rig.e().signature() == settled, "a settled hover redraws nothing");
  rig.e().leave();
  rig.wait(0.3);
  check(eq.glow(2) == 0.0 && eq.hot() == -1, "hover fades out");
}

void test_eq_editing() {
  Rig rig(5);
  Editor& e = rig.e();
  PointEditor& eq = rig.graph("module.1.graph");
  const Axes a = static_cast<EqEditor&>(eq).axes();
  auto main = [&](int band) { return band_of(e.preset(), kMain, band); };
  const BandData before = main(2);

  // A click does not nudge a point.
  const Point dot = eq.position(2);
  rig.down({dot.x + 12, dot.y});
  rig.drag({dot.x + 13, dot.y});
  rig.up({dot.x + 13, dot.y});
  check(main(2).freq == before.freq && main(2).gain_db == before.gain_db, "a click moves nothing");

  // Dragging keeps the offset between pointer and point.
  rig.now += 1.0;
  rig.down({dot.x + 12, dot.y});
  rig.drag({dot.x + 42, dot.y + 20});
  rig.up({dot.x + 42, dot.y + 20});
  const Point moved = eq.position(2);
  check(std::fabs(moved.x - (dot.x + 30)) < 0.01 && std::fabs(moved.y - (dot.y + 20)) < 0.01,
        "drag from off centre does not jump");
  check(rig.in_step(), "drag reaches the synth");

  // Scroll: Q; Shift: slope on a bell.
  const float q = main(2).q;
  rig.wheel_apart(eq.position(2), 1);
  check(main(2).q > q * 1.1f, "scroll up raises Q");
  rig.wheel_apart(eq.position(2), -2);
  check(main(2).q < q, "scroll down lowers Q");
  const float q2 = main(2).q;
  rig.wheel_apart(eq.position(2), 1, false, true);
  check(main(2).q > q2 && main(2).q < q2 * 1.05f, "ctrl scroll is fine");
  const float slope = main(2).slope;
  rig.wheel_apart(eq.position(2), 1, true);
  check(main(2).slope == std::min(4.0f, slope + 1), "shift scroll changes the slope");
  for (int i = 0; i < 100; ++i) rig.wheel_apart(eq.position(2), 1);
  check(main(2).q == kMaxQ, "Q stops at its limit");
  check(rig.view("scroll.rack").offset() == Rig::kPastOscillators, "scrolling over a point does not move the column");
  check(rig.in_step(), "scroll reaches the synth");

  // Right click on empty space adds a bell there; holding drags it.
  auto in_use = [&](int uid) {
    int n = 0;
    for (const BandData& b : module_of(e.preset(), uid).eq.band) n += b.enabled;
    return n;
  };
  const int count_before = in_use(kMain);
  const int slot = free_band(e.preset(), kMain);
  const Point spot{a.fx(300.0), a.fy(-24.0)};
  check(eq.pick(spot.x, spot.y) == -1, "the spot is empty");
  rig.now += 1.0;
  rig.down(spot, MouseButton::Right);
  check(main(slot).enabled && std::fabs(main(slot).freq - 300.0f) < 1.0f &&
            std::fabs(main(slot).gain_db + 24.0f) < 0.4f && main(slot).type == 2,
        "right click adds a band under the pointer");
  check(!e.menu_open(), "adding opens no menu");
  rig.drag({a.fx(2000.0), a.fy(-12.0)});
  check(std::fabs(main(slot).freq - 2000.0f) < 8.0f, "the new band follows the held button");
  rig.up({a.fx(2000.0), a.fy(-12.0)}, MouseButton::Right);
  rig.drag({a.fx(100.0), a.fy(0.0)});
  check(std::fabs(main(slot).freq - 2000.0f) < 8.0f, "and stays after release");
  check(rig.in_step(), "a new band reaches the synth");

  // Double click removes.
  rig.now += 1.0;
  rig.double_click(eq.position(slot));
  check(!main(slot).enabled, "double click removes");
  check(in_use(kMain) == count_before && rig.in_step(), "removal reaches the synth");
  // Two slow clicks do not.
  rig.click(eq.position(2));
  rig.click(eq.position(2));
  check(main(2).enabled, "slow clicks keep the band");

  // Right click on a point opens the type menu; it animates in.
  rig.now += 1.0;
  rig.click(eq.position(2), MouseButton::Right);
  check(e.menu_open() && e.menu()->progress() < 0.5, "menu opens, still animating");
  rig.e().tick(rig.now += 0.05);
  const double mid = e.menu()->progress();
  rig.wait(0.3);
  check(mid > 0.0 && mid < 1.0 && e.menu()->progress() == 1.0, "menu animates in");
  check(e.menu()->items().size() == std::size(kBandTypes) + 1, "all types and delete");
  check(eq.hot() == 2, "the point stays lit under its menu");
  check(rig.choose("HIGH CUT") && main(2).type == 5, "choosing a type applies it");
  check(!e.menu(), "menu is gone");
  check(std::fabs(eq.position(2).y - a.fy(0.0)) < 0.01, "a cut sits on the 0 dB line");
  const float gain = main(2).gain_db;
  const Point cut = eq.position(2);
  rig.now += 1.0;
  rig.down(cut);
  rig.drag({cut.x + 25, cut.y + 40});
  rig.up({cut.x + 25, cut.y + 40});
  check(main(2).gain_db == gain && eq.position(2).x > cut.x, "a cut only moves in frequency");
  for (const BandType& type : kBandTypes) {
    rig.now += 1.0;
    rig.click(eq.position(2), MouseButton::Right);
    check(rig.choose(type.name) && main(2).type == type.id, std::string("type ") + type.name);
    const BandData b = main(2);
    rig.wheel_apart(eq.position(2), -1);
    rig.wheel_apart(eq.position(2), -1, true);
    const BandData c = main(2);
    if (type.id == 7) check(c.comb_fb < b.comb_fb && c.comb_mix < b.comb_mix, "comb scroll");
    else check(c.q < b.q || b.q <= kMinQ, "Q scroll on " + std::string(type.name));
    if (band_has_spread(type.id)) check(c.spread < b.spread, "spread scroll");
  }
  check(rig.in_step(), "type changes reach the synth");

  // A press outside closes the menu without doing anything else.
  rig.now += 1.0;
  rig.click(eq.position(2), MouseButton::Right);
  rig.wait(0.2);
  const auto state = write_patch(e.preset());
  const Rect outside = rig.peek("header.preset_actions").bounds();
  rig.click({outside.x + outside.w / 2, outside.y + outside.h / 2});
  rig.wait(0.2);
  check(!e.menu() && write_patch(e.preset()) == state && e.page() == Page::Signal, "outside click only closes");
  // A right click on another point moves the menu there.
  rig.click(eq.position(2), MouseButton::Right);
  rig.wait(0.2);
  const Point other = eq.position(7);
  rig.click(other, MouseButton::Right);
  check(e.menu_open() && eq.hot() == 7, "right click moves the menu");
  check(rig.choose("Delete") && !main(7).enabled, "delete from the menu");
  // Press on a point, drag to an item, release: chooses it.
  rig.now += 1.0;
  rig.down(eq.position(2), MouseButton::Right);
  rig.wait(0.3);
  const Rect item = e.menu()->item_rect(0);
  rig.drag({item.x + 30, item.y + 10});
  rig.up({item.x + 30, item.y + 10}, MouseButton::Right);
  check(main(2).type == kBandTypes[0].id, "press, drag and release on an item");
  rig.wait(0.3);

  // All bands in use: no edit, a notice.
  for (int i = 0; i < 40; ++i) {
    const Point free_spot{a.x + 20 + 13.0 * i, a.fy(-30.0)};
    if (eq.pick(free_spot.x, free_spot.y) < 0) rig.click(free_spot, MouseButton::Right);
  }
  check(free_band(e.preset(), kMain) < 0, "sixteen bands");
  const auto full = write_patch(e.preset());
  rig.click({a.x + 5, a.fy(44.0)}, MouseButton::Right);
  check(write_patch(e.preset()) == full && !e.menu(), "a full bank adds nothing");
  check(rig.in_step(), "a full bank reaches the synth");

  // The side EQ is a module of its own, and adding to a bypassed one turns it on.
  PointEditor& side = rig.graph("module.6.graph");
  const Axes s = static_cast<EqEditor&>(side).axes();
  check(static_cast<EqEditor&>(side).uid() == kSideUid && module_of(e.preset(), kSideUid).eq.mode == kEqSide, "side EQ");
  if (module_of(e.preset(), kSideUid).enabled) rig.click_on("module.6.on");
  check(!module_of(e.preset(), kSideUid).enabled, "module switched off");
  check(rig.peek("module.6.on").bounds().w > 0, "the switch stays");
  const auto main_band = main(2).freq;
  rig.graph("module.6.graph");
  const Axes now_axes = static_cast<EqEditor&>(side).axes();
  const int side_slot = free_band(e.preset(), kSideUid);
  check(side_slot >= 0, "room in the side EQ");
  Point empty{now_axes.x + 15, now_axes.fy(30.0)};
  while (side.pick(empty.x, empty.y) >= 0) empty.x += 25;
  rig.click(empty, MouseButton::Right);
  check(band_of(e.preset(), kSideUid, side_slot).enabled && module_of(e.preset(), kSideUid).enabled &&
            main(2).freq == main_band,
        "adding turns the module on");
  check(rig.in_step(), "bypass reaches the synth");
  (void)s;
}

void test_eq_selection() {
  Rig rig(5);
  Editor& e = rig.e();
  PointEditor& eq = rig.graph("module.1.graph");
  const Axes a = static_cast<EqEditor&>(eq).axes();
  auto main = [&](int band) { return band_of(e.preset(), kMain, band); };
  std::vector<int> used;
  for (int i = 0; i < kEqBands; ++i)
    if (main(i).enabled) used.push_back(i);
  auto count = [&] {
    int n = 0;
    for (const int i : used) n += eq.selected(i);
    return n;
  };
  auto drag_from = [&](Point from, Point to) {
    rig.now += 1.0;
    rig.down(from);
    rig.drag(to);
    rig.up(to);
  };
  // Three bells with room around them.
  const int slots[3] = {used[0], used[1], used[2]};
  for (int k = 0; k < 3; ++k)
    e.send(Edit::of_band(kMain, slots[k], new_band(200.0f * (k + 1), 6.0f * k)));
  for (std::size_t k = 3; k < used.size(); ++k) {
    BandData off = main(used[k]);
    off.enabled = false;
    e.send(Edit::of_band(kMain, used[k], off));
  }
  used.resize(3);

  const Point corner{a.fx(100.0), a.fy(30.0)}, opposite{a.fx(450.0), a.fy(-18.0)};
  rig.now += 1.0;
  rig.down(corner);
  const uint64_t before_box = e.signature();
  rig.drag(opposite);
  check(e.signature() != before_box, "the selection box redraws");
  rig.show();
  rig.up(opposite);
  check(eq.selected(slots[0]) && eq.selected(slots[1]) && !eq.selected(slots[2]), "the box selects what is in it");
  check(main(slots[0]).freq == 200.0f && main(slots[1]).freq == 400.0f, "selecting moves nothing");

  // Dragging one selected band moves the selection by the same ratio and dB.
  const BandData x = main(slots[0]), y = main(slots[1]), other = main(slots[2]);
  const Point grab = eq.position(slots[1]);
  drag_from(grab, {grab.x + 40, grab.y - 20});
  const double ratio = main(slots[0]).freq / x.freq, rise = main(slots[0]).gain_db - x.gain_db;
  check(ratio > 1.05 && rise > 1.0, "the selection moves");
  check(std::fabs(main(slots[1]).freq / y.freq - ratio) < 1e-4 &&
            std::fabs(main(slots[1]).gain_db - y.gain_db - rise) < 1e-4,
        "every selected band moves alike");
  check(main(slots[2]).freq == other.freq && main(slots[2]).gain_db == other.gain_db, "the others stay");
  check(count() == 2 && rig.in_step(), "the group move reaches the synth");

  // At an edge the group stops as a whole.
  const double apart = main(slots[1]).freq / main(slots[0]).freq,
               above = main(slots[1]).gain_db - main(slots[0]).gain_db;
  const Point again = eq.position(slots[0]);
  drag_from(again, {again.x - 4000, again.y - 4000});
  check(std::fabs(main(slots[0]).freq - kMinFreq) < 0.01f && std::fabs(main(slots[1]).gain_db - kMaxGain) < 0.01f,
        "the group stops at the edges");
  check(std::fabs(main(slots[1]).freq / main(slots[0]).freq - apart) < 1e-3 &&
            std::fabs(main(slots[1]).gain_db - main(slots[0]).gain_db - above) < 1e-3,
        "and keeps its shape");

  // A band without gain moves across only.
  BandData cut = main(slots[1]);
  cut.type = 0;
  cut.freq = 400.0f;
  e.send(Edit::of_band(kMain, slots[1], cut));
  e.send(Edit::of_band(kMain, slots[0], new_band(200.0f, 6.0f)));
  const Point low = eq.position(slots[0]);
  drag_from(low, {low.x + 30, low.y + 25});
  check(main(slots[1]).gain_db == cut.gain_db && main(slots[1]).freq > 420.0f && main(slots[0]).gain_db < 5.0f,
        "a cut in the group only changes frequency");

  // Dragging an unselected band moves only it and ends the selection.
  const BandData held = main(slots[0]);
  const Point third = eq.position(slots[2]);
  drag_from(third, {third.x + 20, third.y});
  check(count() == 0 && main(slots[0]).freq == held.freq, "another band is dragged alone");

  // A click on empty space ends the selection.
  drag_from({a.x + 1, a.y + 1}, {a.x + a.w - 1, a.y + a.h - 1});
  check(count() == 3, "a box over the plot selects all");
  rig.click({a.fx(5000.0), a.fy(-30.0)});
  check(count() == 0, "a click on empty space clears the selection");
}

void test_envelope_editing() {
  Rig rig(5);
  Editor& e = rig.e();
  PointEditor& g = rig.graph("env.3.graph");
  const Rect r = g.bounds();
  auto shape = [&] { return read_env(e.preset(), kOscEnvs); };
  const int points = shape().points;
  check(points >= 3, "test envelope has a middle point");

  // The ruler: off for the free drags below (choice 1 is OFF).
  e.choice(snap_key(kOscEnvs)) = 1;
  // Points move in x and y; ends only in y.
  Point mid = g.position(1);
  rig.down({mid.x + 9, mid.y - 9});
  rig.drag({mid.x + 49, mid.y + 21});
  rig.up({mid.x + 49, mid.y + 21});
  check(std::fabs(g.position(1).x - (mid.x + 40)) < 0.5 && std::fabs(g.position(1).y - (mid.y + 30)) < 0.5,
        "a point drags in both directions");
  const Point end = g.position(0);
  rig.now += 1.0;
  rig.down(end);
  rig.drag({end.x + 60, r.y + 10});
  rig.up({end.x + 60, r.y + 10});
  check(g.position(0).x == end.x && std::fabs(g.position(0).y - (r.y + 10)) < 0.5, "an end stays at its x");
  rig.now += 1.0;
  mid = g.position(1);
  rig.down(mid);
  rig.drag({r.x + r.w + 200, mid.y});
  rig.up({r.x + r.w + 200, mid.y});
  check(shape().pts[1].x == shape().pts[2].x, "a point stops at its neighbour");
  check(rig.in_step(), "envelope drag reaches the synth");

  // With LINE snap, a dragged point lands on the visible ruler subdivisions.
  rig.open("env.3.snap");
  check(rig.menu_labels() == std::vector<std::string>{"LINE", "OFF"}, "snap offers only line and off");
  check(rig.choose("LINE"), "line snap is selectable");
  e.choice(snap_key(kOscEnvs)) = 0;
  const double unit = static_cast<EnvelopeEditor&>(g).grid_step() / rig.e().preset().env[kOscEnvs].beats;
  check(unit * e.preset().env[kOscEnvs].beats <= 0.125, "the grid shows at least thirty-second notes");
  rig.now += 1.0;
  Point target = g.position(1);
  rig.down(target);
  rig.drag({target.x + 0.37 * unit * g.bounds().w, target.y});
  rig.up({target.x + 0.37 * unit * g.bounds().w, target.y});
  const double x_now = shape().pts[1].x;
  const double steps = x_now / unit;
  check(std::fabs(steps - std::round(steps)) < 1e-4, "a point snaps to the ruler");
  e.send(Edit::of(EditKind::EnvelopeBeats, kOscEnvs, 0, 3));
  check(e.preset().env[kOscEnvs].beats == 3 && rig.in_step(), "envelope length reaches the synth");
  e.choice(snap_key(kOscEnvs)) = 2;
  static_cast<EnvelopeEditor&>(g).move_to(1, r.x + r.w * 0.45, r.y + r.h * 0.5);
  const double subdivisions = 3 / static_cast<EnvelopeEditor&>(g).grid_step();
  check(snap_index(e, kOscEnvs) == 0 && std::fabs(shape().pts[1].x * subdivisions -
                                                   std::round(shape().pts[1].x * subdivisions)) < 1e-4,
        "old beat snap falls back to the visible lines");
  e.choice(snap_key(kOscEnvs)) = 1;  // OFF again
  check(std::string(kMeterNames[meter_index(e, kOscEnvs)]) == "4/4",
         "the default envelope meter is common time");
  const Point away{5, 5};
  const auto meter_hash = [&] {
    Hash h;
    rig.peek("env.3.meter").hash(h);
    return h.value();
  };
  rig.click(away);
  rig.wait(0.4);
  const auto idle_meter = meter_hash();
  rig.open("env.3.meter");
  check(rig.menu_labels() == std::vector<std::string>{"3/4", "4/4"}, "grid offers only 3/4 and 4/4");
  rig.click(away);
  rig.wait(0.4);
  check(!e.menu() && meter_hash() == idle_meter, "clicking away clears the dropdown's pressed state");
  rig.open("env.3.meter");
  check(rig.choose("3/4") && std::string(kMeterNames[meter_index(e, kOscEnvs)]) == "3/4",
        "the envelope meter can be changed independently");
  e.set_classic(true);
  e.show_page(Page::Oscillators);
  rig.wait(0.4);
  check(e.find("env.1.snap") && e.find("env.1.meter") && e.find("env.1.beats"), "oscillator envelopes have the same ruler controls");

  // Add with the right button, remove with a double click.
  Rig fresh(5);
  Editor& f = fresh.e();
  f.choice(snap_key(kOscEnvs)) = 1;
  PointEditor& h = fresh.graph("env.3.graph");
  auto now_shape = [&] { return read_env(f.preset(), kOscEnvs); };
  Point empty{r.x + r.w * 0.75, r.y + r.h * 0.9};
  check(h.pick(empty.x, empty.y) < 0, "empty spot");
  fresh.down(empty, MouseButton::Right);
  check(now_shape().points == points + 1, "right click adds a point");
  const int added = h.dragged();
  check(added > 0 && std::fabs(h.position(added).x - empty.x) < 0.5, "under the pointer");
  fresh.drag({empty.x + 10, empty.y - 40});
  fresh.up({empty.x + 10, empty.y - 40}, MouseButton::Right);
  check(std::fabs(h.position(added).y - (empty.y - 40)) < 0.5, "and follows while held");
  fresh.now += 1.0;
  fresh.double_click(h.position(added));
  check(now_shape().points == points, "double click removes it");
  fresh.double_click(h.position(0));
  check(now_shape().points == points, "an end cannot be removed");

  // Types, through the menu; each reshapes the curve.
  for (const char* type : {"LINEAR", "S-CURVE", "HOLD", "STAIRS", "CURVE"}) {
    fresh.now += 1.0;
    fresh.click(h.position(1), MouseButton::Right);
    check(fresh.choose(type), std::string("envelope type ") + type);
  }
  check(now_shape().pts[1].type == dsp::kSegmentCurve, "back to curve");
  // The end points have a menu without delete; the last one edits the segment before it.
  fresh.now += 1.0;
  fresh.click(h.position(points - 1), MouseButton::Right);
  check(f.menu() && f.menu()->items().size() == dsp::kSegmentTypes, "an end has types but no delete");
  check(fresh.choose("HOLD") && now_shape().pts[points - 2].type == dsp::kSegmentHold, "last point: segment before");

  // Scroll up bends a curve upwards, rising or falling.
  for (int i = 0; i + 1 < points; ++i) {
    EnvShape s = now_shape();
    s.pts[i].type = dsp::kSegmentCurve;
    s.pts[i].curve = 0.0f;
    f.send(Edit::of_env(kOscEnvs, s));
    if (std::fabs(s.pts[i + 1].y - s.pts[i].y) < 0.05f) continue;
    const double x = (s.pts[i].x + s.pts[i + 1].x) / 2;
    const double low = dsp::shape_eval(s.pts, s.points, x);
    fresh.wheel_apart(h.position(i), 3);
    const EnvShape after = now_shape();
    check(dsp::shape_eval(after.pts, after.points, x) > low, "scroll up bends up, segment " + std::to_string(i));
  }
  EnvShape s = now_shape();
  s.pts[1].type = dsp::kSegmentStairs;
  s.pts[1].curve = dsp::stair_curve(4);
  f.send(Edit::of_env(kOscEnvs, s));
  fresh.wheel_apart(h.position(1), 1);
  check(dsp::stair_count(now_shape().pts[1].curve) == 5, "scroll adds a step");
  fresh.wheel_apart(h.position(1), -9);
  check(dsp::stair_count(now_shape().pts[1].curve) == 4, "one step per event");
  s = now_shape();
  s.pts[1].type = dsp::kSegmentLinear;
  f.send(Edit::of_env(kOscEnvs, s));
  const auto linear = write_patch(f.preset());
  const int resting = fresh.view("scroll.mods").offset();
  fresh.wheel_apart(h.position(1), 1);
  check(write_patch(f.preset()) == linear, "no setting, no change");
  check(fresh.view("scroll.mods").offset() == resting, "and the column stays put");
  check(fresh.in_step(), "envelope edits reach the synth");

  // The ON switch; editing a switched-off envelope turns it on.
  const bool on = now_shape().enabled;
  fresh.click_on("env.3.on");
  check(now_shape().enabled != on, "switch");
  if (now_shape().enabled) fresh.click_on("env.3.on");
  fresh.wheel_apart(h.position(0), 1);
  fresh.now += 1.0;
  fresh.down(h.position(0));
  fresh.drag({h.position(0).x, h.position(0).y + 15});
  fresh.up({h.position(0).x, h.position(0).y + 15});
  check(now_shape().enabled, "editing turns it on");

  // Full envelope.
  for (int i = 0; i < 60; ++i) {
    const Point q{r.x + 5 + (i * 37) % static_cast<int>(r.w - 10), r.y + 5 + (i * 23) % static_cast<int>(r.h - 10)};
    if (h.pick(q.x, q.y) < 0) fresh.click(q, MouseButton::Right);
  }
  check(now_shape().points <= kMaxEnvPoints && !f.menu(), "capacity holds");
  check(fresh.in_step(), "many points reach the synth");

  // Every modulation envelope is in the column, and editable once scrolled to.
  Rig each(5);
  for (int env = 0; env < kLegacyModSources; ++env) {
    PointEditor& p = each.graph("env." + std::to_string(env) + ".graph");
    const int n = read_env(each.e().preset(), env).points;
    Point spot{p.bounds().x + p.bounds().w * 0.37, p.bounds().y + p.bounds().h * 0.5};
    while (p.pick(spot.x, spot.y) >= 0) spot.x += 23;
    each.click(spot, MouseButton::Right);
    check(read_env(each.e().preset(), env).points == std::min(n < 2 ? n : n + 1, kMaxEnvPoints),
          "envelope " + std::to_string(env + 1) + " takes a point");
  }
  check(each.view("scroll.mods").offset() > 0 && each.in_step(), "every envelope reaches the synth");

  // The oscillator envelopes are the same editor.
  Rig osc(0, Page::Oscillators);
  PointEditor& o = osc.graph("env.1.graph");
  const int before = read_env(osc.e().preset(), 1).points;
  Point spot{o.bounds().x + o.bounds().w * 0.8, o.bounds().y + 12};
  osc.click(spot, MouseButton::Right);
  check(read_env(osc.e().preset(), 1).points == before + 1, "oscillator envelope editable");
  check(osc.e().preset().env[1].pts[0].x == 0 && osc.in_step(), "oscillator envelope reaches the synth");
  check(osc.e().preset().osc[1].level == kPresets[0].osc[1].level, "other oscillator settings untouched");
}

void test_shaper_editing() {
  Rig rig(5);
  Editor& e = rig.e();
  PointEditor& g = rig.graph("module.3.graph");
  const Rect r = g.bounds();
  auto curve = [&] { return module_of(e.preset(), kShaperUid).shaper; };
  const int before = curve().points;
  const Point spot{r.x + r.w * 0.5, r.y + r.h * 0.5};
  check(g.pick(spot.x, spot.y) < 0, "empty spot on the curve");
  rig.down(spot, MouseButton::Right);
  check(curve().points == before + 1, "shaper point added");
  const int added = g.dragged();
  rig.drag({r.x + r.w * 0.6, r.y + r.h * 0.7});
  rig.up({r.x + r.w * 0.6, r.y + r.h * 0.7}, MouseButton::Right);
  check(added > 0 && std::fabs(curve().x[added] - 0.6f) < 0.01f && std::fabs(curve().y[added] - 0.3f) < 0.01f,
        "and placed");
  rig.now += 1.0;
  rig.click(g.position(added), MouseButton::Right);
  check(e.menu() && e.menu()->items().size() == 1, "shaper menu: delete only");
  check(rig.choose("Delete") && curve().points == before, "shaper delete");
  rig.click(spot, MouseButton::Right);
  check(rig.in_step(), "shaper edit reaches the synth");
  rig.now += 1.0;
  rig.double_click(spot);
  check(curve().points == before && rig.in_step(), "shaper double click");
}

void test_controls() {
  Rig rig(0);
  Editor& e = rig.e();
  auto amount = [&] { return module_of(e.preset(), kSpaceUid).p[kSpaceAmount]; };
  // Knob: 150 px is the whole range.
  const Point k = rig.centre("module.5.p0");
  const float start = amount();
  rig.down(k);
  rig.drag({k.x, k.y - 30});
  const float turned = amount();
  check(std::fabs(turned - std::min(100.0f, start + 20)) < 0.1f, "knob drag");
  check(!rig.host.empty() && rig.host.back().first == kParamSpaceAmount &&
            std::fabs(rig.host.back().second - turned / 100.0) < 1e-6,
        "knob goes through the host");
  rig.live.host_value[0] = 1.0f;
  rig.e().tick(rig.now += 0.02);
  check(amount() == turned, "the host does not fight a drag");
  rig.up({k.x, k.y - 30});
  rig.live.host_value[0] = 12.0f;
  rig.e().tick(rig.now += 0.02);
  check(amount() == 12.0f, "host automation shows");
  check(rig.in_step(), "the knob reaches the synth");
  {
    // The arrows step through the preset files of the library.
    const Patch kept = e.preset();
    const fs::path folder = presets_dir() / "Stepping";
    check(save_preset(folder / "One.zgbkr", factory_patch(1), 0) && save_preset(folder / "Two.zgbkr", factory_patch(2), 0),
          "test setup: two presets in the library");
    rig.click_on("header.next");
    rig.wait(0.1);
    check(same_bytes(e.preset(), *read_preset(folder / "One.zgbkr")) && rig.in_step(), "next preset");
    rig.click_on("header.next");
    rig.wait(0.1);
    check(same_bytes(e.preset(), *read_preset(folder / "Two.zgbkr")) && rig.in_step(), "and the one after it");
    rig.click_on("header.prev");
    rig.wait(0.1);
    check(same_bytes(e.preset(), *read_preset(folder / "One.zgbkr")) && rig.in_step(), "previous preset");
    fs::remove_all(folder);
    rig.state_load(kept);
  }
  rig.turn("header.master", -45);
  check(rig.host.back().first == kParamMaster && std::fabs(rig.host.back().second - 0.5) < 0.01, "master");

  // One page: the oscillators head the path, with no page tabs; view settings survive a rebuild.
  check(!rig.peek("header.tab_osc").visible && !rig.peek("header.tab_signal").visible, "no page tabs");
  check(rig.has("osc0") && rig.has("osc1") && rig.has("osc2") && rig.has("osc0.settings") &&
            rig.has("osc1.settings") && rig.has("osc2.settings") && !rig.has("osc.phase") && !rig.has("osc.retrigger") &&
            !rig.has("osc.pitch_envelope") && !rig.has("osc.randomize") && !rig.has("source"),
        "the oscillators and their settings are on the page");
  e.show_page(Page::Oscillators);
  rig.wait(0.05);
  check(e.page() == Page::Signal && rig.has("scroll.rack"), "the standard layout has no other page");
  e.show_page(Page::Signal);
  rig.click_on("module.4.fold");
  rig.view("scroll.rack").scroll_to(200);
  rig.view("scroll.mods").scroll_to(96);
  e.relayout();
  rig.wait(0.05);
  check(!rig.has("module.4.p0") && rig.view("scroll.rack").offset() == 200 && rig.view("scroll.mods").offset() == 96,
        "view choices survive");
  // The classic layout keeps its two pages.
  e.set_classic(true);
  rig.wait(0.4);
  rig.click_on("header.tab_osc");
  rig.wait(0.4);
  check(e.page() == Page::Oscillators && !rig.has("module.1.graph") && !rig.has("scroll.rack") && rig.has("osc0") &&
            rig.has("env.0") && !rig.has("osc.phase"),
        "classic oscillator page, with its envelopes");
  rig.click_on("header.tab_signal");
  rig.wait(0.4);
  check(e.page() == Page::Signal && rig.has("source") && !rig.has("oscillators"), "classic waveshaper page");
  rig.click_on("source.edit");
  rig.wait(0.4);
  check(e.page() == Page::Oscillators, "the source card leads to the oscillators");
  e.set_classic(false);
  rig.wait(0.4);
  check(e.page() == Page::Signal && rig.has("oscillators"), "and back to one page");

  // Preset change: pages follow, held things are dropped.
  rig.load(0);
  rig.wait(0.05);
  PointEditor& eq = rig.graph("module.1.graph");
  rig.now += 1.0;
  rig.click(eq.position(0), MouseButton::Right);
  check(e.menu() != nullptr, "menu before preset change");
  rig.drain();
  rig.load(3);
  rig.e().tick(rig.now += 0.02);
  check(!e.menu() && e.preset().name == std::string(kPresets[3].name) && rig.in_step(), "preset change closes the menu");
  // A state load replaces the preset.
  Patch saved = factory_patch(3);
  find_module(saved.rack, kMain)->eq.band[0].freq = 4321.0f;
  remove_module(saved, kClipperUid);
  rig.state_load(saved);
  check(band_of(e.preset(), kMain, 0).freq == 4321.0f && !rig.has("module.12") && rig.in_step(), "state load shows");

  // Settings drawer.
  const Point knob = rig.centre("module.1.graph");
  rig.open_settings_drawer();
  check(e.settings_open(), "the menu entry opens settings");
  rig.click_on("drawer.theme1");
  check(e.theme().settings().theme == builtin_themes()[1].spec && rig.window.commits == 1, "theme chip");
  rig.click_on("drawer.swatch1");
  const Point sv = rig.centre("drawer.sv");
  rig.down(sv);
  rig.drag({sv.x + 20, sv.y});
  check(rig.window.previews >= 2 && rig.window.commits == 1, "picker previews");
  rig.up({sv.x + 20, sv.y});
  check(rig.window.commits == 2, "picker commits on release");
  rig.click_on("drawer.scale2");
  check(rig.window.scales == 1 && e.theme().settings().scale == 150, "scale");
  const auto state = write_patch(e.preset());
  const int offset = rig.view("scroll.rack").offset();
  rig.wheel_apart(knob, -3);
  check(rig.view("scroll.rack").offset() == offset, "the drawer keeps the wheel");
  rig.click(knob);
  rig.wait(0.4);  // the drawer slides away
  check(!e.settings_open() && write_patch(e.preset()) == state, "outside click closes the drawer only");
  rig.open_settings_drawer();
  rig.click_on("drawer.close");
  rig.wait(0.4);
  check(!e.settings_open(), "close button");

  // The resize grip.
  const Point grip{e.grip_bounds().x + 9, e.grip_bounds().y + 9};
  rig.down(grip);
  rig.up(grip);
  check(rig.window.sizes.empty() && rig.window.finished == 0, "no grip without a resizable host");
  e.set_can_resize(true);
  rig.down(grip);
  rig.drag({grip.x + 101, grip.y + 50});
  check(e.resizing_by_grip() && rig.window.sizes.back() == Size{1300, 852}, "grip asks for a size in steps of 4");
  e.set_size({1300, 852});  // the window follows; the grip keeps hold
  rig.drag({5, 5});
  check(rig.window.sizes.back() == Size{kMinWidth, kMinHeight}, "grip clamps");
  rig.up({5, 5});
  check(!e.resizing_by_grip() && rig.window.finished == 1, "grip release");
}

// A patch with every kind of module once, and a second of those that have a host parameter.
Patch every_module() {
  Patch p = factory_patch(0);
  p.route_count = 0;
  p.rack = showroom_patch().rack;
  insert_module(p.rack, make_module(ModuleType::Space, 20), p.rack.count);
  insert_module(p.rack, make_module(ModuleType::Shaper, 21), p.rack.count);
  return p;
}

// Every setting of every kind of module can be turned, and arrives at the synth.
void test_module_controls() {
  Rig rig(0);
  rig.state_load(every_module());
  Editor& e = rig.e();
  check(rig.in_step(), "a rack of every module");
  int host_knobs = 0, types = 0;
  const std::vector<int> uids = order_of(e.preset());
  for (const int uid : uids) {
    const ModuleType type = module_of(e.preset(), uid).type;
    const ModuleInfo& info = module_info(type);
    const std::string name = module_name(e.preset().rack, uid);
    types |= 1 << static_cast<int>(type);
    if (type == ModuleType::Eq) {
      check(rig.has(module_id(uid, "graph")) && !rig.has(module_id(uid, "p0")), "an EQ has a graph");
      PointEditor& g = rig.graph(module_id(uid, "graph"));
      const Axes a = static_cast<EqEditor&>(g).axes();
      rig.click({a.fx(900.0), a.fy(12.0)}, MouseButton::Right);
      check(module_of(e.preset(), uid).eq.band[0].enabled && rig.in_step(), "a band on a new EQ");
    } else if (type == ModuleType::Shaper) {
      PointEditor& g = rig.graph(module_id(uid, "graph"));
      rig.click({g.bounds().x + g.bounds().w * 0.5, g.bounds().y + 20}, MouseButton::Right);
      check(module_of(e.preset(), uid).shaper.points == 3 && rig.in_step(), "a point on a new waveshaper");
    }
    if (type == ModuleType::Distortion) {
      // The mode is a menu, not a knob.
      check(!rig.has(module_id(uid, "p1")), name + " has no mode knob");
      const std::pair<const char*, float> modes[] = {{"Tube saturator", 1.0f}, {"Hard clip", 2.0f}, {"Saturator", 0.0f}};
      for (const auto& [label, mode] : modes) {
        const std::size_t calls = rig.host.size();
        rig.open(module_id(uid, "mode"));
        check(rig.choose(label) && module_of(e.preset(), uid).p[1] == mode && rig.in_step() &&
                  module_of(rig.audio, uid).p[1] == mode && rig.host.size() == calls,
              name + " mode " + label);
      }
    }
    for (int i = 0; i < info.params; ++i) {
      if (type == ModuleType::PitchShift && i >= 3) continue; // algorithm-specific controls are tested separately
      if (type == ModuleType::Distortion && i == 1) continue;  // the mode, above
      if (type == ModuleType::ChordResonator && (i < 3 || i >= 7)) continue;  // the menus, switch and mask
      const ParamInfo& par = info.param[i];
      const std::string id = module_id(uid, "p" + std::to_string(i));
      const std::string what = name + " " + par.name;
      const int bound = host_binding(e.preset().rack, uid, i);
      host_knobs += bound >= 0;
      const double range = static_cast<double>(par.max) - par.min;
      const std::size_t calls = rig.host.size();
      auto value = [&] { return static_cast<double>(module_of(e.preset(), uid).p[i]); };
      auto arrived = [&](double want, const std::string& how) {
        check(rig.in_step() && std::fabs(module_of(rig.audio, uid).p[i] - value()) < 1e-6,
              what + " " + how + " reaches the synth");
        check(std::fabs(value() - want) < range * 2e-3, what + " " + how + " (" + std::to_string(value()) + " for " +
                                                            std::to_string(want) + ")");
      };
      if (type == ModuleType::Shaper) {
        auto* slider = dynamic_cast<Slider*>(&rig.reveal(id));
        check(slider != nullptr, what + " is a slider");
        const Rect b = slider->bounds();
        rig.click({b.x + b.w * 0.25, b.y + b.h / 2});
        arrived(par.min + 0.25 * range, "slider click");
        rig.now += 1.0;
        rig.down({b.x + b.w * 0.25, b.y + b.h / 2});
        rig.drag({b.x + b.w + 400, b.y});
        rig.up({b.x + b.w + 400, b.y});
        arrived(par.max, "slider stops at its end");
        check(!slider->value().empty(), what + " shows a value");
      } else {
        auto* knob = dynamic_cast<Knob*>(&rig.reveal(id));
        check(knob != nullptr, what + " is a knob");
        const std::string text = knob->value();
        const double norm = (value() - par.min) / range, by = norm > 0.5 ? -30.0 : 30.0;
        rig.turn(id, by);
        arrived(par.min + std::clamp(norm + by / 150.0, 0.0, 1.0) * range, "turned");
        check(knob->value() != text && knob->name == par.name, what + " shows the new value");
        rig.turn(id, 4000);
        arrived(par.max, "turned to the top");
        rig.turn(id, -4000);
        arrived(par.min, "turned to the bottom");
        // Only settings with a modulation scale are link targets.
        std::vector<LinkTarget> targets;
        knob->link_targets(targets);
        check(targets.size() == (par.mod_scale != 0.0 ? 1u : 0u), what + " link target");
        if (!targets.empty())
          check(targets[0].params == std::vector<int>{target_key(uid, i)} && targets[0].valid, what + " target key");
      }
      if (bound >= 0)
        check(rig.host.size() > calls && rig.host.back().first == kHostBinding[bound].id, what + " is a host parameter");
      else
        check(rig.host.size() == calls, what + " goes down the queue only");
    }
    // The ON switch, on every module.
    const bool was = module_of(e.preset(), uid).enabled;
    rig.click_on(module_id(uid, "on"));
    check(module_of(e.preset(), uid).enabled != was && rig.in_step(), name + " switched");
    // A bypassed module can still be set up.
    if (info.params && type != ModuleType::Shaper) {
      const int first_knob = type == ModuleType::ChordResonator ? 3 : 0;  // the chord's first three are menus
      const float before = module_of(e.preset(), uid).p[first_knob];
      rig.turn(module_id(uid, "p" + std::to_string(first_knob)),
               module_of(e.preset(), uid).p[first_knob] > info.param[first_knob].min ? -40 : 40);
      check(rig.in_step(), name + " turned while bypassed");
      check(module_of(e.preset(), uid).p[first_knob] != before && module_of(e.preset(), uid).enabled != was,
            name + " editable while bypassed");
    }
  }
  check(types == (1 << kModuleTypes) - 1, "every type was tried");
  check(host_knobs == kHostBindings, "the first of each bound type, and only it, is a host parameter");

  // The host parameter follows whichever module of its type comes first.
  auto space = [&](const Patch& p, int uid) { return module_of(p, uid).p[kSpaceAmount]; };
  const int first = 4, second = 20;  // the showroom's Space and the extra one
  check(module_of(e.preset(), first).type == ModuleType::Space, "the first space");
  rig.automate(kParamSpaceAmount, 0.77);
  rig.wait(0.1);
  check(std::fabs(space(e.preset(), first) - 77) < 1e-3 && std::fabs(space(e.preset(), second) - 77) > 1 && rig.in_step(),
        "automation moves the first one");
  e.send(Edit::move(second, 0));
  check(rig.in_step(), "moved first");
  rig.automate(kParamSpaceAmount, 0.31);
  rig.wait(0.1);
  check(std::fabs(space(e.preset(), second) - 31) < 1e-3 && std::fabs(space(e.preset(), first) - 77) < 1e-3 &&
            rig.in_step(),
        "automation follows the new first one");
  const std::size_t calls = rig.host.size();
  rig.turn(module_id(first, "p0"), 25);
  check(rig.host.size() == calls && rig.in_step(), "the old first one is no longer a host parameter");
  rig.turn(module_id(second, "p0"), 25);
  check(rig.host.size() > calls && rig.host.back().first == kParamSpaceAmount && rig.in_step(), "the new one is");
}

// The envelope override footer: its switch and fader are host parameters, so they automate.
void test_envelope_override() {
  Rig rig(5);
  Editor& e = rig.e();
  Component& bar = rig.peek("env.override");
  check(bar.bounds().h == EnvelopeOverrideBar::kHeight, "the override bar has its height");
  const Rect mods = rig.peek("scroll.mods").bounds();
  check(bar.bounds().y >= mods.y + mods.h, "the envelopes retract above the bar");

  check(!e.envelope_override(), "the override starts off");
  std::size_t calls = rig.host.size();
  rig.click_on("env.override.on");
  check(rig.host.size() == calls + 1 && rig.host.back().first == kParamEnvelopeOverrideOn &&
            rig.host.back().second == 1.0,
        "the switch is a host parameter");
  check(e.envelope_override() && rig.in_step(), "the switch turns it on");

  const Rect fader = rig.peek("env.override.slider").bounds();
  calls = rig.host.size();
  rig.click({fader.x + fader.w / 2, fader.y + fader.h / 2});
  check(rig.host.size() == calls + 1 && rig.host.back().first == kParamEnvelopeOverride, "the fader is a host parameter");
  check(std::fabs(e.envelope_override_beats() - kEnvelopeOverrideBeats / 2.0) < 0.06, "the fader reaches two beats");

  // Automation on the host side comes back to the editor.
  rig.automate(kParamEnvelopeOverride, 0.75);
  rig.wait(0.02);
  check(std::fabs(e.envelope_override_beats() - 3.0) < 0.01, "automation moves the fader");
  rig.automate(kParamEnvelopeOverrideOn, 0.0);
  rig.wait(0.02);
  check(!e.envelope_override(), "automation turns it off");
  check(rig.in_step(), "the override never edits the patch");
}

// The restart checkbox sits under the override and is a host parameter. No card lists movement
// outside the modulators any more.
void test_fixed_sources() {
  Rig rig(5);
  Editor& e = rig.e();
  Patch p = showroom_patch();
  rig.state_load(p);
  check(!rig.has("mod.beat_restart") && !rig.has("mod.pitch_env"), "no cards above the envelopes");
  check(rig.has("env.override.restart"), "the restart checkbox is under the override");
  const std::size_t calls = rig.host.size();
  rig.click_on("env.override.restart");
  check(e.envelope_override_restart() && rig.host.size() == calls + 1 &&
            rig.host.back().first == kParamEnvelopeOverrideRestart,
        "the checkbox is a host parameter");
  rig.click_on("env.override.restart");
  check(!e.envelope_override_restart(), "and off again");
}

// The two columns scroll on their own, stay within their content, and keep their places.
void test_scrolling() {
  Rig rig(5);
  Editor& e = rig.e();
  auto mods = [&]() -> ScrollView& { return rig.view("scroll.mods"); };
  auto path = [&]() -> ScrollView& { return rig.view("scroll.rack"); };
  path().scroll_to(0);
  rig.wait(0.05);
  check(mods().offset() == 0 && path().offset() == 0, "both start at the top");
  // The envelopes plus the margins, less the view, rounded up to a step of 4.
  // The envelopes and margins are 2120 px; the room is that less the view, rounded up to a step of 4.
  const int room = static_cast<int>(std::ceil((2120.0 - mods().bounds().h) / 4.0)) * 4;
  check(mods().max_offset() == room, "eleven envelopes to scroll: " + std::to_string(mods().max_offset()));
  check(rig.peek("oscillators").bounds().y >= path().bounds().y + ScrollView::kFade &&
            rig.peek("env.0").bounds().y >= mods().bounds().y + ScrollView::kFade,
        "the start of the content is clear of the fade");
  check(path().max_offset() > 1000, "a rack to scroll");
  // By the scroll bar, where nothing else takes the wheel.
  auto at = [](ScrollView& v) { return Point{v.bounds().x + v.bounds().w - 3, v.bounds().y + 300}; };
  const auto untouched = write_patch(e.preset());

  rig.wheel_apart(at(path()), -1);
  check(path().offset() == 48 && mods().offset() == 0, "the wheel scrolls the rack alone");
  rig.wheel_apart(at(mods()), -2);
  check(mods().offset() == 96 && path().offset() == 48, "and the modulators alone");
  rig.wheel_apart({600, 40}, -3);
  rig.wheel_apart({600, 80}, -3);  // the add row above the path
  rig.wheel_apart({600, 795}, -3);
  check(mods().offset() == 96 && path().offset() == 48, "outside the columns the wheel does nothing");
  rig.wheel_apart(at(path()), 20);
  check(path().offset() == 0, "stops at the top");
  rig.wheel_apart(at(path()), 1);
  check(path().offset() == 0, "and stays");
  rig.wheel_apart(at(path()), -1000);
  check(path().offset() == path().max_offset(), "stops at the end");
  {
    const Rect end = rig.peek("output").bounds(), box = path().bounds();
    const double bottom = box.y + box.h - ScrollView::kMargin;
    check(end.y + end.h <= bottom && end.y + end.h > bottom - 4.01,
          "the end of the content is reached, clear of the fade");
    const Rect last = rig.peek("env.10").bounds();
    mods().scroll_to(1e9);
    const Rect now = rig.peek("env.10").bounds(), column = mods().bounds();
    const double low = column.y + column.h - ScrollView::kMargin;
    check(now.y < last.y && now.y + now.h <= low && now.y + now.h > low - 4.01, "the last envelope is reached");
  }
  for (const double steps : {0.01, 0.37, -0.01, -0.63, 1.3, -2.7, 0.0001}) {
    const int before = path().offset();
    rig.wheel_apart(at(path()), steps);
    check(path().offset() % 4 == 0, "steps of 4");
    if (before > 0 && before < path().max_offset()) check(path().offset() != before, "fine wheels move too");
  }
  path().scroll_to(37);
  check(path().offset() == 36, "rounded to a step");
  path().scroll_to(-500);
  check(path().offset() == 0, "never negative");
  // Content moves with the offset.
  const double top = rig.peek("oscillators").bounds().y;
  path().scroll_to(100);
  check(rig.peek("oscillators").bounds().y == top - 100, "content follows");
  check(write_patch(e.preset()) == untouched, "scrolling edits nothing");

  // The scroll bar.
  for (const char* id : {"scroll.mods", "scroll.rack"}) {
    ScrollView& v = rig.view(id);
    v.scroll_to(0);
    const double x = v.bounds().x + v.bounds().w - 3;
    rig.now += 1.0;
    rig.down({x, v.bounds().y + 4});
    check(v.offset() == 0, std::string("pressing the thumb does not jump ") + id);
    rig.drag({x, v.bounds().y + 44});
    const int some = v.offset();
    check(some > 0 && some < v.max_offset(), "dragging the thumb scrolls");
    rig.drag({x - 300, v.bounds().y + v.bounds().h + 200});
    check(v.offset() == v.max_offset(), "the thumb stops at the end");
    rig.drag({x, 0});
    check(v.offset() == 0, "and at the top");
    rig.up({x, 0});
    rig.drag({x, v.bounds().y + 300});
    check(v.offset() == 0, "released");
    rig.click({x, v.bounds().y + v.bounds().h - 2});
    check(v.offset() == v.max_offset(), "a press below the thumb jumps there");
    rig.click({x, v.bounds().y + v.bounds().h / 2});
    check(v.offset() > 0 && v.offset() < v.max_offset() && v.offset() % 4 == 0, "and in the middle");
    rig.click({x, v.bounds().y + 200}, MouseButton::Right);
    const int held = v.offset();
    rig.drag({x, v.bounds().y});
    check(v.offset() == held, "the right button does not drag the bar");
  }
  check(write_patch(e.preset()) == untouched, "the bar edits nothing");

  // Kept across rebuilds and resizes.
  mods().scroll_to(200);
  path().scroll_to(640);
  e.relayout();
  rig.wait(0.05);
  check(mods().offset() == 200 && path().offset() == 640, "kept across a rebuild");
  for (const Size size : {Size{1300, 900}, Size{kMinWidth, kMinHeight}, Size{1103, 801}, Size{1998, 903}}) {
    e.set_size(size);
    rig.wait(0.05);
    check(mods().offset() == std::min(200, mods().max_offset()) && path().offset() == 640,
          "kept across a resize to " + name_of(size));
    check(mods().max_offset() % 4 == 0 && path().max_offset() % 4 == 0, "ends in steps of 4");
  }
  mods().scroll_to(1e9);
  path().scroll_to(1e9);
  e.set_size({kMaxWidth, kMaxHeight});
  rig.wait(0.05);
  check(mods().offset() == mods().max_offset() && path().offset() == path().max_offset(),
        "a taller window clamps the offsets");
  e.set_size({});
  rig.wait(0.05);
  // Kept across a preset change.
  path().scroll_to(320);
  rig.load(3);
  rig.wait(0.05);
  check(path().offset() == 320, "kept across a preset change");

  // A shorter rack clamps; one that fits does not scroll at all.
  path().scroll_to(1e9);
  const int end = path().offset();
  e.send(Edit::remove(kMain));
  rig.wait(0.05);
  check(path().offset() < end && path().offset() == path().max_offset(), "removing a module clamps");
  for (const int uid : order_of(e.preset())) e.send(Edit::remove(uid));
  rig.wait(0.05);
  check(path().max_offset() == 0 && path().offset() == 0, "an empty rack fits its column, so nothing scrolls");
  rig.wheel_apart(at(path()), -4);
  rig.click({path().bounds().x + path().bounds().w - 3, path().bounds().y + 600});
  check(path().offset() <= path().max_offset() && rig.in_step(), "and wheel and bar stay within it");
}

// What is scrolled out of sight takes no mouse input.
void test_out_of_sight() {
  Rig rig(5);
  Editor& e = rig.e();
  auto path = [&]() -> ScrollView& { return rig.view("scroll.rack"); };
  const auto before = write_patch(e.preset());
  // A knob, a point and a button, each placed in the strip above and below the rack's view.
  auto hidden = [&](const std::string& id, std::function<Point()> where, double target_y) {
    rig.reveal(id);
    const double y = where().y;
    path().scroll_to(path().offset() + (y - target_y));
    rig.wait(0.05);
    const Point q = where();
    const Rect box = path().bounds();
    if (q.y >= box.y && q.y < box.y + box.h) {
      check(false, "test setup: " + id + " should be out of sight, y " + std::to_string(q.y));
      return;
    }
    if (q.y < 60 || q.y >= e.window().h) return;  // under the header, which takes the mouse there
    rig.now += 1.0;
    e.move(q.x, q.y);
    check(!rig.peek(id).hovered(), "no hover out of sight: " + id);
    rig.down(q);
    rig.drag({q.x + 20, q.y - 40});
    rig.up({q.x + 20, q.y - 40});
    rig.double_click(q);
    rig.click(q, MouseButton::Right);
    rig.wheel_apart(q, 2);
    check(!e.menu() && write_patch(e.preset()) == before, "no input out of sight: " + id);
    check(!e.menu() && rig.view("scroll.rack").offset() >= 0, "nothing opened");
  };
  auto knob = [&](const char* id) {
    return [&rig, id] {
      const Rect r = rig.peek(id).bounds();
      return Point{r.x + r.w / 2, r.y + r.h / 2};
    };
  };
  auto point = [&](const char* id, int i) {
    return [&rig, id, i] { return static_cast<PointEditor&>(rig.peek(id)).position(i); };
  };
  for (const double y : {80.0, 793.0}) {
    hidden("module.4.p0", knob("module.4.p0"), y);
    hidden("module.4.on", knob("module.4.on"), y);
    hidden("module.6.graph", point("module.6.graph", 3), y);
    hidden("module.4.menu", knob("module.4.menu"), y);
    hidden("insert.2", knob("insert.2"), y);
  }
  // The same in the modulator column. (The column starts at y 76, so 64 is clear of it.)
  for (const double y : {64.0, 793.0}) {
    rig.reveal("env.4.on");
    const Rect r = rig.peek("env.4.on").bounds();
    rig.view("scroll.mods").scroll_to(rig.view("scroll.mods").offset() + (r.y + r.h / 2 - y));
    rig.wait(0.05);
    const Rect now = rig.peek("env.4.on").bounds();
    rig.click({now.x + now.w / 2, now.y + now.h / 2});
    check(write_patch(e.preset()) == before, "envelope switch out of sight");
  }

  // A whole graph just above (or below) the view: its points at the edge cannot be grabbed from
  // inside, although they are within reach of the pointer.
  PointEditor& g = rig.graph("module.3.graph");  // the waveshaper: its ends sit on the edges
  {
    const Rect r = g.bounds();
    path().scroll_to(path().offset() + (r.y + r.h - (path().bounds().y - 4)));
    rig.wait(0.05);
    const Rect now = g.bounds(), box = path().bounds();
    check(now.y + now.h <= box.y, "test setup: the graph is above the view");
    const Point end = g.position(0);  // bottom left
    const Point inside_view{end.x + 2, box.y + 6};
    check(std::hypot(inside_view.x - end.x, inside_view.y - end.y) < g.pick_radius(), "test setup: within reach");
    rig.now += 1.0;
    e.move(inside_view.x, inside_view.y);
    check(g.hot() < 0 && !g.hovered(), "a graph above the view is not hovered");
    rig.down(inside_view);
    rig.drag({inside_view.x, inside_view.y + 60});
    rig.up({inside_view.x, inside_view.y + 60});
    check(write_patch(e.preset()) == before, "a point of a graph above the view cannot be dragged");
    rig.wheel_apart(inside_view, 1);
  }
  {
    // The same below: the waveshaper moved down, so that it can be below the view.
    Rig low(5);
    low.e().send(Edit::move(kShaperUid, 7));
    low.wait(0.8);
    const auto was = write_patch(low.e().preset());
    PointEditor& h = low.graph("module.3.graph");
    ScrollView& v = low.view("scroll.rack");
    const double bottom = v.bounds().y + v.bounds().h;
    v.scroll_to(v.offset() + (h.bounds().y - (bottom + 4)));
    low.wait(0.05);
    check(h.bounds().y >= bottom, "test setup: the graph is below the view");
    const Point end = h.position(1);  // top right
    const Point inside_view{end.x - 2, bottom - 6};
    check(std::hypot(inside_view.x - end.x, inside_view.y - end.y) < h.pick_radius(), "test setup: within reach below");
    low.now += 1.0;
    low.e().move(inside_view.x, inside_view.y);
    check(h.hot() < 0 && !h.hovered(), "a graph below the view is not hovered");
    low.down(inside_view);
    low.drag({inside_view.x, inside_view.y - 60});
    low.up({inside_view.x, inside_view.y - 60});
    check(write_patch(low.e().preset()) == was, "a point of a graph below the view cannot be dragged");
  }

  // Out of sight is no link target.
  e.toggle_linking(2);
  for (const int offset : {0, 104, 500, 900, 1400, 100000}) {
    path().scroll_to(offset);
    rig.wait(0.05);
    const Rect box = path().bounds();
    for (const LinkTarget& t : e.link_targets())
      check(box.contains(t.at.x, t.at.y), "link targets are in sight at " + std::to_string(path().offset()));
  }
  // And what comes into sight becomes one.
  path().scroll_to(Rig::kPastOscillators);
  rig.wait(0.05);
  auto offers = [&](int target) {
    for (const LinkTarget& t : e.link_targets())
      if (t.valid && t.params.front() == target) return true;
    return false;
  };
  check(offers(band_target(module_of(e.preset(), kMain), 0)) && !offers(target_key(kClipperUid - 1, 0)),
        "only the top of the rack");
  rig.reveal("module.11.p0");
  check(offers(target_key(11, 0)) && !offers(band_target(module_of(e.preset(), kMain), 0)), "the end of the rack");
  // A hidden target cannot be clicked.
  const Point q = rig.centre("module.11.p0");
  path().scroll_to(path().offset() + (q.y - 80));
  rig.click({q.x, 80});
  check(!e.popover() && e.linking() == 2, "a hidden destination does not open the popover");
  check(rig.in_step(), "nothing of this changed the synth's side");
  check(write_patch(e.preset()) == before, "nor the patch");
}

// While the wheel is scrolling a column, what moves under the pointer does not take it over.
void test_wheel_latch() {
  Rig rig(5);
  Editor& e = rig.e();
  ScrollView& path = rig.view("scroll.rack");
  const int top = Rig::kPastOscillators;  // where the notches are counted from
  auto q_of = [&] { return band_of(e.preset(), kMain, 2).q; };
  PointEditor& eq = rig.graph("module.1.graph");
  const Point home = eq.position(2);
  // The pointer rests where the point will be after one notch, on nothing for now.
  const Point rest{home.x, home.y - 48};
  check(eq.pick(rest.x, rest.y) < 0 && path.bounds().contains(rest.x, rest.y), "test setup: empty spot above the point");
  const float q = q_of();
  rig.now += 1.0;
  rig.wheel(rest, -1);
  check(path.offset() == top + 48 && eq.pick(rest.x, rest.y) == 2, "the point scrolled under the pointer");
  rig.e().tick(rig.now += 0.05);
  rig.wheel(rest, -1);
  check(path.offset() == top + 96 && q_of() == q, "the column keeps the wheel");
  rig.wheel(rest, 1);
  check(path.offset() == top + 48 && q_of() == q, "in both directions, with the point under the pointer");
  // Each notch holds it for another 0.35 s.
  for (int i = 0; i < 5; ++i) {
    rig.now += 0.3;
    rig.wheel(rest, i % 2 ? 1 : -1);
    check(q_of() == q, "a slow scroll keeps hold");
  }
  path.scroll_to(top + 48);
  rig.now += 0.34;
  rig.wheel(rest, -1);
  check(q_of() == q && path.offset() == top + 96, "held just under 0.35 s");
  path.scroll_to(top + 48);
  rig.now += 0.36;
  rig.wheel(rest, 1);
  check(q_of() > q && path.offset() == top + 48, "after a pause the point takes it");
  // Shift and Ctrl mean the point.
  path.scroll_to(top);
  rig.now += 1.0;
  rig.wheel(rest, -1);
  const float q2 = q_of(), slope = band_of(e.preset(), kMain, 2).slope;
  rig.now += 0.05;
  rig.wheel(rest, 1, false, true);
  check(q_of() > q2 && path.offset() == top + 48, "ctrl reaches the point during a latch");
  path.scroll_to(top);
  rig.now += 1.0;
  rig.wheel(rest, -1);
  rig.now += 0.05;
  rig.wheel(rest, 1, true);
  check(band_of(e.preset(), kMain, 2).slope != slope && path.offset() == top + 48, "shift too");
  // Leaving the column ends it.
  path.scroll_to(top);
  rig.now += 1.0;
  rig.wheel(rest, -1);
  ScrollView& mods = rig.view("scroll.mods");
  rig.now += 0.05;
  rig.wheel({mods.bounds().x + mods.bounds().w - 3, 400}, -1);
  check(path.offset() == top + 48 && mods.offset() == 48, "the other column gets its own wheel");
  // A scroll that starts over a point adjusts it, and does not latch.
  path.scroll_to(top);
  mods.scroll_to(0);
  rig.now += 1.0;
  const float q3 = q_of();
  rig.wheel(eq.position(2), -1);
  check(q_of() < q3 && path.offset() == top, "over a point the wheel is the point's");
  rig.now += 0.05;
  rig.wheel({path.bounds().x + path.bounds().w - 3, 400}, -1);
  check(path.offset() == top + 48, "and the column scrolls elsewhere at once");
  // Knobs do not take the wheel: the column scrolls.
  const Point knob = rig.centre("module.4.p0");
  const int offset = path.offset();
  const float wet = module_of(e.preset(), kFlangerUid).p[0];
  rig.wheel_apart(knob, -1);
  check(path.offset() == offset + 48 && module_of(e.preset(), kFlangerUid).p[0] == wet, "a knob lets the wheel through");
  // A latch does not survive a rebuild.
  e.relayout();
  rig.wait(0.05);
  rig.view("scroll.rack").scroll_to(top);
  PointEditor& fresh = rig.graph("module.1.graph");
  rig.wheel({1180, 400}, -1);
  rig.view("scroll.rack").scroll_to(top);
  e.relayout();
  rig.e().tick(rig.now += 0.01);
  const float q4 = q_of();
  rig.wheel(static_cast<PointEditor&>(rig.peek("module.1.graph")).position(2), -1);
  check(q_of() < q4 || q4 <= kMinQ, "no latch after the page was rebuilt");
  (void)fresh;
  // A menu keeps the wheel.
  rig.click(static_cast<PointEditor&>(rig.peek("module.1.graph")).position(2), MouseButton::Right);
  const auto state = write_patch(e.preset());
  rig.wheel_apart({1180, 400}, -3);
  check(rig.view("scroll.rack").offset() == top && write_patch(e.preset()) == state, "an open menu takes no wheel");
  check(rig.in_step(), "wheel edits reach the synth");
}

const std::vector<std::pair<const char*, ModuleType>> kInsertItems = {
    {"EQ", ModuleType::Eq},           {"Side EQ", ModuleType::Eq},        {"Waveshaper", ModuleType::Shaper},
    {"Distortion", ModuleType::Distortion},
    {"Clipper", ModuleType::Clipper}, {"Phaser", ModuleType::Phaser},     {"Flanger", ModuleType::Flanger},
    {"Delay", ModuleType::Delay},     {"Space", ModuleType::Space},       {"Tail gate", ModuleType::Gate},
    {"Pitch shift", ModuleType::PitchShift},
    {"Chord resonator", ModuleType::ChordResonator}};

void test_insert() {
  Rig rig(5);
  Editor& e = rig.e();
  rig.open("insert.0");
  check(e.menu_open(), "the add button opens a menu");
  std::vector<std::string> labels;
  for (const auto& [label, type] : kInsertItems) labels.push_back(label);
  check(rig.menu_labels() == labels, "every kind of module is offered");
  rig.click({3, 700});
  rig.wait(0.3);
  check(!e.menu() && e.preset().rack.count == 12, "closing adds nothing");

  // Each kind, at places all along the path.
  std::mt19937 rng(5);
  for (std::size_t i = 0; i < kInsertItems.size(); ++i) {
    const auto& [label, type] = kInsertItems[i];
    const int count = e.preset().rack.count;
    const int at = i == 0 ? 0 : (i == 1 ? count : static_cast<int>(rng() % (count + 1)));
    const std::vector<int> before = order_of(e.preset());
    const int uid = next_uid(e.preset().rack);
    rig.open("insert." + std::to_string(at));
    check(rig.choose(label), std::string("add ") + label);
    std::vector<int> want = before;
    want.insert(want.begin() + at, uid);
    check(order_of(e.preset()) == want, std::string(label) + " goes where its button is");
    const ModuleData& m = module_of(e.preset(), uid);
    const int mode = std::string(label) == "Side EQ" ? kEqSide : kEqStereo;
    check(m.type == type && m.enabled && same_module(m, make_module(type, uid, mode)),
          std::string(label) + " starts with its defaults");
    check(rig.has(module_id(uid)) && rig.has(module_id(uid, "menu")) && rig.has("insert." + std::to_string(want.size())),
          std::string(label) + " has a card");
    check(rig.peek(module_id(uid)).bounds().h == card_height(m, false), "an open card");
    check(rig.in_step(), std::string(label) + " reaches the synth");
  }
  check(e.preset().route_count == 4 + kOscEnvs, "adding modules keeps the links");

  // The caps: a type leaves the menu when the rack has all it can hold; EQ and Side EQ share one.
  const int end_connector = 0;
  for (int guard = 0; guard < 80 && e.preset().rack.count < kMaxModules; ++guard) {
    rig.open("insert." + std::to_string(end_connector));
    const std::vector<std::string> offered = rig.menu_labels();
    for (const auto& [label, type] : kInsertItems) {
      const bool there = std::find(offered.begin(), offered.end(), label) != offered.end();
      check(there == can_add(e.preset().rack, type), std::string(label) + " offered while there is room");
    }
    check(!offered.empty(), "something to add");
    const std::string pick = offered[rng() % offered.size()];
    check(rig.choose(pick), "add " + pick);
  }
  check(e.preset().rack.count == kMaxModules, "a full rack");
  check_patch(e.preset(), "when full");
  check(rig.in_step(), "a full rack reaches the synth");
  for (const int at : {0, 17, kMaxModules}) {
    rig.open("insert." + std::to_string(at));
    check(rig.menu_labels() == std::vector<std::string>{"The rack is full"}, "the menu says it is full");
    check(rig.choose("The rack is full") && e.preset().rack.count == kMaxModules, "and adds nothing");
  }
  rig.open(module_id(order_of(e.preset()).front(), "menu"));
  const auto items = rig.menu_labels();
  check(std::find(items.begin(), items.end(), "Duplicate") == items.end(), "no duplicate in a full rack");
  rig.e().escape();
  rig.wait(0.3);
  rig.show();
  const Rect last = rig.reveal("output").bounds();
  const Rect column = rig.view("scroll.rack").bounds();
  check(last.y + last.h <= column.y + column.h - ScrollView::kFade, "the end of a full rack is reached");

  // One cap reached alone.
  Rig caps(5);
  for (int i = 0; i < 3; ++i) {
    caps.open("insert.0");
    check(caps.choose("Flanger"), "another flanger");
  }
  check(count_of(caps.e().preset().rack, ModuleType::Flanger) == 4, "four flangers");
  caps.open("insert.0");
  auto offered = caps.menu_labels();
  check(offered.size() == kInsertItems.size() - 1 && std::find(offered.begin(), offered.end(), "Flanger") == offered.end(),
        "no fifth flanger");
  caps.e().escape();
  caps.wait(0.3);
  for (int i = 0; i < 3; ++i) {
    caps.open("insert.0");
    check(caps.choose(i % 2 ? "Side EQ" : "EQ"), "another EQ");
  }
  caps.open("insert.0");
  offered = caps.menu_labels();
  check(count_of(caps.e().preset().rack, ModuleType::Eq) == 8 &&
            std::find(offered.begin(), offered.end(), "EQ") == offered.end() &&
            std::find(offered.begin(), offered.end(), "Side EQ") == offered.end(),
        "eight EQs of either kind");
  check(caps.in_step(), "at the caps");
}

void test_card_menu() {
  Rig rig(5);
  Editor& e = rig.e();
  // A link to the flanger, besides the factory's to the EQs.
  EnvLinks links;
  links.routes[links.count++] = make_route(kOscEnvs + 2, target_key(kFlangerUid, 0), LinkMode::Up, 0.4f);
  e.send(Edit::of_links(kOscEnvs + 2, links));
  const int routes = e.preset().route_count;
  const std::vector<int> factory = order_of(e.preset());
  auto labels = [&](int uid) {
    rig.open(module_id(uid, "menu"));
    const auto out = rig.menu_labels();
    rig.e().escape();
    rig.wait(0.3);
    return out;
  };
  using Labels = std::vector<std::string>;
  check(labels(factory.front()) == Labels{"Move down", "Duplicate", "Remove"}, "the first card cannot move up");
  check(labels(factory.back()) == Labels{"Move up", "Duplicate", "Remove"}, "the last cannot move down");
  check(labels(kFlangerUid) == Labels{"Move up", "Move down", "Duplicate", "Remove"}, "a middle card");
  rig.open(module_id(kFlangerUid, "menu"));
  check(e.menu() && e.menu()->items().back().danger, "remove is marked");
  check(rig.choose("Move up") && order_of(e.preset())[1] == kFlangerUid && order_of(e.preset())[2] == kShaperUid,
        "move up");
  check(rig.in_step() && e.preset().route_count == routes, "moved on both sides, links kept");
  rig.open(module_id(kFlangerUid, "menu"));
  check(rig.choose("Move down") && order_of(e.preset()) == factory, "move down");
  check(rig.in_step(), "moved back on both sides");

  // Duplicate: the same settings, a uid of its own, right after; no links.
  rig.turn(module_id(kFlangerUid, "p0"), 33);
  rig.open(module_id(kFlangerUid, "menu"));
  const int copy = next_uid(e.preset().rack);
  check(rig.choose("Duplicate"), "duplicate");
  std::vector<int> want = factory;
  want.insert(want.begin() + 3, copy);
  check(order_of(e.preset()) == want, "the copy follows");
  check(same_module(module_of(e.preset(), copy), module_of(e.preset(), kFlangerUid)), "with the same settings");
  check(module_name(e.preset().rack, copy) == "FLANGER 2" && e.preset().route_count == routes, "its own name, no links");
  check(rig.has(module_id(copy, "p0")) && rig.in_step(), "the copy reaches the synth");
  rig.turn(module_id(copy, "p0"), -20);
  check(module_of(e.preset(), copy).p[0] != module_of(e.preset(), kFlangerUid).p[0] && rig.in_step(),
        "and is set on its own");
  rig.open(module_id(kMain, "menu"));
  const int eq_copy = next_uid(e.preset().rack);
  check(rig.choose("Duplicate") && same_module(module_of(e.preset(), eq_copy), module_of(e.preset(), kMain)),
        "an EQ is copied with its bands");
  rig.open(module_id(kShaperUid, "menu"));
  const int shaper_copy = next_uid(e.preset().rack);
  check(rig.choose("Duplicate") && same_module(module_of(e.preset(), shaper_copy), module_of(e.preset(), kShaperUid)),
        "a waveshaper with its curve");
  check(rig.in_step(), "copies reach the synth");
  // At the cap the item is gone.
  for (int i = 0; i < 2; ++i) {
    rig.open(module_id(kFlangerUid, "menu"));
    check(rig.choose("Duplicate"), "more flangers");
  }
  check(labels(kFlangerUid) == Labels{"Move up", "Move down", "Remove"}, "no fifth flanger");

  // The title bar opens the same menu on the right button.
  rig.click(rig.title(kSpaceUid), MouseButton::Right);
  check(rig.menu_labels() == Labels{"Move up", "Move down", "Duplicate", "Remove"}, "right click on the title bar");
  rig.e().escape();
  rig.wait(0.3);
  const auto before = order_of(e.preset());
  const Point t = rig.title(kSpaceUid);
  rig.click({t.x, t.y + 40}, MouseButton::Right);
  check(!e.menu() && order_of(e.preset()) == before, "below the title bar there is no card menu");

  // Removing a module removes its links, and only those.
  auto linked_to = [&](const Patch& p, int uid) {
    int n = 0;
    for (int r = 0; r < p.route_count; ++r) n += target_uid(p.routes[r].target) == uid;
    return n;
  };
  const int to_main = linked_to(e.preset(), kMain), to_post = linked_to(e.preset(), kPostUid);
  auto link_picture = [&] {
    Hash h;
    rig.peek("env.3.link").hash(h);
    return h.value();
  };
  rig.wait(0.5);
  const uint64_t linked_picture = link_picture();
  check(read_links(e.preset(), kOscEnvs).count > 0, "test setup: env.3 is linked");
  check(linked_to(e.preset(), kFlangerUid) == 1 && to_main > 0 && to_post > 0, "links before");
  rig.open(module_id(kFlangerUid, "menu"));
  check(rig.choose("Remove") && !find_module(e.preset().rack, kFlangerUid) && !rig.has(module_id(kFlangerUid)), "remove");
  check(linked_to(e.preset(), kFlangerUid) == 0 && linked_to(e.preset(), kMain) == to_main &&
            read_links(e.preset(), kOscEnvs + 2).count == 0 && rig.in_step(),
        "its link went with it");
  rig.open(module_id(kMain, "menu"));
  check(rig.choose("Remove") && linked_to(e.preset(), kMain) == 0 && linked_to(e.preset(), kPostUid) == to_post &&
            e.preset().route_count == to_post + kOscEnvs && rig.in_step(),
        "removing an EQ removes the links to its bands");
  // The LINK buttons say so.
  rig.wait(0.5);
  check(read_links(e.preset(), kOscEnvs).count == 0 && link_picture() != linked_picture, "the envelope has no link left");

  // Everything can go, and the empty rack can be filled again.
  while (e.preset().rack.count) {
    const int uid = order_of(e.preset()).front();
    rig.open(module_id(uid, "menu"));
    check(rig.choose("Remove"), "remove all");
    if (find_module(e.preset().rack, uid)) break;
  }
  check(e.preset().rack.count == 0 && e.preset().route_count == kOscEnvs && rig.has("insert.0") && !rig.has("insert.1"),
        "an empty rack");
  check(rig.in_step(), "the synth is empty too");
  rig.show();
  rig.open("insert.0");
  check(rig.choose("Clipper") && e.preset().rack.count == 1 && rig.in_step(), "filled again");

  // A module added after another was removed starts open, even if it gets the same number.
  Rig reuse(5);
  reuse.click_on("module.2.fold");
  reuse.click_on("module.12.fold");
  check(!reuse.has("module.12.p0"), "folded");
  reuse.open("module.12.menu");
  check(reuse.choose("Remove"), "removed the folded module with the highest number");
  const int again = next_uid(reuse.e().preset().rack);
  reuse.open("insert.0");
  check(reuse.choose("Distortion"), "a new module");
  check(reuse.has(module_id(again, "p0")) && reuse.peek(module_id(again)).bounds().h > kCardHeader,
        "a new module is not folded");
  check(!reuse.has("module.2.attack") && reuse.peek("module.2").bounds().h == kCardHeader,
        "other cards keep their fold");

  // A menu left open over a change from outside does nothing stale.
  reuse.open("module.4.menu");
  reuse.load(0);
  reuse.wait(0.1);
  check(!reuse.e().menu() && reuse.in_step(), "a preset change closes the card menu");
}

void test_folding() {
  Rig rig(5);
  Editor& e = rig.e();
  const auto before = write_patch(e.preset());
  ScrollView* path = &rig.view("scroll.rack");
  const int full = path->max_offset();
  const double open_h = rig.peek("module.1").bounds().h, next_y = rig.peek("module.3").bounds().y;
  rig.click_on("module.1.fold");
  check(rig.peek("module.1").bounds().h == kCardHeader && !rig.has("module.1.graph"), "folded");
  check(rig.has("module.1.on") && rig.has("module.1.fold") && rig.has("module.1.menu"), "its buttons stay");
  check(rig.peek("module.3").bounds().y == next_y - (open_h - kCardHeader), "the rest moves up");
  path = &rig.view("scroll.rack");
  check(path->max_offset() == full - static_cast<int>(open_h - kCardHeader), "less to scroll");
  check(write_patch(e.preset()) == before && rig.e().find("module.1.fold") != nullptr, "folding edits nothing");
  rig.click_on("module.3.fold");
  rig.click_on("module.4.fold");
  check(!rig.has("module.3.graph") && !rig.has("module.3.p0") && !rig.has("module.4.p0"), "other kinds fold");
  check(rig.in_step() && write_patch(rig.audio) == before, "nothing reaches the synth");
  e.relayout();
  rig.wait(0.05);
  e.set_size({1500, 1000});
  rig.wait(0.05);
  e.set_size({});
  rig.wait(0.05);
  rig.load(3);
  rig.wait(0.05);
  check(!rig.has("module.1.graph") && !rig.has("module.4.p0"), "folds survive rebuilds, resizes and presets");
  rig.load(5);
  rig.wait(0.05);
  rig.click_on("module.4.on");
  check(!module_of(e.preset(), kFlangerUid).enabled && rig.in_step(), "a folded module can be switched");
  rig.open("module.4.menu");
  check(rig.choose("Move down") && order_of(e.preset())[3] == kFlangerUid && !rig.has("module.4.p0") && rig.in_step(),
        "and moved, staying folded");
  rig.click_on("module.4.fold");
  rig.click_on("module.1.fold");
  check(rig.has("module.4.p0") && rig.has("module.1.graph") && rig.peek("module.1").bounds().h == open_h, "unfolded");
  rig.graph("module.1.graph");

  // Folding at the end of the rack keeps the view within its content.
  Rig end(5);
  end.view("scroll.rack").scroll_to(1e9);
  end.wait(0.05);
  for (const int uid : {12, 11, 10, 2}) {
    if (!end.has(module_id(uid))) continue;
    end.click_on(module_id(uid, "fold"));
    ScrollView& v = end.view("scroll.rack");
    check(v.offset() <= v.max_offset() && v.offset() % 4 == 0, "clamped after folding");
  }
  for (const int uid : order_of(end.e().preset()))
    if (end.has(module_id(uid, "graph")) || end.has(module_id(uid, "p0"))) end.click_on(module_id(uid, "fold"));
  check(end.view("scroll.rack").max_offset() > 0, "twelve folded cards still scroll");
}

// Dragging a card by its title bar moves the module.
void test_reorder() {
  Rig rig(5);
  Editor& e = rig.e();
  const std::vector<int> factory = order_of(e.preset());
  auto path = [&]() -> ScrollView& { return rig.view("scroll.rack"); };
  auto column = [&]() -> RackColumn& { return static_cast<RackColumn&>(path()); };

  // A click, or a drag of a few pixels, moves nothing.
  Point t = rig.title(kShaperUid);
  rig.click(t);
  check(order_of(e.preset()) == factory && !e.menu(), "a click moves nothing");
  rig.now += 1.0;
  rig.down(t);
  rig.drag({t.x + 2, t.y + 2});
  check(column().dragged() == 0 && !e.wants_escape(), "3 px is still a click");
  rig.up({t.x + 2, t.y + 2});
  check(order_of(e.preset()) == factory, "nothing moved");
  rig.double_click(t);
  check(order_of(e.preset()) == factory && rig.peek("module.3").bounds().h > kCardHeader, "nor a double click");
  // A real drag within its own place.
  rig.now += 1.0;
  rig.down(t);
  rig.drag({t.x, t.y + 12});
  check(column().dragged() == kShaperUid && column().drop_position() == 1 && e.wants_escape(), "dragging");
  rig.up({t.x, t.y + 12});
  check(order_of(e.preset()) == factory && column().dragged() == 0 && !e.wants_escape(), "dropped where it was");
  // The right button does not drag.
  rig.now += 1.0;
  rig.down(t, MouseButton::Right);
  rig.drag({t.x, t.y + 400});
  rig.up({t.x, t.y + 400}, MouseButton::Right);
  rig.wait(0.1);
  if (e.menu()) e.escape();
  rig.wait(0.3);
  check(column().dragged() == 0, "no drag with the right button");

  // Fold everything, to see many places at once.
  for (const int uid : factory) {
    e.choice("fold." + std::to_string(uid)) = 1;
  }
  e.relayout();
  rig.wait(0.05);
  rig.state_load(factory_patch(5));
  rig.wait(0.05);
  auto mid = [&](int uid) {
    const Rect r = rig.peek(module_id(uid)).bounds();
    return r.y + r.h / 2;
  };
  // Drag the second card below the fourth.
  path().scroll_to(Rig::kPastOscillators);
  t = rig.title(factory[1]);
  // Just below the fourth card: every card whose bottom edge is above that point comes before it.
  const Rect fourth = rig.peek(module_id(factory[3])).bounds();
  const double target = fourth.y + fourth.h + 6;
  int before = 0;
  std::vector<int> others;
  for (const int uid : factory) {
    if (uid == factory[1]) continue;
    others.push_back(uid);
    const Rect r = rig.peek(module_id(uid)).bounds();
    before += r.y + r.h < target;
  }
  check(before >= 3, "the fourth card is at or above the drop place");
  rig.now += 1.0;
  rig.down(t);
  rig.drag({t.x, target});
  check(column().drop_position() == before, "the drop place is counted from the card edges");
  check(order_of(e.preset()) == factory, "nothing moves before the drop");
  rig.show();  // draws the marker
  rig.up({t.x, target});
  std::vector<int> expect(others.begin(), others.begin() + before);
  expect.push_back(factory[1]);
  expect.insert(expect.end(), others.begin() + before, others.end());
  const std::vector<int> down(expect.begin(), expect.begin() + 4);
  auto first4 = [&] {
    auto o = order_of(e.preset());
    o.resize(4);
    return o;
  };
  check(first4() == down && order_of(e.preset()) == expect && rig.in_step(), "moved down by dragging");
  // And back up, ending above the first middle after the source card.
  t = rig.title(factory[1]);
  const double up_to = mid(factory[2]) - 4;
  rig.now += 1.0;
  rig.down(t);
  rig.drag({t.x, up_to});
  rig.up({t.x, up_to});
  check(order_of(e.preset()) == factory && rig.in_step(), "moved up by dragging");
  // The pointer may leave the column sideways.
  t = rig.title(factory[3]);
  rig.now += 1.0;
  rig.down(t);
  rig.drag({60, mid(factory[0]) - 8});
  rig.up({60, mid(factory[0]) - 8});
  check(order_of(e.preset()).front() == factory[3] && rig.in_step(), "dropped outside the column's width");
  rig.state_load(factory_patch(5));
  rig.wait(0.05);

  // Esc drops the drag.
  t = rig.title(factory[1]);
  rig.now += 1.0;
  rig.down(t);
  rig.drag({t.x, t.y + 200});
  check(e.wants_escape() && e.escape(), "Esc is taken while dragging");
  check(column().dragged() == 0 && !e.wants_escape(), "the drag is gone");
  rig.drag({t.x, t.y + 300});
  rig.up({t.x, t.y + 300});
  check(order_of(e.preset()) == factory && column().dragged() == 0 && rig.in_step(), "Esc: nothing moved");
  check(!e.escape(), "and Esc is the host's again");
  rig.now += 1.0;
  rig.down(t);
  rig.drag({t.x, t.y + 100});
  rig.up({t.x, t.y + 100});
  check(order_of(e.preset()) != factory && rig.in_step(), "the next drag works");
  rig.state_load(factory_patch(5));
  rig.wait(0.05);

  // Auto-scroll: near an edge the column scrolls under the held card.
  for (const int uid : factory) e.choice("fold." + std::to_string(uid)) = 0;
  e.relayout();
  rig.wait(0.05);
  path().scroll_to(Rig::kPastOscillators);
  t = rig.title(kMain);
  const Rect box = path().bounds();
  rig.now += 1.0;
  rig.down(t);
  rig.drag({t.x, box.y + box.h / 2});
  rig.wait(0.5);
  check(path().offset() == Rig::kPastOscillators, "no scrolling in the middle");
  rig.drag({t.x, box.y + box.h - 47});
  rig.wait(0.2);
  const int slow = path().offset();
  check(slow >= Rig::kPastOscillators && slow < Rig::kPastOscillators + 100, "slowly just inside the edge zone");
  rig.drag({t.x, box.y + box.h + 30});
  rig.wait(0.2);
  check(path().offset() > slow + 80, "fast beyond the edge");
  for (int i = 0; i < 360; ++i) {
    rig.e().tick(rig.now += 1.0 / 60);
    check(path().offset() % 4 == 0 && path().offset() <= path().max_offset(), "auto-scroll in steps, within range");
  }
  check(path().offset() == path().max_offset() && column().dragged() == kMain, "scrolled to the end");
  rig.show();
  rig.up({t.x, box.y + box.h + 30});
  check(order_of(e.preset()).back() == kMain && rig.in_step(), "dropped at the end of the rack");
  // And to the top again.
  path().scroll_to(1e9);
  t = rig.title(kMain);
  rig.now += 1.0;
  rig.down(t);
  rig.drag({t.x, box.y - 400});
  for (int i = 0; i < 360; ++i) rig.e().tick(rig.now += 1.0 / 60);
  check(path().offset() == 0, "scrolled to the top");
  rig.up({t.x, box.y - 400});
  check(order_of(e.preset()) == factory && rig.in_step(), "dropped at the start of the rack");
  // A long pause between frames does not throw it far.
  path().scroll_to(Rig::kPastOscillators);
  t = rig.title(kMain);
  rig.now += 1.0;
  rig.down(t);
  rig.drag({t.x, box.y + box.h + 100});
  const int from = path().offset();
  rig.e().tick(rig.now += 30.0);
  check(path().offset() - from <= 40, "one slow frame scrolls a little");
  // The wheel scrolls while a card is held, to take it further.
  const int held = path().offset();
  rig.wheel_apart({t.x, box.y + 300}, -3);
  check(path().offset() > held && column().dragged() == kMain, "the wheel scrolls during a drag");
  e.escape();
  rig.up({t.x, box.y + 300});
  check(order_of(e.preset()) == factory, "cancelled after scrolling");

  // A change from outside drops the drag.
  for (const int what : {0, 1, 2}) {
    rig.state_load(factory_patch(5));
    rig.wait(0.05);
    path().scroll_to(Rig::kPastOscillators);
    t = rig.title(kShaperUid);
    rig.now += 1.0;
    rig.down(t);
    rig.drag({t.x, t.y + 300});
    if (what == 0) rig.load(3);
    if (what == 1) e.set_size({1300, 900});
    if (what == 2) rig.state_load(factory_patch(0));
    rig.wait(0.05);
    const auto order = order_of(e.preset());
    rig.drag({t.x, t.y + 320});
    rig.up({t.x, t.y + 320});
    check(column().dragged() == 0 && order_of(e.preset()) == order && !e.wants_escape() && rig.in_step(),
          "a drag does not survive change " + std::to_string(what));
    e.set_size({});
    rig.wait(0.05);
  }
  // A single module has nowhere to go.
  Rig one(5);
  for (const int uid : factory)
    if (uid != kClipperUid) one.e().send(Edit::remove(uid));
  one.wait(0.05);
  const Point only = one.title(kClipperUid);
  one.down(only);
  one.drag({only.x, 10});
  one.up({only.x, 10});
  check(order_of(one.e().preset()) == std::vector<int>{kClipperUid} && one.in_step(), "one module stays");
}

// The clean signal path, as an edit (no control sends it at present).
void test_init() {
  Rig rig(5);
  Editor& e = rig.e();
  rig.view("scroll.rack").scroll_to(1e9);
  e.send(Edit::init_rack());
  rig.wait(0.2);
  check(rig.in_step(), "the reset reaches the synth");
  const Rack clean = init_rack();
  bool same = e.preset().rack.count == clean.count;
  for (int i = 0; same && i < clean.count; ++i)
    same = e.preset().rack.modules[i].uid == clean.modules[i].uid &&
           same_module(e.preset().rack.modules[i], clean.modules[i]);
  check(same, "the clean signal path");
  check(e.preset().route_count == kOscEnvs && e.preset().name == std::string(kPresets[5].name),
        "no links but the oscillators' level links");
  for (int id = 0; id < kModSources; ++id) {
    const EnvShape a = read_env(e.preset(), id), b = read_env(factory_patch(5), id);
    check(a.points == b.points && a.enabled == b.enabled, "the envelopes stay");
  }
  check(rig.view("scroll.rack").offset() <= rig.view("scroll.rack").max_offset(), "scroll in range");
  for (const int uid : order_of(e.preset())) check(rig.has(module_id(uid)), "a card for each");
}

// The edit queue fills when the audio side stops: nothing may be lost.
void fill_queue(Rig& rig) {
  PointEditor& eq = rig.graph("module.1.graph");
  const Point dot = eq.position(2);
  rig.now += 1.0;
  rig.down(dot);
  for (int i = 0; i < 3000; ++i) rig.drag({dot.x + (i % 90), dot.y + (i % 40)});
  rig.up({dot.x + 7, dot.y + 3});
}

void test_queue_overflow() {
  Rig rig(5);
  fill_queue(rig);
  PointEditor& eq = rig.graph("module.1.graph");
  for (int i = 0; i < 900; ++i) rig.wheel_apart(eq.position(5), i % 3 ? 1 : -1);
  rig.click_on("module.1.on");
  PointEditor& env = rig.graph("env.1.graph");
  rig.click({env.bounds().x + 100, env.bounds().y + 20}, MouseButton::Right);
  check(rig.in_step(), "both sides equal after the queue overflowed");

  // Changes of the signal path while the queue is full: none may be dropped or reordered.
  Rig layout(5);
  Editor& e = layout.e();
  fill_queue(layout);
  layout.open("insert.0");
  check(layout.choose("Delay"), "add while full");
  const int delay = order_of(e.preset()).front();
  layout.turn(module_id(delay, "p1"), 40);
  layout.open(module_id(delay, "menu"));
  const int twin = next_uid(e.preset().rack);
  check(layout.choose("Duplicate"), "duplicate while full");
  layout.turn(module_id(twin, "p1"), -25);
  layout.turn(module_id(delay, "p1"), 11);
  layout.open(module_id(twin, "menu"));
  check(layout.choose("Remove"), "remove while full");
  layout.open("insert.3");
  check(layout.choose("Phaser"), "the number is used again");
  layout.turn(module_id(twin, "p1"), 60);
  layout.click_on(module_id(twin, "on"));
  layout.open(module_id(kMain, "menu"));
  check(layout.choose("Move down"), "move while full");
  EnvLinks links;
  links.routes[links.count++] = make_route(2, target_key(delay, 0), LinkMode::Up, 0.4f);
  e.send(Edit::of_links(2, links));
  e.send(Edit::of_links(2, EnvLinks{}));
  e.send(Edit::of_links(2, links));
  e.send(Edit::init_rack());
  layout.wait(0.1);
  PointEditor& main = layout.graph("module.1.graph");
  const Axes a = static_cast<EqEditor&>(main).axes();
  layout.click({a.fx(500), a.fy(-12)}, MouseButton::Right);
  layout.open("insert.1");
  check(layout.choose("Flanger"), "add after reset");
  check(layout.in_step(), "layout changes survive a full queue");
  check_patch(layout.audio, "after the overflow");

  // A host parameter of a module that only just became the first of its type, while the queue is
  // full: the synth must not give the value to the module that used to be first.
  Rig bound(5);
  Editor& b = bound.e();
  fill_queue(bound);
  bound.open(module_id(kSpaceUid, "menu"));
  const int second = next_uid(b.preset().rack);
  check(bound.choose("Duplicate"), "a second space");
  bound.open(module_id(second, "menu"));
  check(bound.choose("Move up"), "now first");
  const float old_amount = module_of(b.preset(), kSpaceUid).p[kSpaceAmount];
  bound.turn(module_id(second, "p0"), 45);
  const float new_amount = module_of(b.preset(), second).p[kSpaceAmount];
  check(new_amount != old_amount, "turned");
  check(bound.in_step(), "a bound knob after layout changes in a full queue");
  check(module_of(bound.audio, kSpaceUid).p[kSpaceAmount] == old_amount &&
            module_of(bound.audio, second).p[kSpaceAmount] == new_amount &&
            module_of(b.preset(), second).p[kSpaceAmount] == new_amount,
        "each space keeps its own amount");
  // Once everything has arrived it is a host parameter again.
  const std::size_t calls = bound.host.size();
  bound.turn(module_id(second, "p0"), -20);
  check(bound.host.size() > calls && bound.host.back().first == kParamSpaceAmount && bound.in_step(),
        "host parameter again afterwards");
}

// Layout edits arriving in any grouping leave both sides equal, and the synth's chain equal to
// one loaded afresh.
Edit random_edit(const Patch& p, std::mt19937& rng) {
  auto unit = [&] { return static_cast<float>(rng() % 10001) / 10000.0f; };
  const int uid = p.rack.count ? p.rack.modules[rng() % p.rack.count].uid : 0;
  const ModuleData* m = find_module(p.rack, uid);
  switch (rng() % 11) {
    case 0:
    case 1: {
      // The next free number: that of a removed module comes back.
      const auto type = static_cast<ModuleType>(rng() % kModuleTypes);
      return Edit::insert(make_module(type, next_uid(p.rack), rng() % 2), rng() % (p.rack.count + 1));
    }
    case 2:
      if (p.rack.count && rng() % 2) return Edit::remove(p.rack.modules[rng() % p.rack.count].uid);
      return Edit::remove(next_uid(p.rack) - 1);
    case 3: return Edit::move(uid, rng() % std::max(1, p.rack.count));
    case 4: return Edit::module_on(uid, rng() % 2);
    case 5:
    case 6: {
      // Often the newest module.
      const int who = rng() % 2 ? next_uid(p.rack) - 1 : uid;
      const ModuleData* w = find_module(p.rack, who);
      if (w && w->type == ModuleType::Eq) {
        BandData b = new_band(20.0f * std::pow(1000.0f, unit()), -20.0f + 40.0f * unit());
        b.type = kBandTypes[rng() % 9].id;
        b.enabled = rng() % 4;
        return Edit::of_band(who, rng() % kEqBands, b);
      }
      if (w && w->type == ModuleType::Shaper) {
        ShaperData s = w->shaper;
        if (rng() % 2) insert_shaper_point(s, unit(), unit());
        else move_shaper_point(s, rng() % kMaxShaperPoints, unit(), unit());
        return Edit::of_curve(who, s);
      }
      if (w && module_info(w->type).params) {
        const int i = rng() % module_info(w->type).params;
        const ParamInfo& info = module_info(w->type).param[i];
        return Edit::param(who, i, info.min + unit() * (info.max - info.min));
      }
      return Edit::module_on(who, rng() % 2);
    }
    case 7:
    case 8: {
      const int env = rng() % kModSources;
      EnvLinks links = read_links(p, env);
      if (m && links.count < kLinksPerEnvelope && rng() % 3) {
        const int param = m->type == ModuleType::Eq ? rng() % 15 : rng() % std::max(1, module_info(m->type).params);
        links.routes[links.count++] = make_route(env, target_key(uid, param), static_cast<LinkMode>(rng() % 3), unit() * 0.5f);
      } else if (links.count) {
        --links.count;
      }
      return Edit::of_links(env, links);
    }
    case 9: return rng() % 8 ? Edit::module_on(uid, true) : Edit::init_rack();
    default: {
      const int id = rng() % kModSources;
      EnvShape env = read_env(p, id);
      env.enabled = rng() % 2;
      move_env_point(env, rng() % std::max(1, env.points), unit(), unit());
      return Edit::of_env(id, env);
    }
  }
}

void test_chain_follows_edits() {
  // A removed module's number goes to a module of another kind before the audio side has run:
  // the chain must not confuse the two.
  for (int was = 0; was < kModuleTypes; ++was)
    for (int is = 0; is < kModuleTypes; ++is) {
      Rig rig(0);
      Patch p = factory_patch(0);
      p.route_count = 0;
      p.rack = Rack{};
      insert_module(p.rack, make_module(static_cast<ModuleType>(was), 1), 0);
      rig.state_load(p);
      rig.sound(600);
      const ModuleData next = make_module(static_cast<ModuleType>(is), 1);
      rig.apply(Edit::remove(1));
      rig.apply(Edit::insert(next, 0));
      rig.apply(Edit::module_on(1, true));
      if (next.type == ModuleType::Eq) rig.apply(Edit::of_band(1, 0, new_band(500, 12)));
      if (next.type == ModuleType::Shaper) rig.apply(Edit::of_curve(1, next.shaper));
      if (module_info(next.type).params) rig.apply(Edit::param(1, 0, module_info(next.type).param[0].max));
      EnvLinks links;
      links.routes[links.count++] = make_route(0, target_key(1, 0), LinkMode::Up, 0.2f);
      rig.apply(Edit::of_links(0, links));
      rig.sound(600);
      check_patch(rig.audio, "after reusing a number");
    }

  std::mt19937 rng(77);
  auto chain = std::make_unique<rack::Chain>();
  auto fresh = std::make_unique<rack::Chain>();
  int compared = 0, wrong = 0;
  for (int round = 0; round < 150; ++round) {
    Patch p = factory_patch(rng() % kPresetCount);
    chain->load(p);
    float env[kModSources];
    for (float& v : env) v = (rng() % 101) / 100.0f;
    double phase = 0;
    auto run = [&](rack::Chain& c, int samples, std::vector<double>* out) {
      for (int i = 0; i < samples; ++i) {
        if (i % 16 == 0) {
          c.take_control_request();
          c.control(p, env);
        }
        double l = 0, r = 0;
        c.process(0.3 * std::sin(phase += 0.05), l, r);
        if (out) {
          out->push_back(l);
          out->push_back(r);
        }
        if (!std::isfinite(l) || !std::isfinite(r)) ++wrong;
      }
    };
    for (int step = 0; step < 60; ++step) {
      const Edit e = random_edit(p, rng);
      apply_edit(p, e);
      chain->apply(p, e);
      if (rng() % 3 == 0) run(*chain, 1 + rng() % 300, nullptr);
    }
    check_patch(p, "random edits, round " + std::to_string(round));
    // Once the fades are over, silenced and fed the same, it sounds like a chain loaded afresh.
    run(*chain, 2000, nullptr);
    fresh->load(p);
    chain->reset();
    fresh->reset();
    std::vector<double> a, b;
    // The control period first, so that modulated filters are where they belong.
    // (A modulated filter nears its setting by a third every control period.)
    run(*chain, 4000, nullptr);
    run(*fresh, 4000, nullptr);
    chain->reset();
    fresh->reset();
    phase = 0;
    run(*chain, 1500, &a);
    phase = 0;
    run(*fresh, 1500, &b);
    double worst = 0, peak = 1e-9;
    for (std::size_t i = 0; i < a.size(); ++i) {
      worst = std::max(worst, std::fabs(a[i] - b[i]));
      peak = std::max(peak, std::fabs(b[i]));
    }
    ++compared;
    // A modulated filter is still closing the last millionths on some random paths.
    check(worst <= 5e-6 * peak + 1e-9, "the chain after edits sounds like a fresh one, round " + std::to_string(round) +
                                           " (differs by " + std::to_string(worst / peak) + ")");
  }
  check(compared == 150 && wrong == 0, "finite output throughout");
}

std::vector<unsigned char> pixels(cairo_surface_t* s) {
  cairo_surface_flush(s);
  const unsigned char* p = cairo_image_surface_get_data(s);
  return {p, p + static_cast<std::size_t>(cairo_image_surface_get_stride(s)) * cairo_image_surface_get_height(s)};
}

// Ghost points, the white line, the rings and the LEVEL knobs follow the envelopes while a note
// is held.
void test_modulation_display() {
  // A preset with an EQ band that moves.
  int preset = -1, uid = -1;
  for (int i = 0; i < kPresetCount && preset < 0; ++i) {
    const Patch p = factory_patch(i);
    for (int m = 0; m < p.rack.count && preset < 0; ++m)
      for (int n = 0; n < kEqBands; ++n)
        if (preset < 0 && p.rack.modules[m].enabled && band_moves(p, p.rack.modules[m].uid, n)) {
          preset = i;
          uid = p.rack.modules[m].uid;
        }
  }
  check(preset >= 0, "a factory preset modulates an EQ");
  Rig rig(preset);
  Editor& e = rig.e();
  auto& g = static_cast<EqEditor&>(rig.graph(module_id(uid, "graph")));
  for (int i = 0; i < kModSources; ++i) rig.live.env_value[i] = 0.75f;
  check(g.ghosts().empty(), "no ghosts without a held note");
  const auto skin = bake_skin(ThemeSpec{}, 100);
  cairo_surface_t* s = cairo_image_surface_create(CAIRO_FORMAT_RGB24, kWidth, kHeight);
  {
    CairoRenderer r(s, 1.0);
    e.draw(r, *skin);
    const auto quiet = pixels(s);
    const uint64_t still = e.live_signature();

    rig.live.note_held = true;
    const auto ghosts = g.ghosts();
    check(!ghosts.empty() && e.live_signature() != still, "ghosts while a note is held");
    float env[kModSources];
    for (int i = 0; i < kModSources; ++i) env[i] = e.preset().env[i].enabled ? 0.75f : 0.0f;
    const Axes a = g.axes();
    for (const auto& ghost : ghosts) {
      const BandData want = band_under_modulation(e.preset(), uid, ghost.band, env);
      check(ghost.now.freq == want.freq && ghost.now.gain_db == want.gain_db && ghost.now.q == want.q, "ghost value");
      check(std::fabs(ghost.at.x - a.fx(std::clamp<double>(want.freq, 20, 20000))) < 1e-9, "ghost position");
    }
    e.draw(r, *skin);
    const auto moving = pixels(s);
    check(moving != quiet, "modulation is drawn");
    const uint64_t first = e.live_signature();
    for (int i = 0; i < kModSources; ++i) rig.live.env_value[i] = 0.2f;
    check(e.live_signature() != first, "new envelope values change the picture");
    e.draw(r, *skin);
    check(pixels(s) != moving, "and it animates");

    // The points themselves stay where the preset has them, and are still what the mouse grabs.
    const Point own = g.position(g.ghosts()[0].band);
    check(g.pick(own.x, own.y) >= 0, "the real point is picked");

    // A switched-off module or envelope shows nothing.
    Patch p = e.preset();
    find_module(p.rack, uid)->enabled = false;
    e.set_patch(p);
    check(g.ghosts().empty(), "no ghosts on a bypassed EQ");
    find_module(p.rack, uid)->enabled = true;
    for (auto& env_data : p.env) env_data.enabled = false;
    e.set_patch(p);
    check(g.ghosts().empty(), "no ghosts with the envelopes off");
    e.set_patch(factory_patch(preset));
    rig.live.note_held = false;
    check(g.ghosts().empty() && e.live_signature() == still, "gone on release");
    e.draw(r, *skin);
    check(pixels(s) == quiet, "the picture returns to what it was");

    // A knob an envelope moves: a ring that follows it.
    Patch k = factory_patch(preset);
    k.env[2].enabled = true;
    EnvLinks links;
    links.routes[links.count++] = make_route(2, target_key(kFlangerUid, 0), LinkMode::Up, 0.2f);
    write_links(k, 2, links);
    rig.state_load(k);
    auto* knob = static_cast<Knob*>(&rig.reveal("module.4.p0"));
    auto* other = static_cast<Knob*>(&rig.peek("module.4.p1"));
    double at = -1;
    for (int i = 0; i < kModSources; ++i) rig.live.env_value[i] = 0.5f;
    rig.live.note_held = false;
    check(static_cast<bool>(knob->modulated) && !knob->modulated(&at), "no knob ring without a held note");
    e.draw(r, *skin);
    const auto resting = pixels(s);
    rig.live.note_held = true;
    const double want = (module_of(e.preset(), kFlangerUid).p[0] + 0.5 * 0.2 * 100.0) / 100.0;
    check(knob->modulated(&at) && std::fabs(at - want) < 1e-6, "the ring is where the envelope has the setting");
    check(!other->modulated(&at), "no ring on an unlinked knob");
    e.draw(r, *skin);
    check(pixels(s) != resting, "the ring is drawn");
    const uint64_t half = e.live_signature();
    rig.live.env_value[2] = 0.9f;
    check(e.live_signature() != half, "the knob ring animates");
    Patch off = e.preset();
    find_module(off.rack, kFlangerUid)->enabled = false;
    e.set_patch(off);
    check(!knob->modulated(&at), "no ring on a bypassed module");
    find_module(off.rack, kFlangerUid)->enabled = true;
    off.env[2].enabled = false;
    e.set_patch(off);
    check(!knob->modulated(&at), "no ring with its envelope off");
    // Settings that cannot be modulated never show one.
    check(!static_cast<Knob*>(&rig.peek("module.5.p0"))->modulated, "no ring on a plain setting");
  }
  cairo_surface_destroy(s);

  // LEVEL knobs.
  Rig osc(0, Page::Oscillators);
  auto* level = static_cast<Knob*>(osc.e().find("osc1.level"));
  check(level && static_cast<bool>(level->modulated), "level knob");
  double now = -1;
  osc.live.osc_env_gain[1] = 0.5f;
  check(!level->modulated(&now), "no ring without a held note");
  osc.live.note_held = true;
  const bool on = osc.e().preset().osc[1].enabled && osc.e().preset().env[1].enabled;
  check(on, "test oscillator has its envelope on");
  check(level->modulated(&now) && std::fabs(now - 0.5 * osc.e().preset().osc[1].level) < 1e-6, "ring at level x envelope");
  const uint64_t half = osc.e().live_signature();
  osc.live.osc_env_gain[1] = 0.9f;
  check(osc.e().live_signature() != half, "ring animates");
  Patch p = osc.e().preset();
  p.env[1].enabled = false;
  osc.e().set_patch(p);
  check(!level->modulated(&now), "no ring with the envelope off");
}

// A very narrow fan of peaks still draws every tip at its real height: the curve cannot fall
// between samples and cut a resonance short.
void test_eq_curve_peaks() {
  Rig rig(5);
  Editor& e = rig.e();
  PointEditor& eq = rig.graph("module.1.graph");
  for (int i = 0; i < kEqBands; ++i) {
    BandData b = band_of(e.preset(), kMain, i);
    b.enabled = i == 2;
    if (i == 2) {
      b.type = 6;
      b.freq = 1000.0f;
      b.gain_db = 36.0f;
      b.q = 8.0f;  // the narrowest bell Q the fan uses
      b.spread = 0.12f;
      b.peaks = 7;
      b.spread_mode = 2;
      b.spread_dir = 2;
    }
    e.send(Edit::of_band(kMain, i, b));
  }
  rig.wait(0.1);
  EqEditor& editor = dynamic_cast<EqEditor&>(eq);
  const double expected = editor.axes().fy(36.0);
  double highest = 1e9;
  int tips = 0;
  for (const Point& p : editor.response_curve()) {
    highest = std::min(highest, p.y);
    if (std::fabs(p.y - expected) < 0.05) ++tips;
  }
  check(std::fabs(highest - expected) < 0.05, "a narrow peak is not drawn lower than it is");
  check(tips >= 7, "every peak has a point at its true height");
}

// MULTI PEAK: its panel shows only for the picked band, and sets the count, spread and direction.
void test_multi_peak() {
  Rig rig(5);
  Editor& e = rig.e();
  PointEditor& eq = rig.graph("module.1.graph");
  auto band = [&] { return band_of(e.preset(), kMain, 2); };
  rig.click(eq.position(2), MouseButton::Right);
  check(rig.choose("MULTI PEAK") && band().type == 6, "MULTI PEAK can be chosen");
  rig.wait(0.1);
  check(!rig.has("module.1.multi_peak") || rig.peek("module.1.multi_peak").visible, "its panel is shown");
  check(band().peaks == 3 && band().spread_mode == 2 && band().spread_dir == 2, "it starts at three, linear, centred");
  rig.click(eq.position(2), MouseButton::Right);
  rig.wait(0.3);
  bool five = false;
  for (const std::string& label : rig.menu_labels()) five = five || label == "FIVE PEAKS";
  check(!five, "the old five-peak option is gone");
  e.escape();
  rig.wait(0.2);

  auto* count = dynamic_cast<Button*>(&rig.peek("module.1.multi_peak.count.up"));
  check(count && count->action, "the peak count has a + button");
  const int peaks = band().peaks;
  rig.click_on("module.1.multi_peak.count.up");
  check(band().peaks == peaks + 1, "the + button adds a peak");
  rig.click_on("module.1.multi_peak.count.down");
  check(band().peaks == peaks, "the - button takes it away");

  auto* mode = dynamic_cast<Button*>(&rig.peek("module.1.multi_peak.mode"));
  check(mode && mode->label && mode->label() == "LINEAR", "the mode button names the current spread");
  rig.click_on("module.1.multi_peak.mode");
  check(band().spread_mode == 0 && mode->label() == "EXPONENTIAL", "the mode cycles to exponential");
  rig.click_on("module.1.multi_peak.mode");
  check(band().spread_mode == 1 && mode->label() == "LOGARITHMIC", "then logarithmic");
  rig.click_on("module.1.multi_peak.mode");
  check(band().spread_mode == 2 && mode->label() == "LINEAR", "and back to linear");

  auto* direction = dynamic_cast<Button*>(&rig.peek("module.1.multi_peak.direction"));
  check(direction && direction->label && direction->label() == "CENTERED", "the direction starts centred");
  rig.click_on("module.1.multi_peak.direction");
  check(band().spread_dir == 0 && direction->label() == "UP", "the direction cycles up");
  rig.click_on("module.1.multi_peak.direction");
  check(band().spread_dir == 1 && direction->label() == "DOWN", "then down");
  rig.click_on("module.1.multi_peak.direction");
  check(band().spread_dir == 2 && direction->label() == "CENTERED", "and back to centred");

  // The plot follows the panel on its own: no drag or new position needed.
  {
    BandData loud = band();
    loud.gain_db = 36.0f;
    e.send(Edit::of_band(kMain, 2, loud));
  }
  // Five peaks: below that every spread mode places them the same way.
  rig.click_on("module.1.multi_peak.count.up");
  rig.click_on("module.1.multi_peak.count.up");
  const Rect graph = eq.bounds();
  const Rect area{graph.x + 20, graph.y + 20, graph.w - 40, graph.h * 0.5};
  const int ax = static_cast<int>(area.x), ay = static_cast<int>(area.y);
  const int aw = static_cast<int>(area.w), ah = static_cast<int>(area.h);
  const auto picture = [&] {
    const Size size = e.window();
    auto skin = bake_skin(ThemeSpec{}, 100, size);
    auto* surface = cairo_image_surface_create(CAIRO_FORMAT_RGB24, size.w, size.h);
    {
      CairoRenderer renderer(surface, 1.0);
      e.draw(renderer, *skin);
    }
    const std::vector<unsigned char> px = pixels(surface);
    const int stride = cairo_image_surface_get_stride(surface);
    cairo_surface_destroy(surface);
    uint64_t h = 1469598103934665603ull;
    for (int y = ay; y < ay + ah; ++y)
      for (int x = ax; x < ax + aw; ++x) {
        h = (h ^ px[static_cast<std::size_t>(y) * stride + x * 4 + 0]) * 1099511628211ull;
        h = (h ^ px[static_cast<std::size_t>(y) * stride + x * 4 + 1]) * 1099511628211ull;
        h = (h ^ px[static_cast<std::size_t>(y) * stride + x * 4 + 2]) * 1099511628211ull;
      }
    return h;
  };
  const uint64_t linear_picture = picture();
  rig.click_on("module.1.multi_peak.mode");
  const uint64_t exponential_picture = picture();
  check(exponential_picture != linear_picture, "the plot redraws for exponential spread");
  rig.click_on("module.1.multi_peak.mode");
  const uint64_t logarithmic_picture = picture();
  check(logarithmic_picture != exponential_picture, "the plot redraws for logarithmic spread");
  rig.click_on("module.1.multi_peak.mode");
  rig.click_on("module.1.multi_peak.direction");
  const uint64_t up_picture = picture();
  check(up_picture != linear_picture, "the plot redraws when the direction changes");
  rig.click_on("module.1.multi_peak.direction");
  const uint64_t down_picture = picture();
  check(down_picture != up_picture, "the plot redraws for the other direction");
  rig.click_on("module.1.multi_peak.direction");
  rig.click_on("module.1.multi_peak.count.up");
  const uint64_t more_picture = picture();
  check(more_picture != linear_picture, "the plot redraws when the peak count changes");
  rig.click_on("module.1.multi_peak.count.down");
  {
    BandData back = band();
    back.peaks = 3;
    e.send(Edit::of_band(kMain, 2, back));
  }

  rig.click(eq.position(3));
  rig.wait(0.1);
  check(!rig.peek("module.1.multi_peak").visible, "another band hides the panel");
  rig.click(eq.position(2));
  rig.wait(0.1);
  check(rig.peek("module.1.multi_peak").visible, "picking the multi peak band shows it again");
  check(rig.in_step(), "the settings reach the synth");
}

// The link inspector: right click on a knob something moves, edit its range, and the ways out.
void test_link_inspector() {
  Rig rig(0);
  Editor& e = rig.e();
  constexpr int kSource = kOscEnvs + 2;
  Patch k = factory_patch(0);
  k.env[kSource].enabled = true;
  EnvLinks links;
  const int target = target_key(kFlangerUid, 0);
  links.routes[links.count++] = make_route(kSource, target, LinkMode::Up, 0.2f);
  write_links(k, kSource, links);
  rig.state_load(k);
  auto route = [&] { return read_links(e.preset(), kSource).routes[0]; };
  auto centre_of = [&](const char* id) {
    const Rect r = rig.reveal(id).bounds();
    return Point{r.x + r.w / 2, r.y + r.h / 2};
  };
  const Point linked = centre_of("module.4.p0"), plain = centre_of("module.4.p1");

  // A knob nothing moves has no inspector.
  rig.click(plain, MouseButton::Right);
  check(!e.inspector(), "a right click on a plain knob opens nothing");

  rig.click(linked, MouseButton::Right);
  LinkInspector* in = e.inspector();
  check(in && in->lane_count() == 1 && in->macro() == -1, "a right click on a linked knob opens its inspector");
  if (!in) return;
  rig.wait(0.3);
  check(in->bounds().x >= 0 && in->bounds().x + in->bounds().w <= 1200 && in->progress() == 1.0, "it opens in the window");
  check(route().amount == 0.2f && route().lo == 0.0f, "opening changes nothing");
  check(e.wants_escape(), "Esc is wanted");
  // Live-only frames must repaint the entire inspector, even where other moving widgets cross it.
  const auto skin = bake_skin(ThemeSpec{}, 125);
  auto* kept = cairo_image_surface_create(CAIRO_FORMAT_RGB24, kWidth * 5 / 4, kHeight * 5 / 4);
  auto* fresh = cairo_image_surface_create(CAIRO_FORMAT_RGB24, kWidth * 5 / 4, kHeight * 5 / 4);
  {
    CairoRenderer partial(kept, 1.25), full(fresh, 1.25);
    e.draw(partial, *skin);
    const auto static_frame = e.signature(), idle_frame = e.live_signature();
    rig.wait(0.15);
    check(e.live_signature() == idle_frame, "an idle inspector does not request scope frames");
    for (float value : {0.1f, 0.9f}) {
      rig.live.note_held = true;
      rig.live.env_value[kSource] = value;
      rig.wait(0.05);
      check(e.signature() == static_frame && e.live_signature() != idle_frame, "inspector motion requests a live repaint");
      e.draw(partial, *skin, true);
      e.draw(full, *skin);
      check(pixels(kept) == pixels(fresh), "a partial repaint matches a full frame with the inspector open");
    }
  }
  cairo_surface_destroy(kept);
  cairo_surface_destroy(fresh);
  // Dragging the maximum end of the track.
  const Rect track = in->zone_rect(0, LinkInspector::Zone::Track);
  rig.now += 1.0;
  const float amount = route().amount;
  const double start_x = in->track_end_x(0, false);
  const Point end{in->track_end_x(0, true), track.y + track.h / 2};
  rig.down(end);
  check(route().amount == amount, "grabbing the visible handle doesn't change its value");
  rig.drag({end.x - 24, end.y});
  check(std::abs(in->track_end_x(0, true) - (end.x - 24)) < 0.01, "the held end follows the pointer");
  check(std::abs(in->track_end_x(0, false) - start_x) < 0.01, "the other end stays in place");
  rig.up({end.x - 24, end.y});
  check(std::abs(in->track_end_x(0, true) - (end.x - 24)) < 0.01, "the end doesn't jump on release");
  check(route().amount != amount, "dragging the track changes the range");
  check(route().source == kSource && route().target == target, "it is still the same route");
  check(read_links(e.preset(), kSource).count == 1, "still one link");
  check(e.inspector() == in, "the inspector stays open while it is used");

  // Typed values: MAX in the setting's own units (the flanger's rate is in %).
  const Rect box = in->zone_rect(0, LinkInspector::Zone::MaxBox);
  const Point at{box.x + box.w / 2, box.y + box.h / 2};
  rig.double_click(at);
  check(in->editing() && e.wants_text(), "a double click on a box starts typing");
  for (const char c : std::string("10")) {
    KeyEvent key;
    key.key = Key::Char;
    key.ch = static_cast<char32_t>(c);
    check(e.key(key), "the digits go to the box");
  }
  KeyEvent enter;
  enter.key = Key::Enter;
  e.key(enter);
  check(!in->editing(), "Enter ends it");
  const double want = 10.0 / destination_of(e.preset(), target).info->mod_scale;
  check(std::fabs(route_max(route()) - want) < 1e-4, "the typed maximum is the route's maximum");

  // Esc while typing only drops the text.
  rig.double_click(at);
  KeyEvent nine;
  nine.key = Key::Char;
  nine.ch = '9';
  e.key(nine);
  check(e.escape() && e.inspector() && !in->editing(), "Esc first drops what is being typed");

  // The curve.
  const Rect curve = in->zone_rect(0, LinkInspector::Zone::Curve);
  rig.now += 1.0;
  rig.down({curve.x + curve.w - 8, curve.y + 16});
  rig.up({curve.x + curve.w - 8, curve.y + 16});
  check(route().curve > 0.5f, "the curve slider bends the route");

  // Wheel over a box nudges it.
  const float before_max = route_max(route());
  rig.wheel_apart(at, 2);
  check(route_max(route()) > before_max, "the wheel nudges a value");

  // SWAP turns the route round.
  const Rect swap = in->zone_rect(0, LinkInspector::Zone::Invert);
  const float lo = route_min(route()), hi = route_max(route());
  rig.click({swap.x + 4, swap.y + 4});
  check(std::fabs(route_min(route()) - hi) < 1e-5 && std::fabs(route_max(route()) - lo) < 1e-5, "SWAP swaps the ends");

  // Closing: the X, Esc, a click outside.
  const Rect close = in->zone_rect(0, LinkInspector::Zone::Close);
  rig.click({close.x + 4, close.y + 4});
  rig.wait(0.1);
  check(!e.inspector(), "the X closes it");
  rig.click(linked, MouseButton::Right);
  check(e.inspector() != nullptr, "it opens again");
  check(e.escape() && !e.inspector(), "Esc closes it");
  rig.click(linked, MouseButton::Right);
  const Patch inside = e.preset();
  rig.click({1190, 790});
  check(!e.inspector() && write_patch(e.preset()) == write_patch(inside), "a click outside closes it and does nothing else");
  rig.click(linked, MouseButton::Right);
  rig.click({1190, 790}, MouseButton::Right);
  check(!e.inspector(), "a right click outside closes it too");

  // The pin keeps it open through clicks elsewhere.
  rig.click(linked, MouseButton::Right);
  in = e.inspector();
  if (!in) return;
  const Rect pin = in->zone_rect(0, LinkInspector::Zone::Pin);
  rig.click({pin.x + 4, pin.y + 4});
  check(in->pinned(), "the pin holds the inspector open");
  rig.click({1190, 790});
  check(e.inspector() == in && in->pinned(), "a click outside leaves a pinned inspector open");
  rig.click({pin.x + 4, pin.y + 4});
  check(!in->pinned(), "the pin toggles off");
  rig.click({1190, 790});
  check(!e.inspector(), "an unpinned inspector closes on a click outside");
  // Its X still closes it while pinned, as does Esc.
  rig.click(linked, MouseButton::Right);
  in = e.inspector();
  if (!in) return;
  const Rect pin_second = in->zone_rect(0, LinkInspector::Zone::Pin);
  rig.click({pin_second.x + 4, pin_second.y + 4});
  check(in->pinned(), "pinned again");
  const Rect pinned_close = in->zone_rect(0, LinkInspector::Zone::Close);
  rig.click({pinned_close.x + 4, pinned_close.y + 4});
  check(!e.inspector(), "the X closes a pinned inspector");
  rig.click(linked, MouseButton::Right);
  in = e.inspector();
  if (!in) return;
  const Rect pin_again = in->zone_rect(0, LinkInspector::Zone::Pin);
  rig.click({pin_again.x + 4, pin_again.y + 4});
  check(in->pinned() && e.escape() && !e.inspector(), "Esc closes a pinned inspector");

  // DEL takes the link away and closes the empty inspector.
  rig.click(linked, MouseButton::Right);
  in = e.inspector();
  if (!in) return;
  const Rect del = in->zone_rect(0, LinkInspector::Zone::Remove);
  rig.click({del.x + 4, del.y + 4});
  rig.wait(0.1);
  check(read_links(e.preset(), kSource).count == 0 && !e.inspector(), "DEL removes the link and closes");
  check(rig.in_step(), "the edits were heard");
}

// Pinned inspectors can live side by side, are carried by their headers, and only their X
// (or Esc) takes them down.
void test_multiple_link_inspectors() {
  Rig rig(0);
  Editor& e = rig.e();
  constexpr int kSource = kOscEnvs + 2;
  Patch p = factory_patch(0);
  p.env[kSource].enabled = true;
  EnvLinks links;
  links.routes[links.count++] = make_route(kSource, target_key(kFlangerUid, 0), LinkMode::Up, 0.2f);
  links.routes[links.count++] = make_route(kSource, target_key(kFlangerUid, 1), LinkMode::Up, 0.3f);
  write_links(p, kSource, links);
  rig.state_load(p);
  auto centre_of = [&](const char* id) {
    const Rect r = rig.reveal(id).bounds();
    return Point{r.x + r.w / 2, r.y + r.h / 2};
  };
  const Point first = centre_of("module.4.p0"), second = centre_of("module.4.p1");

  rig.click(first, MouseButton::Right);
  LinkInspector* a = e.inspector();
  check(a && a->lane_count() == 1, "the first inspector opens");
  if (!a) return;
  const Rect pin = a->zone_rect(0, LinkInspector::Zone::Pin);
  rig.click({pin.x + 4, pin.y + 4});
  check(a->pinned(), "the first inspector is pinned");

  // Its header carries it.
  const Rect before = a->bounds();
  const Rect header = a->zone_rect(0, LinkInspector::Zone::Header);
  rig.down({header.x + 40, header.y + header.h / 2});
  rig.drag({70, 110});
  rig.up({70, 110});
  check(std::fabs(a->bounds().x - 30) < 0.01 && std::fabs(a->bounds().y - 93) < 0.01,
        "the header drags the inspector");

  // A second inspector opens beside the pinned one.
  rig.click(second, MouseButton::Right);
  LinkInspector* b = e.inspector();
  check(b && b != a && b->lane_count() == 1, "a second inspector opens while the first stays");
  check(!b->pinned(), "the new one starts unpinned");
  rig.click({1190, 790});
  check(e.inspector() == a && a->pinned(), "a click away takes only the unpinned inspector");

  // The X closes the pinned one and leaves the other.
  rig.click(second, MouseButton::Right);
  b = e.inspector();
  if (!b || b == a) return;
  const Rect closed = a->zone_rect(0, LinkInspector::Zone::Close);
  rig.click({closed.x + 4, closed.y + 4});
  rig.wait(0.1);
  check(e.inspector() == b, "the X closes one inspector and keeps the other");
  rig.click({1190, 790});
  check(!e.inspector(), "the remaining one closes on a click away");
  check(rig.in_step(), "the two links were heard");
}

// An EQ band something moves offers its link inspector in the point menu.
void test_eq_link_inspector() {
  Rig rig(0);
  Editor& e = rig.e();
  const auto offers_link = [&] {
    for (const std::string& label : rig.menu_labels())
      if (label == "Edit Modulation Link") return true;
    return false;
  };
  Patch p = factory_patch(0);
  p.route_count = 0;  // start with no links at all
  int band = -1;
  for (int b = 0; b < kEqBands && band < 0; ++b)
    if (module_of(p, kMain).eq.band[b].enabled && band_target(module_of(p, kMain), b) > 0) band = b;
  check(band >= 0, "the test EQ has a modulatable band");
  rig.state_load(p);
  rig.click(rig.graph("module.1.graph").position(band), MouseButton::Right);
  rig.wait(0.3);
  check(!offers_link(), "an unlinked band does not offer a modulation link");
  e.escape();
  rig.wait(0.2);

  constexpr int kSource = kOscEnvs + 2;
  p.env[kSource].enabled = true;
  const int target = band_target(module_of(p, kMain), band);
  check(target > 0, "the test band can be modulated");
  EnvLinks links;
  links.routes[links.count++] = make_route(kSource, target, LinkMode::Up, 0.2f);
  write_links(p, kSource, links);
  rig.state_load(p);
  rig.click(rig.graph("module.1.graph").position(band), MouseButton::Right);
  rig.wait(0.3);
  check(offers_link(), "a linked band offers its modulation link");
  check(rig.choose("Edit Modulation Link"), "the modulation link item is chosen");
  const LinkInspector* in = e.inspector();
  check(in && in->macro() == -1 && in->lane_count() == 1, "it opens the band's link inspector");
  check(read_links(e.preset(), kSource).count == 1 && read_links(e.preset(), kSource).routes[0].target == target,
        "opening the inspector leaves the link alone");
  check(rig.in_step(), "the link was heard");
  check(e.escape() && !e.inspector(), "Esc closes it");
}

// A macro's inspector: depth, manual position, and everything it moves.
void test_macro_inspector() {
  Rig rig(0);
  Editor& e = rig.e();
  const int macro = free_mod_slot(e.preset());
  e.send(Edit::of(EditKind::ModAdd, macro, 1));
  Edit capture = Edit::of(EditKind::MacroCapture, macro);
  for (int i = 0; i < 4; ++i) capture.macro_routes[capture.macro_count++] = {macro, target_key(kFlangerUid, i), 0.1f * (i + 1), 0};
  e.send(capture);
  rig.wait(0.2);
  check(e.preset().route_count > 0, "a macro with four targets");

  rig.click_on("env." + std::to_string(macro) + ".tune");
  LinkInspector* in = e.inspector();
  check(in && in->macro() == macro && in->lane_count() >= 1 && in->lane_count() <= 3,
        "TUNE opens the macro's inspector with its links");
  if (!in) return;
  rig.wait(0.2);
  const Rect depth = in->zone_rect(0, LinkInspector::Zone::Depth);
  rig.now += 1.0;
  rig.down({depth.x + depth.w - 60, depth.y + 11});
  rig.up({depth.x + depth.w - 60, depth.y + 11});
  check(e.preset().macro_tune[macro].depth > 1.5f, "the depth slider sets the depth");
  rig.double_click({depth.x + 90, depth.y + 11});
  check(e.preset().macro_tune[macro].depth == 1.0f, "a double click puts it back to 100%");
  const double end_x = in->track_end_x(0, true);
  e.send(Edit::of(EditKind::MacroTune, macro, 0, -0.5f));
  rig.wait(0.05);
  check(in->track_end_x(0, true) == end_x, "negative macro depth doesn't move or swap the editable handles");
  const Rect position = in->zone_rect(0, LinkInspector::Zone::Position);
  rig.now += 1.0;
  rig.down({position.x + position.w - 40, position.y + 11});
  rig.up({position.x + position.w - 40, position.y + 11});
  check(e.preset().macro_tune[macro].manual && e.preset().macro_tune[macro].position > 0.9f,
        "moving the position holds the macro by hand");
  const Rect manual = in->zone_rect(0, LinkInspector::Zone::Manual);
  rig.click({manual.x + 8, manual.y + 8});
  check(!e.preset().macro_tune[macro].manual, "AUTO hands it back to the notes");
  rig.wheel_apart({in->bounds().x + 30, in->bounds().y + 60 + 112}, -1);
  rig.wheel_apart({in->bounds().x + in->bounds().w - 20, in->bounds().y + in->bounds().h - 30}, -1);
  check(in->lane_count() >= 1, "the list scrolls");
  e.escape();
  check(!e.inspector(), "Esc closes it");
}

// Modulation link mode: choosing a destination, setting it, and the ways out.
void test_linking() {
  Rig rig(5);  // Walrus on Espresso: ENV 3 has no links
  Editor& e = rig.e();
  constexpr int kEnv = kOscEnvs + 2;
  auto links = [&] { return read_links(e.preset(), kEnv); };
  check(links().count == 0 && e.linking() == -1 && !e.wants_escape(), "start");
  // The page is rebuilt on a page switch or resize: look the editor up each time.
  auto eq = [&]() -> PointEditor& { return rig.graph("module.1.graph"); };
  const int band = 3, target = band_target(module_of(e.preset(), kMain), band);
  Point at = eq().position(band);
  const int eq_offset = rig.view("scroll.rack").offset();

  rig.click_on("env.5.link");
  check(e.linking() == kEnv && e.wants_escape() && rig.has("linkbar"), "LINK starts link mode");
  rig.click_on("env.5.link");
  check(e.linking() == -1 && !rig.has("linkbar"), "LINK again cancels");
  rig.click_on("env.5.link");
  check(e.escape() && e.linking() == -1 && !e.escape(), "Esc cancels");
  rig.click_on("env.5.link");
  rig.click_on("linkbar.cancel");
  rig.wait(0.1);
  check(e.linking() == -1 && !rig.has("linkbar") && links().count == 0, "the bar's CANCEL leaves link mode");
  rig.click_on("env.5.link");
  rig.click_on("env.3.link");
  check(e.linking() == kOscEnvs, "another envelope's LINK switches to it");
  {
    // The grip moves the bar; it stays inside the window, and dragging it links nothing.
    const auto before_drag = write_patch(e.preset());
    const Rect start = rig.peek("linkbar").bounds();
    Point grip{start.x + 16, start.y + start.h / 2};
    rig.now += 1.0;
    rig.down(grip);
    rig.drag({grip.x - 100, grip.y + 40});
    rig.up({grip.x - 100, grip.y + 40});
    Rect moved = rig.peek("linkbar").bounds();
    check(moved.x == start.x - 100 && moved.y == start.y + 40, "the grip moves the bar");
    check(e.linking() == kOscEnvs && !e.popover() && write_patch(e.preset()) == before_drag, "dragging the bar edits nothing");

    rig.now += 1.0;
    grip = {moved.x + 16, moved.y + moved.h / 2};
    rig.down(grip);
    rig.drag({5000, 5000});
    rig.up({5000, 5000});
    const Rect far = rig.peek("linkbar").bounds();
    check(far.x + far.w == kWidth && far.y + far.h == kHeight, "dragged past the edge, the bar stops at the corner");

    rig.now += 1.0;
    grip = {far.x + 16, far.y + far.h / 2};
    rig.down(grip);
    rig.drag({grip.x + (start.x - far.x), grip.y + (start.y - far.y)});
    rig.up({grip.x + (start.x - far.x), grip.y + (start.y - far.y)});
    const Rect back = rig.peek("linkbar").bounds();
    check(back.x == start.x && back.y == start.y, "and back to where it was");
  }
  rig.click_on("env.5.link");

  // Only destinations answer; nothing else can be edited meanwhile.
  const auto before = write_patch(e.preset());
  const int hosts = static_cast<int>(rig.host.size());
  const std::vector<int> order = order_of(e.preset());
  // Settings that cannot be linked, switches, menus, add buttons, title bars, envelopes.
  rig.turn("module.5.p0", 40);
  rig.click_on("module.5.on");
  rig.click_on("module.5.menu");
  rig.click_on("insert.4");
  {
    const Point t = rig.title(kSpaceUid);
    rig.now += 1.0;
    rig.down(t);
    rig.drag({t.x, t.y + 300});
    rig.up({t.x, t.y + 300});
    rig.click(t, MouseButton::Right);
  }
  {
    PointEditor& s = rig.graph("module.3.graph");
    rig.click({s.bounds().x + s.bounds().w * 0.5, s.bounds().y + 20}, MouseButton::Right);
  }
  rig.view("scroll.rack").scroll_to(eq_offset);
  rig.click_on("header.ab.b");  // a header button that waits for link mode to end
  check(rig.live.ab_request.load() == -1 && e.linking() == kEnv, "the header's A / B wait while linking");
  rig.down(at, MouseButton::Right);
  rig.up(at, MouseButton::Right);
  rig.double_click(rig.graph("env.3.graph").position(1));
  // In link mode the wheel only scrolls, even over a point.
  rig.view("scroll.rack").scroll_to(eq_offset);
  const Point over = eq().position(band);
  rig.wheel_apart(over, -1);
  check(rig.view("scroll.rack").offset() == eq_offset + 48 && write_patch(e.preset()) == before, "the wheel only scrolls");
  rig.wheel_apart({over.x, over.y - 48}, 1);
  check(rig.view("scroll.rack").offset() == eq_offset, "and back");
  const Point on_envelope = rig.graph("env.3.graph").position(1);
  const int mods_at = rig.view("scroll.mods").offset();
  rig.wheel_apart(on_envelope, -1);
  check(rig.view("scroll.mods").offset() == mods_at + 48 && write_patch(e.preset()) == before, "over an envelope too");
  // The scroll bar works as well.
  {
    ScrollView& v = rig.view("scroll.rack");
    rig.click({v.bounds().x + v.bounds().w - 3, v.bounds().y + v.bounds().h - 2});
    check(v.offset() == v.max_offset() && e.linking() == kEnv, "the scroll bar works while linking");
    v.scroll_to(eq_offset);
    rig.view("scroll.mods").scroll_to(0);
  }
  rig.down({at.x, at.y});
  check(e.popover() != nullptr, "a destination opens the popover");
  rig.up(at);
  if (!e.popover()) return;
  e.popover()->cancel();
  rig.wait(0.1);
  check(write_patch(e.preset()) == before && static_cast<int>(rig.host.size()) == hosts && !e.menu() &&
            order_of(e.preset()) == order,
        "link mode edits nothing else");
  check(e.linking() == kEnv && !e.popover(), "cancel goes back to choosing");

  const auto targets = e.link_targets();
  int valid = 0, invalid = 0;
  for (const LinkTarget& t : targets) (t.valid ? valid : invalid)++;
  check(valid >= 7 && invalid >= 1, "bands 8 and up of the main EQ cannot be linked");

  // Choosing: a preview at once.
  rig.click({at.x + 6, at.y - 4});
  LinkPopover* pop = e.popover();
  check(pop && pop->env() == kEnv && pop->selected() == target, "popover on the band's gain");
  check(links().count == 1 && links().routes[0].target == target && links().routes[0].amount == 0.5f &&
            !links().routes[0].centered,
        "previewed as up, 12 dB");
  rig.wait(0.3);
  check(pop->progress() == 1.0 && e.popover()->bounds().x >= 0, "popover animates in");
  check(pop->range_text().find("to") != std::string::npos, "range text");
  rig.click_on("popover.down");
  check(links().routes[0].amount == -0.5f && !links().routes[0].centered, "down");
  rig.click_on("popover.center");
  check(links().routes[0].amount == 0.5f && links().routes[0].centered == 1, "centered");
  const Rect slider = rig.peek("popover.strength").bounds();
  rig.now += 1.0;
  rig.down({slider.x + slider.w * 0.25, slider.y + 8});
  rig.drag({slider.x + slider.w * 0.75, slider.y + 8});
  rig.up({slider.x + slider.w * 0.75, slider.y + 8});
  check(std::fabs(links().routes[0].amount - 4.0f * 0.5625f) < 1e-5, "strength slider (square law)");
  const float strength = links().routes[0].amount;
  const int offset = rig.view("scroll.rack").offset();
  rig.wheel_apart({slider.x, slider.y}, 2);
  check(links().routes[0].amount > strength, "wheel adjusts strength");
  rig.wheel_apart({1180, 700}, -2);
  check(rig.view("scroll.rack").offset() == offset, "with the popover open the wheel does not scroll");
  check(rig.in_step(), "the preview is heard");

  // Cancel restores exactly.
  rig.click_on("popover.cancel");
  check(!e.popover() && write_patch(e.preset()) == before && e.linking() == kEnv, "Cancel restores");
  rig.click(at);
  rig.click_on("popover.down");
  check(e.escape() && !e.popover() && e.linking() == kEnv && write_patch(e.preset()) == before,
        "first Esc cancels the popover");
  check(e.escape() && e.linking() == -1, "second Esc leaves link mode");
  check(rig.in_step(), "cancel is heard");

  // Parameters: only touched ones stay.
  rig.click_on("env.5.link");
  at = eq().position(band);
  rig.click(at);
  rig.click_on("popover.param1");
  check(links().count == 1 && links().routes[0].target == target + 1, "a parameter only looked at is dropped");
  rig.click_on("popover.down");
  rig.click_on("popover.param2");
  check(links().count == 2, "a parameter that was set stays");
  rig.click_on("popover.param0");
  rig.click_on("popover.up");
  rig.click_on("popover.done");
  check(!e.popover() && e.linking() == -1 && links().count == 2, "Done keeps them and ends link mode");
  check(rig.in_step(), "links reach the synth");

  // Existing links: reopened on the linked parameter, listed in the bar, removable.
  rig.click_on("env.5.link");
  auto* chip = dynamic_cast<Button*>(e.find("linkbar.chip1"));
  check(chip && chip->visible && !e.root().find("linkbar"), "chips");
  rig.click(at);
  check(e.popover()->selected() == target || e.popover()->selected() == target + 1, "opens on a linked parameter");
  rig.click_on("popover.remove");
  check(links().count == 1 && e.linking() == -1, "Remove");
  rig.click_on("env.5.link");
  rig.click_on("linkbar.chip0");
  check(e.popover() != nullptr, "a chip edits its link");
  rig.click_on("popover.remove");
  check(links().count == 0, "removed from the bar");

  // A knob is a destination: one setting, so no parameter tabs.
  rig.click_on("env.5.link");
  const int wet = target_key(kFlangerUid, 0), feedback = target_key(kFlangerUid, 2);
  rig.click(rig.centre("module.4.p0"));
  check(e.popover() && e.popover()->selected() == wet && !rig.has("popover.param0"), "popover on a knob");
  check(links().count == 1 && links().routes[0].target == wet && links().routes[0].amount == 0.25f, "knob preview");
  check(e.popover()->range_text().find("%") != std::string::npos, "its range is in the setting's unit");
  rig.show();
  rig.click_on("popover.down");
  check(links().routes[0].amount == -0.25f, "knob down");
  rig.click_on("popover.done");
  check(e.linking() == -1 && links().count == 1 && rig.in_step(), "a knob link reaches the synth");
  rig.click_on("env.5.link");
  rig.click(rig.centre("module.4.p2"));
  rig.click_on("popover.center");
  rig.click_on("popover.done");
  check(links().count == 2 && find_link(links(), feedback) >= 0, "a second knob");
  rig.click_on("env.5.link");
  rig.click_on("linkbar.chip1");
  check(e.popover() && e.popover()->selected() == feedback && e.popover()->mode() == LinkMode::Center,
        "the chip reopens the knob link");
  rig.click_on("popover.remove");
  check(links().count == 1 && rig.in_step(), "knob link removed");
  e.send(Edit::of_links(kEnv, EnvLinks{}));
  // Every modulatable knob of the rack opens a popover; plain ones do not.
  {
    Rig all(0);
    all.state_load(every_module());
    all.e().send(Edit::of_links(kOscEnvs + 1, EnvLinks{}));
    for (const int uid : order_of(all.e().preset())) {
      const ModuleData& m = module_of(all.e().preset(), uid);
      if (m.type == ModuleType::Eq || m.type == ModuleType::Shaper) continue;
      for (int i = 0; i < module_info(m.type).params; ++i) {
        if (m.type == ModuleType::PitchShift && i >= 3) continue;
        if (m.type == ModuleType::Distortion && i == 1) continue;  // a menu, not a knob
        if (m.type == ModuleType::ChordResonator && (i < 3 || i >= 7)) continue;  // menus, a switch and the mask
        const std::string id = module_id(uid, "p" + std::to_string(i));
        const bool can = module_info(m.type).param[i].mod_scale != 0.0;
        all.e().toggle_linking(1);
        all.wait(0.05);
        const float value = module_of(all.e().preset(), uid).p[i];
        all.click(all.centre(id));
        check((all.e().popover() != nullptr) == can, "linkable: " + id);
        if (can) {
          check(all.e().popover()->selected() == target_key(uid, i), "on its own setting " + id);
          all.click_on("popover.cancel");
        }
        check(module_of(all.e().preset(), uid).p[i] == value, "the knob itself is not turned " + id);
        all.e().toggle_linking(1);
        all.wait(0.05);
        if (all.e().linking() >= 0) all.e().escape();
      }
    }
    check(all.e().preset().route_count == 0 && all.in_step(), "cancelled links leave nothing");
  }

  // A click outside the popover is "done"; page tabs and fold buttons work while linking.
  rig.click_on("env.5.link");
  at = eq().position(band);
  rig.click(at);
  rig.click({200, 780});
  check(!e.popover() && links().count == 1 && e.linking() == -1, "outside click keeps the link");
  rig.click_on("env.5.link");
  rig.click_on("module.1.fold");
  check(e.linking() == kEnv && !rig.has("module.1.graph") && rig.has("linkbar"), "fold while linking");
  rig.click_on("module.1.fold");
  check(e.linking() == kEnv && rig.has("module.1.graph"), "unfold while linking");
  e.set_classic(true);
  e.show_page(Page::Oscillators);
  rig.wait(0.4);
  const auto osc_targets = e.link_targets();
  const auto levels = std::count_if(osc_targets.begin(), osc_targets.end(), [](const LinkTarget& target) {
    return target.params.size() == 1 && target_osc(target.params.front()) >= 0;
  });
  check(e.linking() == kEnv && levels == 3 && rig.has("linkbar"),
        "the classic oscillator page offers the three levels");
  rig.show();
  check(!static_cast<Button&>(rig.peek("linkbar.more")).visible, "no MORE on the oscillator page");
  e.set_classic(false);
  rig.wait(0.4);
  check(e.linking() == kEnv && !e.link_targets().empty(), "back");

  // Four links: a fifth is refused until one goes.
  EnvLinks full;
  for (int i = 0; i < 4; ++i)
    full.routes[full.count++] =
        make_route(kEnv, band_target(module_of(e.preset(), kPostUid), i), LinkMode::Up, 0.2f);
  e.send(Edit::of_links(kEnv, full));
  rig.wait(0.1);
  at = eq().position(band);
  rig.click(at);
  check(e.popover() && e.popover()->full() && links().count == 4, "full");
  const auto held = write_patch(e.preset());
  rig.click_on("popover.down");
  rig.click_on("popover.done");
  rig.wheel_apart(at, 2);
  check(e.popover() && write_patch(e.preset()) == held, "nothing can be added to a full envelope");
  rig.click_on("popover.cancel");
  rig.click(rig.centre("module.4.p0"));
  check(e.popover() && e.popover()->full(), "nor a knob");
  rig.click_on("popover.cancel");
  check(write_patch(e.preset()) == held, "unchanged");
  rig.click_on("linkbar.chip0");
  check(e.popover() && !e.popover()->full(), "a linked destination can still be edited");
  rig.click_on("popover.remove");
  check(links().count == 3, "room again");

  // A switched-off envelope is switched on by Done, not by Cancel.
  EnvShape shape = read_env(e.preset(), kEnv);
  shape.enabled = false;
  e.send(Edit::of_env(kEnv, shape));
  rig.click_on("env.5.link");
  at = eq().position(band);
  rig.click(at);
  rig.click_on("popover.cancel");
  check(!read_env(e.preset(), kEnv).enabled, "Cancel leaves it off");
  rig.click(at);
  rig.click_on("popover.done");
  check(read_env(e.preset(), kEnv).enabled, "Done switches it on");

  // MORE: the destinations of folded modules, which show nothing to click.
  rig.click_on("env.4.link");
  rig.show();
  check(!static_cast<Button&>(rig.peek("linkbar.more")).visible, "no MORE while nothing is folded");
  rig.click_on("module.5.fold");  // the space: nothing of it can be modulated
  rig.show();
  check(!static_cast<Button&>(rig.peek("linkbar.more")).visible, "no MORE for a module without destinations");
  rig.click_on("module.4.fold");
  rig.click_on("module.7.fold");
  rig.show();
  check(static_cast<Button&>(rig.peek("linkbar.more")).visible, "MORE appears");
  rig.click_on("linkbar.more");
  rig.wait(0.3);
  int pre_bands = 0;
  for (int b = 0; b < kEqBands; ++b)
    pre_bands += module_of(e.preset(), 7).eq.band[b].enabled && band_target(module_of(e.preset(), 7), b) >= 0;
  check(e.menu() && static_cast<int>(e.menu()->items().size()) == 3 + pre_bands, "MORE lists the folded modules only");
  {
    const auto labels = rig.menu_labels();
    check(labels.size() > 3 && labels[0] == "FLANGER WET" && labels[1] == "FLANGER TIME" &&
              labels[2] == "FLANGER FEEDBACK" && labels[3] == "PRE BAND 1",
          "in the order of the rack");
    check(e.menu() && e.menu()->items()[3].separator && !e.menu()->items()[1].separator, "grouped by module");
  }
  check(rig.choose("FLANGER WET") && e.popover(), "an effect destination");
  rig.click_on("popover.done");
  check(find_link(read_links(e.preset(), kOscEnvs + 1), wet) >= 0, "linked to the flanger");
  rig.click_on("env.4.link");
  rig.show();
  rig.click_on("linkbar.more");
  rig.wait(0.3);
  check(e.menu() && e.menu()->items()[0].checked && !e.menu()->items()[1].checked, "linked ones are ticked");
  check(rig.choose("PRE BAND 1") && e.popover(), "a pre-clip EQ band");
  rig.click_on("popover.param1");
  rig.click_on("popover.done");
  check(find_link(read_links(e.preset(), kOscEnvs + 1), band_target(module_of(e.preset(), 7), 0) + 1) >= 0 ||
            read_links(e.preset(), kOscEnvs + 1).count == 4,
        "linked to the pre-clip EQ");
  check(rig.in_step(), "menu links reach the synth");
  rig.click_on("module.4.fold");
  rig.click_on("module.5.fold");
  rig.click_on("module.7.fold");

  // A cut has no gain: the popover starts on frequency.
  BandData cut = band_of(e.preset(), kMain, 5);
  cut.type = 0;
  e.send(Edit::of_band(kMain, 5, cut));
  e.send(Edit::of_links(kOscEnvs, EnvLinks{}));
  rig.wait(0.1);
  const int five = band_target(module_of(e.preset(), kMain), 5);
  rig.click_on("env.3.link");
  rig.click(eq().position(5));
  check(e.popover() && e.popover()->selected() == five + 1, "cut: frequency");
  check(!static_cast<Button*>(e.find("popover.param0"))->interactive(), "cut: gain disabled");
  rig.click_on("popover.done");

  // Deleting a band removes its links.
  check(find_link(read_links(e.preset(), kOscEnvs), five + 1) >= 0, "linked");
  rig.now += 1.0;
  rig.double_click(eq().position(5));
  check(!band_of(e.preset(), kMain, 5).enabled && find_link(read_links(e.preset(), kOscEnvs), five + 1) < 0 && rig.in_step(),
        "removing a band removes its links");

  // Settings and a preset change end link mode; a resize keeps it.
  rig.click_on("env.3.link");
  rig.open_settings_drawer();
  check(e.linking() == -1 && e.settings_open(), "settings end link mode");
  rig.click_on("drawer.close");
  rig.wait(0.4);
  rig.click_on("env.3.link");
  rig.click(eq().position(2));
  const auto linked = write_patch(e.preset());
  e.set_size({1300, 900});
  check(e.linking() == kOscEnvs && !e.popover() && write_patch(e.preset()) == linked, "a resize keeps link mode");
  rig.wait(0.1);
  rig.click(rig.graph("module.1.graph").position(2));
  check(e.popover() != nullptr, "popover before preset change");
  rig.drain();
  rig.load(3);
  rig.wait(0.1);
  check(e.linking() == -1 && !e.popover() && write_patch(e.preset()) == write_patch(factory_patch(3)) && rig.in_step(),
        "a preset change ends link mode and keeps the new preset's routes");

  // The overlays stay inside the window at every size, wherever the destinations are scrolled to.
  for (const Size size : kSizes) {
    Rig r(5, Page::Signal, size);
    r.e().toggle_linking(1);
    r.wait(0.1);
    const Rect window{0, 0, static_cast<double>(size.w), static_cast<double>(size.h)};
    check(inside(r.peek("linkbar").bounds(), window), "bar inside " + name_of(size));
    std::vector<Component*> bar;
    collect_all(r.peek("linkbar"), bar);
    for (std::size_t i = 1; i < bar.size(); ++i) {
      check(inside(bar[i]->bounds(), r.peek("linkbar").bounds()), "bar button inside " + name_of(size));
      for (std::size_t j = i + 1; j < bar.size(); ++j)
        check(!overlap(bar[i]->bounds(), bar[j]->bounds()), "bar buttons clear of each other " + name_of(size));
    }
    for (const int offset : {0, 640, 100000}) {
      r.view("scroll.rack").scroll_to(offset);
      r.wait(0.05);
      r.show();
      const auto found = r.e().link_targets();
      check(!found.empty(), "destinations at every scroll position " + name_of(size));
      for (const LinkTarget& t : found) {
        if (!t.valid) continue;
        r.click(t.at);
        check(r.e().popover() && inside(r.e().popover()->bounds(), window), "popover inside " + name_of(size));
        r.e().escape();
        r.wait(0.02);
      }
    }
  }

  // Every modulation envelope has the button; the oscillator envelopes have none.
  Rig buttons(0);
  for (int env = 0; env < kLegacyModSources; ++env) {
    const std::string id = "env." + std::to_string(env) + ".link";
    check(buttons.has(id), "button");
    buttons.click_on(id);
    check(buttons.e().linking() == env, "and it links");
    buttons.click_on(id);
  }
  Rig osc(0, Page::Oscillators);
  check(osc.has("env.1") && !osc.has("env.1.link"), "no button on the classic oscillator panels");
}


void test_oscillator_destinations() {
  Rig rig(5);
  rig.view("scroll.rack").scroll_to(0);
  rig.e().toggle_linking(kOscEnvs + 2);
  const auto targets = rig.e().link_targets();
  auto offered = [&](int target) {
    for (const auto& t : targets)
      if (std::find(t.params.begin(), t.params.end(), target) != t.params.end()) return true;
    return false;
  };
  for (int o = 0; o < 3; ++o) {
    for (int param = OscLevel; param <= OscPhase; ++param)
      check(offered(osc_target(o, param)), "oscillator knob is linkable");
    check(offered(osc_target(o, o == 0 ? OscHighCut : o == 1 ? OscBlend : OscPosition)),
          "oscillator slider is linkable");
  }
  check(!valid_target(rig.e().preset(), osc_target(0, OscPosition)), "invalid oscillator parameter rejected");
}

void test_macro_envelope() {
  Rig rig(0);
  Editor& e = rig.e();
  const int slot = free_mod_slot(e.preset());
  rig.open("mod.add");
  check(rig.choose("Macro envelope"), "add a macro from the modulator menu");
  rig.wait(0.2);
  const std::string id = "env." + std::to_string(slot);
  check(e.preset().macro[slot] && rig.has(id + ".graph"), "macro uses the envelope editor");
  check(rig.has(id + ".play") && !rig.has("env.0.play") && !rig.has("mod.preview"), "only a macro has a play button");
  // The grip moves the card; only the order changes.
  const Point grip = rig.centre((id + ".grip").c_str());
  rig.down(grip);
  rig.drag({grip.x, grip.y - 5000});
  rig.up({grip.x, grip.y - 5000});
  rig.wait(0.2);
  check(mod_slot(e.preset(), 0) == slot && e.preset().macro[slot] && rig.in_step(), "dragging the grip moves the card");
  e.send(Edit::of(EditKind::ModMove, slot, mod_count(e.preset()) - 1));
  rig.wait(0.2);
  e.choice("scroll.mods") = 1 << 20;
  e.relayout();
  rig.wait(0.2);
  const int osc = e.preset().osc_order[0];
  const float level = e.preset().osc[osc].level;
  const float next = level > 0.5f ? 0.25f : 0.75f;
  check(e.preset().macro_mode[slot] == 1 && !e.find(id + ".cancel")->visible, "a macro holds, with no cancel button yet");
  rig.click_on(id + ".record");
  rig.wait(0.2);
  check(e.find(id + ".cancel")->visible, "cancel shows while recording");
  e.send(Edit::of(EditKind::Oscillator, osc, kOscParamLevel, next));
  check(e.preset().osc[osc].level == next, "recording shows the temporary value");
  rig.click_on(id + ".cancel");
  rig.wait(0.2);
  check(!e.find(id + ".cancel")->visible, "cancel goes away afterwards");
  check(e.preset().osc[osc].level == level && e.recording_macro() == -1, "cancel restores the value");
  rig.click_on(id + ".record");
  rig.wait(0.2);
  e.send(Edit::of(EditKind::Oscillator, osc, kOscParamLevel, next));
  rig.click_on(id + ".record");
  rig.wait(0.2);
  check(e.preset().osc[osc].level == level && e.recording_macro() == -1 && rig.in_step(), "end restores the base and commits");
  float values[kModSources] = {};
  const int target = osc_level_target(osc);
  values[slot] = 0.5f;
  check(std::abs(mod_amount(e.preset(), values, target) - (next - level) * 0.5f) < 1e-6f, "macro applies half its delta at midpoint");
  const auto bytes = write_patch(e.preset());
  Patch loaded = factory_patch(0);
  check(read_patch(loaded, bytes.data(), bytes.size()), "macro patch can be read");
  check(loaded.macro[slot] && mod_slot(loaded, mod_count(loaded) - 1) == slot &&
            std::abs(mod_amount(loaded, values, target) - (next - level) * 0.5f) < 1e-6f,
        "macro order, type and delta round-trip");
  // Holding play with no note shows the movement on what the macro is assigned to.
  e.show_page(Page::Signal);
  rig.wait(0.2);
  auto* knob = static_cast<Knob*>(e.find("osc" + std::to_string(osc) + ".level"));
  auto* semi = static_cast<Knob*>(e.find("osc" + std::to_string(osc) + ".knob.1"));
  double at = 0.0;
  check(knob && semi && !knob->modulated(&at), "no hint at rest");
  check(!rig.has(id + ".mode"), "no playback mode button on the card");
  const Point play = rig.centre(id + ".play");
  rig.down(play);
  check(rig.live.macro_preview == slot && !rig.live.note_held, "holding play requests only this macro");
  bool sent_note = false;
  rig.notes->drain([&](const NoteEvent&) { sent_note = true; });
  check(!sent_note, "preview does not send a note from the editor");
  rig.live.env_value[slot] = 0.5f;
  check(knob->modulated(&at) && std::abs(at - (level + (next - level) * 0.5)) < 1e-6, "preview moves the assigned knob");
  check(!semi->modulated(&at), "and no other");
  rig.up(play);
  check(rig.live.macro_preview == -1 && !knob->modulated(&at), "the hint goes when play is let go");
  const float octave = e.preset().osc[osc].octave, up = octave < 1 ? octave + 2 : octave - 2;
  e.record_macro(slot);
  e.send(Edit::of(EditKind::Oscillator, osc, kOscParamOctave, up));
  e.finish_macro(true);
  rig.wait(0.2);
  auto* oct = static_cast<Knob*>(e.find("osc" + std::to_string(osc) + ".knob.0"));
  rig.live.macro_preview = slot;
  rig.live.env_value[slot] = 1.0f;
  check(oct->modulated(&at) && std::abs(at - (up + 3.0) / 6.0) < 1e-6, "a recorded octave arrives where it was set");
  rig.live.macro_preview = -1;
  e.record_macro(slot);
  e.send(Edit::of(EditKind::Oscillator, osc, kOscParamLevel, next));
  e.finish_macro(true);
  rig.wait(0.2);
  const int second = free_mod_slot(e.preset());
  e.send(Edit::of(EditKind::ModAdd, second, 1));
  e.record_macro(second);
  e.send(Edit::of(EditKind::Oscillator, osc, kOscParamLevel, next));
  e.finish_macro(true);
  values[second] = 0.25f;
  check(std::abs(mod_amount(e.preset(), values, target) - (next - level) * 0.75f) < 1e-6f,
        "macro deltas stack on a shared target");
  e.send(Edit::of(EditKind::ModMove, slot, 0));
  check(mod_slot(e.preset(), 0) == slot && rig.in_step(), "reordering keeps the macro identity");
  rig.wait(0.2);
  check(!rig.has(id + ".menu"), "the modulator menu is gone");
  const Rect graph = rig.peek(id + ".graph").bounds();
  for (const char* control : {".playback", ".beats", ".snap", ".meter"})
    check(rig.peek(id + control).bounds().y > graph.y + graph.h, "timing controls sit below the graph");
  const Rect beats = rig.peek(id + ".beats").bounds(), snap = rig.peek(id + ".snap").bounds();
  const Rect meter = rig.peek(id + ".meter").bounds(), trash = rig.peek(id + ".trash").bounds();
  check(beats.w >= 38 && snap.w >= 52 && meter.w >= 48 && rig.peek(id + ".playback").bounds().w >= 46,
        "timing values have room for their text and icons");
  check(meter.x + meter.w + 3 <= trash.x, "timing controls leave room for the delete button");
  rig.open(id + ".playback");
  check(rig.choose("Loop") && e.preset().macro_mode[slot] == 3, "the footer changes macro playback mode");
  rig.open(id + ".trash");
  check(rig.menu_labels() == std::vector<std::string>{"Delete modulator", "Keep it"}, "deleting a modulator asks");
  check(rig.choose("Keep it") && has_mod(e.preset(), slot), "Keep it");
  rig.open(id + ".trash");
  check(rig.choose("Delete modulator"), "trash offers to delete the modulator");
  check(!has_mod(e.preset(), slot) && rig.in_step(), "remove cleans up the macro and its routes");
}

void test_oscillator_controls() {
  Rig rig(5);
  rig.view("scroll.rack").scroll_to(0);
  rig.wait(0.1);
  Editor& e = rig.e();
  const bool was = e.preset().osc[0].enabled;
  rig.click_on("osc0.on");
  check(e.preset().osc[0].enabled != was, "oscillator switch works");
  rig.open("osc0.wave");
  check(rig.choose("SAW"), "the waveform menu lists the shapes");
  rig.wait(0.2);
  check(e.preset().osc[0].wave == 2, "waveform dropdown works");
  rig.turn("osc1.level", 40);
  check(e.preset().osc[1].level > 0.29f, "level knob works");
  rig.click_on("osc2.table.next");
  check(e.preset().osc[2].wave == std::min(11, kPresets[5].osc[2].wave + 1), "table button works");
  const bool synced = e.preset().osc[0].phase_sync, other = e.preset().osc[1].phase_sync;
  rig.open("osc0.settings");
  check(rig.choose(synced ? "Phase: Free" : "Phase: Sync"), "the settings menu offers the phase");
  rig.wait(0.2);
  check(e.preset().osc[0].phase_sync != synced && e.preset().osc[1].phase_sync == other, "phase switch works");
  const int retrigger = e.preset().osc[0].retrigger_mode == 2 ? 1 : 2, others = e.preset().osc[1].retrigger_mode;
  rig.open("osc0.settings");
  check(rig.choose(retrigger == 2 ? "Retrigger: Beat" : "Retrigger: 1"), "the settings menu offers the retrigger");
  rig.wait(0.2);
  check(e.preset().osc[0].retrigger_mode == retrigger && e.preset().osc[1].retrigger_mode == others,
        "retrigger choice works");
  check(rig.in_step(), "oscillator edits reach the synth");
  const auto bytes = write_patch(e.preset());
  Patch loaded = factory_patch(5);
  check(read_patch(loaded, bytes.data(), bytes.size()) && loaded.osc[0].wave == 2 &&
            loaded.osc[1].level == e.preset().osc[1].level && loaded.osc[0].phase_sync == e.preset().osc[0].phase_sync &&
            loaded.osc[0].retrigger_mode == e.preset().osc[0].retrigger_mode,
        "oscillator edits survive saving");
}

// The oscillators' LEVEL knobs take links like any destination.
void test_level_linking() {
  Rig rig(5);
  Editor& e = rig.e();
  rig.view("scroll.rack").scroll_to(0);
  constexpr int kEnv = kOscEnvs + 2;  // ENV 6: no links in this preset
  const int target = osc_level_target(1);
  rig.click_on("env.5.link");
  check(e.linking() == kEnv, "link mode");
  const auto targets = e.link_targets();
  int levels = 0;
  for (const LinkTarget& t : targets)
    if (target_osc(t.params.front()) >= 0) ++levels;
  check(levels == 3, "the three LEVEL knobs are destinations");
  rig.click(rig.centre("osc1.level"));
  check(e.popover() && e.popover()->selected() == target && e.popover()->strength() == 1.0f &&
            e.popover()->range_text() == "level 0 %   to   100 %",
        "a level popover, at full strength");
  rig.wait(0.2);
  rig.click_on("popover.down");
  check(e.popover() && e.popover()->range_text() == "level 100 %   to   0 %", "down turns it over");
  rig.click_on("popover.done");
  check(find_link(read_links(e.preset(), kEnv), target) >= 0 && rig.in_step(), "linked, in the synth too");
  check(destination_name(e.preset(), target) == "OSC A LEVEL", "its name");
  // The oscillator's own envelope link can be removed and made again.
  rig.click_on("env.1.link");
  rig.click(rig.centre("osc1.level"));
  rig.wait(0.2);
  rig.click_on("popover.remove");
  check(find_link(read_links(e.preset(), 1), target) < 0 && rig.in_step(), "the factory level link is removable");

  rig.click(rig.centre("osc1.level"), MouseButton::Right);
  LinkInspector* inspector = e.inspector();
  check(inspector && inspector->lane_count() == 1, "right-click opens the level range inspector");
  if (!inspector) return;
  const Rect track = inspector->zone_rect(0, LinkInspector::Zone::Track);
  const double y = track.y + track.h / 2;
  auto drag_end = [&](bool end, double by) {
    const double x = inspector->track_end_x(0, end);
    rig.now += 1.0;
    rig.down({x, y});
    rig.drag({x + by, y});
    rig.up({x + by, y});
  };
  drag_end(false, -38);
  drag_end(true, 38);
  const RouteData route = read_links(e.preset(), kEnv).routes[0];
  check(route.level_range && std::abs(level_endpoint(route, false) - 0.8) < 0.01 &&
        std::abs(level_endpoint(route, true) - 0.2) < 0.01, "both level handles can leave the legacy edge independently");
  // The combined section: the knob, the delta from every link, and the result.
  const auto idle = inspector->combined();
  check(idle.shown && idle.level && !idle.active, "the combined result is shown, idle");
  rig.live.note_held = true;
  rig.live.env_value[kEnv] = 0.5f;
  const auto hot = inspector->combined();
  const double base = e.preset().osc[1].level;
  check(hot.shown && hot.active && std::fabs(hot.base_pct - base) < 1e-6, "the input is the knob's level");
  check(std::fabs(hot.result_pct - base * 0.5) < 1e-6, "the result multiplies every level link");
  check(std::fabs(hot.delta_pct - (hot.result_pct - hot.base_pct)) < 1e-6, "the delta is result minus input");
  check(!hot.input_native.empty() && !hot.result_native.empty() && hot.delta_native[0] == '-',
        "level values read as percentages");
  rig.live.note_held = false;
  const auto bytes = write_patch(e.preset());
  Patch loaded = factory_patch(5);
  check(read_patch(loaded, bytes.data(), bytes.size()) && read_links(loaded, kEnv).routes[0] == route && rig.in_step(),
        "the explicit level range survives a state round trip and reaches the synth");
}

// Modules side by side in a wide lane, and the divider between the columns.
void test_rows() {
  Rig rig(5, Page::Signal, Size{2000, 1300});
  Editor& e = rig.e();
  auto& rack = static_cast<ScrollView&>(*e.find("scroll.rack"));
  (void)rack;
  auto top = [&](const char* id) { return e.find(id)->bounds().y; };
  auto left = [&](const char* id) { return e.find(id)->bounds().x; };
  const double eq_y = top("module.1"), wave_y = top("module.3");
  check(std::fabs(eq_y - wave_y) < 0.5, "the main EQ and the waveshaper share a row at 2000 wide");
  check(left("module.3") > left("module.1") + e.find("module.1")->bounds().w, "the waveshaper is to the right of the EQ");
  check(e.find("insert.3") && e.find("insert.3")->bounds().x > e.find("module.1")->bounds().x, "the add button sits between them");
  // The handle moves the divider, and the columns follow.
  Component* handle = e.find("split.handle");
  check(handle != nullptr, "the handle is there");
  const double mods_before = e.find("scroll.mods")->bounds().w;
  const Point grip = rig.centre("split.handle");
  check(handle->hit(grip.x, grip.y) && !handle->hit(grip.x, grip.y - 30) &&
            !handle->hit(grip.x + 3, grip.y), "only the visible grip responds");
  rig.down({grip.x, grip.y - 30});
  rig.drag({grip.x + 120, grip.y - 30});
  rig.up({grip.x + 120, grip.y - 30});
  check(e.find("scroll.mods")->bounds().w == mods_before, "dragging the gutter away from the grip does not resize");
  rig.down(grip);
  rig.drag({grip.x + 120, grip.y});
  rig.up({grip.x + 120, grip.y});
  check(std::fabs(e.find("scroll.mods")->bounds().w - (mods_before + 120)) < 1.0, "dragging the handle widens the modulators");
  check(e.find("scroll.rack")->bounds().x > e.find("scroll.mods")->bounds().x + e.find("scroll.mods")->bounds().w,
        "the signal path starts after the handle");
  rig.down(rig.centre("split.handle"));
  rig.drag({5, 5});
  rig.up({5, 5});
  check(e.find("scroll.mods")->bounds().w >= 240 && e.find("scroll.rack")->bounds().w >= 360, "the handle stops at the limits");
  rig.wait(0.1);
  check(rig.in_step(), "the layout changes leave the synth alone");
}

// The piano: a press plays its key, sliding plays the next, releasing ends the note.
// A short 16-bit mono WAV in the sample folder.
void write_test_wav(const fs::path& file) {
  std::vector<uint8_t> w{'R', 'I', 'F', 'F', 0, 0, 0, 0, 'W', 'A', 'V', 'E', 'f', 'm', 't', ' ', 16, 0, 0, 0,
                         1, 0, 1, 0, 0x80, 0xbb, 0, 0, 0, 0x77, 1, 0, 2, 0, 16, 0, 'd', 'a', 't', 'a', 0, 4, 0, 0};
  for (int i = 0; i < 512; ++i) {
    w.push_back(0);
    w.push_back(static_cast<uint8_t>(i % 64));
  }
  const uint32_t size = static_cast<uint32_t>(w.size() - 8);
  std::memcpy(w.data() + 4, &size, 4);
  fs::create_directories(file.parent_path());
  write_file_atomic(file, w.data(), w.size());
}

void test_oscillator_add_fade() {
  Rig rig;
  const Rect add = rig.peek("osc.add").bounds(), title = rig.peek("title.path").bounds();
  check(add.y == title.y + 2, "the add button aligns with the heading text");
  const Rect row_bounds = rig.peek("oscillators.add").bounds();
  check(rig.view("scroll.rack").bounds().y == row_bounds.y + row_bounds.h,
        "the signal path scroll starts at the bottom of the add row");
  RackColumn path(rig.e());
  path.set_bounds({0, 0, 400, 100});
  path.scroll_to(0);
  OscAddRow row(rig.e(), path);
  row.set_bounds({0, 0, 400, OscAddRow::kHeight});
  auto& button = static_cast<AddOscillatorButton&>(*row.find("osc.add"));
  row.tick(1.0);
  check(path.scroll_to(48), "the test path can scroll");
  row.tick(1.0 + 1.0 / 60);
  check(button.fade == 1, "the add button stays visible while oscillators are in view");
  check(path.scroll_to(ScrollView::kMargin + OscRack::height_for(OscPanel::kCompactHeight) + 4),
        "the oscillators can scroll out of view");
  row.tick(1.0 + 2.0 / 60);
  check(button.fade > 0 && button.fade < 1, "the add button fades out after scrolling");
  for (int i = 3; i < 62; ++i) row.tick(1.0 + i / 60.0);
  check(button.fade == 0 && !button.visible, "the faded add button cannot be clicked");
  path.scroll_to(0);
  row.tick(2.1);
  check(button.fade > 0 && button.fade < 1 && button.visible, "the add button fades back in");
  for (int i = 1; i < 62; ++i) row.tick(2.1 + i / 60.0);
  check(button.fade == 1, "the add button returns to full opacity");
}

void test_oscillator_bus() {
  Rig rig;
  for (int i = 0; i < 4; ++i) rig.e().send(Edit::add_osc(i, OscKind::Sub));
  rig.wait(0.1);
  OscStrip strip(rig.e(), true);
  strip.set_bounds({100, 100, 700, 200});
  check(strip.scroll_to(strip.max_offset()), "the oscillator strip scrolls to the end");
  const auto visible = strip.visible_outputs(), bus = strip.bus_outputs();
  check(bus.size() == 4 && visible.size() < bus.size(), "the bus includes off-screen oscillators");
  if (!bus.empty()) check(bus.front().x == strip.content_view().x, "the bus reaches the left edge for an off-screen oscillator");
  strip.scroll_to(0);
  const auto start = strip.bus_outputs();
  if (!start.empty()) check(start.back().x == strip.content_view().x + strip.content_view().w,
                            "the bus reaches the right edge for an off-screen oscillator");
}

// Adding, deleting and scrolling oscillators, and a sampler's controls and picker.
void test_oscillator_rack() {
  for (const bool classic : {false, true}) {
    const std::string at = classic ? " (classic)" : "";
    Rig rig(0, classic ? Page::Oscillators : Page::Signal);
    Editor& e = rig.e();
    if (!classic) rig.view("scroll.rack").scroll_to(0);
    rig.wait(0.1);
    auto patch = [&]() -> const Patch& { return e.preset(); };
    check(patch().osc_count == 3 && rig.view("scroll.oscillators").horizontal() &&
              rig.view("scroll.oscillators").max_offset() == 0,
          "three oscillators fit" + at);
    const Rect add = rig.peek("osc.add").bounds(), strip = rig.view("scroll.oscillators").bounds();
    check(add.y + add.h < strip.y && add.x < strip.x + 40, "the add button is above the strip, at the left" + at);

    auto add_kind = [&](const char* kind) {
      rig.open("osc.add");
      check(rig.choose(kind), std::string("menu offers ") + kind + at);
      rig.wait(0.3);
    };
    add_kind("SAMPLER");
    check(patch().osc_count == 4 && patch().osc[3].kind == OscKind::Sampler && rig.has("osc3.sample") && rig.in_step(),
          "a sampler is added, in the synth too" + at);
    ScrollView& view = rig.view("scroll.oscillators");
    check(view.max_offset() > 0 && view.offset() == view.max_offset(), "the strip shows the new one" + at);

    // The wheel: sideways with Shift and over the bar; otherwise the standard layout's column has it.
    // Below the strip's scroll bar, where the wheel is the strip's only when shifted.
    const Point inside{strip.x + 40, strip.y + 130};
    const int end = view.offset();
    rig.wheel_apart(inside, 1, true);
    check(view.offset() < end, "shift and the wheel scroll sideways" + at);
    view.scroll_to(view.max_offset());
    e.wheel_across(inside.x, inside.y, 1);
    check(view.offset() < end, "so does a sideways wheel" + at);
    view.scroll_to(view.max_offset());
    const int column = classic ? 0 : rig.view("scroll.rack").offset();
    rig.wheel_apart(inside, classic ? 1 : -1);
    if (classic) check(view.offset() < end, "on the classic page the wheel is enough" + at);
    else check(view.offset() == end && rig.view("scroll.rack").offset() > column, "the plain wheel scrolls the column");
    if (!classic) rig.view("scroll.rack").scroll_to(0);
    rig.wait(0.1);
    // Dragging the bar.
    const Rect bar = rig.view("scroll.oscillators").bounds();
    rig.now += 1.0;
    rig.down({bar.x + bar.w - 12, bar.y + 3});
    rig.drag({bar.x - 100, bar.y + 3});
    rig.up({bar.x - 100, bar.y + 3});
    check(rig.view("scroll.oscillators").offset() == 0, "the bar drags" + at);

    // Up to the limit.
    for (int i = 4; i < kMaxOscs; ++i) add_kind(i % 2 ? "SUB" : "WAVETABLE");
    check(patch().osc_count == kMaxOscs && rig.in_step(), "eight oscillators" + at);
    rig.open("osc.add");
    check(rig.menu_labels() == std::vector<std::string>{"Limit of 8 reached"}, "the limit is said" + at);
    e.escape();
    rig.wait(0.3);

    // Delete, with a way back out.
    rig.open("osc1.remove");
    check(rig.choose("Keep it") && patch().osc_count == kMaxOscs, "keeping it" + at);
    rig.open("osc1.remove");
    check(rig.choose("Delete OSC A"), "delete" + at);
    rig.wait(0.2);
    check(patch().osc_count == kMaxOscs - 1 && !rig.has("osc1.on") && rig.has("osc2.on") && rig.in_step(),
          "deleted, in the synth too" + at);
    while (patch().osc_count > 0) {
      const std::string id = "osc" + std::to_string(patch().osc_order[0]) + ".remove";
      const std::string name = "Delete " + osc_name(patch(), patch().osc_order[0]);
      rig.open(id);
      check(rig.choose(name), name + at);
      rig.wait(0.2);
    }
    check(rig.in_step() && !rig.has("osc0.on") && rig.has("osc.add"), "an empty rack" + at);
    rig.show();
    add_kind("BLEND");
    check(patch().osc_count == 1 && patch().osc[0].kind == OscKind::Blend && rig.has("osc0.slider") && rig.in_step(),
          "and filled again" + at);
  }

  // A sampler's settings and the picker.
  fs::remove_all(samples_dir());
  Rig rig(0);
  Editor& e = rig.e();
  std::vector<std::string> loads;
  rig.view("scroll.rack").scroll_to(0);
  rig.open("osc.add");
  check(rig.choose("SAMPLER"), "a sampler");
  rig.wait(0.3);
  auto sampler = [&]() -> const SamplerData& { return e.preset().osc[3].sampler; };
  rig.click_on("osc3.sample");
  rig.wait(0.1);
  check(rig.has("sample.dialog") && !rig.has("sample.row.0") && fs::is_directory(samples_dir()),
        "the picker opens on the sample folder, making it");
  write_test_wav(samples_dir() / "Drums" / "kick.wav");
  write_test_wav(samples_dir() / "top.WAV");
  write_file_atomic(samples_dir() / "zz broken.wav", "no", 2);
  rig.click_on("sample.dialog.refresh");
  rig.wait(0.1);
  check(rig.has("sample.row.0") && rig.has("sample.row.2") && !rig.has("sample.row.3"),
        "refresh finds a folder and two files");
  rig.show();
  rig.click_on("sample.row.2");  // the broken one
  rig.wait(0.1);
  check(rig.has("sample.dialog") && !sampler().path[0], "a file that cannot be read is refused");
  rig.click_on("sample.row.0");  // the folder
  rig.wait(0.1);
  check(rig.has("sample.row.3"), "the folder opens");
  rig.click_on("sample.row.1");
  rig.wait(0.3);  // the picker fades out (kModalCloseSeconds)
  check(!rig.has("sample.dialog") && std::string(sampler().path) == "Drums/kick.wav" && rig.in_step(),
        "choosing a file closes the picker and gives it to the synth");
  check(e.sample_preview(sampler().path).status == SampleStatus::Ready, "and shows it");
  check(sampler().end == 1.0f, "the sample initially plays in full");
  Component& sample_view = rig.reveal("osc3.sample.view");
  Hash idle_hash, playing_hash;
  sample_view.live_hash(idle_hash);
  rig.live.sample_pos[3].store(0.25f);
  sample_view.live_hash(playing_hash);
  check(idle_hash.value() != playing_hash.value(), "playback position invalidates the waveform cursor");
  rig.live.sample_pos[3].store(-1.0f);
  const Rect wave = rig.reveal("osc3.sample.view").bounds();
  const double left = wave.x + 8, width = wave.w - 16, y = wave.y + 12;
  rig.down({left + width, y});
  rig.drag({left + width * 0.5, y});
  rig.up({left + width * 0.5, y});
  check(std::fabs(sampler().end - 0.5f) < 0.001f && rig.in_step(), "dragging the wiper trims the sample");
  rig.down({left + width * 0.5, y});
  rig.drag({left + width + 30, y});
  rig.up({left + width + 30, y});
  check(sampler().end == 1.0f, "the wiper clamps to the full sample");
  rig.show();
  rig.click_on("osc3.sample.view");
  rig.wait(0.3);
  check(rig.has("sample.dialog") && e.escape(), "Esc starts closing it");
  rig.wait(0.3);
  check(!rig.has("sample.dialog"), "and it is gone");
  rig.click_on("osc3.sample");
  rig.wait(0.3);
  rig.click({5, 5});
  rig.wait(0.3);
  check(rig.has("sample.dialog"), "a click outside reaches nothing");
  rig.click_on("sample.dialog.cancel");
  rig.wait(0.3);
  check(!rig.has("sample.dialog") && std::string(sampler().path) == "Drums/kick.wav", "cancel keeps the file");
  fs::remove(samples_dir() / "Drums" / "kick.wav");
  e.refresh_samples();
  rig.show();
  check(e.sample_preview(sampler().path).status == SampleStatus::Missing &&
            std::string(sampler().path) == "Drums/kick.wav",
        "a missing file is reported and kept");

  rig.click_on("osc3.route");
  rig.click_on("osc3.trigger");
  check(sampler().route == 1 && sampler().trigger == 1, "routing and trigger");
  rig.click_on("osc3.trigger");
  rig.click_on("osc3.pitch");
  check(sampler().trigger == 2 && sampler().pitch == 1, "pitch");
  rig.open("osc3.root");
  check(rig.choose("Octave 2") && rig.choose("F#2"), "the root note from the list");
  rig.wait(0.2);
  check(sampler().root == 42 && rig.in_step(), "all of it reaches the synth");
  rig.turn("osc3.level", -60);
  check(e.preset().osc[3].level < 1.0f, "level knob");

  // An envelope on a sampler's level.
  rig.click_on("env.5.link");
  rig.click(rig.centre("osc3.level"));
  rig.wait(0.2);
  rig.click_on("popover.done");
  check(find_link(read_links(e.preset(), 5), osc_level_target(3)) >= 0 && rig.in_step() &&
            destination_name(e.preset(), osc_level_target(3)) == "SAMPLER LEVEL",
        "an envelope links to the sampler's level");
  rig.state_load(factory_patch(0));
  check(!rig.has("osc3.on") && rig.has("osc2.on"), "a loaded state rebuilds the rack");
}

void test_rack_pitch_algorithms() {
  Rig rig(5, Page::Signal);
  const int uid = next_uid(rig.e().preset().rack);
  rig.e().send(Edit::insert(make_module(ModuleType::PitchShift, uid), 0));
  rig.wait(0.2);
  check(rig.latency_requests == std::vector<int>{1}, "adding rack pitch reports its latency");
  const std::string id = "module." + std::to_string(uid);
  check(rig.has(id + ".p1") && !rig.has(id + ".p4"), "granular shows its grain control");
  rig.e().send(Edit::param(uid, 1, 65.0f));
  rig.click_on(id + ".algorithm");
  check(rig.choose("Phase vocoder"), "rack pitch chooses vocoder");
  rig.wait(0.2);
  check(!rig.has(id + ".p1") && rig.has(id + ".p4"), "vocoder shows phase lock, not grain");
  rig.click_on(id + ".algorithm");
  check(rig.choose("Signalsmith"), "rack pitch chooses Signalsmith");
  rig.wait(0.2);
  check(rig.has(id + ".p5") && rig.has(id + ".p6") && !rig.has(id + ".p4"),
        "Signalsmith shows tonality and formants");
  rig.e().send(Edit::param(uid, 5, 1200.0f));
  rig.click_on(id + ".algorithm");
  check(rig.choose("Granular"), "rack pitch returns to granular");
  rig.wait(0.2);
  const ModuleData* remembered = find_module(rig.e().preset().rack, uid);
  check(remembered && remembered->p[1] == 65.0f && remembered->p[5] == 1200.0f,
        "switching algorithms retains their settings");
  rig.e().send(Edit::module_on(uid, false));
  check(rig.latency_requests == std::vector<int>{1}, "bypass keeps rack pitch latency unchanged");
  rig.e().send(Edit::remove(uid));
  check(rig.latency_requests == std::vector<int>({1, 0}), "removing rack pitch reports its latency");
}

void test_master_pitch_settings() {
  Rig rig(5, Page::Signal);
  rig.click_on("master.pitch.settings");
  check(rig.has("master.pitch.dialog") && rig.has("master.pitch.dialog.setting0"), "gear opens granular settings modal");
  const double before = rig.live.pitch_settings[0];
  rig.turn("master.pitch.dialog.setting0", -30);
  check(rig.live.pitch_settings[0] < before && !rig.host.empty() && rig.host.back().first == kParamMasterGrain,
        "grain control sends a host parameter");
  rig.click_on("master.pitch.dialog.close");
  rig.wait(0.3);  // it fades out first
  check(!rig.has("master.pitch.dialog"), "settings modal closes");
  rig.live.pitch_algorithm = 1;
  rig.click_on("master.pitch.settings");
  check(rig.has("master.pitch.dialog.phase_lock"), "vocoder settings show phase lock");
  rig.click_on("master.pitch.dialog.phase_lock");
  check(rig.live.pitch_settings[1] == 0, "phase lock control changes its parameter");
  check(rig.e().escape(), "escape closes pitch settings");
  rig.wait(0.3);
  check(!rig.has("master.pitch.dialog"), "escape closes pitch settings");
  rig.live.pitch_algorithm = 2;
  rig.click_on("master.pitch.settings");
  check(rig.has("master.pitch.dialog.setting2") && rig.has("master.pitch.dialog.setting3"),
        "Signalsmith settings show tonality and formants");
  rig.e().escape();
}

void test_piano() {
  Rig rig(5, Page::Signal);
  Component* piano = rig.e().find("piano");
  check(piano != nullptr, "the piano is at the bottom");
  check(piano->bounds().y + piano->bounds().h <= 800 - kGripSpace + 0.5, "the piano clears the resize grip");
  auto drained = [&] {
    std::vector<NoteEvent> out;
    rig.notes->drain([&](const NoteEvent& n) { out.push_back(n); });
    return out;
  };
  // Middle C is the 15th white key from the bottom (C2 is the first).
  const double ww = piano->bounds().w / 43.0;
  const double x_c4 = piano->bounds().x + 14 * ww + ww / 2;
  const double y = piano->bounds().y + piano->bounds().h * 0.8;
  rig.down({x_c4, y});
  auto one = drained();
  check(one.size() == 1 && one[0].pitch == 60 && one[0].on, "a press plays its key");
  rig.drag({x_c4 + ww, y});
  auto slid = drained();
  check(slid.size() == 2 && slid[0].pitch == 60 && !slid[0].on && slid[1].pitch == 62 && slid[1].on,
        "sliding releases one key and plays the next");
  rig.up({x_c4 + ww, y});
  auto released = drained();
  check(released.size() == 1 && released[0].pitch == 62 && !released[0].on, "release ends the note");
  const uint64_t before_ctrl = rig.e().live_signature();
  rig.e().press(x_c4, y, MouseButton::Left, false, true, rig.now);
  check(drained().empty(), "control-click never plays a note");
  check(rig.e().live_signature() != before_ctrl, "control-click shows a drag hint");
  rig.e().drag(x_c4 + ww, y, false, true);
  rig.e().release(x_c4 + ww, y, MouseButton::Left);
  check(drained().empty(), "control-drag on an unbaked key never plays a note");
  rig.click({piano->bounds().x + piano->bounds().w + 40, y});
  check(drained().empty(), "nothing plays off the keys");
  // A black key sits on top of the white ones: C#2 is on the line between C2 and D2.
  const double y_upper = piano->bounds().y + piano->bounds().h * 0.2;
  rig.down({piano->bounds().x + 1 * ww, y_upper});
  auto black = drained();
  check(black.size() == 1 && black[0].pitch == 37, "a black key is hit on its upper part");
  rig.up({piano->bounds().x + 1 * ww, y_upper});
  drained();
  // Both endpoints remain playable after extending the keyboard to C8.
  for (const auto& endpoint : {std::pair<int, int>{36, 0}, {108, 42}}) {
    const double x = piano->bounds().x + (endpoint.second + 0.5) * ww;
    rig.down({x, y});
    const auto pressed = drained();
    check(pressed.size() == 1 && pressed[0].pitch == endpoint.first && pressed[0].on,
          "keyboard endpoint plays its key");
    rig.up({x, y});
    drained();
  }
  // Keys the synth holds are drawn: the live state is part of the picture.
  const uint64_t quiet = rig.e().live_signature();
  rig.live.key_down[60] = true;
  check(rig.e().live_signature() != quiet, "keys the synth holds change the picture");
  const uint64_t held = rig.e().live_signature();
  rig.live.key_down[60] = false;
  check(rig.e().live_signature() != held, "releasing a synth key changes the picture");
}

// Things move: a hover fades in, a knob swings to its value and a menu opens over time.
void test_motion() {
  Rig rig(5, Page::Signal);
  Editor& e = rig.e();
  check(e.find("header.next") != nullptr, "a button to hover");
  const Point c = rig.centre("header.next");
  e.move(c.x, c.y);
  rig.e().tick(rig.now += 0.016);
  const uint64_t first = e.signature();
  rig.wait(0.03);
  check(e.signature() != first, "a hover is still fading in");
  rig.wait(0.6);
  const uint64_t settled = e.signature();
  rig.wait(0.2);
  check(e.signature() == settled, "a settled hover is still");
  e.leave();

  // A knob's pointer swings to a new value over several frames.
  Knob* knob = static_cast<Knob*>(e.find("module.5.p0"));  // the space's SPACE knob
  check(knob != nullptr, "a knob to turn");
  const uint64_t before = e.signature();
  rig.wait(0.02);  // settle the knob's own position first
  const double was = knob->norm();
  rig.live.host_value[0] = 90.0f;  // the host's SPACE amount, as the audio side reports it
  rig.live.host_uid[0] = 5;
  rig.e().tick(rig.now += 0.016);
  check(e.signature() != before, "a knob moves on the screen after its value changes");
  check(std::fabs(knob->norm() - 0.9) < 1e-3 && was < 0.9, "its value changed at once");
  rig.wait(1.0);
  check(std::fabs(knob->norm() - 0.9) < 1e-3, "and it comes to rest on it");

  // A menu opens over time: part way through, it is neither shut nor open.
  rig.click_on("module.1.menu");
  rig.wait(0.05);
  check(e.menu() != nullptr && e.menu()->progress() > 0.0 && e.menu()->progress() < 1.0, "a menu is part way open");
  rig.wait(0.5);
  check(e.menu() && e.menu()->progress() == 1.0, "and then it is open");
  e.escape();

  // Page content slides in and settles at its normal layout (the classic layout has pages).
  rig.e().set_classic(true);
  rig.e().show_page(Page::Signal);
  rig.wait(0.5);
  rig.e().show_page(Page::Oscillators);
  rig.e().tick(rig.now += 0.016);
  Component* osc = e.find("osc0");
  check(osc && std::fabs(osc->bounds().x - 22.0) > 10.0,
        "a page transition starts offset from its final position");
  rig.wait(0.4);
  check(std::fabs(e.find("osc0")->bounds().x - 22.0) < 0.5, "the page settles into place");

  // Settings drawer eases in and out, staying active until it has left.
  const double closed_x = e.drawer().bounds().x;
  e.set_settings_open(true);
  e.tick(rig.now += 0.016);
  check(e.drawer().bounds().x < closed_x && e.drawer().bounds().x > SettingsDrawer::rect_in(e.window()).x,
        "the settings drawer is partway in");
  rig.wait(0.4);
  check(std::fabs(e.drawer().bounds().x - SettingsDrawer::rect_in(e.window()).x) < 0.5,
        "the settings drawer reaches its open position");
  e.set_settings_open(false);
  e.tick(rig.now += 0.016);
  check(e.settings_open() && e.drawer().bounds().x > SettingsDrawer::rect_in(e.window()).x,
        "the drawer stays present while exiting");
  rig.wait(0.4);
  check(!e.settings_open() && e.drawer().bounds().x >= e.window().w,
        "the drawer leaves before it is dismissed");

  // Reordering carries cards from their old positions into the new rack order.
  Rig rack_rig(5, Page::Signal);
  Editor& rack_editor = rack_rig.e();
  const Rect old_space = rack_editor.find("module.5")->bounds();
  rack_editor.send(Edit::move(kSpaceUid, 0));
  rack_editor.tick(rack_rig.now += 0.016);
  const Rect moving_space = rack_editor.find("module.5")->bounds();
  check(std::fabs(moving_space.x - old_space.x) < 0.5 && std::fabs(moving_space.y - old_space.y) < 0.5,
        "a moved module starts at its old position");
  rack_rig.wait(0.5);
  const Rect new_space = rack_editor.find("module.5")->bounds();
  check(std::fabs(new_space.y - old_space.y) > 0.5 || std::fabs(new_space.x - old_space.x) > 0.5,
        "a moved module eases to its new position");
}

// Random input everywhere: nothing breaks, the data stays valid and both sides stay equal.
void test_monkey() {
  std::mt19937 rng(1234);
  auto unit = [&] { return (rng() % 100001) / 100000.0; };
  const auto skin = flat_skin(ThemeSpec{}, 100);
  cairo_surface_t* surface = cairo_image_surface_create(CAIRO_FORMAT_RGB24, kMaxWidth, kMaxHeight);
  long changes = 0, inserts = 0, removes = 0, moves = 0, scrolls = 0, links_made = 0;
  for (int round = 0; round < 16; ++round) {
    const Size size = round % 3 ? kSizes[rng() % kSizes.size()] : Size{};
    Rig rig(rng() % kPresetCount, round % 4 ? Page::Signal : Page::Oscillators, size);
    Editor& e = rig.e();
    e.set_can_resize(true);
    CairoRenderer renderer(surface, 1.0);
    std::vector<int> last_order = order_of(e.preset());
    int last_routes = e.preset().route_count, last_offset = 0;
    for (int step = 0; step < 3000; ++step) {
      // Mostly near the points and controls, where the interesting things are.
      Point q{unit() * e.window().w, unit() * e.window().h};
      const unsigned aim = rng() % 8;
      if (aim < 5) {
        std::vector<Component*> all;
        collect_all(e.root(), all);
        std::vector<PointEditor*> graphs;
        std::vector<Component*> controls, cards;
        for (Component* c : all) {
          if (auto* g = dynamic_cast<PointEditor*>(c)) graphs.push_back(g);
          else if (dynamic_cast<ModuleCard*>(c)) cards.push_back(c);
          else if (c->interactive() && !c->clips_children()) controls.push_back(c);
        }
        if (aim < 2 && !graphs.empty()) {
          PointEditor* g = graphs[rng() % graphs.size()];
          const int i = rng() % g->slots();
          if (g->present(i)) q = g->position(i);
          else q = {g->bounds().x + unit() * g->bounds().w, g->bounds().y + unit() * g->bounds().h};
          q.x += unit() * 12 - 6;
          q.y += unit() * 12 - 6;
        } else if (aim == 2 && !cards.empty()) {
          const Rect b = cards[rng() % cards.size()]->bounds();
          q = {b.x + unit() * b.w * 0.6, b.y + unit() * kCardHeader};
        } else if (!controls.empty()) {
          Component* c = controls[rng() % controls.size()];
          const Rect b = c->bounds();
          // Not the grip, and now and then bring it into sight first.
          if (rng() % 3 == 0)
            if (ScrollView* v = view_of(e.root(), c))
              v->scroll_to(v->offset() + b.y - v->bounds().y - unit() * (v->bounds().h - 60));
          q = {c->bounds().x + unit() * c->bounds().w, c->bounds().y + unit() * c->bounds().h};
        }
      }
      if (e.menu() && rng() % 3) {
        const Rect m = e.menu()->bounds();
        q = {m.x + unit() * m.w, m.y + unit() * m.h};
      }
      const MouseButton button = rng() % 4 ? MouseButton::Left : MouseButton::Right;
      if (rng() % 70 == 0) {
        if (rng() % 3 == 0) e.escape();
        else if (const int env = rng() % kModSources; e.find("env." + std::to_string(env) + ".link"))
          e.toggle_linking(env);  // only a modulator on show can be linked
      }
      if (e.popover() && rng() % 2) {
        const Rect m = e.popover()->bounds();
        q = {m.x + unit() * m.w, m.y + unit() * m.h};
      } else if (e.linking() >= 0 && rng() % 3 == 0) {
        const auto targets = e.link_targets();
        if (!targets.empty()) q = targets[rng() % targets.size()].at;
      }
      switch (rng() % 12) {
        case 0: e.press(q.x, q.y, button, rng() % 5 == 0, false, rig.now); break;
        case 1: e.release(q.x, q.y, button); break;
        case 2: e.drag(q.x, q.y, rng() % 6 == 0, rng() % 6 == 0); break;
        case 3: e.move(q.x, q.y); break;
        case 4: {
          if (rng() % 2) {  // on a column
            q.x = rng() % 2 ? 20 + unit() * 300 : e.window().w * 0.4 + unit() * e.window().w * 0.55;
            q.y = 120 + unit() * (e.window().h - 140);
          }
          static const double kSteps[] = {1, -1, 3, -3, 12, -12, 0.1, -0.3};
          rig.wheel(q, kSteps[rng() % 8], rng() % 5 == 0, rng() % 5 == 0);
          break;
        }
        case 5:
        case 8:
          rig.down(q, button);
          rig.up(q, button);
          break;
        case 6:
          rig.now += unit() * 0.4;
          e.tick(rig.now);
          break;
        case 7:
          if (rng() % 2) rig.drain();
          break;
        case 9: {  // a whole drag
          rig.down(q, button);
          const Point to{q.x + unit() * 200 - 100, rng() % 4 ? q.y + unit() * 600 - 300 : unit() * e.window().h};
          rig.drag(to);
          if (rng() % 4 == 0) rig.wait(unit() * 0.4);
          if (rng() % 10 == 0) e.escape();
          rig.up(to, button);
          break;
        }
        case 10:  // the scroll bar
          if (Component* v = e.find(rng() % 2 ? "scroll.rack" : "scroll.mods")) {
            const Rect b = v->bounds();
            rig.down({b.x + b.w - 3, b.y + unit() * b.h});
            rig.drag({b.x + b.w - 3, b.y + unit() * b.h * 1.4 - b.h * 0.2});
            rig.up({b.x + b.w - 3, b.y});
          }
          break;
        default:
          if (rng() % 5 == 0) {
            const int what = rng() % 5;
            if (what == 0) e.leave();
            else if (what == 1 && rng() % 3 == 0) e.set_size(kSizes[rng() % kSizes.size()]);
            else if (what == 2 && rng() % 6 == 0) {
              // Another preset (re-selecting the current one keeps its edits, on both sides).
              const int preset = (rig.live.preset_index + 1 + rng() % (kPresetCount - 1)) % kPresetCount;
              rig.drain();
              rig.load(preset);
              e.tick(rig.now += 0.02);
            } else if (what == 3 && rng() % 4 == 0) {
              e.show_page(rng() % 2 ? Page::Signal : Page::Oscillators);
              e.tick(rig.now += 0.02);
            }
          }
          break;
      }
      // The audio side runs between two gestures that touch host parameters: the order of a
      // parameter and a change of the rack is only kept for what the queue could not take.
      if (!rig.pending.empty()) rig.drain();
      if (order_of(e.preset()) != last_order) {
        const auto now = order_of(e.preset());
        inserts += now.size() > last_order.size();
        removes += now.size() < last_order.size();
        moves += now.size() == last_order.size();
        ++changes;
        last_order = now;
        check_patch(e.preset(), "monkey, after a rack change");
      }
      links_made += e.preset().route_count > last_routes;
      last_routes = e.preset().route_count;
      if (e.find("scroll.rack")) {
        const int offset = static_cast<ScrollView*>(e.find("scroll.rack"))->offset();
        scrolls += offset != last_offset;
        last_offset = offset;
        // The classic page has the signal path but no modulators column.
        for (const char* id : {"scroll.rack", "scroll.mods"}) {
          auto* v = dynamic_cast<ScrollView*>(e.find(id));
          if (v) check(v->offset() >= 0 && v->offset() % 4 == 0, "monkey: scroll offset");
        }
      }
      if (step % 97 == 0) e.draw(renderer, *skin);
    }
    // Let go of everything.
    e.release(0, 0, MouseButton::Left);
    e.release(0, 0, MouseButton::Right);
    const bool equal = rig.in_step();
    check(equal, "monkey: both sides equal, round " + std::to_string(round));
    const Patch& final = e.preset();
    check_patch(final, "monkey, round " + std::to_string(round));
    Patch copy = factory_patch(0);
    const auto bytes = write_patch(final);
    check(read_patch(copy, bytes.data(), bytes.size()) && write_patch(copy) == bytes,
          "monkey: the patch is valid (loading changes nothing), round " + std::to_string(round));
    for (int id = 0; id < kModSources; ++id) {
      const EnvShape s = read_env(final, id);
      // The ends keep the factory's x (one factory envelope ends before 1: the exporter cut it).
      int factory = 0;
      for (int i = 0; i < kPresetCount; ++i)
        if (std::string(kPresets[i].name) == final.name) factory = i;
      const EnvShape was = read_env(factory_patch(factory), id);
      // Only the listed modulators have to hold a shape: the spare slots start empty. One added
      // during the run ends at 1.
      if (!has_mod(final, id) && s.points == 0) continue;
      check(s.points >= 2 && s.pts[0].x == 0.0f &&
                (s.pts[s.points - 1].x == 1.0f || (was.points && s.pts[s.points - 1].x == was.pts[was.points - 1].x)),
            "monkey: envelope ends");
    }
  }
  check(changes > 50 && inserts > 5 && removes > 5 && moves > 3 && scrolls > 100 && links_made > 5,
        "monkey: it did change the rack and scroll (" + std::to_string(inserts) + " adds, " + std::to_string(removes) +
            " removals, " + std::to_string(moves) + " moves, " + std::to_string(scrolls) + " scrolls, " +
            std::to_string(links_made) + " links)");
  check(cairo_surface_status(surface) == CAIRO_STATUS_SUCCESS, "monkey: cairo healthy");
  cairo_surface_destroy(surface);
}

void test_editor() {
  ThemeEditor e;
  e.load({});
  e.select_slot(1);
  e.set_hue(0.5);
  const Hsv before = e.picker();
  e.set_sv(0.0, 0.5);  // grey
  e.select_slot(1);
  check(std::fabs(e.picker().h - before.h) < 1e-9, "a grey keeps the hue");
  e.set_sv(1.0, 1.0);
  check(to_hex(e.settings().theme.primary) == "#00FFFF", "picker writes the colour");
  e.select_slot(3);
  e.toggle_auto_tertiary();
  check(e.settings().theme.auto_tertiary, "auto tertiary on");
  e.set_hue(0.1);
  check(!e.settings().theme.auto_tertiary, "picking the tertiary turns auto off");
  e.set_scale(2);
  e.reset_theme();
  check(e.settings().theme == ThemeSpec{} && e.settings().scale == 150, "reset keeps the scale");
  Settings round;
  e.select_slot(0);
  e.set_sv(0.37, 0.21);
  check(settings_from_json(settings_to_json(e.settings()), &round) && round == e.settings(),
        "a picked colour survives saving exactly");
}

// Draws what a CairoRenderer does, except that nothing fades: to compare with.
class Unfaded : public Renderer {
 public:
  explicit Unfaded(Renderer& to) : to_(to) {}
  double scale() const override { return to_.scale(); }
  void clear(const Color& c) override { to_.clear(c); }
  void push_clip(const Rect* r, std::size_t n) override { to_.push_clip(r, n); }
  void pop_clip() override { to_.pop_clip(); }
  void backdrop(const Image& i) override { to_.backdrop(i); }
  void cached(int id, const Rect& b, uint64_t v, const std::function<void(Renderer&)>& p) override {
    to_.cached(id, b, v, p);
  }
  void image(const Image& i, double x, double y, double a) override { to_.image(i, x, y, a); }
  void image_clipped(const Image& i, double x, double y, const Rect& c) override { to_.image_clipped(i, x, y, c); }
  void image_wedge(const Image& i, double x, double y, double cx, double cy, double r, double a0, double a1) override {
    to_.image_wedge(i, x, y, cx, cy, r, a0, a1);
  }
  void image_rotated(const Image& i, double cx, double cy, double a) override { to_.image_rotated(i, cx, cy, a); }
  void image_scaled(const Image& i, const Rect& d, double c) override { to_.image_scaled(i, d, c); }
  void fill(const Rect& r, double c, const Color& k) override { to_.fill(r, c, k); }
  void stroke(const Rect& r, double c, const Color& k, double w) override { to_.stroke(r, c, k, w); }
  void polyline(const Point* p, std::size_t n, const Color& c, double w) override { to_.polyline(p, n, c, w); }
  void area(const Point* p, std::size_t n, double b, const Color& t, const Color& u) override { to_.area(p, n, b, t, u); }
  void circle(double x, double y, double r, const Color& c) override { to_.circle(x, y, r, c); }
  void arc(double x, double y, double r, double a, double b, const Color& c, double w) override {
    to_.arc(x, y, r, a, b, c, w);
  }
  void text(double x, double y, const char* s, const TextStyle& t) override { to_.text(x, y, s, t); }
  void blur_region(const Rect& r, double c, double rad, uint64_t v) override { to_.blur_region(r, c, rad, v); }
  void begin_fade(const Rect&, double) override {}
  void end_fade() override {}
  double text_width(const char* s, const TextStyle& t) override { return to_.text_width(s, t); }
  void gradient(const Rect& r, double c, const Color& a, const Color& b) override { to_.gradient(r, c, a, b); }
  void begin_opacity() override { to_.begin_opacity(); }
  void end_opacity(double a) override { to_.end_opacity(a); }

 private:
  Renderer& to_;
};

// What scrolls fades out towards the top and bottom of its column: nothing of it is left in the
// outermost row of pixels, and from 15 px in it is as it would be without the fade.
void test_fade() {
  for (const int scale : {100, 125, 150}) {
    for (const bool light : {false, true}) {
      if (light && scale != 125) continue;
      ThemeSpec spec = ThemeSpec{};
      for (const NamedTheme& t : builtin_themes())
        if (light && derive_theme(t.spec).light) spec = t.spec;
      const auto skin = bake_skin(spec, scale);
      const int w = kWidth * scale / 100, h = kHeight * scale / 100;
      cairo_surface_t* a = cairo_image_surface_create(CAIRO_FORMAT_RGB24, w, h);
      cairo_surface_t* b = cairo_image_surface_create(CAIRO_FORMAT_RGB24, w, h);
      {
        Rig rig(5);
        Editor& e = rig.e();
        const Image* back = skin->find(Editor::page_key(Page::Signal));
        CairoRenderer faded(a, scale / 100.0), plain_to(b, scale / 100.0);
        Unfaded plain(plain_to);
        std::map<std::string, std::pair<long, long>> seen;  // per column: content in the top and bottom fades
        for (int step = 0; step < 14; ++step) {
          rig.view("scroll.mods").scroll_to(step * 68);
          rig.view("scroll.rack").scroll_to(step < 12 ? step * 140 : (step == 12 ? 0 : 100000));
          rig.wait(0.05);
          e.draw(faded, *skin);
          e.draw(plain, *skin);
          cairo_surface_flush(a);
          cairo_surface_flush(b);
          const std::string at = " at " + std::to_string(scale) + ", step " + std::to_string(step);
          auto px = [](cairo_surface_t* s, int x, int y) {
            return reinterpret_cast<const uint32_t*>(cairo_image_surface_get_data(s) +
                                                     static_cast<std::size_t>(y) * cairo_image_surface_get_stride(s))[x] &
                   0xFFFFFFu;
          };
          for (const char* id : {"scroll.mods", "scroll.rack"}) {
            const Rect v = rig.view(id).content_view();
            const double s = scale / 100.0;
            const int x0 = static_cast<int>(std::floor(v.x * s)), x1 = static_cast<int>(std::ceil((v.x + v.w) * s));
            const int y0 = static_cast<int>(std::floor(v.y * s)), y1 = static_cast<int>(std::ceil((v.y + v.h) * s));
            const int reach = static_cast<int>(std::ceil(15 * s));
            long outer = 0, inner = 0, between = 0;
            // The add-oscillator button sits just above the path, outside its scroll, and is drawn
            // after it: its glow reaches into the first rows, which are not the path's content.
            Rect glow{};
            if (Component* add = e.find("osc.add"); add && add->visible) glow = add->bounds().grown(12);
            for (int y = y0; y < y1; ++y) {
              const int k = std::min(y - y0, y1 - 1 - y);  // rows from the nearer edge
              for (int x = x0; x < x1; ++x) {
                const uint32_t f = px(a, x, y), p = px(b, x, y), under = back->row(y)[x] & 0xFFFFFFu;
                if (glow.contains((x + 0.5) / s, (y + 0.5) / s)) continue;
                if (k == 0) outer += f != under;
                // Measured from the column's own edge, which can fall inside a device pixel.
                const double in = std::min(y + 0.5 - v.y * s, (v.y + v.h) * s - (y + 0.5));
                if (in >= 15 * s + 0.5) inner += f != p;
                else {
                  for (int c = 0; c < 24; c += 8) {
                    const int F = f >> c & 255, P = p >> c & 255, U = under >> c & 255;
                    between += F < std::min(P, U) - 1 || F > std::max(P, U) + 1;
                  }
                  if (p != under) ++(y - y0 < y1 - 1 - y ? seen[id].first : seen[id].second);
                }
              }
            }
            check(outer == 0, std::string("nothing in the outermost rows of ") + id + at + " (" + std::to_string(outer) + ")");
            check(inner == 0, std::string("untouched from 15 px in: ") + id + at + " (" + std::to_string(inner) + ")");
            check(between == 0, std::string("in between, between the two: ") + id + at);
            // Half way in, about half is left.
            long full = 0, left = 0;
            for (const bool upper : {true, false}) {
              const int y = upper ? y0 + reach / 2 : y1 - 1 - reach / 2;
              for (int x = x0; x < x1; ++x)
                for (int c = 0; c < 24; c += 8) {
                  const int F = px(a, x, y) >> c & 255, P = px(b, x, y) >> c & 255, U = back->row(y)[x] >> c & 255;
                  full += std::abs(P - U);
                  left += std::abs(F - U);
                }
            }
            if (full > 3000)
              check(left > full * 0.3 && left < full * 0.7, std::string("half way in, half is left: ") + id + at);
          }
          // Outside the columns the two pictures agree.
          long outside = 0;
          const Rect m = rig.view("scroll.mods").content_view(), r = rig.view("scroll.rack").content_view();
          // (A pixel a column covers partly belongs to it, and so does the one row beyond each end:
          // a glyph can spill into it despite the clip, and the fade takes it out again.)
          auto touches = [&](const Rect& v, int x, int y) {
            const double s = scale / 100.0;
            return x >= std::floor(v.x * s) && x < std::ceil((v.x + v.w) * s) && y >= std::floor(v.y * s) - 1 &&
                   y < std::ceil((v.y + v.h) * s) + 1;
          };
          for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x)
              if (!touches(m, x, y) && !touches(r, x, y)) outside += px(a, x, y) != px(b, x, y);
          check(outside == 0, "the fade stays in its column" + at);
        }
        for (const char* id : {"scroll.mods", "scroll.rack"})
          check(seen[id].first > 1000 && seen[id].second > 1000, std::string("test setup: content did reach the edges of ") + id);
      }
      cairo_surface_destroy(a);
      cairo_surface_destroy(b);
    }
  }

  // Link mode at the faded edges: what is offered is in the column, can be clicked, and the
  // popover opens inside the window; nothing beyond the edge is offered.
  Rig rig(5);
  Editor& e = rig.e();
  e.toggle_linking(2);
  rig.wait(0.05);
  ScrollView& path = rig.view("scroll.rack");
  const Rect box = path.bounds();
  const Rect window{0, 0, static_cast<double>(kWidth), static_cast<double>(kHeight)};
  const int wet = target_key(kFlangerUid, 0);
  int edge_hits = 0;
  for (const double edge : {box.y, box.y + box.h}) {
    for (const double in : {-6.0, -2.0, 2.0, 6.0, 14.0, 22.0}) {
      path.scroll_to(0);
      rig.reveal("module.4.p0");
      const Rect k = rig.peek("module.4.p0").bounds();
      const double want = edge == box.y ? edge + in : edge - in;
      path.scroll_to(path.offset() + (k.y + k.h / 2 - want));
      rig.wait(0.05);
      const Rect now = rig.peek("module.4.p0").bounds();
      const Point c{now.x + now.w / 2, now.y + now.h / 2};
      bool offered = false;
      for (const LinkTarget& t : e.link_targets()) offered = offered || (t.valid && t.params.front() == wet);
      check(offered == box.contains(c.x, c.y), "a destination is offered while its middle is in the column");
      rig.show();
      // The floating link bar starts out over the first few rows of the path, and takes clicks there.
      if (!offered || LinkBar::rect_in({kWidth, kHeight}).contains(c.x, c.y)) continue;
      rig.click(c);
      ++edge_hits;
      check(e.popover() && e.popover()->selected() == wet && inside(e.popover()->bounds(), window),
            "a destination in the faded edge can be chosen");
      if (e.popover()) {
        rig.show();
        rig.click_on("popover.cancel");
      }
    }
  }
  check(edge_hits >= 6, "test setup: destinations at both edges");
  check(rig.in_step() && write_patch(e.preset()) == write_patch(factory_patch(5)), "nothing changed");
}

// A long-lived renderer (with its cached layers) must paint what a new one paints, also while
// the columns are scrolled and as cards fold, move, come and go.
void test_layers() {
  for (const int scale : {100, 125, 150}) {
    const auto skin = bake_skin(ThemeSpec{}, scale);
    const auto other = bake_skin(builtin_themes()[2].spec, scale);
    cairo_surface_t* kept = cairo_image_surface_create(CAIRO_FORMAT_RGB24, kWidth * scale / 100, kHeight * scale / 100);
    cairo_surface_t* fresh = cairo_image_surface_create(CAIRO_FORMAT_RGB24, kWidth * scale / 100, kHeight * scale / 100);
    {
      Rig rig(5);
      Editor& e = rig.e();
      CairoRenderer long_lived(kept, scale / 100.0);
      const Skin* current = skin.get();
      auto compare = [&](const std::string& what) {
        e.draw(long_lived, *current);
        {
          CairoRenderer once(fresh, scale / 100.0);
          e.draw(once, *current);
        }
        // A layer kept from another scroll position may differ by one level of 255 in places:
        // cairo's gradient fills are not quite independent of where they are drawn. Anything
        // stale differs by far more.
        const auto x = pixels(kept), y = pixels(fresh);
        int worst = 0;
        for (std::size_t i = 0; i < x.size(); ++i) worst = std::max(worst, std::abs(int(x[i]) - int(y[i])));
        check(worst <= 1, "no stale layer after " + what + " at " + std::to_string(scale) + " (off by " +
                              std::to_string(worst) + ")");
      };
      auto change = [&](const std::function<void(Patch&)>& edit, const std::string& what) {
        Patch p = e.preset();
        edit(p);
        e.set_patch(p);
        rig.wait(0.02);
        compare(what);
      };
      auto band = [](Patch& p, int uid, int i) -> BandData& { return find_module(p.rack, uid)->eq.band[i]; };
      auto scroll = [&](const char* id, double to) {
        rig.view(id).scroll_to(to);
        rig.wait(0.02);
        compare(std::string("scrolling ") + id + " to " + std::to_string(rig.view(id).offset()));
      };
      compare("the first frame");
      change([&](Patch& p) { band(p, kMain, 0).gain_db += 9; }, "an EQ edit");
      change([&](Patch& p) { band(p, kMain, 3).type = 7; }, "an EQ type");
      change([](Patch& p) { find_module(p.rack, kMain)->enabled = false; }, "a module switched off");
      change([](Patch& p) { p.env[2].pts[1].y = 0.1f; }, "an envelope edit");
      change([](Patch& p) { p.env[2].pts[0].type = dsp::kSegmentStairs; }, "a segment type");
      change([](Patch& p) { p.env[0].enabled = false; }, "an envelope switched off");
      // Every offset in small steps, then large jumps, in both columns.
      for (int at = 0; at <= 40; at += 4) scroll("scroll.rack", at);
      for (int at = 4; at <= 24; at += 4) scroll("scroll.mods", at);
      for (const int at : {96, 188, 264, 512, 700, 900, 1204, 1500, 100000, 1000, 332}) scroll("scroll.rack", at);
      for (const int at : {376, 820, 600}) scroll("scroll.mods", at);
      change([](Patch& p) { p.env[4].pts[0].y = 0.7f; }, "an envelope edit, scrolled");
      change([](Patch& p) { find_module(p.rack, kShaperUid)->shaper.y[0] = 0.4f; }, "a shaper edit, scrolled");
      scroll("scroll.rack", 640);
      change([](Patch& p) { find_module(p.rack, kSpaceUid)->p[0] = 80; }, "a knob edit, scrolled");
      change([](Patch& p) { find_module(p.rack, kFlangerUid)->enabled = false; }, "a knob module switched off");
      change([&](Patch& p) { band(p, kSideUid, 2).gain_db -= 6; }, "a side EQ edit, scrolled");
      // Wheel and scroll bar.
      for (int i = 0; i < 6; ++i) {
        rig.wheel_apart({1180, 400}, i % 2 ? 0.2 : -1.0);
        compare("a wheel step");
      }
      e.move(1184, 500);
      rig.wait(0.05);
      compare("a hover on the scroll bar");
      // Folding changes where every layer is.
      scroll("scroll.rack", 0);
      rig.click_on("module.1.fold");
      compare("folding");
      rig.click_on("module.3.fold");
      compare("folding another");
      scroll("scroll.rack", 300);
      rig.click_on("module.1.fold");
      compare("unfolding");
      rig.click_on("module.3.fold");
      compare("unfolding another");
      // Reordering, duplicating (two cards that look alike) and removing.
      change([](Patch& p) { move_module(p.rack, kSideUid, 0); }, "a module moved to the front");
      change([](Patch& p) { move_module(p.rack, kMain, 5); }, "a module moved back");
      scroll("scroll.rack", 0);
      rig.click_on("module.6.menu");
      rig.wait(0.5);
      compare("a card menu");
      check(rig.choose("Duplicate"), "duplicate");
      compare("a duplicate");
      e.send(Edit::move(6, 3));
      rig.wait(0.05);
      compare("a move by an edit");
      change([](Patch& p) { move_module(p.rack, kShaperUid, 0); }, "the waveshaper first");
      change([](Patch& p) { move_module(p.rack, kShaperUid, 1); }, "swapping EQ and waveshaper");
      change([](Patch& p) { remove_module(p, kShaperUid); }, "a removal");
      change([](Patch& p) { insert_module(p.rack, make_module(ModuleType::Shaper, kShaperUid), 0); }, "an insertion");
      // A card being dragged.
      scroll("scroll.rack", 0);
      const std::vector<int> order = order_of(e.preset());
      const Point t = rig.title(order[0]);
      rig.down(t);
      rig.drag({t.x + 40, t.y + 360});
      compare("a card being dragged");
      for (int i = 0; i < 40; ++i) rig.drag({t.x + 40, 790});
      compare("auto-scrolled drag");
      e.escape();
      rig.up(t);
      compare("the drag cancelled");
      // Hovers and menus over scrolled graphs.
      rig.load(5);
      rig.wait(0.05);
      PointEditor& eq = rig.graph("module.9.graph");
      for (int i = 0; i < eq.slots(); ++i)
        if (eq.present(i)) {
          e.move(eq.position(i).x, eq.position(i).y);
          rig.wait(0.06);
          compare("a point hover under way");
          rig.click(eq.position(i), MouseButton::Right);
          rig.wait(0.05);
          // A menu blurs what is behind it, from the finished picture.
          e.draw(long_lived, *current);
          rig.wait(0.5);
          compare("a menu");
          rig.click({2, 400});
          rig.wait(0.3);
          compare("the menu gone");
          break;
        }
      // Link mode over a scrolled page.
      e.toggle_linking(1);
      rig.wait(0.05);
      compare("link mode");
      scroll("scroll.rack", 208);
      e.toggle_linking(1);
      rig.wait(0.05);
      compare("link mode gone");
      e.set_patch(factory_patch(2));
      rig.wait(0.02);
      compare("a preset change");
      current = other.get();
      compare("a theme change");
      current = skin.get();
      compare("the theme back");
      e.set_classic(true);
      e.show_page(Page::Oscillators);
      e.tick(rig.now += 0.02);
      e.finish_page_motion();
      compare("a page change");
      change([](Patch& p) { p.env[1].pts[0].y = 0.2f; }, "an oscillator envelope edit");
      e.set_patch(factory_patch(7));
      compare("a preset change on the oscillator page");
      e.set_classic(false);
      e.tick(rig.now += 0.02);
      compare("back to the signal path");
    }
    cairo_surface_destroy(kept);
    cairo_surface_destroy(fresh);
  }
}

// Repainting only the moving areas must give the same picture as repainting everything.
void test_partial() {
  struct Case {
    int scale;
    Size size;
    int preset;
    Page page;
    int mods, path;  // scroll offsets
    bool folded;     // every other card
  };
  std::vector<Case> cases = {
      {100, {}, 5, Page::Signal, 0, 0, false},
      {125, {}, 5, Page::Signal, 0, 0, false},
      {150, {}, 5, Page::Signal, 0, 0, false},
      {125, {1523, 987}, 5, Page::Signal, 0, 0, false},
      {150, {kMinWidth, kMinHeight}, 5, Page::Signal, 0, 0, false},
      // Scrolled: playheads, spectra and rings cut by the edges of their columns.
      {100, {}, 5, Page::Signal, 100, 148, false},
      {125, {}, 5, Page::Signal, 148, 260, false},
      {150, {}, 5, Page::Signal, 52, 408, false},
      {100, {}, 0, Page::Signal, 500, 700, false},
      {125, {}, 0, Page::Signal, 820, 904, false},
      {150, {}, 0, Page::Signal, 300, 1204, false},
      {125, {1357, 903}, 3, Page::Signal, 244, 316, false},
      {150, {1103, 801}, 3, Page::Signal, 404, 100000, false},
      {100, {}, 5, Page::Signal, 188, 44, true},
      {125, {}, 5, Page::Signal, 292, 196, true},
      {150, {}, 5, Page::Signal, 12, 452, true},
      {100, {}, 0, Page::Oscillators, 0, 0, false},
      {150, {1357, 903}, 5, Page::Oscillators, 0, 0, false}};
  for (int preset = 0; preset < kPresetCount; ++preset)
    cases.push_back({100, preset % 2 ? Size{kMinWidth, kMinHeight} : Size{}, preset, Page::Signal, preset * 76,
                     preset * 132, preset % 3 == 0});
  std::map<std::pair<int, std::pair<int, int>>, std::shared_ptr<const Skin>> skins;
  for (const auto& [scale, size, preset, page, mods, path, folded] : cases) {
    auto& skin = skins[{scale, {size.w, size.h}}];
    if (!skin) skin = bake_skin(ThemeSpec{}, scale, size);
    const int pw = size.w * scale / 100, ph = size.h * scale / 100;
    cairo_surface_t* kept = cairo_image_surface_create(CAIRO_FORMAT_RGB24, pw, ph);
    cairo_surface_t* fresh = cairo_image_surface_create(CAIRO_FORMAT_RGB24, pw, ph);
    {
      Rig rig(preset, page, size);
      Editor& e = rig.e();
      e.set_can_resize(true);
      // Links to knobs, so that they have rings to move.
      Patch p = factory_patch(preset);
      for (auto& env : p.env) env.enabled = true;
      EnvLinks links;
      links.routes[links.count++] = make_route(6, target_key(kFlangerUid, 0), LinkMode::Up, 0.5f);
      links.routes[links.count++] = make_route(6, target_key(kFlangerUid, 2), LinkMode::Center, 0.5f);
      links.routes[links.count++] = make_route(6, target_key(11, 0), LinkMode::Up, 0.5f);
      links.routes[links.count++] = make_route(6, target_key(kPostUid, 1), LinkMode::Up, 0.2f);
      write_links(p, 6, links);
      rig.state_load(p);
      if (folded) {
        for (int i = 0; i < p.rack.count; i += 2) e.choice("fold." + std::to_string(p.rack.modules[i].uid)) = 1;
        e.relayout();
      }
      rig.wait(0.05);
      if (page == Page::Signal) {
        rig.view("scroll.mods").scroll_to(mods);
        rig.view("scroll.rack").scroll_to(path);
      }
      CairoRenderer partial(kept, scale / 100.0);
      rig.wait(0.5);
      e.draw(partial, *skin);
      std::mt19937 rng(3);
      for (int step = 0; step < 8; ++step) {
        // New audio (sometimes silence) and new playhead positions.
        const double gain = step % 3 == 2 ? 0.0 : 0.5, pitch = 0.01 + 0.2 * (rng() % 100) / 100.0;
        for (int i = 0; i < 8192; ++i) rig.live.output_tap.push(static_cast<float>(gain * std::sin(i * pitch)));
        rig.live.note_held = step != 6;
        for (int i = 0; i < kModSources; ++i) {
          rig.live.env_pos[i] = step == 0 ? 0.0f : (step == 1 ? 1.0f : (rng() % 101) / 100.0f);
          rig.live.env_value[i] = step == 0 ? 1.0f : (step == 1 ? 0.0f : (rng() % 101) / 100.0f);
        }
        for (int i = 0; i < 3; ++i)
          rig.live.osc_env_gain[i] = step == 0 ? 1.0f : (step == 1 ? 0.0f : (rng() % 101) / 100.0f);
        rig.wait(0.05);
        e.draw(partial, *skin, true);
        {
          CairoRenderer once(fresh, scale / 100.0);
          e.draw(once, *skin);
        }
        check(pixels(kept) == pixels(fresh),
              "partial repaint matches, step " + std::to_string(step) + ", preset " + std::to_string(preset) + ", page " +
                  std::to_string(static_cast<int>(page)) + " at " + std::to_string(scale) + ", scrolled " +
                  std::to_string(mods) + "," + std::to_string(path) + (folded ? " folded" : ""));
      }
    }
    cairo_surface_destroy(kept);
    cairo_surface_destroy(fresh);
  }
}

// Skins at other sizes, and re-using sprites after a resize.
void test_resized_skins() {
  for (const int scale : {100, 150}) {
    const Size first{1280, 760}, second{1523, 987};
    const auto old = bake_skin(ThemeSpec{}, scale, first);
    const auto fresh = bake_skin(ThemeSpec{}, scale, second);
    const auto reused = bake_skin(ThemeSpec{}, scale, second, old.get());
    check(reused->size == second && fresh->images.size() == reused->images.size(), "reused skin has the same sprites");
    for (const auto& [name, img] : fresh->images) {
      const Image* other = reused->find(name);
      check(other && other->w == img.w && other->h == img.h && other->px == img.px, "reuse is exact: " + name);
    }
    const Image* back = fresh->find("static/signal");
    check(back && back->w >= second.w * scale / 100 && back->h >= second.h * scale / 100, "background covers the window");
    check_sprites(*fresh, second, " resized");
    // A different theme must not reuse anything.
    const auto themed = bake_skin(builtin_themes()[1].spec, scale, second, old.get());
    check(themed->find("dot/shaper")->px != old->find("dot/shaper")->px, "no reuse across themes");
  }
  check(skin_key(ThemeSpec{}, 100, {1200, 800}) != skin_key(ThemeSpec{}, 100, {1204, 800}), "key depends on size");
}

// The draft look draws at every size, and does not use a background of another size.
void test_draft() {
  const auto old = bake_skin(ThemeSpec{}, 100);
  for (const Size size : kSizes) {
    cairo_surface_t* s = cairo_image_surface_create(CAIRO_FORMAT_RGB24, size.w, size.h);
    {
      Rig rig(2, Page::Signal, size);
      CairoRenderer r(s, 1.0);
      const auto flat = flat_skin(ThemeSpec{}, 100, size);
      for (int mode = 0; mode < 3; ++mode) {
        rig.e().set_settings_open(false);
        rig.e().set_classic(mode == 0);
        rig.e().show_page(mode == 0 ? Page::Oscillators : Page::Signal);
        rig.wait(0.05);
        if (mode == 1) rig.view("scroll.rack").scroll_to(500);
        rig.e().set_settings_open(mode == 2);
        rig.e().draw(r, *flat);
        rig.e().draw(r, *old);
      }
    }
    check(cairo_surface_status(s) == CAIRO_STATUS_SUCCESS, "draft draws at " + name_of(size));
    cairo_surface_destroy(s);
  }
  const Size size{1500, 900};
  cairo_surface_t* with = cairo_image_surface_create(CAIRO_FORMAT_RGB24, size.w, size.h);
  cairo_surface_t* again = cairo_image_surface_create(CAIRO_FORMAT_RGB24, size.w, size.h);
  {
    Rig rig(2, Page::Signal, size);
    CairoRenderer r(with, 1.0), r2(again, 1.0);
    for (const int offset : {0, 540}) {
      rig.view("scroll.rack").scroll_to(offset);
      rig.wait(0.02);
      rig.e().draw(r, *old);
      rig.e().draw(r2, *bake_skin(ThemeSpec{}, 100, size));
      check(pixels(with) != pixels(again), "the draft differs from the full picture");
      rig.e().draw(r2, *old);
      check(pixels(with) == pixels(again), "the draft does not depend on what was drawn before");
    }
  }
  cairo_surface_destroy(with);
  cairo_surface_destroy(again);
}

}  // namespace

// The classic ("easybake") layout: its header and waveshaper page, which leave the preset alone.
void test_easybake() {
  Rig rig(0);
  const auto before = write_patch(rig.e().preset());
  rig.e().set_classic(true);
  rig.wait(0.3);
  check(dynamic_cast<Button&>(rig.peek("header.tab_signal")).text == "WAVESHAPER", "classic tab names");
  check(rig.has("scroll.rack") && rig.has("env.3") && rig.has("env.6") && rig.has("master.pitch.card"),
        "classic waveshaper page has its panels and the signal path");
  check(write_patch(rig.e().preset()) == before, "the preset is not changed");
  // Each slot shows one equalizer at a time, and the buttons flip between them.
  // Which equalizer a slot shows: its choice `i` is the visible one of the slot's editors.
  auto slot_shows = [&](const std::string& key, int i, int count) {
    for (int k = 0; k < count; ++k) {
      const Component* c = rig.e().find("eq.shown." + key + "." + std::to_string(k));
      if ((c && c->visible) != (k == i)) return false;
    }
    return true;
  };
  check(slot_shows("eq.slot.left", 1, 3), "the main EQ is shown first");
  rig.click("eq.select.eq.slot.left.0");
  rig.wait(0.3);
  check(slot_shows("eq.slot.left", 0, 3), "the pre-clip EQ is shown after the switch");
  rig.click("eq.select.eq.slot.left.2");
  rig.wait(0.3);
  check(slot_shows("eq.slot.left", 2, 3), "the mid-side EQ is shown after the switch");
  rig.click("eq.select.eq.slot.right.1");
  rig.wait(0.3);
  check(slot_shows("eq.slot.right", 1, 2), "the post mid-side EQ is shown");
  rig.click("eq.select.eq.slot.right.0");
  rig.wait(0.3);
  check(slot_shows("eq.slot.right", 0, 2), "the post EQ is shown again");
  check(write_patch(rig.e().preset()) == before, "switching equalizers does not change the preset");
  rig.show();
  rig.e().set_classic(false);
  rig.wait(0.3);
  check(!rig.e().classic() && rig.has("scroll.rack"), "and back to the standard layout");
}

void test_sample_wiper() {
  Rig rig(0);
  rig.view("scroll.rack").scroll_to(0);
  rig.open("osc.add");
  check(rig.choose("SAMPLER"), "add sampler for waveform test");
  rig.wait(0.3);
  write_test_wav(samples_dir() / "wiper.wav");
  rig.e().send(Edit::of_sample(3, "wiper.wav"));
  rig.wait(0.1);
  const Rect wave = rig.reveal("osc3.sample.view").bounds();
  const double left = wave.x + 8, width = wave.w - 16, y = wave.y + 12;
  auto end = [&] { return rig.e().preset().osc[3].sampler.end; };
  check(end() == 1.0f, "sample starts at full length");
  rig.down({left + width, y});
  rig.drag({left + width * 0.25, y});
  rig.up({left + width * 0.25, y});
  check(std::fabs(end() - 0.25f) < 0.001f && rig.in_step(), "wiper changes the sample end");
  Hash idle, playing;
  Component& view = rig.reveal("osc3.sample.view");
  view.live_hash(idle);
  rig.live.sample_pos[3].store(0.1f);
  view.live_hash(playing);
  check(idle.value() != playing.value(), "sample cursor updates the live redraw hash");
}

void test_ideal_note_capture() {
  LiveState live;
  EditQueue edits;
  EditorContext ctx;
  ctx.live = &live;
  ctx.edits = &edits;
  Editor editor(ctx);
  editor.tick(1.0);
  editor.set_ideal_note_mode();
  check(editor.menu() && editor.menu()->modal(), "ideal note opens a modal");
  check(live.ideal_note_capture.load() == -1, "ideal note capture armed");
  live.ideal_note_capture.store(61);  // the audio thread delivers a MIDI note
  editor.tick(1.1);
  check(editor.preset().ideal_note == 61, "captured note updates the preset");
  bool sent = false;
  edits.drain([&](const Edit& e) { if (e.kind == EditKind::IdealNote && e.value == 61) sent = true; });
  check(sent, "captured note reaches the audio thread");
  editor.set_ideal_note_mode();
  check(editor.escape(), "escape cancels ideal note capture");
  live.ideal_note_capture.store(62);  // even a note racing with cancellation is ignored
  editor.tick(1.2);
  check(editor.preset().ideal_note == 61 && live.ideal_note_capture.load() == -2,
        "cancel preserves the ideal note and disarms capture");

  Rig rig(5, Page::Signal);
  Component* piano = rig.e().find("piano");
  const Rect keys = piano->bounds();
  const double x = keys.x + 14.5 * keys.w / 43.0, y = keys.y + keys.h * 0.8;
  rig.e().set_ideal_note_mode();
  const Rect prompt = rig.e().menu()->bounds();
  // Centred across the window, just above the keys (the same place as the freezer's wizard).
  check(std::fabs(prompt.x + prompt.w / 2 - rig.e().window().w / 2.0) <= 1 && prompt.y + prompt.h < keys.y,
        "ideal note prompt sits centred above the piano");
  rig.down({x, y});
  rig.up({x, y});
  std::vector<NoteEvent> notes;
  rig.notes->drain([&](const NoteEvent& note) { notes.push_back(note); });
  check(notes.size() == 2 && notes[0].pitch == 60 && notes[0].on &&
        notes[1].pitch == 60 && !notes[1].on, "piano remains playable during capture");
  rig.wait(0.1);
  check(rig.e().preset().ideal_note == 60, "piano key sets the ideal note");
  rig.wait(0.3);
  rig.click({keys.x + keys.w / 43.0, keys.y + keys.h * 0.2}, MouseButton::Right);
  check(rig.e().menu() && rig.e().menu()->bounds().y + rig.e().menu()->bounds().h <= keys.y,
        "key context menu opens above the piano");
  check(rig.choose("Set as Ideal Note"), "key context menu offers ideal note");
  check(rig.e().preset().ideal_note == 37, "context menu sets the clicked black key as ideal note");
}

int main(int argc, char** argv) {
  const fs::path root = fs::temp_directory_path() /
                        ("zaagbaker-ui-test-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  fs::create_directories(root);
  set_env("XDG_CONFIG_HOME", root / "config");
  set_env("XDG_CACHE_HOME", root / "cache");
  set_env("APPDATA", root / "config");
  set_env("LOCALAPPDATA", root / "cache");

  // With an argument, only the tests whose name contains it run.
  const std::string only = argc > 1 ? argv[1] : "";
  auto run = [&](const char* name, const std::function<void()>& test) {
    if (!only.empty() && std::string(name).find(only) == std::string::npos) return;
    const int before = failures;
    const auto start = std::chrono::steady_clock::now();
    test();
    std::printf("%-24s %s (%.1f s)\n", name, failures == before ? "ok" : "FAIL",
                std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count());
    std::fflush(stdout);
  };
  run("theme", test_theme);
  run("settings", test_settings);
  run("skin", test_skin);
  run("cache", [&] { test_cache(root); });
  run("loader", test_loader);
  run("split", test_split);
  run("layout", test_layout);
  run("point_hover", test_point_hover);
  run("eq_editing", test_eq_editing);
  run("eq_selection", test_eq_selection);
  run("eq_curve_peaks", test_eq_curve_peaks);
  run("multi_peak", test_multi_peak);
  run("ideal_note", test_ideal_note_capture);
  run("envelope_editing", test_envelope_editing);
  run("shaper_editing", test_shaper_editing);
  run("controls", test_controls);
  run("envelope_override", test_envelope_override);
  run("fixed_sources", test_fixed_sources);
  run("module_controls", test_module_controls);
  run("scrolling", test_scrolling);
  run("out_of_sight", test_out_of_sight);
  run("wheel_latch", test_wheel_latch);
  run("insert", test_insert);
  run("card_menu", test_card_menu);
  run("folding", test_folding);
  run("reorder", test_reorder);
  run("init", test_init);
  run("queue_overflow", test_queue_overflow);
  run("chain_follows_edits", test_chain_follows_edits);
  run("modulation_display", test_modulation_display);
  run("linking", test_linking);
  run("link inspector", test_link_inspector);
  run("multiple link inspectors", test_multiple_link_inspectors);
  run("eq link inspector", test_eq_link_inspector);
  run("macro inspector", test_macro_inspector);
  run("level_linking", test_level_linking);
  run("oscillator_controls", test_oscillator_controls);
  run("macro_envelope", test_macro_envelope);
  run("oscillator_destinations", test_oscillator_destinations);
  run("rows", test_rows);
  run("piano", test_piano);
  run("oscillator_add_fade", test_oscillator_add_fade);
  run("oscillator_bus", test_oscillator_bus);
  run("oscillator_rack", test_oscillator_rack);
  run("sample_wiper", test_sample_wiper);
  run("rack_pitch_algorithms", test_rack_pitch_algorithms);
  run("master_pitch_settings", test_master_pitch_settings);
  run("motion", test_motion);
  run("monkey", test_monkey);
  run("theme_editor", test_editor);
  run("resized_skins", test_resized_skins);
  run("draft", test_draft);
  run("fade", test_fade);
  run("layers", test_layers);
  run("partial", test_partial);
  run("easybake", test_easybake);

  std::error_code ec;
  fs::remove_all(root, ec);
  std::printf(failures == 0 ? "ui ALL OK\n" : "%d ui FAILURE(S)\n", failures);
  return failures == 0 ? 0 : 1;
}
