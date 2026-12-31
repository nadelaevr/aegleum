#include "dicom_series.hpp"
#include "view_navigation.hpp"
#include "volume_grid.hpp"

#include <cmath>
#include <cstdio>
#include <filesystem>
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

pet::VolumeGrid makeAxialGrid(int w, int h, int d, double sx, double sy, double sz,
                              double ox, double oy, double oz) {
  pet::VolumeGrid g;
  g.width = w;
  g.height = h;
  g.depth = d;
  g.spacingX = sx;
  g.spacingY = sy;
  g.spacingZ = sz;
  g.origin[0] = ox;
  g.origin[1] = oy;
  g.origin[2] = oz;
  g.rowDirection[0] = 1.0; g.rowDirection[1] = 0.0; g.rowDirection[2] = 0.0;
  g.columnDirection[0] = 0.0; g.columnDirection[1] = 1.0; g.columnDirection[2] = 0.0;
  g.normalDirection[0] = 0.0; g.normalDirection[1] = 0.0; g.normalDirection[2] = 1.0;
  return g;
}

pet::VolumeGrid makeSagittalGrid(int w, int h, int d, double sx, double sy, double sz,
                                 double ox, double oy, double oz) {
  pet::VolumeGrid g;
  g.width = w;
  g.height = h;
  g.depth = d;
  g.spacingX = sx;
  g.spacingY = sy;
  g.spacingZ = sz;
  g.origin[0] = ox;
  g.origin[1] = oy;
  g.origin[2] = oz;
  // Sagittal: row = Posterior (+Y), col = Inferior (-Z), normal = Left (+X)
  g.rowDirection[0] = 0.0; g.rowDirection[1] = 1.0; g.rowDirection[2] = 0.0;
  g.columnDirection[0] = 0.0; g.columnDirection[1] = 0.0; g.columnDirection[2] = -1.0;
  g.normalDirection[0] = 1.0; g.normalDirection[1] = 0.0; g.normalDirection[2] = 0.0;
  return g;
}

pet::DicomSeries makeSeries(const std::string& patientId, const pet::VolumeGrid& g) {
  pet::DicomSeries s;
  s.patientId = patientId;
  s.width = g.width;
  s.height = g.height;
  s.pixelSpacing = g.spacingY;
  s.columnSpacing = g.spacingX;
  s.sliceSpacing = g.spacingZ;
  s.hasOrientation = true;
  for (int c = 0; c < 3; ++c) {
    s.rowDirection[c] = g.rowDirection[c];
    s.columnDirection[c] = g.columnDirection[c];
    s.normalDirection[c] = g.normalDirection[c];
  }
  s.slices.resize(static_cast<std::size_t>(g.depth));
  for (int k = 0; k < g.depth; ++k) {
    pet::DicomSlice& sl = s.slices[static_cast<std::size_t>(k)];
    sl.hasImagePosition = true;
    double proj = 0.0;
    for (int c = 0; c < 3; ++c) {
      sl.imagePosition[c] = g.origin[c] + g.normalDirection[c] * g.spacingZ * k;
      proj += sl.imagePosition[c] * g.normalDirection[c];
    }
    sl.position = proj;
    sl.sliceLocation = sl.imagePosition[2];
  }
  return s;
}

}  // namespace

int main() {
  // 1. Whole-bed PET/MR fusion (Z = 0..1000 mm) + Pelvic T2 (Z = 0..200 mm).
  // Both directions MUST return true (fixes asymmetric samePatientSpace bug).
  const pet::VolumeGrid petMr = makeAxialGrid(256, 256, 201, 2.0, 2.0, 5.0, -256.0, -256.0, 0.0);
  const pet::VolumeGrid t2Pelvis = makeAxialGrid(256, 256, 51, 1.0, 1.0, 4.0, -128.0, -128.0, 0.0);
  const pet::DicomSeries petMrSeries = makeSeries("PAT001", petMr);
  const pet::DicomSeries t2PelvisSeries = makeSeries("PAT001", t2Pelvis);

  CHECK(pet::volumesSharePatientSpace(petMr, t2Pelvis, petMrSeries, t2PelvisSeries));
  CHECK(pet::volumesSharePatientSpace(t2Pelvis, petMr, t2PelvisSeries, petMrSeries));

  // Verify 3D cursor / slice sync mm mapping in both directions.
  const double pelvisPt[3] = {0.0, 0.0, 100.0};
  CHECK(pet::closestSliceIndexByPositionMm(petMrSeries, pelvisPt) == 20);
  CHECK(pet::closestSliceIndexByPositionMm(t2PelvisSeries, pelvisPt) == 25);

  // 2. Whole-bed PET/MR fusion (axial, Z = 0..1000 mm) + Neck T2 Cube (sagittal, Z = 750..950 mm).
  const pet::VolumeGrid t2NeckCube = makeSagittalGrid(200, 200, 160, 1.0, 1.0, 1.0, -80.0, -100.0, 950.0);
  const pet::DicomSeries t2NeckSeries = makeSeries("PAT001", t2NeckCube);

  CHECK(pet::volumesSharePatientSpace(petMr, t2NeckCube, petMrSeries, t2NeckSeries));
  CHECK(pet::volumesSharePatientSpace(t2NeckCube, petMr, t2NeckSeries, petMrSeries));

  // 3. Different PatientID must NEVER sync even if coordinates overlap.
  const pet::DicomSeries otherPatientSeries = makeSeries("PAT999", t2Pelvis);
  CHECK(!pet::volumesSharePatientSpace(petMr, t2Pelvis, petMrSeries, otherPatientSeries));
  CHECK(!pet::volumesSharePatientSpace(t2Pelvis, petMr, otherPatientSeries, petMrSeries));

  // 4. Same patient, completely disjoint regions (Brain Z = 100..250 vs Knee Z = -800..-600).
  const pet::VolumeGrid brain = makeAxialGrid(256, 256, 51, 1.0, 1.0, 3.0, -128.0, -128.0, 100.0);
  const pet::VolumeGrid knee = makeAxialGrid(256, 256, 51, 1.0, 1.0, 4.0, -128.0, -128.0, -800.0);
  const pet::DicomSeries brainSeries = makeSeries("PAT001", brain);
  const pet::DicomSeries kneeSeries = makeSeries("PAT001", knee);
  CHECK(!pet::volumesSharePatientSpace(brain, knee, brainSeries, kneeSeries));
  CHECK(!pet::volumesSharePatientSpace(knee, brain, kneeSeries, brainSeries));

  // 5. Regression test: relative explicitFiles from listDicomSeries must not be double-prefixed
  // by scanDicom (fixes Linux CI gputest series panel right-click fuse & drop-into-pane).
#ifdef FIXTURES
  {
    const std::filesystem::path absDir = std::filesystem::path(FIXTURES) / "series" / "plain";
    const std::filesystem::path relDir = std::filesystem::relative(absDir);
    if (!relDir.empty() && !relDir.is_absolute()) {
      std::vector<pet::SeriesRecord> records;
      std::string err;
      CHECK(pet::listDicomSeries(relDir.string(), records, err));
      CHECK(!records.empty());
      CHECK(!records[0].files.empty());
      pet::DicomSeries scanned;
      CHECK(pet::scanDicom(relDir.string(), scanned, err, {}, records[0].uid, &records[0].files));
      CHECK(!scanned.slices.empty());
    }
  }
#endif

  std::printf("multi_window_sync_test: ALL PASSED\n");
  return 0;
}
