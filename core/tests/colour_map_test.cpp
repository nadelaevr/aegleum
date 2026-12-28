// Цветовые карты: ключевые точки и цикл переключения.

#include <cstdio>
#include <string>
#include <vector>

#include "colour_map.hpp"

namespace {

int failures = 0;

void check(bool condition, const std::string& message) {
  if (!condition) {
    std::printf("FAIL: %s\n", message.c_str());
    ++failures;
  }
}

}  // namespace

int main() {
  // Серый режим не создаёт RGB: вьюер показывает его одной текстурой.
  {
    std::vector<std::uint8_t> gray(256);
    for (int i = 0; i < 256; ++i) gray[static_cast<std::size_t>(i)] = static_cast<std::uint8_t>(i);
    std::vector<std::uint8_t> rgb(7, 1);
    pet::applyColourMap(gray.data(), gray.size(), pet::ColourMap::Gray, rgb);
    check(rgb.empty(), "gray map must not produce RGB");
  }

  // Hot iron: чёрный на нуле, белый на максимуме, середина — красноватая,
  // а не серая (это и отличает карту от градаций серого).
  {
    std::vector<std::uint8_t> gray = {0, 128, 255};
    std::vector<std::uint8_t> rgb;
    pet::applyColourMap(gray.data(), gray.size(), pet::ColourMap::HotIron, rgb);
    check(rgb.size() == 9, "hot iron: wrong output size");
    check(rgb[0] == 0 && rgb[1] == 0 && rgb[2] == 0, "hot iron: zero is not black");
    check(rgb[6] == 255 && rgb[7] == 255 && rgb[8] == 255, "hot iron: maximum is not white");
    check(rgb[3] > rgb[4] && rgb[3] > rgb[2], "hot iron: middle is not reddish");
  }

  // Радужная карта на середине зелёная, а на максимуме красная.
  {
    std::vector<std::uint8_t> gray = {128, 255};
    std::vector<std::uint8_t> rgb;
    pet::applyColourMap(gray.data(), gray.size(), pet::ColourMap::Rainbow, rgb);
    check(rgb[1] > rgb[0] && rgb[1] > rgb[2], "rainbow: middle is not green");
    check(rgb[3] > rgb[4] && rgb[3] > rgb[5], "rainbow: maximum is not red");
  }

  // Монотонность яркости у hot iron: ярче значение — не темнее картинка.
  {
    std::vector<std::uint8_t> gray(256);
    for (int i = 0; i < 256; ++i) gray[static_cast<std::size_t>(i)] = static_cast<std::uint8_t>(i);
    std::vector<std::uint8_t> rgb;
    pet::applyColourMap(gray.data(), gray.size(), pet::ColourMap::HotIron, rgb);
    int drops = 0;
    for (int i = 1; i < 256; ++i) {
      const int previous = rgb[static_cast<std::size_t>(i - 1) * 3] +
                           rgb[static_cast<std::size_t>(i - 1) * 3 + 1] +
                           rgb[static_cast<std::size_t>(i - 1) * 3 + 2];
      const int current = rgb[static_cast<std::size_t>(i) * 3] +
                          rgb[static_cast<std::size_t>(i) * 3 + 1] +
                          rgb[static_cast<std::size_t>(i) * 3 + 2];
      if (current < previous) ++drops;
    }
    check(drops == 0, "hot iron: brightness is not monotonic");
  }

  // Переключение по кругу.
  {
    check(pet::nextColourMap(pet::ColourMap::Gray) == pet::ColourMap::HotIron, "cycle 1");
    check(pet::nextColourMap(pet::ColourMap::HotIron) == pet::ColourMap::Rainbow, "cycle 2");
    check(pet::nextColourMap(pet::ColourMap::Rainbow) == pet::ColourMap::Gray, "cycle 3");
    check(std::string(pet::colourMapName(pet::ColourMap::HotIron)) == "hot iron", "map name");
  }

  if (failures == 0) {
    std::printf("colour_map_test: ok\n");
    return 0;
  }
  std::printf("colour_map_test: %d failure(s)\n", failures);
  return 1;
}
