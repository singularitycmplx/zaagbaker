// A file drag against a stand-in drop target. As in the plugin, the editor window is created on one
// connection and the drag runs on another; the target is a third client.
#include "ui/x11_file_drag.h"

#include <cstdio>

#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "x11_file_drag_test:%d: %s\n", __LINE__, #x); return 1; } } while (0)

int main() {
  using namespace zaagbaker::ui;
  CHECK(file_uri("/tmp/a b#%.wav") == "file:///tmp/a%20b%23%25.wav\r\n");
  Display* creator = XOpenDisplay(nullptr);
  Display* editor = XOpenDisplay(nullptr);
  Display* daw = XOpenDisplay(nullptr);
  CHECK(creator && editor && daw);

  const Window window = XCreateSimpleWindow(creator, DefaultRootWindow(creator), 0, 0, 100, 100, 0, 0, 0);
  XMapWindow(creator, window);
  XSync(creator, False);

  const auto atom = [&](const char* s) { return XInternAtom(daw, s, False); };
  const Atom uri = atom("text/uri-list"), selection = atom("XdndSelection"), copy = atom("XdndActionCopy");
  const Atom property = atom("TEST_DROP");
  const Window target = XCreateSimpleWindow(daw, DefaultRootWindow(daw), 200, 0, 100, 100, 0, 0, 0);
  const unsigned long version = 5;
  XChangeProperty(daw, target, atom("XdndAware"), XA_ATOM, 32, PropModeReplace,
                  reinterpret_cast<const unsigned char*>(&version), 1);
  XMapWindow(daw, target);
  XWarpPointer(daw, None, target, 0, 0, 0, 0, 20, 20);
  XSync(daw, False);

  X11FileDrag drag(editor, window);
  CHECK(drag.start("/tmp/a b.wav", CurrentTime));

  Window source = None;
  int positions = 0;
  long last_xy = 0;
  bool dropped = false, received = false;
  // The editor's side of the event loop.
  const auto pump_editor = [&] {
    XSync(daw, False);
    XSync(editor, False);
    while (XPending(editor)) {
      XEvent e{};
      XNextEvent(editor, &e);
      drag.event(e);
    }
    XSync(editor, False);
  };
  const auto reply = [&](const char* type, long flags, long action) {
    XEvent r{};
    r.xclient.type = ClientMessage;
    r.xclient.window = source;
    r.xclient.message_type = atom(type);
    r.xclient.format = 32;
    r.xclient.data.l[0] = static_cast<long>(target);
    r.xclient.data.l[1] = flags;
    r.xclient.data.l[4] = action;
    XSendEvent(daw, source, False, NoEventMask, &r);
  };
  // The target's side: answers each position, then asks for the file once it is dropped.
  const auto pump_daw = [&] {
    XSync(daw, False);
    while (XPending(daw)) {
      XEvent e{};
      XNextEvent(daw, &e);
      if (e.type == ClientMessage && e.xclient.message_type == atom("XdndEnter")) source = e.xclient.data.l[0];
      if (e.type == ClientMessage && e.xclient.message_type == atom("XdndPosition")) {
        ++positions;
        last_xy = e.xclient.data.l[2];
        reply("XdndStatus", 1, copy);
      }
      if (e.type == ClientMessage && e.xclient.message_type == atom("XdndDrop")) {
        dropped = true;
        XConvertSelection(daw, selection, uri, property, target, CurrentTime);
      }
      if (e.type == SelectionNotify && e.xselection.property == property) {
        received = true;
        reply("XdndFinished", 1, copy);
      }
    }
    XSync(daw, False);
  };
  const auto exchange = [&] {
    for (int i = 0; i < 4; ++i) {
      pump_editor();
      pump_daw();
    }
  };

  drag.motion(220, 20, CurrentTime);
  exchange();
  CHECK(source != None && positions == 1);
  drag.motion(240, 30, CurrentTime);
  exchange();
  CHECK(positions == 2 && last_xy == ((240L << 16) | 30));  // the target follows the pointer
  drag.release(CurrentTime);
  exchange();
  CHECK(dropped && received);
  CHECK(!drag.active());

  Atom type;
  int format;
  unsigned long count, left;
  unsigned char* data = nullptr;
  CHECK(XGetWindowProperty(daw, target, property, 0, 1024, False, uri, &type, &format, &count, &left, &data) == Success);
  CHECK(type == uri && format == 8 && std::string(reinterpret_cast<char*>(data), count) == "file:///tmp/a%20b.wav\r\n");
  XFree(data);
  XCloseDisplay(daw);
  XCloseDisplay(editor);
  XCloseDisplay(creator);
}
