// Generic view of a key assignment. Providers describe and populate their own popup content;
// the keyboard owns the popup frame and removal action.
#pragma once
#include "ui/component.h"
#include "rack/patch.h"
#include "rack/pitch_bake.h"

namespace zaagbaker::ui {
class EditorModel;

enum class SpecialAssignmentKind { EnvelopeFreeze, PitchBake };
struct SpecialAssignment {
  SpecialAssignmentKind kind;
  int note;
};

class SpecialAssignmentProvider {
 public:
  virtual ~SpecialAssignmentProvider() = default;
  // Each tool owns the color of its keyboard annotation.
  virtual Color annotation_color(const Theme& theme) const = 0;
  virtual void render(const Painter& painter, const Rect& content, const SpecialAssignment& assignment,
                      const Patch& patch) const = 0;
  // Optional provider-owned interactive controls. The shared Remove button is added separately.
  virtual void add_controls(Component& popup, const Rect& content, const SpecialAssignment& assignment,
                            EditorModel& model) const = 0;
};

// The registry adapts the existing preset representation without changing its saved format.
bool special_assignment_at(const Patch& patch, int note, SpecialAssignment& out);
const SpecialAssignmentProvider& special_assignment_provider(SpecialAssignmentKind kind);
// Resolve both ideal-note and tool markers through the same keyboard annotation path.
// preview_freeze_note is the candidate being auditioned, or -1 outside its wizard; preview_bake is
// the candidate keys, or none.
bool note_annotation_color(const Patch& patch, const Theme& theme, int note, int preview_freeze_note, Color& color,
                           const BakeBlock& preview_bake = {});
}
