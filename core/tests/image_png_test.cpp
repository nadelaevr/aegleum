// Проверки PNG-кодера: файл обязан читаться обратно байт в байт, а испорченные
// контрольные суммы — отвергаться. Без обратного разбора проверка сводилась бы
// к «файл создался».

#include "image_png.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstdint>
#include <string>
#include <vector>

namespace {

int failures = 0;

void check(bool condition, const std::string& what) {
  if (condition) {
    std::printf("ok %s\n", what.c_str());
  } else {
    ++failures;
    std::printf("FAIL %s\n", what.c_str());
  }
}

std::string tempPath(const char* name) {
  // На Linux это TMPDIR, на Windows — TEMP: путь /tmp там не существует,
  // и тест падал на записи файла, а не на кодеке.
  const char* dir = std::getenv("TMPDIR");
  if (dir == nullptr) dir = std::getenv("TEMP");
  if (dir == nullptr) dir = std::getenv("TMP");
  const std::string folder = dir != nullptr ? std::string(dir) : std::string(".");
  return folder + "/" + name;
}

}  // namespace

int main() {
  const int width = 37;
  const int height = 23;
  std::vector<std::uint8_t> source(static_cast<std::size_t>(width) * height * 4);
  for (int y = 0; y < height; ++y) {
    for (int x = 0; x < width; ++x) {
      std::uint8_t* pixel = source.data() + (static_cast<std::size_t>(y) * width + x) * 4;
      pixel[0] = static_cast<std::uint8_t>(x * 7);
      pixel[1] = static_cast<std::uint8_t>(y * 11);
      pixel[2] = static_cast<std::uint8_t>((x + y) * 3);
      pixel[3] = static_cast<std::uint8_t>(255 - x);
    }
  }

  const std::string path = tempPath("pet_image_png_test.png");
  check(pet::writePngRgba(path, width, height, source.data()), "PNG записан");

  int readWidth = 0;
  int readHeight = 0;
  std::vector<std::uint8_t> restored;
  std::string error;
  check(pet::readPngRgba(path, readWidth, readHeight, restored, error),
        "PNG прочитан обратно (" + error + ")");
  check(readWidth == width && readHeight == height, "размеры совпали");
  check(restored == source, "пиксели совпали байт в байт");

  // Порченый CRC в IHDR: декодер обязан отказаться, а не отдать мусор.
  {
    std::vector<std::uint8_t> bytes;
    std::FILE* file = std::fopen(path.c_str(), "rb");
    check(file != nullptr, "файл открылся для порчи");
    if (file != nullptr) {
      std::uint8_t buffer[4096];
      std::size_t read = 0;
      while ((read = std::fread(buffer, 1, sizeof(buffer), file)) > 0) {
        bytes.insert(bytes.end(), buffer, buffer + read);
      }
      std::fclose(file);
    }
    if (bytes.size() > 32) {
      bytes[20] ^= 0xFF;  // байт внутри имени типа чанка IHDR
      const std::string broken = tempPath("pet_image_png_broken.png");
      std::FILE* out = std::fopen(broken.c_str(), "wb");
      if (out != nullptr) {
        std::fwrite(bytes.data(), 1, bytes.size(), out);
        std::fclose(out);
      }
      int w = 0;
      int h = 0;
      std::vector<std::uint8_t> pixels;
      std::string brokenError;
      check(!pet::readPngRgba(broken, w, h, pixels, brokenError),
            "испорченный чанк отвергается");
      std::remove(broken.c_str());
    }
  }

  // Кадр больше одного stored-блока: 300×200 RGBA — это 240 200 байт данных,
  // то есть четыре блока по 65535. Проверяем, что склейка не теряет строки.
  {
    const int bigW = 300;
    const int bigH = 200;
    std::vector<std::uint8_t> big(static_cast<std::size_t>(bigW) * bigH * 4, 0);
    for (std::size_t i = 0; i < big.size(); i += 4) {
      big[i] = static_cast<std::uint8_t>(i & 0xFF);
      big[i + 1] = static_cast<std::uint8_t>((i >> 8) & 0xFF);
      big[i + 2] = 0x40;
      big[i + 3] = 0xFF;
    }
    const std::string bigPath = tempPath("pet_image_png_big.png");
    check(pet::writePngRgba(bigPath, bigW, bigH, big.data()), "большой PNG записан");
    int w = 0;
    int h = 0;
    std::vector<std::uint8_t> pixels;
    std::string bigError;
    check(pet::readPngRgba(bigPath, w, h, pixels, bigError),
          "большой PNG прочитан (" + bigError + ")");
    check(pixels == big, "большой PNG без потерь на границах блоков");
    std::remove(bigPath.c_str());
  }

  // Нулевой и отрицательный размер — отказ, а не падение.
  check(!pet::writePngRgba(tempPath("pet_image_png_zero.png"), 0, 10, source.data()),
        "нулевая ширина отвергается");
  check(!pet::writePngRgba(tempPath("pet_image_png_null.png"), 4, 4, nullptr),
        "нулевой указатель отвергается");

  std::remove(path.c_str());

  if (failures == 0) {
    std::printf("image_png_test: ok\n");
    return 0;
  }
  std::printf("image_png_test: %d failed\n", failures);
  return 1;
}
