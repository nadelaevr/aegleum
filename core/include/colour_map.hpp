#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace pet {

// Цветовые карты для отображения: серые, «hot iron» (как на ПЭТ-станциях) и
// радужная. Значение берётся из уже оконно-нормированного 8-битного среза.
enum class ColourMap {
  Gray = 0,
  HotIron = 1,
  Rainbow = 2,
};

// Следующая карта по кругу: клавиша C в вьюерах.
ColourMap nextColourMap(ColourMap map);

// Название для заголовка окна.
const char* colourMapName(ColourMap map);

// Переводит серый кадр в RGB. Для ColourMap::Gray rgb остаётся пустым: там
// достаточно одной текстуры-люминанса, и лишняя память не нужна.
void applyColourMap(const std::uint8_t* gray, std::size_t count, ColourMap map,
                    std::vector<std::uint8_t>& rgb);

}  // namespace pet
