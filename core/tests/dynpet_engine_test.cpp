#include <cmath>
#include <iostream>
#include <string>
#include <vector>

#include "dynpet_engine.hpp"
#include "tool_host.hpp"

namespace {

int g_failed = 0;

void check(bool cond, const char* msg) {
  if (!cond) {
    std::cerr << "FAIL: " << msg << "\n";
    ++g_failed;
  }
}

pet::NiftiVolume makeVolume(int nx, int ny, int nz, int frames = 1) {
  pet::NiftiVolume v;
  v.dim[0] = nx;
  v.dim[1] = ny;
  v.dim[2] = nz;
  v.frames = frames;
  v.spacing[0] = 2.0f;
  v.spacing[1] = 2.0f;
  v.spacing[2] = 2.0f;
  v.origin[0] = -10.0f;
  v.origin[1] = -20.0f;
  v.origin[2] = 5.0f;
  v.values.assign(v.voxelCount() * v.frameCount(), 0.0f);
  return v;
}

void setVox(pet::NiftiVolume& v, int x, int y, int z, int f, float val) {
  const std::size_t idx =
      (static_cast<std::size_t>(z) * static_cast<std::size_t>(v.dim[1]) +
       static_cast<std::size_t>(y)) *
          static_cast<std::size_t>(v.dim[0]) +
      static_cast<std::size_t>(x);
  v.values[static_cast<std::size_t>(f) * v.voxelCount() + idx] = val;
}

void testMultiSeriesManifestParsing() {
  std::vector<pet::ToolInputRole> roles;
  std::string err;
  check(pet::parseToolInputs("pet:dicom|nifti+, t1:dicom|nifti?, ct:dicom|nifti*", roles, err),
        "parseToolInputs with + and * should succeed");
  check(roles.size() == 3, "should parse 3 roles");
  check(roles[0].role == "pet" && roles[0].required && roles[0].multi,
        "pet+ must be required & multi");
  check(roles[1].role == "t1" && !roles[1].required && !roles[1].multi,
        "t1? must be optional & single");
  check(roles[2].role == "ct" && !roles[2].required && roles[2].multi,
        "ct* must be optional & multi");
}

void testVoxelTacAndLiveClusterRecompute() {
  pet::dynpet::LiveVolumes lv;
  lv.tbr4d = makeVolume(10, 10, 8, 5);
  lv.brainMask = makeVolume(10, 10, 8, 1);
  lv.mapTbrmax = makeVolume(10, 10, 8, 1);
  lv.mapTbrpeak = makeVolume(10, 10, 8, 1);
  lv.mapSulmax = makeVolume(10, 10, 8, 1);
  lv.timePointsMin = {2.0, 6.0, 10.0, 15.0, 20.0};
  lv.bgSulMean = {1.0, 1.1, 1.05, 1.0, 0.95};
  lv.hasSul = true;
  lv.peakVolumeMl = 1.0;
  lv.timeSpanMin = 18.0;

  // Заполняем мозг фоном 1.0
  for (int z = 0; z < 8; ++z)
    for (int y = 0; y < 10; ++y)
      for (int x = 0; x < 10; ++x) {
        setVox(lv.brainMask, x, y, z, 0, 1.0f);
        setVox(lv.mapTbrmax, x, y, z, 0, 1.0f);
        setVox(lv.mapTbrpeak, x, y, z, 0, 1.0f);
        setVox(lv.mapSulmax, x, y, z, 0, 1.0f);
        for (int f = 0; f < 5; ++f) setVox(lv.tbr4d, x, y, z, f, 1.0f);
      }

  // Кластер A (вымывание, Тип III): 3x3x3 = 27 вокселей, TBRpeak=3.0, SULmax=3.2
  const float washout[5] = {1.5f, 3.6f, 3.2f, 2.5f, 1.9f};
  for (int z = 2; z <= 4; ++z)
    for (int y = 2; y <= 4; ++y)
      for (int x = 2; x <= 4; ++x) {
        for (int f = 0; f < 5; ++f) setVox(lv.tbr4d, x, y, z, f, washout[f]);
        setVox(lv.mapTbrmax, x, y, z, 0, 3.6f);
        setVox(lv.mapTbrpeak, x, y, z, 0, 3.0f);
        setVox(lv.mapSulmax, x, y, z, 0, 3.2f);
      }

  // Кластер B (рост, Тип I): 2x2x2 = 8 вокселей, TBRpeak=2.3, SULmax=2.4
  const float rising[5] = {1.1f, 1.5f, 1.9f, 2.2f, 2.6f};
  for (int z = 5; z <= 6; ++z)
    for (int y = 6; y <= 7; ++y)
      for (int x = 6; x <= 7; ++x) {
        for (int f = 0; f < 5; ++f) setVox(lv.tbr4d, x, y, z, f, rising[f]);
        setVox(lv.mapTbrmax, x, y, z, 0, 2.6f);
        setVox(lv.mapTbrpeak, x, y, z, 0, 2.3f);
        setVox(lv.mapSulmax, x, y, z, 0, 2.4f);
      }

  lv.buildSphereKernel();

  // 1. Проверка выборки TAC по LPS-координате центра кластера A: (3,3,3) -> (-4, -14, 11)
  pet::dynpet::Thresholds thr;
  thr.tbrThreshold = 2.0;
  thr.sulThreshold = 2.0;
  thr.deltaTbr = 0.3;
  thr.minClusterSize = 5;
  thr.sigTimeFrom = 5.0;

  const double lpsA[3] = {-4.0, -14.0, 11.0};
  const pet::dynpet::VoxelTac vt = pet::dynpet::sampleVoxelTacAtLps(lv, lpsA, thr);
  check(vt.valid, "VoxelTac at cluster A center must be valid");
  check(vt.ijk[0] == 3 && vt.ijk[1] == 3 && vt.ijk[2] == 3, "LPS -> ijk must map to (3,3,3)");
  check(vt.klass == 2, "Cluster A voxel must classify as Type III falling (klass=2)");
  check(vt.slope < -0.05, "Cluster A slope must be negative");
  check(std::fabs(vt.ttpMin - 6.0) < 0.1, "Cluster A TTP must be 6.0 min");

  // 2. Живой пересчёт при TBR > 2.0, min_cluster = 5 -> оба кластера (27 + 8 = 35 вокс.)
  const pet::dynpet::RecomputeResult r1 = pet::dynpet::recomputeClusters(lv, thr);
  check(r1.ok, "recomputeClusters r1 ok");
  check(r1.nClustersTotal == 2, "r1 must find 2 clusters");
  check(r1.nSignificant == 35, "r1 must have 35 significant voxels");
  check(r1.nFalling == 27 && r1.nRising == 8, "r1 must have 27 falling and 8 rising");
  check(r1.dominantClass == "falling", "r1 dominant class must be falling");

  // 3. Повышаем порог TBR > 2.5 -> кластер B (2.3) исчезает, остаётся только кластер A (27 вокс.)
  thr.tbrThreshold = 2.5;
  const pet::dynpet::RecomputeResult r2 = pet::dynpet::recomputeClusters(lv, thr);
  check(r2.nClustersTotal == 1, "r2 at TBR>2.5 must keep only 1 cluster");
  check(r2.nSignificant == 27, "r2 must have 27 voxels");

  // 4. Повышаем min_cluster_size = 30 -> 0 кластеров
  thr.minClusterSize = 30;
  const pet::dynpet::RecomputeResult r3 = pet::dynpet::recomputeClusters(lv, thr);
  check(r3.nClustersTotal == 0 && r3.nSignificant == 0, "r3 at minClusterSize=30 must filter out all");
}

}  // namespace

int main() {
  testMultiSeriesManifestParsing();
  testVoxelTacAndLiveClusterRecompute();
  if (g_failed == 0) {
    std::cout << "dynpet_engine_test: all checks passed\n";
    return 0;
  }
  return 1;
}
