#pragma once

namespace glrender {

// Source textures (DIB, slice and compute output) all start with the top row.
// Only the render target uses GL's bottom-left origin.
constexpr char vertexSource[] = R"glsl(
out vec2 uv;
void main() {
    uv = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2);
    gl_Position = vec4(uv * vec2(2, -2) + vec2(-1, 1), 0, 1);
}
)glsl";

constexpr char colourSource[] = R"glsl(
vec3 mapColour(float value, uint colourMap) {
    float v = clamp(value, 0.0, 1.0);
    const vec3 hot[5] = vec3[](vec3(0), vec3(0.43, 0, 0), vec3(0.78, 0.24, 0),
                               vec3(1, 0.71, 0.12), vec3(1));
    const vec3 jet[5] = vec3[](vec3(0, 0, 0.51), vec3(0, 0.47, 1), vec3(0, 0.86, 0.35),
                               vec3(1, 0.86, 0), vec3(1, 0.16, 0));
    int i = min(int(v * 4.0), 3);
    float f = v * 4.0 - float(i);
    if (colourMap == 1u) return mix(hot[i], hot[i+1], f);
    if (colourMap == 2u) return mix(jet[i], jet[i+1], f);
    return vec3(v);
}
)glsl";

constexpr char imageSource[] = R"glsl(
in vec2 uv;
layout(location=0) out vec4 colour;
layout(binding=0) uniform sampler2D source;
layout(location=0) uniform int kind; // 0 scalar, 1 RGB, 2 trace
layout(std140, binding=0) uniform Params {
    float width, level;
    vec2 scale;
    uint colourMap, showRgb;
    vec2 pan;
    uint invertDisplay, rotQuarter, flipH, flipV;
};
void main() {
    vec2 p = (uv - 0.5 - pan) / scale + 0.5;
    if (any(lessThan(p, vec2(0))) || any(greaterThan(p, vec2(1)))) {
        colour = vec4(vec3(kind == 2 && showRgb == 2u ? 1.0 : 0.0), 1);
        return;
    }
    if (kind != 2) {
        if (flipH != 0u) p.x = 1.0 - p.x;
        if (flipV != 0u) p.y = 1.0 - p.y;
        uint r = rotQuarter & 3u;
        if (r == 1u) p = vec2(p.y, 1.0 - p.x);
        else if (r == 2u) p = vec2(1.0 - p.x, 1.0 - p.y);
        else if (r == 3u) p = vec2(1.0 - p.y, p.x);
    }
    vec3 rgb = texture(source, p).rgb;
    if (kind == 2) {
        // Match kTraceDisplayShader, including the white margins of PET MIP.
        rgb = showRgb != 0u ? clamp(rgb, 0.0, 1.0) : mapColour(rgb.r, colourMap);
    } else {
        if (kind == 0) {
            float value = (rgb.r - (level - width * 0.5)) / max(width, 1.0);
            rgb = mapColour(value, colourMap);
        }
        if (invertDisplay != 0u) rgb = 1.0 - rgb;
    }
    colour = vec4(rgb, 1);
}
)glsl";

constexpr char surfaceSource[] = R"glsl(
layout(location=0) out vec4 colour;
layout(binding=0) uniform sampler2D source;
layout(location=0) uniform bool overlay;
in vec2 uv;
void main() {
    vec4 c = texture(source, uv);
    if (overlay && c.r > 0.98 && c.g < 0.02 && c.b > 0.98) discard;
    colour = vec4(c.rgb, overlay && c.a > 0.004 ? c.a : 1.0);
}
)glsl";

constexpr char mprSource[] = R"glsl(
layout(local_size_x=8, local_size_y=8) in;
layout(binding=0) uniform sampler3D volume;
layout(r32f, binding=0) writeonly uniform image2D dest;
layout(std140, binding=0) uniform MprParams {
    uint fixedAxis, uAxis, vAxis, uFlip;
    uint vFlip, sliceIndex, outWidth, outHeight;
    uint volumeWidth, volumeHeight, volumeDepth, padding;
};
void main() {
    uvec2 id = gl_GlobalInvocationID.xy;
    if (id.x >= outWidth || id.y >= outHeight) return;
    uint u = uFlip != 0u ? outWidth - 1u - id.x : id.x;
    uint v = vFlip != 0u ? outHeight - 1u - id.y : id.y;
    ivec3 index = ivec3(fixedAxis == 0u ? sliceIndex : (uAxis == 0u ? u : v),
                        fixedAxis == 1u ? sliceIndex : (uAxis == 1u ? u : v),
                        fixedAxis == 2u ? sliceIndex : (uAxis == 2u ? u : v));
    imageStore(dest, ivec2(id), texelFetch(volume, index, 0));
}
)glsl";

// Port of native/src/trace_shader.hpp. The std140 block is filled directly
// by pet_shader::buildTraceParams, including the DICOM orientation and spacing.
constexpr char traceSource[] = R"glsl(
layout(local_size_x=8, local_size_y=8) in;
layout(binding=0) uniform sampler3D volume;
layout(binding=1) uniform sampler3D cutMask;
layout(rgba32f, binding=0) writeonly uniform image2D dest;
layout(std140, binding=0) uniform TraceParams {
    vec4 dims, origin, rightStep, upStep, forwardStep;
    vec4 windowParams, lightParams, outputParams, extraParams;
    vec4 clipMin, clipMax;
};

bool insideVolume(vec3 p) {
    return all(greaterThanEqual(p, vec3(-0.5))) && all(lessThanEqual(p, dims.xyz - 0.5));
}

float sampleAt(vec3 p) {
    return textureLod(volume, (p + 0.5) / dims.xyz, 0.0).r;
}

bool isCutOut(vec3 p, bool cutOn) {
    if (!cutOn) return false;
    return textureLod(cutMask, (p + 0.5) / dims.xyz, 0.0).r < 0.5;
}

float presetCutoffT(int preset) {
    if (preset <= 0) return 0.44;
    if (preset == 1) return 0.39;
    if (preset == 2) return 0.30;
    if (preset == 3) return 0.12;
    if (preset == 5) return 0.22;
    return 0.22;
}

// Clinical piecewise-linear TF presets matching core/include/pet/vr_render.hpp.
vec4 transferFunction(float t, int preset) {
    t = clamp(t, 0.0, 1.0);
    vec3 rgb = vec3(0.0);
    float a = 0.0;
    if (preset <= 0) { // Bone
        if (t < 0.44) return vec4(0.0);
        if (t < 0.56) {
            float u = (t - 0.44) / 0.12;
            a = 0.45 * u * u;
            rgb = mix(vec3(0.82, 0.74, 0.60), vec3(0.94, 0.90, 0.80), u);
        } else if (t < 0.80) {
            float u = (t - 0.56) / 0.24;
            a = 0.45 + 0.47 * u;
            rgb = mix(vec3(0.94, 0.90, 0.80), vec3(0.99, 0.97, 0.93), u);
        } else {
            float u = (t - 0.80) / 0.20;
            a = 0.92 + 0.08 * u;
            rgb = mix(vec3(0.99, 0.97, 0.93), vec3(1.00, 0.99, 0.97), u);
        }
    } else if (preset == 1) { // Angio (CTA)
        if (t < 0.39) return vec4(0.0);
        if (t < 0.52) {
            float u = (t - 0.39) / 0.13;
            a = 0.58 * u * u;
            rgb = mix(vec3(0.68, 0.08, 0.06), vec3(0.94, 0.16, 0.12), u);
        } else if (t < 0.68) {
            float u = (t - 0.52) / 0.16;
            a = 0.58 + 0.30 * u;
            rgb = mix(vec3(0.94, 0.16, 0.12), vec3(1.00, 0.42, 0.24), u);
        } else if (t < 0.82) {
            float u = (t - 0.68) / 0.14;
            a = 0.88 + 0.08 * u;
            rgb = mix(vec3(1.00, 0.42, 0.24), vec3(0.96, 0.91, 0.82), u);
        } else {
            float u = (t - 0.82) / 0.18;
            a = 0.96 + 0.04 * u;
            rgb = mix(vec3(0.96, 0.91, 0.82), vec3(1.00, 0.99, 0.96), u);
        }
    } else if (preset == 2) { // Soft tissue
        if (t < 0.30) return vec4(0.0);
        if (t < 0.55) {
            float u = (t - 0.30) / 0.25;
            a = 0.48 * u * u;
            rgb = mix(vec3(0.74, 0.34, 0.28), vec3(0.91, 0.62, 0.50), u);
        } else {
            float u = (t - 0.55) / 0.45;
            a = 0.48 + 0.44 * u;
            rgb = mix(vec3(0.91, 0.62, 0.50), vec3(0.98, 0.94, 0.86), u);
        }
    } else if (preset == 3) { // Airways / Lungs (band-pass)
        if (t < 0.12 || t >= 0.90) return vec4(0.0);
        if (t < 0.52) {
            float u = (t - 0.12) / 0.40;
            a = 0.085 * u * u;
            rgb = mix(vec3(0.06, 0.68, 0.78), vec3(0.26, 0.92, 0.95), u);
        } else if (t < 0.76) {
            float u = (t - 0.52) / 0.24;
            a = 0.085 + 0.105 * u;
            rgb = mix(vec3(0.26, 0.92, 0.95), vec3(0.52, 1.00, 1.00), u);
        } else {
            float u = (t - 0.76) / 0.14;
            a = 0.19 * (1.0 - u) * (1.0 - u);
            rgb = mix(vec3(0.52, 1.00, 1.00), vec3(0.16, 0.74, 0.82), u);
        }
    } else if (preset == 4) { // Skin
        if (t < 0.22) return vec4(0.0);
        if (t < 0.45) {
            float u = (t - 0.22) / 0.23;
            a = 0.55 * u * u;
            rgb = mix(vec3(0.82, 0.58, 0.46), vec3(0.94, 0.78, 0.66), u);
        } else {
            float u = (t - 0.45) / 0.55;
            a = 0.55 + 0.40 * u;
            rgb = mix(vec3(0.94, 0.78, 0.66), vec3(0.99, 0.92, 0.84), u);
        }
    } else { // Brain (3D T1 MRI after skull-strip)
        if (t < 0.22) return vec4(0.0);
        if (t < 0.50) {
            float u = (t - 0.22) / 0.28;
            a = 0.78 * u * u;
            rgb = mix(vec3(0.80, 0.58, 0.52), vec3(0.90, 0.74, 0.67), u);
        } else if (t < 0.85) {
            float u = (t - 0.50) / 0.35;
            a = 0.78 + 0.18 * u;
            rgb = mix(vec3(0.90, 0.74, 0.67), vec3(0.97, 0.92, 0.87), u);
        } else {
            float u = (t - 0.85) / 0.15;
            a = 0.96 + 0.04 * u;
            rgb = mix(vec3(0.97, 0.92, 0.87), vec3(0.99, 0.96, 0.92), u);
        }
    }
    return vec4(rgb, clamp(a * windowParams.y, 0.0, 1.0));
}

// Outward physical-space surface gradient (accounting for anisotropic voxel spacing).
vec3 outwardGradientAt(vec3 p, vec3 invSpacing) {
    float gx = sampleAt(p + vec3(1,0,0)) - sampleAt(p - vec3(1,0,0));
    float gy = sampleAt(p + vec3(0,1,0)) - sampleAt(p - vec3(0,1,0));
    float gz = sampleAt(p + vec3(0,0,1)) - sampleAt(p - vec3(0,0,1));
    return -0.5 * vec3(gx * invSpacing.x, gy * invSpacing.y, gz * invSpacing.z);
}

float hash21(vec2 p) {
    vec3 p3 = fract(p.xyx * 0.1031);
    p3 += dot(p3, p3.yzx + 33.33);
    return fract((p3.x + p3.y) * p3.z);
}

void main() {
    ivec2 id = ivec2(gl_GlobalInvocationID.xy);
    if (any(greaterThanEqual(id, ivec2(outputParams.xy)))) return;
    int mode = int(outputParams.w + 0.5);
    int preset = int(extraParams.x + 0.5);
    int flags = int(clipMin.w + 0.5);
    bool clipOn = (flags & 1) != 0;
    bool cutOn = (flags & 2) != 0;
    float stepMm = max(origin.w, 0.05);
    float lower = forwardStep.w;
    float valueScale = windowParams.x;
    vec3 invSpacing = vec3(
        rightStep.w > 1e-4 ? rightStep.w : 1.0,
        upStep.w > 1e-4 ? upStep.w : 1.0,
        clipMax.w > 1e-4 ? clipMax.w : 1.0);

    vec3 dir = forwardStep.xyz;
    vec3 start = origin.xyz + rightStep.xyz * float(id.x) + upStep.xyz * float(id.y);
    start += dir * hash21(vec2(id) + extraParams.w);

    vec3 bmin = vec3(-0.5);
    vec3 bmax = dims.xyz - 0.5;
    if (clipOn) {
        bmin = max(bmin, clipMin.xyz * dims.xyz - 0.5);
        bmax = min(bmax, clipMax.xyz * dims.xyz - 0.5);
    }
    float enter = 0.0;
    float leave = max(floor(dims.w), 1.0);
    if (length(dir) > 1e-6) {
        vec3 inv = mix(vec3(1e8), 1.0 / dir, greaterThan(abs(dir), vec3(1e-8)));
        vec3 t0 = (bmin - start) * inv;
        vec3 t1 = (bmax - start) * inv;
        vec3 lo = min(t0, t1), hi = max(t0, t1);
        enter = max(0.0, max(max(lo.x, lo.y), lo.z));
        float exitBox = min(min(hi.x, hi.y), hi.z);
        if (exitBox < enter) {
            imageStore(dest, id, vec4(vec3(mode == 2 ? 1.0 : 0.0), 1));
            return;
        }
        leave = min(exitBox, leave);
    }

    if (mode != 1) {
        float peak = lower;
        bool hit = false;
        float mid = 0.5 * (enter + leave) + extraParams.z;
        float halfSlab = 0.5 * extraParams.y / max(stepMm, 0.1);
        for (float t = enter; t <= leave; t += 1.0) {
            if (mode == 0 && extraParams.y > 0.1 && abs(t - mid) > halfSlab) continue;
            vec3 p = start + dir * t;
            if (!insideVolume(p) || isCutOut(p, cutOn)) continue;
            float v = sampleAt(p);
            if (v > peak) { peak = v; hit = true; }
        }
        float n = hit ? pow(clamp((peak - lower) * valueScale, 0.0, 1.0), max(windowParams.z, 0.05)) : 0.0;
        vec3 rgb = mode == 2 ? vec3(1.0 - n) : mapColour(n, uint(preset));
        imageStore(dest, id, vec4(rgb, 1));
        return;
    }

    vec3 lightDir = normalize(lightParams.xyz);
    vec3 viewDir = normalize(-dir / invSpacing);
    vec3 fillDir = normalize(viewDir * 0.85 - lightDir * 0.45);
    vec3 halfway = normalize(lightDir + viewDir);
    float cutoffHu = lower + presetCutoffT(preset) / max(valueScale, 1e-9);
    if (preset == 3) cutoffHu = max(cutoffHu, -920.0);
    float gradScale = max(0.12 / max(valueScale, 1e-9), 25.0);

    vec3 acc = vec3(0.0);
    float alpha = 0.0;
    const float kSkip = 4.0;
    bool skipping = true;
    int emptyRun = 0;
    for (float t = enter; t <= leave && alpha < 0.97; ) {
        vec3 p = start + dir * t;
        if (!insideVolume(p) || isCutOut(p, cutOn)) {
            if (skipping) { t += kSkip; continue; }
            ++emptyRun;
            if (emptyRun >= 4) skipping = true;
            t += skipping ? kSkip : 1.0;
            continue;
        }
        float hu = sampleAt(p);
        if (hu < cutoffHu) {
            if (skipping) { t += kSkip; continue; }
            ++emptyRun;
            if (emptyRun >= 4) skipping = true;
            t += skipping ? kSkip : 1.0;
            continue;
        }
        if (skipping) {
            skipping = false;
            emptyRun = 0;
            t = max(enter, t - (kSkip - 1.0));
            continue;
        }

        emptyRun = 0;
        vec4 tf = transferFunction(clamp((hu - lower) * valueScale, 0.0, 1.0), preset);
        float aRef = clamp(tf.a, 0.0, 0.9995);
        float a = 1.0 - pow(1.0 - aRef, stepMm);
        if (a > 0.002) {
            bool fovBorder = false;
            if (preset == 3) {
                fovBorder = (sampleAt(p + vec3(1.5, 0.0, 0.0)) < -1400.0 ||
                             sampleAt(p - vec3(1.5, 0.0, 0.0)) < -1400.0 ||
                             sampleAt(p + vec3(0.0, 1.5, 0.0)) < -1400.0 ||
                             sampleAt(p - vec3(0.0, 1.5, 0.0)) < -1400.0);
            }
            if (!fovBorder) {
                vec3 g = outwardGradientAt(p, invSpacing);
                float gLen = length(g);
                vec3 normal = gLen > 1e-4 ? (g / gLen) : viewDir;
                float surf = clamp(gLen / gradScale, 0.15, 1.0);
                float diff = clamp(dot(normal, lightDir), 0.0, 1.0);
                float fill = clamp(dot(normal, fillDir), 0.0, 1.0) * 0.26;
                float spec = pow(clamp(dot(normal, halfway), 0.0, 1.0), 48.0) * surf;
                float rim = pow(1.0 - clamp(dot(normal, viewDir), 0.0, 1.0), 3.0) * 0.14 * surf;
                vec3 shaded;
                if (preset == 3) {
                    a *= mix(0.32, 1.40, surf);
                    float airwayRim = pow(1.0 - abs(dot(normal, viewDir)), 1.8) * 0.42 * surf;
                    shaded = tf.rgb * (0.62 + 0.48 * (diff + fill) + airwayRim) +
                             vec3(0.60, 0.98, 1.00) * (0.18 * spec);
                } else {
                    shaded = tf.rgb * (windowParams.w + lightParams.w * (diff + fill) + rim) +
                             vec3(1.0, 0.98, 0.95) * (outputParams.z * spec);
                }
                acc += (1.0 - alpha) * a * shaded;
                alpha += (1.0 - alpha) * a;
            }
        }
        t += 1.0;
    }
    imageStore(dest, id, vec4(acc, 1));
}
)glsl";


// Progressive Monte Carlo volumetric path tracer (Cinematic Rendering).
// Port of kCinematicShaderSource in native/src/trace_shader.hpp.
constexpr char cinematicSource[] = R"glsl(
layout(local_size_x=8, local_size_y=8) in;
layout(binding=0) uniform sampler3D volume;
layout(binding=1) uniform sampler3D cutMask;
layout(rgba32f, binding=0) writeonly uniform image2D dest;
layout(rgba32f, binding=1) uniform image2D accum;
layout(binding=2) uniform sampler3D lightVolume;
layout(std140, binding=0) uniform TraceParams {
    vec4 dims, origin, rightStep, upStep, forwardStep;
    vec4 windowParams, lightParams, outputParams, extraParams;
    vec4 clipMin, clipMax;
};

const float kPi = 3.14159265359;
const float kInvPi = 0.31830988618;

uint pcgHash(uint v) {
    uint state = v * 747796405u + 2891336453u;
    uint word = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;
    return (word >> 22u) ^ word;
}

float rand01(inout uint rng) {
    rng = pcgHash(rng);
    return float(rng & 0x00FFFFFFu) * (1.0 / 16777216.0);
}

bool insideVolume(vec3 p) {
    return all(greaterThanEqual(p, vec3(-0.5))) && all(lessThanEqual(p, dims.xyz - 0.5));
}

float sampleAt(vec3 p) {
    return textureLod(volume, (p + 0.5) / dims.xyz, 0.0).r;
}

bool isCutOut(vec3 p, bool cutOn) {
    if (!cutOn) return false;
    return textureLod(cutMask, (p + 0.5) / dims.xyz, 0.0).r < 0.5;
}

float halton(uint idx, uint base) {
    float f = 1.0;
    float r = 0.0;
    uint i = idx + 1u;
    for (int k = 0; k < 12; ++k) {
        if (i == 0u) break;
        f /= float(base);
        r += f * float(i % base);
        i /= base;
    }
    return r;
}

vec3 outwardGradientAt(vec3 p, vec3 invSpacing) {
    const float h = 1.25;
    float gx = sampleAt(p + vec3(h, 0.0, 0.0)) - sampleAt(p - vec3(h, 0.0, 0.0));
    float gy = sampleAt(p + vec3(0.0, h, 0.0)) - sampleAt(p - vec3(0.0, h, 0.0));
    float gz = sampleAt(p + vec3(0.0, 0.0, h)) - sampleAt(p - vec3(0.0, 0.0, h));
    return (-0.5 / h) * vec3(gx * invSpacing.x, gy * invSpacing.y, gz * invSpacing.z);
}

bool intersectBox(vec3 ro, vec3 rd, vec3 bmin, vec3 bmax, out float t0, out float t1) {
    vec3 inv = vec3(abs(rd.x) > 1e-8 ? 1.0 / rd.x : 1e8,
                    abs(rd.y) > 1e-8 ? 1.0 / rd.y : 1e8,
                    abs(rd.z) > 1e-8 ? 1.0 / rd.z : 1e8);
    vec3 tmin = (bmin - ro) * inv;
    vec3 tmax = (bmax - ro) * inv;
    vec3 tsmall = min(tmin, tmax);
    vec3 tbig = max(tmin, tmax);
    t0 = max(max(tsmall.x, tsmall.y), tsmall.z);
    t1 = min(min(tbig.x, tbig.y), tbig.z);
    return t1 >= max(t0, 0.0);
}

void buildBasis(vec3 n, out vec3 t, out vec3 b) {
    vec3 up = abs(n.z) < 0.999 ? vec3(0.0, 0.0, 1.0) : vec3(1.0, 0.0, 0.0);
    t = normalize(cross(up, n));
    b = cross(n, t);
}

vec3 sampleCone(vec3 dir, float cosMax, inout uint rng) {
    float u1 = rand01(rng);
    float u2 = rand01(rng);
    float cosTheta = mix(cosMax, 1.0, u1);
    float sinTheta = sqrt(max(0.0, 1.0 - cosTheta * cosTheta));
    float phi = 2.0 * kPi * u2;
    vec3 t, b;
    buildBasis(dir, t, b);
    return normalize(t * (cos(phi) * sinTheta) + b * (sin(phi) * sinTheta) + dir * cosTheta);
}

vec3 sampleCosineHemisphere(vec3 n, inout uint rng) {
    float u1 = rand01(rng);
    float u2 = rand01(rng);
    float r = sqrt(u1);
    float phi = 2.0 * kPi * u2;
    float x = r * cos(phi);
    float y = r * sin(phi);
    float z = sqrt(max(0.0, 1.0 - u1));
    vec3 t, b;
    buildBasis(n, t, b);
    return normalize(t * x + b * y + n * z);
}

float hgPhase(float cosTheta, float g) {
    float g2 = g * g;
    float denom = max(1.0 + g2 - 2.0 * g * cosTheta, 1e-4);
    return (1.0 - g2) / (4.0 * kPi * denom * sqrt(denom));
}

vec3 sampleHG(vec3 wi, float g, inout uint rng) {
    float u1 = rand01(rng);
    float u2 = rand01(rng);
    float cosTheta;
    if (abs(g) < 1e-3) {
        cosTheta = 1.0 - 2.0 * u1;
    } else {
        float sq = (1.0 - g * g) / (1.0 - g + 2.0 * g * u1);
        cosTheta = (1.0 + g * g - sq * sq) / (2.0 * g);
    }
    cosTheta = clamp(cosTheta, -1.0, 1.0);
    float sinTheta = sqrt(max(0.0, 1.0 - cosTheta * cosTheta));
    float phi = 2.0 * kPi * u2;
    vec3 t, b;
    buildBasis(wi, t, b);
    return normalize(t * (cos(phi) * sinTheta) + b * (sin(phi) * sinTheta) + wi * cosTheta);
}

struct CinMat {
    vec3 albedo;
    float density;
    float rough;
    float spec;
};

CinMat cinematicTF(float t, int preset) {
    CinMat m;
    m.albedo = vec3(0.0);
    m.density = 0.0;
    m.rough = 0.45;
    m.spec = 0.25;
    t = clamp(t, 0.0, 1.0);

    if (preset <= 0) {
        if (t < 0.42) return m;
        if (t < 0.56) {
            float u = (t - 0.42) / 0.14;
            m.density = 0.55 * u * u;
            m.albedo = mix(vec3(0.76, 0.62, 0.46), vec3(0.92, 0.86, 0.74), u);
            m.rough = 0.34;
            m.spec = 0.35;
        } else {
            float u = (t - 0.56) / 0.44;
            m.density = 0.55 + 0.45 * u;
            m.albedo = mix(vec3(0.92, 0.86, 0.74), vec3(0.98, 0.96, 0.91), u);
            m.rough = 0.24;
            m.spec = 0.45;
        }
    } else if (preset == 1) { // Angio / CTA
        if (t < 0.33) return m;
        if (t < 0.44) {
            float u = (t - 0.33) / 0.11;
            m.density = 0.08 * u * u;
            m.albedo = mix(vec3(0.58, 0.11, 0.09), vec3(0.86, 0.24, 0.16), u);
            m.rough = 0.34;
            m.spec = 0.35;
        } else if (t < 0.68) {
            float u = (t - 0.44) / 0.24;
            m.density = 0.08 + 0.78 * u;
            m.albedo = mix(vec3(0.96, 0.24, 0.16), vec3(1.00, 0.82, 0.68), u);
            m.rough = 0.16;
            m.spec = 0.68;
        } else {
            float u = (t - 0.68) / 0.32;
            m.density = 0.86 + 0.14 * u;
            m.albedo = mix(vec3(0.94, 0.89, 0.80), vec3(0.98, 0.96, 0.91), u);
            m.rough = 0.34;
            m.spec = 0.28;
        }
    } else if (preset == 2) {
        if (t < 0.26) return m;
        if (t < 0.54) {
            float u = (t - 0.26) / 0.28;
            m.density = 0.42 * u * u;
            m.albedo = mix(vec3(0.66, 0.24, 0.20), vec3(0.88, 0.56, 0.45), u);
            m.rough = 0.38;
            m.spec = 0.30;
        } else {
            float u = (t - 0.54) / 0.46;
            m.density = 0.42 + 0.52 * u;
            m.albedo = mix(vec3(0.88, 0.56, 0.45), vec3(0.97, 0.92, 0.84), u);
            m.rough = 0.28;
            m.spec = 0.40;
        }
    } else if (preset == 3) { // Airways / Lungs (band-pass)
        if (t < 0.12 || t >= 0.90) return m;
        if (t < 0.52) {
            float u = (t - 0.12) / 0.40;
            m.density = 0.075 * u * u;
            m.albedo = mix(vec3(0.10, 0.68, 0.78), vec3(0.28, 0.92, 0.95), u);
            m.rough = 0.42;
            m.spec = 0.22;
        } else if (t < 0.76) {
            float u = (t - 0.52) / 0.24;
            m.density = 0.075 + 0.105 * u;
            m.albedo = mix(vec3(0.28, 0.92, 0.95), vec3(0.54, 1.00, 1.00), u);
            m.rough = 0.30;
            m.spec = 0.32;
        } else {
            float u = (t - 0.76) / 0.14;
            m.density = 0.18 * (1.0 - u) * (1.0 - u);
            m.albedo = mix(vec3(0.54, 1.00, 1.00), vec3(0.18, 0.74, 0.82), u);
            m.rough = 0.38;
            m.spec = 0.18;
        }
    } else if (preset == 4) {
        if (t < 0.21) return m;
        if (t < 0.46) {
            float u = (t - 0.21) / 0.25;
            m.density = 0.58 * u * u;
            m.albedo = mix(vec3(0.78, 0.52, 0.40), vec3(0.93, 0.75, 0.63), u);
            m.rough = 0.40;
            m.spec = 0.24;
        } else {
            float u = (t - 0.46) / 0.54;
            m.density = 0.58 + 0.38 * u;
            m.albedo = mix(vec3(0.93, 0.75, 0.63), vec3(0.98, 0.91, 0.83), u);
            m.rough = 0.35;
            m.spec = 0.28;
        }
    } else { // Brain (3D T1 MRI after skull-strip)
        if (t < 0.22) return m;
        if (t < 0.50) {
            float u = (t - 0.22) / 0.28;
            m.density = 0.78 * u * u;
            m.albedo = mix(vec3(0.80, 0.58, 0.52), vec3(0.90, 0.74, 0.67), u);
            m.rough = 0.32;
            m.spec = 0.32;
        } else if (t < 0.85) {
            float u = (t - 0.50) / 0.35;
            m.density = 0.78 + 0.18 * u;
            m.albedo = mix(vec3(0.90, 0.74, 0.67), vec3(0.97, 0.92, 0.87), u);
            m.rough = 0.28;
            m.spec = 0.36;
        } else {
            float u = (t - 0.85) / 0.15;
            m.density = 0.96 + 0.04 * u;
            m.albedo = mix(vec3(0.97, 0.92, 0.87), vec3(0.99, 0.96, 0.92), u);
            m.rough = 0.30;
            m.spec = 0.32;
        }
    }
    return m;
}

float ratioTransmittance(vec3 roMm, vec3 rdMm, vec3 bminMm, vec3 bmaxMm,
                         vec3 invSpacing, float sigmaMax, float lower, float valueScale,
                         int preset, bool cutOn, inout uint rng) {
    float t0, t1;
    if (!intersectBox(roMm, rdMm, bminMm, bmaxMm, t0, t1)) return 1.0;
    float t = max(t0, 0.0);
    float T = 1.0;
    for (int step = 0; step < 64; ++step) {
        t -= log(max(rand01(rng), 1e-6)) / sigmaMax;
        if (t >= t1) break;
        vec3 pIdx = (roMm + rdMm * t) * invSpacing;
        if (!insideVolume(pIdx) || isCutOut(pIdx, cutOn)) continue;
        float rawVal = sampleAt(pIdx);
        if (preset == 3 && rawVal < -920.0) continue;
        float tNorm = clamp((rawVal - lower) * valueScale, 0.0, 1.0);
        CinMat m = cinematicTF(tNorm, preset);
        T *= (1.0 - m.density);
        if (T < 0.01) return 0.0;
    }
    return T;
}

vec3 acesToneMap(vec3 x) {
    const float a = 2.51;
    const float b = 0.03;
    const float c = 2.43;
    const float d = 0.59;
    const float e = 0.14;
    return clamp((x * (a * x + b)) / (x * (c * x + d) + e), 0.0, 1.0);
}

void main() {
    ivec2 id = ivec2(gl_GlobalInvocationID.xy);
    int outW = int(outputParams.x);
    int outH = int(outputParams.y);
    if (id.x >= outW || id.y >= outH) return;

    float lower = forwardStep.w;
    float valueScale = windowParams.x;
    float opacityScale = clamp(windowParams.y, 0.15, 2.0);
    int preset = int(extraParams.x + 0.5);
    float sampleOffset = extraParams.y;
    int sppThisPass = clamp(int(extraParams.z + 0.5), 1, 8);
    uint passSeed = uint(extraParams.w + 0.5);
    int flags = int(clipMin.w + 0.5);
    bool clipOn = (flags & 1) != 0;
    bool cutOn = (flags & 2) != 0;

    vec3 invSpacing = vec3(
        rightStep.w > 1e-4 ? rightStep.w : 1.0,
        upStep.w > 1e-4 ? upStep.w : 1.0,
        clipMax.w > 1e-4 ? clipMax.w : 1.0);
    vec3 spacing = 1.0 / invSpacing;
    float voxelMm = max(min(spacing.x, min(spacing.y, spacing.z)), 0.25);
    float volDiagMm = max(length(dims.xyz * spacing), 1.0);
    float sigmaMax = min(0.65 / voxelMm, 210.0 / volDiagMm) * opacityScale;

    vec3 bminIdx = vec3(-0.5);
    vec3 bmaxIdx = dims.xyz - 0.5;
    if (clipOn) {
        bminIdx = max(bminIdx, clipMin.xyz * dims.xyz - 0.5);
        bmaxIdx = min(bmaxIdx, clipMax.xyz * dims.xyz - 0.5);
    }
    vec3 bminMm = bminIdx * spacing;
    vec3 bmaxMm = bmaxIdx * spacing;

    vec3 camFwd = normalize(forwardStep.xyz * spacing);
    vec3 camRight = normalize(rightStep.xyz * spacing);
    vec3 camUp = normalize(-upStep.xyz * spacing);

    // Volume-fixed studio rig (default view), supplied by the host.
    vec3 keyDir = normalize(lightParams.xyz);
    vec3 rimDir = normalize(vec3(lightParams.w, windowParams.z, windowParams.w));
    vec3 keyRad = vec3(4.2, 3.85, 3.4);
    vec3 rimRad = vec3(1.8, 2.15, 2.75);

    // Interactive Cinematic: deterministic single-pass shaded ray march using the
    // precomputed 3D light volume (no Monte Carlo noise, full resolution).
    // Signalled by extraParams.y (sample offset) = -1.
    if (sampleOffset < -0.5) {
        float t0, t1;
        vec3 roMm = (origin.xyz + rightStep.xyz * float(id.x) + upStep.xyz * float(id.y)) * spacing;
        vec3 rdMm = camFwd;
        if (!intersectBox(roMm, rdMm, bminMm, bmaxMm, t0, t1)) {
            imageStore(dest, id, vec4(0.0, 0.0, 0.0, 1.0));
            return;
        }
        float stepMm = max(origin.w, 0.05);
        float tStart = max(t0, 0.0);
        int maxSteps = clamp(int(dims.w), 1, 2048);
        vec3 wo = -rdMm;
        vec3 acc = vec3(0, 0, 0);
        float alpha = 0.0;
        for (int i = 0; i < maxSteps; ++i) {
            float t = tStart + (float(i) + 0.5) * stepMm;
            if (t >= t1) break;
            vec3 posMm = roMm + rdMm * t;
            vec3 posIdx = posMm * invSpacing;
            if (!insideVolume(posIdx) || isCutOut(posIdx, cutOn)) continue;
            float rawVal = sampleAt(posIdx);
            if (preset == 3 && rawVal < -920.0) continue;
            float tNorm = clamp((rawVal - lower) * valueScale, 0.0, 1.0);
            CinMat mat = cinematicTF(tNorm, preset);
            if (mat.density <= 0.0) continue;
            if (preset == 3 &&
                (sampleAt(posIdx + vec3(1.5, 0.0, 0.0)) < -1400.0 ||
                 sampleAt(posIdx - vec3(1.5, 0.0, 0.0)) < -1400.0 ||
                 sampleAt(posIdx + vec3(0.0, 1.5, 0.0)) < -1400.0 ||
                 sampleAt(posIdx - vec3(0.0, 1.5, 0.0)) < -1400.0)) {
                continue;
            }
            float a = 1.0 - exp(-sigmaMax * mat.density * stepMm);
            if (a < 0.002) continue;

            vec3 g = outwardGradientAt(posIdx, invSpacing);
            float gLen = length(g);
            float surfBlend = smoothstep(0.06, 0.32, gLen * valueScale * voxelMm);
            vec3 N = gLen > 1e-5 ? (g / gLen) : wo;
            if (dot(N, wo) < 0.0) N = -N;

            vec4 lv = textureLod(lightVolume, (posIdx + 0.5) / dims.xyz, 0.0);
            float keyT = lv.r;
            float fillT = lv.g;
            float ao = lv.b;
            float sss = lv.a;

            float ndlKey = clamp(dot(N, keyDir), 0.0, 1.0);
            float ndlFill = clamp(dot(N, rimDir), 0.0, 1.0);
            vec3 Hk = normalize(wo + keyDir);
            vec3 Hf = normalize(wo + rimDir);
            float shininess = mix(12.0, 96.0, 1.0 - mat.rough);
            float specNorm = (shininess + 2.0) / (8.0 * kPi);
            float specKey = specNorm * pow(clamp(dot(N, Hk), 0.0, 1.0), shininess) * ndlKey;
            float specFill = specNorm * pow(clamp(dot(N, Hf), 0.0, 1.0), shininess) * ndlFill;

            // Surface response (same BRDF terms as the static NEE pass).
            vec3 surfDiff = mat.albedo * kInvPi * (keyRad * ndlKey * keyT + rimRad * ndlFill * fillT);
            vec3 surfSpec = vec3(1.0, 0.98, 0.95) * mat.spec * (keyRad * specKey * keyT + rimRad * specFill * fillT);
            // Volume response (HG phase toward the lights).
            vec3 volDiff = mat.albedo * (keyRad * hgPhase(dot(rdMm, keyDir), 0.35) * keyT +
                                           rimRad * hgPhase(dot(rdMm, rimDir), 0.35) * fillT);
            vec3 direct = mix(volDiff, surfDiff + surfSpec, surfBlend);

            // Ambient / multiple scattering: sky-like fill from above, crevice AO, warm subsurface.
            float hemi = 0.5 + 0.5 * dot(N, rimDir);
            vec3 ambient = mat.albedo * ao * (0.30 + 0.22 * hemi) * vec3(0.86, 0.88, 0.94);
            vec3 scatter = mat.albedo * vec3(1.0, 0.78, 0.62) * (0.55 * sss * (0.35 + 0.65 * (1.0 - keyT)) * ao);
            float rim = pow(1.0 - clamp(dot(N, wo), 0.0, 1.0), 3.0) * 0.16 * surfBlend;
            vec3 rimCol = rimRad * rim * mix(0.35, 1.0, fillT);

            vec3 shaded = direct + ambient + scatter + rimCol;
            acc += (1.0 - alpha) * a * shaded;
            alpha += (1.0 - alpha) * a;
            if (alpha > 0.985) break;
        }
        vec3 hdrI = min(acc, vec3(12.0, 12.0, 12.0)) * 1.25;
        vec3 mappedI = acesToneMap(hdrI);
        vec3 srgbI = pow(max(mappedI, vec3(0.0)), vec3(1.0 / 2.2));
        imageStore(dest, id, vec4(srgbI, 1.0));
        return;
    }


    vec4 acc = (sampleOffset < 0.5) ? vec4(0.0) : imageLoad(accum, id);

    uint cpSeed = pcgHash(uint(id.x) * 73856093u ^ uint(id.y) * 19349663u ^ 0x517CC1B7u);
    float cpX = rand01(cpSeed);
    float cpY = rand01(cpSeed);

    vec3 passSum = vec3(0.0);
    for (int s = 0; s < sppThisPass; ++s) {
        uint rng = pcgHash(uint(id.x) * 1973u ^ uint(id.y) * 9277u ^ (passSeed * 26699u + uint(s) * 31847u) ^ 0x9E3779B9u);
        uint sampleIdx = uint(max(sampleOffset, 0.0)) + uint(s);
        float jx = fract(halton(sampleIdx, 2u) + cpX) - 0.5;
        float jy = fract(halton(sampleIdx, 3u) + cpY) - 0.5;
        vec3 pixIdx = origin.xyz + rightStep.xyz * (float(id.x) + jx) + upStep.xyz * (float(id.y) + jy);
        vec3 roMm = pixIdx * spacing;
        vec3 rdMm = camFwd;

        vec3 throughput = vec3(1.0);
        vec3 rad = vec3(0.0);

        for (int bounce = 0; bounce < 4; ++bounce) {
            float t0, t1;
            if (!intersectBox(roMm, rdMm, bminMm, bmaxMm, t0, t1)) {
                if (bounce > 0) {
                    vec3 env = mix(vec3(0.06, 0.07, 0.09), vec3(0.28, 0.30, 0.34),
                                   clamp(0.5 + 0.5 * dot(rdMm, camUp), 0.0, 1.0));
                    rad += throughput * env;
                }
                break;
            }

            float t = max(t0, 0.0);
            bool scattered = false;
            vec3 posMm = roMm;
            vec3 posIdx = vec3(0.0);
            CinMat mat;
            mat.albedo = vec3(0.0);
            mat.density = 0.0;
            mat.rough = 0.45;
            mat.spec = 0.25;

            for (int w = 0; w < 256; ++w) {
                t -= log(max(rand01(rng), 1e-6)) / sigmaMax;
                if (t >= t1) break;
                posMm = roMm + rdMm * t;
                posIdx = posMm * invSpacing;
                if (!insideVolume(posIdx) || isCutOut(posIdx, cutOn)) continue;
                float rawVal = sampleAt(posIdx);
                if (preset == 3 && rawVal < -920.0) continue;
                float tNorm = clamp((rawVal - lower) * valueScale, 0.0, 1.0);
                mat = cinematicTF(tNorm, preset);
                if (mat.density > 0.0 && rand01(rng) < mat.density) {
                    scattered = true;
                    break;
                }
            }

            if (!scattered) {
                if (bounce > 0) {
                    vec3 env = mix(vec3(0.06, 0.07, 0.09), vec3(0.28, 0.30, 0.34),
                                   clamp(0.5 + 0.5 * dot(rdMm, camUp), 0.0, 1.0));
                    rad += throughput * env;
                }
                break;
            }

            vec3 g = outwardGradientAt(posIdx, invSpacing);
            float gLen = length(g);
            float surfBlend = smoothstep(0.06, 0.32, gLen * valueScale * voxelMm);
            vec3 wo = -rdMm;
            vec3 N = gLen > 1e-5 ? (g / gLen) : wo;
            if (dot(N, wo) < 0.0) N = -N;

            float pickKey = rand01(rng) < 0.65 ? 1.0 : 0.0;
            vec3 lCenter = pickKey > 0.5 ? keyDir : rimDir;
            float cosCone = pickKey > 0.5 ? 0.975 : 0.955;
            vec3 lRad = pickKey > 0.5 ? keyRad : rimRad;
            float pickPdf = pickKey > 0.5 ? 0.65 : 0.35;
            vec3 wi = sampleCone(lCenter, cosCone, rng);

            float Tshadow = ratioTransmittance(posMm + wi * (0.6 * voxelMm), wi, bminMm, bmaxMm,
                                               invSpacing, sigmaMax, lower, valueScale,
                                               preset, cutOn, rng);
            if (Tshadow > 0.001) {
                float ndl = max(dot(N, wi), 0.0);
                vec3 H = normalize(wo + wi);
                float shininess = mix(12.0, 96.0, 1.0 - mat.rough);
                float specLobe = ((shininess + 2.0) / (8.0 * kPi)) * pow(max(dot(N, H), 0.0), shininess) * ndl;
                vec3 surfVal = mat.albedo * (ndl * kInvPi) + vec3(1.0, 0.98, 0.95) * (mat.spec * specLobe);
                vec3 volVal = mat.albedo * hgPhase(dot(rdMm, wi), 0.35);
                vec3 fVal = mix(volVal, surfVal, surfBlend);
                rad += throughput * lRad * Tshadow * fVal / pickPdf;
            }

            vec3 newDir;
            if (rand01(rng) < surfBlend) {
                float specProb = 0.25 * mat.spec;
                if (rand01(rng) < specProb) {
                    vec3 refl = reflect(-wo, N);
                    float cosRough = mix(0.995, 0.72, mat.rough * mat.rough);
                    newDir = sampleCone(refl, cosRough, rng);
                    if (dot(newDir, N) <= 0.0) newDir = sampleCosineHemisphere(N, rng);
                    throughput *= mix(vec3(1.0), mat.albedo, 0.25);
                } else {
                    newDir = sampleCosineHemisphere(N, rng);
                    throughput *= mat.albedo;
                }
            } else {
                newDir = sampleHG(rdMm, 0.35, rng);
                throughput *= mat.albedo;
            }

            if (bounce >= 1) {
                float pSurv = clamp(max(throughput.r, max(throughput.g, throughput.b)), 0.10, 0.92);
                if (rand01(rng) > pSurv) break;
                throughput /= pSurv;
            }

            roMm = posMm + newDir * (0.65 * voxelMm);
            rdMm = newDir;
        }

        passSum += min(rad, vec3(12.0));
    }

    acc.rgb += passSum;
    acc.a += float(sppThisPass);
    imageStore(accum, id, acc);

    vec3 hdr = (acc.rgb / max(acc.a, 1.0)) * 1.25;
    vec3 mapped = acesToneMap(hdr);
    vec3 srgb = pow(max(mapped, vec3(0.0)), vec3(1.0 / 2.2));
    imageStore(dest, id, vec4(srgb, 1.0));
}
)glsl";


// Gentle 3x3 edge-preserving bilateral denoise pass on the accumulated Cinematic buffer.
constexpr char cinematicDenoiseSource[] = R"glsl(
layout(local_size_x=8, local_size_y=8) in;
layout(rgba32f, binding=0) writeonly uniform image2D dest;
layout(rgba32f, binding=1) readonly uniform image2D accum;
layout(std140, binding=0) uniform TraceParams {
    vec4 dims, origin, rightStep, upStep, forwardStep;
    vec4 windowParams, lightParams, outputParams, extraParams;
    vec4 clipMin, clipMax;
};

vec3 acesToneMap(vec3 x) {
    const float a = 2.51, b = 0.03, c = 2.43, d = 0.59, e = 0.14;
    return clamp((x * (a * x + b)) / (x * (c * x + d) + e), 0.0, 1.0);
}

vec3 evalTone(vec4 acc) {
    vec3 hdr = (acc.rgb / max(acc.a, 1.0)) * 1.25;
    vec3 mapped = acesToneMap(hdr);
    return pow(max(mapped, vec3(0.0)), vec3(1.0 / 2.2));
}

void main() {
    ivec2 id = ivec2(gl_GlobalInvocationID.xy);
    int outW = int(outputParams.x);
    int outH = int(outputParams.y);
    if (id.x >= outW || id.y >= outH) return;

    vec4 centerAcc = imageLoad(accum, id);
    vec3 center = evalTone(centerAcc);
    float spp = max(centerAcc.a, 1.0);

    float sigmaR = mix(0.13, 0.048, clamp((spp - 16.0) / 240.0, 0.0, 1.0));
    float invTwoSigmaR2 = 0.5 / max(sigmaR * sigmaR, 1e-5);

    vec3 sum = vec3(0.0);
    float wSum = 0.0;
    for (int dy = -1; dy <= 1; ++dy) {
        int ny = clamp(id.y + dy, 0, outH - 1);
        for (int dx = -1; dx <= 1; ++dx) {
            int nx = clamp(id.x + dx, 0, outW - 1);
            vec3 nb = evalTone(imageLoad(accum, ivec2(nx, ny)));
            vec3 diff = nb - center;
            float dist2 = dot(diff, diff);
            float wSpatial = (dx == 0 && dy == 0) ? 1.0 : ((dx == 0 || dy == 0) ? 0.60 : 0.36);
            float w = wSpatial * exp(-dist2 * invTwoSigmaR2);
            sum += nb * w;
            wSum += w;
        }
    }

    imageStore(dest, id, vec4(sum / max(wSum, 1e-5), 1.0));
}
)glsl";


// Precomputed 3D light / shadow / AO volume for interactive Cinematic Rendering.
// Port of kLightVolumeShaderSource in native/src/trace_shader.hpp.
constexpr char lightVolumeSource[] = R"glsl(
layout(local_size_x=4, local_size_y=4, local_size_z=4) in;
layout(std140, binding=0) uniform TraceParams {
    vec4 dims, origin, rightStep, upStep, forwardStep;
    vec4 windowParams, lightParams, outputParams, extraParams;
    vec4 clipMin, clipMax;
};

layout(binding=0) uniform sampler3D volume;
layout(binding=1) uniform sampler3D cutMask;
layout(rgba8, binding=0) writeonly uniform image3D lightVolume;

bool insideVolume(vec3 index)
{
    return index.x >= -0.5 && index.y >= -0.5 && index.z >= -0.5 &&
           index.x <= dims.x - 0.5 && index.y <= dims.y - 0.5 && index.z <= dims.z - 0.5;
}

float sampleAt(vec3 index)
{
    vec3 uv = (index + 0.5) / dims.xyz;
    return textureLod(volume, uv, 0.0).r;
}

bool isCutOut(vec3 index, bool cutOn)
{
    if (!cutOn) return false;
    vec3 uv = (index + 0.5) / dims.xyz;
    return textureLod(cutMask, uv, 0.0).r < 0.5;
}

bool intersectBox(vec3 ro, vec3 rd, vec3 bmin, vec3 bmax, out float t0, out float t1)
{
    vec3 inv = vec3(abs(rd.x) > 1e-8 ? 1.0 / rd.x : 1e8,
                        abs(rd.y) > 1e-8 ? 1.0 / rd.y : 1e8,
                        abs(rd.z) > 1e-8 ? 1.0 / rd.z : 1e8);
    vec3 tmin = (bmin - ro) * inv;
    vec3 tmax = (bmax - ro) * inv;
    vec3 tsmall = min(tmin, tmax);
    vec3 tbig = max(tmin, tmax);
    t0 = max(max(tsmall.x, tsmall.y), tsmall.z);
    t1 = min(min(tbig.x, tbig.y), tbig.z);
    return t1 >= max(t0, 0.0);
}

struct CinMat {
    vec3 albedo;
    float density;
    float rough;
    float spec;
};

CinMat cinematicTF(float t, int preset)
{
    CinMat m;
    m.albedo = vec3(0, 0, 0);
    m.density = 0.0;
    m.rough = 0.45;
    m.spec = 0.25;
    t = clamp(t, 0.0, 1.0);

    if (preset <= 0) {
        // Bone (ivory cortical bone + subtle warm deep tissue)
        if (t < 0.42) return m;
        if (t < 0.56) {
            float u = (t - 0.42) / 0.14;
            m.density = 0.55 * u * u;
            m.albedo = mix(vec3(0.76, 0.62, 0.46), vec3(0.92, 0.86, 0.74), u);
            m.rough = 0.34;
            m.spec = 0.35;
        } else {
            float u = (t - 0.56) / 0.44;
            m.density = 0.55 + 0.45 * u;
            m.albedo = mix(vec3(0.92, 0.86, 0.74), vec3(0.98, 0.96, 0.91), u);
            m.rough = 0.24;
            m.spec = 0.45;
        }
    } else if (preset == 1) {
        // Angio / CTA: zero headrest (< +127 HU), faint translucent deep crimson tissue,
        // high-contrast glossy luminous arteries, clean matte-ivory cortical bone.
        if (t < 0.33) return m;
        if (t < 0.44) {
            float u = (t - 0.33) / 0.11;
            m.density = 0.08 * u * u;
            m.albedo = mix(vec3(0.58, 0.11, 0.09), vec3(0.86, 0.24, 0.16), u);
            m.rough = 0.34;
            m.spec = 0.35;
        } else if (t < 0.68) {
            float u = (t - 0.44) / 0.24;
            m.density = 0.08 + 0.78 * u;
            m.albedo = mix(vec3(0.96, 0.24, 0.16), vec3(1.00, 0.82, 0.68), u);
            m.rough = 0.16;
            m.spec = 0.68;
        } else {
            float u = (t - 0.68) / 0.32;
            m.density = 0.86 + 0.14 * u;
            m.albedo = mix(vec3(0.94, 0.89, 0.80), vec3(0.98, 0.96, 0.91), u);
            m.rough = 0.34;
            m.spec = 0.28;
        }
    } else if (preset == 2) {
        // Soft Tissue / Organs
        if (t < 0.26) return m;
        if (t < 0.54) {
            float u = (t - 0.26) / 0.28;
            m.density = 0.42 * u * u;
            m.albedo = mix(vec3(0.66, 0.24, 0.20), vec3(0.88, 0.56, 0.45), u);
            m.rough = 0.38;
            m.spec = 0.30;
        } else {
            float u = (t - 0.54) / 0.46;
            m.density = 0.42 + 0.52 * u;
            m.albedo = mix(vec3(0.88, 0.56, 0.45), vec3(0.97, 0.92, 0.84), u);
            m.rough = 0.28;
            m.spec = 0.40;
        }
    } else if (preset == 3) {
        // Airways / Lungs (band-pass): crisp translucent cyan airways & vessels, transparent chest wall.
        if (t < 0.12 || t >= 0.90) return m;
        if (t < 0.52) {
            float u = (t - 0.12) / 0.40;
            m.density = 0.075 * u * u;
            m.albedo = mix(vec3(0.10, 0.68, 0.78), vec3(0.28, 0.92, 0.95), u);
            m.rough = 0.42;
            m.spec = 0.22;
        } else if (t < 0.76) {
            float u = (t - 0.52) / 0.24;
            m.density = 0.075 + 0.105 * u;
            m.albedo = mix(vec3(0.28, 0.92, 0.95), vec3(0.54, 1.00, 1.00), u);
            m.rough = 0.30;
            m.spec = 0.32;
        } else {
            float u = (t - 0.76) / 0.14;
            m.density = 0.18 * (1.0 - u) * (1.0 - u);
            m.albedo = mix(vec3(0.54, 1.00, 1.00), vec3(0.18, 0.74, 0.82), u);
            m.rough = 0.38;
            m.spec = 0.18;
        }
    } else if (preset == 4) {
        // Skin / Surface
        if (t < 0.21) return m;
        if (t < 0.46) {
            float u = (t - 0.21) / 0.25;
            m.density = 0.58 * u * u;
            m.albedo = mix(vec3(0.78, 0.52, 0.40), vec3(0.93, 0.75, 0.63), u);
            m.rough = 0.40;
            m.spec = 0.24;
        } else {
            float u = (t - 0.46) / 0.54;
            m.density = 0.58 + 0.38 * u;
            m.albedo = mix(vec3(0.93, 0.75, 0.63), vec3(0.98, 0.91, 0.83), u);
            m.rough = 0.35;
            m.spec = 0.28;
        }
    } else {
        // Brain (3D T1 MRI after skull-strip: crisp sulci/gyri, warm pinkish-beige cortex, pale cream WM)
        if (t < 0.22) return m;
        if (t < 0.50) {
            float u = (t - 0.22) / 0.28;
            m.density = 0.78 * u * u;
            m.albedo = mix(vec3(0.80, 0.58, 0.52), vec3(0.90, 0.74, 0.67), u);
            m.rough = 0.32;
            m.spec = 0.32;
        } else if (t < 0.85) {
            float u = (t - 0.50) / 0.35;
            m.density = 0.78 + 0.18 * u;
            m.albedo = mix(vec3(0.90, 0.74, 0.67), vec3(0.97, 0.92, 0.87), u);
            m.rough = 0.28;
            m.spec = 0.36;
        } else {
            float u = (t - 0.85) / 0.15;
            m.density = 0.96 + 0.04 * u;
            m.albedo = mix(vec3(0.97, 0.92, 0.87), vec3(0.99, 0.96, 0.92), u);
            m.rough = 0.30;
            m.spec = 0.32;
        }
    }
    return m;
}

// Extinction density at a volume index: same TF + W/L + clip box + cut mask +
// lungs FOV-border rejection as CSCinematic.
float lvDensityAt(vec3 pIdx, float lower, float valueScale, int preset, bool clipOn, bool cutOn,
                  vec3 cminIdx, vec3 cmaxIdx)
{
    if (!insideVolume(pIdx)) return 0.0;
    if (clipOn && (pIdx.x < cminIdx.x || pIdx.y < cminIdx.y || pIdx.z < cminIdx.z ||
                   pIdx.x > cmaxIdx.x || pIdx.y > cmaxIdx.y || pIdx.z > cmaxIdx.z)) return 0.0;
    if (isCutOut(pIdx, cutOn)) return 0.0;
    float rawVal = sampleAt(pIdx);
    if (preset == 3) {
        if (rawVal < -920.0) return 0.0;
        if (sampleAt(pIdx + vec3(1.5, 0.0, 0.0)) < -1400.0 ||
            sampleAt(pIdx - vec3(1.5, 0.0, 0.0)) < -1400.0 ||
            sampleAt(pIdx + vec3(0.0, 1.5, 0.0)) < -1400.0 ||
            sampleAt(pIdx - vec3(0.0, 1.5, 0.0)) < -1400.0) return 0.0;
    }
    float tNorm = clamp((rawVal - lower) * valueScale, 0.0, 1.0);
    return cinematicTF(tNorm, preset).density;
}

// Deterministic Beer-Lambert transmittance toward a studio light.
float lvTransmittance(vec3 posMm, vec3 dirMm, vec3 bminMm, vec3 bmaxMm, vec3 invSpacing,
                      float sigmaMax, float lower, float valueScale, int preset, bool clipOn,
                      bool cutOn, vec3 cminIdx, vec3 cmaxIdx, int steps, float voxelMm)
{
    vec3 ro = posMm + dirMm * (0.6 * voxelMm);
    float t0, t1;
    if (!intersectBox(ro, dirMm, bminMm, bmaxMm, t0, t1)) return 1.0;
    float ta = max(t0, 0.0);
    float len = t1 - ta;
    if (len <= 0.0) return 1.0;
    float ds = len / float(steps);
    float tau = 0.0;
        for (int i = 0; i < steps; ++i) {
        vec3 pIdx = (ro + dirMm * (ta + (float(i) + 0.5) * ds)) * invSpacing;
        tau += lvDensityAt(pIdx, lower, valueScale, preset, clipOn, cutOn, cminIdx, cmaxIdx) * ds;
    }
    return exp(-sigmaMax * tau);
}

void main()
{
    ivec3 id = ivec3(gl_GlobalInvocationID);
    int n = int(dims.w + 0.5);
    if (id.x >= n || id.y >= n || id.z >= n) return;

    const float lower = forwardStep.w;
    const float valueScale = windowParams.x;
    const float opacityScale = clamp(windowParams.y, 0.15, 2.0);
    const int preset = int(extraParams.x + 0.5);
    const int quality = clamp(int(extraParams.w + 0.5), 0, 2);
    const int flags = int(clipMin.w + 0.5);
    const bool clipOn = (flags & 1) != 0;
    const bool cutOn = (flags & 2) != 0;

    const vec3 invSpacing = vec3(
        rightStep.w > 1e-4 ? rightStep.w : 1.0,
        upStep.w > 1e-4 ? upStep.w : 1.0,
        clipMax.w > 1e-4 ? clipMax.w : 1.0);
    const vec3 spacing = 1.0 / invSpacing;
    const float voxelMm = max(min(spacing.x, min(spacing.y, spacing.z)), 0.25);
    const float volDiagMm = max(length(dims.xyz * spacing), 1.0);
    const float sigmaMax = min(0.65 / voxelMm, 210.0 / volDiagMm) * opacityScale;

    vec3 cminIdx = vec3(-0.5, -0.5, -0.5);
    vec3 cmaxIdx = dims.xyz - 0.5;
    if (clipOn) {
        cminIdx = max(cminIdx, clipMin.xyz * dims.xyz - 0.5);
        cmaxIdx = min(cmaxIdx, clipMax.xyz * dims.xyz - 0.5);
    }
    const vec3 bminMm = cminIdx * spacing;
    const vec3 bmaxMm = cmaxIdx * spacing;

    const vec3 keyDir = normalize(lightParams.xyz);
    const vec3 fillDir = normalize(vec3(lightParams.w, windowParams.z, windowParams.w));

    vec3 uvw = (vec3(id) + 0.5) / float(n);
    vec3 pIdx = uvw * dims.xyz - 0.5;
    vec3 pMm = pIdx * spacing;

    float dens = lvDensityAt(pIdx, lower, valueScale, preset, clipOn, cutOn, cminIdx, cmaxIdx);

    // Neighbourhood: blurred density (A) and a cheap occupancy test.
    const float aoR1 = max(2.0 * voxelMm, 0.012 * volDiagMm);
    const float aoR2 = max(5.0 * voxelMm, 0.035 * volDiagMm);
    const vec3 ax[6] = {vec3(1, 0, 0), vec3(-1, 0, 0), vec3(0, 1, 0),
                          vec3(0, -1, 0), vec3(0, 0, 1), vec3(0, 0, -1)};
    float nearSum = dens;
    float nearMax = dens;
        for (int k = 0; k < 6; ++k) {
        float d = lvDensityAt((pMm + ax[k] * aoR1) * invSpacing, lower, valueScale, preset,
                              clipOn, cutOn, cminIdx, cmaxIdx);
        nearSum += d;
        nearMax = max(nearMax, d);
    }
    float blurred = nearSum / 7.0;

    // Empty space far from any tissue: fully lit, no occlusion (fast path).
    if (nearMax < 0.004) {
        imageStore(lightVolume, id, vec4(1.0, 1.0, 1.0, 0.0));
        return;
    }

    int keySteps = quality <= 0 ? 12 : (quality == 1 ? 16 : 20);
    int fillSteps = quality <= 0 ? 8 : (quality == 1 ? 11 : 14);
    float keyT = lvTransmittance(pMm, keyDir, bminMm, bmaxMm, invSpacing, sigmaMax, lower,
                                 valueScale, preset, clipOn, cutOn, cminIdx, cmaxIdx, keySteps,
                                 voxelMm);
    float fillT = lvTransmittance(pMm, fillDir, bminMm, bmaxMm, invSpacing, sigmaMax, lower,
                                  valueScale, preset, clipOn, cutOn, cminIdx, cmaxIdx, fillSteps,
                                  voxelMm);

    // Local 3D ambient occlusion: 6 axis directions at 2 radii (+4 diagonals on High).
    float occ = 0.0;
    float wSum = 0.0;
        for (int a = 0; a < 6; ++a) {
        float d1 = lvDensityAt((pMm + ax[a] * aoR1) * invSpacing, lower, valueScale, preset,
                               clipOn, cutOn, cminIdx, cmaxIdx);
        float d2 = lvDensityAt((pMm + ax[a] * aoR2) * invSpacing, lower, valueScale, preset,
                               clipOn, cutOn, cminIdx, cmaxIdx);
        occ += 0.6 * d1 + 0.4 * d2;
        wSum += 1.0;
    }
    if (quality >= 2) {
        const vec3 dg[4] = {vec3(0.577, 0.577, 0.577), vec3(-0.577, 0.577, 0.577),
                              vec3(0.577, -0.577, 0.577), vec3(0.577, 0.577, -0.577)};
                for (int b = 0; b < 4; ++b) {
            float d = lvDensityAt((pMm + dg[b] * aoR2) * invSpacing, lower, valueScale, preset,
                                  clipOn, cutOn, cminIdx, cmaxIdx);
            occ += 0.5 * d;
            wSum += 0.5;
        }
    }
    float ao = clamp(1.0 - 1.15 * occ / max(wSum, 1e-3), 0.0, 1.0);
    // Deep inside tissue the neighbourhood is dense: keep a floor so cavities stay readable.
    ao = mix(0.25, 1.0, ao);

    imageStore(lightVolume, id, vec4(keyT, fillT, ao, clamp(blurred, 0.0, 1.0)));
}
)glsl";

}  // namespace glrender
