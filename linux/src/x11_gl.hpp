// Минимальные объявления X11 и OpenGL.
//
// Полные заголовки тянут за собой десятки файлов и требуют dev-пакетов, а
// вьюеру нужны два десятка функций. Объявляем их сами: тогда сборка не зависит
// от libx11-dev/libgl-dev, а линковка идёт с существующими libX11.so.6 и
// libGL.so.1.

#pragma once

#include <cstddef>

extern "C" {

struct _XDisplay;
typedef struct _XDisplay Display;
typedef unsigned long Window;
typedef unsigned long VisualID;
typedef unsigned long XID;
typedef XID Colormap;
typedef XID Drawable;
typedef struct _XVisual* Visual;

typedef struct {
  Visual* visual;
  VisualID visualid;
  int screen;
  int depth;
  int c_class;
  unsigned long red_mask;
  unsigned long green_mask;
  unsigned long blue_mask;
  int colormap_size;
  int bits_per_rgb;
} XVisualInfo;

typedef struct {
  int type;
  unsigned long serial;
  int send_event;
  Display* display;
  Window window;
  Window root;
  Window subwindow;
  unsigned long time;
  int x;
  int y;
  int x_root;
  int y_root;
  unsigned int state;
  unsigned int button;
  int same_screen;
} XButtonEvent;

typedef struct {
  int type;
  unsigned long serial;
  int send_event;
  Display* display;
  Window window;
  Window root;
  Window subwindow;
  unsigned long time;
  int x;
  int y;
  int x_root;
  int y_root;
  unsigned int state;
  unsigned int keycode;
  int same_screen;
} XKeyEvent;

typedef struct {
  int type;
  unsigned long serial;
  int send_event;
  Display* display;
  Window window;
  int width;
  int height;
} XConfigureEvent;

typedef union _XEvent {
  int type;
  XButtonEvent button;
  XKeyEvent key;
  XConfigureEvent configure;
  long padding[24];
} XEvent;

typedef struct {
  unsigned long background_pixmap;
  unsigned long background_pixel;
  unsigned long border_pixmap;
  unsigned long border_pixel;
  int bit_gravity;
  int win_gravity;
  int backing_store;
  unsigned long backing_planes;
  unsigned long backing_pixel;
  int save_under;
  long event_mask;
  long do_not_propagate_mask;
  int override_redirect;
  Colormap colormap;
  unsigned long cursor;
} XSetWindowAttributes;

Display* XOpenDisplay(const char* name);
int XDefaultScreen(Display* display);
Window XRootWindow(Display* display, int screen);
Window XCreateSimpleWindow(Display* display, Window parent, int x, int y, unsigned int width,
                           unsigned int height, unsigned int border_width, unsigned long border,
                           unsigned long background);
void XStoreName(Display* display, Window window, const char* name);
void XSelectInput(Display* display, Window window, long event_mask);
int XMapWindow(Display* display, Window window);
int XNextEvent(Display* display, XEvent* event);
int XPending(Display* display);
int XLookupKeysym(XKeyEvent* event, int index);
int XFlush(Display* display);
int XDestroyWindow(Display* display, Window window);
int XCloseDisplay(Display* display);
int XGetGeometry(Display* display, Drawable drawable, Window* root, int* x, int* y,
                 unsigned int* width, unsigned int* height, unsigned int* border_width,
                 unsigned int* depth);
Colormap XCreateColormap(Display* display, Window window, Visual* visual, int alloc);
Window XCreateWindow(Display* display, Window parent, int x, int y, unsigned int width,
                     unsigned int height, unsigned int border_width, int depth, unsigned int klass,
                     Visual* visual, unsigned long valuemask, XSetWindowAttributes* attributes);

// Константы, которые нам нужны.
enum {
  KeyPress = 2,
  KeyRelease = 3,
  ButtonPress = 4,
  ButtonRelease = 5,
  Expose = 12,
  ConfigureNotify = 22,
  ClientMessage = 33,
  KeyPressMask = 1L << 0,
  KeyReleaseMask = 1L << 1,
  ButtonPressMask = 1L << 2,
  ButtonReleaseMask = 1L << 3,
  ExposureMask = 1L << 15,
  StructureNotifyMask = 1L << 17,
  CWBackPixel = 1L << 1,
  CWColormap = 1L << 13,
  CWEventMask = 1L << 11,
  AllocNone = 0,
};

// GLX
typedef struct __GLXcontextRec* GLXContext;
typedef XID GLXDrawable;

XVisualInfo* glXChooseVisual(Display* display, int screen, int* attributes);
GLXContext glXCreateContext(Display* display, XVisualInfo* visual, GLXContext share,
                            int direct);
int glXMakeCurrent(Display* display, GLXDrawable drawable, GLXContext context);
void glXSwapBuffers(Display* display, GLXDrawable drawable);
void glXDestroyContext(Display* display, GLXContext context);

// OpenGL 1.x/2.x: только то, что нужно для показа среза.
void glClearColor(float r, float g, float b, float a);
void glClear(unsigned int mask);
void glViewport(int x, int y, int width, int height);
void glMatrixMode(unsigned int mode);
void glLoadIdentity(void);
void glOrtho(double left, double right, double bottom, double top, double near, double far);
void glEnable(unsigned int cap);
void glDisable(unsigned int cap);
void glGenTextures(int count, unsigned int* textures);
void glBindTexture(unsigned int target, unsigned int texture);
void glDeleteTextures(int count, const unsigned int* textures);
void glTexParameteri(unsigned int target, unsigned int name, int value);
void glTexImage2D(unsigned int target, int level, int internalFormat, int width, int height,
                  int border, unsigned int format, unsigned int type, const void* data);
void glPixelStorei(unsigned int name, int value);
void glBegin(unsigned int mode);
void glEnd(void);
void glTexCoord2f(float u, float v);
void glVertex2f(float x, float y);

enum {
  GL_COLOR_BUFFER_BIT = 0x00004000,
  GL_DEPTH_BUFFER_BIT = 0x00000100,
  GL_PROJECTION = 0x1701,
  GL_MODELVIEW = 0x1700,
  GL_TEXTURE_2D = 0x0DE1,
  GL_TEXTURE0 = 0x84C0,
  GL_TEXTURE_MIN_FILTER = 0x2801,
  GL_TEXTURE_MAG_FILTER = 0x2800,
  GL_TEXTURE_WRAP_S = 0x2802,
  GL_TEXTURE_WRAP_T = 0x2803,
  GL_LINEAR = 0x2601,
  GL_CLAMP = 0x2900,
  GL_CLAMP_TO_EDGE = 0x812F,
  GL_LUMINANCE = 0x1909,
  GL_LUMINANCE8 = 0x8040,
  GL_RGB = 0x1907,
  GL_RGB8 = 0x8051,
  GL_UNSIGNED_BYTE = 0x1401,
  GL_QUADS = 0x0007,
  GL_UNPACK_ALIGNMENT = 0x0CF5,
  GL_BLEND = 0x0BE2,
  GL_DITHER = 0x0BD0,
};

}  // extern "C"
