// The preset browser: a panel over the whole editor. The installed folder tree and the community
// lists on the left, presets as cards or rows in the middle, the chosen community preset's details
// on the right, and the account and sharing forms on top. Built from a BrowserModel and built again
// whenever that changes.
#pragma once

#include "ui/browser_model.h"
#include "ui/component.h"
#include "ui/editor_model.h"

namespace zaagbaker::ui {

class PresetBrowser : public Component {
 public:
  static constexpr double kMargin = 18, kHeader = 70, kSidebar = 232, kDetail = 316;

  PresetBrowser(EditorModel& editor, BrowserModel& model, Size window);
  // The revision of the model the components were built from.
  unsigned built() const { return built_; }

  bool interactive() const override { return true; }
  bool press(const MouseEvent& e) override;  // a click beside the panel closes
  bool wheel(const WheelEvent&) override { return true; }
  void paint(const Painter& p) override;
  void hash(Hash& h) const override;

 private:
  void build_header();
  void build_sidebar();
  void build_main(const Rect& area);
  void build_detail(const Rect& area, const community::Card& card);
  void build_form();
  void build_toast();

  EditorModel& editor_;
  BrowserModel& model_;
  Rect panel_, main_;
  unsigned built_ = 0;
};

}  // namespace zaagbaker::ui
