#include "ui/special_assignment.h"
#include "ui/editor_model.h"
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
    const int whole = static_cast<int>(std::floor(patch.freeze_beat));
    const int percent = std::clamp(static_cast<int>(std::lround((patch.freeze_beat - whole) * 100)), 0, 99);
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
}

bool special_assignment_at(const Patch& patch, int note, SpecialAssignment& out) {
  if (note >= 0 && note <= 127 && patch.freeze_note == note) {
    out = {SpecialAssignmentKind::EnvelopeFreeze, note};
    return true;
  }
  return false;
}

const SpecialAssignmentProvider& special_assignment_provider(SpecialAssignmentKind kind) {
  static const EnvelopeFreezeProvider freezer;
  switch (kind) { case SpecialAssignmentKind::EnvelopeFreeze: return freezer; }
  return freezer;
}

bool note_annotation_color(const Patch& patch, const Theme& theme, int note, int preview_freeze_note, Color& color) {
  if (note < 0 || note > 127) return false;
  // While auditioning a new freeze assignment, show its candidate instead of the old one.
  if (preview_freeze_note >= 0 && note == preview_freeze_note) {
    color = special_assignment_provider(SpecialAssignmentKind::EnvelopeFreeze).annotation_color(theme);
    return true;
  }
  SpecialAssignment assignment{};
  if (special_assignment_at(patch, note, assignment) &&
      !(preview_freeze_note >= 0 && assignment.kind == SpecialAssignmentKind::EnvelopeFreeze)) {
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
