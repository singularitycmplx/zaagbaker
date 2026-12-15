#include <cmath>
#include <memory>
#include <string>

#include "ui/editor.h"
#include "ui/widgets.h"
#include "ui/renderer_cairo.h"
#include "ui/skin.h"

using namespace zaagbaker::ui;

int main(int argc, char** argv) {
  auto live = std::make_unique<LiveState>();
  EditorContext ctx;
  ctx.live = live.get();
  Editor editor(ctx);
  editor.tick(1.0);
  if (!editor.find("zaag.tools")) return 1;
  editor.open_zaag_tools();
  editor.tick(2.0);
  auto* card = dynamic_cast<Button*>(editor.find("zaag.tools.freezer"));
  if (!card || !card->action) return 2;
  card->action();
  editor.tick(3.0);
  if (live->freeze_setup.load() != 2 || live->freeze_audition_mode.load() != 0 || !editor.find("zaag.freezer.dialog")) return 3;
  auto* toggle = dynamic_cast<Button*>(editor.find("zaag.freezer.mode"));
  if (!toggle || !toggle->visible) return 4;
  toggle->action();
  if (live->freeze_audition_mode.load() != 1) return 5;
  toggle->action();
  if (live->freeze_audition_mode.load() != 2) return 9;
  toggle->action();
  if (live->freeze_audition_mode.load() != 3) return 12;
  toggle->action();
  if (live->freeze_audition_mode.load() != 0) return 10;
  auto* set = dynamic_cast<Button*>(editor.find("zaag.freezer.okay"));
  set->action();
  if (editor.preset().freezes[0].note != -1) return 6;
  editor.send(Edit::of(EditKind::IdealNote, 0, 0, 60));
  live->freeze_capture.store(pack_freeze_capture(60, 0.5f));
  set->action();
  if (editor.preset().freezes[0].note != -1 || live->freeze_setup.load() != 2) return 11;
  live->freeze_capture.store(pack_freeze_capture(84, 0.5f));
  set->action();
  if (editor.preset().freezes[0].note != -1 || live->freeze_setup.load() != 2) return 12;
  live->freeze_capture.store(pack_freeze_capture(42, 1.25f));
  live->freeze_preview_held.store(false);
  editor.set_freezer_beat(1.25);
  if (argc == 2) {
    editor.tick(3.3);
    if (!editor.find("zaag.freezer.dialog")) return 13;
    const auto size = editor.window();
    auto skin = bake_skin(ThemeSpec{}, 100, size);
    auto* surface = cairo_image_surface_create(CAIRO_FORMAT_RGB24, size.w, size.h);
    { CairoRenderer renderer(surface, 1.0); editor.draw(renderer, *skin); }
    cairo_surface_write_to_png(surface, argv[1]);
    cairo_surface_destroy(surface);
  }
  set->action();
  if (editor.preset().freezes[0].note != 42 || std::abs(editor.preset().freezes[0].beat - 1.25f) > 0.0001f ||
      live->freeze_setup.load() != 0) return 7;
  editor.tick(4.0);
  editor.tick(5.0);
  editor.open_zaag_tools();
  editor.tick(6.0);
  card = dynamic_cast<Button*>(editor.find("zaag.tools.freezer"));
  card->action();
  editor.tick(6.5);
  live->freeze_capture.store(pack_freeze_capture(43, 1.25f));
  editor.set_freezer_beat(0.02);  // adjust after releasing the second key, then save
  static_cast<Button*>(editor.find("zaag.freezer.okay"))->action();
  const auto* second = freeze_of(editor.preset(), 43);
  if (live->freeze_setup.load() != 0 || editor.preset().freezes[0].note != 42 ||
      editor.preset().freezes[0].beat != 1.25f || !second || std::abs(second->beat - 0.02f) > 0.0001f) return 8;
  // The pitch baker opens an octave above the ideal note (60), five keys each way.
  const auto open_baker = [&](double at) {
    editor.tick(at);
    editor.tick(at + 1);
    editor.open_zaag_tools();
    editor.tick(at + 2);
    auto* baker = dynamic_cast<Button*>(editor.find("zaag.tools.baker"));
    if (!baker) return false;
    baker->action();
    editor.tick(at + 3);
    return editor.find("zaag.baker.dialog") != nullptr;
  };
  // A press of a field's + or - button; false if that button cannot be used.
  double clock = 40.0;
  const auto press = [&](const std::string& field, bool up) {
    editor.tick(clock += 0.1);  // the field enables and disables its buttons as the dialog ticks
    auto* button = dynamic_cast<Button*>(editor.find(field + (up ? ".up" : ".down")));
    if (!button || !button->action) return false;
    button->action();
    return true;
  };
  const auto snap = [&](const std::string& name) {
    const auto size = editor.window();
    auto skin = bake_skin(ThemeSpec{}, 100, size);
    auto* surface = cairo_image_surface_create(CAIRO_FORMAT_RGB24, size.w, size.h);
    { CairoRenderer renderer(surface, 1.0); editor.draw(renderer, *skin); }
    cairo_surface_write_to_png(surface, (std::string(argv[1]) + name).c_str());
    cairo_surface_destroy(surface);
  };
  if (!open_baker(10) || live->bake_preview.load() != 72) return 14;
  if (live->bake_preview_below.load() != 5 || live->bake_preview_above.load() != 5) return 15;
  if (!press("zaag.baker.offset", true) || live->bake_preview.load() != 73) return 16;
  if (!press("zaag.baker.offset", false) || live->bake_preview.load() != 72) return 17;
  // 12 down to 6 is anchor 66. One step further would put the ideal note inside the keys: refused.
  for (int i = 0; i < 6; ++i)
    if (!press("zaag.baker.offset", false)) return 18;
  if (live->bake_preview.load() != 66) return 19;
  if (!press("zaag.baker.offset", false) || live->bake_preview.load() != 66) return 20;
  // Keys above: five up to the most, twelve, and no further.
  for (int i = 0; i < 7; ++i)
    if (!press("zaag.baker.above", true)) return 22;
  if (live->bake_preview_above.load() != 12 || press("zaag.baker.above", true)) return 23;
  if (argc == 2) {
    editor.tick(24);
    editor.tick(25);
    snap(".baker.png");
  }
  dynamic_cast<Button*>(editor.find("zaag.baker.okay"))->action();
  editor.tick(26);
  editor.tick(27);
  const Patch& saved = editor.preset();
  if (saved.bake_note != 66 || saved.bake_below != 5 || saved.bake_above != 12 || live->bake_preview.load() != -1) return 24;
  editor.open_zaag_tools();
  editor.tick(28);
  if (editor.find("zaag.tools.assignment.66")) return 25;  // saved assignments are not listed in the menu
  if (argc == 2) {
    editor.tick(29);
    snap(".tools.png");
  }
  return 0;
}
