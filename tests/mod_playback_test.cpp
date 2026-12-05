#include <cstdio>

#include "rack/patch_io.h"
#include "ui/editor_state.h"

using namespace zaagbaker::ui;

int main() {
  Patch patch;
  const int slot = free_mod_slot(patch);
  apply_edit(patch, Edit::of(EditKind::ModAdd, slot, 0));
  if (mod_playback_mode(patch, slot) != 1) return 1;
  for (int mode = 1; mode <= 3; ++mode) {
    apply_edit(patch, Edit::of(EditKind::MacroMode, slot, mode));
    if (mod_playback_mode(patch, slot) != mode || patch.env[slot].loop != (mode == 3)) return 2;
    const auto bytes = write_patch(patch);
    Patch loaded;
    if (!read_patch(loaded, bytes.data(), bytes.size()) || loaded.macro[slot] ||
        mod_playback_mode(loaded, slot) != mode) return 3;
  }
  patch.macro_mode[slot] = 0;
  patch.env[slot].loop = true;
  if (mod_playback_mode(patch, slot) != 3) return 4;
  patch.env[slot].loop = false;
  if (mod_playback_mode(patch, slot) != 1) return 5;
  std::puts("modulator playback modes: ok");
  return 0;
}
