// OpenGL 4.3+ Core Profile & GLX loader for native Linux pet-viewer.
// Uses standard <X11/Xlib.h>, <GL/gl.h>, <GL/glx.h>, <GL/glext.h> plus
// glXGetProcAddressARB so zero third-party loader libraries (GLEW/GLAD/GLFW) are needed.

#pragma once

#include <X11/Xatom.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/cursorfont.h>
#include <X11/keysym.h>

#include <GL/gl.h>
#include <GL/glext.h>
#include <GL/glx.h>

#include <cstdio>
#include <cstring>
#include <string>

namespace pvgl {

// GLX_ARB_create_context constants (in case glxext.h is older).
#ifndef GLX_CONTEXT_MAJOR_VERSION_ARB
#define GLX_CONTEXT_MAJOR_VERSION_ARB 0x2091
#define GLX_CONTEXT_MINOR_VERSION_ARB 0x2092
#define GLX_CONTEXT_PROFILE_MASK_ARB 0x9126
#define GLX_CONTEXT_CORE_PROFILE_BIT_ARB 0x00000001
#endif

using PFN_glXCreateContextAttribsARB = GLXContext (*)(Display*, GLXFBConfig, GLXContext, Bool,
                                                      const int*);
using PFN_glXSwapIntervalEXT = void (*)(Display*, GLXDrawable, int);

struct GlProcs {
  PFNGLCREATESHADERPROC CreateShader = nullptr;
  PFNGLSHADERSOURCEPROC ShaderSource = nullptr;
  PFNGLCOMPILESHADERPROC CompileShader = nullptr;
  PFNGLGETSHADERIVPROC GetShaderiv = nullptr;
  PFNGLGETSHADERINFOLOGPROC GetShaderInfoLog = nullptr;
  PFNGLDELETESHADERPROC DeleteShader = nullptr;
  PFNGLCREATEPROGRAMPROC CreateProgram = nullptr;
  PFNGLATTACHSHADERPROC AttachShader = nullptr;
  PFNGLLINKPROGRAMPROC LinkProgram = nullptr;
  PFNGLGETPROGRAMIVPROC GetProgramiv = nullptr;
  PFNGLGETPROGRAMINFOLOGPROC GetProgramInfoLog = nullptr;
  PFNGLDELETEPROGRAMPROC DeleteProgram = nullptr;
  PFNGLUSEPROGRAMPROC UseProgram = nullptr;
  PFNGLGETUNIFORMLOCATIONPROC GetUniformLocation = nullptr;
  PFNGLUNIFORM1IPROC Uniform1i = nullptr;
  PFNGLUNIFORM1FPROC Uniform1f = nullptr;
  PFNGLUNIFORM2FPROC Uniform2f = nullptr;
  PFNGLUNIFORM4FPROC Uniform4f = nullptr;
  PFNGLUNIFORM4FVPROC Uniform4fv = nullptr;
  PFNGLUNIFORMMATRIX4FVPROC UniformMatrix4fv = nullptr;

  PFNGLDISPATCHCOMPUTEPROC DispatchCompute = nullptr;
  PFNGLMEMORYBARRIERPROC MemoryBarrier = nullptr;
  PFNGLBINDIMAGETEXTUREPROC BindImageTexture = nullptr;

  PFNGLACTIVETEXTUREPROC ActiveTexture = nullptr;
  PFNGLTEXIMAGE3DPROC TexImage3D = nullptr;
  PFNGLTEXSUBIMAGE3DPROC TexSubImage3D = nullptr;
  PFNGLTEXSTORAGE2DPROC TexStorage2D = nullptr;

  PFNGLGENVERTEXARRAYSPROC GenVertexArrays = nullptr;
  PFNGLBINDVERTEXARRAYPROC BindVertexArray = nullptr;
  PFNGLDELETEVERTEXARRAYSPROC DeleteVertexArrays = nullptr;
  PFNGLGENBUFFERSPROC GenBuffers = nullptr;
  PFNGLBINDBUFFERPROC BindBuffer = nullptr;
  PFNGLBUFFERDATAPROC BufferData = nullptr;
  PFNGLBUFFERSUBDATAPROC BufferSubData = nullptr;
  PFNGLDELETEBUFFERSPROC DeleteBuffers = nullptr;
  PFNGLBINDBUFFERBASEPROC BindBufferBase = nullptr;
  PFNGLENABLEVERTEXATTRIBARRAYPROC EnableVertexAttribArray = nullptr;
  PFNGLVERTEXATTRIBPOINTERPROC VertexAttribPointer = nullptr;

  PFNGLGENFRAMEBUFFERSPROC GenFramebuffers = nullptr;
  PFNGLBINDFRAMEBUFFERPROC BindFramebuffer = nullptr;
  PFNGLDELETEFRAMEBUFFERSPROC DeleteFramebuffers = nullptr;
  PFNGLFRAMEBUFFERTEXTURE2DPROC FramebufferTexture2D = nullptr;
  PFNGLCHECKFRAMEBUFFERSTATUSPROC CheckFramebufferStatus = nullptr;

  bool load(std::string& error) {
    auto get = [](const char* name) -> void* {
      return reinterpret_cast<void*>(
          glXGetProcAddressARB(reinterpret_cast<const GLubyte*>(name)));
    };
#define PV_LOAD_GL(fn)                                                \
  fn = reinterpret_cast<decltype(fn)>(get("gl" #fn));                 \
  if (!fn) {                                                          \
    error = std::string("Missing OpenGL 4.3+ function: gl") + #fn;    \
    return false;                                                     \
  }
    PV_LOAD_GL(CreateShader);
    PV_LOAD_GL(ShaderSource);
    PV_LOAD_GL(CompileShader);
    PV_LOAD_GL(GetShaderiv);
    PV_LOAD_GL(GetShaderInfoLog);
    PV_LOAD_GL(DeleteShader);
    PV_LOAD_GL(CreateProgram);
    PV_LOAD_GL(AttachShader);
    PV_LOAD_GL(LinkProgram);
    PV_LOAD_GL(GetProgramiv);
    PV_LOAD_GL(GetProgramInfoLog);
    PV_LOAD_GL(DeleteProgram);
    PV_LOAD_GL(UseProgram);
    PV_LOAD_GL(GetUniformLocation);
    PV_LOAD_GL(Uniform1i);
    PV_LOAD_GL(Uniform1f);
    PV_LOAD_GL(Uniform2f);
    PV_LOAD_GL(Uniform4f);
    PV_LOAD_GL(Uniform4fv);
    PV_LOAD_GL(UniformMatrix4fv);

    PV_LOAD_GL(DispatchCompute);
    PV_LOAD_GL(MemoryBarrier);
    PV_LOAD_GL(BindImageTexture);

    PV_LOAD_GL(ActiveTexture);
    PV_LOAD_GL(TexImage3D);
    PV_LOAD_GL(TexSubImage3D);
    PV_LOAD_GL(TexStorage2D);

    PV_LOAD_GL(GenVertexArrays);
    PV_LOAD_GL(BindVertexArray);
    PV_LOAD_GL(DeleteVertexArrays);
    PV_LOAD_GL(GenBuffers);
    PV_LOAD_GL(BindBuffer);
    PV_LOAD_GL(BufferData);
    PV_LOAD_GL(BufferSubData);
    PV_LOAD_GL(DeleteBuffers);
    PV_LOAD_GL(BindBufferBase);
    PV_LOAD_GL(EnableVertexAttribArray);
    PV_LOAD_GL(VertexAttribPointer);

    PV_LOAD_GL(GenFramebuffers);
    PV_LOAD_GL(BindFramebuffer);
    PV_LOAD_GL(DeleteFramebuffers);
    PV_LOAD_GL(FramebufferTexture2D);
    PV_LOAD_GL(CheckFramebufferStatus);
#undef PV_LOAD_GL
    return true;
  }
};

struct GlContext {
  Display* display = nullptr;
  int screen = 0;
  Window window = 0;
  Colormap colormap = 0;
  GLXPbuffer pbuffer = 0;
  GLXContext ctx = nullptr;
  Atom wmDeleteWindow = 0;
  Atom xdndAware = 0;
  Atom xdndEnter = 0;
  Atom xdndPosition = 0;
  Atom xdndStatus = 0;
  Atom xdndDrop = 0;
  Atom xdndSelection = 0;
  Atom xdndFinished = 0;
  Atom uriListAtom = 0;
  bool offscreen = false;
  int width = 1280;
  int height = 800;

  std::string vendor;
  std::string renderer;
  std::string version;
  std::string glslVersion;

  GlProcs gl;

  bool init(int w, int h, const char* title, bool headless, std::string& error) {
    offscreen = headless;
    width = w;
    height = h;
    display = XOpenDisplay(nullptr);
    if (!display) {
      error = "XOpenDisplay failed (is DISPLAY set?)";
      return false;
    }
    screen = DefaultScreen(display);

    static int fbAttribs[] = {
        GLX_X_RENDERABLE, True,
        GLX_DRAWABLE_TYPE, GLX_WINDOW_BIT | GLX_PBUFFER_BIT,
        GLX_RENDER_TYPE, GLX_RGBA_BIT,
        GLX_X_VISUAL_TYPE, GLX_TRUE_COLOR,
        GLX_RED_SIZE, 8,
        GLX_GREEN_SIZE, 8,
        GLX_BLUE_SIZE, 8,
        GLX_ALPHA_SIZE, 8,
        GLX_DEPTH_SIZE, 24,
        GLX_DOUBLEBUFFER, True,
        None,
    };
    int fbCount = 0;
    GLXFBConfig* fbc = glXChooseFBConfig(display, screen, fbAttribs, &fbCount);
    if (!fbc || fbCount == 0) {
      error = "glXChooseFBConfig returned no suitable OpenGL configs";
      return false;
    }
    GLXFBConfig chosen = fbc[0];

    auto createCtxAttribs = reinterpret_cast<PFN_glXCreateContextAttribsARB>(
        glXGetProcAddressARB(reinterpret_cast<const GLubyte*>("glXCreateContextAttribsARB")));
    if (!createCtxAttribs) {
      XFree(fbc);
      error = "glXCreateContextAttribsARB not available (OpenGL 4.3+ required)";
      return false;
    }

    int ctxAttribs[] = {
        GLX_CONTEXT_MAJOR_VERSION_ARB, 4,
        GLX_CONTEXT_MINOR_VERSION_ARB, 3,
        GLX_CONTEXT_PROFILE_MASK_ARB, GLX_CONTEXT_CORE_PROFILE_BIT_ARB,
        None,
    };
    ctx = createCtxAttribs(display, chosen, nullptr, True, ctxAttribs);
    if (!ctx) {
      XFree(fbc);
      error = "Failed to create OpenGL 4.3+ Core Profile context";
      return false;
    }

    if (headless) {
      int pbAttribs[] = {GLX_PBUFFER_WIDTH, w, GLX_PBUFFER_HEIGHT, h, None};
      pbuffer = glXCreatePbuffer(display, chosen, pbAttribs);
      XFree(fbc);
      if (!pbuffer) {
        error = "glXCreatePbuffer failed";
        return false;
      }
      if (!glXMakeCurrent(display, pbuffer, ctx)) {
        error = "glXMakeCurrent(pbuffer) failed";
        return false;
      }
    } else {
      XVisualInfo* vi = glXGetVisualFromFBConfig(display, chosen);
      XFree(fbc);
      if (!vi) {
        error = "glXGetVisualFromFBConfig failed";
        return false;
      }
      Window root = RootWindow(display, vi->screen);
      colormap = XCreateColormap(display, root, vi->visual, AllocNone);
      XSetWindowAttributes swa{};
      swa.colormap = colormap;
      swa.background_pixel = 0x101318;
      swa.border_pixel = 0;
      swa.event_mask = ExposureMask | StructureNotifyMask | KeyPressMask | KeyReleaseMask |
                       ButtonPressMask | ButtonReleaseMask | PointerMotionMask |
                       LeaveWindowMask | FocusChangeMask;
      window = XCreateWindow(display, root, 0, 0, static_cast<unsigned int>(w),
                             static_cast<unsigned int>(h), 0, vi->depth, InputOutput, vi->visual,
                             CWColormap | CWBackPixel | CWBorderPixel | CWEventMask, &swa);
      XFree(vi);
      if (!window) {
        error = "XCreateWindow failed";
        return false;
      }

      applyWindowTitle(title);
      wmDeleteWindow = XInternAtom(display, "WM_DELETE_WINDOW", False);
      XSetWMProtocols(display, window, &wmDeleteWindow, 1);

      // Enable Xdnd drag-and-drop so the user can drop DICOM folders/ZIPs onto the window.
      xdndAware = XInternAtom(display, "XdndAware", False);
      xdndEnter = XInternAtom(display, "XdndEnter", False);
      xdndPosition = XInternAtom(display, "XdndPosition", False);
      xdndStatus = XInternAtom(display, "XdndStatus", False);
      xdndDrop = XInternAtom(display, "XdndDrop", False);
      xdndSelection = XInternAtom(display, "XdndSelection", False);
      xdndFinished = XInternAtom(display, "XdndFinished", False);
      uriListAtom = XInternAtom(display, "text/uri-list", False);
      Atom xdndVer = 5;
      XChangeProperty(display, window, xdndAware, XA_ATOM, 32, PropModeReplace,
                      reinterpret_cast<unsigned char*>(&xdndVer), 1);

      XMapWindow(display, window);
      XFlush(display);

      if (!glXMakeCurrent(display, window, ctx)) {
        error = "glXMakeCurrent(window) failed";
        return false;
      }

      auto swapInterval = reinterpret_cast<PFN_glXSwapIntervalEXT>(
          glXGetProcAddressARB(reinterpret_cast<const GLubyte*>("glXSwapIntervalEXT")));
      if (swapInterval) swapInterval(display, window, 1);
    }

    const char* s = nullptr;
    if ((s = reinterpret_cast<const char*>(glGetString(GL_VENDOR)))) vendor = s;
    if ((s = reinterpret_cast<const char*>(glGetString(GL_RENDERER)))) renderer = s;
    if ((s = reinterpret_cast<const char*>(glGetString(GL_VERSION)))) version = s;
    if ((s = reinterpret_cast<const char*>(glGetString(GL_SHADING_LANGUAGE_VERSION))))
      glslVersion = s;

    return gl.load(error);
  }

  void swapBuffers() {
    if (!offscreen && display && window) glXSwapBuffers(display, window);
  }

  // WM_NAME / WM_ICON_NAME are Latin-1 (ICCСM STRING); UTF-8 multi-byte characters such as
  // an em dash show up as mojibake ("â€""). _NET_WM_NAME / _NET_WM_ICON_NAME carry UTF-8.
  void applyWindowTitle(const std::string& title) {
    std::string latin1;
    for (std::size_t i = 0; i < title.size();) {
      const unsigned char c = static_cast<unsigned char>(title[i]);
      if (c < 0x80) {
        latin1.push_back(static_cast<char>(c));
        ++i;
      } else if (title.compare(i, 3, "â") == 0 || title.compare(i, 3, "â") == 0) {
        latin1.push_back('-');  // em/en dash -> ASCII hyphen
        i += 3;
      } else {
        latin1.push_back('?');
        i += (c >= 0xF0) ? 4 : (c >= 0xE0) ? 3 : (c >= 0xC0) ? 2 : 1;
      }
    }
    XStoreName(display, window, latin1.c_str());
    XSetIconName(display, window, latin1.c_str());
    const Atom utf8 = XInternAtom(display, "UTF8_STRING", False);
    const Atom netName = XInternAtom(display, "_NET_WM_NAME", False);
    const Atom netIcon = XInternAtom(display, "_NET_WM_ICON_NAME", False);
    XChangeProperty(display, window, netName, utf8, 8, PropModeReplace,
                    reinterpret_cast<const unsigned char*>(title.data()),
                    static_cast<int>(title.size()));
    XChangeProperty(display, window, netIcon, utf8, 8, PropModeReplace,
                    reinterpret_cast<const unsigned char*>(title.data()),
                    static_cast<int>(title.size()));
  }

  void setTitle(const std::string& title) {
    if (!offscreen && display && window) {
      applyWindowTitle(title);
    }
  }

  void destroy() {
    if (display) {
      glXMakeCurrent(display, None, nullptr);
      if (ctx) glXDestroyContext(display, ctx);
      if (pbuffer) glXDestroyPbuffer(display, pbuffer);
      if (window) XDestroyWindow(display, window);
      if (colormap) XFreeColormap(display, colormap);
      XCloseDisplay(display);
    }
    display = nullptr;
    ctx = nullptr;
    pbuffer = 0;
    window = 0;
    colormap = 0;
  }
};

}  // namespace pvgl
