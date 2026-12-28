#pragma once

#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#include "dicom_codec.hpp"

namespace pet {
namespace codec {

inline std::uint16_t readU16BE(const std::uint8_t* p) {
  return static_cast<std::uint16_t>((p[0] << 8) | p[1]);
}

inline std::uint32_t readU32LE(const std::uint8_t* p) {
  return static_cast<std::uint32_t>(p[0]) | (static_cast<std::uint32_t>(p[1]) << 8) |
         (static_cast<std::uint32_t>(p[2]) << 16) | (static_cast<std::uint32_t>(p[3]) << 24);
}

// Поток бит JPEG: байты читаются старшими битами вперёд, 0xFF00 — это байт
// 0xFF, а маркер (0xFFD0..0xFFD9) обрывает текущий сегмент.
class JpegBitReader {
 public:
  JpegBitReader(const std::uint8_t* data, std::size_t size) : data_(data), size_(size) {}

  // Читает count бит (count <= 24). false — данные кончились или встретился маркер.
  bool getBits(int count, std::uint32_t& value) {
    while (bits_ < count) {
      if (!nextByte()) return false;
    }
    value = (buffer_ >> (bits_ - count)) & ((1u << count) - 1u);
    bits_ -= count;
    return true;
  }

  bool getBit(int& bit) {
    std::uint32_t value = 0;
    if (!getBits(1, value)) return false;
    bit = static_cast<int>(value);
    return true;
  }

  // Выравнивание на границу байта и пропуск маркера перезапуска.
  bool skipRestart() {
    bits_ = 0;
    markerHit_ = false;
    while (pos_ + 1 < size_) {
      if (data_[pos_] != 0xFF) {
        ++pos_;
        continue;
      }
      const std::uint8_t marker = data_[pos_ + 1];
      if (marker == 0x00) {
        pos_ += 2;
        continue;
      }
      if (marker == 0xFF) {
        // Байты-заполнители перед маркером (T.81 B.1.1.2): 0xFF 0xFF ... маркер.
        ++pos_;
        continue;
      }
      pos_ += 2;
      if (marker >= 0xD0 && marker <= 0xD7) return true;
      if (marker == 0xD9) return false;
      // Прочие маркеры внутри энтропийного потока означают конец данных.
      return false;
    }
    return false;
  }

  std::size_t position() const { return pos_; }
  bool markerHit() const { return markerHit_; }

 private:
  bool nextByte() {
    if (markerHit_) return false;
    std::uint8_t byte = 0;
    for (;;) {
      if (pos_ >= size_) return false;
      byte = data_[pos_];
      if (byte != 0xFF) {
        ++pos_;
        break;
      }
      if (pos_ + 1 >= size_) return false;
      const std::uint8_t marker = data_[pos_ + 1];
      if (marker == 0x00) {
        // Вставленный ноль: это настоящий байт 0xFF.
        pos_ += 2;
        break;
      }
      if (marker == 0xFF) {
        // Байт-заполнитель (fill byte) — пропускаем и смотрим следующий.
        ++pos_;
        continue;
      }
      markerHit_ = true;
      return false;
    }
    buffer_ = (buffer_ << 8) | byte;
    bits_ += 8;
    return true;
  }

  const std::uint8_t* data_ = nullptr;
  std::size_t size_ = 0;
  std::size_t pos_ = 0;
  std::uint32_t buffer_ = 0;
  int bits_ = 0;
  bool markerHit_ = false;
};

// Каноническая таблица Хаффмана JPEG.
class HuffmanTable {
 public:
  void build(const std::uint8_t* counts, const std::uint8_t* symbols) {
    lengths_.assign(17, 0);
    values_.clear();
    int total = 0;
    for (int i = 1; i <= 16; ++i) {
      lengths_[i] = counts[i - 1];
      total += counts[i - 1];
    }
    values_.assign(symbols, symbols + total);
    maxCode_.assign(17, -1);
    minCode_.assign(17, 0);
    valueOffset_.assign(17, 0);
    int code = 0;
    int index = 0;
    for (int length = 1; length <= 16; ++length) {
      const int count = lengths_[length];
      valueOffset_[length] = index;
      minCode_[length] = code;
      code += count;
      index += count;
      maxCode_[length] = count > 0 ? code - 1 : -1;
      code <<= 1;
    }
    empty_ = values_.empty();
  }

  bool empty() const { return empty_; }

  bool decode(JpegBitReader& reader, int& symbol) const {
    if (empty_) return false;
    int code = 0;
    for (int length = 1; length <= 16; ++length) {
      int bit = 0;
      if (!reader.getBit(bit)) return false;
      code = (code << 1) | bit;
      if (maxCode_[length] >= 0 && code <= maxCode_[length]) {
        const int index = valueOffset_[length] + code - minCode_[length];
        if (index < 0 || index >= static_cast<int>(values_.size())) return false;
        symbol = values_[static_cast<std::size_t>(index)];
        return true;
      }
    }
    return false;
  }

 private:
  std::vector<int> lengths_;
  std::vector<std::uint8_t> values_;
  std::vector<int> maxCode_;
  std::vector<int> minCode_;
  std::vector<int> valueOffset_;
  bool empty_ = true;
};

}  // namespace codec

bool decodeRleFrame(const std::uint8_t* data, std::size_t size, int rows, int columns,
                    int bitsAllocated, int samplesPerPixel, CodecImage& image, std::string& error);

bool decodeJpegLosslessFrame(const std::uint8_t* data, std::size_t size, int rows, int columns,
                             int bitsAllocated, int bitsStored, CodecImage& image,
                             std::size_t& consumed, std::string& error);

bool decodeJpegBaselineFrame(const std::uint8_t* data, std::size_t size, int bitsAllocated,
                             CodecImage& image, std::size_t& consumed, std::string& error);

bool decodeJpegLsFrame(const std::uint8_t* data, std::size_t size, int rows, int columns,
                       int bitsAllocated, int bitsStored, CodecImage& image, std::size_t& consumed,
                       std::string& error);

// Прогрессивный JPEG (SOF2): несколько проходов по одним и тем же блокам.
// Декодируется отдельно от baseline, чтобы не усложнять горячий путь.
bool decodeJpegProgressiveFrame(const std::uint8_t* data, std::size_t size, CodecImage& image,
                                std::size_t& consumed, std::string& error);

// Общие с baseline кирпичи: позиция коэффициента в естественном порядке и
// обратное ДКП. Вынесены, чтобы прогрессивный декодер не дублировал 200 строк.
int jpegZigZagAt(int position);
void jpegInverseDct(const std::int32_t* input, std::uint16_t* output, int stride, int maxValue);

bool decodeJpeg2000Frame(const std::uint8_t* data, std::size_t size, int rows, int columns,
                         int bitsAllocated, int bitsStored, CodecImage& image,
                         std::size_t& consumed, std::string& error);

}  // namespace pet
