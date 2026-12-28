#include <algorithm>
#include <cstring>

#include "codec_internal.hpp"

namespace pet {
namespace {

struct FrameInfo {
  int width = 0;
  int height = 0;
  int precision = 0;
  int components = 0;
};

}  // namespace

// JPEG Lossless (SOF3): предиктивное кодирование без DCT, разность кодируется
// Хаффманом. DICOM использует Process 14 (.57) и его вариант SV1 (.70).
bool decodeJpegLosslessFrame(const std::uint8_t* data, std::size_t size, int rows, int columns,
                             int bitsAllocated, int bitsStored, CodecImage& image,
                             std::size_t& consumed, std::string& error) {
  (void)bitsAllocated;
  consumed = size;
  if (size < 4 || data[0] != 0xFF || data[1] != 0xD8) {
    error = "JPEG: missing SOI";
    return false;
  }

  FrameInfo frame;
  codec::HuffmanTable dcTables[4];
  int predictor = 1;
  int pointTransform = 0;
  int restartInterval = 0;
  int scanTable = 0;

  std::size_t pos = 2;
  std::size_t entropyPos = 0;
  bool haveScan = false;
  while (pos + 4 <= size && !haveScan) {
    if (data[pos] != 0xFF) {
      error = "JPEG: marker expected";
      return false;
    }
    const std::uint8_t marker = data[pos + 1];
    pos += 2;
    if (marker == 0xD8 || marker == 0x01 || (marker >= 0xD0 && marker <= 0xD7)) continue;
    if (marker == 0xD9) break;
    if (pos + 2 > size) break;
    const std::uint16_t length = codec::readU16BE(data + pos);
    if (length < 2 || pos + length > size) {
      error = "JPEG: truncated segment";
      return false;
    }
    const std::uint8_t* segment = data + pos + 2;
    const std::size_t segmentLength = static_cast<std::size_t>(length) - 2;

    if (marker == 0xC3) {  // SOF3 — lossless frame header
      if (segmentLength < 6) {
        error = "JPEG: short SOF3";
        return false;
      }
      frame.precision = segment[0];
      frame.height = codec::readU16BE(segment + 1);
      frame.width = codec::readU16BE(segment + 3);
      frame.components = segment[5];
      if (frame.components != 1) {
        error = "JPEG lossless: only single-component images are supported";
        return false;
      }
    } else if (marker == 0xC4) {  // DHT
      std::size_t i = 0;
      while (i + 17 <= segmentLength) {
        const int tableClass = segment[i] >> 4;
        const int tableId = segment[i] & 0x0F;
        std::uint8_t counts[16];
        std::memcpy(counts, segment + i + 1, 16);
        int total = 0;
        for (int k = 0; k < 16; ++k) total += counts[k];
        if (i + 17 + static_cast<std::size_t>(total) > segmentLength) break;
        if (tableClass == 0 && tableId < 4) {
          dcTables[tableId].build(counts, segment + i + 17);
        }
        i += 17 + static_cast<std::size_t>(total);
      }
    } else if (marker == 0xDD) {  // DRI
      if (segmentLength >= 2) restartInterval = codec::readU16BE(segment);
    } else if (marker == 0xDA) {  // SOS
      if (segmentLength < 3) {
        error = "JPEG: short SOS";
        return false;
      }
      const int scanComponents = segment[0];
      if (scanComponents < 1 || segmentLength < static_cast<std::size_t>(1 + 2 * scanComponents + 3)) {
        error = "JPEG: bad SOS";
        return false;
      }
      // SOS: Ns, [Cs, Td/Ta]×Ns, Ss (предиктор), Se, Ah/Al (поворот битов).
      // Номер таблицы Хаффмана стоит в старшем полубайте Td первого компонента:
      // раньше всегда бралась таблица 0, и поток с Td=1 не декодировался.
      scanTable = (segment[2] >> 4) & 0x0F;
      predictor = segment[1 + 2 * scanComponents] & 0x0F;
      pointTransform = segment[3 + 2 * scanComponents] & 0x0F;
      if (predictor < 1 || predictor > 7) {
        error = "JPEG lossless: unsupported predictor " + std::to_string(predictor);
        return false;
      }
      entropyPos = pos + length;
      haveScan = true;
    }
    pos += length;
  }

  if (!haveScan || frame.width <= 0 || frame.height <= 0) {
    error = "JPEG lossless: no scan";
    return false;
  }
  if (rows > 0 && columns > 0 && (frame.width != columns || frame.height != rows)) {
    error = "JPEG lossless: frame size does not match the DICOM header";
    return false;
  }
  bool haveAnyTable = false;
  for (int i = 0; i < 4; ++i) haveAnyTable = haveAnyTable || !dcTables[i].empty();
  if (!haveAnyTable) {
    error = "JPEG lossless: no Huffman table";
    return false;
  }

  const int reduced = frame.precision - pointTransform;
  if (reduced < 2 || reduced > 16) {
    error = "JPEG lossless: unsupported precision";
    return false;
  }
  const std::int32_t mask = (reduced == 16) ? 0xFFFF : ((1 << reduced) - 1);
  const std::int32_t initial = static_cast<std::int32_t>(1u << (reduced - 1));

  std::vector<std::int32_t> previous(static_cast<std::size_t>(frame.width), 0);
  std::vector<std::int32_t> current(static_cast<std::size_t>(frame.width), 0);
  std::vector<std::int32_t> samples(static_cast<std::size_t>(frame.width) *
                                        static_cast<std::size_t>(frame.height),
                                    0);

  auto decodeWithTable = [&](const codec::HuffmanTable& table, std::string& why) -> bool {
    codec::JpegBitReader reader(data + entropyPos, size - entropyPos);
    std::fill(previous.begin(), previous.end(), 0);
    std::fill(current.begin(), current.end(), 0);
    std::int64_t sinceRestart = 0;
    for (int y = 0; y < frame.height; ++y) {
      for (int x = 0; x < frame.width; ++x) {
        std::int32_t prediction = 0;
        const std::int32_t a = x > 0 ? current[static_cast<std::size_t>(x - 1)] : 0;
        const std::int32_t b = y > 0 ? previous[static_cast<std::size_t>(x)] : 0;
        const std::int32_t c = (x > 0 && y > 0) ? previous[static_cast<std::size_t>(x - 1)] : 0;
        if (y == 0 && x == 0) {
          // T.81: первый сэмпл предсказывается от середины диапазона.
          prediction = initial;
        } else if (y == 0) {
          prediction = a;
        } else if (x == 0) {
          prediction = b;
        } else {
          switch (predictor) {
            case 1: prediction = a; break;
            case 2: prediction = b; break;
            case 3: prediction = c; break;
            case 4: prediction = a + b - c; break;
            case 5: prediction = a + ((b - c) >> 1); break;
            case 6: prediction = b + ((a - c) >> 1); break;
            case 7: prediction = (a + b) >> 1; break;
            default: prediction = a; break;
          }
        }

        int category = 0;
        if (!table.decode(reader, category)) {
          why = "JPEG lossless: corrupt entropy data";
          return false;
        }
        std::int32_t difference = 0;
        if (category > 0) {
          if (category > 16) {
            why = "JPEG lossless: bad difference category";
            return false;
          }
          if (category == 16) {
            // T.81 H.1.2.1 (и так же в libjpeg): SSSS=16 — особая разность
            // 32768, дополнительных бит за ней нет. Раньше читали 16 бит
            // значения, поток уезжал и декодер падал на «corrupt entropy
            // data» (Philips MR, 16-битный lossless с первым сэмплом 0).
            difference = 32768;
          } else {
            std::uint32_t bits = 0;
            if (!reader.getBits(category, bits)) {
              why = "JPEG lossless: truncated entropy data";
              return false;
            }
            if (bits < (1u << (category - 1))) {
              difference = static_cast<std::int32_t>(bits) - (1 << category) + 1;
            } else {
              difference = static_cast<std::int32_t>(bits);
            }
          }
        }
        const std::int32_t value = (prediction + difference) & mask;
        current[static_cast<std::size_t>(x)] = value;
        samples[static_cast<std::size_t>(y) * static_cast<std::size_t>(frame.width) + x] =
            value << pointTransform;

        ++sinceRestart;
        if (restartInterval > 0 && sinceRestart == restartInterval &&
            !(y == frame.height - 1 && x == frame.width - 1)) {
          if (!reader.skipRestart()) {
            why = "JPEG lossless: missing restart marker";
            return false;
          }
          sinceRestart = 0;
        }
      }
      std::swap(previous, current);
    }
    return true;
  };

  // Сначала таблица по номеру из SOS, затем (если поток с ней не сложился)
  // остальные объявленные таблицы: в природе встречаются файлы, где Td
  // не совпадает с тем, что реально лежит в DHT.
  std::vector<int> order;
  if (scanTable >= 0 && scanTable < 4 && !dcTables[scanTable].empty()) order.push_back(scanTable);
  for (int i = 0; i < 4; ++i) {
    if (i == scanTable || dcTables[i].empty()) continue;
    order.push_back(i);
  }
  std::string firstError;
  for (std::size_t i = 0; i < order.size(); ++i) {
    std::string why;
    if (decodeWithTable(dcTables[static_cast<std::size_t>(order[i])], why)) {
      image.width = frame.width;
      image.height = frame.height;
      image.bitsPerSample = frame.precision;
      image.samples = samples;
      return true;
    }
    if (i == 0) firstError = why;
  }
  error = firstError.empty() ? "JPEG lossless: corrupt entropy data" : firstError;
  return false;
}

}  // namespace pet
