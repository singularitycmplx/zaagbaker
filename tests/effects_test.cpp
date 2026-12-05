// The effects build: one preset (Init), straight through, and the signal path only. This is built
// with ZAAGBAKER_EFFECTS, from the same sources as the instrument.
#include <cstdio>
#include <random>
#include <string>

#include "factory.h"
#include "rack/chain.h"
#include "rack/legacy.h"
#include "ui/editor.h"
#include "ui/skin.h"

using namespace zaagbaker;
using namespace zaagbaker::ui;

namespace {

int failures = 0;
void check(bool ok, const std::string& what) {
  if (!ok) {
    std::printf("FAIL: %s\n", what.c_str());
    ++failures;
  }
}

void test_preset() {
  static_assert(kEffectsBuild, "this test is for the effects build");
  check(kFactoryCount == 1, "one factory preset");
  const Patch init = legacy::factory_patch(0);
  check(std::string(init.name) == "Init", "the preset is Init");
  check(init.rack.count == 0, "Init has no signal path");
  check(init.route_count == 0, "Init has no routes");
  check(init.output_db == 0.0f, "Init is at unity");
  bool any_env = false;
  for (const EnvData& e : init.env) any_env = any_env || e.enabled;
  check(!any_env, "Init has no envelopes switched on");
  check(!init.pitch.enabled, "Init has no pitch envelope");
  check(init_rack().count == 0, "INIT PRESET gives an empty signal path too");
}

// With no modules the stereo input comes out exactly as it went in.
void test_straight_through() {
  rack::Chain chain;
  chain.set_rate(48000.0);
  chain.load(legacy::factory_patch(0));
  std::mt19937 rng(3);
  std::uniform_real_distribution<double> u(-1.0, 1.0);
  int changed = 0;
  for (int i = 0; i < 4800; ++i) {
    const double l = u(rng), r = u(rng);
    double out_l = 0.0, out_r = 0.0;
    chain.process_stereo(l, r, out_l, out_r);
    if (out_l != l || out_r != r) ++changed;
  }
  check(changed == 0, "stereo input passes through unchanged");
}

void test_layout() {
  Editor e;
  e.set_size({1200, 800});
  e.show_page(Page::Oscillators);  // there is no such page in this build
  e.tick(0.0);
  check(e.page() == Page::Signal, "the signal path is the only page");
  check(e.find("scroll.rack") && e.find("scroll.mods"), "the signal path and the modulators are shown");
  check(!e.find("master.pitch.card") && !e.find("footer.master_pitch"), "no master pitch");
  check(!e.find("source.edit"), "the input has no oscillator editor");
  for (const char* id : {"header.tab_osc", "header.tab_signal", "header.easybake", "header.presets",
                         "header.prev", "header.next"}) {
    const Component* c = e.find(id);
    check(!c || !c->visible, std::string(id) + " is not shown");
  }
  const Component* actions = e.find("header.preset_actions");
  check(actions && actions->visible, "the menu containing settings is shown");
}

void test_skin() {
  const auto skin = bake_skin(ThemeSpec{}, 100);
  check(skin->find("static/signal") != nullptr, "the signal page is baked");
  check(skin->find("static/osc") == nullptr, "no oscillator page is baked");
  check(skin->find("classic/signal") == nullptr, "no classic layout is baked");
}

}  // namespace

int main() {
  test_preset();
  test_straight_through();
  test_layout();
  test_skin();
  std::printf(failures == 0 ? "effects ALL OK\n" : "%d effects FAILURE(S)\n", failures);
  return failures == 0 ? 0 : 1;
}
