// Отчёт по срезу: статистика пикселей, авто-окно и диагностический BMP.
//
// Нужен, чтобы разбирать «чёрный экран» без догадок: если BMP показывает
// картинку, значит читатель в порядке и проблема в выводе на экран; если BMP
// чёрный — смотреть декодирование.

#include "slice_report.hpp"

#include <algorithm>
#include <cstring>
#include <fstream>
#include <sstream>
#include <vector>

namespace pet {
namespace {

constexpr int kHistogramBins = 65536;   // полный диапазон int16

std::size_t histogramIndex(int value) {
  return static_cast<std::size_t>(value + 32768);
}

// Перцентиль по накопленной гистограмме.
int percentileFromHistogram(const std::vector<std::uint32_t>& histogram, std::size_t total,
                           double fraction) {
  if (total == 0) return 0;
  const std::size_t target = static_cast<std::size_t>(fraction * static_cast<double>(total - 1));
  std::size_t seen = 0;
  for (int bin = 0; bin < kHistogramBins; ++bin) {
    if (histogram[static_cast<std::size_t>(bin)] == 0) continue;
    seen += histogram[static_cast<std::size_t>(bin)];
    if (seen > target) return bin - 32768;
  }
  return kHistogramBins - 1 - 32768;
}

void putU16(std::vector<std::uint8_t>& out, std::uint16_t value) {
  out.push_back(static_cast<std::uint8_t>(value & 0xFF));
  out.push_back(static_cast<std::uint8_t>((value >> 8) & 0xFF));
}

void putU32(std::vector<std::uint8_t>& out, std::uint32_t value) {
  out.push_back(static_cast<std::uint8_t>(value & 0xFF));
  out.push_back(static_cast<std::uint8_t>((value >> 8) & 0xFF));
  out.push_back(static_cast<std::uint8_t>((value >> 16) & 0xFF));
  out.push_back(static_cast<std::uint8_t>((value >> 24) & 0xFF));
}

}  // namespace

SliceStats computeSliceStats(const std::int16_t* data, int width, int height) {
  SliceStats stats;
  if (!data || width <= 0 || height <= 0) return stats;

  stats.pixels = static_cast<std::size_t>(width) * static_cast<std::size_t>(height);
  if (stats.pixels == 0) return stats;

  std::vector<std::uint32_t> histogram(kHistogramBins, 0);
  std::int64_t sum = 0;
  stats.min = data[0];
  stats.max = data[0];
  for (std::size_t i = 0; i < stats.pixels; ++i) {
    const int value = data[i];
    stats.min = std::min(stats.min, value);
    stats.max = std::max(stats.max, value);
    sum += value;
    if (value == 0) ++stats.zeros;
    ++histogram[histogramIndex(value)];
  }
  stats.mean = static_cast<double>(sum) / static_cast<double>(stats.pixels);
  stats.p1 = percentileFromHistogram(histogram, stats.pixels, 0.01);
  stats.p50 = percentileFromHistogram(histogram, stats.pixels, 0.5);
  stats.p99 = percentileFromHistogram(histogram, stats.pixels, 0.99);
  return stats;
}

AutoWindow computeAutoWindow(const std::int16_t* data, std::size_t count) {
  AutoWindow window;
  if (!data || count == 0) return window;

  std::vector<std::uint32_t> histogram(kHistogramBins, 0);
  for (std::size_t i = 0; i < count; ++i) ++histogram[histogramIndex(data[i])];

  int low = percentileFromHistogram(histogram, count, 0.02);
  int high = percentileFromHistogram(histogram, count, 0.98);
  if (high - low < 10) {
    // Плоский кадр (или почти): расширяем окно вокруг медианы, иначе картинка
    // будет либо полностью чёрной, либо полностью белой.
    const int median = percentileFromHistogram(histogram, count, 0.5);
    low = median - 5;
    high = median + 5;
  }
  window.low = low;
  window.high = high;
  window.valid = true;
  return window;
}

bool encodeSliceBmp(std::vector<std::uint8_t>& out, const std::int16_t* data, int width, int height,
                    int low, int high) {
  out.clear();
  if (!data || width <= 0 || height <= 0) return false;

  const int span = high - low;
  const std::size_t rowBytes = static_cast<std::size_t>(width) * 3;
  const std::size_t padding = (4 - (rowBytes % 4)) % 4;
  const std::size_t imageBytes = (rowBytes + padding) * static_cast<std::size_t>(height);
  const std::size_t headerBytes = 14 + 40;

  out.reserve(headerBytes + imageBytes);
  out.push_back('B');
  out.push_back('M');
  putU32(out, static_cast<std::uint32_t>(headerBytes + imageBytes));
  putU32(out, 0);
  putU32(out, static_cast<std::uint32_t>(headerBytes));
  putU32(out, 40);
  putU32(out, static_cast<std::uint32_t>(width));
  putU32(out, static_cast<std::uint32_t>(height));
  putU16(out, 1);
  putU16(out, 24);
  putU32(out, 0);
  putU32(out, static_cast<std::uint32_t>(imageBytes));
  putU32(out, 2835);
  putU32(out, 2835);
  putU32(out, 0);
  putU32(out, 0);

  // BMP хранится снизу вверх.
  for (int y = height - 1; y >= 0; --y) {
    const std::int16_t* source = data + static_cast<std::size_t>(y) * static_cast<std::size_t>(width);
    const std::size_t rowStart = out.size();
    out.resize(rowStart + rowBytes + padding, 0);
    for (int x = 0; x < width; ++x) {
      float value = span > 0 ? static_cast<float>(source[x] - low) / static_cast<float>(span) : 0.5f;
      value = std::clamp(value, 0.0f, 1.0f);
      const std::uint8_t gray = static_cast<std::uint8_t>(value * 255.0f + 0.5f);
      const std::size_t at = rowStart + static_cast<std::size_t>(x) * 3;
      out[at] = gray;       // B
      out[at + 1] = gray;   // G
      out[at + 2] = gray;   // R
    }
  }
  return true;
}

bool writeSliceBmp(const std::string& path, const std::int16_t* data, int width, int height,
                   int low, int high, std::string& error) {
  error.clear();
  std::vector<std::uint8_t> bytes;
  if (!encodeSliceBmp(bytes, data, width, height, low, high)) {
    error = "no pixels for bmp";
    return false;
  }
  std::ofstream stream(path, std::ios::binary);
  if (!stream) {
    error = "cannot write " + path;
    return false;
  }
  stream.write(reinterpret_cast<const char*>(bytes.data()),
               static_cast<std::streamsize>(bytes.size()));
  if (!stream) {
    error = "write failed " + path;
    return false;
  }
  return true;
}

std::string describeSeries(const DicomSeries& series, int sliceIndex, const SliceStats& stats) {
  std::ostringstream out;
  out << "description: " << (series.description.empty() ? "<none>" : series.description) << '\n';
  out << "modality: " << (series.modality.empty() ? "<none>" : series.modality) << '\n';
  out << "series uid: " << (series.seriesInstanceUid.empty() ? "<none>" : series.seriesInstanceUid)
      << '\n';
  out << "slices: " << series.slices.size() << '\n';
  out << "geometry: " << series.width << 'x' << series.height << '\n';
  out << "pixel spacing: " << series.pixelSpacing << " mm\n";
  out << "slice thickness: " << series.sliceThickness << " mm\n";
  out << "transfer syntax: "
      << (series.transferSyntax.empty() ? "<none>" : series.transferSyntax) << '\n';
  out << "bits allocated: " << series.bitsAllocated << ", bits stored: " << series.bitsStored
      << ", pixel representation: " << series.pixelRepresentation << '\n';
  out << "rescale: slope " << series.rescaleSlope << ", intercept " << series.rescaleIntercept
      << '\n';
  out << "window tags: center " << series.windowCenter << ", width " << series.windowWidth << '\n';
  out << "skipped files: " << series.skippedFiles
      << (series.skippedReason.empty() ? "" : " (" + series.skippedReason + ")") << '\n';
  out << "slice index: " << sliceIndex << '\n';
  out << "slice stats: min " << stats.min << ", max " << stats.max << ", mean " << stats.mean
      << ", p1 " << stats.p1 << ", p50 " << stats.p50 << ", p99 " << stats.p99 << ", zeros "
      << stats.zeros << " of " << stats.pixels << '\n';
  return out.str();
}

}  // namespace pet
