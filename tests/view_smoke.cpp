// Live check of the editor on a real X display: attaches the view to a window, drives it
// with synthetic mouse input and checks the edits, host calls, settings and window sizes it
// produces. Not part of ctest. Needs $DISPLAY (xvfb-run works).
// Usage: zaagbaker_view_smoke [directory for screenshots]
// Settings and the skin cache go to a temporary directory, not the user's.
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <cairo-xlib.h>
#include <cairo.h>

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "ui/storage.h"
#include "ui/zaagbaker_view.h"

using namespace zaagbaker;
using namespace zaagbaker::ui;
using namespace Steinberg;
namespace fs = std::filesystem;

namespace {

struct Recorder {
  std::mutex mu;
  std::vector<std::pair<int, double>> host_calls;
  EditQueue edits;
  LiveState live;
};

void wait_ms(int ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }

// A host window frame with a run loop, as a Linux DAW provides. The test calls the registered
// timer itself, from this (the "host UI") thread.
class FakeFrame : public FObject, public IPlugFrame, public Linux::IRunLoop {
 public:
  FakeFrame(Display* dpy, Window parent) : dpy_(dpy), parent_(parent) {}
  tresult PLUGIN_API resizeView(IPlugView* view, ViewRect* r) override {
    ViewRect reported;
    view->getSize(&reported);
    size_matched = reported.getWidth() == r->getWidth() && reported.getHeight() == r->getHeight();
    ++resizes;
    if (refuse) return kResultFalse;
    XResizeWindow(dpy_, parent_, r->getWidth(), r->getHeight());
    XSync(dpy_, False);
    view->onSize(r);
    return kResultOk;
  }
  tresult PLUGIN_API registerEventHandler(Linux::IEventHandler*, Linux::FileDescriptor) override { return kResultFalse; }
  tresult PLUGIN_API unregisterEventHandler(Linux::IEventHandler*) override { return kResultFalse; }
  tresult PLUGIN_API registerTimer(Linux::ITimerHandler* h, Linux::TimerInterval) override {
    timer = h;
    return kResultOk;
  }
  tresult PLUGIN_API unregisterTimer(Linux::ITimerHandler* h) override {
    if (h == timer) timer = nullptr;
    return kResultOk;
  }
  // The host resizing the window by itself (the user dragging the host's border).
  void host_resize(IPlugView* view, int w, int h) {
    ViewRect r(0, 0, w, h);
    view->checkSizeConstraint(&r);
    XResizeWindow(dpy_, parent_, r.getWidth(), r.getHeight());
    XSync(dpy_, False);
    view->onSize(&r);
  }
  // Runs the timer for a while, as the host's loop would.
  void pump(int ms) {
    for (int t = 0; t < ms; t += 50) {
      if (timer) timer->onTimer();
      wait_ms(50);
    }
  }
  Linux::ITimerHandler* timer = nullptr;
  int resizes = 0;
  bool refuse = false, size_matched = false;

  DEFINE_INTERFACES
    DEF_INTERFACE(IPlugFrame)
    DEF_INTERFACE(Linux::IRunLoop)
  END_DEFINE_INTERFACES(FObject)
  REFCOUNT_METHODS(FObject)

 private:
  Display* dpy_;
  Window parent_;
};

// A twin of the window's editor, to find things in it.
struct Where {
  Editor editor;
  double now = 1.0;
  explicit Where(Size size = {}) {
    editor.set_size(size);
    editor.set_can_resize(true);
    editor.tick(now);
  }
  Rect rect(const std::string& id) {
    Component* c = editor.find(id);
    if (!c) {
      std::printf("no component %s\n", id.c_str());
      std::exit(1);
    }
    return c->bounds();
  }
  PointEditor& graph(const std::string& id) {
    rect(id);
    return static_cast<PointEditor&>(*editor.find(id));
  }
  Rect grip() const { return editor.grip_bounds(); }
  // Where a control of the settings drawer is once it has slid in.
  static Rect in_drawer(const std::string& id, Size size = {}) {
    Where open(size);
    open.editor.set_settings_open(true);
    for (int i = 0; i < 60; ++i) open.editor.tick(open.now += 1.0 / 60);
    return open.rect(id);
  }
  // Where the settings entry of the preset actions menu is.
  Rect settings_item() {
    editor.open_preset_actions(rect("header.preset_actions"));
    for (int i = 0; i < 20; ++i) editor.tick(now += 1.0 / 60);
    PopupMenu* menu = editor.menu();
    for (std::size_t i = 0; menu && i < menu->items().size(); ++i)
      if (menu->items()[i].label.find("ettings") != std::string::npos) return menu->item_rect(i);
    std::printf("no settings entry in the preset actions menu\n");
    std::exit(1);
  }
};

}  // namespace

int main(int argc, char** argv) {
  const fs::path root = fs::temp_directory_path() /
                        ("zaagbaker-smoke-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  fs::create_directories(root);
  setenv("XDG_CONFIG_HOME", (root / "config").c_str(), 1);
  setenv("XDG_CACHE_HOME", (root / "cache").c_str(), 1);

  XInitThreads();
  Display* dpy = XOpenDisplay(nullptr);
  if (!dpy) {
    std::printf("no display\n");
    return 2;
  }
  const int scr = DefaultScreen(dpy);
  Window parent = XCreateSimpleWindow(dpy, RootWindow(dpy, scr), 0, 0, kWidth, kHeight, 0, 0, 0);
  XMapWindow(dpy, parent);
  XSync(dpy, False);

  Recorder rec;
  rec.live.preset_index = 0;
  EditorContext ctx;
  ctx.edits = &rec.edits;
  ctx.live = &rec.live;
  ctx.set_param = [&rec](int id, double v) {
    std::lock_guard<std::mutex> lock(rec.mu);
    rec.host_calls.emplace_back(id, v);
  };

  int failures = 0;
  auto check = [&](bool ok, const char* what) {
    std::printf("%-52s %s\n", what, ok ? "ok" : "FAIL");
    if (!ok) ++failures;
  };

  Window child = 0;
  auto find_child = [&] {
    Window root_ret, parent_ret, *kids = nullptr;
    unsigned n = 0;
    XSync(dpy, False);
    XQueryTree(dpy, parent, &root_ret, &parent_ret, &kids, &n);
    child = n ? kids[0] : 0;
    if (kids) XFree(kids);
    return child != 0;
  };
  auto child_size = [&] {
    XWindowAttributes a{};
    XGetWindowAttributes(dpy, child, &a);
    return std::pair{a.width, a.height};
  };

  // Mouse events go straight to the view's window (XSendEvent), so they do not depend on
  // which window is on top of the desktop at that spot. Coordinates are logical; `zoom` turns
  // them into window pixels.
  double zoom = 1.0;
  unsigned int buttons = 0;
  auto send_button = [&](bool press, double x, double y, unsigned which = Button1) {
    XEvent ev{};
    ev.xbutton.type = press ? ButtonPress : ButtonRelease;
    ev.xbutton.window = child;
    ev.xbutton.root = RootWindow(dpy, scr);
    ev.xbutton.x = static_cast<int>(std::lround(x * zoom));
    ev.xbutton.y = static_cast<int>(std::lround(y * zoom));
    ev.xbutton.button = which;
    ev.xbutton.state = buttons;
    ev.xbutton.same_screen = True;
    if (which == Button1) buttons = press ? Button1Mask : 0;
    if (which == Button3) buttons = press ? Button3Mask : 0;
    XSendEvent(dpy, child, False, ButtonPressMask | ButtonReleaseMask, &ev);
    XFlush(dpy);
    wait_ms(60);
  };
  auto send_motion = [&](double x, double y) {
    XEvent ev{};
    ev.xmotion.type = MotionNotify;
    ev.xmotion.window = child;
    ev.xmotion.root = RootWindow(dpy, scr);
    ev.xmotion.x = static_cast<int>(std::lround(x * zoom));
    ev.xmotion.y = static_cast<int>(std::lround(y * zoom));
    ev.xmotion.state = buttons;
    ev.xmotion.same_screen = True;
    XSendEvent(dpy, child, False, PointerMotionMask, &ev);
    XFlush(dpy);
    wait_ms(60);
  };
  auto click_at = [&](double x, double y, unsigned which = Button1) {
    wait_ms(420);  // apart from a double click
    send_button(true, x, y, which);
    send_button(false, x, y, which);
  };
  auto click = [&](const Rect& r) { click_at(r.x + r.w / 2, r.y + r.h / 2); };
  auto scroll = [&](double x, double y, bool up) {
    send_button(true, x, y, up ? Button4 : Button5);
    send_button(false, x, y, up ? Button4 : Button5);
  };

  // What the window shows right now.
  auto shoot = [&](const char* name) {
    if (argc < 2) return;
    const auto [w, h] = child_size();
    cairo_surface_t* win = cairo_xlib_surface_create(dpy, child, DefaultVisual(dpy, scr), w, h);
    cairo_surface_t* copy = cairo_image_surface_create(CAIRO_FORMAT_RGB24, w, h);
    cairo_t* cr = cairo_create(copy);
    cairo_set_source_surface(cr, win, 0, 0);
    cairo_paint(cr);
    cairo_destroy(cr);
    cairo_surface_write_to_png(copy, (std::string(argv[1]) + "/" + name + ".png").c_str());
    cairo_surface_destroy(copy);
    cairo_surface_destroy(win);
  };

  Where layout;
  auto* view = new ZaagBakerView(ctx);
  view->attached(reinterpret_cast<void*>(parent), "X11EmbedWindowID");
  wait_ms(900);
  if (!find_child()) {
    std::printf("no child window\n");
    return 1;
  }
  // What the editor sends to the synth.
  std::vector<Edit> got;
  auto edits = [&] {
    got.clear();
    wait_ms(60);
    rec.edits.drain([&](const Edit& e) { got.push_back(e); });
    return got.size();
  };

  // The settings drawer is opened from the preset actions menu.
  const Rect actions = layout.rect("header.preset_actions");
  const Rect settings = Where().settings_item();
  auto open_settings = [&](const Rect& button, const Rect& item) {
    click(button);
    wait_ms(300);
    click(item);
    wait_ms(400);
  };
  shoot("1_editor");
  rec.host_calls.clear();
  edits();

  // 1. Master knob: dragging it down sends the master parameter.
  const Rect master = layout.rect("header.master");
  const double mx = master.x + master.w / 2, my = master.y + master.h / 2;
  wait_ms(420);
  send_button(true, mx, my);
  send_motion(mx, my + 30);
  send_button(false, mx, my + 30);
  wait_ms(100);
  {
    std::lock_guard<std::mutex> lock(rec.mu);
    bool lowered = false;
    for (auto [id, v] : rec.host_calls)
      if (id == kParamMaster && v < 0.8) lowered = true;
    check(lowered, "Master knob drag sends the master parameter");
    rec.host_calls.clear();
  }
  edits();

  // 2. Envelope point: drag ENV 1's end point down.
  const Point ep = layout.graph("env.0.graph").position(1);
  wait_ms(420);
  send_button(true, ep.x, ep.y);
  send_motion(ep.x, ep.y + 30);
  send_button(false, ep.x, ep.y + 30);
  edits();
  check(!got.empty() && got.back().kind == EditKind::Envelope && got.back().env.pts[1].y < 1.0f,
        "Envelope point drag lowers the point");

  // 3. Hovering sends nothing.
  edits();
  send_motion(mx, my);
  send_motion(ep.x, ep.y + 30);
  wait_ms(200);
  {
    std::lock_guard<std::mutex> lock(rec.mu);
    check(rec.host_calls.empty() && edits() == 0, "Hover makes no edits");
  }

  // 7. Settings drawer: a theme chip saves that theme.
  open_settings(actions, settings);
  click(Where::in_drawer("drawer.theme1"));
  wait_ms(600);
  check(load_settings().theme == builtin_themes()[1].spec, "Theme chip saves the theme");
  shoot("3_settings_night_city");

  // 8. With the drawer open, the controls behind it do nothing.
  // (A click on the master knob is outside the drawer: it closes it.)
  wait_ms(420);
  send_button(true, mx, my);
  send_motion(mx, my + 30);
  send_button(false, mx, my + 30);
  wait_ms(400);
  {
    std::lock_guard<std::mutex> lock(rec.mu);
    check(rec.host_calls.empty(), "A click outside the drawer only closes it");
  }

  // 9. Colour picker: not saved while dragging, saved on release.
  open_settings(actions, settings);
  click(Where::in_drawer("drawer.swatch1"));
  const Color before = load_settings().theme.primary;
  const Rect hue = Where::in_drawer("drawer.hue");
  wait_ms(420);
  send_button(true, hue.x + 4, hue.y + 8);
  send_motion(hue.x + hue.w * 0.33, hue.y + 8);
  check(load_settings().theme.primary == before, "A picker drag is not saved before release");
  wait_ms(400);
  shoot("4_picker_drag");
  send_button(false, hue.x + hue.w * 0.33, hue.y + 8);
  wait_ms(300);
  const Color after = load_settings().theme.primary;
  check(after.g > 0.8 && after.r < 0.3, "Releasing the picker saves the colour (green)");

  // 10. Scale without a resizing host: saved, window unchanged.
  click(Where::in_drawer("drawer.scale2"));
  wait_ms(400);
  check(load_settings().scale == 150 && child_size() == std::pair{kWidth, kHeight},
        "No host resize: scale saved for the next opening");
  shoot("5_scale_pending");

  view->removed();
  view->release();

  // 11. A new editor opens at the saved scale.
  view = new ZaagBakerView(ctx);
  ViewRect size;
  view->getSize(&size);
  check(size.getWidth() == 1800 && size.getHeight() == 1200, "Reopened editor reports the new size");

  // 12. With a resizing host the window follows the setting live.
  XResizeWindow(dpy, parent, 1800, 1200);
  auto* frame = new FakeFrame(dpy, parent);
  view->setFrame(frame);
  view->attached(reinterpret_cast<void*>(parent), "X11EmbedWindowID");
  wait_ms(900);
  find_child();
  check(frame->timer != nullptr && child_size() == std::pair{1800, 1200}, "Attached at 150 % with a run loop timer");
  zoom = 1.5;
  open_settings(actions, settings);
  click(Where::in_drawer("drawer.scale1"));
  frame->pump(600);
  view->getSize(&size);
  check(frame->resizes == 1 && frame->size_matched && size.getWidth() == 1500 && child_size() == std::pair{1500, 1000},
        "Choosing 125 % resizes the window live");
  zoom = 1.25;
  wait_ms(500);
  shoot("6_scaled_125");
  click(Where::in_drawer("drawer.close"));
  wait_ms(400);
  rec.host_calls.clear();
  wait_ms(420);
  send_button(true, mx, my);
  send_motion(mx, my + 30);
  send_button(false, mx, my + 30);
  wait_ms(100);
  {
    std::lock_guard<std::mutex> lock(rec.mu);
    check(!rec.host_calls.empty() && rec.host_calls.back().first == kParamMaster, "Clicks map correctly at 125 %");
    rec.host_calls.clear();
  }

  // 13. A host that refuses: the size stays and it is not asked again and again.
  frame->refuse = true;
  open_settings(actions, settings);
  click(Where::in_drawer("drawer.scale0"));
  frame->pump(600);
  view->getSize(&size);
  check(frame->resizes == 2 && size.getWidth() == 1500 && child_size() == std::pair{1500, 1000},
        "A refused resize keeps the old size");

  // 14. Resizing with the grip. The window follows during the drag, in the draft look; the
  // size is saved (and the full skin baked) only on release.
  frame->refuse = false;
  click(Where::in_drawer("drawer.close"));
  wait_ms(400);
  open_settings(actions, settings);
  click(Where::in_drawer("drawer.scale0"));  // back to 100 %
  frame->pump(600);
  zoom = 1.0;
  click(Where::in_drawer("drawer.close"));
  wait_ms(600);
  check(child_size() == std::pair{kWidth, kHeight}, "Back at 100 % and the design size");
  check(view->canResize() == kResultTrue, "The view says it can be resized");
  {
    const double gx = layout.grip().x + 9, gy = layout.grip().y + 9;
    wait_ms(420);
    send_button(true, gx, gy);
    send_motion(gx + 100, gy + 60);
    frame->pump(200);
    send_motion(gx + 240, gy + 120);
    frame->pump(500);
    view->getSize(&size);
    check(size.getWidth() == 1440 && size.getHeight() == 920 && child_size() == std::pair{1440, 920},
          "The window follows the grip during the drag");
    check(load_settings().size == Size{}, "Nothing is saved while the grip is held");
    shoot("7_grip_dragging_draft");
    send_button(false, gx + 240, gy + 120);
    wait_ms(800);
    check(load_settings().size == Size{1440, 920}, "Releasing the grip saves the size");
    shoot("8_grip_released_full");
  }
  Where sized({1440, 920});
  rec.host_calls.clear();
  {
    const Rect knob = sized.rect("header.master");
    const double x = knob.x + knob.w / 2, y = knob.y + knob.h / 2;
    wait_ms(420);
    send_button(true, x, y);
    send_motion(x, y + 30);
    send_button(false, x, y + 30);
    wait_ms(100);
    std::lock_guard<std::mutex> lock(rec.mu);
    check(!rec.host_calls.empty() && rec.host_calls.back().first == kParamMaster, "Clicks follow the new layout");
    rec.host_calls.clear();
  }
  // Dragged far past the limits.
  {
    const double gx = sized.grip().x + 9, gy = sized.grip().y + 9;
    wait_ms(420);
    send_button(true, gx, gy);
    send_motion(10, 10);
    frame->pump(400);
    send_button(false, 10, 10);
    wait_ms(500);
    check(child_size() == std::pair{kMinWidth, kMinHeight} && load_settings().size == Size{kMinWidth, kMinHeight},
          "The grip stops at the minimum size");
  }
  // 15. The host resizes the window itself.
  frame->host_resize(view, 1600, 1000);
  wait_ms(80);
  check(child_size() == std::pair{1600, 1000}, "A host resize reaches the window");
  wait_ms(700);
  check(load_settings().size == Size{1600, 1000}, "A host resize is saved once it settles");
  shoot("9_host_resized");
  frame->host_resize(view, 300, 300);
  view->getSize(&size);
  check(size.getWidth() == kMinWidth && size.getHeight() == kMinHeight, "Host sizes are constrained");
  frame->host_resize(view, 1320, 840);
  wait_ms(700);

  // 16. A host that refuses a grip resize.
  {
    frame->refuse = true;
    const int asked = frame->resizes;
    const Where now({1320, 840});
    const double gx = now.grip().x + 9, gy = now.grip().y + 9;
    wait_ms(420);
    send_button(true, gx, gy);
    send_motion(gx + 80, gy + 40);
    frame->pump(400);
    send_button(false, gx + 80, gy + 40);
    wait_ms(400);
    view->getSize(&size);
    check(frame->resizes == asked + 1 && size.getWidth() == 1320 && child_size() == std::pair{1320, 840},
          "A refused grip resize changes nothing");
    frame->refuse = false;
  }

  view->removed();
  check(frame->timer == nullptr, "Removing the view unregisters the timer");
  view->setFrame(nullptr);
  view->release();

  // 17. A new editor opens at the saved size.
  view = new ZaagBakerView(ctx);
  view->getSize(&size);
  check(size.getWidth() == 1320 && size.getHeight() == 840, "A new editor opens at the saved size");
  view->setFrame(nullptr);
  view->release();
  frame->release();

  XDestroyWindow(dpy, parent);
  XCloseDisplay(dpy);
  std::error_code ec;
  fs::remove_all(root, ec);
  std::printf(failures == 0 ? "ALL OK\n" : "%d FAILURE(S)\n", failures);
  return failures == 0 ? 0 : 1;
}
