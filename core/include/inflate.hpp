#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace pet {

// Распаковка deflate-потока: нужна для Deflated Explicit VR LE (DICOM
// 1.2.840.10008.1.2.1.99), где набор данных сжат целиком. Понимает и «сырой»
// deflate по RFC 1951 (как требует DICOM), и поток с zlib-обёрткой RFC 1950.
// Вывод дополняется в out; при ошибке возвращает false и заполняет error.
bool zlibInflate(const std::uint8_t* data, std::size_t size, std::vector<std::uint8_t>& out,
                 std::string& error);

}  // namespace pet
