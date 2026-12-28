// OpenGL 4.3+ Compute Shader (GLSL 430 core) for 3D PET/CT & MRI volume tracing
// tuned for AMD Radeon 780M (RDNA3, Mesa radeonsi), plus GLSL 430 Core 2D UI & slice renderer.
// Reuses pet_shader::TraceParams / TraceVolume / TraceView / buildTraceParams directly
// from native/src/trace_camera.hpp (single source of truth with Windows).

#pragma once

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "font_atlas.hpp"
#include "gl_loader.hpp"
#include "../../native/src/trace_camera.hpp"

namespace pvgl {

// GLSL 430 core mirror of native/src/trace_shader.hpp.
// local_size_x = 8, local_size_y = 8 (64 invocations = optimal RDNA3 wave64 / 2x wave32).
inline constexpr const char* kTraceComputeGlsl = R"GLSL(
#version 430 core
layout(local_size_x = 8, local_size_y = 8) in;

layout(binding = 0) uniform sampler3D uVolume;
layout(rgba32f, binding = 0) writeonly uniform image2D uOutput;

layout(std140, binding = 0) uniform TraceParamsUBO {
    vec4 dims;        // width, height, depth, maxSteps
    vec4 origin;      // start.xyz (voxel index), stepMm
    vec4 rightStep;   // rightStep.xyz, 0
    vec4 upStep;      // upStep.xyz, 0
    vec4 forwardStep; // forwardStep.xyz, lower
    vec4 windowParams;// valueScale (1/W), opacity, gamma, ambient
    vec4 lightParams; // light.xyz, diffuse
    vec4 outputParams;// outW, outH, specular, mode (0 MIP, 1 VR, 2 PET inverted MIP)
    vec4 extraParams; // colourMap/vrPreset, slabMm, slabOffsetMm, jitterSeed
    vec4 clipMin;     // min.xyz [0..1], clipEnabled
    vec4 clipMax;     // max.xyz [0..1], 0
};

vec3 hotIron(float t) {
    t = clamp(t, 0.0, 1.0);
    if (t < 0.35) return mix(vec3(0.0, 0.0, 0.0), vec3(0.55, 0.02, 0.02), t / 0.35);
    if (t < 0.70) return mix(vec3(0.55, 0.02, 0.02), vec3(0.98, 0.48, 0.03), (t - 0.35) / 0.35);
    return mix(vec3(0.98, 0.48, 0.03), vec3(1.0, 0.99, 0.90), (t - 0.70) / 0.30);
}

vec3 rainbow(float t) {
    t = clamp(t, 0.0, 1.0);
    if (t < 0.25) return mix(vec3(0.0, 0.0, 0.45), vec3(0.0, 0.55, 0.95), t / 0.25);
    if (t < 0.50) return mix(vec3(0.0, 0.55, 0.95), vec3(0.15, 0.85, 0.25), (t - 0.25) / 0.25);
    if (t < 0.75) return mix(vec3(0.15, 0.85, 0.25), vec3(0.98, 0.85, 0.05), (t - 0.50) / 0.25);
    return mix(vec3(0.98, 0.85, 0.05), vec3(0.98, 0.12, 0.08), (t - 0.75) / 0.25);
}

vec3 rampColour(float t, int cmap) {
    t = clamp(t, 0.0, 1.0);
    if (cmap == 1) return hotIron(t);
    if (cmap == 2) return rainbow(t);
    return vec3(t);
}

float sampleAt(vec3 p) {
    vec3 uvw = (p + 0.5) / dims.xyz;
    return texture(uVolume, uvw).r;
}

vec3 gradientAt(vec3 p) {
    float gx = sampleAt(p + vec3(1.0, 0.0, 0.0)) - sampleAt(p - vec3(1.0, 0.0, 0.0));
    float gy = sampleAt(p + vec3(0.0, 1.0, 0.0)) - sampleAt(p - vec3(0.0, 1.0, 0.0));
    float gz = sampleAt(p + vec3(0.0, 0.0, 1.0)) - sampleAt(p - vec3(0.0, 0.0, 1.0));
    return 0.5 * vec3(gx, gy, gz);
}

vec4 transferFunction(float hu, float lower, float valueScale, int preset) {
    float t = clamp((hu - lower) * valueScale, 0.0, 1.0);
    vec3 rgb = vec3(0.0);
    float a = 0.0;
    if (preset <= 0) {
        // Кости (Bone)
        if (t < 0.45) { a = 0.0; rgb = vec3(0.0); }
        else if (t < 0.62) {
            float u = clamp((t - 0.45) / 0.17, 0.0, 1.0);
            a = 0.08 + 0.35 * u;
            rgb = mix(vec3(0.55, 0.42, 0.32), vec3(0.92, 0.88, 0.78), u);
        } else {
            float u = clamp((t - 0.62) / 0.38, 0.0, 1.0);
            a = 0.45 + 0.55 * u;
            rgb = mix(vec3(0.92, 0.88, 0.78), vec3(1.0, 0.98, 0.95), u);
        }
    } else if (preset == 1) {
        // Ангио (Angio)
        if (t < 0.35) { a = 0.0; rgb = vec3(0.0); }
        else if (t < 0.55) {
            float u = clamp((t - 0.35) / 0.20, 0.0, 1.0);
            a = 0.05 + 0.25 * u;
            rgb = mix(vec3(0.45, 0.35, 0.30), vec3(0.75, 0.55, 0.45), u);
        } else if (t < 0.78) {
            float u = clamp((t - 0.55) / 0.23, 0.0, 1.0);
            a = 0.35 + 0.55 * u;
            rgb = mix(vec3(0.70, 0.12, 0.10), vec3(0.95, 0.20, 0.15), u);
        } else {
            float u = clamp((t - 0.78) / 0.22, 0.0, 1.0);
            a = 0.55 + 0.35 * u;
            rgb = mix(vec3(0.95, 0.55, 0.45), vec3(1.0, 0.95, 0.90), u);
        }
    } else if (preset == 2) {
        // Мягкие ткани
        if (t < 0.28) { a = 0.0; rgb = vec3(0.0); }
        else if (t < 0.55) {
            float u = clamp((t - 0.28) / 0.27, 0.0, 1.0);
            a = 0.12 + 0.40 * u;
            rgb = mix(vec3(0.55, 0.30, 0.25), vec3(0.85, 0.55, 0.45), u);
        } else {
            float u = clamp((t - 0.55) / 0.45, 0.0, 1.0);
            a = 0.52 + 0.42 * u;
            rgb = mix(vec3(0.85, 0.55, 0.45), vec3(0.98, 0.92, 0.85), u);
        }
    } else if (preset == 3) {
        // Лёгкие
        if (t < 0.12) { a = 0.0; rgb = vec3(0.0); }
        else if (t < 0.35) {
            float u = clamp((t - 0.12) / 0.23, 0.0, 1.0);
            a = 0.08 + 0.28 * u;
            rgb = mix(vec3(0.20, 0.42, 0.68), vec3(0.55, 0.78, 0.92), u);
        } else if (t < 0.65) {
            float u = clamp((t - 0.35) / 0.30, 0.0, 1.0);
            a = 0.36 + 0.30 * u;
            rgb = mix(vec3(0.55, 0.78, 0.92), vec3(0.88, 0.82, 0.75), u);
        } else {
            a = 0.70;
            rgb = vec3(0.96, 0.94, 0.90);
        }
    } else {
        // Кожа
        if (t < 0.22) { a = 0.0; rgb = vec3(0.0); }
        else {
            float u = clamp((t - 0.22) / 0.78, 0.0, 1.0);
            a = 0.18 + 0.72 * u;
            rgb = mix(vec3(0.82, 0.62, 0.52), vec3(0.96, 0.84, 0.76), u);
        }
    }
    return vec4(rgb, a * windowParams.y);
}

bool insideVolume(vec3 p) {
    if (any(lessThan(p, vec3(0.0))) || any(greaterThanEqual(p, dims.xyz))) return false;
    if (clipMin.w > 0.5) {
        vec3 n = p / dims.xyz;
        if (any(lessThan(n, clipMin.xyz)) || any(greaterThan(n, clipMax.xyz))) return false;
    }
    return true;
}

void main() {
    ivec2 id = ivec2(gl_GlobalInvocationID.xy);
    int outW = int(outputParams.x);
    int outH = int(outputParams.y);
    if (id.x >= outW || id.y >= outH) return;

    int maxSteps = int(dims.w);
    int mode = int(outputParams.w + 0.5);
    int presetOrMap = int(extraParams.x + 0.5);
    float lower = forwardStep.w;
    float valueScale = windowParams.x;
    float gamma = max(windowParams.z, 0.05);
    float ambient = windowParams.w;
    float diffuse = lightParams.w;
    float specular = outputParams.z;

    vec3 start = origin.xyz + rightStep.xyz * float(id.x) + upStep.xyz * float(id.y);
    vec3 dir = forwardStep.xyz;

    // Ray-AABB intersection with [0, dims] for empty-space skipping.
    vec3 safeDir = vec3(abs(dir.x) < 1e-6 ? 1e-6 : dir.x, abs(dir.y) < 1e-6 ? 1e-6 : dir.y, abs(dir.z) < 1e-6 ? 1e-6 : dir.z);
    vec3 invDir = 1.0 / safeDir;
    vec3 t0 = (vec3(0.0) - start) * invDir;
    vec3 t1 = (dims.xyz - vec3(1e-3) - start) * invDir;
    vec3 tmin = min(t0, t1);
    vec3 tmax = max(t0, t1);
    float tEnter = max(0.0, max(tmin.x, max(tmin.y, tmin.z)));
    float tExit = min(float(maxSteps), min(tmax.x, min(tmax.y, tmax.z)));

    if (tEnter >= tExit) {
        vec3 bg = (mode == 2) ? vec3(1.0) : vec3(0.04, 0.05, 0.07);
        imageStore(uOutput, id, vec4(bg, 1.0));
        return;
    }

    if (mode == 2) {
        // RadiAnt-style PET Inverted MIP: pure white background, smooth linear dark uptake.
        float maxVal = lower;
        bool hit = false;
        for (float t = tEnter; t <= tExit; t += 1.0) {
            vec3 p = start + dir * t;
            if (!insideVolume(p)) continue;
            float v = sampleAt(p);
            if (v > maxVal) { maxVal = v; hit = true; }
        }
        float n = hit ? clamp((maxVal - lower) * valueScale, 0.0, 1.0) : 0.0;
        n = pow(n, gamma);
        vec3 rgb = vec3(1.0 - n);
        imageStore(uOutput, id, vec4(rgb, 1.0));
        return;
    }

    if (mode == 0) {
        // 3D MIP with colour map + optional slab.
        float maxVal = lower;
        bool hit = false;
        float slabMm = extraParams.y;
        float slabOff = extraParams.z;
        float mid = 0.5 * (tEnter + tExit) + slabOff;
        float halfSlab = (slabMm > 0.1) ? (0.5 * slabMm / max(origin.w, 0.1)) : 1e9;
        for (float t = tEnter; t <= tExit; t += 1.0) {
            if (abs(t - mid) > halfSlab) continue;
            vec3 p = start + dir * t;
            if (!insideVolume(p)) continue;
            float v = sampleAt(p);
            if (v > maxVal) { maxVal = v; hit = true; }
        }
        float n = hit ? clamp((maxVal - lower) * valueScale, 0.0, 1.0) : 0.0;
        n = pow(n, gamma);
        imageStore(uOutput, id, vec4(rampColour(n, presetOrMap), 1.0));
        return;
    }

    // mode == 1: 3D VR with Blinn-Phong gradient lighting, front-to-back compositing.
    vec3 acc = vec3(0.0);
    float alpha = 0.0;
    vec3 lightDir = normalize(lightParams.xyz);
    vec3 viewDir = normalize(-dir);
    for (float t = tEnter; t <= tExit && alpha < 0.985; t += 1.0) {
        vec3 p = start + dir * t;
        if (!insideVolume(p)) continue;
        float hu = sampleAt(p);
        vec4 tf = transferFunction(hu, lower, valueScale, presetOrMap);
        if (tf.a < 0.001) continue;
        vec3 g = gradientAt(p);
        float gLen = length(g);
        vec3 N = (gLen > 1e-5) ? normalize(g) : viewDir;
        float diff = clamp(dot(N, lightDir), 0.0, 1.0);
        vec3 H = normalize(lightDir + viewDir);
        float spec = pow(clamp(dot(N, H), 0.0, 1.0), 32.0);
        vec3 shaded = tf.rgb * (ambient + diffuse * diff) + vec3(specular * spec);
        float a = clamp(tf.a, 0.0, 1.0);
        acc += (1.0 - alpha) * a * shaded;
        alpha += (1.0 - alpha) * a;
    }
    vec3 bg = vec3(0.04, 0.05, 0.07);
    vec3 finalRgb = acc + (1.0 - alpha) * bg;
    imageStore(uOutput, id, vec4(finalRgb, 1.0));
}
)GLSL";

inline constexpr const char* kUiVertGlsl = R"GLSL(
#version 430 core
layout(location = 0) in vec2 aPos;
layout(location = 1) in vec2 aUv;
layout(location = 2) in vec4 aCol;

uniform vec2 uViewport;
out vec2 vUv;
out vec4 vCol;

void main() {
    vec2 ndc = vec2(aPos.x / uViewport.x * 2.0 - 1.0, 1.0 - aPos.y / uViewport.y * 2.0);
    gl_Position = vec4(ndc, 0.0, 1.0);
    vUv = aUv;
    vCol = aCol;
}
)GLSL";

inline constexpr const char* kUiFragGlsl = R"GLSL(
#version 430 core
in vec2 vUv;
in vec4 vCol;
uniform int uMode; // 0 = solid colour, 1 = RGBA texture, 2 = R8 font mask, 3 = R8 grayscale,
                   // 4 = RGBA inverted (negative), 5 = R8 grayscale inverted (negative)
uniform sampler2D uTex;
out vec4 oCol;

void main() {
    if (uMode == 0) {
        oCol = vCol;
    } else if (uMode == 1 || uMode == 4) {
        vec4 s = texture(uTex, vUv);
        vec3 rgb = (uMode == 4) ? (vec3(1.0) - s.rgb) : s.rgb;
        oCol = vec4(rgb * vCol.rgb, s.a * vCol.a);
    } else if (uMode == 2) {
        float a = texture(uTex, vUv).r;
        oCol = vec4(vCol.rgb, vCol.a * a);
    } else {
        float g = texture(uTex, vUv).r;
        if (uMode == 5) g = 1.0 - g;
        oCol = vec4(g * vCol.rgb, vCol.a);
    }
}
)GLSL";

inline GLuint compileShader(const GlProcs& gl, GLenum type, const char* src, std::string& error) {
  GLuint sh = gl.CreateShader(type);
  gl.ShaderSource(sh, 1, &src, nullptr);
  gl.CompileShader(sh);
  GLint ok = 0;
  gl.GetShaderiv(sh, GL_COMPILE_STATUS, &ok);
  if (!ok) {
    char log[2048] = {};
    gl.GetShaderInfoLog(sh, sizeof(log) - 1, nullptr, log);
    error = std::string("GLSL compile error: ") + log;
    gl.DeleteShader(sh);
    return 0;
  }
  return sh;
}

inline GLuint linkProgram(const GlProcs& gl, const std::vector<GLuint>& shaders,
                          std::string& error) {
  GLuint prog = gl.CreateProgram();
  for (GLuint s : shaders) gl.AttachShader(prog, s);
  gl.LinkProgram(prog);
  GLint ok = 0;
  gl.GetProgramiv(prog, GL_LINK_STATUS, &ok);
  if (!ok) {
    char log[2048] = {};
    gl.GetProgramInfoLog(prog, sizeof(log) - 1, nullptr, log);
    error = std::string("GLSL link error: ") + log;
    gl.DeleteProgram(prog);
    return 0;
  }
  return prog;
}

struct GlVolumeTracer {
  GLuint computeProg = 0;
  GLuint ubo = 0;
  GLuint volumeTex = 0;
  GLuint outputTex = 0;
  int volW = 0, volH = 0, volD = 0;
  int outW = 0, outH = 0;
  double lastGpuMs = 0.0;

  bool init(const GlProcs& gl, std::string& error) {
    GLuint cs = compileShader(gl, GL_COMPUTE_SHADER, kTraceComputeGlsl, error);
    if (!cs) return false;
    computeProg = linkProgram(gl, {cs}, error);
    gl.DeleteShader(cs);
    if (!computeProg) return false;

    gl.GenBuffers(1, &ubo);
    gl.BindBuffer(GL_UNIFORM_BUFFER, ubo);
    gl.BufferData(GL_UNIFORM_BUFFER, sizeof(pet_shader::TraceParams), nullptr, GL_DYNAMIC_DRAW);
    gl.BindBuffer(GL_UNIFORM_BUFFER, 0);
    return true;
  }

  void uploadVolume(const GlProcs& gl, const std::int16_t* voxels, int w, int h, int d) {
    if (!voxels || w <= 0 || h <= 0 || d <= 0) return;
    if (!volumeTex) glGenTextures(1, &volumeTex);
    volW = w;
    volH = h;
    volD = d;

    const std::size_t n =
        static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * static_cast<std::size_t>(d);
    std::vector<float> fdata(n);
    for (std::size_t i = 0; i < n; ++i) fdata[i] = static_cast<float>(voxels[i]);

    glBindTexture(GL_TEXTURE_3D, volumeTex);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_R, GL_CLAMP_TO_EDGE);
    gl.TexImage3D(GL_TEXTURE_3D, 0, GL_R32F, w, h, d, 0, GL_RED, GL_FLOAT, fdata.data());
    glBindTexture(GL_TEXTURE_3D, 0);
  }

  void ensureOutput(const GlProcs& gl, int w, int h) {
    if (outputTex && outW == w && outH == h) return;
    if (outputTex) glDeleteTextures(1, &outputTex);
    glGenTextures(1, &outputTex);
    glBindTexture(GL_TEXTURE_2D, outputTex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    gl.TexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA32F, w, h);
    glBindTexture(GL_TEXTURE_2D, 0);
    outW = w;
    outH = h;
  }

  bool dispatch(const GlProcs& gl, const pet_shader::TraceParams& params, int w, int h,
                bool measureTiming = false) {
    if (!computeProg || !volumeTex || w <= 0 || h <= 0) return false;
    ensureOutput(gl, w, h);

    auto t0 = std::chrono::steady_clock::now();
    gl.BindBuffer(GL_UNIFORM_BUFFER, ubo);
    gl.BufferSubData(GL_UNIFORM_BUFFER, 0, sizeof(params), &params);
    gl.BindBufferBase(GL_UNIFORM_BUFFER, 0, ubo);

    gl.UseProgram(computeProg);
    gl.ActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_3D, volumeTex);
    gl.BindImageTexture(0, outputTex, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA32F);

    const GLuint gx = static_cast<GLuint>((w + 7) / 8);
    const GLuint gy = static_cast<GLuint>((h + 7) / 8);
    gl.DispatchCompute(gx, gy, 1);
    gl.MemoryBarrier(GL_SHADER_IMAGE_ACCESS_BARRIER_BIT | GL_TEXTURE_FETCH_BARRIER_BIT);

    if (measureTiming) {
      glFinish();
      auto t1 = std::chrono::steady_clock::now();
      lastGpuMs = std::chrono::duration<double, std::milli>(t1 - t0).count();
    }
    gl.UseProgram(0);
    return true;
  }

  void destroy(const GlProcs& gl) {
    if (computeProg) gl.DeleteProgram(computeProg);
    if (ubo) gl.DeleteBuffers(1, &ubo);
    if (volumeTex) glDeleteTextures(1, &volumeTex);
    if (outputTex) glDeleteTextures(1, &outputTex);
    computeProg = ubo = volumeTex = outputTex = 0;
  }
};

struct Color {
  float r, g, b, a;
};

inline Color rgba(int r, int g, int b, int a = 255) {
  return {r / 255.f, g / 255.f, b / 255.f, a / 255.f};
}

struct UiVertex {
  float x, y;
  float u, v;
  float r, g, b, a;
};

struct UiRenderer {
  GLuint prog = 0;
  GLuint vao = 0;
  GLuint vbo = 0;
  GLint uViewportLoc = -1;
  GLint uModeLoc = -1;
  GLint uTexLoc = -1;
  int viewW = 1280;
  int viewH = 800;

  GLuint fbo = 0;
  GLuint fboTex = 0;
  int fboW = 0, fboH = 0;

  FontAtlas font;
  FontAtlas fontSmall;

  // HiDPI UI scale: geometry is expressed in logical pixels; the projection maps
  // logical -> physical framebuffer pixels. Fonts are rasterized at native physical size.
  float uiScale = 1.f;

  void setUiScale(float s) {
    uiScale = (s > 0.1f) ? s : 1.f;
    font.destroy();
    fontSmall.destroy();
    font = FontAtlas{};
    fontSmall = FontAtlas{};
    font.init(14, uiScale);
    fontSmall.init(12, uiScale);
  }

  bool init(const GlProcs& gl, std::string& error) {
    GLuint vs = compileShader(gl, GL_VERTEX_SHADER, kUiVertGlsl, error);
    if (!vs) return false;
    GLuint fs = compileShader(gl, GL_FRAGMENT_SHADER, kUiFragGlsl, error);
    if (!fs) {
      gl.DeleteShader(vs);
      return false;
    }
    prog = linkProgram(gl, {vs, fs}, error);
    gl.DeleteShader(vs);
    gl.DeleteShader(fs);
    if (!prog) return false;

    uViewportLoc = gl.GetUniformLocation(prog, "uViewport");
    uModeLoc = gl.GetUniformLocation(prog, "uMode");
    uTexLoc = gl.GetUniformLocation(prog, "uTex");

    gl.GenVertexArrays(1, &vao);
    gl.BindVertexArray(vao);
    gl.GenBuffers(1, &vbo);
    gl.BindBuffer(GL_ARRAY_BUFFER, vbo);
    gl.BufferData(GL_ARRAY_BUFFER, 1024 * 1024, nullptr, GL_STREAM_DRAW);
    gl.EnableVertexAttribArray(0);
    gl.VertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, sizeof(UiVertex),
                           reinterpret_cast<void*>(offsetof(UiVertex, x)));
    gl.EnableVertexAttribArray(1);
    gl.VertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, sizeof(UiVertex),
                           reinterpret_cast<void*>(offsetof(UiVertex, u)));
    gl.EnableVertexAttribArray(2);
    gl.VertexAttribPointer(2, 4, GL_FLOAT, GL_FALSE, sizeof(UiVertex),
                           reinterpret_cast<void*>(offsetof(UiVertex, r)));
    gl.BindVertexArray(0);

    font.init(14);
    fontSmall.init(12);
    return true;
  }

  void beginFrame(const GlProcs& gl, int w, int h, bool toOffscreenFbo) {
    viewW = w;
    viewH = h;
    if (toOffscreenFbo) {
      if (!fbo || fboW != w || fboH != h) {
        if (fbo) gl.DeleteFramebuffers(1, &fbo);
        if (fboTex) glDeleteTextures(1, &fboTex);
        gl.GenFramebuffers(1, &fbo);
        glGenTextures(1, &fboTex);
        glBindTexture(GL_TEXTURE_2D, fboTex);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        gl.BindFramebuffer(GL_FRAMEBUFFER, fbo);
        gl.FramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, fboTex, 0);
        fboW = w;
        fboH = h;
      } else {
        gl.BindFramebuffer(GL_FRAMEBUFFER, fbo);
      }
    } else {
      gl.BindFramebuffer(GL_FRAMEBUFFER, 0);
    }
    glViewport(0, 0, w, h);
    glDisable(GL_DEPTH_TEST);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glClearColor(0.06f, 0.07f, 0.09f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
  }

  void drawVerts(const GlProcs& gl, GLenum prim, int mode, GLuint tex,
                 const std::vector<UiVertex>& verts) {
    if (verts.empty()) return;
    gl.UseProgram(prog);
    gl.Uniform2f(uViewportLoc, static_cast<float>(viewW) / uiScale,
                static_cast<float>(viewH) / uiScale);
    gl.Uniform1i(uModeLoc, mode);
    if (tex) {
      gl.ActiveTexture(GL_TEXTURE0);
      glBindTexture(GL_TEXTURE_2D, tex);
      gl.Uniform1i(uTexLoc, 0);
    }
    gl.BindVertexArray(vao);
    gl.BindBuffer(GL_ARRAY_BUFFER, vbo);
    const std::size_t bytes = verts.size() * sizeof(UiVertex);
    if (bytes > 1024 * 1024) {
      gl.BufferData(GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(bytes), verts.data(), GL_STREAM_DRAW);
    } else {
      gl.BufferSubData(GL_ARRAY_BUFFER, 0, static_cast<GLsizeiptr>(bytes), verts.data());
    }
    glDrawArrays(prim, 0, static_cast<GLsizei>(verts.size()));
    gl.BindVertexArray(0);
  }

  void setClip(float x, float y, float w, float h) {
    const int px = std::max(0, static_cast<int>(std::floor(x * uiScale)));
    const int pw = std::max(0, static_cast<int>(std::ceil((x + w) * uiScale)) - px);
    const int pyTop = static_cast<int>(std::floor(y * uiScale));
    const int pyBot = static_cast<int>(std::ceil((y + h) * uiScale));
    const int py = std::max(0, viewH - pyBot);
    const int ph = std::max(0, std::min(viewH, viewH - pyTop) - py);
    glEnable(GL_SCISSOR_TEST);
    glScissor(px, py, pw, ph);
  }

  void clearClip() {
    glDisable(GL_SCISSOR_TEST);
  }

  std::string truncateText(const std::string& text, float maxWidth, bool small = false) {
    FontAtlas& atlas = small ? fontSmall : font;
    if (maxWidth <= 4.f || text.empty()) return {};
    if (atlas.measureWidth(text) <= maxWidth) return text;
    const std::string ellipsis = "...";
    const float ellW = atlas.measureWidth(ellipsis);
    if (ellW >= maxWidth) return ellipsis;
    float w = 0.f;
    std::size_t i = 0;
    std::size_t lastOk = 0;
    while (i < text.size()) {
      const std::size_t start = i;
      const std::uint32_t cp = nextUtf8(text, i);
      const float adv = atlas.getGlyph(cp).advance;
      if (w + adv + ellW > maxWidth) break;
      w += adv;
      lastOk = i;
      (void)start;
    }
    return text.substr(0, lastOk) + ellipsis;
  }

  void drawDashedLine(const GlProcs& gl, float x0, float y0, float x1, float y1, Color c,
                      float width = 1.2f, float dashLen = 6.f, float gapLen = 4.f) {
    const float dx = x1 - x0;
    const float dy = y1 - y0;
    const float len = std::hypot(dx, dy);
    if (len < 0.5f) return;
    const float ux = dx / len;
    const float uy = dy / len;
    float d = 0.f;
    while (d < len) {
      const float seg = std::min(dashLen, len - d);
      drawLine(gl, x0 + ux * d, y0 + uy * d, x0 + ux * (d + seg), y0 + uy * (d + seg), c, width);
      d += dashLen + gapLen;
    }
  }

  void fillRect(const GlProcs& gl, float x, float y, float w, float h, Color c) {
    std::vector<UiVertex> v = {
        {x, y, 0, 0, c.r, c.g, c.b, c.a},         {x + w, y, 0, 0, c.r, c.g, c.b, c.a},
        {x + w, y + h, 0, 0, c.r, c.g, c.b, c.a}, {x, y, 0, 0, c.r, c.g, c.b, c.a},
        {x + w, y + h, 0, 0, c.r, c.g, c.b, c.a}, {x, y + h, 0, 0, c.r, c.g, c.b, c.a},
    };
    drawVerts(gl, GL_TRIANGLES, 0, 0, v);
  }

  void strokeRect(const GlProcs& gl, float x, float y, float w, float h, Color c, float t = 1.f) {
    fillRect(gl, x, y, w, t, c);
    fillRect(gl, x, y + h - t, w, t, c);
    fillRect(gl, x, y, t, h, c);
    fillRect(gl, x + w - t, y, t, h, c);
  }

  void drawLine(const GlProcs& gl, float x0, float y0, float x1, float y1, Color c,
                float width = 1.5f) {
    const float dx = x1 - x0;
    const float dy = y1 - y0;
    const float len = std::hypot(dx, dy);
    if (len < 0.001f) return;
    const float nx = -dy / len * (width * 0.5f);
    const float ny = dx / len * (width * 0.5f);
    std::vector<UiVertex> v = {
        {x0 + nx, y0 + ny, 0, 0, c.r, c.g, c.b, c.a},
        {x1 + nx, y1 + ny, 0, 0, c.r, c.g, c.b, c.a},
        {x1 - nx, y1 - ny, 0, 0, c.r, c.g, c.b, c.a},
        {x0 + nx, y0 + ny, 0, 0, c.r, c.g, c.b, c.a},
        {x1 - nx, y1 - ny, 0, 0, c.r, c.g, c.b, c.a},
        {x0 - nx, y0 - ny, 0, 0, c.r, c.g, c.b, c.a},
    };
    drawVerts(gl, GL_TRIANGLES, 0, 0, v);
  }

  void drawEllipseOutline(const GlProcs& gl, float cx, float cy, float rx, float ry, Color c,
                          float width = 1.8f, int segs = 48) {
    for (int i = 0; i < segs; ++i) {
      const float a0 = static_cast<float>(i) / segs * 6.2831853f;
      const float a1 = static_cast<float>(i + 1) / segs * 6.2831853f;
      drawLine(gl, cx + std::cos(a0) * rx, cy + std::sin(a0) * ry, cx + std::cos(a1) * rx,
               cy + std::sin(a1) * ry, c, width);
    }
  }

  void strokeCircle(const GlProcs& gl, float cx, float cy, float r, Color c, float width = 1.5f,
                    int segs = 32) {
    for (int i = 0; i < segs; ++i) {
      const float a0 = static_cast<float>(i) / segs * 6.2831853f;
      const float a1 = static_cast<float>(i + 1) / segs * 6.2831853f;
      drawLine(gl, cx + std::cos(a0) * r, cy + std::sin(a0) * r, cx + std::cos(a1) * r,
               cy + std::sin(a1) * r, c, width);
    }
  }

  void fillHalfDisc(const GlProcs& gl, float cx, float cy, float r, Color c, int segs = 32) {
    std::vector<UiVertex> v;
    const int half = segs / 2;
    for (int i = 0; i < half; ++i) {
      const float a0 = 1.5707963f + static_cast<float>(i) / half * 3.14159265f;
      const float a1 = 1.5707963f + static_cast<float>(i + 1) / half * 3.14159265f;
      v.push_back({cx, cy, 0, 0, c.r, c.g, c.b, c.a});
      v.push_back({cx + std::cos(a0) * r, cy + std::sin(a0) * r, 0, 0, c.r, c.g, c.b, c.a});
      v.push_back({cx + std::cos(a1) * r, cy + std::sin(a1) * r, 0, 0, c.r, c.g, c.b, c.a});
    }
    drawVerts(gl, GL_TRIANGLES, 0, 0, v);
  }

  void drawTexture(const GlProcs& gl, GLuint tex, float x, float y, float w, float h,
                   bool grayscale = false, Color tint = {1, 1, 1, 1}, bool invert = false) {
    std::vector<UiVertex> v = {
        {x, y, 0, 0, tint.r, tint.g, tint.b, tint.a},
        {x + w, y, 1, 0, tint.r, tint.g, tint.b, tint.a},
        {x + w, y + h, 1, 1, tint.r, tint.g, tint.b, tint.a},
        {x, y, 0, 0, tint.r, tint.g, tint.b, tint.a},
        {x + w, y + h, 1, 1, tint.r, tint.g, tint.b, tint.a},
        {x, y + h, 0, 1, tint.r, tint.g, tint.b, tint.a},
    };
    drawVerts(gl, GL_TRIANGLES, grayscale ? (invert ? 5 : 3) : (invert ? 4 : 1), tex, v);
  }

  void drawText(const GlProcs& gl, FontAtlas& atlas, float x, float y, const std::string& text,
                Color c) {
    if (text.empty()) return;
    std::vector<UiVertex> v;
    v.reserve(text.size() * 6);
    float penX = std::floor(x);
    const float baseY = std::floor(y + atlas.ascender);
    std::size_t i = 0;
    while (i < text.size()) {
      const std::uint32_t cp = nextUtf8(text, i);
      const Glyph& g = atlas.getGlyph(cp);
      if (g.width > 0.f && g.height > 0.f) {
        const float gx = penX + g.bearingX;
        const float gy = baseY - g.bearingY;
        const float gw = g.width;
        const float gh = g.height;
        v.push_back({gx, gy, g.u0, g.v0, c.r, c.g, c.b, c.a});
        v.push_back({gx + gw, gy, g.u1, g.v0, c.r, c.g, c.b, c.a});
        v.push_back({gx + gw, gy + gh, g.u1, g.v1, c.r, c.g, c.b, c.a});
        v.push_back({gx, gy, g.u0, g.v0, c.r, c.g, c.b, c.a});
        v.push_back({gx + gw, gy + gh, g.u1, g.v1, c.r, c.g, c.b, c.a});
        v.push_back({gx, gy + gh, g.u0, g.v1, c.r, c.g, c.b, c.a});
      }
      penX += g.advance;
    }
    atlas.uploadIfDirty();
    drawVerts(gl, GL_TRIANGLES, 2, atlas.texture, v);
  }

  void drawText(const GlProcs& gl, float x, float y, const std::string& text, Color c,
                bool small = false) {
    drawText(gl, small ? fontSmall : font, x, y, text, c);
  }

  void readFramebufferRgb(std::vector<std::uint8_t>& rgbOut) {
    std::vector<std::uint8_t> raw(static_cast<std::size_t>(viewW) * viewH * 4);
    glFinish();
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glReadPixels(0, 0, viewW, viewH, GL_RGBA, GL_UNSIGNED_BYTE, raw.data());
    rgbOut.resize(static_cast<std::size_t>(viewW) * viewH * 3);
    // Flip Y from OpenGL bottom-left to top-left PNG order.
    for (int y = 0; y < viewH; ++y) {
      const std::uint8_t* src = raw.data() + static_cast<std::size_t>(viewH - 1 - y) * viewW * 4;
      std::uint8_t* dst = rgbOut.data() + static_cast<std::size_t>(y) * viewW * 3;
      for (int x = 0; x < viewW; ++x) {
        dst[x * 3 + 0] = src[x * 4 + 0];
        dst[x * 3 + 1] = src[x * 4 + 1];
        dst[x * 3 + 2] = src[x * 4 + 2];
      }
    }
  }

  void destroy(const GlProcs& gl) {
    font.destroy();
    fontSmall.destroy();
    if (fbo) gl.DeleteFramebuffers(1, &fbo);
    if (fboTex) glDeleteTextures(1, &fboTex);
    if (vbo) gl.DeleteBuffers(1, &vbo);
    if (vao) gl.DeleteVertexArrays(1, &vao);
    if (prog) gl.DeleteProgram(prog);
    fbo = fboTex = vbo = vao = prog = 0;
  }
};

}  // namespace pvgl
