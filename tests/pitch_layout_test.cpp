#include "ui/editor.h"

int main() {
  using namespace zaagbaker::ui;
  Editor editor;
  for (const Size size : {Size{1100, 800}, Size{1200, 800}, Size{2000, 1300}}) {
    editor.set_size(size);
    const auto* card = editor.find("master.pitch.card");
    const auto* knob = editor.find("footer.master_pitch");
    const auto* glide = editor.find("footer.key_glide");
    const auto* mapping = editor.find("master.pitch.mapping");
    const auto* algorithm = editor.find("master.pitch.algorithm");
    const auto* settings = editor.find("master.pitch.settings");
    if (!card || !knob || !glide || !mapping || !algorithm || !settings) return 1;
    const Rect c = card->bounds(), k = knob->footprint(), m = mapping->bounds(), a = algorithm->bounds(), s = settings->bounds();
    const Rect g = glide->footprint();
    if (k.x + k.w > g.x || g.x + g.w > m.x || m.x + m.w > s.x || a.x + a.w > s.x || s.x + s.w > c.x + c.w ||
        s.y < c.y || s.y + s.h > c.y + c.h || a.w < 90 || s.w != 20 || s.h != 20 ||
        m.x != a.x || m.w != a.w || s.y >= a.y) return 2;
  }
  return 0;
}
