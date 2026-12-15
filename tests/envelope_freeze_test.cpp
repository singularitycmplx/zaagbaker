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
  if (patch.freezes[0].note != -1) return 14;
  apply_edit(patch, Edit::of(EditKind::EnvelopeFreeze, 41, 0, 1.5f));
  apply_edit(patch, Edit::of(EditKind::IdealNote, 0, 0, 41));
  if (patch.ideal_note != 55) return 15;
  const auto bytes = write_patch(patch);
  Patch restored{};
  if (!read_patch(restored, bytes.data(), bytes.size()) || restored.freezes[0].note != 41 ||
      !near(restored.freezes[0].beat, 1.5)) return 8;
  const auto shared = zaagbaker::fxp::decode(zaagbaker::fxp::encode(patch, 0));
  if (!shared || shared->patch.freezes[0].note != 41 || !near(shared->patch.freezes[0].beat, 1.5)) return 16;
  const auto truncated = bytes.size() - 1;
  if (read_patch(restored, bytes.data(), truncated)) return 9;
  apply_edit(patch, Edit::of(EditKind::EnvelopeFreeze, 41, 1, 0));  // removes the freezer on 41
  const auto old = write_patch(patch);
  restored.freezes[0].note = 99;
  if (!read_patch(restored, old.data(), old.size()) || restored.freezes[0].note != -1) return 10;
  // Several freezers: a new key takes a free slot, and only the same key is replaced.
  const auto in_use = [](const Patch& p) {
    int n = 0;
    for (const FreezeKey& k : p.freezes) n += k.note >= 0;
    return n;
  };
  Patch many{};
  for (int k = 0; k < 3; ++k) apply_edit(many, Edit::of(EditKind::EnvelopeFreeze, 40 + k, 0, 0.5f + k));
  if (in_use(many) != 3) return 19;
  apply_edit(many, Edit::of(EditKind::EnvelopeFreeze, 41, 0, 3.0f));
  if (in_use(many) != 3 || freeze_of(many, 41)->beat != 3.0f || freeze_of(many, 40)->beat != 0.5f ||
      freeze_of(many, 42)->beat != 2.5f) return 20;
  for (int k = 0; k < 5; ++k) apply_edit(many, Edit::of(EditKind::EnvelopeFreeze, 50 + k, 0, 1.0f));
  if (in_use(many) != kMaxFreezes) return 21;
  apply_edit(many, Edit::of(EditKind::EnvelopeFreeze, 60, 0, 1.0f));  // full: refused, nothing replaced
  if (freeze_of(many, 60) || in_use(many) != kMaxFreezes || freeze_of(many, 40) == nullptr) return 22;
  const auto many_bytes = write_patch(many);
  Patch back{};
  if (!read_patch(back, many_bytes.data(), many_bytes.size()) || in_use(back) != kMaxFreezes ||
      back.freezes[2].note != 42 || back.freezes[2].beat != 2.5f) return 23;
  return 0;
}
