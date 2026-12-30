#pragma once

#include "renderer_shaders.hpp"

// Included from the shared viewer. The GTK layer owns the desktop GL context;
// no default framebuffer is needed, even for --shot and --gputest.
namespace glrender {

bool check(const char* operation, std::string& error) {
  const GLenum code = glGetError();
  if (code == GL_NO_ERROR) return true;
  error = std::string(operation) + ": GL error " + std::to_string(code);
  return false;
}

GLuint program(const char* name, GLenum stage, const char* source, std::string& error) {
  const GLuint result = glCreateProgram();
  const auto attach = [&](GLenum type, const char* body) {
    const GLuint shader = glCreateShader(type);
    const char* parts[] = {"#version 430 core\n", type == GL_VERTEX_SHADER ? "" : colourSource, body};
    glShaderSource(shader, 3, parts, nullptr);
    glCompileShader(shader);
    GLint ok = 0;
    glGetShaderiv(shader, GL_COMPILE_STATUS, &ok);
    if (ok) {
      glAttachShader(result, shader);
    } else {
      char log[4096]{};
      glGetShaderInfoLog(shader, sizeof(log), nullptr, log);
      error = std::string(name) + ": " + log;
    }
    glDeleteShader(shader);
    return ok != 0;
  };
  if ((stage == GL_COMPUTE_SHADER || attach(GL_VERTEX_SHADER, vertexSource)) && attach(stage, source)) {
    glLinkProgram(result);
    GLint ok = 0;
    glGetProgramiv(result, GL_LINK_STATUS, &ok);
    if (ok) return result;
    char log[4096]{};
    glGetProgramInfoLog(result, sizeof(log), nullptr, log);
    error = std::string(name) + ": " + log;
  }
  glDeleteProgram(result);
  return 0;
}

void releaseTexture(GLuint& texture) {
  glDeleteTextures(1, &texture);
  texture = 0;
}

void bind(GLenum target, GLuint texture) {
  glActiveTexture(GL_TEXTURE0);
  glBindTexture(target, texture);
}

void initTexture(GLenum target, GLuint& texture) {
  releaseTexture(texture);
  glGenTextures(1, &texture);
  bind(target, texture);
  glTexParameteri(target, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
  glTexParameteri(target, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
  glTexParameteri(target, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
  glTexParameteri(target, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  if (target == GL_TEXTURE_3D) glTexParameteri(target, GL_TEXTURE_WRAP_R, GL_CLAMP_TO_EDGE);
}

bool allocate(GLuint& texture, int width, int height, GLenum format, std::string& error) {
  initTexture(GL_TEXTURE_2D, texture);
  glTexStorage2D(GL_TEXTURE_2D, 1, format, width, height);
  if (check("2D texture allocation", error)) return true;
  releaseTexture(texture);
  return false;
}

bool upload(GLuint texture, int width, int height, GLenum format, const void* pixels,
            std::string& error) {
  bind(GL_TEXTURE_2D, texture);
  glPixelStorei(GL_UNPACK_ALIGNMENT, 1); // RGB slices can have odd widths.
  glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
  glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, width, height, format,
                  format == GL_RED ? GL_FLOAT : GL_UNSIGNED_BYTE, pixels);
  glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
  (void)error;
  // Avoid glGetError() on the hot per-frame upload path: Mesa drains the GPU pipeline on every call.
  return true;
}

bool uploadVolume(GLuint& texture, int width, int height, int depth, const float* voxels,
                  std::string& error) {
  initTexture(GL_TEXTURE_3D, texture);
  glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
  glTexImage3D(GL_TEXTURE_3D, 0, GL_R32F, width, height, depth, 0, GL_RED, GL_FLOAT, voxels);
  if (check("3D volume upload", error)) return true;
  releaseTexture(texture);
  return false;
}

bool uploadCutMask(GLuint& texture, int width, int height, int depth, const std::uint8_t* mask,
                   std::string& error) {
  initTexture(GL_TEXTURE_3D, texture);
  glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
  glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
  glTexImage3D(GL_TEXTURE_3D, 0, GL_R8, width, height, depth, 0, GL_RED, GL_UNSIGNED_BYTE, mask);
  glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
  if (check("3D cut mask upload", error)) return true;
  releaseTexture(texture);
  return false;
}

struct Target {
  GLuint fbo = 0;
  GLuint texture = 0;
  int width = 0, height = 0;
  // GTK на HiDPI (масштаб 2) даёт логические координаты окна, а буфер окна
  // вдвое больше. Кадр рисуем в физических пикселях (width*scale), а
  // прямоугольники по-прежнему задаём в логических единицах.
  int scale = 1;

  void release() {
    glDeleteFramebuffers(1, &fbo);
    releaseTexture(texture);
    *this = {};
  }

  bool begin(int w, int h, std::string& error, int uiScale = 1) {
    if (w <= 0 || h <= 0) return false;
    const int wantedScale = uiScale > 0 ? uiScale : 1;
    if (w != width || h != height) {
      release();
      if (!allocate(texture, w, h, GL_RGBA8, error)) return false;
      glGenFramebuffers(1, &fbo);
      glBindFramebuffer(GL_FRAMEBUFFER, fbo);
      glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
      if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
        error = "OpenGL framebuffer incomplete";
        release();
        return false;
      }
      width = w;
      height = h;
    } else {
      glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    }
    scale = wantedScale;
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_BLEND);
    glDisable(GL_DITHER);
    glDisable(GL_FRAMEBUFFER_SRGB);
    glBindSampler(0, 0);
    return true;
  }
};

void copyFrame(GLuint src, GLuint dst, int width, int height) {
  glCopyImageSubData(src, GL_TEXTURE_2D, 0, 0, 0, 0, dst, GL_TEXTURE_2D, 0, 0, 0, 0,
                     width, height, 1);
}

struct State {
  GLuint vao = 0, paramsBuffer = 0;
  GLuint imageShader = 0, surfaceShader = 0, mprShader = 0, traceShader = 0, cinematicShader = 0, cinematicDenoiseShader = 0, lightVolumeShader = 0;
  GLuint volumeTexture = 0, cutMaskTexture = 0, sliceTexture = 0, colourTexture = 0;
  GLuint mprTexture = 0, traceTexture = 0, cinematicAccumTexture = 0, lightVolumeTexture = 0;
  int lightVolumeSize = 0;
  GLuint panelTexture = 0, overlayTexture = 0, frameTexture = 0;
  Target renderTarget;

  void release() {
    glUseProgram(0);
    for (GLuint p : {imageShader, surfaceShader, mprShader, traceShader, cinematicShader, cinematicDenoiseShader, lightVolumeShader}) {
      if (p) glDeleteProgram(p);
    }
    glDeleteVertexArrays(1, &vao);
    glDeleteBuffers(1, &paramsBuffer);
    GLuint textures[] = {volumeTexture, cutMaskTexture, sliceTexture, colourTexture, mprTexture,
                         traceTexture, cinematicAccumTexture, lightVolumeTexture, panelTexture, overlayTexture, frameTexture};
    glDeleteTextures(sizeof(textures) / sizeof(GLuint), textures);
    renderTarget.release();
    *this = {};
  }

  bool init(std::string& error) {
    if (!epoxy_is_desktop_gl() || epoxy_gl_version() < 43) {
      error = "Desktop OpenGL 4.3 or higher required";
      return false;
    }
    glGenVertexArrays(1, &vao);
    glGenBuffers(1, &paramsBuffer);
    if (!check("OpenGL initialization", error) ||
        !(imageShader = program("image", GL_FRAGMENT_SHADER, imageSource, error)) ||
        !(surfaceShader = program("surface", GL_FRAGMENT_SHADER, surfaceSource, error)) ||
        !(mprShader = program("MPR", GL_COMPUTE_SHADER, mprSource, error)) ||
        !(traceShader = program("trace", GL_COMPUTE_SHADER, traceSource, error))) {
      release();
      return false;
    }
    std::string cinErr;
    cinematicShader = program("cinematic", GL_COMPUTE_SHADER, cinematicSource, cinErr);
    std::string denErr;
    cinematicDenoiseShader = program("cinematicDenoise", GL_COMPUTE_SHADER, cinematicDenoiseSource, denErr);
    std::string lvErr;
    lightVolumeShader = program("lightVolume", GL_COMPUTE_SHADER, lightVolumeSource, lvErr);
    return true;
  }

  template <typename Params>
  void setParams(const Params& params) const {
    glBindBuffer(GL_UNIFORM_BUFFER, paramsBuffer);
    glBufferData(GL_UNIFORM_BUFFER, sizeof(params), &params, GL_STREAM_DRAW);
    glBindBufferBase(GL_UNIFORM_BUFFER, 0, paramsBuffer);
  }

  template <typename Params>
  bool dispatch(GLuint shader, const Params& params, GLuint target, GLenum format,
                int width, int height, std::string& error) const {
    glUseProgram(shader);
    setParams(params);
    bind(GL_TEXTURE_3D, volumeTexture);
    if (cutMaskTexture) {
      glActiveTexture(GL_TEXTURE1);
      glBindTexture(GL_TEXTURE_3D, cutMaskTexture);
      glActiveTexture(GL_TEXTURE0);
    }
    glBindImageTexture(0, target, 0, GL_FALSE, 0, GL_WRITE_ONLY, format);
    glDispatchCompute((width + 7) / 8, (height + 7) / 8, 1);
    glMemoryBarrier(GL_TEXTURE_FETCH_BARRIER_BIT | GL_TEXTURE_UPDATE_BARRIER_BIT |
                    GL_SHADER_IMAGE_ACCESS_BARRIER_BIT);
    return check("compute dispatch", error);
  }

  template <typename Params>
  bool dispatchCinematic(GLuint shader, const Params& params, GLuint outputTex, GLuint accumTex,
                         int width, int height, std::string& error) const {
    glUseProgram(shader);
    setParams(params);
    bind(GL_TEXTURE_3D, volumeTexture);
    if (cutMaskTexture) {
      glActiveTexture(GL_TEXTURE1);
      glBindTexture(GL_TEXTURE_3D, cutMaskTexture);
      glActiveTexture(GL_TEXTURE0);
    }
    glActiveTexture(GL_TEXTURE2);
    glBindTexture(GL_TEXTURE_3D, lightVolumeTexture);
    glActiveTexture(GL_TEXTURE0);
    glBindImageTexture(0, outputTex, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA32F);
    glBindImageTexture(1, accumTex, 0, GL_FALSE, 0, GL_READ_WRITE, GL_RGBA32F);
    glDispatchCompute((width + 7) / 8, (height + 7) / 8, 1);
    glMemoryBarrier(GL_TEXTURE_FETCH_BARRIER_BIT | GL_TEXTURE_UPDATE_BARRIER_BIT |
                    GL_SHADER_IMAGE_ACCESS_BARRIER_BIT);
    return check("cinematic dispatch", error);
  }

  // Allocates the RGBA8 3D light volume (N x N x N) used by interactive Cinematic.
  bool ensureLightVolume(int n, std::string& error) {
    if (lightVolumeTexture && lightVolumeSize == n) return true;
    releaseTexture(lightVolumeTexture);
    lightVolumeSize = 0;
    initTexture(GL_TEXTURE_3D, lightVolumeTexture);
    glTexImage3D(GL_TEXTURE_3D, 0, GL_RGBA8, n, n, n, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    if (!check("3D light volume allocation", error)) {
      releaseTexture(lightVolumeTexture);
      return false;
    }
    lightVolumeSize = n;
    return true;
  }

  template <typename Params>
  bool dispatchLightVolume(const Params& params, int n, bool cutMaskBound, std::string& error) const {
    if (!lightVolumeShader || !lightVolumeTexture) {
      error = "cinematic light volume shader is not available";
      return false;
    }
    glUseProgram(lightVolumeShader);
    setParams(params);
    bind(GL_TEXTURE_3D, volumeTexture);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_3D, cutMaskBound ? cutMaskTexture : 0);
    glActiveTexture(GL_TEXTURE0);
    glBindImageTexture(0, lightVolumeTexture, 0, GL_TRUE, 0, GL_WRITE_ONLY, GL_RGBA8);
    glDispatchCompute((n + 3) / 4, (n + 3) / 4, (n + 3) / 4);
    glMemoryBarrier(GL_TEXTURE_FETCH_BARRIER_BIT | GL_SHADER_IMAGE_ACCESS_BARRIER_BIT);
    glBindImageTexture(0, 0, 0, GL_TRUE, 0, GL_WRITE_ONLY, GL_RGBA8);
    return check("light volume dispatch", error);
  }

  template <typename Params>
  bool dispatchCinematicDenoise(GLuint shader, const Params& params, GLuint outputTex,
                                GLuint accumTex, int width, int height, std::string& error) const {
    if (!shader) return true;
    glUseProgram(shader);
    setParams(params);
    glBindImageTexture(0, outputTex, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA32F);
    glBindImageTexture(1, accumTex, 0, GL_FALSE, 0, GL_READ_ONLY, GL_RGBA32F);
    glDispatchCompute((width + 7) / 8, (height + 7) / 8, 1);
    glMemoryBarrier(GL_TEXTURE_FETCH_BARRIER_BIT | GL_TEXTURE_UPDATE_BARRIER_BIT |
                    GL_SHADER_IMAGE_ACCESS_BARRIER_BIT);
    return check("cinematic denoise dispatch", error);
  }

  void draw(GLuint shader, GLuint texture, int mode, int x, int y, int w, int h) const {
    const int s = renderTarget.scale > 0 ? renderTarget.scale : 1;
    glViewport(x * s, renderTarget.height - (y + h) * s, w * s, h * s);
    glUseProgram(shader);
    glUniform1i(0, mode);
    bind(GL_TEXTURE_2D, texture);
    glBindVertexArray(vao);
    glDrawArrays(GL_TRIANGLES, 0, 3);
  }

  void drawOverlaySurface(int w, int h) const {
    glEnable(GL_BLEND);
    glBlendEquation(GL_FUNC_ADD);
    glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    draw(surfaceShader, overlayTexture, 1, 0, 0, w, h);
    glDisable(GL_BLEND);
  }
};

template <typename Pixel>
bool read(GLuint texture, int& width, int& height, GLenum format, GLenum type,
          std::vector<Pixel>& pixels, std::string& error) {
  if (!texture) return false;
  bind(GL_TEXTURE_2D, texture);
  glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_WIDTH, &width);
  glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_HEIGHT, &height);
  if (width <= 0 || height <= 0) return false;
  pixels.resize(static_cast<std::size_t>(width) * height * (format == GL_RED ? 1 : 4));
  glPixelStorei(GL_PACK_ALIGNMENT, 4);
  glPixelStorei(GL_PACK_ROW_LENGTH, 0);
  glGetTexImage(GL_TEXTURE_2D, 0, format, type, pixels.data());
  return check("texture readback", error);
}

}  // namespace glrender
