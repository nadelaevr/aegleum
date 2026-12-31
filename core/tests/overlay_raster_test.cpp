#include "overlay_raster.hpp"
#include "simple_pdf.hpp"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#define CHECK(cond)                                                          \
  do {                                                                       \
    if (!(cond)) {                                                           \
      std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);   \
      return 1;                                                              \
    }                                                                        \
  } while (0)

namespace {

pet::VolumeGrid makeTestGrid(int w, int h, int d) {
  pet::VolumeGrid g;
  g.width = w;
  g.height = h;
  g.depth = d;
  g.spacingX = 1.5;
  g.spacingY = 1.5;
  g.spacingZ = 5.0;
  g.origin[0] = -180.0;
  g.origin[1] = -180.0;
  g.origin[2] = -70.0;
  g.rowDirection[0] = 1.0; g.rowDirection[1] = 0.0; g.rowDirection[2] = 0.0;
  g.columnDirection[0] = 0.0; g.columnDirection[1] = 1.0; g.columnDirection[2] = 0.0;
  g.normalDirection[0] = 0.0; g.normalDirection[1] = 0.0; g.normalDirection[2] = 1.0;
  return g;
}

pet::NiftiVolume makeTestNifti(int nx, int ny, int nz) {
  pet::NiftiVolume v;
  v.dim[0] = nx;
  v.dim[1] = ny;
  v.dim[2] = nz;
  v.frames = 1;
  v.activeFrame = 0;
  v.spacing[0] = 1.5f;
  v.spacing[1] = 1.5f;
  v.spacing[2] = 5.0f;
  v.origin[0] = -180.0f;
  v.origin[1] = -180.0f;
  v.origin[2] = -70.0f;
  v.direction[0][0] = 1.0f; v.direction[0][1] = 0.0f; v.direction[0][2] = 0.0f;
  v.direction[1][0] = 0.0f; v.direction[1][1] = 1.0f; v.direction[1][2] = 0.0f;
  v.direction[2][0] = 0.0f; v.direction[2][1] = 0.0f; v.direction[2][2] = 1.0f;
  v.values.assign(static_cast<std::size_t>(nx) * ny * nz, 0.0f);
  return v;
}

int naiveCountMapHits(const pet::VolumeGrid& ct, const pet::NiftiVolume& vol,
                      const pet::OverlayViewTransform& vt, double low, double high) {
  int hits = 0;
  const double w = static_cast<double>(vt.areaRight - vt.areaLeft);
  const double h = static_cast<double>(vt.areaBottom - vt.areaTop);
  for (int sy = vt.areaTop; sy < vt.areaBottom; ++sy) {
    for (int sx = vt.areaLeft; sx < vt.areaRight; ++sx) {
      const double nx = (sx - vt.areaLeft) / w;
      const double ny = (sy - vt.areaTop) / h;
      const double px = ((nx - 0.5 - vt.panX) / vt.scaleX + 0.5) * vt.viewWidth;
      const double py = ((ny - 0.5 - vt.panY) / vt.scaleY + 0.5) * vt.viewHeight;
      if (px < 0.0 || py < 0.0 || px > vt.viewWidth || py > vt.viewHeight) continue;
      const double vox[3] = {px, py, static_cast<double>(vt.sliceIndex)};
      double mm[3];
      pet::detail::gridPointMmLocal(ct, vox, mm);
      double val = 0.0;
      if (!vol.sampleMm(mm, val)) continue;
      if (std::isfinite(val) && val >= low) ++hits;
    }
  }
  return hits;
}

}  // namespace

int main() {
  const int W = 256, H = 256, D = 28;
  pet::VolumeGrid ct = makeTestGrid(W, H, D);
  pet::NiftiVolume pdff = makeTestNifti(W, H, D);
  pet::NiftiVolume maskL = makeTestNifti(W, H, D);
  pet::NiftiVolume maskR = makeTestNifti(W, H, D);

  for (int z = 0; z < D; ++z) {
    for (int y = 0; y < H; ++y) {
      for (int x = 0; x < W; ++x) {
        const std::size_t idx = (static_cast<std::size_t>(z) * H + y) * W + x;
        const double dx = x - 128.0, dy = y - 128.0;
        if (dx * dx + dy * dy < 95.0 * 95.0) {
          pdff.values[idx] = static_cast<float>(5.0 + 40.0 * (x % 10) / 10.0);
        }
        if (z >= 8 && z <= 20) {
          const double lx = x - 102.0, ly = y - 138.0;
          if (lx * lx + ly * ly <= 14.0 * 14.0) maskL.values[idx] = 1.0f;
          const double rx = x - 154.0, ry = y - 138.0;
          if (rx * rx + ry * ry <= 14.0 * 14.0) maskR.values[idx] = 1.0f;
        }
      }
    }
  }
  pdff.minValue = 0.0f; pdff.maxValue = 45.0f;
  maskL.minValue = 0.0f; maskL.maxValue = 1.0f;
  maskR.minValue = 0.0f; maskR.maxValue = 1.0f;

  const pet::OverlayBBox bbL = pet::computeOverlayBBox(maskL, 0.5);
  const pet::OverlayBBox bbR = pet::computeOverlayBBox(maskR, 0.5);
  const pet::OverlayBBox bbPdff = pet::computeOverlayBBox(pdff, 10.0);
  CHECK(bbL.valid && bbL.minK == 8 && bbL.maxK == 20);
  CHECK(bbR.valid && bbR.minK == 8 && bbR.maxK == 20);
  CHECK(bbPdff.valid);

  const int fbW = 1200, fbH = 900;
  std::vector<std::uint32_t> fb(static_cast<std::size_t>(fbW) * fbH, 0x00FF00FF);
  pet::OverlayViewTransform vt;
  vt.areaLeft = 0; vt.areaTop = 0; vt.areaRight = fbW; vt.areaBottom = fbH;
  vt.viewWidth = W; vt.viewHeight = H;
  vt.scaleX = 0.72; vt.scaleY = 0.92;
  vt.viewMode = 0; vt.sliceIndex = 14;

  const int fastHits = pet::rasterizeMapOverlayBGRA(
      fb.data(), fbW, fbH, ct, pdff, bbPdff, vt, 10.0, 45.0, false);
  const int naiveHits = naiveCountMapHits(ct, pdff, vt, 10.0, 45.0);
  CHECK(fastHits > 10000);
  const double relDiff = std::fabs(static_cast<double>(fastHits - naiveHits)) / std::max(1, naiveHits);
  CHECK(relDiff < 0.002);

  vt.sliceIndex = 2;
  const int emptySliceHits = pet::rasterizeMaskOverlayBGRA(
      fb.data(), fbW, fbH, ct, maskL, bbL, vt, 0.5, 0x0030E0B4, 0x0024B896, true);
  CHECK(emptySliceHits == 0);

  std::fill(fb.begin(), fb.end(), 0x00FF00FF);
  vt.sliceIndex = 14;
  const int maskHits = pet::rasterizeMaskOverlayBGRA(
      fb.data(), fbW, fbH, ct, maskL, bbL, vt, 0.5, 0x0030E0B4, 0x0024B896, true);
  CHECK(maskHits > 500);
  int contourPx = 0, fillPx = 0;
  for (std::uint32_t px : fb) {
    if (px == 0x0030E0B4) ++contourPx;
    else if (px == 0x0024B896) ++fillPx;
  }
  CHECK(contourPx > 100);
  CHECK(fillPx > 300);

  // Бенчмарк: 2 маски на 28 срезах (две маски на 28 срезах)
  const auto tm0 = std::chrono::steady_clock::now();
  long long totalMasks = 0;
  for (int s = 0; s < D; ++s) {
    vt.sliceIndex = s;
    totalMasks += pet::rasterizeMaskOverlayBGRA(
        fb.data(), fbW, fbH, ct, maskL, bbL, vt, 0.5, 0x0030E0B4, 0x0024B896, true);
    totalMasks += pet::rasterizeMaskOverlayBGRA(
        fb.data(), fbW, fbH, ct, maskR, bbR, vt, 0.5, 0x00FF825C, 0x00D86646, true);
  }
  const auto tm1 = std::chrono::steady_clock::now();
  const double masksMs = std::chrono::duration<double, std::milli>(tm1 - tm0).count();

  // Бенчмарк: PDFF-карта + 2 маски на 28 срезах
  const auto t0 = std::chrono::steady_clock::now();
  long long totalDrawnFast = 0;
  for (int s = 0; s < D; ++s) {
    vt.sliceIndex = s;
    totalDrawnFast += pet::rasterizeMapOverlayBGRA(
        fb.data(), fbW, fbH, ct, pdff, bbPdff, vt, 10.0, 45.0, true);
    totalDrawnFast += pet::rasterizeMaskOverlayBGRA(
        fb.data(), fbW, fbH, ct, maskL, bbL, vt, 0.5, 0x0030E0B4, 0x0024B896, true);
    totalDrawnFast += pet::rasterizeMaskOverlayBGRA(
        fb.data(), fbW, fbH, ct, maskR, bbR, vt, 0.5, 0x00FF825C, 0x00D86646, true);
  }
  const auto t1 = std::chrono::steady_clock::now();
  const double fastMs = std::chrono::duration<double, std::milli>(t1 - t0).count();

  const auto t2 = std::chrono::steady_clock::now();
  long long totalNaive = 0;
  for (int s = 0; s < D; ++s) {
    vt.sliceIndex = s;
    totalNaive += naiveCountMapHits(ct, pdff, vt, 10.0, 45.0);
  }
  const auto t3 = std::chrono::steady_clock::now();
  const double naiveMs = std::chrono::duration<double, std::milli>(t3 - t2).count();

  std::printf("overlay_raster_test: 28 slices @ 1200x900: 2 masks=%.2f ms (%.2f ms/slice, px=%lld), map+2 masks=%.2f ms (%.2f ms/slice, px=%lld) vs naive CPU-only=%.2f ms (%.2f ms/slice, hits=%lld)\n",
              masksMs, masksMs / D, totalMasks, fastMs, fastMs / D, totalDrawnFast, naiveMs, naiveMs / D, totalNaive);

  pet::PdfRgbPage page;
  page.width = 64;
  page.height = 96;
  page.rgb.assign(64 * 96 * 3, 240);
  std::vector<std::uint8_t> pdf;
  std::string err;
  const bool pdfOk = pet::buildRgbPagesPdf({page}, pdf, err);
  CHECK(pdfOk);
  CHECK(pdf.size() > 64 * 96 * 3);
  const std::string pdfStr(reinterpret_cast<const char*>(pdf.data()), pdf.size());
  CHECK(pdfStr.rfind("%PDF-1.4\n", 0) == 0);
  CHECK(pdfStr.find("/Type /Catalog") != std::string::npos);
  CHECK(pdfStr.find("/Subtype /Image") != std::string::npos);
  CHECK(pdfStr.find("xref\n") != std::string::npos);
  CHECK(pdfStr.find("%%EOF\n") != std::string::npos);

  // Проверка сглаженной трилинейной интерполяции + всех 5 палитр
  {
    pet::NiftiVolume coarse = makeTestNifti(16, 16, 8);
    coarse.spacing[0] = 24.0f; coarse.spacing[1] = 24.0f; coarse.spacing[2] = 17.5f;
    coarse.values[(4 * 16 + 8) * 16 + 8] = 1.0f;
    coarse.minValue = 0.0f; coarse.maxValue = 1.0f;
    const pet::OverlayBBox bbCoarse = pet::computeOverlayBBox(coarse, 0.1);
    CHECK(bbCoarse.valid);
    vt.sliceIndex = 14;
    std::uint32_t firstColor[5] = {};
    for (int p = 0; p < static_cast<int>(pet::MapPalette::Count); ++p) {
      std::fill(fb.begin(), fb.end(), 0x00FF00FF);
      const int hits = pet::rasterizeMapOverlayBGRA(
          fb.data(), fbW, fbH, ct, coarse, bbCoarse, vt, 0.1, 1.0, true,
          static_cast<pet::MapPalette>(p), true);
      CHECK(hits > 500);
      bool sawSoftAlpha = false;
      bool sawFullAlpha = false;
      for (std::uint32_t px : fb) {
        if (px == 0x00FF00FF) continue;
        const std::uint8_t a = static_cast<std::uint8_t>((px >> 24) & 0xFFu);
        CHECK(a >= 76 && a <= 200);
        if (a < 150) sawSoftAlpha = true;
        if (a >= 180) sawFullAlpha = true;
        if (firstColor[p] == 0) firstColor[p] = px & 0x00FFFFFFu;
      }
      CHECK(sawSoftAlpha && sawFullAlpha);
    }
    // Палитры должны отличаться друг от друга
    CHECK(firstColor[0] != firstColor[1]);
    CHECK(firstColor[1] != firstColor[2]);
    CHECK(firstColor[2] != firstColor[3]);
    CHECK(firstColor[3] != firstColor[4]);

    // Бенчмарк сглаженной карты на 28 срезах
    const auto ts0 = std::chrono::steady_clock::now();
    long long smoothPx = 0;
    for (int s = 0; s < D; ++s) {
      vt.sliceIndex = s;
      smoothPx += pet::rasterizeMapOverlayBGRA(
          fb.data(), fbW, fbH, ct, pdff, bbPdff, vt, 10.0, 45.0, true,
          pet::MapPalette::Turbo, true);
    }
    const auto ts1 = std::chrono::steady_clock::now();
    const double smoothMs = std::chrono::duration<double, std::milli>(ts1 - ts0).count();
    std::printf("overlay_raster_test: smooth trilinear 28 slices=%.2f ms (%.2f ms/slice, px=%lld)\n",
                smoothMs, smoothMs / D, smoothPx);
    CHECK(smoothPx > 100000);

    // Динамическая прозрачность: opacity должен реально менять альфа-канал BGRA.
    {
      pet::NiftiVolume blob = makeTestNifti(32, 32, 16);
      for (int z = 4; z < 12; ++z)
        for (int y = 8; y < 24; ++y)
          for (int x = 8; x < 24; ++x)
            blob.values[static_cast<std::size_t>((z * 32 + y) * 32 + x)] = 1.0f;
      blob.minValue = 0.0f;
      blob.maxValue = 1.0f;
      const pet::OverlayBBox bb = pet::computeOverlayBBox(blob, 0.1);
      CHECK(bb.valid);
      pet::OverlayViewTransform vtOp = vt;
      vtOp.sliceIndex = 8;
      auto avgAlpha = [&](double opacity) -> double {
        std::fill(fb.begin(), fb.end(), 0x00FF00FF);
        const int hits = pet::rasterizeMapOverlayBGRA(
            fb.data(), fbW, fbH, ct, blob, bb, vtOp, 0.1, 1.0, false,
            pet::MapPalette::Hot, false, opacity);
        if (hits <= 50) return -1.0;
        long long sumA = 0;
        int n = 0;
        for (std::uint32_t px : fb) {
          if (px == 0x00FF00FF) continue;
          sumA += static_cast<long long>((px >> 24) & 0xFFu);
          ++n;
        }
        if (n <= 50) return -1.0;
        return static_cast<double>(sumA) / static_cast<double>(n);
      };
      const double aFull = avgAlpha(1.0);
      const double aLow = avgAlpha(0.25);
      std::printf("overlay_raster_test: opacity alpha full=%.1f low=%.1f\n", aFull, aLow);
      CHECK(aFull > 200.0);
      CHECK(aLow > 0.0);
      CHECK(aLow < aFull * 0.45);
      CHECK(aLow > 20.0);
    }
  }

    std::printf("overlay_raster_test: ALL PASSED (PDF bytes=%zu)\n", pdf.size());

    // Значения выше vmax (high) должны клампиться к верхнему цвету палитры (lut[255]), а не становиться прозрачными.
    {
      pet::NiftiVolume hot = makeTestNifti(32, 32, 16);
      for (int z = 4; z < 12; ++z)
        for (int y = 8; y < 24; ++y)
          for (int x = 8; x < 24; ++x)
            hot.values[static_cast<std::size_t>((z * 32 + y) * 32 + x)] = 25.0f;
      hot.minValue = 0.0f;
      hot.maxValue = 25.0f;
      const pet::OverlayBBox bbHot = pet::computeOverlayBBox(hot, 1.0);
      CHECK(bbHot.valid);
      pet::OverlayViewTransform vtHot = vt;
      vtHot.sliceIndex = 8;
      for (bool sm : {false, true}) {
        std::fill(fb.begin(), fb.end(), 0x00FF00FF);
        const int hits = pet::rasterizeMapOverlayBGRA(
            fb.data(), fbW, fbH, ct, hot, bbHot, vtHot, 1.0, 12.0, false,
            pet::MapPalette::Turbo, sm, 1.0);
        CHECK(hits > 1000);
        const std::uint32_t expectedRgb = pet::detail::cachedMapPaletteLut(pet::MapPalette::Turbo)[255] & 0x00FFFFFFu;
        int topColorPx = 0;
        for (std::uint32_t px : fb) {
          if (px == 0x00FF00FF) continue;
          if ((px & 0x00FFFFFFu) == expectedRgb) ++topColorPx;
        }
        CHECK(topColorPx > 500);
      }
    }

    // HiDPI (device scale 2): DIB оверлея в физических пикселях, поэтому
    // растеризатор получает область панели и буфер, умноженные на scale.
    // Карта обязана лечь ровно туда же (в 2 раза крупнее по пикселям), а не
    // уехать/разорваться по stride — иначе на экране карта и маска съезжают с
    // анатомии (баг Linux HiDPI после перехода кадра на масштаб окна).
    {
      const int scale = 2;
      const int fbW2 = fbW * scale, fbH2 = fbH * scale;
      std::vector<std::uint32_t> fb1(static_cast<std::size_t>(fbW) * fbH, 0x00123456);
      std::vector<std::uint32_t> fb2(static_cast<std::size_t>(fbW2) * fbH2, 0x00123456);
      pet::OverlayViewTransform vt1 = vt;
      vt1.areaLeft = 0; vt1.areaTop = 0; vt1.areaRight = fbW; vt1.areaBottom = fbH;
      vt1.panX = 0.03; vt1.panY = -0.02; vt1.sliceIndex = 14;
      pet::OverlayViewTransform vt2 = vt1;
      vt2.areaLeft *= scale; vt2.areaTop *= scale; vt2.areaRight *= scale; vt2.areaBottom *= scale;
      const int hits1 = pet::rasterizeMapOverlayBGRA(
          fb1.data(), fbW, fbH, ct, pdff, bbPdff, vt1, 10.0, 45.0, false);
      const int hits2 = pet::rasterizeMapOverlayBGRA(
          fb2.data(), fbW2, fbH2, ct, pdff, bbPdff, vt2, 10.0, 45.0, false);
      CHECK(hits1 > 1000);
      CHECK(hits2 > 1000);

      int minX1 = fbW, maxX1 = -1, minY1 = fbH, maxY1 = -1;
      int minX2 = fbW2, maxX2 = -1, minY2 = fbH2, maxY2 = -1;
      for (int y = 0; y < fbH; ++y)
        for (int x = 0; x < fbW; ++x)
          if (fb1[static_cast<std::size_t>(y) * fbW + x] != 0x00123456) {
            minX1 = std::min(minX1, x); maxX1 = std::max(maxX1, x);
            minY1 = std::min(minY1, y); maxY1 = std::max(maxY1, y);
          }
      for (int y = 0; y < fbH2; ++y)
        for (int x = 0; x < fbW2; ++x)
          if (fb2[static_cast<std::size_t>(y) * fbW2 + x] != 0x00123456) {
            minX2 = std::min(minX2, x); maxX2 = std::max(maxX2, x);
            minY2 = std::min(minY2, y); maxY2 = std::max(maxY2, y);
          }
      CHECK(std::abs(minX2 - minX1 * scale) <= 2 && std::abs(maxX2 - maxX1 * scale) <= 2);
      CHECK(std::abs(minY2 - minY1 * scale) <= 2 && std::abs(maxY2 - maxY1 * scale) <= 2);

      // На масштабе 2 опорный физический пиксель (2x, 2y) попадает в ту же
      // нормализованную точку (nx, ny), что и логический (x, y). Субпиксели
      // (2x+dx, 2y+dy) смещены на +0.5 логического пикселя, поэтому на 1-воксельной
      // пиле (3.375 px/воксель) ~15% столбцов законно переходят в соседний воксель
      // и совпадают либо с (x, y), либо с соседним логическим пикселем (x+dx, y+dy).
      int drawn = 0, anchorMatched = 0, neighborMatched = 0, blockMatched = 0;
      for (int y = 0; y < fbH; ++y)
        for (int x = 0; x < fbW; ++x) {
          const std::uint32_t logical = fb1[static_cast<std::size_t>(y) * fbW + x];
          if (logical == 0x00123456) continue;
          ++drawn;
          if (fb2[static_cast<std::size_t>(y * scale) * fbW2 + (x * scale)] == logical) {
            ++anchorMatched;
          }
          bool blockOk = true;
          bool nearOk = true;
          for (int dy = 0; dy < scale; ++dy)
            for (int dx = 0; dx < scale; ++dx) {
              const std::uint32_t phys =
                  fb2[static_cast<std::size_t>(y * scale + dy) * fbW2 + (x * scale + dx)];
              if (phys != logical) {
                blockOk = false;
                const int nx = std::min(x + dx, fbW - 1);
                const int ny = std::min(y + dy, fbH - 1);
                const std::uint32_t nb1 = fb1[static_cast<std::size_t>(y) * fbW + nx];
                const std::uint32_t nb2 = fb1[static_cast<std::size_t>(ny) * fbW + x];
                const std::uint32_t nb3 = fb1[static_cast<std::size_t>(ny) * fbW + nx];
                if (phys != nb1 && phys != nb2 && phys != nb3) nearOk = false;
              }
            }
          if (blockOk) ++blockMatched;
          if (nearOk) ++neighborMatched;
        }
      CHECK(drawn > 1000);
      CHECK(static_cast<double>(anchorMatched) / drawn > 0.995);
      CHECK(static_cast<double>(neighborMatched) / drawn > 0.99);
      CHECK(static_cast<double>(blockMatched) / drawn > 0.80);

      // Маска на масштабе 2: контур рисуется в физических пикселях (на 2x он
      // тоньше), поэтому сверяем геометрию — bbox и порядок площади.
      std::fill(fb1.begin(), fb1.end(), 0x00123456);
      std::fill(fb2.begin(), fb2.end(), 0x00123456);
      vt1.sliceIndex = 14; vt2.sliceIndex = 14;
      const int m1 = pet::rasterizeMaskOverlayBGRA(
          fb1.data(), fbW, fbH, ct, maskL, bbL, vt1, 0.5, 0x0030E0B4, 0x0024B896, true, 0.6);
      const int m2 = pet::rasterizeMaskOverlayBGRA(
          fb2.data(), fbW2, fbH2, ct, maskL, bbL, vt2, 0.5, 0x0030E0B4, 0x0024B896, true, 0.6);
      CHECK(m1 > 500);
      CHECK(m2 > 2000);
      int mMinX1 = fbW, mMaxX1 = -1, mMinY1 = fbH, mMaxY1 = -1;
      int mMinX2 = fbW2, mMaxX2 = -1, mMinY2 = fbH2, mMaxY2 = -1;
      for (int y = 0; y < fbH; ++y)
        for (int x = 0; x < fbW; ++x)
          if (fb1[static_cast<std::size_t>(y) * fbW + x] != 0x00123456) {
            mMinX1 = std::min(mMinX1, x); mMaxX1 = std::max(mMaxX1, x);
            mMinY1 = std::min(mMinY1, y); mMaxY1 = std::max(mMaxY1, y);
          }
      for (int y = 0; y < fbH2; ++y)
        for (int x = 0; x < fbW2; ++x)
          if (fb2[static_cast<std::size_t>(y) * fbW2 + x] != 0x00123456) {
            mMinX2 = std::min(mMinX2, x); mMaxX2 = std::max(mMaxX2, x);
            mMinY2 = std::min(mMinY2, y); mMaxY2 = std::max(mMaxY2, y);
          }
      CHECK(std::abs(mMinX2 - mMinX1 * scale) <= 2 && std::abs(mMaxX2 - mMaxX1 * scale) <= 2);
      CHECK(std::abs(mMinY2 - mMinY1 * scale) <= 2 && std::abs(mMaxY2 - mMaxY1 * scale) <= 2);
      CHECK(m2 >= m1 * 3 && m2 <= m1 * 5);
    }

  return 0;
}
