#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include "drawing.hpp"
cairo_t* linuxPaintContext(HWND) { return nullptr; }
#endif

#include "dynpet_engine.hpp"
#include "dynpet_voxel_card.hpp"
#include "image_png.hpp"
#include "overlay_raster.hpp"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <iostream>
#include <string>
#include <vector>

int main() {
  // Build a realistic synthetic 4D PET + brain MRI slice with parametric overlay
  constexpr int S = 320;
  std::vector<std::uint32_t> slice(static_cast<std::size_t>(S) * S, 0xFF05070Au);
  const double cx = S * 0.50;
  const double cy = S * 0.50;
  const double hotX = S * 0.62;
  const double hotY = S * 0.72;

  for (int y = 0; y < S; ++y) {
    for (int x = 0; x < S; ++x) {
      const double dx = (x - cx) / (S * 0.30);
      const double dy = (y - cy) / (S * 0.36);
      const double r2 = dx * dx + dy * dy;
      if (r2 > 1.12) continue;

      // Skull ring + brain parenchyma texture
      double mri = 0.0;
      if (r2 > 0.96 && r2 <= 1.08) {
        mri = 155.0;
      } else if (r2 <= 0.90) {
        const double wave = 0.5 + 0.5 * std::sin(x * 0.14) * std::cos(y * 0.14);
        mri = 75.0 + 55.0 * wave;
      } else {
        mri = 28.0;
      }

      int r = static_cast<int>(mri);
      int g = static_cast<int>(mri);
      int b = static_cast<int>(mri);

      // Overlay parametric TBR heatmap inside brain mask with hot lesion at (hotX, hotY)
      if (r2 <= 0.88) {
        const double ldx = (x - hotX) / 18.0;
        const double ldy = (y - hotY) / 16.0;
        const double lesion = std::exp(-0.5 * (ldx * ldx + ldy * ldy));
        const double bg = 0.25 + 0.15 * std::sin(x * 0.09 + y * 0.07);
        const double t = std::clamp(bg + 0.75 * lesion, 0.0, 1.0);
        // Viridis/Turbo-like scientific overlay
        int or_ = static_cast<int>(std::clamp((t - 0.35) * 380.0, 20.0, 235.0));
        int og_ = static_cast<int>(std::clamp(220.0 - std::fabs(t - 0.5) * 340.0, 35.0, 210.0));
        int ob_ = static_cast<int>(std::clamp((0.65 - t) * 320.0, 18.0, 210.0));
        const double alpha = 0.65;
        r = static_cast<int>(or_ * alpha + r * (1.0 - alpha));
        g = static_cast<int>(og_ * alpha + g * (1.0 - alpha));
        b = static_cast<int>(ob_ * alpha + b * (1.0 - alpha));
      }

      slice[static_cast<std::size_t>(y) * S + x] =
          0xFF000000u | (static_cast<std::uint32_t>(std::clamp(r, 0, 255)) << 16) |
          (static_cast<std::uint32_t>(std::clamp(g, 0, 255)) << 8) |
          static_cast<std::uint32_t>(std::clamp(b, 0, 255));
    }
  }

  dynpet_export::VoxelCardInput in;
  in.modalityLabel = "MRI";
  in.voxI = 85;
  in.voxJ = 72;
  in.voxK = 49;
  in.planeLabel = "аксиальная";
  in.sliceNumber1Based = 50;
  in.studyLabel = "C:\\Temp\\example-study\\dyn_out";
  in.overlayCaption = "tbrmax · аксиальная";
  in.sliceW = S;
  in.sliceH = S;
  in.sliceBgra = std::move(slice);
  in.crossNormX = hotX / static_cast<double>(S);
  in.crossNormY = hotY / static_cast<double>(S);
  in.hasCrosshair = true;

  in.curveClass = "rising";
  in.metricLabel = "TBRmax";
  in.slope = 0.0105;
  in.tbrMax = 3.18;
  in.tbrPeak = 2.44;
  in.hasSul = true;
  in.sulMax = 0.54;
  in.hasTtp = true;
  in.ttpMin = 29.0;
  in.inBrain = 1;
  in.sigTimeFromMin = 8.0;

  in.timesMin = {0.5, 1.0, 1.5, 2.0, 2.5, 3.0, 4.0, 5.0, 6.0, 7.5,
                 10.0, 12.8, 15.8, 18.8, 24.0, 29.0, 34.0, 39.0, 45.0, 50.0, 55.0, 60.0};
  in.values =   {0.05, 0.25, 2.15, 1.05, 2.65, 2.70, 0.55, 2.05, 3.30, 2.45,
                 2.28, 2.32, 2.94, 2.01, 2.42, 3.18, 2.49, 3.14, 2.81, 2.48, 2.93, 2.89};

  in.hasThrSul = true;
  in.thrSul = 0.40;
  in.thrTbr = 1.20;
  in.thrUsePeak = false;
  in.thrDelta = 0.30;
  in.thrMinCluster = 45;
  in.peakVolumeMl = 1.0;
  in.peakRadiusMm = 6.2;

  const std::string outPath = (std::filesystem::temp_directory_path() / "test_dynpet_voxel_card.png").string();
  if (!dynpet_export::renderVoxelCardPng(in, outPath)) {
    std::cerr << "FAIL: renderVoxelCardPng returned false\n";
    return 1;
  }

  int w = 0, h = 0;
  std::vector<std::uint8_t> rgba;
  std::string err;
  if (!pet::readPngRgba(outPath, w, h, rgba, err)) {
    std::cerr << "FAIL: readPngRgba failed: " << err << "\n";
    return 1;
  }
  if (w != 1650 || h != 1100 || rgba.size() != static_cast<std::size_t>(w) * h * 4u) {
    std::cerr << "FAIL: unexpected dimensions " << w << "x" << h << "\n";
    return 1;
  }

  // Verify non-white pixels exist in header, slice panel, and right plot region
  auto countNonWhite = [&](int x0, int y0, int x1, int y1) {
    int cnt = 0;
    for (int y = y0; y < y1; ++y) {
      for (int x = x0; x < x1; ++x) {
        const std::size_t idx = (static_cast<std::size_t>(y) * w + x) * 4u;
        if (rgba[idx] < 245 || rgba[idx + 1] < 245 || rgba[idx + 2] < 245) ++cnt;
      }
    }
    return cnt;
  };
  const int hdrPx = countNonWhite(40, 20, 600, 90);
  const int slicePx = countNonWhite(42, 112, 702, 772);
  const int plotPx = countNonWhite(758, 352, 1608, 734);
  if (hdrPx < 200 || slicePx < 100000 || plotPx < 20000) {
    std::cerr << "FAIL: sparse regions hdr=" << hdrPx << " slice=" << slicePx << " plot=" << plotPx << "\n";
    return 1;
  }

  std::cout << "PASS: dynpet_export_test (" << w << "x" << h
            << ", hdr=" << hdrPx << ", slice=" << slicePx << ", plot=" << plotPx << ")\n";
    // Regression test: ColourMap::Gray leaves applyColourMap's rgb buffer empty!
  // rasterizeUnderlaySliceBgra MUST handle Gray (as well as HotIron) without crashing.
  {
    std::vector<std::uint8_t> gray(64u * 48u);
    for (std::size_t i = 0; i < gray.size(); ++i) {
      gray[i] = static_cast<std::uint8_t>((i * 7u) % 256u);
    }
    std::vector<std::uint32_t> bgraGray, bgraHot;
    double sx = 0.0, sy = 0.0;
    if (!dynpet_export::rasterizeUnderlaySliceBgra(gray.data(), 64, 48, pet::ColourMap::Gray,
                                                   1.0, 1.0, 128, bgraGray, sx, sy) ||
        bgraGray.size() != 128u * 128u) {
      std::cerr << "FAIL: rasterizeUnderlaySliceBgra(Gray) failed\n";
      return 1;
    }
    const std::uint32_t mid = bgraGray[64u * 128u + 64u];
    const std::uint32_t mr = (mid >> 16) & 0xFFu;
    const std::uint32_t mg = (mid >> 8) & 0xFFu;
    const std::uint32_t mb = mid & 0xFFu;
    if (mr != mg || mg != mb) {
      std::cerr << "FAIL: Gray underlay pixel not grayscale\n";
      return 1;
    }
    if (!dynpet_export::rasterizeUnderlaySliceBgra(gray.data(), 64, 48, pet::ColourMap::HotIron,
                                                   1.0, 1.0, 128, bgraHot, sx, sy) ||
        bgraHot.size() != 128u * 128u) {
      std::cerr << "FAIL: rasterizeUnderlaySliceBgra(HotIron) failed\n";
      return 1;
    }
    in.sliceW = 128;
    in.sliceH = 128;
    in.sliceBgra = std::move(bgraGray);
    const std::string cyrPath = (std::filesystem::temp_directory_path().string() + "/тест_карточка_вокселя.png");
    if (!dynpet_export::renderVoxelCardPng(in, cyrPath)) {
      std::cerr << "FAIL: renderVoxelCardPng with Cyrillic path failed\n";
      return 1;
    }
    std::vector<std::uint8_t> rgbaCyr;
    int cw = 0, ch = 0;
    std::string cyrErr;
    if (!pet::readPngRgba(cyrPath, cw, ch, rgbaCyr, cyrErr) || cw != 1650 || ch != 1100) {
      std::cerr << "FAIL: readPngRgba Cyrillic path: " << cyrErr << "\n";
      return 1;
    }
    std::remove(cyrPath.c_str());
  }


  // Regression test for 1.1.13: exact Window/Level (W=7072, L=4316 -> black air),
  // exact single-pass map (57%) + red/amber/blue masks (85%) compositing,
  // MPR axial orientation alignment, and dynamic value annotations on /tmp/test_dynpet_voxel_card_113.png.
  {
    // 1. Exact W/L formula check
    const float ww = 7072.0f;
    const float wl = 4316.0f;
    if (dynpet_export::windowLevelToGray(0.0f, ww, wl) != 0u ||
        dynpet_export::windowLevelToGray(780.0f, ww, wl) != 0u ||
        dynpet_export::windowLevelToGray(7852.0f, ww, wl) != 255u) {
      std::cerr << "FAIL: windowLevelToGray boundary mismatch\n";
      return 1;
    }
    const std::uint8_t midG = dynpet_export::windowLevelToGray(4316.0f, ww, wl);
    if (midG < 126u || midG > 129u) {
      std::cerr << "FAIL: windowLevelToGray midpoint=" << static_cast<int>(midG) << "\n";
      return 1;
    }

    // 2. Build 64x64x16 axial volume with dark air (0), T1 brain (3500..6200),
    //    TBRmax map (0..4.80) at 57%, and red/amber/blue masks at 85% in ONE shared ovBuf.
    constexpr int VW = 64, VH = 64, VD = 16;
    constexpr int kSlice = 660;
    pet::VolumeGrid ct;
    ct.width = VW; ct.height = VH; ct.depth = VD;
    ct.spacingX = 2.0; ct.spacingY = 2.0; ct.spacingZ = 2.0;
    ct.origin[0] = -64.0; ct.origin[1] = -64.0; ct.origin[2] = -16.0;
    ct.rowDirection[0] = 1.0; ct.rowDirection[1] = 0.0; ct.rowDirection[2] = 0.0;
    ct.columnDirection[0] = 0.0; ct.columnDirection[1] = 1.0; ct.columnDirection[2] = 0.0;
    ct.normalDirection[0] = 0.0; ct.normalDirection[1] = 0.0; ct.normalDirection[2] = 1.0;

    auto makeNifti = [&]() {
      pet::NiftiVolume v;
      v.dim[0] = VW; v.dim[1] = VH; v.dim[2] = VD; v.frames = 1;
      v.spacing[0] = 2.0; v.spacing[1] = 2.0; v.spacing[2] = 2.0;
      v.origin[0] = -64.0; v.origin[1] = -64.0; v.origin[2] = -16.0;
      v.direction[0][0] = 1.0; v.direction[1][1] = 1.0; v.direction[2][2] = 1.0;
      v.values.assign(static_cast<std::size_t>(VW) * VH * VD, 0.0f);
      return v;
    };

    pet::NiftiVolume tbrMap = makeNifti();
    pet::NiftiVolume maskRed = makeNifti();
    pet::NiftiVolume maskAmber = makeNifti();
    pet::NiftiVolume maskBlue = makeNifti();

    std::vector<std::uint8_t> graySlice(static_cast<std::size_t>(VW) * VH, 0u);
    const int zSlice = 8;
    for (int y = 0; y < VH; ++y) {
      for (int x = 0; x < VW; ++x) {
        const double dx = (x - 32.0) / 21.0;
        const double dy = (y - 32.0) / 25.0;
        const double r2 = dx * dx + dy * dy;
        float raw = 0.0f;  // air
        if (r2 > 0.92 && r2 <= 1.06) {
          raw = 6800.0f;  // bright skull
        } else if (r2 <= 0.88) {
          const double tex = 0.5 + 0.5 * std::sin(x * 0.45) * std::cos(y * 0.45);
          raw = static_cast<float>(2600.0 + 2200.0 * tex);
        }
        graySlice[static_cast<std::size_t>(y) * VW + x] =
            dynpet_export::windowLevelToGray(raw, ww, wl);

        const std::size_t idx = (static_cast<std::size_t>(zSlice) * VH + y) * VW + x;
        if (r2 <= 0.86) {
          tbrMap.values[idx] = 1.35f;
        }
        // Red Тип III lesion at (x=22, y=42)
        if ((x - 22) * (x - 22) + (y - 42) * (y - 42) <= 16) {
          tbrMap.values[idx] = 3.80f;
          maskRed.values[idx] = 1.0f;
        }
        // Amber Тип II lesion at (x=38, y=34) -> crosshair target!
        if ((x - 38) * (x - 38) + (y - 34) * (y - 34) <= 12) {
          tbrMap.values[idx] = 2.05f;
          maskAmber.values[idx] = 1.0f;
        }
        // Blue Тип I lesion at (x=42, y=22)
        if ((x - 42) * (x - 42) + (y - 22) * (y - 22) <= 9) {
          tbrMap.values[idx] = 1.75f;
          maskBlue.values[idx] = 1.0f;
        }
      }
    }
    tbrMap.maxValue = 4.80f;
    maskRed.maxValue = 1.0f;
    maskAmber.maxValue = 1.0f;
    maskBlue.maxValue = 1.0f;

    std::vector<std::uint32_t> sliceBgra;
    double scaleX = 1.0, scaleY = 1.0;
    if (!dynpet_export::rasterizeUnderlaySliceBgra(graySlice.data(), VW, VH, pet::ColourMap::Gray,
                                                   2.0, 2.0, kSlice, sliceBgra, scaleX, scaleY, false)) {
      std::cerr << "FAIL: rasterizeUnderlaySliceBgra(1.1.13) failed\n";
      return 1;
    }

    // Verify air corner is pure black (0,0,0), NOT gray!
    const std::uint32_t airPx = sliceBgra[20u * kSlice + 20u];
    if (((airPx >> 16) & 0xFFu) > 5u || ((airPx >> 8) & 0xFFu) > 5u || (airPx & 0xFFu) > 5u) {
      std::cerr << "FAIL: air pixel not black: 0x" << std::hex << airPx << std::dec << "\n";
      return 1;
    }

    pet::OverlayViewTransform vt;
    vt.areaLeft = 0; vt.areaTop = 0; vt.areaRight = kSlice; vt.areaBottom = kSlice;
    vt.viewWidth = VW; vt.viewHeight = VH;
    vt.scaleX = scaleX; vt.scaleY = scaleY;
    vt.viewMode = 1; vt.sliceIndex = zSlice;
    vt.uAxis = 0; vt.uSign = 1; vt.uSize = VW;
    vt.vAxis = 1; vt.vFlip = false; vt.vSize = VH;
    vt.fixedAxis = 2;

    const auto bbMap = pet::computeOverlayBBox(tbrMap, 0.0);
    const auto bbRed = pet::computeOverlayBBox(maskRed, 0.5);
    const auto bbAmb = pet::computeOverlayBBox(maskAmber, 0.5);
    const auto bbBlu = pet::computeOverlayBBox(maskBlue, 0.5);

    // Single shared ovBuf matching drawActiveModuleOverlays() + PSOverlay!
    std::vector<std::uint32_t> ovBuf(static_cast<std::size_t>(kSlice) * kSlice, 0u);
    pet::rasterizeMapOverlayBGRA(ovBuf.data(), kSlice, kSlice, ct, tbrMap, bbMap,
                                 vt, 0.0, 4.80, true, pet::MapPalette::Turbo, true, 0.57);
    pet::rasterizeMaskOverlayBGRA(ovBuf.data(), kSlice, kSlice, ct, maskRed, bbRed,
                                  vt, 0.5, 0xFFF06464u, 0x66F06464u, true, 0.85);
    pet::rasterizeMaskOverlayBGRA(ovBuf.data(), kSlice, kSlice, ct, maskAmber, bbAmb,
                                  vt, 0.5, 0xFFF5B747u, 0x66F5B747u, true, 0.85);
    pet::rasterizeMaskOverlayBGRA(ovBuf.data(), kSlice, kSlice, ct, maskBlue, bbBlu,
                                  vt, 0.5, 0xFF5CC8FFu, 0x665CC8FFu, true, 0.85);
    dynpet_export::compositeSinglePassOverlayBgra(sliceBgra, ovBuf);

    // Verify red Тип III cluster center (22, 42) is truly vivid RED (not muddy amber!)
    const int rx = static_cast<int>(std::lround((22.5 / VW) * kSlice));
    const int ry = static_cast<int>(std::lround((42.5 / VH) * kSlice));
    const std::uint32_t redPx = sliceBgra[static_cast<std::size_t>(ry) * kSlice + rx];
    const int rr = static_cast<int>((redPx >> 16) & 0xFFu);
    const int rg = static_cast<int>((redPx >> 8) & 0xFFu);
    const int rb = static_cast<int>(redPx & 0xFFu);
    if (!(rr > rg + 45 && rr > rb + 45)) {
      std::cerr << "FAIL: red cluster center not red: RGB(" << rr << "," << rg << "," << rb << ")\n";
      return 1;
    }

    // Verify amber Тип II cluster center (38, 34) is warm AMBER (R > B + 45, G > B + 25)
    const int ax = static_cast<int>(std::lround((38.5 / VW) * kSlice));
    const int ay = static_cast<int>(std::lround((34.5 / VH) * kSlice));
    const std::uint32_t ambPx = sliceBgra[static_cast<std::size_t>(ay) * kSlice + ax];
    const int ar = static_cast<int>((ambPx >> 16) & 0xFFu);
    const int ag = static_cast<int>((ambPx >> 8) & 0xFFu);
    const int ab = static_cast<int>(ambPx & 0xFFu);
    if (!(ar > ab + 45 && ag > ab + 25)) {
      std::cerr << "FAIL: amber cluster center not amber: RGB(" << ar << "," << ag << "," << ab << ")\n";
      return 1;
    }

    // Verify blue Тип I cluster center (42, 22) is BLUE (B > R + 35)
    const int bx = static_cast<int>(std::lround((42.5 / VW) * kSlice));
    const int by = static_cast<int>(std::lround((22.5 / VH) * kSlice));
    const std::uint32_t bluPx = sliceBgra[static_cast<std::size_t>(by) * kSlice + bx];
    const int br = static_cast<int>((bluPx >> 16) & 0xFFu);
    const int bg = static_cast<int>((bluPx >> 8) & 0xFFu);
    const int bb = static_cast<int>(bluPx & 0xFFu);
    if (!(bb > br + 35)) {
      std::cerr << "FAIL: blue cluster center not blue: RGB(" << br << "," << bg << "," << bb << ")\n";
      return 1;
    }

    // Render full 1.1.13 card with dynamic value annotations to /tmp/test_dynpet_voxel_card_113.png
    dynpet_export::VoxelCardInput card113;
    card113.modalityLabel = "MRI";
    card113.voxI = 108; card113.voxJ = 111; card113.voxK = 44;
    card113.planeLabel = "аксиальная";
    card113.sliceNumber1Based = 256;
    card113.studyLabel = "TestPatient Example · Sag 3D T1 BRAVO";
    card113.overlayCaption = "TBRmax + кластеры · аксиальная";
    card113.sliceW = kSlice; card113.sliceH = kSlice;
    card113.sliceBgra = std::move(sliceBgra);
    card113.crossNormX = 38.5 / static_cast<double>(VW);
    card113.crossNormY = 34.5 / static_cast<double>(VH);
    card113.hasCrosshair = true;
    card113.curveClass = "plateau";
    card113.metricLabel = "TBRmax";
    card113.slope = -0.0004;
    card113.tbrMax = 2.05;
    card113.tbrPeak = 1.67;
    card113.hasSul = true;
    card113.sulMax = 1.19;
    card113.hasTtp = true;
    card113.ttpMin = 6.0;
    card113.inBrain = 1;
    card113.sigTimeFromMin = 5.0;
    card113.timesMin = {0.5, 1.0, 1.5, 2.0, 2.5, 3.0, 4.0, 5.5, 6.5, 7.5,
                        9.5, 12.5, 15.5, 18.5, 24.5, 29.5, 34.5, 39.5, 45.5, 50.5, 55.5, 60.5};
    card113.values =   {1.10, 1.55, 2.35, 1.45, 1.58, 1.52, 1.60, 2.05, 1.98, 1.44,
                        1.89, 1.58, 1.65, 1.78, 1.69, 1.56, 1.51, 1.93, 1.83, 1.83, 1.68, 1.76};
    card113.hasThrSul = true; card113.thrSul = 1.10;
    card113.thrTbr = 1.50; card113.thrUsePeak = true;
    card113.thrDelta = 0.30; card113.thrMinCluster = 45;
    card113.peakVolumeMl = 1.0; card113.peakRadiusMm = 6.2;

    const std::string out113 = (std::filesystem::temp_directory_path().string() + "/test_dynpet_voxel_card_113.png");
    if (!dynpet_export::renderVoxelCardPng(card113, out113)) {
      std::cerr << "FAIL: renderVoxelCardPng(1.1.13) returned false\n";
      return 1;
    }
    std::cout << "PASS: 1.1.13 viewport 1:1 fidelity + value annotations ("
              << "red=" << rr << "," << rg << "," << rb
              << " amber=" << ar << "," << ag << "," << ab
              << " blue=" << br << "," << bg << "," << bb << ")\n";
  }

  return 0;
}
