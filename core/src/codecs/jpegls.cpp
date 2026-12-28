// JPEG-LS (DICOM 1.2.840.10008.1.2.4.80 и .81) через CharLS.
//
// Свой декодер писать не стали: JPEG-LS — это адаптивное арифметическое
// кодирование с контекстами, и цена ошибки здесь выше, чем размер библиотеки.
// CharLS — BSD-3, его же использует GDCM; лежит в third_party/charls.

#include <cstring>
#include <exception>

#include "charls/charls.hpp"
#include "codec_internal.hpp"

namespace pet {

bool decodeJpegLsFrame(const std::uint8_t* data, std::size_t size, int rows, int columns,
                       int bitsAllocated, int bitsStored, CodecImage& image, std::size_t& consumed,
                       std::string& error) {
  (void)bitsAllocated;
  (void)bitsStored;
  consumed = size;
  try {
    charls::jpegls_decoder decoder(data, size, true);
    const charls::frame_info& info = decoder.frame_info();
    if (info.component_count != 1) {
      error = "JPEG-LS: only single-component images are supported";
      return false;
    }
    if (rows > 0 && columns > 0 &&
        (static_cast<int>(info.width) != columns || static_cast<int>(info.height) != rows)) {
      error = "JPEG-LS: frame size does not match the DICOM header";
      return false;
    }
    const std::size_t destinationSize = decoder.get_destination_size();
    std::vector<std::uint8_t> buffer(destinationSize);
    decoder.decode(buffer.data(), destinationSize);

    const std::size_t count =
        static_cast<std::size_t>(info.width) * static_cast<std::size_t>(info.height);
    image.width = static_cast<int>(info.width);
    image.height = static_cast<int>(info.height);
    image.bitsPerSample = info.bits_per_sample;
    image.samples.resize(count);
    if (info.bits_per_sample <= 8) {
      for (std::size_t i = 0; i < count; ++i) image.samples[i] = buffer[i];
    } else {
      // samples — это int32, поэтому копируем по элементу: memcpy 16-битных
      // значений в 32-битный массив сдвигает все пиксели, кроме первого.
      for (std::size_t i = 0; i < count; ++i) {
        std::uint16_t value = 0;
        std::memcpy(&value, buffer.data() + i * sizeof(std::uint16_t), sizeof(value));
        image.samples[i] = value;
      }
    }
    return true;
  } catch (const charls::jpegls_error& exception) {
    error = std::string("JPEG-LS: ") + exception.what();
    return false;
  } catch (const std::exception& exception) {
    error = std::string("JPEG-LS: ") + exception.what();
    return false;
  }
}

}  // namespace pet
