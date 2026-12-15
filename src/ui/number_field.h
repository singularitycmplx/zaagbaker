// A whole number in a rounded box, with a button either side: - takes it down a step, + up.
// Each step asks `set` for the new value. `set` returns "" when the value is taken, or the reason
// it is not, and the box flashes. A button that cannot step any further is disabled.
#pragma once

#include <algorithm>
#include <functional>
#include <string>
#include <utility>

#include "ui/widgets.h"

namespace zaagbaker::ui {

class NumberField : public Component {
 public:
  NumberField(std::string name, int min, int max, std::function<int()> value,
              std::function<std::string(int)> set, bool sign = false)
      : name_(std::move(name)),
        min_(min),
        max_(max),
        value_(std::move(value)),
        set_(std::move(set)),
        sign_(sign),
        down_(&add<Button>("-")),
        up_(&add<Button>("+")) {}

  Button& down() { return *down_; }  // the - button, for its id
  Button& up() { return *up_; }      // the + button, for its id

  void on_layout() override {
    const double side = std::max(0.0, bounds_.h - 8);
    down_->set_bounds({bounds_.x + 4, bounds_.y + 4, side, side});
    up_->set_bounds({bounds_.x + bounds_.w - side - 4, bounds_.y + 4, side, side});
  }

  void tick(double now) override {
    const double dt = last_tick_ < 0 ? 0.0 : std::clamp(now - last_tick_, 0.0, 0.1);
    last_tick_ = now;
    flash_ = std::max(0.0, flash_ - dt * 2.5);
    const int v = value_();
    down_->action = v > min_ ? std::function<void()>([this] { step(-1); }) : std::function<void()>();
    up_->action = v < max_ ? std::function<void()>([this] { step(1); }) : std::function<void()>();
  }

  void paint(const Painter& p) override {
    p.r.fill(bounds_, 8, p.t.well);
    p.r.stroke(bounds_, 8, flash_ > 0 ? rgb(0xff5d6c).with(flash_) : p.t.text.with(0.25), 1);
    const int v = value_();
    const std::string text = sign_ && v > 0 ? "+" + std::to_string(v) : std::to_string(v);
    p.label(bounds_.x + bounds_.w / 2, bounds_.y + bounds_.h / 2 + 5, text, 14, p.t.text, true, Align::Center);
    p.label(bounds_.x + 2, bounds_.y - 6, name_, 9, p.t.text_dim, true);
  }

  void hash(Hash& h) const override { h.add(value_()).add(static_cast<int>(flash_ * 100)); }

 private:
  void step(int by) {
    const int next = std::clamp(value_() + by, min_, max_);
    flash_ = set_(next).empty() ? 0.0 : 1.0;
  }

  std::string name_;
  int min_, max_;
  std::function<int()> value_;
  std::function<std::string(int)> set_;
  bool sign_;
  Button* down_;
  Button* up_;
  double flash_ = 0.0;
  double last_tick_ = -1.0;
};

}  // namespace zaagbaker::ui
