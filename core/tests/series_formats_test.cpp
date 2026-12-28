// Серии в разных сжатых синтаксисах должны давать тот же срез, что и
// несжатая серия. Проверка идёт на настоящих файлах (core/tests/fixtures/series),
// поэтому покрывает и разбор инкапсулированных пикселей, и сам декодер.
//
// Фикстуры делает tools/make_series.py:
//   SERIES_SIZE=96 SERIES_SLICES=8 uv run --with numpy --with imagecodecs \
//       --with pydicom python tools/make_series.py core/tests/fixtures/series

#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

#include "dicom_series.hpp"

#ifndef FIXTURES
#define FIXTURES "core/tests/fixtures"
#endif

namespace {

int g_failures = 0;

void check(bool condition, const std::string& text) {
  if (!condition) {
    std::printf("FAIL: %s\n", text.c_str());
    ++g_failures;
  }
}

struct Slice {
  int width = 0;
  int height = 0;
  std::vector<std::int16_t> hu;
};

bool loadMiddle(const std::string& folder, Slice& slice, std::string& error) {
  pet::DicomSeries series;
  if (!pet::scanDicom(folder, series, error)) return false;
  if (series.slices.size() < 2) {
    error = "too few slices";
    return false;
  }
  const std::size_t index = series.slices.size() / 2;
  pet::DicomPixels pixels;
  const pet::DicomSlice& chosen = series.slices[index];
  if (!pet::loadDicomSlice(chosen.path, series, pixels, error, chosen.frame)) return false;
  slice.width = pixels.width;
  slice.height = pixels.height;
  slice.hu = pixels.hu;
  return true;
}

// Сравнение с эталоном. У lossy-синтаксиса (JPEG Baseline, 8 бит на сэмпл)
// допускаем ошибку квантования, у остальных совпадение должно быть точным.
void compare(const std::string& name, const Slice& reference, bool lossy,
             double maximumLimit = 48.0, double meanLimit = 8.0) {
  Slice slice;
  std::string error;
  const std::string folder = std::string(FIXTURES) + "/series/" + name;
  if (!loadMiddle(folder, slice, error)) {
    check(false, name + ": не читается - " + error);
    return;
  }
  check(slice.width == reference.width && slice.height == reference.height,
        name + ": другой размер среза");
  if (slice.hu.size() != reference.hu.size()) {
    check(false, name + ": другое число пикселей");
    return;
  }
  long long totalDifference = 0;
  int maximumDifference = 0;
  std::size_t mismatches = 0;
  for (std::size_t i = 0; i < slice.hu.size(); ++i) {
    const int difference =
        std::abs(static_cast<int>(slice.hu[i]) - static_cast<int>(reference.hu[i]));
    totalDifference += difference;
    maximumDifference = std::max(maximumDifference, difference);
    if (difference != 0) ++mismatches;
  }
  const double meanDifference = static_cast<double>(totalDifference) / slice.hu.size();
  char line[256];
  if (lossy) {
    std::snprintf(line, sizeof(line), "%s: max %d, mean %.2f HU\n", name.c_str(),
                  maximumDifference, meanDifference);
    std::printf("%s", line);
    check(maximumDifference <= maximumLimit, name + ": слишком большая ошибка квантования");
    check(meanDifference <= meanLimit, name + ": слишком большой средний сдвиг");
  } else {
    std::snprintf(line, sizeof(line), "%s: совпадение точное\n", name.c_str());
    std::printf("%s", line);
    check(mismatches == 0, name + ": пиксели не совпали с несжатой серией");
  }
}

}  // namespace

int main() {
  Slice reference;
  std::string error;
  if (!loadMiddle(std::string(FIXTURES) + "/series/plain", reference, error)) {
    std::printf("FAIL: эталонная серия не читается - %s\n", error.c_str());
    return 1;
  }
  std::printf("эталон: %dx%d\n", reference.width, reference.height);

  compare("rle", reference, false);
  compare("jpeg_lossless", reference, false);
  compare("jpegls", reference, false);
  compare("jpeg2000", reference, false);
  compare("deflated", reference, false);

  // JPEG Baseline — 8 бит на сэмпл. Сверяем его с несжатой 8-битной серией:
  // так проверяется именно декодер, а не пересчёт шкалы.
  Slice reference8;
  if (!loadMiddle(std::string(FIXTURES) + "/series/plain8", reference8, error)) {
    std::printf("FAIL: 8-битная эталонная серия не читается - %s\n", error.c_str());
    return 1;
  }
  // Один шаг квантования здесь — 16 HU. libjpeg на этом же потоке сам
  // расходится с исходником до 7 шагов (кольца ДКП на границе кости), поэтому
  // допуск 8 шагов по максимуму и 3/4 шага в среднем: реальную ошибку
  // декодера такой порог всё равно поймает.
  compare("jpeg_baseline", reference8, true, 130.0, 12.0);

  return g_failures == 0 ? 0 : 1;
}
