// Тесты отчёта по срезу: статистика, авто-окно и BMP-выгрузка.

#include "slice_report.hpp"

#include <cstdint>
#include <cstdio>
#include <fstream>
#include <string>
#include <vector>

namespace {

int failures = 0;

void check(bool condition, const std::string& what) {
  if (!condition) {
    std::printf("FAIL: %s\n", what.c_str());
    ++failures;
  }
}

std::vector<std::uint8_t> readAll(const std::string& path) {
  std::ifstream stream(path, std::ios::binary);
  return std::vector<std::uint8_t>(std::istreambuf_iterator<char>(stream),
                                   std::istreambuf_iterator<char>());
}

std::uint32_t u32(const std::vector<std::uint8_t>& data, std::size_t at) {
  return static_cast<std::uint32_t>(data[at]) | (static_cast<std::uint32_t>(data[at + 1]) << 8) |
         (static_cast<std::uint32_t>(data[at + 2]) << 16) |
         (static_cast<std::uint32_t>(data[at + 3]) << 24);
}

void testStats() {
  // 4x1: -1024, 0, 0, 1024 → min/max, среднее 0, два нуля.
  const std::vector<std::int16_t> data{-1024, 0, 0, 1024};
  const pet::SliceStats stats = pet::computeSliceStats(data.data(), 4, 1);
  check(stats.pixels == 4, "pixel count");
  check(stats.min == -1024 && stats.max == 1024, "min and max");
  check(stats.mean == 0.0, "mean");
  check(stats.zeros == 2, "zeros counted");
  check(stats.p50 == 0, "median inside the range");
}

void testAutoWindow() {
  std::vector<std::int16_t> ramp(1000);
  for (int i = 0; i < 1000; ++i) ramp[static_cast<std::size_t>(i)] = static_cast<std::int16_t>(-500 + i);

  const pet::AutoWindow window = pet::computeAutoWindow(ramp.data(), ramp.size());
  check(window.valid, "auto window is valid");
  check(window.low > -500 && window.high < 499, "percentiles cut the tails");
  check(window.width() > 100.0f, "window is usable");
  check(window.level() > -100.0f && window.level() < 100.0f, "level near the middle");

  // Плоский кадр не должен давать нулевое окно: иначе картинка будет чёрной.
  const std::vector<std::int16_t> flat(64, 7);
  const pet::AutoWindow flatWindow = pet::computeAutoWindow(flat.data(), flat.size());
  check(flatWindow.valid && flatWindow.width() >= 10.0f, "flat frame gets a minimum window");
}

void testBmpLayout() {
  const std::string path = "slice_report_test.bmp";
  const std::int16_t data[] = {0, 255, 0, 255, 255, 0, 255, 0};   // 4x2
  std::string error;
  const bool written = pet::writeSliceBmp(path, data, 4, 2, 0, 255, error);
  check(written, "bmp written: " + error);

  const std::vector<std::uint8_t> bytes = readAll(path);
  check(bytes.size() >= 54, "bmp header present");
  check(bytes.size() == 54 + 12 * 2, "bmp size with 4-pixel rows");
  check(bytes[0] == 'B' && bytes[1] == 'M', "bmp signature");
  check(u32(bytes, 18) == 4 && u32(bytes, 22) == 2, "bmp dimensions");
  // BMP снизу вверх: первая записанная строка — последняя строка картинки.
  check(bytes[54] == 255, "bottom row first, dark pixel maps to 0/255");
  check(bytes[55] == 255 && bytes[56] == 255, "grey is written to all three channels");
  std::remove(path.c_str());
}

void testBmpRowPadding() {
  const std::string path = "slice_report_padding.bmp";
  const std::vector<std::int16_t> data(3 * 2, 128);
  std::string error;
  check(pet::writeSliceBmp(path, data.data(), 3, 2, 0, 255, error), "padding bmp written");
  const std::vector<std::uint8_t> bytes = readAll(path);
  check(bytes.size() == 54 + 12 * 2, "3-pixel rows are padded to 4 bytes");
  check(bytes[54] == 128, "mid grey maps to 128");
  std::remove(path.c_str());
}

}  // namespace

int main() {
  testStats();
  testAutoWindow();
  testBmpLayout();
  testBmpRowPadding();
  if (failures == 0) std::printf("slice_report_test: ok\n");
  return failures == 0 ? 0 : 1;
}
