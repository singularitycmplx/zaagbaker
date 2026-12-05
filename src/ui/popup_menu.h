// An animated dropdown: opens at a point, fades and settles into place, highlights the item
// under the pointer, and fades out when an item is chosen or it is dismissed.
#pragma once

#include <functional>
#include <map>
#include <string>
#include <vector>

#include "ui/component.h"

namespace zaagbaker::ui {

struct MenuItem {
  std::string label;
  std::vector<Point> glyph;  // a small line drawing, in 0..1 x 0..1 (y down); may be empty
  bool checked = false;
  bool separator = false;  // a line above this item
  bool danger = false;     // destructive: tinted differently
  int depth = 0;           // how far the label is indented (the contents of a folder are 1)
  bool keep_open = false;  // choosing it leaves the menu open (a folder that unfolds)
  std::function<void()> action;
  std::vector<MenuItem> children;  // a folder opens beside this menu
  bool folder = false;
};

class PopupMenu : public Component {
 public:
  static constexpr double kWidth = 176, kItem = 26, kPad = 6, kTitle = 24, kSeparator = 9;
  static constexpr double kOpenSeconds = 0.22, kCloseSeconds = 0.16;

  // Opens beside (x, y), moved as needed to stay inside a window of this size.
  PopupMenu(std::vector<MenuItem> items, std::string title, double x, double y, Size window, double now);
  static std::unique_ptr<PopupMenu> confirmation(std::string message, std::string cancel, std::string confirm,
                                                  std::function<void()> on_confirm, Size window, double now);
  // A modal message with one button that dismisses it. Lines of the message are split at '\n'.
  static std::unique_ptr<PopupMenu> notice(std::string title, std::string message, std::string button, Size window,
                                             double now);
  // Place a notice above a keyboard and leave the keyboard undimmed.
  void spotlight_keyboard(Rect keyboard, Size window);
  static std::unique_ptr<PopupMenu> announcement(std::string title, std::string markdown,
                                                  std::vector<MenuItem> items, Size window, double now,
                                                  std::map<std::string, Image> images = {});
  const std::string& title() const { return title_; }
  const std::string& message() const { return message_; }

  const std::vector<MenuItem>& items() const { return items_; }
  PopupMenu* submenu() const { return submenu_.get(); }
  Rect item_rect(std::size_t i) const;
  bool closing() const { return closing_; }
  bool modal() const { return modal_; }
  bool done() const { return closing_ && open_ <= 0.0; }
  double progress() const { return open_; }
  void close() { closing_ = true; }

  bool interactive() const override { return !closing_; }
  bool hit(double x, double y) const override;
  bool press(const MouseEvent& e) override;
  bool wheel(const WheelEvent& e) override;
  // Releasing the right button over an item, after dragging to it, chooses it too.
  void release(const MouseEvent& e) override;
  void hover(double x, double y) override;
  void leave() override { hot_ = -1; }
  void tick(double now) override;
  void paint(const Painter& p) override;
  void hash(Hash& h) const override;

 private:
  int item_at(double x, double y) const;
  Rect button_rect(std::size_t i) const;
  void choose(int i);

  std::vector<MenuItem> items_;
  std::string title_;
  std::string message_;
  bool modal_ = false;
  Rect backdrop_{};  // what a modal dims: the whole window
  Rect spotlight_{};
  double backdrop_opacity_ = 0.48;
  double anchor_x_, anchor_y_;
  double last_tick_, open_ = 0.0;
  bool closing_ = false;
  int hot_ = -1;
  std::vector<double> glow_;  // hover highlight of each item, 0..1
  uint64_t serial_;
  Size window_;
  std::unique_ptr<PopupMenu> submenu_;
  int open_item_ = -1;
  double scroll_ = 0, content_height_ = 0;
  struct MarkdownLine { std::string text; bool heading = false; std::string image_url; double height = 22; };
  std::vector<MarkdownLine> markdown_lines_;
  std::map<std::string, Image> markdown_images_;
  bool markdown_modal_ = false;
};

}  // namespace zaagbaker::ui
