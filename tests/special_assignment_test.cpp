#include <memory>

#include "ui/editor.h"
#include "ui/piano.h"
#include "ui/special_assignment.h"
#include "ui/renderer_cairo.h"
#include "ui/skin.h"
#include "rack/fxp.h"

using namespace zaagbaker::ui;

int main(int argc, char** argv) {
  auto live = std::make_unique<LiveState>();
  auto notes = std::make_unique<NoteQueue>();
  auto edits = std::make_unique<EditQueue>();
  EditorContext ctx;
  ctx.live = live.get(); ctx.notes = notes.get(); ctx.edits = edits.get();
  Editor editor(ctx);
  editor.tick(0.5);
  Patch patch{};
  patch.freeze_note = 60; patch.freeze_beat = 1.55f; patch.ideal_note = 61;
  const Theme theme = derive_theme(ThemeSpec{});
  Color color;
  if (!note_annotation_color(patch, theme, 60, -1, color) ||
      !(color == special_assignment_provider(SpecialAssignmentKind::EnvelopeFreeze).annotation_color(theme))) return 16;
  if (!note_annotation_color(patch, theme, 61, -1, color) || !(color == theme.primary)) return 17;
  if (note_annotation_color(patch, theme, 60, 62, color) ||
      !note_annotation_color(patch, theme, 62, 62, color) || !(color == rgb(0x42b9ff))) return 18;
  const Rect white{10, 20, 24, 72}, black{30, 20, 14, 44};
  const Rect white_marker = note_annotation_bounds(white), black_marker = note_annotation_bounds(black);
  if (white_marker.y + white_marker.h != white.y + white.h ||
      black_marker.y + black_marker.h != black.y + black.h || white_marker.h != black_marker.h ||
      white_marker.x != white.x + 1 || black_marker.x != black.x + 1) return 19;
  editor.set_patch(patch);
  editor.tick(1.0);
  SpecialAssignment a{};
  if (!special_assignment_at(editor.preset(), 60, a) || a.kind != SpecialAssignmentKind::EnvelopeFreeze ||
      a.note != 60 || special_assignment_at(editor.preset(), 61, a)) return 1;
  const auto key = [&] {
    const Rect piano = editor.find("piano")->bounds();
    const double w = piano.w / 43.0;
    return Rect{piano.x + 14 * w, piano.y, w, piano.h};  // C4 / MIDI 60
  }();
  editor.move(key.x + key.w / 2, key.y + key.h - 4);
  auto* popup = editor.find("special.assignment.popup");
  auto* remove = editor.find("special.assignment.remove");
  if (!popup || !remove || !editor.find("special.assignment.edit")) return 2;
  // A slow move up from the key, through the gap, keeps the popover open.
  {
    const Rect above = popup->bounds();
    const double gap_y = (above.y + above.h + key.y) / 2;
    if (!(key.y - (above.y + above.h) >= 8)) return 16;  // there is a gap to cross
    editor.move(key.x + key.w / 2, gap_y);
    if (!editor.find("special.assignment.popup")) return 17;
  }
  editor.move(2, 80);
  if (editor.find("special.assignment.popup")) return 14;
  editor.move(key.x + key.w / 2, key.y + key.h - 4);
  popup = editor.find("special.assignment.popup");
  remove = editor.find("special.assignment.remove");
  if (!popup || !remove) return 15;
  if (argc == 2) {
    const auto size = editor.window();
    auto skin = bake_skin(ThemeSpec{}, 100, size);
    auto* surface = cairo_image_surface_create(CAIRO_FORMAT_RGB24, size.w, size.h);
    { CairoRenderer renderer(surface, 1.0); editor.draw(renderer, *skin); }
    cairo_surface_write_to_png(surface, argv[1]);
    cairo_surface_destroy(surface);
  }
  const Rect box = popup->bounds();
  // Cross directly from the key into the popup, then reach its independently-owned remove button.
  editor.move(key.x + key.w / 2, box.y + box.h - 1);
  if (!editor.find("special.assignment.popup")) return 3;
  const Rect button = remove->bounds();
  editor.move(button.x + button.w / 2, button.y + button.h / 2);
  editor.press(button.x + button.w / 2, button.y + button.h / 2, MouseButton::Left, false, false, 2.0);
  editor.release(button.x + button.w / 2, button.y + button.h / 2, MouseButton::Left);
  editor.tick(2.1);
  if (editor.preset().freeze_note != -1 || editor.find("special.assignment.popup")) return 4;
  const auto saved = zaagbaker::fxp::decode(zaagbaker::fxp::encode(editor.preset(), 0));
  if (!saved || saved->patch.freeze_note != -1) return 13;
  bool removed = false;
  edits->drain([&](const Edit& e) { if (e.kind == EditKind::EnvelopeFreeze && e.uid == -1) removed = true; });
  if (!removed) return 5;
  editor.press(key.x + key.w / 2, key.y + key.h - 4, MouseButton::Left, false, false, 3.0);
  editor.release(key.x + key.w / 2, key.y + key.h - 4, MouseButton::Left);
  bool on = false, off = false;
  notes->drain([&](const NoteEvent& e) { if (e.pitch == 60) { on |= e.on; off |= !e.on; } });
  if (!on || !off) return 6;
  editor.set_patch(patch);
  editor.tick(4.0);
  editor.move(key.x + key.w / 2, key.y + key.h - 4);
  auto* edit = editor.find("special.assignment.edit");
  if (!edit) return 7;
  const Rect edit_rect = edit->bounds();
  editor.move(edit_rect.x + edit_rect.w / 2, edit_rect.y + edit_rect.h / 2);
  editor.press(edit_rect.x + edit_rect.w / 2, edit_rect.y + edit_rect.h / 2, MouseButton::Left, false, false, 5.0);
  editor.release(edit_rect.x + edit_rect.w / 2, edit_rect.y + edit_rect.h / 2, MouseButton::Left);
  editor.tick(5.1);
  if (!editor.find("zaag.freezer.dialog") || live->freeze_setup.load() != 2) return 8;
  editor.escape();
  if (editor.preset().freeze_note != 60) return 9;  // cancel keeps the previous assignment
  editor.tick(6.0);
  editor.tick(7.0);
  patch.freeze_note = 20;  // not represented on the on-screen keyboard
  editor.set_patch(patch);
  editor.open_zaag_tools();
  editor.tick(8.0);
  if (!editor.find("zaag.tools.assignment.20")) return 10;
  auto* remove_offscreen = editor.find("special.assignment.remove");
  if (!remove_offscreen) return 11;
  const Rect offscreen_button = remove_offscreen->bounds();
  editor.press(offscreen_button.x + 40, offscreen_button.y + 14, MouseButton::Left, false, false, 9.0);
  editor.release(offscreen_button.x + 40, offscreen_button.y + 14, MouseButton::Left);
  editor.tick(9.1);
  if (editor.preset().freeze_note != -1) return 12;
  return 0;
}
