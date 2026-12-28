#include "inflate.hpp"

#include <array>

namespace pet {
namespace {

class BitSource {
 public:
  BitSource(const std::uint8_t* data, std::size_t size) : data_(data), size_(size) {}

  // Читает count бит младшими вперёд (порядок DEFLATE).
  bool bits(int count, std::uint32_t& value) {
    while (available_ < count) {
      if (position_ >= size_) return false;
      buffer_ |= static_cast<std::uint32_t>(data_[position_++]) << available_;
      available_ += 8;
    }
    value = buffer_ & ((1u << count) - 1u);
    buffer_ >>= count;
    available_ -= count;
    return true;
  }

  void alignToByte() {
    buffer_ = 0;
    available_ = 0;
  }

  bool readBytes(std::vector<std::uint8_t>& out, std::size_t count) {
    for (std::size_t i = 0; i < count; ++i) {
      if (position_ >= size_) return false;
      out.push_back(data_[position_++]);
    }
    return true;
  }

 private:
  const std::uint8_t* data_ = nullptr;
  std::size_t size_ = 0;
  std::size_t position_ = 0;
  std::uint32_t buffer_ = 0;
  int available_ = 0;
};

// Канонический код Хаффмана (как в puff): длины 1..15, символы упорядочены по
// кодам, декодирование идёт по битам без таблиц поиска.
struct Huffman {
  std::array<int, 16> counts{};
  std::vector<int> symbols;

  bool build(const std::vector<int>& lengths) {
    counts.fill(0);
    for (int length : lengths) {
      if (length < 0 || length > 15) return false;
      if (length > 0) ++counts[static_cast<std::size_t>(length)];
    }
    std::array<int, 16> offsets{};
    int total = 0;
    for (int length = 1; length < 16; ++length) {
      offsets[static_cast<std::size_t>(length)] = total;
      total += counts[static_cast<std::size_t>(length)];
    }
    if (total == 0) return false;
    symbols.assign(static_cast<std::size_t>(total), 0);
    for (std::size_t symbol = 0; symbol < lengths.size(); ++symbol) {
      const int length = lengths[symbol];
      if (length == 0) continue;
      symbols[static_cast<std::size_t>(offsets[static_cast<std::size_t>(length)]++)] =
          static_cast<int>(symbol);
    }
    return true;
  }

  bool decode(BitSource& source, int& symbol) const {
    int code = 0;
    int first = 0;
    int index = 0;
    for (int length = 1; length < 16; ++length) {
      std::uint32_t bit = 0;
      if (!source.bits(1, bit)) return false;
      code |= static_cast<int>(bit);
      const int count = counts[static_cast<std::size_t>(length)];
      if (code - first < count) {
        const std::size_t position = static_cast<std::size_t>(index + (code - first));
        if (position >= symbols.size()) return false;
        symbol = symbols[position];
        return true;
      }
      index += count;
      first = (first + count) << 1;
      code <<= 1;
    }
    return false;
  }
};

const int kLengthBase[29] = {3,  4,  5,  6,  7,  8,  9,  10, 11,  13,  15,  17,  19,  23, 27,
                             31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
const int kLengthExtra[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2,
                              2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
const int kDistanceBase[30] = {1,   2,   3,   4,   5,   7,    9,    13,   17,   25,
                               33,  49,  65,  97,  129, 193,  257,  385,  513,  769,
                               1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
const int kDistanceExtra[30] = {0, 0, 0, 0, 1, 1, 2, 2,  3,  3,  4,  4,  5,  5,  6,
                                6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};

bool inflateBlock(BitSource& source, const Huffman& literals, const Huffman& distances,
                  std::vector<std::uint8_t>& out) {
  while (true) {
    int symbol = 0;
    if (!literals.decode(source, symbol)) return false;
    if (symbol < 256) {
      out.push_back(static_cast<std::uint8_t>(symbol));
      continue;
    }
    if (symbol == 256) return true;  // конец блока
    const int lengthIndex = symbol - 257;
    if (lengthIndex < 0 || lengthIndex >= 29) return false;
    std::uint32_t extra = 0;
    if (kLengthExtra[lengthIndex] > 0) {
      if (!source.bits(kLengthExtra[lengthIndex], extra)) return false;
    }
    const int length = kLengthBase[lengthIndex] + static_cast<int>(extra);

    int distanceSymbol = 0;
    if (!distances.decode(source, distanceSymbol)) return false;
    if (distanceSymbol < 0 || distanceSymbol >= 30) return false;
    std::uint32_t distanceExtra = 0;
    if (kDistanceExtra[distanceSymbol] > 0) {
      if (!source.bits(kDistanceExtra[distanceSymbol], distanceExtra)) return false;
    }
    const std::size_t distance =
        static_cast<std::size_t>(kDistanceBase[distanceSymbol] + static_cast<int>(distanceExtra));
    if (distance == 0 || distance > out.size()) return false;
    const std::size_t start = out.size() - distance;
    for (int i = 0; i < length; ++i) out.push_back(out[start + static_cast<std::size_t>(i)]);
  }
}

bool buildFixed(Huffman& literals, Huffman& distances) {
  std::vector<int> literalLengths(288, 0);
  for (int symbol = 0; symbol < 288; ++symbol) {
    int length = 8;
    if (symbol < 144) {
      length = 8;
    } else if (symbol < 256) {
      length = 9;
    } else if (symbol < 280) {
      length = 7;
    } else {
      length = 8;
    }
    literalLengths[static_cast<std::size_t>(symbol)] = length;
  }
  if (!literals.build(literalLengths)) return false;
  std::vector<int> distanceLengths(30, 5);
  return distances.build(distanceLengths);
}

}  // namespace

bool zlibInflate(const std::uint8_t* data, std::size_t size, std::vector<std::uint8_t>& out,
                 std::string& error) {
  if (data == nullptr || size < 2) {
    error = "zlib: stream too short";
    return false;
  }
  // DICOM (PS3.5) требует «сырой» deflate по RFC 1951, но часть архиваторов
  // пишет поток с zlib-обёрткой RFC 1950. Отличаем по заголовку: у zlib это
  // CMF/FLG, где CM = 8, а два байта кратны 31.
  const std::uint16_t header = static_cast<std::uint16_t>((data[0] << 8) | data[1]);
  const bool zlibWrapped = (data[0] & 0x0F) == 8 && (data[0] >> 4) <= 7 && header % 31 == 0;
  const std::size_t start = zlibWrapped ? 2 : 0;

  BitSource source(data + start, size - start);
  bool last = false;
  while (!last) {
    std::uint32_t lastBit = 0;
    std::uint32_t typeBits = 0;
    if (!source.bits(1, lastBit) || !source.bits(2, typeBits)) {
      error = "zlib: truncated block header";
      return false;
    }
    last = lastBit != 0;
    const int type = static_cast<int>(typeBits);

    if (type == 0) {  // без сжатия
      source.alignToByte();
      std::uint32_t length = 0;
      std::uint32_t inverse = 0;
      if (!source.bits(16, length) || !source.bits(16, inverse)) {
        error = "zlib: truncated stored block";
        return false;
      }
      if ((length & 0xFFFF) != ((~inverse) & 0xFFFF)) {
        error = "zlib: stored block length mismatch";
        return false;
      }
      if (!source.readBytes(out, length)) {
        error = "zlib: truncated stored data";
        return false;
      }
    } else if (type == 1) {  // фиксированные коды
      Huffman literals;
      Huffman distances;
      if (!buildFixed(literals, distances)) {
        error = "zlib: fixed tables failed";
        return false;
      }
      if (!inflateBlock(source, literals, distances, out)) {
        error = "zlib: corrupted fixed block";
        return false;
      }
    } else if (type == 2) {  // динамические коды
      std::uint32_t literalCount = 0;
      std::uint32_t distanceCount = 0;
      std::uint32_t codeCount = 0;
      if (!source.bits(5, literalCount) || !source.bits(5, distanceCount) ||
          !source.bits(4, codeCount)) {
        error = "zlib: truncated dynamic header";
        return false;
      }
      const int literalSymbols = static_cast<int>(literalCount) + 257;
      const int distanceSymbols = static_cast<int>(distanceCount) + 1;
      const int codeSymbols = static_cast<int>(codeCount) + 4;
      static const int kOrder[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5,
                                     11, 4, 12, 3, 13, 2, 14, 1, 15};
      std::vector<int> codeLengths(19, 0);
      for (int i = 0; i < codeSymbols; ++i) {
        std::uint32_t bits = 0;
        if (!source.bits(3, bits)) {
          error = "zlib: truncated code lengths";
          return false;
        }
        codeLengths[static_cast<std::size_t>(kOrder[i])] = static_cast<int>(bits);
      }
      Huffman codeTable;
      if (!codeTable.build(codeLengths)) {
        error = "zlib: bad code length table";
        return false;
      }

      std::vector<int> lengths;
      lengths.reserve(static_cast<std::size_t>(literalSymbols + distanceSymbols));
      while (static_cast<int>(lengths.size()) < literalSymbols + distanceSymbols) {
        int symbol = 0;
        if (!codeTable.decode(source, symbol)) {
          error = "zlib: corrupted code lengths";
          return false;
        }
        if (symbol < 16) {
          lengths.push_back(symbol);
        } else if (symbol == 16) {
          if (lengths.empty()) {
            error = "zlib: repeat without previous length";
            return false;
          }
          std::uint32_t repeat = 0;
          if (!source.bits(2, repeat)) {
            error = "zlib: truncated repeat";
            return false;
          }
          const int previous = lengths.back();
          for (int i = 0; i < 3 + static_cast<int>(repeat); ++i) lengths.push_back(previous);
        } else if (symbol == 17) {
          std::uint32_t repeat = 0;
          if (!source.bits(3, repeat)) {
            error = "zlib: truncated zero repeat";
            return false;
          }
          for (int i = 0; i < 3 + static_cast<int>(repeat); ++i) lengths.push_back(0);
        } else {
          std::uint32_t repeat = 0;
          if (!source.bits(7, repeat)) {
            error = "zlib: truncated zero repeat";
            return false;
          }
          for (int i = 0; i < 11 + static_cast<int>(repeat); ++i) lengths.push_back(0);
        }
      }
      if (static_cast<int>(lengths.size()) > literalSymbols + distanceSymbols) {
        lengths.resize(static_cast<std::size_t>(literalSymbols + distanceSymbols));
      }

      std::vector<int> literalLengths(lengths.begin(),
                                      lengths.begin() + static_cast<std::ptrdiff_t>(literalSymbols));
      std::vector<int> distanceLengths(
          lengths.begin() + static_cast<std::ptrdiff_t>(literalSymbols), lengths.end());
      Huffman literals;
      if (!literals.build(literalLengths)) {
        error = "zlib: bad literal table";
        return false;
      }
      Huffman distances;
      // Блок может состоять только из литералов: тогда таблица расстояний
      // пустая, и подставляем один фиктивный код, чтобы декодер не падал.
      bool haveDistances = false;
      for (int length : distanceLengths) {
        if (length > 0) haveDistances = true;
      }
      if (!haveDistances) distanceLengths[0] = 1;
      if (!distances.build(distanceLengths)) {
        error = "zlib: bad distance table";
        return false;
      }
      if (!inflateBlock(source, literals, distances, out)) {
        error = "zlib: corrupted dynamic block";
        return false;
      }
    } else {
      error = "zlib: reserved block type";
      return false;
    }
  }
  return true;
}

}  // namespace pet
