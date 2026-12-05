// The Distortion module with a mode gives the same sound as the separate module it replaces, for
// each mode, and the modes differ from one another.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <vector>

#include "rack/chain.h"
#include "rack/patch.h"
#include "rack/legacy.h"
#include "rack/patch_io.h"
#include "ui/editor.h"
#include "ui/rack_view.h"

using namespace zaagbaker;
using namespace zaagbaker::ui;

// The output of a chain holding one module of the given rack, for a steady tone.
static std::vector<double> render(const Rack& rack) {
  Patch patch = legacy::factory_patch(0);
  patch.rack = rack;
  rack::Chain chain;
  chain.set_rate(48000.0);
  chain.load(patch);
  chain.reset();
  std::vector<double> out;
  for (int i = 0; i < 4800; ++i) {
    const double in = 0.8 * std::sin(2.0 * 3.14159265358979323846 * 220.0 * i / 48000.0);
    double l = 0.0, r = 0.0;
    chain.process_stereo(in, in, l, r);
    out.push_back(l);
  }
  return out;
}

static Rack one(ModuleType type, int uid, float drive, float mode) {
  Rack rack;
  ModuleData m = make_module(type, uid);
  m.p[0] = drive;
  if (type == ModuleType::Distortion) m.p[1] = mode;
  insert_module(rack, m, 0);
  return rack;
}

int main() {
  struct Case {
    ModuleType old;
    float mode;
  };
  const Case cases[] = {{ModuleType::Saturator, 0.0f}, {ModuleType::TubeSat, 1.0f}, {ModuleType::HardClip, 2.0f}};
  std::vector<std::vector<double>> per_mode;
  for (const Case& c : cases) {
    const std::vector<double> before = render(one(c.old, 1, 60.0f, 0.0f));
    const std::vector<double> after = render(one(ModuleType::Distortion, 1, 60.0f, c.mode));
    double peak = 0.0;
    for (std::size_t i = 0; i < before.size(); ++i) {
      if (std::fabs(before[i] - after[i]) > 1e-12) {
        std::printf("FAIL: mode %d differs from its module at sample %zu\n", static_cast<int>(c.mode), i);
        return 1;
      }
      peak = std::max(peak, std::fabs(after[i]));
    }
    if (peak < 0.05) {
      std::printf("FAIL: mode %d is silent\n", static_cast<int>(c.mode));
      return 2;
    }
    per_mode.push_back(after);
  }
  // The three modes are three different sounds.
  for (std::size_t a = 0; a < per_mode.size(); ++a)
    for (std::size_t b = a + 1; b < per_mode.size(); ++b) {
      double diff = 0.0;
      for (std::size_t i = 0; i < per_mode[a].size(); ++i) diff = std::max(diff, std::fabs(per_mode[a][i] - per_mode[b][i]));
      if (diff < 1e-3) {
        std::printf("FAIL: modes %zu and %zu sound the same\n", a, b);
        return 3;
      }
    }
  // A saved preset's mode is read back as the same mode, and an out-of-range mode is brought into range.
  ModuleData d = make_module(ModuleType::Distortion, 1);
  d.p[1] = 7.0f;
  if (rack::DistortionModule::mode_of(d) != 2) return 4;
  // It is saved and loaded with its mode, in a preset's patch data.
  Patch saved = legacy::factory_patch(0);
  saved.rack = one(ModuleType::Distortion, 1, 40.0f, 1.0f);
  const auto bytes = write_patch(saved);
  Patch loaded = legacy::factory_patch(0);
  if (!read_patch(loaded, bytes.data(), bytes.size()) || loaded.rack.count != 1) return 5;
  const ModuleData& back = loaded.rack.modules[0];
  if (back.type != ModuleType::Distortion || back.p[0] != 40.0f || back.p[1] != 1.0f) return 6;
  Editor editor(EditorContext{});
  const int uid = next_uid(editor.preset().rack);
  const auto module = make_module(ModuleType::Distortion, uid);
  editor.send(Edit::insert(module, 0));
  RackColumn column(editor);
  ModuleCard card(editor, column, uid);
  card.set_bounds({0, 0, card_width(module), card_height(module, false)});
  const auto* mode = card.find(card.id + ".mode");
  const auto* graph = card.find(card.id + ".graph");
  const auto* knob = card.find(card.id + ".p0");
  if (!mode || !graph || !knob) return 7;
  const Rect m = mode->bounds(), g = graph->bounds(), k = knob->bounds();
  if (m.y < kCardHeader || m.y + m.h > g.y || m.x != g.x || g.w != g.h || g.x + g.w > k.x) return 8;
  std::printf("distortion ok\n");
  return 0;
}
