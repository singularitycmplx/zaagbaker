// Windows editor window: an HWND child window in the host's window. The host's message loop
// drives it: a timer every frame interval draws the next frame, and WM_PAINT copies it to the screen.
#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <windowsx.h>
#include <objidl.h>
#include <ole2.h>
#include <shlobj.h>

#include <cairo.h>

#include <chrono>
#include <cstring>
#include <string>

#include "ui/zaagbaker_view.h"
#include "ui/bake_export.h"
#include "ui/storage.h"

namespace zaagbaker::ui {
using namespace Steinberg;

namespace {

constexpr wchar_t kWindowClass[] = L"ZaagBakerEditorWindow";
constexpr UINT_PTR kFrameTimer = 1;
bool g_class_registered = false;

class FileDropSource final : public IDropSource {
 public:
  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** out) override {
    if (!out) return E_POINTER;
    *out = nullptr;
    if (iid == IID_IUnknown || iid == IID_IDropSource) {
      *out = static_cast<IDropSource*>(this); AddRef(); return S_OK;
    }
    return E_NOINTERFACE;
  }
  ULONG STDMETHODCALLTYPE AddRef() override { return ++refs_; }
  ULONG STDMETHODCALLTYPE Release() override { const ULONG n = --refs_; if (!n) delete this; return n; }
  HRESULT STDMETHODCALLTYPE QueryContinueDrag(BOOL escape, DWORD keys) override {
    if (escape) return DRAGDROP_S_CANCEL;
    return (keys & MK_LBUTTON) ? S_OK : DRAGDROP_S_DROP;
  }
  HRESULT STDMETHODCALLTYPE GiveFeedback(DWORD) override { return DRAGDROP_S_USEDEFAULTCURSORS; }
 private:
  ULONG refs_ = 1;
};

// Copies the cairo frame (32-bit BGRX rows, top row first) into the window's device context.
void present(HDC hdc, cairo_surface_t* surf) {
  const int width = cairo_image_surface_get_width(surf), height = cairo_image_surface_get_height(surf);
  if (cairo_image_surface_get_stride(surf) != width * 4) return;
  BITMAPINFO bmi{};
  bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
  bmi.bmiHeader.biWidth = width;
  bmi.bmiHeader.biHeight = -height;  // negative: top-down rows, like cairo
  bmi.bmiHeader.biPlanes = 1;
  bmi.bmiHeader.biBitCount = 32;
  bmi.bmiHeader.biCompression = BI_RGB;
  StretchDIBits(hdc, 0, 0, width, height, 0, 0, width, height,
                cairo_image_surface_get_data(surf), &bmi, DIB_RGB_COLORS, SRCCOPY);
}

std::wstring wide_of(const std::string& s) {
  const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
  std::wstring out(static_cast<std::size_t>(n), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), n);
  return out;
}

void set_clipboard(HWND hwnd, const std::string& text) {
  const std::wstring wide = wide_of(text);
  if (!OpenClipboard(hwnd)) return;
  EmptyClipboard();
  if (HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE, (wide.size() + 1) * sizeof(wchar_t))) {
    if (void* to = GlobalLock(memory)) {
      std::memcpy(to, wide.c_str(), (wide.size() + 1) * sizeof(wchar_t));
      GlobalUnlock(memory);
      if (!SetClipboardData(CF_UNICODETEXT, memory)) GlobalFree(memory);
    } else {
      GlobalFree(memory);
    }
  }
  CloseClipboard();
}

std::string clipboard_text(HWND hwnd) {
  std::string out;
  if (!OpenClipboard(hwnd)) return out;
  if (HANDLE memory = GetClipboardData(CF_UNICODETEXT)) {
    if (const auto* wide = static_cast<const wchar_t*>(GlobalLock(memory))) {
      const std::size_t length = wcsnlen(wide, 4096);
      const int n = WideCharToMultiByte(CP_UTF8, 0, wide, static_cast<int>(length), nullptr, 0, nullptr, nullptr);
      out.resize(static_cast<std::size_t>(n));
      WideCharToMultiByte(CP_UTF8, 0, wide, static_cast<int>(length), out.data(), n, nullptr, nullptr);
      GlobalUnlock(memory);
    }
  }
  CloseClipboard();
  return out;
}

LRESULT CALLBACK view_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
  auto* view = reinterpret_cast<ZaagBakerView*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
  if (!view) return DefWindowProcW(hwnd, msg, wp, lp);
  switch (msg) {
    case WM_TIMER:
      if (wp == kFrameTimer) {
        view->on_host_timer();  // we are on the host's UI thread
        const bool changed = view->sync_geometry();
        if (changed)
          SetWindowPos(hwnd, nullptr, 0, 0, view->pixel_width(), view->pixel_height(),
                       SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
        if (view->frame() || changed) InvalidateRect(hwnd, nullptr, FALSE);
        // Take the keyboard once when Esc gets something to close, and give it back after.
        if (const std::string copy = view->take_copy(); !copy.empty()) set_clipboard(hwnd, copy);
        if (view->wants_keys() != view->holds_keys_) {
          view->holds_keys_ = view->wants_keys();
          if (view->holds_keys_) SetFocus(hwnd);
          else if (GetFocus() == hwnd) SetFocus(GetParent(hwnd));
        }
      }
      return 0;
    case WM_ERASEBKGND:
      return 1;  // the frame covers the whole client area; no background to erase
    case WM_PAINT: {
      PAINTSTRUCT ps;
      HDC hdc = BeginPaint(hwnd, &ps);
      const auto start = std::chrono::steady_clock::now();
      present(hdc, view->frame_surface());
      view->note_present_ms(
          std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count());
      EndPaint(hwnd, &ps);
      return 0;
    }
    case WM_LBUTTONDOWN:
    case WM_RBUTTONDOWN:
      if (view->wants_text()) SetFocus(hwnd);  // a click takes the keyboard back
      SetCapture(hwnd);  // keep getting mouse moves when the pointer leaves the window
      view->handle_press(GET_X_LPARAM(lp), GET_Y_LPARAM(lp),
                         msg == WM_LBUTTONDOWN ? MouseButton::Left : MouseButton::Right, (wp & MK_SHIFT) != 0,
                         (wp & MK_CONTROL) != 0);
      return 0;
    case WM_MOUSEMOVE: {
      TRACKMOUSEEVENT track{sizeof(TRACKMOUSEEVENT), TME_LEAVE, hwnd, 0};
      TrackMouseEvent(&track);  // for WM_MOUSELEAVE
      if (wp & (MK_LBUTTON | MK_RBUTTON)) {
        view->handle_drag(GET_X_LPARAM(lp), GET_Y_LPARAM(lp), (wp & MK_SHIFT) != 0, (wp & MK_CONTROL) != 0);
        view->addRef();
        view->start_pending_file_drag();
        SetCursor(LoadCursor(nullptr, view->pointer_cursor() ? IDC_HAND : IDC_ARROW));
        view->release();
        return 0;
      } else
        view->handle_move(GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
      SetCursor(LoadCursor(nullptr, view->pointer_cursor() ? IDC_HAND : IDC_ARROW));
      return 0;
    }
    case WM_SETCURSOR:
      if (LOWORD(lp) == HTCLIENT) {
        SetCursor(LoadCursor(nullptr, view->pointer_cursor() ? IDC_HAND : IDC_ARROW));
        return TRUE;
      }
      return DefWindowProcW(hwnd, msg, wp, lp);
    case WM_MOUSELEAVE:
      view->handle_leave();
      return 0;
    case WM_MOUSEWHEEL: {
      POINT at{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};  // screen coordinates
      ScreenToClient(hwnd, &at);
      view->handle_wheel(at.x, at.y, GET_WHEEL_DELTA_WPARAM(wp) / static_cast<double>(WHEEL_DELTA),
                         (GET_KEYSTATE_WPARAM(wp) & MK_SHIFT) != 0, (GET_KEYSTATE_WPARAM(wp) & MK_CONTROL) != 0);
      return 0;
    }
    case WM_MOUSEHWHEEL: {
      POINT at{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};  // screen coordinates
      ScreenToClient(hwnd, &at);
      view->handle_wheel_across(at.x, at.y, -GET_WHEEL_DELTA_WPARAM(wp) / static_cast<double>(WHEEL_DELTA));
      return 0;
    }
    case WM_KEYDOWN: {
      if (wp == VK_ESCAPE && view->wants_keys()) {
        view->handle_escape();
        return 0;
      }
      if (!view->wants_text()) return DefWindowProcW(hwnd, msg, wp, lp);
      KeyEvent e;
      e.shift = GetKeyState(VK_SHIFT) < 0;
      // AltGr arrives as ctrl with alt: it types characters.
      e.ctrl = GetKeyState(VK_CONTROL) < 0 && GetKeyState(VK_MENU) >= 0;
      switch (wp) {
        case VK_RETURN: e.key = Key::Enter; break;
        case VK_BACK: e.key = Key::Backspace; break;
        case VK_DELETE: e.key = Key::Delete; break;
        case VK_TAB: e.key = Key::Tab; break;
        case VK_LEFT: e.key = Key::Left; break;
        case VK_RIGHT: e.key = Key::Right; break;
        case VK_UP: e.key = Key::Up; break;
        case VK_DOWN: e.key = Key::Down; break;
        case VK_HOME: e.key = Key::Home; break;
        case VK_END: e.key = Key::End; break;
        case VK_PRIOR: e.key = Key::PageUp; break;
        case VK_NEXT: e.key = Key::PageDown; break;
        default:
          if (!e.ctrl || wp < 'A' || wp > 'Z') return 0;  // characters arrive as WM_CHAR
          if (wp == 'V') {
            e.key = Key::Text;
            e.ctrl = false;
            e.text = clipboard_text(hwnd);
          } else {
            e.key = Key::Char;
            e.ch = static_cast<char32_t>(wp - 'A' + 'a');
          }
      }
      view->handle_key(e);
      return 0;
    }
    case WM_CHAR: {
      if (!view->wants_text() || wp < 32 || wp == 127) return 0;
      static wchar_t high = 0;
      char32_t c = static_cast<char32_t>(wp);
      if (wp >= 0xD800 && wp < 0xDC00) {
        high = static_cast<wchar_t>(wp);
        return 0;
      }
      if (wp >= 0xDC00 && wp < 0xE000) {
        if (!high) return 0;
        c = 0x10000 + ((high - 0xD800) << 10) + (wp - 0xDC00);
      }
      high = 0;
      KeyEvent e;
      e.key = Key::Char;
      e.ch = c;
      view->handle_key(e);
      return 0;
    }
    case WM_GETDLGCODE:
      return view->wants_keys() ? DLGC_WANTALLKEYS | DLGC_WANTCHARS : DefWindowProcW(hwnd, msg, wp, lp);
    case WM_CONTEXTMENU:
      return 0;  // the right button is ours
    case WM_CAPTURECHANGED: {
      // Capture taken away: end whatever was being dragged.
      POINT at{};
      GetCursorPos(&at);
      ScreenToClient(hwnd, &at);
      view->handle_release(at.x, at.y, MouseButton::Left);
      view->handle_release(at.x, at.y, MouseButton::Right);
      return 0;
    }
    case WM_LBUTTONUP:
    case WM_RBUTTONUP:
      view->handle_release(GET_X_LPARAM(lp), GET_Y_LPARAM(lp),
                           msg == WM_LBUTTONUP ? MouseButton::Left : MouseButton::Right);
      if (!(wp & (MK_LBUTTON | MK_RBUTTON))) ReleaseCapture();
      return 0;
    default:
      return DefWindowProcW(hwnd, msg, wp, lp);
  }
}

}  // namespace

void ZaagBakerView::start_pending_file_drag() {
  auto audio = std::move(drag_audio_);
  const int pitch = std::exchange(drag_pitch_, -1), slot = std::exchange(drag_slot_, -1);
  if (!audio) return;
  // The shell drag runs a nested message loop; keep the view alive if the host closes it.
  addRef();
  const HRESULT initialized = OleInitialize(nullptr);
  if (SUCCEEDED(initialized)) {
    GUID id{};
    wchar_t uuid[40]{};
    std::error_code ec;
    const auto dir = config_dir() / "baked-exports";
    std::filesystem::create_directories(dir, ec);
    if (!ec && SUCCEEDED(CoCreateGuid(&id)) && StringFromGUID2(id, uuid, 40)) {
      static constexpr const wchar_t* names[] = {L"C", L"Csharp", L"D", L"Dsharp", L"E", L"F", L"Fsharp", L"G", L"Gsharp", L"A", L"Asharp", L"B"};
      const auto path = dir / (std::wstring(L"ZAAGBAKER-") + names[pitch % 12] + std::to_wstring(pitch / 12 - 1) + L"-" + uuid + L".wav");
      if (write_bake_wav(path, *audio, slot)) {
        if (PIDLIST_ABSOLUTE item = ILCreateFromPathW(path.c_str())) {
          IDataObject* data = nullptr;
          PCUITEMID_CHILD items[] = {reinterpret_cast<PCUITEMID_CHILD>(item)};
          if (SUCCEEDED(SHCreateDataObject(nullptr, 1, items, nullptr, IID_IDataObject, reinterpret_cast<void**>(&data)))) {
            auto* source = new FileDropSource;
            DWORD effect = DROPEFFECT_NONE;
            ReleaseCapture();
            DoDragDrop(data, source, DROPEFFECT_COPY, &effect);
            source->Release();
            data->Release();
          } else editor_.set_note("Could not start sample drag.");
          CoTaskMemFree(item);
        } else editor_.set_note("Could not open exported sample.");
      } else editor_.set_note("Could not write baked sample.");
    } else editor_.set_note("Could not create baked sample folder.");
    OleUninitialize();
  } else editor_.set_note("Could not initialize sample drag.");
  release();
}

tresult PLUGIN_API ZaagBakerView::attached(void* parent, FIDString type) {
  if (std::strcmp(type, kPlatformTypeHWND) != 0) return kResultFalse;
  HINSTANCE instance = GetModuleHandleW(nullptr);
  if (!g_class_registered) {
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = view_proc;
    wc.hInstance = instance;
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.lpszClassName = kWindowClass;
    if (!RegisterClassExW(&wc)) return kResultFalse;
    g_class_registered = true;
  }
  HWND hwnd = CreateWindowExW(0, kWindowClass, L"", WS_CHILD | WS_VISIBLE, 0, 0, pixel_width(), pixel_height(),
                              static_cast<HWND>(parent), nullptr, instance, nullptr);
  if (!hwnd) return kResultFalse;
  SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));
  host_can_resize_ = frame_ != nullptr;
  signature_ = 0;
  frame();  // something to show on the first WM_PAINT
  // Windows timers run at about 15.6 ms; that is close enough to the 60 FPS target.
  SetTimer(hwnd, kFrameTimer, static_cast<UINT>(kFrameMs), nullptr);
  hwnd_ = hwnd;
  return kResultOk;
}

tresult PLUGIN_API ZaagBakerView::removed() {
  if (!hwnd_) return kResultOk;
  HWND hwnd = static_cast<HWND>(hwnd_);
  KillTimer(hwnd, kFrameTimer);
  SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);  // no more messages reach this view
  DestroyWindow(hwnd);
  hwnd_ = nullptr;
  host_can_resize_ = false;
  return kResultOk;
}

}  // namespace zaagbaker::ui
#endif
