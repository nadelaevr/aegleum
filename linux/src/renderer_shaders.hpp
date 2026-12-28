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
    if (preset == 3) return 0.10;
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
    } else if (preset == 3) { // Lungs
        if (t < 0.10) return vec4(0.0);
        if (t < 0.32) {
            float u = (t - 0.10) / 0.22;
            a = 0.26 * u * u;
            rgb = mix(vec3(0.14, 0.48, 0.68), vec3(0.35, 0.80, 0.88), u);
        } else if (t < 0.62) {
            float u = (t - 0.32) / 0.30;
            a = 0.26 + 0.36 * u;
            rgb = mix(vec3(0.72, 0.54, 0.28), vec3(0.95, 0.78, 0.45), u);
        } else {
            float u = (t - 0.62) / 0.38;
            a = 0.62 + 0.30 * u;
            rgb = mix(vec3(0.94, 0.88, 0.80), vec3(1.00, 0.98, 0.94), u);
        }
    } else { // Skin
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
            vec3 g = outwardGradientAt(p, invSpacing);
            float gLen = length(g);
            vec3 normal = gLen > 1e-4 ? (g / gLen) : viewDir;
            float surf = clamp(gLen / gradScale, 0.15, 1.0);
            float diff = clamp(dot(normal, lightDir), 0.0, 1.0);
            float fill = clamp(dot(normal, fillDir), 0.0, 1.0) * 0.26;
            float spec = pow(clamp(dot(normal, halfway), 0.0, 1.0), 48.0) * surf;
            float rim = pow(1.0 - clamp(dot(normal, viewDir), 0.0, 1.0), 3.0) * 0.14 * surf;
            vec3 shaded = tf.rgb * (windowParams.w + lightParams.w * (diff + fill) + rim) +
                          vec3(1.0, 0.98, 0.95) * (outputParams.z * spec);
            acc += (1.0 - alpha) * a * shaded;
            alpha += (1.0 - alpha) * a;
        }
        t += 1.0;
    }
    imageStore(dest, id, vec4(acc, 1));
}
)glsl";

}  // namespace glrender
