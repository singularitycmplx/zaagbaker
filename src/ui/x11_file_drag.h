// Xdnd file source, driven by the editor's X11 event loop.
#pragma once

#include <X11/Xatom.h>
#include <X11/Xlib.h>
#include <algorithm>
#include <chrono>
#include <filesystem>
#include <string>

namespace zaagbaker::ui {

inline std::string file_uri(const std::filesystem::path& path) {
  static constexpr char hex[] = "0123456789ABCDEF";
  std::string out = "file://";
  for (unsigned char c : path.string()) {
    if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
        c == '/' || c == '-' || c == '_' || c == '.' || c == '~') out += static_cast<char>(c);
    else { out += '%'; out += hex[c >> 4]; out += hex[c & 15]; }
  }
  return out + "\r\n";
}

class X11FileDrag {
 public:
  // `window` holds the pointer during a drag. The target's replies go to whichever connection
  // created the source window, so the source is a hidden window of our own on `display`, which
  // closing the display destroys.
  X11FileDrag(Display* display, Window window) : d_(display), window_(window) {
    source_ = XCreateSimpleWindow(d_, DefaultRootWindow(d_), 0, 0, 1, 1, 0, 0, 0);
    const auto atom = [&](const char* name) { return XInternAtom(d_, name, False); };
    aware_ = atom("XdndAware"); proxy_ = atom("XdndProxy"); enter_ = atom("XdndEnter");
    position_ = atom("XdndPosition"); status_ = atom("XdndStatus"); leave_ = atom("XdndLeave");
    drop_ = atom("XdndDrop"); finished_ = atom("XdndFinished"); selection_ = atom("XdndSelection");
    uri_ = atom("text/uri-list"); copy_ = atom("XdndActionCopy"); targets_ = atom("TARGETS");
  }

  bool start(const std::filesystem::path& path, Time time) {
    if (active_ || !path.is_absolute()) return false;
    if (XGrabPointer(d_, window_, False, ButtonReleaseMask | PointerMotionMask, GrabModeAsync, GrabModeAsync,
                     None, None, time) != GrabSuccess) return false;
    keyboard_ = XGrabKeyboard(d_, window_, False, GrabModeAsync, GrabModeAsync, time) == GrabSuccess;
    XSetSelectionOwner(d_, selection_, source_, time);
    if (XGetSelectionOwner(d_, selection_) != source_) { ungrab(); return false; }
    uri_data_ = file_uri(path);
    active_ = true;
    return true;
  }

  bool active() const { return active_; }

  void motion(int x, int y, Time time) {
    if (!active_ || dropped_ || released_) return;
    const auto next = target_at_pointer();
    if (next.window != target_.window || next.proxy != target_.proxy) {
      if (target_.window) send(leave_, target_, 0, 0, 0, 0);
      target_ = next;
      accepted_ = false;
      awaiting_status_ = pending_position_ = false;
      if (target_.window) send(enter_, target_, static_cast<long>(std::min(5UL, target_.version) << 24), uri_, 0, 0);
    }
    if (target_.window) {
      position_xy_ = (static_cast<unsigned long>(x & 0xffff) << 16) | (y & 0xffff);
      position_time_ = time;
      pending_position_ = true;
      if (!awaiting_status_) send_position();
    }
    XFlush(d_);
  }

  void release(Time time) {
    if (!active_ || released_ || dropped_) return;
    released_ = true;
    release_time_ = time;
    ungrab();
    if (!target_.window) { finish(false); return; }
    if (awaiting_status_) deadline_ = Clock::now() + std::chrono::milliseconds(500);
    else drop_or_cancel();
  }

  bool event(const XEvent& event) {
    if (event.type == SelectionRequest && event.xselectionrequest.selection == selection_) {
      const auto& ask = event.xselectionrequest;
      XEvent reply{};
      reply.xselection.type = SelectionNotify; reply.xselection.requestor = ask.requestor;
      reply.xselection.selection = ask.selection; reply.xselection.target = ask.target; reply.xselection.time = ask.time;
      const Atom property = ask.property == None ? ask.target : ask.property;
      if (active_ && ask.target == uri_) {
        XChangeProperty(d_, ask.requestor, property, uri_, 8, PropModeReplace,
                        reinterpret_cast<const unsigned char*>(uri_data_.data()), static_cast<int>(uri_data_.size()));
        reply.xselection.property = property;
      } else if (active_ && ask.target == targets_) {
        const Atom offered[] = {targets_, uri_};
        XChangeProperty(d_, ask.requestor, property, XA_ATOM, 32, PropModeReplace,
                        reinterpret_cast<const unsigned char*>(offered), 2);
        reply.xselection.property = property;
      }
      XSendEvent(d_, ask.requestor, False, 0, &reply);
      XFlush(d_);
      return true;
    }
    if (!active_) return false;
    if (event.type == SelectionClear && event.xselectionclear.selection == selection_) { finish(false); return true; }
    if (event.type != ClientMessage || event.xclient.window != source_) return false;
    const auto& m = event.xclient;
    if (m.message_type == status_ && !dropped_ && static_cast<Window>(m.data.l[0]) == target_.window) {
      awaiting_status_ = false;
      accepted_ = m.data.l[1] & 1;  // targets differ in which action they name
      if (pending_position_) send_position();
      else if (released_) drop_or_cancel();
      return true;
    }
    if (m.message_type == finished_ && dropped_ && static_cast<Window>(m.data.l[0]) == target_.window) {
      finish(true);
      return true;
    }
    return false;
  }

  void tick() {
    if (active_ && (released_ || dropped_) && Clock::now() >= deadline_) finish(!dropped_ ? false : true);
  }

  void cancel() { if (active_) finish(false); }

 private:
  using Clock = std::chrono::steady_clock;
  struct Target { Window window = None, proxy = None; unsigned long version = 0; };
  Display* d_;
  Window window_, source_ = None;
  Atom aware_, proxy_, enter_, position_, status_, leave_, drop_, finished_, selection_, uri_, copy_, targets_;
  Target target_{};
  bool active_ = false, keyboard_ = false, accepted_ = false, awaiting_status_ = false;
  bool released_ = false, dropped_ = false, pending_position_ = false;
  Time release_time_ = CurrentTime;
  Time position_time_ = CurrentTime;
  long position_xy_ = 0;
  Clock::time_point deadline_{};
  std::string uri_data_;

  unsigned long property(Window w, Atom property, Atom expected) const {
    Atom type = None; int format = 0; unsigned long count = 0, remaining = 0, value = 0;
    unsigned char* data = nullptr;
    if (XGetWindowProperty(d_, w, property, 0, 1, False, expected, &type, &format, &count, &remaining, &data) == Success &&
        type == expected && format == 32 && count && data) value = *reinterpret_cast<unsigned long*>(data);
    if (data) XFree(data);
    return value;
  }

  Target target_at_pointer() const {
    Window root = DefaultRootWindow(d_), current = root, root_return = None, child = None;
    int rx, ry, wx, wy; unsigned mask;
    Target best{};
    while (XQueryPointer(d_, current, &root_return, &child, &rx, &ry, &wx, &wy, &mask) && child != None) {
      current = child;
      if (current == window_) break;
      const auto version = property(current, aware_, XA_ATOM);
      if (version >= 3) {
        Window proxy = property(current, proxy_, XA_WINDOW);
        if (proxy && property(proxy, proxy_, XA_WINDOW) != proxy) proxy = None;
        best = {current, proxy ? proxy : current, version};
      }
    }
    return best;
  }

  void send(Atom message, const Target& target, long a, long b, long c, long d) {
    XEvent ev{}; ev.xclient.type = ClientMessage; ev.xclient.display = d_; ev.xclient.window = target.window;
    ev.xclient.message_type = message; ev.xclient.format = 32; ev.xclient.data.l[0] = static_cast<long>(source_);
    ev.xclient.data.l[1] = a; ev.xclient.data.l[2] = b; ev.xclient.data.l[3] = c; ev.xclient.data.l[4] = d;
    XSendEvent(d_, target.proxy, False, NoEventMask, &ev);
  }
  void ungrab() {
    XUngrabPointer(d_, CurrentTime);
    if (keyboard_) XUngrabKeyboard(d_, CurrentTime);
    keyboard_ = false;
  }
  void send_position() {
    send(position_, target_, 0, position_xy_, position_time_, copy_);
    pending_position_ = false;
    awaiting_status_ = true;
    XFlush(d_);
  }
  void drop_or_cancel() {
    if (!accepted_) { finish(false); return; }
    send(drop_, target_, 0, release_time_, 0, 0);
    dropped_ = true;
    deadline_ = Clock::now() + std::chrono::seconds(10);
    XFlush(d_);
  }
  void finish(bool dropped) {
    if (!dropped && target_.window) send(leave_, target_, 0, 0, 0, 0);
    ungrab();
    if (XGetSelectionOwner(d_, selection_) == source_) XSetSelectionOwner(d_, selection_, None, CurrentTime);
    XFlush(d_);
    target_ = {}; active_ = accepted_ = awaiting_status_ = released_ = dropped_ = pending_position_ = false;
    uri_data_.clear();
  }
};
}  // namespace zaagbaker::ui
