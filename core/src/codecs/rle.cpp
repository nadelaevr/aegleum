#include "../../include/dicom_codec.hpp"

#include <algorithm>
#include <cstring>

#include "codec_internal.hpp"

namespace pet {
namespace {

// DICOM RLE Lossless (PS3.5, Annex G): заголовок 64 байта, дальше по сегменту
// на каждый байт сэмпла (старший байт первым), каждый сегмент — PackBits.
bool decodeRle(const std::uint8_t* data, std::size_t size, int rows, int columns,
               int bitsAllocated, int samplesPerPixel, CodecImage& image, std::string& error) {
  if (size < 64) {
    error = "RLE stream shorter than header";
    return false;
  }
  // Заголовок: 4 байта — число сегментов, дальше до 15 смещений по 4 байта.
  const std::uint32_t segments = codec::readU32LE(data);
  const int bytesPerSample = bitsAllocated / 8;
  if (bytesPerSample < 1 || bytesPerSample > 4) {
    error = "RLE: unsupported BitsAllocated";
    return false;
  }
  const int expectedSegments = bytesPerSample * samplesPerPixel;
  if (segments == 0 || segments > 15 || static_cast<int>(segments) < expectedSegments) {
    error = "RLE: bad segment count";
    return false;
  }
  std::vector<std::uint32_t> offsets(segments + 1, 0);
  for (std::uint32_t i = 0; i < segments; ++i) {
    offsets[i] = codec::readU32LE(data + 4 + 4 * i);
  }
  offsets[segments] = static_cast<std::uint32_t>(size);

  const std::size_t pixels = static_cast<std::size_t>(rows) * static_cast<std::size_t>(columns);
  // Сегменты идут по сэмплам: для 16 бит сначала все старшие байты, потом младшие.
  std::vector<std::vector<std::uint8_t>> planes(expectedSegments,
                                                std::vector<std::uint8_t>(pixels, 0));
  for (int segment = 0; segment < expectedSegments; ++segment) {
    if (offsets[segment] >= size || offsets[segment] >= offsets[segment + 1]) {
      error = "RLE: segment outside stream";
      return false;
    }
    const std::uint8_t* p = data + offsets[segment];
    const std::uint8_t* end = data + std::min<std::size_t>(offsets[segment + 1], size);
    std::size_t produced = 0;
    std::vector<std::uint8_t>& plane = planes[static_cast<std::size_t>(segment)];
    while (p < end && produced < pixels) {
      const std::int8_t control = static_cast<std::int8_t>(*p++);
      if (control >= 0) {
        const int count = control + 1;
        for (int i = 0; i < count && p < end && produced < pixels; ++i) {
          plane[produced++] = *p++;
        }
      } else if (control != -128) {
        if (p >= end) break;
        const int count = -static_cast<int>(control) + 1;
        const std::uint8_t value = *p++;
        for (int i = 0; i < count && produced < pixels; ++i) plane[produced++] = value;
      }
    }
    if (produced < pixels) {
      error = "RLE: segment ended early";
      return false;
    }
  }

  image.width = columns;
  image.height = rows;
  image.bitsPerSample = bitsAllocated;
  image.samples.resize(pixels);
  for (std::size_t i = 0; i < pixels; ++i) {
    // Сегменты идут от старшего байта к младшему (PS3.5, G.2).
    std::int32_t value = 0;
    for (int segment = 0; segment < expectedSegments; ++segment) {
      value = (value << 8) | planes[static_cast<std::size_t>(segment)][i];
    }
    image.samples[i] = value;
  }
  return true;
}

}  // namespace

bool decodeRleFrame(const std::uint8_t* data, std::size_t size, int rows, int columns,
                    int bitsAllocated, int samplesPerPixel, CodecImage& image, std::string& error) {
  return decodeRle(data, size, rows, columns, bitsAllocated, samplesPerPixel, image, error);
}

}  // namespace pet
