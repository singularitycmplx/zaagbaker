// The plugin window (VST3 IPlugView). The host gives us a native parent window to embed into;
// we create a child window there, paint the Editor (editor.h) into it and pass it the mouse.
//
// The code is split by platform:
//   zaagbaker_view.cpp        shared: settings, skin, window size, drawing, timing
//   zaagbaker_view_x11.cpp    Linux: X11 child window and our own 60 FPS thread
//   zaagbaker_view_win32.cpp  Windows: HWND child window, timer and WM_PAINT driven by the host's loop
//
// Two threads matter on Linux: the host's UI thread (the IPlugView calls and the resize timer)
// and our frame thread (everything else). Only the atomics below are shared between them.
//
// Resizing: the host owns the window size. Our grip (and a change of UI scale) asks for a size
// from the host's thread; the host may also resize on its own. While the size is changing the
// editor draws its draft look, and bakes the full skin once the size has settled.
#pragma once

#include <atomic>
#include <cairo.h>
#include <chrono>
#include <memory>
#include <mutex>
#include <utility>
#include <vector>
#include <thread>

#include "base/source/fobject.h"
#include "pluginterfaces/gui/iplugview.h"
#include "ui/editor.h"
#include "ui/renderer_cairo.h"
#include "ui/skin.h"
#include "ui/update_check.h"

namespace zaagbaker::ui {

// Frame interval of the editor: 60 frames per second.
inline constexpr double kFrameMs = 1000.0 / 60.0;

// A window size in device pixels, with the UI scale it is drawn at.
struct Geometry {
  int w = kWidth, h = kHeight, scale = 100;
  bool operator==(const Geometry&) const = default;
  static Geometry of(Size logical, int percent) {
    return {logical.w * percent / 100, logical.h * percent / 100, percent};
  }
  // The logical size that covers the window.
  Size logical() const { return {(w * 100 + scale - 1) / scale, (h * 100 + scale - 1) / scale}; }
  uint64_t pack() const {
    return static_cast<uint64_t>(w) << 32 | static_cast<uint64_t>(h) << 12 | static_cast<uint64_t>(scale);
  }
  static Geometry unpack(uint64_t v) {
    return {static_cast<int>(v >> 32), static_cast<int>(v >> 12 & 0xFFFFF), static_cast<int>(v & 0xFFF)};
  }
};

class ZaagBakerView : public Steinberg::FObject, public Steinberg::IPlugView, private EditorHost {
 public:
  explicit ZaagBakerView(EditorContext ctx);
  ~ZaagBakerView() override;

  DEFINE_INTERFACES
    DEF_INTERFACE(IPlugView)
  END_DEFINE_INTERFACES(FObject)
  REFCOUNT_METHODS(FObject)

  Steinberg::tresult PLUGIN_API isPlatformTypeSupported(Steinberg::FIDString type) override;
  Steinberg::tresult PLUGIN_API attached(void* parent, Steinberg::FIDString type) override;
  Steinberg::tresult PLUGIN_API removed() override;
  Steinberg::tresult PLUGIN_API onWheel(float distance) override;
  Steinberg::tresult PLUGIN_API onKeyDown(Steinberg::char16 key, Steinberg::int16 keyCode,
                                          Steinberg::int16 modifiers) override;
  Steinberg::tresult PLUGIN_API onKeyUp(Steinberg::char16 key, Steinberg::int16 keyCode,
                                        Steinberg::int16 modifiers) override;
  Steinberg::tresult PLUGIN_API getSize(Steinberg::ViewRect* size) override;
  Steinberg::tresult PLUGIN_API onSize(Steinberg::ViewRect* newSize) override;
  Steinberg::tresult PLUGIN_API onFocus(Steinberg::TBool state) override;
  Steinberg::tresult PLUGIN_API setFrame(Steinberg::IPlugFrame* frame) override;
  Steinberg::tresult PLUGIN_API canResize() override;
  Steinberg::tresult PLUGIN_API checkSizeConstraint(Steinberg::ViewRect* rect) override;

  // ---- Hooks used by the platform code (frame thread unless noted) ----
  // Syncs the preset and host values and paints one frame. False if nothing changed, in which
  // case the previous picture is still right.
  bool frame();
  // The last frame, as a cairo image surface (CAIRO_FORMAT_RGB24) in device pixels.
  cairo_surface_t* frame_surface() const { return back_; }
  int pixel_width() const { return current_.w; }
  int pixel_height() const { return current_.h; }
  // Mouse input in window pixels. Drag is motion with a button held, move is without.
  void handle_press(double x, double y, MouseButton button, bool shift, bool ctrl);
  void handle_drag(double x, double y, bool shift, bool ctrl);
  void handle_release(double x, double y, MouseButton button);
  void handle_move(double x, double y);
  void handle_leave();
  void handle_wheel(double x, double y, double steps, bool shift, bool ctrl);
  void handle_wheel_across(double x, double y, double steps);  // positive: to the left
  void handle_escape();
  // A key from our own window (frame thread).
  void handle_key(const KeyEvent& e);
  // The editor has something Esc would close, or is being typed into: the platform code takes the
  // keyboard for it.
  bool wants_keys() const { return wants_escape_; }
  bool wants_text() const { return wants_text_; }
  bool pointer_cursor() const { return editor_.pointer_cursor(); }
  // Text to be put on the clipboard, handed to the platform code once.
  std::string take_copy() { return std::exchange(copy_, {}); }
#if defined(_WIN32)
  bool holds_keys_ = false;  // the window procedure took the keyboard for that
  void start_pending_file_drag();
#endif
  // Host UI thread: asks the host for a size that is waiting to be asked for.
  void on_host_timer();
  // Takes up a new window size. True if it changed; the platform code then resizes its window.
  bool sync_geometry();
  void note_present_ms(double ms) { present_sum_ms_ += ms; ++presents_; }

 private:
  // Linux only: the window's own loop on a thread of its own.
  void run();
  // EditorHost
  void settings_changed(bool commit) override;
  void scale_chosen() override;
  void resize_to(Size logical) override;
  void resize_finished() override;
  void open_url(const std::string& url) override;
  void copy_text(const std::string& text) override;
  void drag_baked_key(int pitch, std::shared_ptr<const dsp::BakeAudio> audio, int slot) override;
  bool repeated(const KeyEvent& e, bool from_host);
  // Saves the settings and bakes the skin for them (and caches it).
  void commit_settings();
  void reload_settings_if_changed();
  void request_scale();
  // Asks (through the host thread) for the window to get this size.
  void request_resize(const Geometry& wanted);
  void apply(const Geometry& g);  // a back buffer and layout for this size
  void request_skin(bool use_disk);
  void settle();  // bakes once a resize is over
  double logical(double pixels) const { return pixels * 100.0 / current_.scale; }
  static double seconds();

  Steinberg::IPlugFrame* frame_ = nullptr;

  // Platform window state.
#if defined(_WIN32)
  void* hwnd_ = nullptr;  // HWND of our child window
#else
  std::atomic<bool> running_{false};
  std::thread thread_;
  void* display_ = nullptr;   // Display* of the connection that created the window
  unsigned long window_ = 0;  // X11 child window
  Steinberg::IPtr<Steinberg::FObject> resize_timer_;  // registered with the host's run loop
#endif

  // Window size, packed Geometry values (0 = none). current_ is what we paint.
  Geometry current_;
  std::atomic<uint64_t> reported_{0};  // what getSize says (host thread writes)
  std::atomic<uint64_t> target_{0};    // host thread -> frame thread: the size the window has
  std::atomic<uint64_t> pending_{0};   // frame thread -> host thread: a size to ask for
  std::atomic<uint64_t> refused_{0};   // the last size the host turned down
  std::atomic<bool> host_can_resize_{false};
  bool in_resize_view_ = false;  // host thread: we are inside the host's resizeView
  // Frame thread.
  uint64_t requested_ = 0;
  bool bake_due_ = false;                 // the size changed and the skin has not been asked for
  std::chrono::steady_clock::time_point bake_at_{};

  // Owned by the frame thread only.
  std::shared_ptr<DiagnosticLog> diagnostics_;
  Editor editor_;
  UpdateCheck update_check_;
  std::vector<UpdateMessage> update_messages_;
  double last_escape_ = -1.0;
  std::atomic<bool> wants_escape_{false};
  std::atomic<bool> wants_text_{false};
  std::mutex keys_mutex_;
  std::vector<KeyEvent> host_keys_;  // host thread -> frame thread (onKeyDown)
  std::string copy_;
  int drag_pitch_ = -1, drag_slot_ = -1;
  std::shared_ptr<const dsp::BakeAudio> drag_audio_;
  struct Pressed {
    Key key = Key::Nothing;
    char32_t ch = 0;
    bool from_host = false;
    double at = -1.0;
  } last_key_;
  std::atomic<bool> escape_requested_{false};  // host thread -> frame thread (onKeyDown)
  int64_t settings_stamp_ = 0;
  bool save_failed_ = false;
  unsigned frames_ = 0;
  // Off-screen drawing target: each frame is painted here, then copied to the window.
  cairo_surface_t* back_ = nullptr;
  std::unique_ptr<CairoRenderer> renderer_;
  std::shared_ptr<const Skin> fallback_;  // flat skin used until the baked one is ready
  uint64_t signature_ = 0;                // of the picture in back_
  uint64_t live_signature_ = 0;
  // Timing, reported on stderr every 120 drawn frames.
  double draw_sum_ms_ = 0.0, draw_max_ms_ = 0.0, present_sum_ms_ = 0.0;
  int draws_ = 0, presents_ = 0;
  SkinLoader loader_;
};

}  // namespace zaagbaker::ui
