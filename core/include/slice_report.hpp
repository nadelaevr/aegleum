#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "dicom_series.hpp"

namespace pet {

// Статистика среза в единицах после rescale (HU для CT, условные единицы для MR).
struct SliceStats {
  int min = 0;
  int max = 0;
  int p1 = 0;
  int p50 = 0;
  int p99 = 0;
  double mean = 0.0;
  std::size_t zeros = 0;
  std::size_t pixels = 0;
};

SliceStats computeSliceStats(const std::int16_t* data, int width, int height);

// Окно по перцентилям: устойчиво к выбросам и к кадрам, где тег Window/Level
// в файле не соответствует реальным значениям пикселей.
struct AutoWindow {
  int low = 0;
  int high = 0;
  bool valid = false;

  float width() const { return static_cast<float>(high - low); }
  float level() const { return 0.5f * static_cast<float>(high) + 0.5f * static_cast<float>(low); }
};

// p1..p99 по переданным пикселям; valid=false, если данных нет или они плоские.
AutoWindow computeAutoWindow(const std::int16_t* data, std::size_t count);

// 24-битный BMP (серый) для диагностики: видно, что именно декодировалось.
// encode отдаёт готовые байты — так вызывающий сам решает, как открыть файл
// (на Windows путь может быть в UTF-8, и std::ofstream его не поймёт).
bool encodeSliceBmp(std::vector<std::uint8_t>& out, const std::int16_t* data, int width, int height,
                    int low, int high);
bool writeSliceBmp(const std::string& path, const std::int16_t* data, int width, int height,
                   int low, int high, std::string& error);

// Текстовый отчёт: теги серии и статистика среза. Формат стабильный, его читает
// человек, а не парсер.
std::string describeSeries(const DicomSeries& series, int sliceIndex, const SliceStats& stats);

}  // namespace pet
