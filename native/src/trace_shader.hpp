#pragma once

#include <cstdint>

namespace pet_shader {

// Постоянный буфер трассировки луча. Всё разложено по float4: так раскладка
// совпадает у HLSL и у C++ без ручного выравнивания.
//
// Режимы (output.w):
//   0 — обычный MIP (яркий на тёмном, с цветовой картой)
//   1 — 3D Volume Rendering (clinical shaded TF presets + 3D cut mask)
//   2 — ПЭТ 3D MIP инверсия (белый фон, чёрные очаги)
struct TraceParams {
  float dims[4];         // x,y,z — размеры объёма; w — число шагов (float)
  float origin[4];       // xyz — начало луча для пикселя (0,0) в индексах; w — шаг, мм
  float rightStep[4];    // xyz — сдвиг на пиксель вправо, в индексах; w — 1/spacingX
  float upStep[4];       // xyz — сдвиг на пиксель вниз, в индексах; w — 1/spacingY
  float forwardStep[4];  // xyz — сдвиг на шаг луча; w — нижняя граница окна
  float window[4];       // x — масштаб значений (1/W), y — непрозрачность, z — gamma, w — ambient
  float light[4];        // xyz — направление света (физ. мм), w — diffuse
  float output[4];       // x — ширина, y — высота, z — specular, w — режим (0 MIP, 1 VR, 2 PET invert)
  float extra[4];        // x — карта (0..2) / VR preset (0..4), y — slabMm, z — slabOff, w — jitterSeed
  float clipMin[4];      // xyz — нижний угол обрезки [0..1]; w — флаги (bit0: clip, bit1: cutMask)
  float clipMax[4];      // xyz — верхний угол обрезки [0..1]; w — 1/spacingZ
};

// Один compute-шейдер: MIP / VR / PET inverted MIP. Камера, выборка и окно
// общие; режим приходит в constant buffer.
constexpr const char* kTraceShaderSource = R"(
cbuffer TraceParams : register(b0)
{
    float4 dims;
    float4 origin;
    float4 rightStep;
    float4 upStep;
    float4 forwardStep;
    float4 windowParams;
    float4 lightParams;
    float4 outputParams;
    float4 extraParams;
    float4 clipMin;
    float4 clipMax;
};

Texture3D<float> volume : register(t0);
Texture3D<float> cutMask : register(t1);
SamplerState linearSampler : register(s0);
RWTexture2D<float4> output : register(u0);

bool insideVolume(float3 index)
{
    return index.x >= -0.5 && index.y >= -0.5 && index.z >= -0.5 &&
           index.x <= dims.x - 0.5 && index.y <= dims.y - 0.5 && index.z <= dims.z - 0.5;
}

float sampleAt(float3 index)
{
    float3 uv = (index + 0.5) / dims.xyz;
    return volume.SampleLevel(linearSampler, uv, 0);
}

bool isCutOut(float3 index, bool cutOn)
{
    if (!cutOn) return false;
    float3 uv = (index + 0.5) / dims.xyz;
    return cutMask.SampleLevel(linearSampler, uv, 0) < 0.5;
}

float3 rampColour(float t)
{
    t = saturate(t);
    if (extraParams.x < 0.5) return float3(t, t, t);
    const float3 hot[5] = {float3(0.00, 0.00, 0.00), float3(0.43, 0.00, 0.00),
                           float3(0.78, 0.24, 0.00), float3(1.00, 0.71, 0.12),
                           float3(1.00, 1.00, 1.00)};
    const float3 jet[5] = {float3(0.00, 0.00, 0.51), float3(0.00, 0.47, 1.00),
                           float3(0.00, 0.86, 0.35), float3(1.00, 0.86, 0.00),
                           float3(1.00, 0.16, 0.00)};
    const int segment = (int)min(floor(t * 4.0), 3.0);
    const float f = saturate(t * 4.0 - (float)segment);
    if (extraParams.x < 1.5) return lerp(hot[segment], hot[segment + 1], f);
    return lerp(jet[segment], jet[segment + 1], f);
}

float presetCutoffT(int preset)
{
    if (preset <= 0) return 0.44;
    if (preset == 1) return 0.39;
    if (preset == 2) return 0.30;
    if (preset == 3) return 0.12;
    if (preset == 5) return 0.22;
    return 0.22;
}

// Clinical piecewise-linear TF presets matching core/include/pet/vr_render.hpp.
float4 transferFunction(float t, int preset)
{
    t = saturate(t);
    float3 rgb = 0;
    float a = 0;
    if (preset <= 0) {
        // Кости (Bone)
        if (t < 0.44) { return float4(0, 0, 0, 0); }
        else if (t < 0.56) {
            float u = (t - 0.44) / 0.12;
            a = 0.45 * u * u;
            rgb = lerp(float3(0.82, 0.74, 0.60), float3(0.94, 0.90, 0.80), u);
        } else if (t < 0.80) {
            float u = (t - 0.56) / 0.24;
            a = 0.45 + 0.47 * u;
            rgb = lerp(float3(0.94, 0.90, 0.80), float3(0.99, 0.97, 0.93), u);
        } else {
            float u = (t - 0.80) / 0.20;
            a = 0.92 + 0.08 * u;
            rgb = lerp(float3(0.99, 0.97, 0.93), float3(1.00, 0.99, 0.97), u);
        }
    } else if (preset == 1) {
        // Ангио (CTA): crimson/scarlet arterial contrast -> warm ivory bone/calcifications.
        if (t < 0.39) { return float4(0, 0, 0, 0); }
        else if (t < 0.52) {
            float u = (t - 0.39) / 0.13;
            a = 0.58 * u * u;
            rgb = lerp(float3(0.68, 0.08, 0.06), float3(0.94, 0.16, 0.12), u);
        } else if (t < 0.68) {
            float u = (t - 0.52) / 0.16;
            a = 0.58 + 0.30 * u;
            rgb = lerp(float3(0.94, 0.16, 0.12), float3(1.00, 0.42, 0.24), u);
        } else if (t < 0.82) {
            float u = (t - 0.68) / 0.14;
            a = 0.88 + 0.08 * u;
            rgb = lerp(float3(1.00, 0.42, 0.24), float3(0.96, 0.91, 0.82), u);
        } else {
            float u = (t - 0.82) / 0.18;
            a = 0.96 + 0.04 * u;
            rgb = lerp(float3(0.96, 0.91, 0.82), float3(1.00, 0.99, 0.96), u);
        }
    } else if (preset == 2) {
        // Мягкие ткани / органы.
        if (t < 0.30) { return float4(0, 0, 0, 0); }
        else if (t < 0.55) {
            float u = (t - 0.30) / 0.25;
            a = 0.48 * u * u;
            rgb = lerp(float3(0.74, 0.34, 0.28), float3(0.91, 0.62, 0.50), u);
        } else {
            float u = (t - 0.55) / 0.45;
            a = 0.48 + 0.44 * u;
            rgb = lerp(float3(0.91, 0.62, 0.50), float3(0.98, 0.94, 0.86), u);
        }
    } else if (preset == 3) {
        // Лёгкие / Airways (чистый бирюзовый band-pass как в RadiAnt, WL -538 / WW 410):
        // воздух/дымка (t < 0.12) и плотная грудная стенка (t >= 0.90) полностью прозрачны.
        if (t < 0.12 || t >= 0.90) { return float4(0, 0, 0, 0); }
        else if (t < 0.52) {
            float u = (t - 0.12) / 0.40;
            a = 0.085 * u * u;
            rgb = lerp(float3(0.06, 0.68, 0.78), float3(0.26, 0.92, 0.95), u);
        } else if (t < 0.76) {
            float u = (t - 0.52) / 0.24;
            a = 0.085 + 0.105 * u;
            rgb = lerp(float3(0.26, 0.92, 0.95), float3(0.52, 1.00, 1.00), u);
        } else {
            float u = (t - 0.76) / 0.14;
            a = 0.19 * (1.0 - u) * (1.0 - u);
            rgb = lerp(float3(0.52, 1.00, 1.00), float3(0.16, 0.74, 0.82), u);
        }
    } else if (preset == 4) {
        // Кожа / поверхность.
        if (t < 0.22) { return float4(0, 0, 0, 0); }
        else if (t < 0.45) {
            float u = (t - 0.22) / 0.23;
            a = 0.55 * u * u;
            rgb = lerp(float3(0.82, 0.58, 0.46), float3(0.94, 0.78, 0.66), u);
        } else {
            float u = (t - 0.45) / 0.55;
            a = 0.55 + 0.40 * u;
            rgb = lerp(float3(0.94, 0.78, 0.66), float3(0.99, 0.92, 0.84), u);
        }
    } else {
        // Мозг (Brain — 3D T1 MRI after skull-strip).
        if (t < 0.22) { return float4(0, 0, 0, 0); }
        else if (t < 0.50) {
            float u = (t - 0.22) / 0.28;
            a = 0.78 * u * u;
            rgb = lerp(float3(0.80, 0.58, 0.52), float3(0.90, 0.74, 0.67), u);
        } else if (t < 0.85) {
            float u = (t - 0.50) / 0.35;
            a = 0.78 + 0.18 * u;
            rgb = lerp(float3(0.90, 0.74, 0.67), float3(0.97, 0.92, 0.87), u);
        } else {
            float u = (t - 0.85) / 0.15;
            a = 0.96 + 0.04 * u;
            rgb = lerp(float3(0.97, 0.92, 0.87), float3(0.99, 0.96, 0.92), u);
        }
    }
    return float4(rgb, saturate(a * windowParams.y));
}

// Outward physical-space surface gradient (accounting for anisotropic voxel spacing).
// Negated because HU increases inward from air/tissue into vessel/bone.
float3 outwardGradientAt(float3 index, float3 invSpacing)
{
    const float h = 1.25;
    float gx = sampleAt(index + float3(h, 0.0, 0.0)) - sampleAt(index - float3(h, 0.0, 0.0));
    float gy = sampleAt(index + float3(0.0, h, 0.0)) - sampleAt(index - float3(0.0, h, 0.0));
    float gz = sampleAt(index + float3(0.0, 0.0, h)) - sampleAt(index - float3(0.0, 0.0, h));
    return (-0.5 / h) * float3(gx * invSpacing.x, gy * invSpacing.y, gz * invSpacing.z);
}

bool intersectBox(float3 ro, float3 rd, float3 bmin, float3 bmax, out float t0, out float t1)
{
    float3 inv = float3(abs(rd.x) > 1e-8 ? 1.0 / rd.x : 1e8,
                        abs(rd.y) > 1e-8 ? 1.0 / rd.y : 1e8,
                        abs(rd.z) > 1e-8 ? 1.0 / rd.z : 1e8);
    float3 tmin = (bmin - ro) * inv;
    float3 tmax = (bmax - ro) * inv;
    float3 tsmall = min(tmin, tmax);
    float3 tbig = max(tmin, tmax);
    t0 = max(max(tsmall.x, tsmall.y), tsmall.z);
    t1 = min(min(tbig.x, tbig.y), tbig.z);
    return t1 >= max(t0, 0.0);
}

float hash21(float2 p)
{
    float3 p3 = frac(float3(p.xyx) * 0.1031);
    p3 += dot(p3, p3.yzx + 33.33);
    return frac((p3.x + p3.y) * p3.z);
}

[numthreads(8, 8, 1)]
void CSTrace(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= (uint)outputParams.x || id.y >= (uint)outputParams.y) return;

    const int steps = max((int)dims.w, 1);
    const float stepMm = max(origin.w, 0.05);
    const float lower = forwardStep.w;
    const float valueScale = windowParams.x;
    const float gamma = max(windowParams.z, 0.05);
    const float ambient = windowParams.w;
    const float diffuse = lightParams.w;
    const float specular = outputParams.z;
    const int mode = (int)(outputParams.w + 0.5);
    const int presetOrMap = (int)(extraParams.x + 0.5);
    const int flags = (int)(clipMin.w + 0.5);
    const bool clipOn = (flags & 1) != 0;
    const bool cutOn = (flags & 2) != 0;
    const float3 invSpacing = float3(
        rightStep.w > 1e-4 ? rightStep.w : 1.0,
        upStep.w > 1e-4 ? upStep.w : 1.0,
        clipMax.w > 1e-4 ? clipMax.w : 1.0);

    float3 start = origin.xyz + rightStep.xyz * (float)id.x + upStep.xyz * (float)id.y;
    float3 dir = forwardStep.xyz;
    float jitter = hash21(float2(id.xy) + extraParams.w);
    start += dir * jitter;

    float3 bmin = float3(-0.5, -0.5, -0.5);
    float3 bmax = dims.xyz - 0.5;
    if (clipOn) {
        bmin = max(bmin, clipMin.xyz * dims.xyz - 0.5);
        bmax = min(bmax, clipMax.xyz * dims.xyz - 0.5);
    }

    float tEnter = 0.0;
    float tExit = (float)steps;
    if (length(dir) > 1e-6) {
        float t0, t1;
        if (!intersectBox(start, dir, bmin, bmax, t0, t1)) {
            if (mode == 2) output[id.xy] = float4(1, 1, 1, 1);
            else output[id.xy] = float4(0, 0, 0, 1);
            return;
        }
        tEnter = max(t0, 0.0);
        tExit = min(t1, (float)steps);
    }

    if (mode == 2) {
        float maxVal = lower;
        bool hit = false;
        for (float t = tEnter; t <= tExit; t += 1.0) {
            float3 p = start + dir * t;
            if (!insideVolume(p) || isCutOut(p, cutOn)) continue;
            float v = sampleAt(p);
            if (v > maxVal) { maxVal = v; hit = true; }
        }
        if (!hit || maxVal <= lower) {
            output[id.xy] = float4(1, 1, 1, 1);
            return;
        }
        float n = pow(saturate((maxVal - lower) * valueScale), gamma);
        float inv = 1.0 - n;
        output[id.xy] = float4(inv, inv, inv, 1);
        return;
    }

    if (mode == 0) {
        float maxVal = lower;
        bool hit = false;
        float slabMm = extraParams.y;
        float slabOff = extraParams.z;
        float mid = 0.5 * (tEnter + tExit) + slabOff;
        float halfSlab = slabMm > 0.1 ? (0.5 * slabMm / max(stepMm, 0.1)) : 1e9;
        for (float t = tEnter; t <= tExit; t += 1.0) {
            if (abs(t - mid) > halfSlab) continue;
            float3 p = start + dir * t;
            if (!insideVolume(p) || isCutOut(p, cutOn)) continue;
            float v = sampleAt(p);
            if (v > maxVal) { maxVal = v; hit = true; }
        }
        float n = hit ? pow(saturate((maxVal - lower) * valueScale), gamma) : 0.0;
        output[id.xy] = float4(rampColour(n), 1);
        return;
    }

    // mode == 1: high-quality shaded volume rendering with coarse-to-fine empty-space skipping.
    float3 acc = 0;
    float alpha = 0;
    float3 lightDir = normalize(lightParams.xyz);
    float3 viewDir = normalize(-dir / invSpacing);
    float3 fillDir = normalize(viewDir * 0.85 - lightDir * 0.45);
    float3 H = normalize(lightDir + viewDir);
    float cutoffHu = lower + presetCutoffT(presetOrMap) / max(valueScale, 1e-9);
    if (presetOrMap == 3) cutoffHu = max(cutoffHu, -920.0);
    const float gradScale = max(0.12 / max(valueScale, 1e-9), 25.0);

    const float kSkip = 4.0;
    bool skipping = true;
    int emptyRun = 0;
    for (float t = tEnter; t <= tExit && alpha < 0.97; ) {
        float3 p = start + dir * t;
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
            t = max(tEnter, t - (kSkip - 1.0));
            continue;
        }

        emptyRun = 0;
        float tNorm = saturate((hu - lower) * valueScale);
        float4 tf = transferFunction(tNorm, presetOrMap);
        float aRef = clamp(tf.a, 0.0, 0.9995);
        float a = 1.0 - pow(1.0 - aRef, stepMm);
        if (a > 0.002) {
            bool fovBorder = false;
            if (presetOrMap == 3) {
                fovBorder = (sampleAt(p + float3(1.5, 0.0, 0.0)) < -1400.0 ||
                             sampleAt(p - float3(1.5, 0.0, 0.0)) < -1400.0 ||
                             sampleAt(p + float3(0.0, 1.5, 0.0)) < -1400.0 ||
                             sampleAt(p - float3(0.0, 1.5, 0.0)) < -1400.0);
            }
            if (!fovBorder) {
                float3 g = outwardGradientAt(p, invSpacing);
                float gLen = length(g);
                float3 N = gLen > 1e-4 ? (g / gLen) : viewDir;
                float surf = clamp(gLen / gradScale, 0.15, 1.0);
                float diff = saturate(dot(N, lightDir));
                float fill = saturate(dot(N, fillDir)) * 0.26;
                float spec = pow(saturate(dot(N, H)), 48.0) * surf;
                float rim = pow(1.0 - saturate(dot(N, viewDir)), 3.0) * 0.14 * surf;
                float3 shaded;
                if (presetOrMap == 3) {
                    a *= lerp(0.32, 1.40, surf);
                    float airwayRim = pow(1.0 - abs(dot(N, viewDir)), 1.8) * 0.42 * surf;
                    shaded = tf.rgb * (0.62 + 0.48 * (diff + fill) + airwayRim) +
                             float3(0.60, 0.98, 1.00) * (0.18 * spec);
                } else {
                    shaded = tf.rgb * (ambient + diffuse * (diff + fill) + rim) +
                             float3(1.0, 0.98, 0.95) * (specular * spec);
                }
                acc += (1.0 - alpha) * a * shaded;
                alpha += (1.0 - alpha) * a;
            }
        }
        t += 1.0;
    }
    output[id.xy] = float4(acc, 1);
}
)";


// Progressive Monte Carlo volumetric path tracer (Cinematic Rendering).
// Uses Woodcock tracking, ratio-tracked studio softbox NEE, multi-bounce
// hybrid surface/volume scattering, and ACES Filmic tone mapping.
constexpr const char* kCinematicShaderSource = R"(
cbuffer TraceParams : register(b0)
{
    float4 dims;
    float4 origin;
    float4 rightStep;
    float4 upStep;
    float4 forwardStep;
    float4 windowParams;
    float4 lightParams;
    float4 outputParams;
    float4 extraParams;
    float4 clipMin;
    float4 clipMax;
};

Texture3D<float> volume : register(t0);
Texture3D<float> cutMask : register(t1);
SamplerState linearSampler : register(s0);
RWTexture2D<float4> output : register(u0);
RWStructuredBuffer<float4> accum : register(u1);
Texture3D<float4> lightVolume : register(t2);

static const float kPi = 3.14159265359;
static const float kInvPi = 0.31830988618;

uint pcgHash(uint v)
{
    uint state = v * 747796405u + 2891336453u;
    uint word = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;
    return (word >> 22u) ^ word;
}

float rand01(inout uint rng)
{
    rng = pcgHash(rng);
    return (float)(rng & 0x00FFFFFFu) * (1.0 / 16777216.0);
}

float halton(uint idx, uint base)
{
    float f = 1.0;
    float r = 0.0;
    uint i = idx + 1u;
    [loop]
    for (int k = 0; k < 12; ++k) {
        if (i == 0u) break;
        f /= (float)base;
        r += f * (float)(i % base);
        i /= base;
    }
    return r;
}


bool insideVolume(float3 index)
{
    return index.x >= -0.5 && index.y >= -0.5 && index.z >= -0.5 &&
           index.x <= dims.x - 0.5 && index.y <= dims.y - 0.5 && index.z <= dims.z - 0.5;
}

float sampleAt(float3 index)
{
    float3 uv = (index + 0.5) / dims.xyz;
    return volume.SampleLevel(linearSampler, uv, 0);
}

bool isCutOut(float3 index, bool cutOn)
{
    if (!cutOn) return false;
    float3 uv = (index + 0.5) / dims.xyz;
    return cutMask.SampleLevel(linearSampler, uv, 0) < 0.5;
}

float3 outwardGradientAt(float3 index, float3 invSpacing)
{
    float gx = sampleAt(index + float3(1.0, 0.0, 0.0)) - sampleAt(index - float3(1.0, 0.0, 0.0));
    float gy = sampleAt(index + float3(0.0, 1.0, 0.0)) - sampleAt(index - float3(0.0, 1.0, 0.0));
    float gz = sampleAt(index + float3(0.0, 0.0, 1.0)) - sampleAt(index - float3(0.0, 0.0, 1.0));
    return -0.5 * float3(gx * invSpacing.x, gy * invSpacing.y, gz * invSpacing.z);
}

bool intersectBox(float3 ro, float3 rd, float3 bmin, float3 bmax, out float t0, out float t1)
{
    float3 inv = float3(abs(rd.x) > 1e-8 ? 1.0 / rd.x : 1e8,
                        abs(rd.y) > 1e-8 ? 1.0 / rd.y : 1e8,
                        abs(rd.z) > 1e-8 ? 1.0 / rd.z : 1e8);
    float3 tmin = (bmin - ro) * inv;
    float3 tmax = (bmax - ro) * inv;
    float3 tsmall = min(tmin, tmax);
    float3 tbig = max(tmin, tmax);
    t0 = max(max(tsmall.x, tsmall.y), tsmall.z);
    t1 = min(min(tbig.x, tbig.y), tbig.z);
    return t1 >= max(t0, 0.0);
}

void buildBasis(float3 n, out float3 t, out float3 b)
{
    float3 up = abs(n.z) < 0.999 ? float3(0.0, 0.0, 1.0) : float3(1.0, 0.0, 0.0);
    t = normalize(cross(up, n));
    b = cross(n, t);
}

float3 sampleCone(float3 dir, float cosMax, inout uint rng)
{
    float u1 = rand01(rng);
    float u2 = rand01(rng);
    float cosTheta = lerp(cosMax, 1.0, u1);
    float sinTheta = sqrt(max(0.0, 1.0 - cosTheta * cosTheta));
    float phi = 2.0 * kPi * u2;
    float3 t, b;
    buildBasis(dir, t, b);
    return normalize(t * (cos(phi) * sinTheta) + b * (sin(phi) * sinTheta) + dir * cosTheta);
}

float3 sampleCosineHemisphere(float3 n, inout uint rng)
{
    float u1 = rand01(rng);
    float u2 = rand01(rng);
    float r = sqrt(u1);
    float phi = 2.0 * kPi * u2;
    float x = r * cos(phi);
    float y = r * sin(phi);
    float z = sqrt(max(0.0, 1.0 - u1));
    float3 t, b;
    buildBasis(n, t, b);
    return normalize(t * x + b * y + n * z);
}

float hgPhase(float cosTheta, float g)
{
    float g2 = g * g;
    float denom = max(1.0 + g2 - 2.0 * g * cosTheta, 1e-4);
    return (1.0 - g2) / (4.0 * kPi * denom * sqrt(denom));
}

float3 sampleHG(float3 wi, float g, inout uint rng)
{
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
    float3 t, b;
    buildBasis(wi, t, b);
    return normalize(t * (cos(phi) * sinTheta) + b * (sin(phi) * sinTheta) + wi * cosTheta);
}

struct CinMat {
    float3 albedo;
    float density;
    float rough;
    float spec;
};

CinMat cinematicTF(float t, int preset)
{
    CinMat m;
    m.albedo = float3(0, 0, 0);
    m.density = 0.0;
    m.rough = 0.45;
    m.spec = 0.25;
    t = saturate(t);

    if (preset <= 0) {
        // Bone (ivory cortical bone + subtle warm deep tissue)
        if (t < 0.42) return m;
        if (t < 0.56) {
            float u = (t - 0.42) / 0.14;
            m.density = 0.55 * u * u;
            m.albedo = lerp(float3(0.76, 0.62, 0.46), float3(0.92, 0.86, 0.74), u);
            m.rough = 0.34;
            m.spec = 0.35;
        } else {
            float u = (t - 0.56) / 0.44;
            m.density = 0.55 + 0.45 * u;
            m.albedo = lerp(float3(0.92, 0.86, 0.74), float3(0.98, 0.96, 0.91), u);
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
            m.albedo = lerp(float3(0.58, 0.11, 0.09), float3(0.86, 0.24, 0.16), u);
            m.rough = 0.34;
            m.spec = 0.35;
        } else if (t < 0.68) {
            float u = (t - 0.44) / 0.24;
            m.density = 0.08 + 0.78 * u;
            m.albedo = lerp(float3(0.96, 0.24, 0.16), float3(1.00, 0.82, 0.68), u);
            m.rough = 0.16;
            m.spec = 0.68;
        } else {
            float u = (t - 0.68) / 0.32;
            m.density = 0.86 + 0.14 * u;
            m.albedo = lerp(float3(0.94, 0.89, 0.80), float3(0.98, 0.96, 0.91), u);
            m.rough = 0.34;
            m.spec = 0.28;
        }
    } else if (preset == 2) {
        // Soft Tissue / Organs
        if (t < 0.26) return m;
        if (t < 0.54) {
            float u = (t - 0.26) / 0.28;
            m.density = 0.42 * u * u;
            m.albedo = lerp(float3(0.66, 0.24, 0.20), float3(0.88, 0.56, 0.45), u);
            m.rough = 0.38;
            m.spec = 0.30;
        } else {
            float u = (t - 0.54) / 0.46;
            m.density = 0.42 + 0.52 * u;
            m.albedo = lerp(float3(0.88, 0.56, 0.45), float3(0.97, 0.92, 0.84), u);
            m.rough = 0.28;
            m.spec = 0.40;
        }
    } else if (preset == 3) {
        // Airways / Lungs (band-pass): crisp translucent cyan airways & vessels, transparent chest wall.
        if (t < 0.12 || t >= 0.90) return m;
        if (t < 0.52) {
            float u = (t - 0.12) / 0.40;
            m.density = 0.075 * u * u;
            m.albedo = lerp(float3(0.10, 0.68, 0.78), float3(0.28, 0.92, 0.95), u);
            m.rough = 0.42;
            m.spec = 0.22;
        } else if (t < 0.76) {
            float u = (t - 0.52) / 0.24;
            m.density = 0.075 + 0.105 * u;
            m.albedo = lerp(float3(0.28, 0.92, 0.95), float3(0.54, 1.00, 1.00), u);
            m.rough = 0.30;
            m.spec = 0.32;
        } else {
            float u = (t - 0.76) / 0.14;
            m.density = 0.18 * (1.0 - u) * (1.0 - u);
            m.albedo = lerp(float3(0.54, 1.00, 1.00), float3(0.18, 0.74, 0.82), u);
            m.rough = 0.38;
            m.spec = 0.18;
        }
    } else if (preset == 4) {
        // Skin / Surface
        if (t < 0.21) return m;
        if (t < 0.46) {
            float u = (t - 0.21) / 0.25;
            m.density = 0.58 * u * u;
            m.albedo = lerp(float3(0.78, 0.52, 0.40), float3(0.93, 0.75, 0.63), u);
            m.rough = 0.40;
            m.spec = 0.24;
        } else {
            float u = (t - 0.46) / 0.54;
            m.density = 0.58 + 0.38 * u;
            m.albedo = lerp(float3(0.93, 0.75, 0.63), float3(0.98, 0.91, 0.83), u);
            m.rough = 0.35;
            m.spec = 0.28;
        }
    } else {
        // Brain (3D T1 MRI after skull-strip: crisp sulci/gyri, warm pinkish-beige cortex, pale cream WM)
        if (t < 0.22) return m;
        if (t < 0.50) {
            float u = (t - 0.22) / 0.28;
            m.density = 0.78 * u * u;
            m.albedo = lerp(float3(0.80, 0.58, 0.52), float3(0.90, 0.74, 0.67), u);
            m.rough = 0.32;
            m.spec = 0.32;
        } else if (t < 0.85) {
            float u = (t - 0.50) / 0.35;
            m.density = 0.78 + 0.18 * u;
            m.albedo = lerp(float3(0.90, 0.74, 0.67), float3(0.97, 0.92, 0.87), u);
            m.rough = 0.28;
            m.spec = 0.36;
        } else {
            float u = (t - 0.85) / 0.15;
            m.density = 0.96 + 0.04 * u;
            m.albedo = lerp(float3(0.97, 0.92, 0.87), float3(0.99, 0.96, 0.92), u);
            m.rough = 0.30;
            m.spec = 0.32;
        }
    }
    return m;
}

float ratioTransmittance(float3 roMm, float3 rdMm, float3 bminMm, float3 bmaxMm,
                         float3 invSpacing, float sigmaMax, float lower, float valueScale,
                         int preset, bool cutOn, inout uint rng)
{
    float t0, t1;
    if (!intersectBox(roMm, rdMm, bminMm, bmaxMm, t0, t1)) return 1.0;
    float t = max(t0, 0.0);
    float T = 1.0;
    [loop]
    for (int step = 0; step < 64; ++step) {
        t -= log(max(rand01(rng), 1e-6)) / sigmaMax;
        if (t >= t1) break;
        float3 pIdx = (roMm + rdMm * t) * invSpacing;
        if (!insideVolume(pIdx) || isCutOut(pIdx, cutOn)) continue;
        float rawVal = sampleAt(pIdx);
        if (preset == 3 && rawVal < -920.0) continue;
        float tNorm = saturate((rawVal - lower) * valueScale);
        CinMat m = cinematicTF(tNorm, preset);
        T *= (1.0 - m.density);
        if (T < 0.01) return 0.0;
    }
    return T;
}

float3 acesToneMap(float3 x)
{
    const float a = 2.51;
    const float b = 0.03;
    const float c = 2.43;
    const float d = 0.59;
    const float e = 0.14;
    return saturate((x * (a * x + b)) / (x * (c * x + d) + e));
}

[numthreads(8, 8, 1)]
void CSCinematic(uint3 id : SV_DispatchThreadID)
{
    uint outW = (uint)outputParams.x;
    uint outH = (uint)outputParams.y;
    if (id.x >= outW || id.y >= outH) return;

    const float lower = forwardStep.w;
    const float valueScale = windowParams.x;
    const float opacityScale = clamp(windowParams.y, 0.15, 2.0);
    const int preset = (int)(extraParams.x + 0.5);
    const float sampleOffset = extraParams.y;
    const int sppThisPass = clamp((int)(extraParams.z + 0.5), 1, 8);
    const uint passSeed = (uint)(extraParams.w + 0.5);
    const int flags = (int)(clipMin.w + 0.5);
    const bool clipOn = (flags & 1) != 0;
    const bool cutOn = (flags & 2) != 0;

    const float3 invSpacing = float3(
        rightStep.w > 1e-4 ? rightStep.w : 1.0,
        upStep.w > 1e-4 ? upStep.w : 1.0,
        clipMax.w > 1e-4 ? clipMax.w : 1.0);
    const float3 spacing = 1.0 / invSpacing;
    const float voxelMm = max(min(spacing.x, min(spacing.y, spacing.z)), 0.25);
    const float volDiagMm = max(length(dims.xyz * spacing), 1.0);
    const float sigmaMax = min(0.65 / voxelMm, 210.0 / volDiagMm) * opacityScale;

    float3 bminIdx = float3(-0.5, -0.5, -0.5);
    float3 bmaxIdx = dims.xyz - 0.5;
    if (clipOn) {
        bminIdx = max(bminIdx, clipMin.xyz * dims.xyz - 0.5);
        bmaxIdx = min(bmaxIdx, clipMax.xyz * dims.xyz - 0.5);
    }
    const float3 bminMm = bminIdx * spacing;
    const float3 bmaxMm = bmaxIdx * spacing;

    const float3 camFwd = normalize(forwardStep.xyz * spacing);
    const float3 camRight = normalize(rightStep.xyz * spacing);
    const float3 camUp = normalize(-upStep.xyz * spacing);

    // Volume-fixed studio softbox rig (rig of the default view, supplied by the host),
    // so the precomputed light volume stays valid while the camera rotates.
    const float3 keyDir = normalize(lightParams.xyz);
    const float3 rimDir = normalize(float3(lightParams.w, windowParams.z, windowParams.w));
    const float3 keyRad = float3(4.2, 3.85, 3.4);
    const float3 rimRad = float3(1.8, 2.15, 2.75);

    // Interactive Cinematic: deterministic single-pass shaded ray march using the
    // precomputed 3D light volume (no Monte Carlo noise, full resolution).
    // Signalled by extraParams.y (sample offset) = -1.
    if (sampleOffset < -0.5) {
        float t0, t1;
        float3 roMm = (origin.xyz + rightStep.xyz * (float)id.x + upStep.xyz * (float)id.y) * spacing;
        float3 rdMm = camFwd;
        if (!intersectBox(roMm, rdMm, bminMm, bmaxMm, t0, t1)) {
            output[id.xy] = float4(0, 0, 0, 1);
            return;
        }
        float stepMm = max(origin.w, 0.05);
        float tStart = max(t0, 0.0);
        int maxSteps = clamp((int)dims.w, 1, 2048);
        float3 wo = -rdMm;
        float3 acc = float3(0, 0, 0);
        float alpha = 0.0;
        [loop]
        for (int i = 0; i < maxSteps; ++i) {
            float t = tStart + ((float)i + 0.5) * stepMm;
            if (t >= t1) break;
            float3 posMm = roMm + rdMm * t;
            float3 posIdx = posMm * invSpacing;
            if (!insideVolume(posIdx) || isCutOut(posIdx, cutOn)) continue;
            float rawVal = sampleAt(posIdx);
            if (preset == 3 && rawVal < -920.0) continue;
            float tNorm = saturate((rawVal - lower) * valueScale);
            CinMat mat = cinematicTF(tNorm, preset);
            if (mat.density <= 0.0) continue;
            if (preset == 3 &&
                (sampleAt(posIdx + float3(1.5, 0.0, 0.0)) < -1400.0 ||
                 sampleAt(posIdx - float3(1.5, 0.0, 0.0)) < -1400.0 ||
                 sampleAt(posIdx + float3(0.0, 1.5, 0.0)) < -1400.0 ||
                 sampleAt(posIdx - float3(0.0, 1.5, 0.0)) < -1400.0)) {
                continue;
            }
            float a = 1.0 - exp(-sigmaMax * mat.density * stepMm);
            if (a < 0.002) continue;

            float3 g = outwardGradientAt(posIdx, invSpacing);
            float gLen = length(g);
            float surfBlend = smoothstep(0.06, 0.32, gLen * valueScale * voxelMm);
            float3 N = gLen > 1e-5 ? (g / gLen) : wo;
            if (dot(N, wo) < 0.0) N = -N;

            float4 lv = lightVolume.SampleLevel(linearSampler, (posIdx + 0.5) / dims.xyz, 0);
            float keyT = lv.r;
            float fillT = lv.g;
            float ao = lv.b;
            float sss = lv.a;

            float ndlKey = saturate(dot(N, keyDir));
            float ndlFill = saturate(dot(N, rimDir));
            float3 Hk = normalize(wo + keyDir);
            float3 Hf = normalize(wo + rimDir);
            float shininess = lerp(12.0, 96.0, 1.0 - mat.rough);
            float specNorm = (shininess + 2.0) / (8.0 * kPi);
            float specKey = specNorm * pow(saturate(dot(N, Hk)), shininess) * ndlKey;
            float specFill = specNorm * pow(saturate(dot(N, Hf)), shininess) * ndlFill;

            // Surface response (same BRDF terms as the static NEE pass).
            float3 surfDiff = mat.albedo * kInvPi * (keyRad * ndlKey * keyT + rimRad * ndlFill * fillT);
            float3 surfSpec = float3(1.0, 0.98, 0.95) * mat.spec * (keyRad * specKey * keyT + rimRad * specFill * fillT);
            // Volume response (HG phase toward the lights).
            float3 volDiff = mat.albedo * (keyRad * hgPhase(dot(rdMm, keyDir), 0.35) * keyT +
                                           rimRad * hgPhase(dot(rdMm, rimDir), 0.35) * fillT);
            float3 direct = lerp(volDiff, surfDiff + surfSpec, surfBlend);

            // Ambient / multiple scattering: sky-like fill from above, crevice AO, warm subsurface.
            float hemi = 0.5 + 0.5 * dot(N, rimDir);
            float3 ambient = mat.albedo * ao * (0.30 + 0.22 * hemi) * float3(0.86, 0.88, 0.94);
            float3 scatter = mat.albedo * float3(1.0, 0.78, 0.62) * (0.55 * sss * (0.35 + 0.65 * (1.0 - keyT)) * ao);
            float rim = pow(1.0 - saturate(dot(N, wo)), 3.0) * 0.16 * surfBlend;
            float3 rimCol = rimRad * rim * lerp(0.35, 1.0, fillT);

            float3 shaded = direct + ambient + scatter + rimCol;
            acc += (1.0 - alpha) * a * shaded;
            alpha += (1.0 - alpha) * a;
            if (alpha > 0.985) break;
        }
        float3 hdrI = min(acc, float3(12.0, 12.0, 12.0)) * 1.25;
        float3 mappedI = acesToneMap(hdrI);
        float3 srgbI = pow(max(mappedI, 0.0), 1.0 / 2.2);
        output[id.xy] = float4(srgbI, 1.0);
        return;
    }

    uint accIdx = id.y * outW + id.x;
    float4 acc = (sampleOffset < 0.5) ? float4(0, 0, 0, 0) : accum[accIdx];

    uint cpSeed = pcgHash(id.x * 73856093u ^ id.y * 19349663u ^ 0x517CC1B7u);
    float cpX = rand01(cpSeed);
    float cpY = rand01(cpSeed);

    float3 passSum = float3(0, 0, 0);
    for (int s = 0; s < sppThisPass; ++s) {
        uint rng = pcgHash(id.x * 1973u ^ id.y * 9277u ^ (passSeed * 26699u + (uint)s * 31847u) ^ 0x9E3779B9u);
        uint sampleIdx = (uint)max(sampleOffset, 0.0) + (uint)s;
        float jx = frac(halton(sampleIdx, 2u) + cpX) - 0.5;
        float jy = frac(halton(sampleIdx, 3u) + cpY) - 0.5;
        float3 pixIdx = origin.xyz + rightStep.xyz * ((float)id.x + jx) + upStep.xyz * ((float)id.y + jy);
        float3 roMm = pixIdx * spacing;
        float3 rdMm = camFwd;

        float3 throughput = float3(1, 1, 1);
        float3 rad = float3(0, 0, 0);

        [loop]
        for (int bounce = 0; bounce < 4; ++bounce) {
            float t0, t1;
            if (!intersectBox(roMm, rdMm, bminMm, bmaxMm, t0, t1)) {
                if (bounce > 0) {
                    float3 env = lerp(float3(0.06, 0.07, 0.09), float3(0.28, 0.30, 0.34),
                                      saturate(0.5 + 0.5 * dot(rdMm, camUp)));
                    rad += throughput * env;
                }
                break;
            }

            float t = max(t0, 0.0);
            bool scattered = false;
            float3 posMm = roMm;
            float3 posIdx = float3(0, 0, 0);
            CinMat mat;
            mat.albedo = float3(0, 0, 0);
            mat.density = 0.0;
            mat.rough = 0.45;
            mat.spec = 0.25;

            [loop]
            for (int w = 0; w < 256; ++w) {
                t -= log(max(rand01(rng), 1e-6)) / sigmaMax;
                if (t >= t1) break;
                posMm = roMm + rdMm * t;
                posIdx = posMm * invSpacing;
                if (!insideVolume(posIdx) || isCutOut(posIdx, cutOn)) continue;
                float rawVal = sampleAt(posIdx);
                if (preset == 3 && rawVal < -920.0) continue;
                float tNorm = saturate((rawVal - lower) * valueScale);
                mat = cinematicTF(tNorm, preset);
                if (mat.density > 0.0) {
                    if (preset == 3 &&
                        (sampleAt(posIdx + float3(1.5, 0.0, 0.0)) < -1400.0 ||
                         sampleAt(posIdx - float3(1.5, 0.0, 0.0)) < -1400.0 ||
                         sampleAt(posIdx + float3(0.0, 1.5, 0.0)) < -1400.0 ||
                         sampleAt(posIdx - float3(0.0, 1.5, 0.0)) < -1400.0)) {
                        continue;
                    }
                    if (rand01(rng) < mat.density) {
                        scattered = true;
                        break;
                    }
                }
            }

            if (!scattered) {
                if (bounce > 0) {
                    float3 env = lerp(float3(0.06, 0.07, 0.09), float3(0.28, 0.30, 0.34),
                                      saturate(0.5 + 0.5 * dot(rdMm, camUp)));
                    rad += throughput * env;
                }
                break;
            }

            // Hybrid surface/volume classification from physical gradient
            float3 g = outwardGradientAt(posIdx, invSpacing);
            float gLen = length(g);
            float surfBlend = smoothstep(0.06, 0.32, gLen * valueScale * voxelMm);
            float3 wo = -rdMm;
            float3 N = gLen > 1e-5 ? (g / gLen) : wo;
            if (dot(N, wo) < 0.0) N = -N;

            // Next-Event Estimation toward studio softboxes
            float pickKey = rand01(rng) < 0.65 ? 1.0 : 0.0;
            float3 lCenter = pickKey > 0.5 ? keyDir : rimDir;
            float cosCone = pickKey > 0.5 ? 0.975 : 0.955;
            float3 lRad = pickKey > 0.5 ? keyRad : rimRad;
            float pickPdf = pickKey > 0.5 ? 0.65 : 0.35;
            float3 wi = sampleCone(lCenter, cosCone, rng);

            float Tshadow = ratioTransmittance(posMm + wi * (0.6 * voxelMm), wi, bminMm, bmaxMm,
                                               invSpacing, sigmaMax, lower, valueScale,
                                               preset, cutOn, rng);
            if (Tshadow > 0.001) {
                float ndl = max(dot(N, wi), 0.0);
                float3 H = normalize(wo + wi);
                float shininess = lerp(12.0, 96.0, 1.0 - mat.rough);
                float specLobe = ((shininess + 2.0) / (8.0 * kPi)) * pow(max(dot(N, H), 0.0), shininess) * ndl;
                float3 surfVal = mat.albedo * (ndl * kInvPi) + float3(1.0, 0.98, 0.95) * (mat.spec * specLobe);
                float3 volVal = mat.albedo * hgPhase(dot(rdMm, wi), 0.35);
                float3 fVal = lerp(volVal, surfVal, surfBlend);
                rad += throughput * lRad * Tshadow * fVal / pickPdf;
            }

            // Sample next bounce direction
            float3 newDir;
            if (rand01(rng) < surfBlend) {
                float specProb = 0.25 * mat.spec;
                if (rand01(rng) < specProb) {
                    float3 refl = reflect(-wo, N);
                    float cosRough = lerp(0.995, 0.72, mat.rough * mat.rough);
                    newDir = sampleCone(refl, cosRough, rng);
                    if (dot(newDir, N) <= 0.0) newDir = sampleCosineHemisphere(N, rng);
                    throughput *= lerp(float3(1, 1, 1), mat.albedo, 0.25);
                } else {
                    newDir = sampleCosineHemisphere(N, rng);
                    throughput *= mat.albedo;
                }
            } else {
                newDir = sampleHG(rdMm, 0.35, rng);
                throughput *= mat.albedo;
            }

            // Russian roulette after bounce 0
            if (bounce >= 1) {
                float pSurv = clamp(max(throughput.r, max(throughput.g, throughput.b)), 0.10, 0.92);
                if (rand01(rng) > pSurv) break;
                throughput /= pSurv;
            }

            roMm = posMm + newDir * (0.65 * voxelMm);
            rdMm = newDir;
        }

        passSum += min(rad, float3(12.0, 12.0, 12.0));
    }

    acc.rgb += passSum;
    acc.a += (float)sppThisPass;
    accum[accIdx] = acc;

    float3 hdr = (acc.rgb / max(acc.a, 1.0)) * 1.25;
    float3 mapped = acesToneMap(hdr);
    float3 srgb = pow(max(mapped, 0.0), 1.0 / 2.2);
    output[id.xy] = float4(srgb, 1.0);
}
)";


// ---------------------------------------------------------------------------
// Precomputed 3D light / shadow / AO volume for Cinematic Rendering.
//
// The studio rig of the static path tracer is camera-relative. To keep the light
// cache valid while the camera rotates, both the cache and the static pass use
// the rig frozen at the default view (yaw 25 / pitch 15), expressed in volume
// axes and passed by the host:
//   key dir  = lightParams.xyz
//   fill dir = (lightParams.w, windowParams.z, windowParams.w)
//
// lightVolume layout (RGBA8):
//   R — key-light soft volumetric transmittance
//   G — fill/rim-light transmittance
//   B — local 3D ambient occlusion (crevices)
//   A — blurred local density (subsurface / forward scatter)
//
// Host packing for CSLightVolume: extraParams.w = quality tier (0..2),
// dims.w = light volume resolution N.
constexpr const char* kLightVolumeShaderSource = R"(
cbuffer TraceParams : register(b0)
{
    float4 dims;
    float4 origin;
    float4 rightStep;
    float4 upStep;
    float4 forwardStep;
    float4 windowParams;
    float4 lightParams;
    float4 outputParams;
    float4 extraParams;
    float4 clipMin;
    float4 clipMax;
};

Texture3D<float> volume : register(t0);
Texture3D<float> cutMask : register(t1);
SamplerState linearSampler : register(s0);
RWTexture3D<float4> lightVolume : register(u0);

bool insideVolume(float3 index)
{
    return index.x >= -0.5 && index.y >= -0.5 && index.z >= -0.5 &&
           index.x <= dims.x - 0.5 && index.y <= dims.y - 0.5 && index.z <= dims.z - 0.5;
}

float sampleAt(float3 index)
{
    float3 uv = (index + 0.5) / dims.xyz;
    return volume.SampleLevel(linearSampler, uv, 0);
}

bool isCutOut(float3 index, bool cutOn)
{
    if (!cutOn) return false;
    float3 uv = (index + 0.5) / dims.xyz;
    return cutMask.SampleLevel(linearSampler, uv, 0) < 0.5;
}

bool intersectBox(float3 ro, float3 rd, float3 bmin, float3 bmax, out float t0, out float t1)
{
    float3 inv = float3(abs(rd.x) > 1e-8 ? 1.0 / rd.x : 1e8,
                        abs(rd.y) > 1e-8 ? 1.0 / rd.y : 1e8,
                        abs(rd.z) > 1e-8 ? 1.0 / rd.z : 1e8);
    float3 tmin = (bmin - ro) * inv;
    float3 tmax = (bmax - ro) * inv;
    float3 tsmall = min(tmin, tmax);
    float3 tbig = max(tmin, tmax);
    t0 = max(max(tsmall.x, tsmall.y), tsmall.z);
    t1 = min(min(tbig.x, tbig.y), tbig.z);
    return t1 >= max(t0, 0.0);
}

struct CinMat {
    float3 albedo;
    float density;
    float rough;
    float spec;
};

CinMat cinematicTF(float t, int preset)
{
    CinMat m;
    m.albedo = float3(0, 0, 0);
    m.density = 0.0;
    m.rough = 0.45;
    m.spec = 0.25;
    t = saturate(t);

    if (preset <= 0) {
        // Bone (ivory cortical bone + subtle warm deep tissue)
        if (t < 0.42) return m;
        if (t < 0.56) {
            float u = (t - 0.42) / 0.14;
            m.density = 0.55 * u * u;
            m.albedo = lerp(float3(0.76, 0.62, 0.46), float3(0.92, 0.86, 0.74), u);
            m.rough = 0.34;
            m.spec = 0.35;
        } else {
            float u = (t - 0.56) / 0.44;
            m.density = 0.55 + 0.45 * u;
            m.albedo = lerp(float3(0.92, 0.86, 0.74), float3(0.98, 0.96, 0.91), u);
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
            m.albedo = lerp(float3(0.58, 0.11, 0.09), float3(0.86, 0.24, 0.16), u);
            m.rough = 0.34;
            m.spec = 0.35;
        } else if (t < 0.68) {
            float u = (t - 0.44) / 0.24;
            m.density = 0.08 + 0.78 * u;
            m.albedo = lerp(float3(0.96, 0.24, 0.16), float3(1.00, 0.82, 0.68), u);
            m.rough = 0.16;
            m.spec = 0.68;
        } else {
            float u = (t - 0.68) / 0.32;
            m.density = 0.86 + 0.14 * u;
            m.albedo = lerp(float3(0.94, 0.89, 0.80), float3(0.98, 0.96, 0.91), u);
            m.rough = 0.34;
            m.spec = 0.28;
        }
    } else if (preset == 2) {
        // Soft Tissue / Organs
        if (t < 0.26) return m;
        if (t < 0.54) {
            float u = (t - 0.26) / 0.28;
            m.density = 0.42 * u * u;
            m.albedo = lerp(float3(0.66, 0.24, 0.20), float3(0.88, 0.56, 0.45), u);
            m.rough = 0.38;
            m.spec = 0.30;
        } else {
            float u = (t - 0.54) / 0.46;
            m.density = 0.42 + 0.52 * u;
            m.albedo = lerp(float3(0.88, 0.56, 0.45), float3(0.97, 0.92, 0.84), u);
            m.rough = 0.28;
            m.spec = 0.40;
        }
    } else if (preset == 3) {
        // Airways / Lungs (band-pass): crisp translucent cyan airways & vessels, transparent chest wall.
        if (t < 0.12 || t >= 0.90) return m;
        if (t < 0.52) {
            float u = (t - 0.12) / 0.40;
            m.density = 0.075 * u * u;
            m.albedo = lerp(float3(0.10, 0.68, 0.78), float3(0.28, 0.92, 0.95), u);
            m.rough = 0.42;
            m.spec = 0.22;
        } else if (t < 0.76) {
            float u = (t - 0.52) / 0.24;
            m.density = 0.075 + 0.105 * u;
            m.albedo = lerp(float3(0.28, 0.92, 0.95), float3(0.54, 1.00, 1.00), u);
            m.rough = 0.30;
            m.spec = 0.32;
        } else {
            float u = (t - 0.76) / 0.14;
            m.density = 0.18 * (1.0 - u) * (1.0 - u);
            m.albedo = lerp(float3(0.54, 1.00, 1.00), float3(0.18, 0.74, 0.82), u);
            m.rough = 0.38;
            m.spec = 0.18;
        }
    } else if (preset == 4) {
        // Skin / Surface
        if (t < 0.21) return m;
        if (t < 0.46) {
            float u = (t - 0.21) / 0.25;
            m.density = 0.58 * u * u;
            m.albedo = lerp(float3(0.78, 0.52, 0.40), float3(0.93, 0.75, 0.63), u);
            m.rough = 0.40;
            m.spec = 0.24;
        } else {
            float u = (t - 0.46) / 0.54;
            m.density = 0.58 + 0.38 * u;
            m.albedo = lerp(float3(0.93, 0.75, 0.63), float3(0.98, 0.91, 0.83), u);
            m.rough = 0.35;
            m.spec = 0.28;
        }
    } else {
        // Brain (3D T1 MRI after skull-strip: crisp sulci/gyri, warm pinkish-beige cortex, pale cream WM)
        if (t < 0.22) return m;
        if (t < 0.50) {
            float u = (t - 0.22) / 0.28;
            m.density = 0.78 * u * u;
            m.albedo = lerp(float3(0.80, 0.58, 0.52), float3(0.90, 0.74, 0.67), u);
            m.rough = 0.32;
            m.spec = 0.32;
        } else if (t < 0.85) {
            float u = (t - 0.50) / 0.35;
            m.density = 0.78 + 0.18 * u;
            m.albedo = lerp(float3(0.90, 0.74, 0.67), float3(0.97, 0.92, 0.87), u);
            m.rough = 0.28;
            m.spec = 0.36;
        } else {
            float u = (t - 0.85) / 0.15;
            m.density = 0.96 + 0.04 * u;
            m.albedo = lerp(float3(0.97, 0.92, 0.87), float3(0.99, 0.96, 0.92), u);
            m.rough = 0.30;
            m.spec = 0.32;
        }
    }
    return m;
}

// Extinction density at a volume index: same TF + W/L + clip box + cut mask +
// lungs FOV-border rejection as CSCinematic.
float lvDensityAt(float3 pIdx, float lower, float valueScale, int preset, bool clipOn, bool cutOn,
                  float3 cminIdx, float3 cmaxIdx)
{
    if (!insideVolume(pIdx)) return 0.0;
    if (clipOn && (pIdx.x < cminIdx.x || pIdx.y < cminIdx.y || pIdx.z < cminIdx.z ||
                   pIdx.x > cmaxIdx.x || pIdx.y > cmaxIdx.y || pIdx.z > cmaxIdx.z)) return 0.0;
    if (isCutOut(pIdx, cutOn)) return 0.0;
    float rawVal = sampleAt(pIdx);
    if (preset == 3) {
        if (rawVal < -920.0) return 0.0;
        if (sampleAt(pIdx + float3(1.5, 0.0, 0.0)) < -1400.0 ||
            sampleAt(pIdx - float3(1.5, 0.0, 0.0)) < -1400.0 ||
            sampleAt(pIdx + float3(0.0, 1.5, 0.0)) < -1400.0 ||
            sampleAt(pIdx - float3(0.0, 1.5, 0.0)) < -1400.0) return 0.0;
    }
    float tNorm = saturate((rawVal - lower) * valueScale);
    return cinematicTF(tNorm, preset).density;
}

// Deterministic Beer-Lambert transmittance toward a studio light.
float lvTransmittance(float3 posMm, float3 dirMm, float3 bminMm, float3 bmaxMm, float3 invSpacing,
                      float sigmaMax, float lower, float valueScale, int preset, bool clipOn,
                      bool cutOn, float3 cminIdx, float3 cmaxIdx, int steps, float voxelMm)
{
    float3 ro = posMm + dirMm * (0.6 * voxelMm);
    float t0, t1;
    if (!intersectBox(ro, dirMm, bminMm, bmaxMm, t0, t1)) return 1.0;
    float ta = max(t0, 0.0);
    float len = t1 - ta;
    if (len <= 0.0) return 1.0;
    float ds = len / (float)steps;
    float tau = 0.0;
    [loop]
    for (int i = 0; i < steps; ++i) {
        float3 pIdx = (ro + dirMm * (ta + ((float)i + 0.5) * ds)) * invSpacing;
        tau += lvDensityAt(pIdx, lower, valueScale, preset, clipOn, cutOn, cminIdx, cmaxIdx) * ds;
    }
    return exp(-sigmaMax * tau);
}

[numthreads(4, 4, 4)]
void CSLightVolume(uint3 id : SV_DispatchThreadID)
{
    int n = (int)(dims.w + 0.5);
    if ((int)id.x >= n || (int)id.y >= n || (int)id.z >= n) return;

    const float lower = forwardStep.w;
    const float valueScale = windowParams.x;
    const float opacityScale = clamp(windowParams.y, 0.15, 2.0);
    const int preset = (int)(extraParams.x + 0.5);
    const int quality = clamp((int)(extraParams.w + 0.5), 0, 2);
    const int flags = (int)(clipMin.w + 0.5);
    const bool clipOn = (flags & 1) != 0;
    const bool cutOn = (flags & 2) != 0;

    const float3 invSpacing = float3(
        rightStep.w > 1e-4 ? rightStep.w : 1.0,
        upStep.w > 1e-4 ? upStep.w : 1.0,
        clipMax.w > 1e-4 ? clipMax.w : 1.0);
    const float3 spacing = 1.0 / invSpacing;
    const float voxelMm = max(min(spacing.x, min(spacing.y, spacing.z)), 0.25);
    const float volDiagMm = max(length(dims.xyz * spacing), 1.0);
    const float sigmaMax = min(0.65 / voxelMm, 210.0 / volDiagMm) * opacityScale;

    float3 cminIdx = float3(-0.5, -0.5, -0.5);
    float3 cmaxIdx = dims.xyz - 0.5;
    if (clipOn) {
        cminIdx = max(cminIdx, clipMin.xyz * dims.xyz - 0.5);
        cmaxIdx = min(cmaxIdx, clipMax.xyz * dims.xyz - 0.5);
    }
    const float3 bminMm = cminIdx * spacing;
    const float3 bmaxMm = cmaxIdx * spacing;

    const float3 keyDir = normalize(lightParams.xyz);
    const float3 fillDir = normalize(float3(lightParams.w, windowParams.z, windowParams.w));

    float3 uvw = ((float3)id + 0.5) / (float)n;
    float3 pIdx = uvw * dims.xyz - 0.5;
    float3 pMm = pIdx * spacing;

    float dens = lvDensityAt(pIdx, lower, valueScale, preset, clipOn, cutOn, cminIdx, cmaxIdx);

    // Neighbourhood: blurred density (A) and a cheap occupancy test.
    const float aoR1 = max(2.0 * voxelMm, 0.012 * volDiagMm);
    const float aoR2 = max(5.0 * voxelMm, 0.035 * volDiagMm);
    const float3 ax[6] = {float3(1, 0, 0), float3(-1, 0, 0), float3(0, 1, 0),
                          float3(0, -1, 0), float3(0, 0, 1), float3(0, 0, -1)};
    float nearSum = dens;
    float nearMax = dens;
    [unroll]
    for (int k = 0; k < 6; ++k) {
        float d = lvDensityAt((pMm + ax[k] * aoR1) * invSpacing, lower, valueScale, preset,
                              clipOn, cutOn, cminIdx, cmaxIdx);
        nearSum += d;
        nearMax = max(nearMax, d);
    }
    float blurred = nearSum / 7.0;

    // Empty space far from any tissue: fully lit, no occlusion (fast path).
    if (nearMax < 0.004) {
        lightVolume[id] = float4(1.0, 1.0, 1.0, 0.0);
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
    [unroll]
    for (int a = 0; a < 6; ++a) {
        float d1 = lvDensityAt((pMm + ax[a] * aoR1) * invSpacing, lower, valueScale, preset,
                               clipOn, cutOn, cminIdx, cmaxIdx);
        float d2 = lvDensityAt((pMm + ax[a] * aoR2) * invSpacing, lower, valueScale, preset,
                               clipOn, cutOn, cminIdx, cmaxIdx);
        occ += 0.6 * d1 + 0.4 * d2;
        wSum += 1.0;
    }
    if (quality >= 2) {
        const float3 dg[4] = {float3(0.577, 0.577, 0.577), float3(-0.577, 0.577, 0.577),
                              float3(0.577, -0.577, 0.577), float3(0.577, 0.577, -0.577)};
        [unroll]
        for (int b = 0; b < 4; ++b) {
            float d = lvDensityAt((pMm + dg[b] * aoR2) * invSpacing, lower, valueScale, preset,
                                  clipOn, cutOn, cminIdx, cmaxIdx);
            occ += 0.5 * d;
            wSum += 0.5;
        }
    }
    float ao = saturate(1.0 - 1.15 * occ / max(wSum, 1e-3));
    // Deep inside tissue the neighbourhood is dense: keep a floor so cavities stay readable.
    ao = lerp(0.25, 1.0, ao);

    lightVolume[id] = float4(keyT, fillT, ao, saturate(blurred));
}
)";


// Gentle 3x3 edge-preserving bilateral denoise pass on the accumulated Cinematic buffer.
// Runs after CSCinematic when spp >= 16 to remove residual Monte Carlo grain while keeping
// fine vessel, rib, and cortical sulci edges razor-sharp.
constexpr const char* kCinematicDenoiseShaderSource = R"(
cbuffer TraceParams : register(b0)
{
    float4 dims;
    float4 origin;
    float4 rightStep;
    float4 upStep;
    float4 forwardStep;
    float4 windowParams;
    float4 lightParams;
    float4 outputParams;
    float4 extraParams;
    float4 clipMin;
    float4 clipMax;
};

RWTexture2D<float4> output : register(u0);
RWStructuredBuffer<float4> accum : register(u1);

float3 acesToneMap(float3 x)
{
    const float a = 2.51;
    const float b = 0.03;
    const float c = 2.43;
    const float d = 0.59;
    const float e = 0.14;
    return saturate((x * (a * x + b)) / (x * (c * x + d) + e));
}

float3 evalTone(float4 acc)
{
    float3 hdr = (acc.rgb / max(acc.a, 1.0)) * 1.25;
    float3 mapped = acesToneMap(hdr);
    return pow(max(mapped, 0.0), 1.0 / 2.2);
}

[numthreads(8, 8, 1)]
void CSCinematicDenoise(uint3 id : SV_DispatchThreadID)
{
    int outW = (int)outputParams.x;
    int outH = (int)outputParams.y;
    if ((int)id.x >= outW || (int)id.y >= outH) return;

    float4 centerAcc = accum[id.y * (uint)outW + id.x];
    float3 center = evalTone(centerAcc);
    float spp = max(centerAcc.a, 1.0);

    // Smoothly tighten range sigma as spp grows so high-spp frames stay razor-sharp.
    float sigmaR = lerp(0.13, 0.048, saturate((spp - 16.0) / 240.0));
    float invTwoSigmaR2 = 0.5 / max(sigmaR * sigmaR, 1e-5);

    float3 sum = float3(0.0, 0.0, 0.0);
    float wSum = 0.0;
    [unroll]
    for (int dy = -1; dy <= 1; ++dy) {
        int ny = clamp((int)id.y + dy, 0, outH - 1);
        [unroll]
        for (int dx = -1; dx <= 1; ++dx) {
            int nx = clamp((int)id.x + dx, 0, outW - 1);
            float3 nb = evalTone(accum[(uint)ny * (uint)outW + (uint)nx]);
            float3 diff = nb - center;
            float dist2 = dot(diff, diff);
            float wSpatial = (dx == 0 && dy == 0) ? 1.0 : ((dx == 0 || dy == 0) ? 0.60 : 0.36);
            float w = wSpatial * exp(-dist2 * invTwoSigmaR2);
            sum += nb * w;
            wSum += w;
        }
    }

    output[id.xy] = float4(sum / max(wSum, 1e-5), 1.0);
}
)";

}  // namespace pet_shader
