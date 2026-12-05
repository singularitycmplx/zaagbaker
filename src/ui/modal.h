// The one way a modal dialog comes and goes. It fades in when it appears; when it is closed it
// fades out, and only then does its owner take it down. The editor paints a modal and everything
// in it as one group, so the whole dialog fades together. While it is closing it takes no input.
#pragma once

#include <algorithm>

#include "ui/component.h"

namespace zaagbaker::ui {

// When a modal appeared, and when it began to close, in seconds. Negative: not yet.
struct ModalClock {
  double opened = -1.0;
  double closed = -1.0;
};

inline constexpr double kModalOpenSeconds = 0.20, kModalCloseSeconds = 0.16;

// 0 while it is not there, 1 once it is shown in full.
inline double modal_fade(const ModalClock& clock, double now) {
  auto ease = [](double t) {
    t = std::clamp(t, 0.0, 1.0);
    return t * t * (3.0 - 2.0 * t);
  };
  if (clock.closed >= 0.0) return 1.0 - ease((now - clock.closed) / kModalCloseSeconds);
  if (clock.opened < 0.0) return 0.0;
  return ease((now - clock.opened) / kModalOpenSeconds);
}

class Modal : public Component {
 public:
  // An owner that knows when the dialog appeared passes it; otherwise it starts with the first tick.
  explicit Modal(ModalClock clock = {}) : clock_(clock) {}

  void close(double now) {
    if (!closing()) clock_.closed = now;
  }
  bool closing() const { return clock_.closed >= 0.0; }
  // Closed, and faded out: the owner takes it down.
  bool done(double now) const { return closing() && now - clock_.closed >= kModalCloseSeconds; }
  // How far it is shown, 0..1, as of the last tick.
  double alpha() const { return modal_fade(clock_, now_); }
  const ModalClock& clock() const { return clock_; }

  void tick(double now) override {
    now_ = now;
    if (clock_.opened < 0.0) clock_.opened = now;
  }
  // Takes the presses and the turns of the wheel that reach it.
  bool interactive() const override { return true; }
  bool press(const MouseEvent&) override { return true; }
  bool wheel(const WheelEvent&) override { return true; }

 protected:
  ModalClock clock_;
  double now_ = 0.0;
};

}  // namespace zaagbaker::ui
