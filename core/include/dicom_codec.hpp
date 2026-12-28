#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace pet {

// Декодированное изображение одного кадра: сырые значения без Rescale,
// в том же представлении, что и несжатые пиксели (для 16 бит — 0..65535).
struct CodecImage {
  int width = 0;
  int height = 0;
  int bitsPerSample = 16;
  int components = 1;   // 1 — оттенки серого, 3 — RGB (по три отсчёта на пиксель)
  std::vector<std::int32_t> samples;
};

// Сжатый синтаксис, для которого есть декодер.
bool isSupportedCompressedSyntax(const std::string& transferSyntax);

// Сжатые синтаксисы DICOM, которые вьюер распознаёт (даже если не умеет).
bool isCompressedSyntax(const std::string& transferSyntax);

// Декодирует один кадр из потока кадров. consumed — сколько байт потока занял
// кадр: нужно, когда в одном потоке лежат несколько кадров без таблицы смещений.
bool decodeCompressedFrame(const std::string& transferSyntax, const std::uint8_t* data,
                           std::size_t size, int rows, int columns, int bitsAllocated,
                           int bitsStored, int pixelRepresentation, CodecImage& image,
                           std::size_t& consumed, std::string& error);

}  // namespace pet
