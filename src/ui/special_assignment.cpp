#include "ui/special_assignment.h"
#include "ui/editor_model.h"
#include "rack/envelope_freeze.h"
#include "rack/pitch_bake.h"
#include "ui/widgets.h"

#include <algorithm>
#include <cmath>
#include <string>

namespace zaagbaker::ui {
namespace {
class EnvelopeFreezeProvider final : public SpecialAssignmentProvider {
 public:
  Color annotation_color(const Theme&) const override { return rgb(0x42b9ff); }
  void render(const Painter& p, const Rect& r, const SpecialAssignment& assignment, const Patch& patch) const override {
    static const char* names[] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
    const FreezeKey* key = freeze_of(patch, assignment.note);
    const float beat = key ? key->beat : 0.0f;
    const int whole = static_cast<int>(std::floor(beat));
    const int percent = std::clamp(static_cast<int>(std::lround((beat - whole) * 100)), 0, 99);
    p.label(r.x, r.y + 14, "ENVELOPE FREEZER", 11, p.t.text, true);
    p.label(r.x + r.w, r.y + 14, std::string(names[assignment.note % 12]) + std::to_string(assignment.note / 12 - 1),
            10, p.t.primary, true, Align::Right);
    p.label(r.x, r.y + 34, "Hold this key to freeze envelopes", 10, p.t.text_dim);
    p.label(r.x, r.y + 50, "at Beat " + std::to_string(whole + 1) + " : " + std::to_string(percent) + "% duty cycle", 10, p.t.primary, true);
  }
  void add_controls(Component& popup, const Rect& r, const SpecialAssignment& assignment, EditorModel& model) const override {
    auto& edit = popup.add<Button>("EDIT", [&model, assignment] { model.edit_special_assignment(assignment); });
    edit.id = "special.assignment.edit";
    edit.set_bounds({r.x, r.y + 62, 72, 28});
  }
};

std::string key_name(int note) {
  static const char* names[] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
  return std::string(names[note % 12]) + std::to_string(note / 12 - 1);
}

class PitchBakeProvider final : public SpecialAssignmentProvider {
 public:
  Color annotation_color(const Theme&) const override { return rgb(0x5ed67a); }
  void render(const Painter& p, const Rect& r, const SpecialAssignment& assignment, const Patch& patch) const override {
    const BakeBlock block = block_of(patch);
    const int semitones = assignment.note - block.anchor;
    p.label(r.x, r.y + 14, "PITCH BAKER", 11, p.t.text, true);
    p.label(r.x + r.w, r.y + 14, key_name(assignment.note), 10, p.t.primary, true, Align::Right);
    if (patch.ideal_note >= 0)
      p.label(r.x, r.y + 34, "Plays " + key_name(patch.ideal_note) + (semitones < 0 ? " " : " +") +
                                 std::to_string(semitones) + " st", 10, p.t.text_dim);
    p.label(r.x, r.y + 50, "Keys " + key_name(block.lo()) + " to " + key_name(block.hi()), 10, p.t.primary, true);
  }
  void add_controls(Component& popup, const Rect& r, const SpecialAssignment& assignment, EditorModel& model) const override {
    auto& edit = popup.add<Button>("EDIT", [&model, assignment] { model.edit_special_assignment(assignment); });
    edit.id = "special.assignment.edit";
    edit.set_bounds({r.x, r.y + 62, 72, 28});
  }
};
}

bool special_assignment_at(const Patch& patch, int note, SpecialAssignment& out) {
  if (note >= 0 && note <= 127 && freeze_index(patch, note) >= 0) {
    out = {SpecialAssignmentKind::EnvelopeFreeze, note};
    return true;
  }
  if (note >= 0 && note <= 127 && block_of(patch).has(note)) {
    out = {SpecialAssignmentKind::PitchBake, note};
    return true;
  }
  return false;
}

const SpecialAssignmentProvider& special_assignment_provider(SpecialAssignmentKind kind) {
  static const EnvelopeFreezeProvider freezer;
  static const PitchBakeProvider baker;
  switch (kind) {
    case SpecialAssignmentKind::EnvelopeFreeze: return freezer;
    case SpecialAssignmentKind::PitchBake: return baker;
  }
  return freezer;
}

bool note_annotation_color(const Patch& patch, const Theme& theme, int note, int preview_freeze_note, Color& color,
                           const BakeBlock& preview_bake) {
  if (note < 0 || note > 127) return false;
  // While auditioning a new freeze assignment, show its candidate instead of the old one.
  if (preview_freeze_note >= 0 && note == preview_freeze_note) {
    color = special_assignment_provider(SpecialAssignmentKind::EnvelopeFreeze).annotation_color(theme);
    return true;
  }
  if (preview_bake.has(note)) {
    color = special_assignment_provider(SpecialAssignmentKind::PitchBake).annotation_color(theme);
    return true;
  }
  SpecialAssignment assignment{};
  if (special_assignment_at(patch, note, assignment) &&
      !(preview_freeze_note >= 0 && assignment.kind == SpecialAssignmentKind::EnvelopeFreeze) &&
      !(preview_bake.anchor >= 0 && assignment.kind == SpecialAssignmentKind::PitchBake)) {
    color = special_assignment_provider(assignment.kind).annotation_color(theme);
    return true;
  }
  if (note == patch.ideal_note) {
    color = theme.primary;
    return true;
  }
  return false;
}
}
