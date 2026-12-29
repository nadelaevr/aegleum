#include <cmath>
#include <cstdio>
#include <vector>

#include "pet/vr_render.hpp"

namespace {

int g_failures = 0;

void check(bool cond, const char* msg) {
  if (!cond) {
    std::printf("FAIL: %s\n", msg);
    ++g_failures;
  }
}

}  // namespace

int main() {
  // 1. Transfer function clinical thresholds & monotonicity
  {
    // Bone: zero opacity below t=0.44 (at W1500/L300: < +210 HU -> zero headrest/table/soft tissue)
    check(pet::evalVrTransferFunction(0.0f, 0).a == 0.0f, "Bone air transparent");
    check(pet::evalVrTransferFunction(0.35f, 0).a == 0.0f, "Bone headrest/soft tissue transparent");
    check(pet::evalVrTransferFunction(0.43f, 0).a == 0.0f, "Bone below cutoff transparent");
    const auto boneMid = pet::evalVrTransferFunction(0.65f, 0);
    const auto boneHi = pet::evalVrTransferFunction(0.95f, 0);
    check(boneMid.a > 0.3f && boneHi.a >= boneMid.a, "Bone opacity monotonic");
    check(boneHi.r > 0.95f && boneHi.g > 0.93f && boneHi.b > 0.88f, "Bone warm ivory color");

    // Angio: zero opacity below t=0.39, vivid scarlet vessels, ivory calcifications/bone
    check(pet::evalVrTransferFunction(0.0f, 1).a == 0.0f, "Angio air transparent");
    check(pet::evalVrTransferFunction(0.38f, 1).a == 0.0f, "Angio headrest/soft tissue transparent");
    const auto vessel = pet::evalVrTransferFunction(0.55f, 1);
    check(vessel.a > 0.4f, "Angio vessel visible");
    check(vessel.r > 0.85f && vessel.r > vessel.g * 3.0f, "Angio vessel bright scarlet");
    const auto calc = pet::evalVrTransferFunction(0.90f, 1);
    check(calc.a >= vessel.a, "Angio opacity monotonic (no discontinuity)");
    check(calc.r > 0.95f && calc.g > 0.90f && calc.b > 0.82f, "Angio calcification/bone ivory");

    // Lungs / Airways: RadiAnt-style band-pass (WL -538, WW 410 -> -743..-333 HU),
    // translucent glowing cyan airways/vessels, and 0 opacity at t >= 0.92 so chest wall stays transparent.
    {
      const auto lw = pet::vrPresetDefaultWindow(3);
      const double lowerHu = lw.level - 0.5 * lw.width;
      check(lowerHu >= -920.5, "Lungs default lower HU strictly above outside air");
      check(pet::evalVrTransferFunction(0.03f, 3).a == 0.0f, "Lungs below cutoff transparent");
      const auto paren = pet::evalVrTransferFunction(0.30f, 3);
      check(paren.a > 0.0f && paren.a < 0.10f && paren.b > paren.r && paren.g > paren.r,
            "Lungs parenchyma airy cyan");
      const auto airway = pet::evalVrTransferFunction(0.65f, 3);
      check(airway.a > 0.10f && airway.b > airway.r && airway.g > airway.r,
            "Lungs airways/vessels luminous cyan");
      check(pet::evalVrTransferFunction(0.95f, 3).a == 0.0f,
            "Lungs band-pass transparent above chest-wall cutoff");
    }

    // Monotonic opacity across all non-band-pass presets (Bone, Angio, Soft, Skin, Brain)
    for (int p = 0; p < 6; ++p) {
      if (p == 3) continue; // Lungs/Airways is intentionally a band-pass TF
      float prevA = 0.0f;
      bool mono = true;
      for (int i = 0; i <= 100; ++i) {
        const float a = pet::evalVrTransferFunction(i / 100.0f, p).a;
        if (a + 1e-5f < prevA) mono = false;
        prevA = a;
      }
      check(mono, "Preset opacity monotonic");
    }
  }

  // 2. Step-size opacity correction invariance
  {
    const float aRef = 0.4f;
    const float aFull = pet::correctStepOpacity(aRef, 1.0f, 1.0f);
    const float aHalf = pet::correctStepOpacity(aRef, 0.5f, 1.0f);
    const float composedTwoHalves = aHalf + (1.0f - aHalf) * aHalf;
    check(std::fabs(composedTwoHalves - aFull) < 1e-5f,
          "Two 0.5mm steps compose identically to one 1.0mm step");
  }

  // 3. 3D Scissor Cut Mask projection, Cut-Inside, Keep-Inside, Undo, Reset
  {
    const double rowDir[3] = {1.0, 0.0, 0.0};
    const double colDir[3] = {0.0, 1.0, 0.0};
    const double normDir[3] = {0.0, 0.0, 1.0};
    const auto proj = pet::buildVrCutProjection(
        64, 64, 64, 0.5, 0.5, 1.0, rowDir, colDir, normDir, 0.0, 0.0, 1.0, 512, 512);
    check(proj.valid, "VrCutProjection valid");

    // Volume center (31.5, 31.5, 31.5) must project to (0.5, 0.5)
    float cu = 0.0f, cv = 0.0f;
    proj.projectVoxel(31.5, 31.5, 31.5, cu, cv);
    check(std::fabs(cu - 0.5f) < 0.01f && std::fabs(cv - 0.5f) < 0.01f,
          "Volume center projects to (0.5, 0.5)");

    pet::VrCutMask mask;
    mask.resetForVolume(64, 64, 64);
    check(!mask.active(), "Mask initially inactive");

    // Cut left half (u in [0.0, 0.5], v in [0.0, 1.0])
    pet::VrCutOp op1;
    op1.proj = proj;
    op1.keepInside = false;
    op1.polygon = {{0.0f, 0.0f}, {0.5f, 0.0f}, {0.5f, 1.0f}, {0.0f, 1.0f}};
    mask.pushCut(op1);
    check(mask.active() && mask.ops.size() == 1, "Cut op1 applied");

    auto countVisible = [&](const pet::VrCutMask& m) {
      std::size_t n = 0;
      for (auto v : m.data) if (v != 0) ++n;
      return n;
    };
    const std::size_t totalVoxels = 64u * 64u * 64u;
    const std::size_t visAfter1 = countVisible(mask);
    check(visAfter1 > totalVoxels * 40 / 100 && visAfter1 < totalVoxels * 60 / 100,
          "Cut left half removes ~50% of volume");

    // Second cut from 90-degree rotated angle: Keep-Inside central box [0.35..0.65]^2
    const auto projSide = pet::buildVrCutProjection(
        64, 64, 64, 0.5, 0.5, 1.0, rowDir, colDir, normDir, 90.0, 0.0, 1.0, 512, 512);
    pet::VrCutOp op2;
    op2.proj = projSide;
    op2.keepInside = true;
    op2.polygon = {{0.35f, 0.35f}, {0.65f, 0.35f}, {0.65f, 0.65f}, {0.35f, 0.65f}};
    mask.pushCut(op2);
    const std::size_t visAfter2 = countVisible(mask);
    check(visAfter2 > 0 && visAfter2 < visAfter1,
          "Sequential Keep-Inside cut from rotated angle further reduces visible volume");

    // Undo op2 -> must restore exact visAfter1
    check(mask.undo(), "Undo op2 succeeds");
    check(mask.ops.size() == 1 && countVisible(mask) == visAfter1,
          "Undo restores exact previous cut state");

    // Undo op1 -> mask becomes inactive
    check(mask.undo(), "Undo op1 succeeds");
    check(!mask.active(), "Mask inactive after undoing all ops");

    // Re-push and clearAll
    mask.pushCut(op1);
    check(mask.active(), "Re-push activates mask");
    check(mask.clearAll() && !mask.active(), "clearAll resets mask");
  }

  if (g_failures > 0) {
    std::printf("vr_render_test: %d failures\n", g_failures);
    return 1;
  }
  std::printf("vr_render_test: all checks passed\n");
  return 0;
}
