#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace pet {

// Запись кадра в PNG без внешних библиотек.
//
// Поток deflate собирается из несжатых (stored) блоков — это законная часть
// формата, поэтому файл читает любой декодер. Цена — размер: примерно как BMP.
// Для снимков экрана вьюера этого достаточно, а зависимость от zlib не нужна.
//
// rgba — width*height*4 байт, порядок R,G,B,A.
bool writePngRgba(const std::string& path, int width, int height, const std::uint8_t* rgba);

// Разбор PNG, который пишем сами: сигнатура, IHDR, IDAT с несжатыми блоками,
// IEND и совпадение всех контрольных сумм. Нужен тестам: без него проверка
// сводилась бы к «файл создался».
bool readPngRgba(const std::string& path, int& width, int& height,
                 std::vector<std::uint8_t>& rgba, std::string& error);

}  // namespace pet
