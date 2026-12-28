#pragma once

#include <array>
#include <cstdint>
#include <vector>

namespace mpr3d {

// Use the MPR window's own GDK context on the UI thread. Only sampling runs
// here; both paths use the same CPU window LUT and PET coverage/blending.
struct ObliqueSampler {
  using Step = std::array<float, 3>;
  GLuint program = 0, texture = 0, output = 0;
  bool disabled = false;
  std::vector<float> values;

  struct RestoreContext {
    GdkGLContext* previous = gdk_gl_context_get_current();
    ~RestoreContext() {
      if (previous) gdk_gl_context_make_current(previous);
      else gdk_gl_context_clear_current();
    }
  };

  void reset(HWND window) {
    if (program || texture || output) {
      RestoreContext restore;
      if (linuxMakeCurrent(window)) {
        glUseProgram(0);
        glDeleteProgram(program);
        glDeleteTextures(1, &texture);
        glDeleteBuffers(1, &output);
      }
    }
    *this = {};
  }

  bool initialize(const std::vector<std::int16_t>& voxels, int nx, int ny, int nz) {
    if (!epoxy_is_desktop_gl() || epoxy_gl_version() < 43) return false;
    GLint limit = 0;
    glGetIntegerv(GL_MAX_3D_TEXTURE_SIZE, &limit);
    if (nx > limit || ny > limit || nz > limit ||
        voxels.size() != static_cast<std::size_t>(nx) * ny * nz) return false;

    // Keep signed 16-bit samples exact. Hardware linear filtering on a
    // normalized texture can lose precision in narrow diagnostic windows.
    static const char* source = R"glsl(
#version 430 core
layout(local_size_x = 8, local_size_y = 8) in;
layout(binding = 0) uniform isampler3D volume;
layout(std430, binding = 0) writeonly buffer Result { float values[]; };
layout(location = 0) uniform ivec2 size;
layout(location = 1) uniform vec3 origin;
layout(location = 2) uniform vec3 du;
layout(location = 3) uniform vec3 dv;
layout(location = 4) uniform vec3 dn;
layout(location = 5) uniform int samples;
layout(location = 6) uniform int mode;
layout(location = 7) uniform float thickness;
layout(location = 8) uniform bool fast;

bool inside(vec3 p, ivec3 last) {
  return all(greaterThanEqual(p, vec3(-0.5))) && all(lessThanEqual(p, vec3(last) + 0.5));
}
float voxel(ivec3 p) { return float(texelFetch(volume, p, 0).r); }
float at(vec3 p, ivec3 last) {
  if (!inside(p, last)) return 0.0;
  p = clamp(p, vec3(0), vec3(last));
  if (fast) return voxel(ivec3(p + 0.5));
  ivec3 a = ivec3(p), b = min(a + 1, last);
  vec3 t = fract(p);
  float c00 = mix(voxel(a), voxel(ivec3(b.x, a.yz)), t.x);
  float c10 = mix(voxel(ivec3(a.x, b.y, a.z)), voxel(ivec3(b.xy, a.z)), t.x);
  float c01 = mix(voxel(ivec3(a.xy, b.z)), voxel(ivec3(b.x, a.y, b.z)), t.x);
  float c11 = mix(voxel(ivec3(a.x, b.yz)), voxel(b), t.x);
  return mix(mix(c00, c10, t.y), mix(c01, c11, t.y), t.z);
}
void main() {
  ivec2 id = ivec2(gl_GlobalInvocationID.xy);
  if (any(greaterThanEqual(id, size))) return;
  int index = id.y * size.x + id.x;
  vec3 p = origin + float(id.y) * dv + float(id.x) * du;
  ivec3 last = textureSize(volume, 0) - 1;
  if (!inside(p, last)) {
    values[index] = -65536.0; // outside the int16 range: black even when inverted
    return;
  }
  if (samples == 1) {
    values[index] = at(p, last);
    return;
  }
  float sum = 0.0, best = mode == 1 ? 32767.0 : -32768.0;
  for (int i = 0; i < samples; ++i) {
    float offset = thickness * (float(i) / float(samples - 1) - 0.5);
    float v = at(p + dn * offset, last);
    sum += v;
    best = mode == 1 ? min(best, v) : max(best, v);
  }
  values[index] = mode == 2 ? sum / float(samples) : best;
}
)glsl";
    GLuint shader = glCreateShader(GL_COMPUTE_SHADER);
    glShaderSource(shader, 1, &source, nullptr);
    glCompileShader(shader);
    program = glCreateProgram();
    glAttachShader(program, shader);
    glDeleteShader(shader);
    glLinkProgram(program);
    GLint linked = GL_FALSE;
    glGetProgramiv(program, GL_LINK_STATUS, &linked);
    if (!linked) {
      char log[1024]{};
      glGetShaderInfoLog(shader, sizeof(log), nullptr, log);
      g_warning("3D MPR: compute shader unavailable, using CPU: %s", log);
      return false;
    }
    glGenTextures(1, &texture);
    glBindTexture(GL_TEXTURE_3D, texture);
    glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 2);
    glTexImage3D(GL_TEXTURE_3D, 0, GL_R16I, nx, ny, nz, 0, GL_RED_INTEGER, GL_SHORT, voxels.data());
    glGenBuffers(1, &output);
    return glGetError() == GL_NO_ERROR;
  }

  bool sample(HWND window, const std::vector<std::int16_t>& voxels, int nx, int ny, int nz,
              int width, int height, Step origin, Step du, Step dv, Step dn,
              int samples, int mode, float thickness, bool fast) {
    if (disabled || !window || !gtk_widget_get_realized(window)) return false;
    RestoreContext restore;
    // Don't repeatedly try a missing extension or a failed allocation while dragging.
    disabled = true;
    if (!linuxMakeCurrent(window)) return false;
    if (!program && !initialize(voxels, nx, ny, nz)) return false;
    glUseProgram(program);
    glBindTexture(GL_TEXTURE_3D, texture);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, output);
    const std::size_t count = static_cast<std::size_t>(width) * height;
    if (values.size() != count) {
      GLint64 limit = 0;
      glGetInteger64v(GL_MAX_SHADER_STORAGE_BLOCK_SIZE, &limit);
      if (count > static_cast<std::size_t>(limit) / sizeof(float)) return false;
      glBufferData(GL_SHADER_STORAGE_BUFFER, count * sizeof(float), nullptr, GL_STREAM_READ);
      if (glGetError() != GL_NO_ERROR) return false;
      values.resize(count);
    }
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, output);
    glUniform2i(0, width, height);
    glUniform3fv(1, 1, origin.data());
    glUniform3fv(2, 1, du.data());
    glUniform3fv(3, 1, dv.data());
    glUniform3fv(4, 1, dn.data());
    glUniform1i(5, samples);
    glUniform1i(6, mode);
    glUniform1f(7, thickness);
    glUniform1i(8, fast);
    glDispatchCompute((width + 7) / 8, (height + 7) / 8, 1);
    glMemoryBarrier(GL_BUFFER_UPDATE_BARRIER_BIT);
    glGetBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, count * sizeof(float), values.data());
    disabled = glGetError() != GL_NO_ERROR;
    return !disabled;
  }
};

inline ObliqueSampler oblique;

}  // namespace mpr3d
