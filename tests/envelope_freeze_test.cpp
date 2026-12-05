#include <cmath>

#include "rack/envelope_freeze.h"
#include "rack/patch_io.h"
#include "rack/fxp.h"
#include "ui/editor_state.h"

using namespace zaagbaker::ui;

int main() {
  Patch patch{};
  patch.mod_count = 2;
  patch.mod_order[0] = 0;
  patch.mod_order[1] = 1;
  patch.env[0].beats = 1;
  patch.env[1].beats = 2;
  auto near = [](double a, double b) { return std::abs(a - b) < 1e-6; };
  if (!near(freeze_max_beats(patch), 2)) return 1;
  // Held audition wraps within the longest envelope (2 beats) and keeps its fraction.
  if (!near(freeze_capture_beats(patch, 55, false), 1)) return 2;
  if (!near(freeze_capture_beats(patch, 5.3, false), 1.3)) return 17;
  if (!near(freeze_capture_beats(patch, 4, false), 0)) return 18;
  if (!near(freeze_capture_beats(patch, 5.25, true), 0.25)) return 3;
  if (!near(freeze_envelope_position(1.5, 1, 1), 1)) return 4;
  if (!near(freeze_envelope_position(1.5, 1, 3), 0.5)) return 5;
  if (!near(freeze_envelope_position(1.5, 2, 2), 0.25)) return 6;
  const double saved = freeze_capture_beats(patch, 55, false);
  patch.env[1].beats = 8;
  if (!near(saved, 1) || !near(freeze_envelope_position(saved, patch.env[1].beats, 1), 0.125)) return 7;
  patch.ideal_note = 55;
  if (freeze_note_assignable(patch, 55) || freeze_note_assignable(patch, 84) ||
      freeze_note_assignable(patch, 108) || !freeze_note_assignable(patch, 77)) return 13;
  apply_edit(patch, Edit::of(EditKind::EnvelopeFreeze, 55, 0, 1.0f));
  if (patch.freeze_note != -1) return 14;
  apply_edit(patch, Edit::of(EditKind::EnvelopeFreeze, 41, 0, 1.5f));
  apply_edit(patch, Edit::of(EditKind::IdealNote, 0, 0, 41));
  if (patch.ideal_note != 55) return 15;
  const auto bytes = write_patch(patch);
  Patch restored{};
  if (!read_patch(restored, bytes.data(), bytes.size()) || restored.freeze_note != 41 ||
      !near(restored.freeze_beat, 1.5)) return 8;
  const auto shared = zaagbaker::fxp::decode(zaagbaker::fxp::encode(patch, 0));
  if (!shared || shared->patch.freeze_note != 41 || !near(shared->patch.freeze_beat, 1.5)) return 16;
  const auto truncated = bytes.size() - 1;
  if (read_patch(restored, bytes.data(), truncated)) return 9;
  apply_edit(patch, Edit::of(EditKind::EnvelopeFreeze, -1, 0, 0));
  const auto old = write_patch(patch);
  restored.freeze_note = 99;
  if (!read_patch(restored, old.data(), old.size()) || restored.freeze_note != -1) return 10;
  return 0;
}
