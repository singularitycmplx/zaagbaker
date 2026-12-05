// The sample picker: a dialog over the editor that lists the WAV files of the sample folder,
// with its folders to open and close, and gives a sampler the one chosen.
#pragma once

#include <string>

#include "ui/component.h"
#include "ui/editor_model.h"
#include "ui/modal.h"
#include "ui/sample_library.h"

namespace zaagbaker::ui {

class SampleDialog : public Modal {
 public:
  static constexpr double kRow = 28;
  // `slot`: the sampler choosing. `message`: shown under the list (why a file was refused).
  SampleDialog(EditorModel& model, int slot, Size window, std::string message);
  int slot() const { return slot_; }
  const std::string& message() const { return message_; }

  bool interactive() const override { return true; }
  bool press(const MouseEvent&) override { return true; }  // nothing behind is reached
  void paint(const Painter& p) override;
  void hash(Hash& h) const override { h.add(message_); }

 private:
  void choose(const std::filesystem::path& file);

  EditorModel& model_;
  int slot_;
  std::string message_, folder_;
  bool empty_ = false;
  Rect box_{}, list_{};
};

}  // namespace zaagbaker::ui
