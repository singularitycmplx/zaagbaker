// What is on each page and where. To rearrange the editor, or add another EQ or envelope,
// change pages.cpp only: the skin, hit-testing and drawing follow from the components.
#pragma once

#include "ui/component.h"
#include "ui/editor_model.h"

namespace zaagbaker::ui {

// Adds the components of a page to `root`, laid out for a window of this size.
void build_page(Component& root, EditorModel& model, Page page, Size window);

}  // namespace zaagbaker::ui
