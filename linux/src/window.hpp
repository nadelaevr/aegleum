#pragma once

// GTK hosts for the shared viewer and MPR window procedures. HWND is the
// top-level widget; coordinates and GL buffers belong to its drawing area.
#include <algorithm>
#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

constexpr UINT WM_DESTROY = 0x02, WM_SIZE = 0x05, WM_SETTEXT = 0x0c, WM_PAINT = 0x0f,
               WM_QUIT = 0x12, WM_ERASEBKGND = 0x14, WM_SETCURSOR = 0x20,
               WM_CONTEXTMENU = 0x7b, WM_KEYDOWN = 0x100, WM_CHAR = 0x102,
               WM_TIMER = 0x113, WM_MOUSEMOVE = 0x200, WM_LBUTTONDOWN = 0x201,
               WM_LBUTTONUP = 0x202, WM_LBUTTONDBLCLK = 0x203, WM_RBUTTONDOWN = 0x204,
               WM_RBUTTONUP = 0x205, WM_MBUTTONDOWN = 0x207, WM_MBUTTONUP = 0x208,
               WM_MOUSEWHEEL = 0x20a, WM_CAPTURECHANGED = 0x215, WM_DROPFILES = 0x233;
constexpr UINT VK_BACK = 8, VK_TAB = 9, VK_RETURN = 13, VK_SHIFT = 16, VK_CONTROL = 17, VK_MENU = 18,
               VK_ESCAPE = 27, VK_PRIOR = 33, VK_NEXT = 34, VK_END = 35, VK_HOME = 36,
               VK_LEFT = 37, VK_UP = 38, VK_RIGHT = 39, VK_DOWN = 40, VK_DELETE = 46,
               VK_APPS = 93, VK_ADD = 107, VK_SUBTRACT = 109, VK_F2 = 113, VK_F3 = 114,
               VK_F4 = 115, VK_F11 = 122, VK_F12 = 123, VK_OEM_PLUS = 187,
               VK_OEM_COMMA = 188, VK_OEM_MINUS = 189, VK_OEM_PERIOD = 190,
               VK_OEM_4 = 219, VK_OEM_5 = 220, VK_OEM_6 = 221;
constexpr UINT MK_LBUTTON = 1, MK_RBUTTON = 2, MK_SHIFT = 4, MK_CONTROL = 8, MK_MBUTTON = 16;
constexpr int WHEEL_DELTA = 120, HTCLIENT = 1, KEYEVENTF_KEYUP = 2;
constexpr UINT CS_VREDRAW = 1, CS_HREDRAW = 2, CS_DBLCLKS = 8, PM_REMOVE = 1;
constexpr DWORD WS_OVERLAPPEDWINDOW = 0x00cf0000, WS_VISIBLE = 0x10000000;
constexpr int CW_USEDEFAULT = G_MININT, SW_HIDE = 0, SW_SHOWNORMAL = 1, SW_SHOWMAXIMIZED = 3,
              SW_SHOW = 5, SW_RESTORE = 9, SW_SHOWDEFAULT = 10;

inline WORD LOWORD(WPARAM value) { return static_cast<WORD>(value); }
inline WORD HIWORD(WPARAM value) { return static_cast<WORD>(value >> 16); }
inline WPARAM MAKEWPARAM(int lo, int hi) {
  return static_cast<WORD>(lo) | (static_cast<WPARAM>(static_cast<WORD>(hi)) << 16);
}
inline LPARAM MAKELPARAM(int lo, int hi) { return static_cast<LPARAM>(MAKEWPARAM(lo, hi)); }
inline int GET_X_LPARAM(LPARAM value) { return static_cast<std::int16_t>(LOWORD(value)); }
inline int GET_Y_LPARAM(LPARAM value) { return static_cast<std::int16_t>(HIWORD(value)); }
inline int GET_WHEEL_DELTA_WPARAM(WPARAM value) { return static_cast<std::int16_t>(HIWORD(value)); }
inline int GET_KEYSTATE_WPARAM(WPARAM value) { return LOWORD(value); }

using HCURSOR = const char*;
constexpr HCURSOR IDC_ARROW = "default", IDC_CROSS = "crosshair";
inline HCURSOR LoadCursorW(HINSTANCE, HCURSOR cursor) { return cursor; }
using WNDPROC = LRESULT (CALLBACK *)(HWND, UINT, WPARAM, LPARAM);
struct WNDCLASSEXW {
  UINT cbSize, style;
  WNDPROC lpfnWndProc;
  HINSTANCE hInstance;
  HCURSOR hCursor;
  void* hbrBackground;
  const wchar_t* lpszClassName;
};

namespace linux_window {

struct Window {
  HWND area = nullptr;
  WNDPROC proc = nullptr;
  UINT style = 0;
  cairo_t* paint = nullptr;
  GdkGLContext* context = nullptr;
  GLuint texture = 0;
  int width = 0, height = 0;
  double scroll = 0;
  std::map<WPARAM, guint> timers;
};

inline std::map<std::wstring, WNDCLASSEXW> classes;
inline std::map<HWND, std::shared_ptr<Window>> windows;
inline std::mutex mutex;
inline const auto uiThread = std::this_thread::get_id();
inline HWND capture = nullptr, dispatching = nullptr;
inline GdkGLContext* renderer = nullptr;
inline unsigned simulatedModifiers = 0;
inline bool quit = false;
inline int exitCode = 0;

// Workers only look up handles. Never ask GTK to validate a potentially
// destroyed pointer; a queued notification also carries its original identity.
inline std::shared_ptr<Window> lookup(HWND hwnd) {
  std::lock_guard<std::mutex> lock(mutex);
  auto it = windows.find(hwnd);
  return it == windows.end() ? nullptr : it->second;
}

inline LRESULT send(HWND hwnd, WNDPROC proc, UINT message, WPARAM w, LPARAM l) {
  if (!proc) return 0;
  HWND saved = dispatching;
  dispatching = hwnd;
  const LRESULT result = proc(hwnd, message, w, l);
  dispatching = saved;
  return result;
}

}  // namespace linux_window

inline BOOL IsWindow(HWND hwnd) { return linux_window::lookup(hwnd) != nullptr; }

// Масштаб HiDPI у GdkWindow (1 на обычном экране, 2 на HiDPI/фрактальном):
// буфер кадра и gdk_cairo_draw_from_gl должны жить в тех же пикселях.
inline int linuxWindowScale(HWND hwnd) {
  auto win = linux_window::lookup(hwnd);
  auto* gw = win && win->area ? gtk_widget_get_window(win->area) : nullptr;
  const int factor = gw ? gdk_window_get_scale_factor(gw) : 1;
  return factor > 0 ? factor : 1;
}
inline HWND GetCapture() { return linux_window::capture; }
inline BOOL ReleaseCapture() {
  HWND hwnd = GetCapture();
  linux_window::capture = nullptr;
  auto win = linux_window::lookup(hwnd);
  if (!win) return FALSE;
  if (gtk_widget_has_grab(win->area)) gtk_grab_remove(win->area);
  linux_window::send(hwnd, win->proc, WM_CAPTURECHANGED, 0, 0);
  return TRUE;
}

inline HWND SetCapture(HWND hwnd) {
  HWND previous = GetCapture();
  if (previous == hwnd) return previous;
  if (previous) ReleaseCapture();
  if (auto win = linux_window::lookup(hwnd)) {
    linux_window::capture = hwnd;
    // GDK already implicitly grabs the pointer on press, including outside
    // the window. Keep GTK's event routing on this area for the whole drag.
    if (gtk_widget_get_mapped(win->area)) gtk_grab_add(win->area);
  }
  return previous;
}

inline void linuxTrackWindow(HWND hwnd) {
  auto win = std::make_shared<linux_window::Window>();
  win->area = hwnd;
  {
    std::lock_guard<std::mutex> lock(linux_window::mutex);
    if (!linux_window::windows.emplace(hwnd, win).second) return;
  }
  g_signal_connect(hwnd, "destroy", G_CALLBACK(+[](HWND hwnd, gpointer) {
    auto win = linux_window::lookup(hwnd);
    if (GetCapture() == hwnd) ReleaseCapture();
    {
      std::lock_guard<std::mutex> lock(linux_window::mutex);
      linux_window::windows.erase(hwnd);
    }
    for (auto timer : win->timers) g_source_remove(timer.second);
    linux_window::send(hwnd, win->proc, WM_DESTROY, 0, 0);
    if (win->context) {
      // The main loop releases GL resources after observing WM_QUIT. GDK
      // retains the current context on this thread until it is replaced.
      gdk_gl_context_make_current(win->context);
      if (linux_window::renderer == win->context) linux_window::renderer = nullptr;
      g_clear_object(&win->context);
    }
  }), nullptr);
}

inline BOOL DestroyWindow(HWND hwnd) {
  if (!IsWindow(hwnd)) return FALSE;
  gtk_widget_destroy(hwnd);
  return TRUE;
}

inline BOOL SetWindowTextW(HWND hwnd, const wchar_t* text) {
  const auto utf8 = linuxUtf8(text ? text : L"");
  if (GTK_IS_LABEL(hwnd)) gtk_label_set_text(GTK_LABEL(hwnd), utf8.c_str());
  else if (GTK_IS_ENTRY(hwnd)) gtk_entry_set_text(GTK_ENTRY(hwnd), utf8.c_str());
  else if (GTK_IS_WINDOW(hwnd)) gtk_window_set_title(GTK_WINDOW(hwnd), utf8.c_str());
  else return FALSE;
  return TRUE;
}

inline BOOL ShowWindow(HWND hwnd, int command) {
  if (!IsWindow(hwnd)) return FALSE;
  if (command == SW_HIDE) gtk_widget_hide(hwnd);
  else {
    if (command == SW_SHOWMAXIMIZED) gtk_window_maximize(GTK_WINDOW(hwnd));
    if (command == SW_RESTORE) gtk_window_deiconify(GTK_WINDOW(hwnd));
    gtk_widget_show(hwnd);
  }
  return TRUE;
}

inline BOOL IsIconic(HWND hwnd) {
  auto* window = IsWindow(hwnd) ? gtk_widget_get_window(hwnd) : nullptr;
  return window && (gdk_window_get_state(window) & GDK_WINDOW_STATE_ICONIFIED);
}
inline BOOL IsZoomed(HWND hwnd) {
  return IsWindow(hwnd) && gtk_window_is_maximized(GTK_WINDOW(hwnd));
}
inline BOOL SetForegroundWindow(HWND hwnd) {
  if (!IsWindow(hwnd)) return FALSE;
  gtk_window_present(GTK_WINDOW(hwnd));
  return TRUE;
}
inline void SetFocus(HWND hwnd) {
  auto win = linux_window::lookup(hwnd);
  gtk_widget_grab_focus(win ? win->area : hwnd);
}
inline HWND GetParent(HWND hwnd) {
  return GTK_WIDGET(gtk_window_get_transient_for(GTK_WINDOW(hwnd)));
}

inline BOOL AdjustWindowRect(RECT*, DWORD, BOOL) { return TRUE; } // GTK sizes exclude decorations.
inline BOOL GetClientRect(HWND hwnd, RECT* rect) {
  auto win = linux_window::lookup(hwnd);
  if (!win || !rect) return FALSE;
  int width = gtk_widget_get_allocated_width(win->area);
  int height = gtk_widget_get_allocated_height(win->area);
  if (!gtk_widget_get_mapped(hwnd)) gtk_window_get_size(GTK_WINDOW(hwnd), &width, &height);
  *rect = {0, 0, width, height};
  return TRUE;
}
inline BOOL PtInRect(const RECT* rect, POINT pt) {
  return pt.x >= rect->left && pt.y >= rect->top && pt.x < rect->right && pt.y < rect->bottom;
}
inline BOOL ClientToScreen(HWND hwnd, POINT* pt) {
  auto win = linux_window::lookup(hwnd);
  auto* window = win ? gtk_widget_get_window(win->area) : nullptr;
  if (!window) return FALSE;
  int x, y;
  gdk_window_get_origin(window, &x, &y);
  pt->x += x;
  pt->y += y;
  return TRUE;
}
inline BOOL ScreenToClient(HWND hwnd, POINT* pt) {
  POINT origin{};
  if (!ClientToScreen(hwnd, &origin)) return FALSE;
  pt->x -= origin.x;
  pt->y -= origin.y;
  return TRUE;
}
inline BOOL GetCursorPos(POINT* pt) {
  auto* seat = gdk_display_get_default_seat(gdk_display_get_default());
  auto* pointer = gdk_seat_get_pointer(seat);
  if (!pointer) return FALSE;
  int x, y;
  gdk_device_get_position(pointer, nullptr, &x, &y);
  *pt = {x, y};
  return TRUE;
}
inline void SetCursor(HCURSOR name) {
  auto win = linux_window::lookup(GetCapture() ? GetCapture() : linux_window::dispatching);
  auto* window = win ? gtk_widget_get_window(win->area) : nullptr;
  if (!window) return;
  auto* display = gdk_window_get_display(window);
  auto* cursor = name ? gdk_cursor_new_from_name(display, name)
                      : gdk_cursor_new_for_display(display, GDK_BLANK_CURSOR);
  gdk_window_set_cursor(window, cursor);
  if (cursor) g_object_unref(cursor);
}

inline LRESULT DefWindowProcW(HWND, UINT message, WPARAM, LPARAM) {
  if (message == WM_SETCURSOR) SetCursor(IDC_ARROW);
  return 0;
}
inline LRESULT SendMessageW(HWND hwnd, UINT message, WPARAM w, LPARAM l) {
  if (message == WM_SETTEXT) return SetWindowTextW(hwnd, reinterpret_cast<const wchar_t*>(l));
  auto win = linux_window::lookup(hwnd);
  return win ? linux_window::send(hwnd, win->proc, message, w, l) : 0;
}

inline BOOL InvalidateRect(HWND hwnd, const RECT*, BOOL) {
  auto win = linux_window::lookup(hwnd);
  if (!win) return FALSE;
  if (std::this_thread::get_id() == linux_window::uiThread) {
    gtk_widget_queue_draw(win->area);
  } else {
    // The module installer reports progress from a worker.
    using Weak = std::weak_ptr<linux_window::Window>;
    g_idle_add_full(G_PRIORITY_DEFAULT_IDLE, [](gpointer data) -> gboolean {
      if (auto win = static_cast<Weak*>(data)->lock()) gtk_widget_queue_draw(win->area);
      return G_SOURCE_REMOVE;
    }, new Weak(win), [](gpointer data) { delete static_cast<Weak*>(data); });
  }
  return TRUE;
}
inline void UpdateWindow(HWND hwnd) {
  auto win = linux_window::lookup(hwnd);
  if (!win || win->paint || !gtk_widget_get_mapped(win->area)) return;
  // Synchronous repaint for progress updates while loading on the UI thread.
  G_GNUC_BEGIN_IGNORE_DEPRECATIONS
  gdk_window_process_updates(gtk_widget_get_window(win->area), TRUE);
  G_GNUC_END_IGNORE_DEPRECATIONS
}

inline cairo_t* linuxPaintContext(HWND hwnd) {
  auto win = linux_window::lookup(hwnd);
  return win ? win->paint : nullptr;
}

inline bool linuxMakeCurrent(HWND hwnd) {
  auto win = linux_window::lookup(hwnd);
  if (!win) return false;
  if (!win->context) {
    gtk_widget_realize(hwnd);
    gtk_widget_realize(win->area);
    GError* error = nullptr;
    win->context = gdk_window_create_gl_context(gtk_widget_get_window(win->area), &error);
    if (win->context) {
      gdk_gl_context_set_use_es(win->context, FALSE);
      gdk_gl_context_set_required_version(win->context, 4, 3);
    }
    if (!win->context || !gdk_gl_context_realize(win->context, &error)) {
      if (error) g_warning("OpenGL: %s", error->message);
      g_clear_error(&error);
      g_clear_object(&win->context);
      return false;
    }
  }
  gdk_gl_context_make_current(win->context);
  linux_window::renderer = win->context;
  return gdk_gl_context_get_current() == win->context;
}

// Keep only the renderer-owned texture name. Expose events can reuse it even
// when the viewer's frame cache decides there's nothing new to render.
inline void linuxPresent(HWND hwnd, GLuint texture, int width, int height) {
  auto win = linux_window::lookup(hwnd);
  if (!win) return;
  win->texture = texture;
  win->width = width;
  win->height = height;
  if (!win->paint) gtk_widget_queue_draw(win->area);
}

namespace linux_window {

inline gboolean draw(HWND area, cairo_t* cr, gpointer data) {
  HWND hwnd = GTK_WIDGET(data);
  auto win = lookup(hwnd);
  if (!win) return FALSE;
  win->paint = cr;
  send(hwnd, win->proc, WM_PAINT, 0, 0);
  win->paint = nullptr;
  if (win->texture && win->context && linuxMakeCurrent(hwnd) && glIsTexture(win->texture)) {
    // GDK switches to its paint context. It already handles GL's bottom-left
    // origin. Texture coordinates are GTK logical pixels (buffer scale 1).
    GLint viewport[4];
    glGetIntegerv(GL_VIEWPORT, viewport);
    glFlush();
    // buffer_scale обязан совпадать с масштабом GdkWindow: GDK считает UV
    // как dest.width/ширина_текстуры и при «1» на HiDPI-окне (scale=2)
    // заворачивает текстуру дважды (REPEAT) — получалась сетка 2×2 из
    // одинаковых копий всего окна. Текстура кадра теперь в физических
    // пикселях, поэтому и buffer_scale = масштаб окна.
    gdk_cairo_draw_from_gl(cr, gtk_widget_get_window(area), win->texture, GL_TEXTURE,
                           linuxWindowScale(hwnd), 0, 0, win->width, win->height);
    gdk_gl_context_make_current(win->context);
    glViewport(viewport[0], viewport[1], viewport[2], viewport[3]);
  }
  return TRUE;
}

}  // namespace linux_window

inline unsigned linuxModifier(UINT key) {
  switch (key) {
    case VK_CONTROL: return GDK_CONTROL_MASK;
    case VK_SHIFT: return GDK_SHIFT_MASK;
    case VK_MENU: return GDK_MOD1_MASK;
    default: return 0;
  }
}
inline short GetKeyState(UINT key) {
  GdkModifierType state{};
  if (!gtk_get_current_event_state(&state))
    state = static_cast<GdkModifierType>(
        gdk_keymap_get_modifier_state(gdk_keymap_get_for_display(gdk_display_get_default())));
  return ((state | linux_window::simulatedModifiers) & linuxModifier(key)) ? -32768 : 0;
}
inline void keybd_event(BYTE key, BYTE, DWORD flags, WPARAM) {
  if (flags & KEYEVENTF_KEYUP) linux_window::simulatedModifiers &= ~linuxModifier(key);
  else linux_window::simulatedModifiers |= linuxModifier(key);
}

namespace linux_window {

inline UINT virtualKey(GdkEventKey* event) {
  switch (event->keyval) {
    case GDK_KEY_BackSpace: return VK_BACK;
    case GDK_KEY_Tab: case GDK_KEY_KP_Tab: case GDK_KEY_ISO_Left_Tab: return VK_TAB;
    case GDK_KEY_Return: case GDK_KEY_KP_Enter: return VK_RETURN;
    case GDK_KEY_Escape: return VK_ESCAPE;
    case GDK_KEY_Page_Up: case GDK_KEY_KP_Page_Up: return VK_PRIOR;
    case GDK_KEY_Page_Down: case GDK_KEY_KP_Page_Down: return VK_NEXT;
    case GDK_KEY_Home: case GDK_KEY_KP_Home: return VK_HOME;
    case GDK_KEY_End: case GDK_KEY_KP_End: return VK_END;
    case GDK_KEY_Left: case GDK_KEY_KP_Left: return VK_LEFT;
    case GDK_KEY_Right: case GDK_KEY_KP_Right: return VK_RIGHT;
    case GDK_KEY_Up: case GDK_KEY_KP_Up: return VK_UP;
    case GDK_KEY_Down: case GDK_KEY_KP_Down: return VK_DOWN;
    case GDK_KEY_Delete: case GDK_KEY_KP_Delete: return VK_DELETE;
    case GDK_KEY_Menu: return VK_APPS;
    case GDK_KEY_KP_Add: return VK_ADD;
    case GDK_KEY_KP_Subtract: return VK_SUBTRACT;
    case GDK_KEY_F2: return VK_F2;
    case GDK_KEY_F3: return VK_F3;
    case GDK_KEY_F4: return VK_F4;
    case GDK_KEY_F11: return VK_F11;
    case GDK_KEY_F12: return VK_F12;
  }
  if (event->keyval >= GDK_KEY_KP_0 && event->keyval <= GDK_KEY_KP_9)
    return '0' + event->keyval - GDK_KEY_KP_0;
  // Shortcuts use unshifted keys (e.g. Shift+4, Shift+[); text keeps the
  // actual Unicode keyval and layout, including Cyrillic input.
  GdkKeymapKey physical{event->hardware_keycode, 0, 0};
  guint key = gdk_keymap_lookup_key(gdk_keymap_get_for_display(gdk_display_get_default()), &physical);
  if (!key || key == GDK_KEY_VoidSymbol) key = event->keyval;
  key = gdk_keyval_to_upper(key);
  if ((key >= 'A' && key <= 'Z') || (key >= '0' && key <= '9')) return key;
  switch (key) {
    case '=': case '+': return VK_OEM_PLUS;
    case '-': case '_': return VK_OEM_MINUS;
    case ',': case '<': return VK_OEM_COMMA;
    case '.': case '>': return VK_OEM_PERIOD;
    case '[': case '{': return VK_OEM_4;
    case ']': case '}': return VK_OEM_6;
    case '\\': case '|': return VK_OEM_5;
    default: return 0;
  }
}

inline gboolean keyPress(HWND hwnd, GdkEventKey* event, gpointer) {
  if (event->state & GDK_MOD1_MASK) return FALSE;
  const UINT key = virtualKey(event);
  if (key) SendMessageW(hwnd, WM_KEYDOWN, key, 0);
  gunichar ch = gdk_keyval_to_unicode(event->keyval);
  if (event->keyval == GDK_KEY_ISO_Left_Tab) ch = '\t';
  if (ch && !(event->state & GDK_CONTROL_MASK) && IsWindow(hwnd))
    SendMessageW(hwnd, WM_CHAR, ch, 0);
  return key || ch;
}

inline WPARAM mouseKeys(guint state) {
  return ((state & GDK_BUTTON1_MASK) ? MK_LBUTTON : 0) |
         ((state & GDK_BUTTON2_MASK) ? MK_MBUTTON : 0) |
         ((state & GDK_BUTTON3_MASK) ? MK_RBUTTON : 0) |
         ((state & GDK_SHIFT_MASK) ? MK_SHIFT : 0) |
         ((state & GDK_CONTROL_MASK) ? MK_CONTROL : 0);
}

inline gboolean button(HWND area, GdkEventButton* event, gpointer data) {
  HWND hwnd = GTK_WIDGET(data);
  if (event->button < 1 || event->button > 3) return FALSE;
  const bool up = event->type == GDK_BUTTON_RELEASE;
  static constexpr UINT down[] = {WM_LBUTTONDOWN, WM_MBUTTONDOWN, WM_RBUTTONDOWN};
  static constexpr UINT mask[] = {MK_LBUTTON, MK_MBUTTON, MK_RBUTTON};
  const int i = event->button - 1;
  UINT msg = down[i] + (up ? 1 : 0);
  if (!up && event->type != GDK_BUTTON_PRESS) {
    if (event->type != GDK_2BUTTON_PRESS || i != 0 || !(lookup(hwnd)->style & CS_DBLCLKS))
      return TRUE;
    msg = WM_LBUTTONDBLCLK;
  }
  if (!up) gtk_widget_grab_focus(area);
  const WPARAM keys = up ? mouseKeys(event->state) & ~mask[i] : mouseKeys(event->state) | mask[i];
  SendMessageW(hwnd, msg, keys, MAKELPARAM(event->x, event->y));
  if (up && !(keys & (MK_LBUTTON | MK_MBUTTON | MK_RBUTTON)) && GetCapture() == hwnd)
    ReleaseCapture();
  return TRUE;
}

inline gboolean motion(HWND, GdkEventMotion* event, gpointer data) {
  HWND hwnd = GTK_WIDGET(data);
  if (!GetCapture()) SendMessageW(hwnd, WM_SETCURSOR, reinterpret_cast<WPARAM>(hwnd), HTCLIENT);
  SendMessageW(hwnd, WM_MOUSEMOVE, mouseKeys(event->state), MAKELPARAM(event->x, event->y));
  return TRUE;
}

inline gboolean scroll(HWND, GdkEventScroll* event, gpointer data) {
  HWND hwnd = GTK_WIDGET(data);
  auto win = lookup(hwnd);
  if (!win) return FALSE;
  POINT pt{static_cast<long>(event->x), static_cast<long>(event->y)};
  ClientToScreen(hwnd, &pt);
  int delta = 0;
  if (event->direction == GDK_SCROLL_SMOOTH) {
    // Forward smooth wheel/touchpad delta directly in WHEEL_DELTA units so
    // pet::wheelScrollSteps accumulates fractional notches without dropping on is_stop.
    delta = static_cast<int>(std::lround(-event->delta_y * WHEEL_DELTA));
    if (event->is_stop) win->scroll = 0;
  } else if (event->direction == GDK_SCROLL_UP) {
    delta = WHEEL_DELTA;
  } else if (event->direction == GDK_SCROLL_DOWN) {
    delta = -WHEEL_DELTA;
  } else {
    return FALSE;
  }
  if (delta != 0) {
    SendMessageW(hwnd, WM_MOUSEWHEEL, MAKEWPARAM(mouseKeys(event->state), delta),
                 MAKELPARAM(pt.x, pt.y));
  }
  return TRUE;
}

inline gboolean lostGrab(HWND, GdkEventGrabBroken* event, gpointer data) {
  if (!event->keyboard && GetCapture() == data) ReleaseCapture();
  return FALSE;
}

inline void resized(HWND, GtkAllocation* size, gpointer data) {
  SendMessageW(GTK_WIDGET(data), WM_SIZE, 0, MAKELPARAM(size->width, size->height));
}

}  // namespace linux_window

inline BOOL RegisterClassExW(const WNDCLASSEXW* cls) {
  if (!cls || !cls->lpszClassName || !cls->lpfnWndProc) return FALSE;
  linux_window::classes[cls->lpszClassName] = *cls;
  return TRUE;
}

inline HWND CreateWindowExW(DWORD, const wchar_t* name, const wchar_t* title, DWORD style,
                            int x, int y, int width, int height, HWND parent, void*, HINSTANCE, void*) {
  auto it = linux_window::classes.find(name);
  if (it == linux_window::classes.end()) return nullptr;
  HWND hwnd = gtk_window_new(GTK_WINDOW_TOPLEVEL);
  linuxTrackWindow(hwnd);
  auto win = linux_window::lookup(hwnd);
  win->proc = it->second.lpfnWndProc;
  win->style = it->second.style;
  SetWindowTextW(hwnd, title);
  gtk_window_set_default_size(GTK_WINDOW(hwnd), width, height);
  if (x != CW_USEDEFAULT && y != CW_USEDEFAULT) gtk_window_move(GTK_WINDOW(hwnd), x, y);
  if (parent) {
    gtk_window_set_transient_for(GTK_WINDOW(hwnd), GTK_WINDOW(parent));
    gtk_window_set_destroy_with_parent(GTK_WINDOW(hwnd), TRUE);
  }
  auto* area = win->area = gtk_drawing_area_new();
  gtk_widget_set_can_focus(area, TRUE);
  gtk_widget_add_events(area, GDK_POINTER_MOTION_MASK | GDK_BUTTON_PRESS_MASK |
                              GDK_BUTTON_RELEASE_MASK | GDK_SCROLL_MASK | GDK_SMOOTH_SCROLL_MASK);
  gtk_container_add(GTK_CONTAINER(hwnd), area);
  g_signal_connect(hwnd, "key-press-event", G_CALLBACK(linux_window::keyPress), nullptr);
  g_signal_connect(area, "button-press-event", G_CALLBACK(linux_window::button), hwnd);
  g_signal_connect(area, "button-release-event", G_CALLBACK(linux_window::button), hwnd);
  g_signal_connect(area, "grab-broken-event", G_CALLBACK(linux_window::lostGrab), hwnd);
  g_signal_connect(area, "motion-notify-event", G_CALLBACK(linux_window::motion), hwnd);
  g_signal_connect(area, "scroll-event", G_CALLBACK(linux_window::scroll), hwnd);
  g_signal_connect(area, "size-allocate", G_CALLBACK(linux_window::resized), hwnd);
  g_signal_connect(area, "draw", G_CALLBACK(linux_window::draw), hwnd);
  gtk_widget_show(area);
  if (style & WS_VISIBLE) ShowWindow(hwnd, SW_SHOW);
  return hwnd;
}

using HDROP = const std::vector<std::wstring>*;
inline UINT DragQueryFileW(HDROP drop, UINT index, wchar_t* out, UINT size) {
  if (index == 0xffffffffu) return drop->size();
  if (index >= drop->size()) return 0;
  const auto& path = (*drop)[index];
  if (!out || !size) return path.size();
  const auto count = std::min<std::size_t>(path.size(), size - 1);
  path.copy(out, count);
  out[count] = 0;
  return count;
}
inline void DragFinish(HDROP) {}  // Borrowed for the duration of WM_DROPFILES.
inline void DragAcceptFiles(HWND hwnd, BOOL accept) {
  if (!accept) {
    gtk_drag_dest_unset(hwnd);
    return;
  }
  gtk_drag_dest_set(hwnd, GTK_DEST_DEFAULT_ALL, nullptr, 0, GDK_ACTION_COPY);
  gtk_drag_dest_add_uri_targets(hwnd);
  g_signal_connect(hwnd, "drag-data-received", G_CALLBACK(+[](
      HWND hwnd, GdkDragContext*, gint, gint, GtkSelectionData* data, guint, guint, gpointer) {
    std::vector<std::wstring> paths;
    gchar** uris = gtk_selection_data_get_uris(data);
    for (gchar** uri = uris; uri && *uri; ++uri) {
      GFile* file = g_file_new_for_uri(*uri);
      if (char* path = g_file_get_path(file)) {
        paths.push_back(linuxWide(path));
        g_free(path);
      }
      g_object_unref(file);
    }
    g_strfreev(uris);
    if (!paths.empty()) SendMessageW(hwnd, WM_DROPFILES, reinterpret_cast<WPARAM>(&paths), 0);
  }), nullptr);
}

inline BOOL KillTimer(HWND hwnd, WPARAM id) {
  auto win = linux_window::lookup(hwnd);
  if (!win) return FALSE;
  auto it = win->timers.find(id);
  if (it == win->timers.end()) return FALSE;
  g_source_remove(it->second);
  win->timers.erase(it);
  return TRUE;
}
using TIMERPROC = void (CALLBACK *)(HWND, UINT, WPARAM, DWORD);
inline WPARAM SetTimer(HWND hwnd, WPARAM id, UINT ms, TIMERPROC callback) {
  auto win = linux_window::lookup(hwnd);
  if (!win) return 0;
  if (!id) {
    id = 1;
    while (win->timers.count(id)) ++id;
  }
  KillTimer(hwnd, id);
  struct Timer { HWND hwnd; WPARAM id; TIMERPROC callback; };
  win->timers[id] = g_timeout_add_full(G_PRIORITY_DEFAULT, std::max(1u, ms),
      [](gpointer data) -> gboolean {
        auto timer = *static_cast<Timer*>(data);
        if (timer.callback)
          timer.callback(timer.hwnd, WM_TIMER, timer.id, g_get_monotonic_time() / 1000);
        else SendMessageW(timer.hwnd, WM_TIMER, timer.id, 0);
        return G_SOURCE_CONTINUE;
      }, new Timer{hwnd, id, callback}, [](gpointer data) { delete static_cast<Timer*>(data); });
  return id;
}

struct MSG {
  HWND hwnd = nullptr;
  UINT message = 0;
  WPARAM wParam = 0;
  LPARAM lParam = 0;
  std::weak_ptr<linux_window::Window> target;
  std::size_t batch = 0;
};

namespace linux_window {
inline std::deque<MSG> posted;

inline void pumpGtk(bool wait) {
  // Bound the drain: continuously arriving motion events must not starve
  // rendering. GDK may leave its own paint context current after a frame.
  for (int i = 0; i < 64 && !quit; ++i) {
    if (!g_main_context_iteration(nullptr, wait && i == 0)) break;
    if (renderer) gdk_gl_context_make_current(renderer);
  }
}
}  // namespace linux_window

inline BOOL PostMessageW(HWND hwnd, UINT message, WPARAM w, LPARAM l) {
  {
    std::lock_guard<std::mutex> lock(linux_window::mutex);
    auto it = linux_window::windows.find(hwnd);
    if (it == linux_window::windows.end()) return FALSE;
    linux_window::posted.push_back({hwnd, message, w, l, it->second});
  }
  g_main_context_wakeup(nullptr);
  return TRUE;
}
inline void PostQuitMessage(int code) {
  linux_window::quit = true;
  linux_window::exitCode = code;
}
inline BOOL PeekMessageW(MSG* msg, HWND, UINT, UINT, UINT flags) {
  using namespace linux_window;
  // Drain a snapshot per loop: pumpLoadMessages re-posts PACS deliveries
  // while ingest is busy. Never redispatch those within the same drain.
  if (msg->batch == 1) {
    msg->batch = 0;
    return FALSE;
  }
  if (!msg->batch) pumpGtk(false);
  if (quit) {
    *msg = {nullptr, WM_QUIT, static_cast<WPARAM>(exitCode), 0, {}, 1};
    return TRUE;
  }
  std::lock_guard<std::mutex> lock(mutex);
  if (posted.empty()) {
    msg->batch = 0;
    return FALSE;
  }
  const std::size_t count = msg->batch ? msg->batch - 1 : posted.size();
  *msg = posted.front();
  if (flags & PM_REMOVE) {
    posted.pop_front();
    msg->batch = count;
  }
  return TRUE;
}
inline BOOL TranslateMessage(const MSG*) { return FALSE; } // keyPress already emits WM_CHAR.
inline LRESULT DispatchMessageW(const MSG* msg) {
  auto target = msg->target.lock();
  if (!target || target != linux_window::lookup(msg->hwnd)) return 0;
  return linux_window::send(msg->hwnd, target->proc, msg->message, msg->wParam, msg->lParam);
}
inline bool linuxPumpEvents(bool wait) {
  if (wait) {
    bool empty;
    {
      std::lock_guard<std::mutex> lock(linux_window::mutex);
      empty = linux_window::posted.empty();
    }
    if (empty) linux_window::pumpGtk(true);
  }
  MSG msg{};
  while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
    if (msg.message == WM_QUIT) break;
    DispatchMessageW(&msg);
  }
  return !linux_window::quit;
}
