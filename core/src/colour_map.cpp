#include "colour_map.hpp"

#include <algorithm>
#include <array>

namespace pet {
namespace {

struct Stop {
  double position;   // 0..1
  std::uint8_t red;
  std::uint8_t green;
  std::uint8_t blue;
};

// «Hot iron»: чёрный → тёмно-красный → оранжевый → жёлтый → белый.
// Это та карта, к которой привыкли на ПЭТ-станциях.
const std::array<Stop, 5> kHotIron = {{{0.00, 0, 0, 0},
                                        {0.25, 110, 0, 0},
                                        {0.50, 200, 60, 0},
                                        {0.75, 255, 180, 30},
                                        {1.00, 255, 255, 255}}};

// Радужная (приближение jet): синий → голубой → зелёный → жёлтый → красный.
const std::array<Stop, 5> kRainbow = {{{0.00, 0, 0, 130},
                                       {0.25, 0, 120, 255},
                                       {0.50, 0, 220, 90},
                                       {0.75, 255, 220, 0},
                                       {1.00, 255, 40, 0}}};

std::uint8_t interpolate(std::uint8_t from, std::uint8_t to, double t) {
  const double value = static_cast<double>(from) + (static_cast<double>(to) - from) * t;
  return static_cast<std::uint8_t>(std::clamp(value, 0.0, 255.0) + 0.5);
}

template <std::size_t N>
void applyStops(const std::array<Stop, N>& stops, const std::uint8_t* gray, std::size_t count,
                std::vector<std::uint8_t>& rgb) {
  rgb.resize(count * 3);
  for (std::size_t i = 0; i < count; ++i) {
    const double position = static_cast<double>(gray[i]) / 255.0;
    std::size_t index = 0;
    while (index + 2 < N && position > stops[index + 1].position) ++index;
    const Stop& from = stops[index];
    const Stop& to = stops[index + 1];
    const double span = to.position - from.position;
    const double t = span <= 0.0 ? 0.0 : std::clamp((position - from.position) / span, 0.0, 1.0);
    rgb[i * 3] = interpolate(from.red, to.red, t);
    rgb[i * 3 + 1] = interpolate(from.green, to.green, t);
    rgb[i * 3 + 2] = interpolate(from.blue, to.blue, t);
  }
}

}  // namespace

ColourMap nextColourMap(ColourMap map) {
  switch (map) {
    case ColourMap::Gray:
      return ColourMap::HotIron;
    case ColourMap::HotIron:
      return ColourMap::Rainbow;
    case ColourMap::Rainbow:
      break;
  }
  return ColourMap::Gray;
}

const char* colourMapName(ColourMap map) {
  switch (map) {
    case ColourMap::Gray:
      return "gray";
    case ColourMap::HotIron:
      return "hot iron";
    case ColourMap::Rainbow:
      return "rainbow";
  }
  return "gray";
}

void applyColourMap(const std::uint8_t* gray, std::size_t count, ColourMap map,
                    std::vector<std::uint8_t>& rgb) {
  if (gray == nullptr || count == 0 || map == ColourMap::Gray) {
    rgb.clear();
    return;
  }
  if (map == ColourMap::HotIron) {
    applyStops(kHotIron, gray, count, rgb);
    return;
  }
  applyStops(kRainbow, gray, count, rgb);
}

}  // namespace pet
