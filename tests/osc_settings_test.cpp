#include "ui/editor.h"
#include "rack/patch_io.h"

int main() {
  using namespace zaagbaker::ui;
  Editor editor;
  Patch patch;
  if (!add_oscillator(patch, 0, OscKind::Sub) || !add_oscillator(patch, 1, OscKind::Blend)) return 1;
  editor.set_patch(patch);
  auto* first = dynamic_cast<Button*>(editor.find("osc0.settings"));
  auto* second = dynamic_cast<Button*>(editor.find("osc1.settings"));
  auto* add = editor.find("osc.add");
  auto* rack = editor.find("oscillators.rack");
  if (!first || !second || !add || !rack || !first->action || editor.find("osc.phase") ||
      editor.find("osc.retrigger")) return 2;
  if (add->bounds().y + add->bounds().h > rack->bounds().y) return 3;
  first->action();
  auto* menu = editor.menu();
  if (!menu || menu->title() != "OSCILLATOR SETTINGS" || menu->items().size() != 5) return 4;
  menu->items()[1].action();
  menu->items()[4].action();
  if (!editor.preset().osc[0].phase_sync || editor.preset().osc[0].retrigger_mode != 2 ||
      editor.preset().osc[1].phase_sync || editor.preset().osc[1].retrigger_mode != 0) return 5;
  const auto bytes = write_patch(editor.preset());
  Patch restored;
  if (!read_patch(restored, bytes.data(), bytes.size()) || !restored.osc[0].phase_sync ||
      restored.osc[0].retrigger_mode != 2 || restored.osc[1].phase_sync || restored.osc[1].retrigger_mode != 0) return 6;
  Patch old = editor.preset();
  old.phase_sync = true;
  old.retrigger_mode = 2;
  auto old_bytes = write_patch(old);
  old_bytes.resize(old_bytes.size() - (4 + kMaxOscs * 5));
  Patch migrated;
  if (!read_patch(migrated, old_bytes.data(), old_bytes.size(), 10) || !migrated.osc[0].phase_sync ||
      !migrated.osc[1].phase_sync || migrated.osc[0].retrigger_mode != 2 || migrated.osc[1].retrigger_mode != 2)
    return 7;
  return 0;
}
