// Platform-independent part of the editor window. The window itself is in zaagbaker_view_x11.cpp
// (Linux) and zaagbaker_view_win32.cpp (Windows).
#include "zaagbaker_view.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>

#include "pluginterfaces/base/keycodes.h"
#include "ui/storage.h"

namespace zaagbaker::ui {
using namespace Steinberg;

void ZaagBakerView::drag_baked_key(int pitch, std::shared_ptr<const dsp::BakeAudio> audio, int slot) {
  drag_pitch_ = pitch;
  drag_slot_ = slot;
  drag_audio_ = std::move(audio);
}

namespace {

using Clock = std::chrono::steady_clock;
// How long a size has to hold still before the full skin is baked. A resize by the host has no
// "button released" for us, so it waits longer than one of our own.
constexpr auto kSettleOwn = std::chrono::milliseconds(60);
constexpr auto kSettleHost = std::chrono::milliseconds(250);

ViewRect view_rect(const Geometry& g) { return ViewRect(0, 0, g.w, g.h); }

}  // namespace

ZaagBakerView::ZaagBakerView(EditorContext ctx) : diagnostics_(ctx.diagnostics), editor_(std::move(ctx), this) {
  diagnostic_log(diagnostics_, "editor initialization begin");
  const Settings s = load_settings();
  settings_stamp_ = settings_stamp();
  editor_.theme().load(s);
  const Geometry g = Geometry::of(s.size, s.scale);
  reported_ = g.pack();
  target_ = g.pack();
  apply(g);
  request_skin(true);
  diagnostic_log(diagnostics_, "editor initialization complete");
}

ZaagBakerView::~ZaagBakerView() {
  diagnostic_log(diagnostics_, "editor destruction begin");
  removed();
  renderer_.reset();
  cairo_surface_destroy(back_);
  diagnostic_log(diagnostics_, "editor destruction complete");
}

void ZaagBakerView::apply(const Geometry& g) {
  renderer_.reset();
  if (back_) cairo_surface_destroy(back_);
  current_ = g;
  back_ = cairo_image_surface_create(CAIRO_FORMAT_RGB24, g.w, g.h);
  renderer_ = std::make_unique<CairoRenderer>(back_, g.scale / 100.0);
  editor_.set_size(g.logical());
  signature_ = 0;
}

void ZaagBakerView::request_skin(bool use_disk) {
  loader_.request(editor_.theme().settings().theme, current_.scale, use_disk, editor_.window());
}

bool ZaagBakerView::sync_geometry() {
  const Geometry g = Geometry::unpack(target_.load());
  if (g == current_) return false;
  const bool ours = g.pack() == requested_;
  requested_ = 0;
  apply(g);
  bake_due_ = true;
  bake_at_ = Clock::now() + (ours ? kSettleOwn : kSettleHost);
  return true;
}

void ZaagBakerView::settle() {
  // Not while the grip is held, however still it is.
  if (!bake_due_ || editor_.resizing_by_grip() || Clock::now() < bake_at_) return;
  bake_due_ = false;
  if (editor_.theme().settings().size == editor_.window()) {
    request_skin(true);
  } else {
    editor_.theme().set_size(editor_.window());  // the next editor opens at this size
    commit_settings();
  }
}

double ZaagBakerView::seconds() {
  return std::chrono::duration<double>(Clock::now().time_since_epoch()).count();
}

tresult PLUGIN_API ZaagBakerView::isPlatformTypeSupported(FIDString type) {
#if defined(_WIN32)
  return std::strcmp(type, kPlatformTypeHWND) == 0 ? kResultTrue : kResultFalse;
#elif defined(__APPLE__)
  (void)type;
  return kResultFalse;  // Mac window not written yet
#else
  return std::strcmp(type, kPlatformTypeX11EmbedWindowID) == 0 ? kResultTrue : kResultFalse;
#endif
}

#if defined(__APPLE__)
// Not written yet: the Mac window needs an NSView. Until then the host gets an error.
tresult PLUGIN_API ZaagBakerView::attached(void*, FIDString) { return kResultFalse; }
tresult PLUGIN_API ZaagBakerView::removed() { return kResultOk; }
#endif

bool ZaagBakerView::frame() {
  if (++frames_ % 60 == 0) reload_settings_if_changed();
  settle();
  editor_.set_can_resize(host_can_resize_);
  request_scale();
  if (escape_requested_.exchange(false)) handle_escape();
  std::vector<KeyEvent> typed;
  {
    std::lock_guard<std::mutex> lock(keys_mutex_);
    typed.swap(host_keys_);
  }
  for (const KeyEvent& e : typed)
    if (!repeated(e, true)) editor_.key(e);
  editor_.tick(seconds());
  std::vector<UpdateMessage> received;
  if (update_check_.take(&received)) update_messages_ = std::move(received);
  if (!update_messages_.empty() && editor_.can_show_announcement()) {
    UpdateMessage message = std::move(update_messages_.front());
    update_messages_.erase(update_messages_.begin());
    // Another instance may have recorded a choice since the check finished.
    const std::string choice = read_update_choice(message.release);
    if (message.release ? message.version != choice : newer_announcement(message.id, choice)) {
      std::vector<MenuItem> buttons(message.release ? 3 : 2);
      buttons[0].label = "OK";
      if (message.release) {
        buttons[1].label = "Skip this version";
        buttons[1].action = [version = message.version] { save_update_choice(true, version); };
        buttons[2].label = "Download";
        buttons[2].action = [url = message.download_url, version = message.version] {
          open_download_page(download_tracking_url(url, version));
        };
      } else {
        buttons[1].label = "Don't show again";
        buttons[1].action = [id = message.id] { save_update_choice(false, id); };
      }
      editor_.show_announcement(message.release ? "UPDATE " + message.version : "ANNOUNCEMENT",
                                std::move(message.markdown), std::move(buttons), std::move(message.images));
    }
  }
  wants_escape_ = editor_.wants_escape();
  wants_text_ = editor_.wants_text();

  // The baked skin. Its sprites serve any window size at the same scale; where its size does
  // not match the window, the editor draws its draft.
  std::shared_ptr<const Skin> skin = loader_.current();
  if (!skin || skin->scale != current_.scale) {
    const ThemeSpec& spec = editor_.theme().settings().theme;
    if (!fallback_ || fallback_->scale != current_.scale || !(fallback_->size == editor_.window()) ||
        !(fallback_->theme.spec == spec))
      fallback_ = flat_skin(spec, current_.scale, editor_.window());
    skin = fallback_;
  }

  const uint64_t sig = Hash(editor_.signature()).add(skin->serial).add(current_.pack()).value();
  const uint64_t live = editor_.live_signature();
  const bool same = sig == signature_;
  if (same && live == live_signature_) return false;
  signature_ = sig;
  live_signature_ = live;

  const auto start = std::chrono::steady_clock::now();
  editor_.draw(*renderer_, *skin, same);
  cairo_surface_flush(back_);
  const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
  // Timing report: one line every 120 drawn frames on stderr.
  draw_sum_ms_ += ms;
  draw_max_ms_ = std::max(draw_max_ms_, ms);
  if (++draws_ == 120) {
    std::fprintf(stderr, "zaagbaker ui: draw avg %.2f ms, max %.2f ms, present avg %.2f ms (budget %.2f ms)\n",
                 draw_sum_ms_ / draws_, draw_max_ms_, presents_ ? present_sum_ms_ / presents_ : 0.0, kFrameMs);
    draw_sum_ms_ = draw_max_ms_ = present_sum_ms_ = 0.0;
    draws_ = presents_ = 0;
  }
  return true;
}

// ---- Settings and window scale ----

void ZaagBakerView::commit_settings() {
  save_failed_ = !save_settings(editor_.theme().settings());
  settings_stamp_ = settings_stamp();
  request_skin(true);
}

// Another editor instance (or the user) may have saved new settings. Each window keeps its
// own size.
void ZaagBakerView::reload_settings_if_changed() {
  if (editor_.resizing_by_grip()) return;
  const int64_t stamp = settings_stamp();
  if (stamp == settings_stamp_) return;
  settings_stamp_ = stamp;
  Settings s = load_settings();
  s.size = editor_.theme().settings().size;
  if (s == editor_.theme().settings()) return;
  editor_.theme().load(s);
  request_skin(true);
}

void ZaagBakerView::request_resize(const Geometry& wanted) {
  const uint64_t packed = wanted.pack();
  if (!host_can_resize_ || packed == refused_ || packed == requested_) return;
  if (requested_ == 0 && wanted == current_) return;
  requested_ = packed;
  pending_ = packed;
}

void ZaagBakerView::request_scale() {
  const int wanted = editor_.theme().settings().scale;
  const bool refused = Geometry::unpack(refused_).scale == wanted;
  const bool possible = host_can_resize_ && !refused;
  if (wanted != current_.scale && possible && !editor_.resizing_by_grip())
    request_resize(Geometry::of(editor_.window(), wanted));
  if (save_failed_) editor_.set_note("Could not save the settings file.");
  else if (wanted != current_.scale && !possible) editor_.set_note("New scale applies when the editor reopens.");
  else editor_.set_note("Applies to every project.");
}

// ---- EditorHost ----

void ZaagBakerView::settings_changed(bool commit) {
  if (commit) commit_settings();
  else request_skin(false);  // live preview; saved when the button is released
}

void ZaagBakerView::scale_chosen() {
  refused_ = 0;  // choosing again tries again
  requested_ = 0;
}

void ZaagBakerView::resize_to(Size logical_size) { request_resize(Geometry::of(logical_size, current_.scale)); }

void ZaagBakerView::resize_finished() {
  if (bake_due_) bake_at_ = Clock::now() + kSettleOwn;
}

void ZaagBakerView::on_host_timer() {
  const uint64_t packed = pending_.exchange(0);
  if (packed == 0) return;
  bool ok = false;
  if (frame_) {
    // The host may call getSize and onSize from inside resizeView.
    const uint64_t before = reported_.exchange(packed);
    ViewRect r = view_rect(Geometry::unpack(packed));
    in_resize_view_ = true;
    ok = frame_->resizeView(this, &r) == kResultOk;
    in_resize_view_ = false;
    if (!ok) reported_ = before;
  }
  if (ok) {
    refused_ = 0;
    target_ = packed;
  } else {
    refused_ = packed;
  }
}

// ---- Mouse ----

void ZaagBakerView::handle_press(double x, double y, MouseButton button, bool shift, bool ctrl) {
  if (editor_.grip_bounds().contains(logical(x), logical(y))) {
    refused_ = 0;  // a new drag of the grip may ask again
    requested_ = 0;
  }
  editor_.press(logical(x), logical(y), button, shift, ctrl, seconds());
  wants_escape_ = editor_.wants_escape();
  wants_text_ = editor_.wants_text();
}

void ZaagBakerView::handle_escape() {
  // One key press can reach us twice, from the host and from our own window.
  const double now = seconds();
  if (now - last_escape_ < 0.08) return;
  last_escape_ = now;
  editor_.escape();
  wants_escape_ = editor_.wants_escape();
}

// A host may pass a key both through onKeyDown and to our window: the second arrival is dropped.
bool ZaagBakerView::repeated(const KeyEvent& e, bool from_host) {
  const double now = seconds();
  const bool again = e.key == last_key_.key && e.ch == last_key_.ch && from_host != last_key_.from_host &&
                     now - last_key_.at < 0.06;
  last_key_ = again ? Pressed{} : Pressed{e.key, e.ch, from_host, now};
  return again;
}

void ZaagBakerView::handle_key(const KeyEvent& e) {
  if (e.key == Key::Escape) {
    handle_escape();
    return;
  }
  if (!repeated(e, false)) editor_.key(e);
  wants_escape_ = editor_.wants_escape();
  wants_text_ = editor_.wants_text();
}

void ZaagBakerView::open_url(const std::string& url) { open_download_page(url); }

void ZaagBakerView::copy_text(const std::string& text) { copy_ = text; }

void ZaagBakerView::handle_drag(double x, double y, bool shift, bool ctrl) {
  editor_.drag(logical(x), logical(y), shift, ctrl);
}

void ZaagBakerView::handle_release(double x, double y, MouseButton button) {
  editor_.release(logical(x), logical(y), button);
}

void ZaagBakerView::handle_move(double x, double y) { editor_.move(logical(x), logical(y)); }

void ZaagBakerView::handle_leave() { editor_.leave(); }

void ZaagBakerView::handle_wheel(double x, double y, double steps, bool shift, bool ctrl) {
  editor_.wheel(logical(x), logical(y), steps, shift, ctrl, seconds());
}

void ZaagBakerView::handle_wheel_across(double x, double y, double steps) {
  editor_.wheel_across(logical(x), logical(y), steps);
}

// ---- IPlugView ----

tresult PLUGIN_API ZaagBakerView::onWheel(float) { return kResultFalse; }
// Hosts that pass keys to the editor do so here, on their UI thread. Esc is ours only while there
// is something for it to close; everything else only while the preset browser is open.
tresult PLUGIN_API ZaagBakerView::onKeyDown(char16 key, int16 keyCode, int16 modifiers) {
  if (keyCode == KEY_ESCAPE) {
    if (!wants_escape_) return kResultFalse;
    escape_requested_ = true;
    return kResultTrue;
  }
  if (!wants_text_) return kResultFalse;
  KeyEvent e;
  e.shift = (modifiers & kShiftKey) != 0;
  e.ctrl = (modifiers & kCommandKey) != 0;
  switch (keyCode) {
    case KEY_BACK: e.key = Key::Backspace; break;
    case KEY_DELETE: e.key = Key::Delete; break;
    case KEY_RETURN:
    case KEY_ENTER: e.key = Key::Enter; break;
    case KEY_TAB: e.key = Key::Tab; break;
    case KEY_LEFT: e.key = Key::Left; break;
    case KEY_RIGHT: e.key = Key::Right; break;
    case KEY_UP: e.key = Key::Up; break;
    case KEY_DOWN: e.key = Key::Down; break;
    case KEY_HOME: e.key = Key::Home; break;
    case KEY_END: e.key = Key::End; break;
    case KEY_PAGEUP: e.key = Key::PageUp; break;
    case KEY_PAGEDOWN: e.key = Key::PageDown; break;
    case KEY_SPACE:
      e.key = Key::Char;
      e.ch = ' ';
      break;
    default:
      // Half of a surrogate pair is not a character; ctrl+V goes to our window, which can paste.
      if (key < 32 || (key >= 0xD800 && key < 0xE000) || (e.ctrl && (key == 'v' || key == 'V'))) return kResultFalse;
      e.key = Key::Char;
      e.ch = e.ctrl && key >= 'A' && key <= 'Z' ? static_cast<char32_t>(key + 32) : static_cast<char32_t>(key);
  }
  std::lock_guard<std::mutex> lock(keys_mutex_);
  if (host_keys_.size() < 64) host_keys_.push_back(std::move(e));
  return kResultTrue;
}
tresult PLUGIN_API ZaagBakerView::onKeyUp(char16, int16, int16) { return kResultFalse; }

tresult PLUGIN_API ZaagBakerView::getSize(ViewRect* size) {
  if (!size) return kInvalidArgument;
  *size = view_rect(Geometry::unpack(reported_));
  return kResultOk;
}

// The host has resized the window (also in answer to our own request).
tresult PLUGIN_API ZaagBakerView::onSize(ViewRect* rect) {
  if (!rect) return kInvalidArgument;
  if (!in_resize_view_ && rect->getWidth() > 0 && rect->getHeight() > 0) {
    const Geometry g{rect->getWidth(), rect->getHeight(), Geometry::unpack(reported_).scale};
    reported_ = g.pack();
    target_ = g.pack();
  }
  return kResultOk;
}

tresult PLUGIN_API ZaagBakerView::onFocus(TBool) { return kResultOk; }

tresult PLUGIN_API ZaagBakerView::setFrame(IPlugFrame* frame) {
  frame_ = frame;
  return kResultOk;
}

tresult PLUGIN_API ZaagBakerView::canResize() { return kResultTrue; }

// Keeps a size the host proposes within the editor's limits.
tresult PLUGIN_API ZaagBakerView::checkSizeConstraint(ViewRect* rect) {
  if (!rect) return kInvalidArgument;
  const int scale = Geometry::unpack(reported_).scale;
  const Geometry lo = Geometry::of({kMinWidth, kMinHeight}, scale), hi = Geometry::of({kMaxWidth, kMaxHeight}, scale);
  rect->right = rect->left + std::clamp(rect->getWidth(), lo.w, hi.w);
  rect->bottom = rect->top + std::clamp(rect->getHeight(), lo.h, hi.h);
  return kResultOk;
}

}  // namespace zaagbaker::ui
