// Linux editor window: an X11 child window in the host's window, with its own frame loop.
#if !defined(_WIN32) && !defined(__APPLE__)
#include <X11/Xatom.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/cursorfont.h>
#include <X11/keysym.h>
#include <cairo-xlib.h>
#include <unistd.h>

#include <chrono>
#include <cstring>
#include <thread>

#include "ui/zaagbaker_view.h"
#include "ui/bake_export.h"
#include "ui/storage.h"
#include "ui/x11_file_drag.h"

namespace zaagbaker::ui {
using namespace Steinberg;

namespace {

// What a key press means. Ctrl+V is answered by asking for the clipboard.
KeyEvent key_of(XKeyEvent& event) {
  KeyEvent e;
  e.shift = event.state & ShiftMask;
  e.ctrl = event.state & ControlMask;
  char bytes[8] = {};
  KeySym symbol = NoSymbol;
  XLookupString(&event, bytes, sizeof bytes, &symbol, nullptr);
  switch (symbol) {
    case XK_Escape: e.key = Key::Escape; break;
    case XK_Return:
    case XK_KP_Enter: e.key = Key::Enter; break;
    case XK_BackSpace: e.key = Key::Backspace; break;
    case XK_Delete:
    case XK_KP_Delete: e.key = Key::Delete; break;
    case XK_Tab: e.key = Key::Tab; break;
    case XK_ISO_Left_Tab:
      e.key = Key::Tab;
      e.shift = true;
      break;
    case XK_Left:
    case XK_KP_Left: e.key = Key::Left; break;
    case XK_Right:
    case XK_KP_Right: e.key = Key::Right; break;
    case XK_Up:
    case XK_KP_Up: e.key = Key::Up; break;
    case XK_Down:
    case XK_KP_Down: e.key = Key::Down; break;
    case XK_Home:
    case XK_KP_Home: e.key = Key::Home; break;
    case XK_End:
    case XK_KP_End: e.key = Key::End; break;
    case XK_Page_Up:
    case XK_KP_Page_Up: e.key = Key::PageUp; break;
    case XK_Page_Down:
    case XK_KP_Page_Down: e.key = Key::PageDown; break;
    default: {
      // Characters: Latin-1 symbols are their own code points, others are marked Unicode.
      char32_t c = 0;
      if (e.ctrl) {
        const KeySym plain = XLookupKeysym(&event, 0);
        if (plain >= XK_space && plain <= XK_asciitilde) c = static_cast<char32_t>(plain);
      } else if ((symbol >= 0x20 && symbol <= 0x7e) || (symbol >= 0xa0 && symbol <= 0xff)) {
        c = static_cast<char32_t>(symbol);
      } else if ((symbol & 0xff000000) == 0x01000000) {
        c = static_cast<char32_t>(symbol & 0x00ffffff);
      } else if (symbol >= XK_KP_Multiply && symbol <= XK_KP_9 && bytes[0] >= 32) {
        c = static_cast<char32_t>(bytes[0]);
      }
      if (c) {
        e.key = Key::Char;
        e.ch = c;
      }
    }
  }
  return e;
}

// Runs on the host's UI thread: the only place we may ask the host to resize the window.
class ResizeTimer : public FObject, public Linux::ITimerHandler {
 public:
  explicit ResizeTimer(ZaagBakerView* view) : view_(view) {}
  void PLUGIN_API onTimer() override { view_->on_host_timer(); }
  DEFINE_INTERFACES
    DEF_INTERFACE(Linux::ITimerHandler)
  END_DEFINE_INTERFACES(FObject)
  REFCOUNT_METHODS(FObject)

 private:
  ZaagBakerView* view_;
};

}  // namespace

tresult PLUGIN_API ZaagBakerView::attached(void* parent, FIDString type) {
  diagnostic_log(diagnostics_, "editor attach begin");
  if (!type || std::strcmp(type, kPlatformTypeX11EmbedWindowID) != 0) {
    diagnostic_log(diagnostics_, "editor attach unsupported platform");
    return kResultFalse;
  }
  Display* dpy = XOpenDisplay(nullptr);
  if (!dpy) {
    diagnostic_log(diagnostics_, "editor attach cannot open display");
    return kResultFalse;
  }
  const int screen = DefaultScreen(dpy);
  const auto parent_win = static_cast<Window>(reinterpret_cast<uintptr_t>(parent));
  window_ = XCreateSimpleWindow(dpy, parent_win, 0, 0, pixel_width(), pixel_height(), 0,
                                BlackPixel(dpy, screen), BlackPixel(dpy, screen));
  // No server-side background: the X server must not clear the window before a repaint.
  XSetWindowBackgroundPixmap(dpy, window_, None);
  XMapWindow(dpy, window_);
  // The frame thread uses its own connection, so the window must exist on the server first.
  XSync(dpy, False);
  display_ = dpy;
  if (frame_) {
    FUnknownPtr<Linux::IRunLoop> loop(frame_);
    if (loop) {
      resize_timer_ = owned(static_cast<FObject*>(new ResizeTimer(this)));
      auto* handler = static_cast<ResizeTimer*>(resize_timer_.get());
      host_can_resize_ = loop->registerTimer(handler, 16) == kResultOk;  // keeps up with a drag
    }
  }
  signature_ = 0;
  running_ = true;
  thread_ = std::thread([this] { run(); });
  diagnostic_log(diagnostics_, "editor attach complete");
  return kResultOk;
}

tresult PLUGIN_API ZaagBakerView::removed() {
  if (!window_) return kResultOk;
  diagnostic_log(diagnostics_, "editor detach begin");
  running_ = false;
  if (thread_.joinable()) thread_.join();
  if (resize_timer_) {
    FUnknownPtr<Linux::IRunLoop> loop(frame_);
    if (loop && host_can_resize_) loop->unregisterTimer(static_cast<ResizeTimer*>(resize_timer_.get()));
    resize_timer_ = nullptr;
  }
  host_can_resize_ = false;
  auto* dpy = static_cast<Display*>(display_);
  XDestroyWindow(dpy, window_);
  XCloseDisplay(dpy);
  window_ = 0;
  display_ = nullptr;
  diagnostic_log(diagnostics_, "editor detach complete");
  return kResultOk;
}

// The window's own loop, on its own X connection: handle input, draw a frame if anything
// changed, copy it to the window; about 60 times a second.
void ZaagBakerView::run() {
  Display* dpy = XOpenDisplay(nullptr);
  if (!dpy) {
    diagnostic_log(diagnostics_, "editor frame thread cannot open display");
    return;
  }
  diagnostic_log(diagnostics_, "editor frame thread started");
  const int screen = DefaultScreen(dpy);
  XSelectInput(dpy, window_,
               ExposureMask | ButtonPressMask | ButtonReleaseMask | PointerMotionMask | LeaveWindowMask |
                   KeyPressMask);
  // Our parent, to hand the keyboard back to.
  Window root = 0, parent = 0, *children = nullptr;
  unsigned count = 0;
  if (XQueryTree(dpy, window_, &root, &parent, &children, &count) && children) XFree(children);
  bool has_keys = false;
  const Cursor hand = XCreateFontCursor(dpy, XC_hand2);
  bool hand_shown = false;
  const Atom clipboard = XInternAtom(dpy, "CLIPBOARD", False), utf8 = XInternAtom(dpy, "UTF8_STRING", False),
             targets = XInternAtom(dpy, "TARGETS", False), pasted = XInternAtom(dpy, "ZAAGBAKER_PASTE", False);
  std::string copied;  // what we put on the clipboard
  X11FileDrag file_drag(dpy, window_);
  cairo_surface_t* surf = cairo_xlib_surface_create(dpy, window_, DefaultVisual(dpy, screen),
                                                    pixel_width(), pixel_height());
  cairo_t* win = cairo_create(surf);
  bool exposed = true;
  using Clock = std::chrono::steady_clock;
  const auto period = std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double, std::milli>(kFrameMs));
  auto next = Clock::now();
  while (running_) {
    while (XPending(dpy)) {
      XEvent ev;
      XNextEvent(dpy, &ev);
      if (file_drag.event(ev)) continue;
      switch (ev.type) {
        case ButtonPress: {
          const bool shift = ev.xbutton.state & ShiftMask, ctrl = ev.xbutton.state & ControlMask;
          const int b = static_cast<int>(ev.xbutton.button);
          if (wants_text()) has_keys = false;  // a click takes the keyboard back
          if (b == Button1 || b == Button3) {
            handle_press(ev.xbutton.x, ev.xbutton.y, b == Button1 ? MouseButton::Left : MouseButton::Right, shift,
                         ctrl);
          } else if (b == 6 || b == 7) {  // sideways: left, right
            handle_wheel_across(ev.xbutton.x, ev.xbutton.y, b == 6 ? 1.0 : -1.0);
          } else if (b == Button4 || b == Button5) {  // the scroll wheel
            handle_wheel(ev.xbutton.x, ev.xbutton.y, b == Button4 ? 1.0 : -1.0, shift, ctrl);
          }
          break;
        }
        case MotionNotify:
          if (file_drag.active()) {
            file_drag.motion(ev.xmotion.x_root, ev.xmotion.y_root, ev.xmotion.time);
          } else if (ev.xmotion.state & (Button1Mask | Button3Mask)) {
            handle_drag(ev.xmotion.x, ev.xmotion.y, ev.xmotion.state & ShiftMask, ev.xmotion.state & ControlMask);
            if (drag_audio_) {
              auto audio = std::move(drag_audio_);
              const int pitch = std::exchange(drag_pitch_, -1), slot = std::exchange(drag_slot_, -1);
              std::error_code ec;
              const auto dir = config_dir() / "baked-exports";
              std::filesystem::create_directories(dir, ec);
              static constexpr const char* names[] = {"C", "Csharp", "D", "Dsharp", "E", "F", "Fsharp", "G", "Gsharp", "A", "Asharp", "B"};
              std::string name = (dir / (std::string("ZAAGBAKER-") + names[pitch % 12] +
                                   std::to_string(pitch / 12 - 1) + "-XXXXXX.wav")).string();
              const int fd = ec ? -1 : mkstemps(name.data(), 4);
              if (fd >= 0) close(fd);
              if (fd < 0 || !write_bake_wav(name, *audio, slot)) {
                if (fd >= 0) std::filesystem::remove(name, ec);
                editor_.set_note("Could not write baked sample.");
              } else if (!file_drag.start(name, ev.xmotion.time)) {
                editor_.set_note("Could not start sample drag.");
              } else {
                handle_release(ev.xmotion.x, ev.xmotion.y, MouseButton::Left);
                file_drag.motion(ev.xmotion.x_root, ev.xmotion.y_root, ev.xmotion.time);
              }
            }
          } else
            handle_move(ev.xmotion.x, ev.xmotion.y);
          break;
        case ButtonRelease:
          if (file_drag.active() && ev.xbutton.button == Button1)
            file_drag.release(ev.xbutton.time);
          else if (ev.xbutton.button == Button1 || ev.xbutton.button == Button3)
            handle_release(ev.xbutton.x, ev.xbutton.y,
                           ev.xbutton.button == Button1 ? MouseButton::Left : MouseButton::Right);
          break;
        case LeaveNotify:
          if (!(ev.xcrossing.state & (Button1Mask | Button3Mask))) handle_leave();
          break;
        case KeyPress: {
          const KeyEvent e = key_of(ev.xkey);
          if (e.key == Key::Escape && file_drag.active()) file_drag.cancel();
          else if (e.key == Key::Escape) handle_escape();
          else if (wants_text() && e.key == Key::Char && e.ctrl && (e.ch == 'v' || e.ch == 'V'))
            XConvertSelection(dpy, clipboard, utf8, pasted, window_, ev.xkey.time);
          else if (wants_text() && e.key != Key::Nothing) handle_key(e);
          break;
        }
        case SelectionNotify: {  // the clipboard we asked for
          if (ev.xselection.property == None) break;
          Atom type = None;
          int format = 0;
          unsigned long items = 0, left = 0;
          unsigned char* data = nullptr;
          if (XGetWindowProperty(dpy, window_, pasted, 0, 4096, True, AnyPropertyType, &type, &format, &items, &left,
                                 &data) == Success &&
              data && format == 8) {
            KeyEvent e;
            e.key = Key::Text;
            e.text.assign(reinterpret_cast<char*>(data), items);
            handle_key(e);
          }
          if (data) XFree(data);
          break;
        }
        case SelectionRequest: {  // someone pastes what we copied
          const XSelectionRequestEvent& ask = ev.xselectionrequest;
          XEvent reply{};
          reply.xselection.type = SelectionNotify;
          reply.xselection.requestor = ask.requestor;
          reply.xselection.selection = ask.selection;
          reply.xselection.target = ask.target;
          reply.xselection.time = ask.time;
          const Atom property = ask.property != None ? ask.property : ask.target;
          if (ask.target == targets) {
            const Atom offered[] = {targets, utf8, XA_STRING};
            XChangeProperty(dpy, ask.requestor, property, XA_ATOM, 32, PropModeReplace,
                            reinterpret_cast<const unsigned char*>(offered), 3);
            reply.xselection.property = property;
          } else if (ask.target == utf8 || ask.target == XA_STRING) {
            XChangeProperty(dpy, ask.requestor, property, ask.target, 8, PropModeReplace,
                            reinterpret_cast<const unsigned char*>(copied.data()), static_cast<int>(copied.size()));
            reply.xselection.property = property;
          }
          XSendEvent(dpy, ask.requestor, False, 0, &reply);
          break;
        }
        case Expose:
          exposed = true;
          break;
        default:
          break;
      }
    }
    file_drag.tick();
    if (sync_geometry()) {
      XResizeWindow(dpy, window_, pixel_width(), pixel_height());
      cairo_xlib_surface_set_size(surf, pixel_width(), pixel_height());
      exposed = true;
    }
    const bool changed = frame();
    if (pointer_cursor() != hand_shown) {
      hand_shown = !hand_shown;
      if (hand_shown) XDefineCursor(dpy, window_, hand);
      else XUndefineCursor(dpy, window_);
      XFlush(dpy);
    }
    if (std::string text = take_copy(); !text.empty()) {
      copied = std::move(text);
      XSetSelectionOwner(dpy, clipboard, window_, CurrentTime);
    }
    // The keyboard is taken only while Esc has something to close, and then given back, so the
    // host keeps its shortcuts. (Focusing a window that is not viewable is an X error.)
    if (wants_keys() != has_keys) {
      XWindowAttributes attributes{};
      const bool viewable = XGetWindowAttributes(dpy, window_, &attributes) && attributes.map_state == IsViewable;
      if (wants_keys() && viewable) {
        XSetInputFocus(dpy, window_, RevertToParent, CurrentTime);
        has_keys = true;
      } else if (!wants_keys()) {
        Window focus = 0;
        int revert = 0;
        XGetInputFocus(dpy, &focus, &revert);
        if (focus == window_ && viewable && parent) XSetInputFocus(dpy, parent, RevertToParent, CurrentTime);
        has_keys = false;
      }
    }
    if (changed || exposed) {
      const auto start = Clock::now();
      cairo_set_operator(win, CAIRO_OPERATOR_SOURCE);
      cairo_set_source_surface(win, frame_surface(), 0, 0);
      cairo_paint(win);
      // Let go of the back buffer: a scale change replaces it.
      cairo_set_source_rgb(win, 0, 0, 0);
      cairo_surface_flush(surf);
      XFlush(dpy);
      note_present_ms(std::chrono::duration<double, std::milli>(Clock::now() - start).count());
      exposed = false;
    }
    // Sleep to the next frame's start, so drawing time does not stretch the interval.
    next += period;
    const auto now = Clock::now();
    if (next < now) next = now;
    std::this_thread::sleep_until(next);
  }
  file_drag.cancel();
  cairo_destroy(win);
  cairo_surface_destroy(surf);
  XFreeCursor(dpy, hand);
  XCloseDisplay(dpy);
}

}  // namespace zaagbaker::ui
#endif
