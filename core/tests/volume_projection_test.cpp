// Проверка проекции максимальной интенсивности (MIP): геометрия лучей,
// масштаб значений и устойчивость к повороту.

#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

#include "volume_projection.hpp"

namespace {

int failures = 0;

void check(bool condition, const std::string& message) {
  if (!condition) {
    std::printf("FAIL: %s\n", message.c_str());
    ++failures;
  }
}

pet::VolumeGeometry makeGeometry(int size) {
  pet::VolumeGeometry geometry;
  geometry.width = size;
  geometry.height = size;
  geometry.depth = size;
  geometry.spacingX = 1.0;
  geometry.spacingY = 1.0;
  geometry.spacingZ = 1.0;
  return geometry;
}

std::uint8_t mapValue(double value, double windowWidth, double windowLevel) {
  const double lower = windowLevel - windowWidth * 0.5;
  double mapped = (value - lower) * (255.0 / windowWidth);
  mapped = mapped < 0.0 ? 0.0 : (mapped > 255.0 ? 255.0 : mapped);
  return static_cast<std::uint8_t>(mapped);
}

}  // namespace

int main() {
  const int size = 24;
  const pet::VolumeGeometry geometry = makeGeometry(size);
  const std::size_t count = static_cast<std::size_t>(size) * size * size;

  // 1. Однородный объём: все внутренние пиксели показывают одно значение.
  {
    std::vector<std::int16_t> volume(count, 100);
    pet::MipParams params;
    params.width = 32;
    params.height = 32;
    params.windowWidth = 400.0;
    params.windowLevel = 40.0;
    std::vector<std::uint8_t> image;
    std::string error;
    check(pet::renderMip(volume.data(), geometry, params, image, error),
          "uniform volume: " + error);
    check(image.size() == 32u * 32u, "uniform volume: wrong output size");
    const std::uint8_t expected = mapValue(100.0, params.windowWidth, params.windowLevel);
    // Углы кадра лежат вне объёма (луч проходит мимо) — там честный ноль.
    // Поэтому сверяем центральную часть, где все лучи идут через объём.
    int wrong = 0;
    for (int y = 8; y < 24; ++y) {
      for (int x = 8; x < 24; ++x) {
        if (image[static_cast<std::size_t>(y) * 32 + x] != expected) ++wrong;
      }
    }
    check(wrong == 0, "uniform volume: " + std::to_string(wrong) + " pixels differ from " +
                          std::to_string(expected));
  }

  // 2. Один яркий воксель: он виден под любым углом, потому что MIP берёт
  //    максимум вдоль луча.
  {
    std::vector<std::int16_t> volume(count, 0);
    // Кубик 4x4x4, а не один воксель: луч с шагом полвокселя может пройти мимо
    // одиночного вокселя, и тогда проверялся бы шаг выборки, а не MIP.
    for (int z = 16; z < 20; ++z) {
      for (int y = 10; y < 14; ++y) {
        for (int x = 4; x < 8; ++x) {
          volume[(static_cast<std::size_t>(z) * size + y) * size + x] = 3000;
        }
      }
    }
    pet::MipParams params;
    params.width = 32;
    params.height = 32;
    params.windowWidth = 4000.0;
    params.windowLevel = 2000.0;
    const std::uint8_t expected = mapValue(3000.0, params.windowWidth, params.windowLevel);
    for (double yaw : {0.0, 45.0, 90.0, 180.0, -135.0}) {
      std::vector<std::uint8_t> image;
      std::string error;
      params.yawDegrees = yaw;
      check(pet::renderMip(volume.data(), geometry, params, image, error),
            "bright voxel at yaw " + std::to_string(yaw) + ": " + error);
      std::uint8_t maximum = 0;
      for (std::uint8_t value : image) maximum = std::max(maximum, value);
      check(maximum == expected, "bright voxel at yaw " + std::to_string(yaw) + ": max " +
                                     std::to_string(maximum) + ", expected " +
                                     std::to_string(expected));
    }
  }

  // 3. Поворот на 180°: картинка зеркалится по горизонтали.
  {
    std::vector<std::int16_t> volume(count, 0);
    for (int z = 0; z < size; ++z) {
      for (int y = 0; y < size; ++y) {
        for (int x = 0; x < size; ++x) {
          volume[(static_cast<std::size_t>(z) * size + y) * size + x] =
              static_cast<std::int16_t>(x * 40);
        }
      }
    }
    pet::MipParams params;
    params.width = 32;
    params.height = 32;
    params.windowWidth = 4000.0;
    params.windowLevel = 2000.0;
    std::vector<std::uint8_t> front;
    std::vector<std::uint8_t> back;
    std::string error;
    check(pet::renderMip(volume.data(), geometry, params, front, error), "mirror front: " + error);
    params.yawDegrees = 180.0;
    check(pet::renderMip(volume.data(), geometry, params, back, error), "mirror back: " + error);
    int far = 0;
    for (int y = 0; y < params.height; ++y) {
      for (int x = 0; x < params.width; ++x) {
        const int a = front[static_cast<std::size_t>(y) * params.width + x];
        const int b = back[static_cast<std::size_t>(y) * params.width + (params.width - 1 - x)];
        if (std::abs(a - b) > 2) ++far;
      }
    }
    check(far == 0, "180° rotation: " + std::to_string(far) + " pixels not mirrored");
  }

  // 4. Наклон: при pitch = 90° смотрим сверху, яркий воксель у края по z
  //    оказывается в центре кадра.
  {
    std::vector<std::int16_t> volume(count, 0);
    const int mid = size / 2;
    for (int z = mid - 2; z < mid + 2; ++z) {
      for (int y = mid - 2; y < mid + 2; ++y) {
        for (int x = mid - 2; x < mid + 2; ++x) {
          volume[(static_cast<std::size_t>(z) * size + y) * size + x] = 1000;
        }
      }
    }
    pet::MipParams params;
    params.width = 32;
    params.height = 32;
    params.windowWidth = 2000.0;
    params.windowLevel = 500.0;
    params.pitchDegrees = 60.0;
    std::vector<std::uint8_t> image;
    std::string error;
    check(pet::renderMip(volume.data(), geometry, params, image, error), "pitch: " + error);
    std::uint8_t maximum = 0;
    for (std::uint8_t value : image) maximum = std::max(maximum, value);
    check(maximum == mapValue(1000.0, params.windowWidth, params.windowLevel),
          "pitch: central voxel is not visible");
  }

  // 5. Ошибки: пустой объём и нулевой размер вывода.
  {
    std::vector<std::uint8_t> image;
    std::string error;
    pet::VolumeGeometry empty;
    check(!pet::renderMip(nullptr, empty, pet::MipParams{}, image, error), "null volume accepted");
    std::vector<std::int16_t> volume(count, 0);
    pet::MipParams params;
    params.width = 0;
    check(!pet::renderMip(volume.data(), geometry, params, image, error), "zero width accepted");
  }

  // 6. Объёмный рендер: плотный куб в центре должен дать видимую картинку,
  // за пределами объёма — остаться чёрным, а hot iron — дать цвет.
  {
    const int size = 32;
    pet::VolumeGeometry geometry = makeGeometry(size);
    std::vector<std::int16_t> volume(static_cast<std::size_t>(size) * size * size, -1000);
    for (int z = 10; z < 22; ++z) {
      for (int y = 10; y < 22; ++y) {
        for (int x = 10; x < 22; ++x) {
          volume[(static_cast<std::size_t>(z) * size + y) * size + x] = 400;
        }
      }
    }
    pet::VrParams params;
    params.width = 64;
    params.height = 64;
    params.windowWidth = 1000.0;
    params.windowLevel = -500.0;
    params.stepMm = 1.0;
    std::vector<std::uint8_t> rgb;
    std::string error;
    check(pet::renderVr(volume.data(), geometry, params, rgb, error), "VR renders");
    check(rgb.size() == 64u * 64u * 3u, "VR size");
    if (rgb.size() == 64u * 64u * 3u) {
      const std::size_t centre = (32u * 64u + 32u) * 3u;
      int brightest = 0;
      for (std::size_t i = 0; i < rgb.size(); ++i) {
        if (rgb[i] > brightest) brightest = rgb[i];
      }
      check(brightest > 40, "VR has signal");
      check(rgb[centre] + rgb[centre + 1] + rgb[centre + 2] > 20, "VR centre is lit");
      const std::size_t corner = 0;
      check(rgb[corner] + rgb[corner + 1] + rgb[corner + 2] == 0, "VR corner is empty");
    }

    // Освещение должно давать разброс яркости: если картинка везде одинаковая,
    // значит нормали не считаются и это не объём, а заливка.
    pet::VrParams flat = params;
    flat.ambient = 1.0;
    flat.diffuse = 0.0;
    flat.specular = 0.0;
    std::vector<std::uint8_t> flatRgb;
    check(pet::renderVr(volume.data(), geometry, flat, flatRgb, error), "VR flat renders");
    int different = 0;
    for (std::size_t i = 0; i < rgb.size() && i < flatRgb.size(); ++i) {
      if (rgb[i] != flatRgb[i]) ++different;
    }
    check(different > 0, "VR lighting changes the image");

    // Hot iron: цвет должен отличаться от серого.
    pet::VrParams hot = params;
    hot.hotIron = true;
    std::vector<std::uint8_t> hotRgb;
    check(pet::renderVr(volume.data(), geometry, hot, hotRgb, error), "VR hot iron renders");
    bool coloured = false;
    for (std::size_t i = 0; i + 2 < hotRgb.size(); i += 3) {
      if (hotRgb[i] != hotRgb[i + 1] || hotRgb[i + 1] != hotRgb[i + 2]) {
        coloured = true;
        break;
      }
    }
    check(coloured, "hot iron is coloured");
  }

  if (failures == 0) {
    std::printf("volume_projection_test: ok\n");
    return 0;
  }
  std::printf("volume_projection_test: %d failure(s)\n", failures);
  return 1;
}
