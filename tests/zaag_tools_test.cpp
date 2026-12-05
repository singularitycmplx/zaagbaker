#include <cmath>
#include <memory>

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
  if (live->freeze_audition_mode.load() != 0) return 10;
  auto* set = dynamic_cast<Button*>(editor.find("zaag.freezer.okay"));
  set->action();
  if (editor.preset().freeze_note != -1) return 6;
  editor.send(Edit::of(EditKind::IdealNote, 0, 0, 60));
  live->freeze_capture.store(pack_freeze_capture(60, 0.5f));
  set->action();
  if (editor.preset().freeze_note != -1 || live->freeze_setup.load() != 2) return 11;
  live->freeze_capture.store(pack_freeze_capture(84, 0.5f));
  set->action();
  if (editor.preset().freeze_note != -1 || live->freeze_setup.load() != 2) return 12;
  live->freeze_capture.store(pack_freeze_capture(42, 1.25f));
  live->freeze_preview_held.store(false);  // release must not discard the captured position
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
  if (editor.preset().freeze_note != 42 || std::abs(editor.preset().freeze_beat - 1.25f) > 0.0001f ||
      live->freeze_setup.load() != 0) return 7;
  editor.tick(4.0);
  editor.tick(5.0);
  editor.open_zaag_tools();
  editor.tick(6.0);
  card = dynamic_cast<Button*>(editor.find("zaag.tools.freezer"));
  card->action();
  editor.tick(6.5);
  editor.escape();
  if (live->freeze_setup.load() != 0 || editor.preset().freeze_note != 42) return 8;
  return 0;
}
