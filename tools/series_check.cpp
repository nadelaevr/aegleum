// Сверка серий: читает средний срез папки через ядро и печатает контрольные
// числа. По ним видно, одинаково ли декодируются сжатые варианты.
//
//   series_check <папка с DICOM> [...]
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

#include "dicom_series.hpp"

namespace {

bool check(const std::string& path) {
  pet::DicomSeries series;
  std::string error;
  if (!pet::scanDicom(path, series, error)) {
    std::printf("%s: scan failed - %s\n", path.c_str(), error.c_str());
    return false;
  }
  if (series.slices.empty()) {
    std::printf("%s: no slices\n", path.c_str());
    return false;
  }
  const std::size_t index = series.slices.size() / 2;
  pet::DicomPixels pixels;
  if (!pet::loadDicomSlice(series.slices[index].path, series, pixels, error,
                           series.slices[index].frame)) {
    std::printf("%s: decode failed - %s\n", path.c_str(), error.c_str());
    return false;
  }
  double sum = 0.0;
  double squares = 0.0;
  int minimum = pixels.hu.empty() ? 0 : pixels.hu.front();
  int maximum = minimum;
  for (std::int16_t value : pixels.hu) {
    minimum = std::min(minimum, static_cast<int>(value));
    maximum = std::max(maximum, static_cast<int>(value));
    sum += value;
    squares += static_cast<double>(value) * value;
  }
  const double count = static_cast<double>(pixels.hu.size());
  const double mean = sum / count;
  const double deviation = std::sqrt(std::max(0.0, squares / count - mean * mean));
  std::printf("%s: %dx%d, %zu slices, min %d, max %d, mean %.2f, sd %.2f, first", path.c_str(),
              pixels.width, pixels.height, series.slices.size(), minimum, maximum, mean, deviation);
  for (std::size_t i = 0; i < 6 && i < pixels.hu.size(); ++i) {
    std::printf(" %d", static_cast<int>(pixels.hu[i]));
  }
  std::printf("\n");
  return true;
}

}  // namespace

int main(int argc, char** argv) {
  if (argc < 2) {
    std::fprintf(stderr, "usage: %s <dicom folder> [...]\n", argv[0]);
    return 2;
  }
  int failures = 0;
  for (int i = 1; i < argc; ++i) {
    if (!check(argv[i])) ++failures;
  }
  return failures == 0 ? 0 : 1;
}
