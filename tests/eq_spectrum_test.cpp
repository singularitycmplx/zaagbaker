#include <cmath>
#include <memory>

#include "rack/chain.h"

int main() {
  using namespace zaagbaker;
  auto live = std::make_unique<ui::LiveState>();
  auto chain = std::make_unique<rack::Chain>();
  auto patch = std::make_unique<ui::Patch>();
  auto first = ui::make_module(ui::ModuleType::Eq, 11);
  auto second = ui::make_module(ui::ModuleType::Eq, 22);
  second.eq.band[0] = ui::new_band(1000, 18);
  ui::insert_module(patch->rack, first, 0);
  ui::insert_module(patch->rack, second, 1);
  chain->set_eq_taps(live->eq_taps.get());
  chain->load(*patch);
  double left, right;
  for (int i = 0; i < 8192; ++i) {
    const double signal = 0.1 * std::sin(2 * 3.141592653589793 * 1000 * i / 48000);
    chain->process_stereo(signal, -signal, left, right);
  }
  if (live->eq_taps[0].uid != 11 || live->eq_taps[1].uid != 22) return 1;
  ui::SpectrumAnalyser a, b;
  a.update(live->eq_taps[0].left, 48000, &live->eq_taps[0].right);
  b.update(live->eq_taps[1].left, 48000, &live->eq_taps[1].right);
  const int bin = static_cast<int>(std::log(1000.0 / 20.0) / std::log(1000.0) * ui::SpectrumAnalyser::kPoints);
  if (a.db(bin) < -40 || b.db(bin) < a.db(bin) + 10) return 2;
  float out[1];
  live->eq_taps[1].left.latest(out, 1);
  if (std::abs(out[0] - left) > 1e-5) return 3;
  patch->rack.count = 0;
  ui::insert_module(patch->rack, first, 0);
  chain->load(*patch);
  chain->process_stereo(0, 0, left, right);
  if (live->eq_taps[1].uid != 0) return 4;
  return 0;
}
