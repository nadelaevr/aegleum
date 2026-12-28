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
    if (preset == 3) return 0.10;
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
        // Лёгкие / воздухоносные пути.
        if (t < 0.10) { return float4(0, 0, 0, 0); }
        else if (t < 0.32) {
            float u = (t - 0.10) / 0.22;
            a = 0.26 * u * u;
            rgb = lerp(float3(0.14, 0.48, 0.68), float3(0.35, 0.80, 0.88), u);
        } else if (t < 0.62) {
            float u = (t - 0.32) / 0.30;
            a = 0.26 + 0.36 * u;
            rgb = lerp(float3(0.72, 0.54, 0.28), float3(0.95, 0.78, 0.45), u);
        } else {
            float u = (t - 0.62) / 0.38;
            a = 0.62 + 0.30 * u;
            rgb = lerp(float3(0.94, 0.88, 0.80), float3(1.00, 0.98, 0.94), u);
        }
    } else {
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
    }
    return float4(rgb, saturate(a * windowParams.y));
}

// Outward physical-space surface gradient (accounting for anisotropic voxel spacing).
// Negated because HU increases inward from air/tissue into vessel/bone.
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
    const float cutoffHu = lower + presetCutoffT(presetOrMap) / max(valueScale, 1e-9);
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
            float3 g = outwardGradientAt(p, invSpacing);
            float gLen = length(g);
            float3 N = gLen > 1e-4 ? (g / gLen) : viewDir;
            float surf = clamp(gLen / gradScale, 0.15, 1.0);
            float diff = saturate(dot(N, lightDir));
            float fill = saturate(dot(N, fillDir)) * 0.26;
            float spec = pow(saturate(dot(N, H)), 48.0) * surf;
            float rim = pow(1.0 - saturate(dot(N, viewDir)), 3.0) * 0.14 * surf;
            float3 shaded = tf.rgb * (ambient + diffuse * (diff + fill) + rim) +
                            float3(1.0, 0.98, 0.95) * (specular * spec);
            acc += (1.0 - alpha) * a * shaded;
            alpha += (1.0 - alpha) * a;
        }
        t += 1.0;
    }
    output[id.xy] = float4(acc, 1);
}
)";

}  // namespace pet_shader
