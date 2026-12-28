// Проверка декодеров сжатых синтаксисов на фикстурах из core/tests/fixtures.
//
// Фикстуры — маленькие серии 64x64, сжатые настоящими кодировщиками
// (RLE — свой минимальный PackBits, JPEG-LS и JPEG 2000 — imagecodecs,
// JPEG Lossless — свой кодировщик SOF3). Ожидаемые пиксели считаются здесь
// по той же формуле, что и в make_fixtures.py.

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "dicom_codec.hpp"
#include "dicom_series.hpp"

namespace {

int failures = 0;

void check(bool condition, const std::string& message) {
  if (!condition) {
    std::printf("FAIL: %s\n", message.c_str());
    ++failures;
  }
}

std::int32_t expectedPixel(int x, int y, int slice) {
  const std::int32_t base = (x * 7 + y * 11 + slice * 3) % 900 - 200;
  const std::int32_t ripple = ((x / 4 + y / 4) % 2) * 40;
  return base + ripple;
}

void runFolder(const std::string& folder, const std::string& syntax, bool mustWork) {
  pet::DicomSeries series;
  std::string error;
  if (!pet::scanDicom(folder, series, error)) {
    std::printf("SKIP %s: %s\n", folder.c_str(), error.c_str());
    check(!mustWork, "folder did not open: " + folder + " (" + error + ")");
    return;
  }
  check(series.slices.size() == 3, folder + ": expected 3 slices, got " +
                                       std::to_string(series.slices.size()));
  check(series.width == 64 && series.height == 64, folder + ": unexpected image size");
  check(series.transferSyntax == syntax, folder + ": unexpected transfer syntax " +
                                              series.transferSyntax);
  if (!mustWork) {
    std::printf("SKIP %s: syntax %s is not supported yet\n", folder.c_str(), syntax.c_str());
    return;
  }
  for (std::size_t index = 0; index < series.slices.size() && index < 3; ++index) {
    pet::DicomPixels pixels;
    const std::string name = folder + " slice " + std::to_string(index);
    if (!pet::loadDicomSlice(series.slices[index].path, series, pixels, error,
                             series.slices[index].frame)) {
      check(false, name + ": " + error);
      continue;
    }
    check(pixels.width == 64 && pixels.height == 64, name + ": bad frame size");
    if (pixels.hu.size() != 64u * 64u) {
      check(false, name + ": bad sample count");
      continue;
    }
    int mismatches = 0;
    int firstX = 0;
    int firstY = 0;
    for (int y = 0; y < 64; ++y) {
      for (int x = 0; x < 64; ++x) {
        const std::int32_t actual = pixels.hu[static_cast<std::size_t>(y) * 64 + x];
        if (actual != expectedPixel(x, y, static_cast<int>(index))) {
          if (mismatches == 0) {
            firstX = x;
            firstY = y;
          }
          ++mismatches;
        }
      }
    }
    check(mismatches == 0, name + ": " + std::to_string(mismatches) + " wrong pixels, first at " +
                               std::to_string(firstX) + "," + std::to_string(firstY));
  }
}

// Сверка с эталоном от независимого декодера: строки «x y значение…».
// Допуск нужен потому, что обратное ДКП у разных реализаций отличается на ±1.
void checkAgainstReference(const std::string& folder, int tolerance, bool colour) {
  pet::DicomSeries series;
  std::string error;
  if (!pet::scanDicom(folder, series, error)) {
    check(false, folder + ": " + error);
    return;
  }
  check(!series.slices.empty(), folder + ": no slices");
  if (series.slices.empty()) return;
  pet::DicomPixels pixels;
  if (!pet::loadDicomSlice(series.slices[0].path, series, pixels, error, 0)) {
    check(false, folder + ": " + error);
    return;
  }
  check(pixels.color == colour, folder + ": unexpected colour flag");
  std::FILE* file = std::fopen((folder + "/reference.txt").c_str(), "r");
  if (file == nullptr) {
    check(false, folder + ": no reference.txt");
    return;
  }
  int x = 0;
  int y = 0;
  int worst = 0;
  int samples = 0;
  int wrong = 0;
  int values[3] = {0, 0, 0};
  while (colour ? std::fscanf(file, "%d %d %d %d %d", &x, &y, &values[0], &values[1], &values[2]) == 5
                : std::fscanf(file, "%d %d %d", &x, &y, &values[0]) == 3) {
    ++samples;
    const std::size_t index = static_cast<std::size_t>(y) * pixels.width + x;
    bool bad = false;
    for (int c = 0; c < (colour ? 3 : 1); ++c) {
      const int actual = colour ? static_cast<int>(pixels.rgb[index * 3 + static_cast<std::size_t>(c)])
                                : static_cast<int>(pixels.hu[index]);
      const int difference = actual > values[c] ? actual - values[c] : values[c] - actual;
      if (difference > worst) worst = difference;
      if (difference > tolerance) bad = true;
    }
    if (bad) ++wrong;
  }
  std::fclose(file);
  check(samples > 100, folder + ": too few reference samples");
  check(wrong == 0, folder + ": " + std::to_string(wrong) + " of " + std::to_string(samples) +
                        " samples outside tolerance " + std::to_string(tolerance) +
                        " (worst " + std::to_string(worst) + ")");
}

}  // namespace

int main(int argc, char** argv) {
  const std::string root = argc > 1 ? argv[1] : "core/tests/fixtures";

  // Прогрессивный JPEG (SOF2): эталон — то, что вернул Pillow при чтении того
  // же потока. Расхождение допускается только на уровне округления ДКП.
  {
    pet::DicomSeries series;
    std::string error;
    if (pet::scanDicom(root + "/progressive_series", series, error)) {
      std::vector<std::uint8_t> expected(64u * 64u, 0);
      bool haveExpected = false;
      if (std::FILE* raw = std::fopen((root + "/progressive_series/expected.raw").c_str(), "rb")) {
        haveExpected = std::fread(expected.data(), 1, expected.size(), raw) == expected.size();
        std::fclose(raw);
      }
      check(haveExpected, "progressive: expected pixels are missing");
      pet::DicomPixels pixels;
      if (!pet::loadDicomSlice(series.slices[0].path, series, pixels, error, 0)) {
        check(false, "progressive: " + error);
      } else if (haveExpected) {
        check(pixels.hu.size() == expected.size(), "progressive: bad sample count");
        int mismatches = 0;
        int worst = 0;
        for (std::size_t i = 0; i < pixels.hu.size() && i < expected.size(); ++i) {
          const int difference =
              std::abs(static_cast<int>(pixels.hu[i]) - static_cast<int>(expected[i]));
          worst = std::max(worst, difference);
          if (difference > 2) ++mismatches;
        }
        std::printf("progressive JPEG: худшее расхождение %d\n", worst);
        check(mismatches == 0, "progressive: " + std::to_string(mismatches) + " wrong pixels");
      }
    } else {
      std::printf("SKIP progressive: %s\n", error.c_str());
    }
  }
  {
    pet::DicomSeries series;
    std::string error;
    check(pet::scanDicom(root + "/compressed_rle", series, error), "RLE series did not open: " + error);
    check(series.slices.size() == 3, "RLE: expected 3 slices");
    pet::DicomPixels pixels;
    if (pet::loadDicomSlice(series.slices[1].path, series, pixels, error, 0)) {
      int mismatches = 0;
      for (int y = 0; y < 64; ++y) {
        for (int x = 0; x < 64; ++x) {
          if (pixels.hu[static_cast<std::size_t>(y) * 64 + x] != expectedPixel(x, y, 1)) {
            ++mismatches;
          }
        }
      }
      check(mismatches == 0, "RLE: " + std::to_string(mismatches) + " wrong pixels");
    } else {
      check(false, "RLE: " + error);
    }
  }

  {
    pet::DicomSeries series;
    std::string error;
    check(pet::scanDicom(root + "/compressed_jpeg_lossless", series, error),
          "JPEG Lossless series did not open: " + error);
    for (std::size_t index = 0; index < series.slices.size() && index < 3; ++index) {
      pet::DicomPixels pixels;
      if (!pet::loadDicomSlice(series.slices[index].path, series, pixels, error, 0)) {
        check(false, "JPEG Lossless: " + error);
        continue;
      }
      int mismatches = 0;
      for (int y = 0; y < 64; ++y) {
        for (int x = 0; x < 64; ++x) {
          if (pixels.hu[static_cast<std::size_t>(y) * 64 + x] !=
              expectedPixel(x, y, static_cast<int>(index))) {
            ++mismatches;
          }
        }
      }
      check(mismatches == 0, "JPEG Lossless slice " + std::to_string(index) + ": " +
                                 std::to_string(mismatches) + " wrong pixels");
    }
  }

  {
    // Таблица Хаффмана с номером 1: в DHT id=1, в SOS Td=1. Раньше декодер
    // всегда брал таблицу 0 и валился с «corrupt entropy data».
    namespace fs = std::filesystem;
    const fs::path source = fs::path(root) / "compressed_jpeg_lossless" / "slice0.dcm";
    std::ifstream in(source, std::ios::binary);
    std::vector<unsigned char> bytes((std::istreambuf_iterator<char>(in)),
                                     std::istreambuf_iterator<char>());
    bool patched = false;
    for (std::size_t i = 0; i + 6 < bytes.size(); ++i) {
      if (bytes[i] != 0xFF) continue;
      if (bytes[i + 1] == 0xC4 && bytes[i + 4] == 0x00) {
        bytes[i + 4] = 0x01;
        patched = true;
      } else if (bytes[i + 1] == 0xDA && bytes[i + 4] == 1 && bytes[i + 6] == 0x00) {
        bytes[i + 6] = 0x10;
      }
    }
    check(patched, "JPEG Lossless table-1: DHT not found in the fixture");
    const fs::path folder = fs::temp_directory_path() / "pv_codec_tdl1";
    std::error_code ec;
    fs::remove_all(folder, ec);
    fs::create_directories(folder, ec);
    const fs::path target = folder / "slice0.dcm";
    std::ofstream out(target, std::ios::binary);
    out.write(reinterpret_cast<const char*>(bytes.data()),
              static_cast<std::streamsize>(bytes.size()));
    out.close();
    pet::DicomSeries tableSeries;
    std::string tableError;
    if (pet::scanDicom(folder.string(), tableSeries, tableError) && !tableSeries.slices.empty()) {
      pet::DicomPixels pixels;
      if (pet::loadDicomSlice(tableSeries.slices[0].path, tableSeries, pixels, tableError, 0)) {
        int mismatches = 0;
        if (pixels.hu.size() != 64u * 64u) {
          mismatches = 1;
        } else {
          for (int y = 0; y < 64; ++y)
            for (int x = 0; x < 64; ++x)
              if (pixels.hu[static_cast<std::size_t>(y) * 64 + x] != expectedPixel(x, y, 0))
                ++mismatches;
        }
        check(mismatches == 0, "JPEG Lossless Td=1: " + std::to_string(mismatches) +
                                   " wrong pixels");
      } else {
        check(false, "JPEG Lossless Td=1: " + tableError);
      }
    } else {
      check(false, "JPEG Lossless Td=1 series did not open: " + tableError);
    }
    fs::remove_all(folder, ec);
  }

  // SSSS=16 — особая разность 32768 без бит значения (Philips MR): первый
  // сэмпл 0 при предсказании 32768. Сверяем с эталоном генератора.
  checkAgainstReference(root + "/compressed_jpeg_lossless_cat16", 0, false);

  runFolder(root + "/compressed_jpegls", "1.2.840.10008.1.2.4.80", true);
  runFolder(root + "/compressed_jpeg2000", "1.2.840.10008.1.2.4.90", true);

  // JPEG Baseline — сжатие с потерями: сверяем с независимым декодером (libjpeg
  // через imagecodecs), допуск 2 на отсчёт.
  pet::DicomSeries baselineSeries;
  std::string baselineError;
  check(pet::scanDicom(root + "/compressed_jpeg_baseline", baselineSeries, baselineError),
        "JPEG Baseline series did not open: " + baselineError);
  check(baselineSeries.transferSyntax == "1.2.840.10008.1.2.4.50",
        "JPEG Baseline: unexpected transfer syntax");
  check(baselineSeries.bitsAllocated == 8, "JPEG Baseline: expected 8 bits");
  checkAgainstReference(root + "/compressed_jpeg_baseline", 2, false);
  checkAgainstReference(root + "/compressed_jpeg_baseline_color", 3, true);

  if (failures == 0) {
    std::printf("codec_test: ok\n");
    return 0;
  }
  std::printf("codec_test: %d failure(s)\n", failures);
  return 1;
}
