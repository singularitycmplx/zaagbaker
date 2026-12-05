#include <memory>
#include <string>

#include "ui/editor.h"

int main() {
  using namespace zaagbaker::ui;
  auto live = std::make_unique<LiveState>();
  live->blob.preset.name = "Edited";
  live->blob.preset.author = "creator";
  live->blob.preset.ideal_note = 70;
  live->blob.baseline.name = "Original";
  live->blob.baseline.author = "creator";
  live->blob.baseline.ideal_note = 42;
  live->blob.has_baseline = true;
  live->blob.generation = 1;
  int calls = 0;
  Patch stored;
  EditorContext ctx;
  ctx.live = live.get();
  ctx.set_baseline = [&](const Patch& patch) { stored = patch; ++calls; };
  Editor editor(ctx);
  editor.tick(1.0);
  if (editor.preset().ideal_note != 70) return 1;
  editor.open_preset_actions({400, 15, 28, 28});
  if (!editor.menu() || !editor.menu()->items()[1].action) return 2;
  editor.menu()->items()[1].action();
  editor.tick(2.0);
  if (editor.preset().ideal_note != 42 || std::string(editor.preset().name) != "Original" ||
      std::string(editor.preset().author) != "creator" || calls != 1 || stored.ideal_note != 42) return 3;
  return 0;
}
