// A blend oscillator's blend is used only by its two blend waves; any other wave forces it to 0.
#include "ui/editor_state.h"

using namespace zaagbaker::ui;

int main() {
  Patch p{};
  add_oscillator(p, 0, OscKind::Blend);
  apply_edit(p, Edit::of(EditKind::Oscillator, 0, kOscParamWave, 5));  // INIT SAW / BLEND
  apply_edit(p, Edit::of(EditKind::Oscillator, 0, kOscParamBlend, 0.6f));
  if (p.osc[0].blend != 0.6f) return 1;  // a blend wave keeps its blend
  apply_edit(p, Edit::of(EditKind::Oscillator, 0, kOscParamWave, 2));  // SAW: no blend
  if (p.osc[0].blend != 0.0f || wave_uses_blend(p.osc[0])) return 2;
  apply_edit(p, Edit::of(EditKind::Oscillator, 0, kOscParamBlend, 0.4f));
  if (p.osc[0].blend != 0.0f) return 3;  // and it cannot be set while the wave has none
  apply_edit(p, Edit::of(EditKind::Oscillator, 0, kOscParamWave, 5));  // INIT SAW / BLEND
  apply_edit(p, Edit::of(EditKind::Oscillator, 0, kOscParamBlend, 0.4f));
  if (p.osc[0].blend != 0.4f) return 4;
  return 0;
}
