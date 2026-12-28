#include <algorithm>
#include <cmath>
#include <cstring>

#include "codec_internal.hpp"

namespace pet {
namespace {

constexpr int kConstBits = 13;
constexpr int kPass1Bits = 2;

#define FIX_0_298631336 (2446)
#define FIX_0_390180644 (3196)
#define FIX_0_541196100 (4433)
#define FIX_0_765366865 (6270)
#define FIX_0_899976223 (7373)
#define FIX_1_175875602 (9633)
#define FIX_1_501321110 (12299)
#define FIX_1_847759065 (15137)
#define FIX_1_961570560 (16069)
#define FIX_2_053119869 (16819)
#define FIX_2_562915447 (20995)
#define FIX_3_072711026 (25172)

inline std::int32_t multiply(std::int32_t a, std::int32_t b) { return a * b; }

inline std::int32_t descale(std::int32_t value, int bits) {
  return (value + (1 << (bits - 1))) >> bits;
}

const int kZigZag[64] = {0,  1,  8,  16, 9,  2,  3,  10, 17, 24, 32, 25, 18, 11, 4,  5,
                         12, 19, 26, 33, 40, 48, 41, 34, 27, 20, 13, 6,  7,  14, 21, 28,
                         35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23, 30, 37, 44, 51,
                         58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63};

// Обратное ДКП по целочисленной схеме Loeffler/AAN в редакции libjpeg
// (jidctint.c). Блок уже умножен на квантователь и лежит в естественном
// порядке; результат пишется в плоскость компонента.
void inverseDct(const std::int32_t* input, std::uint16_t* output, int stride, int maxValue) {
  std::int32_t workspace[64];

  for (int column = 0; column < 8; ++column) {
    const std::int32_t* p = input + column;
    std::int32_t* w = workspace + column;

    std::int32_t z2 = p[8 * 2];
    std::int32_t z3 = p[8 * 6];
    std::int32_t z1 = multiply(z2 + z3, FIX_0_541196100);
    std::int32_t tmp2 = z1 - multiply(z3, FIX_1_847759065);
    std::int32_t tmp3 = z1 + multiply(z2, FIX_0_765366865);

    z2 = p[0];
    z3 = p[8 * 4];
    std::int32_t tmp0 = (z2 + z3) << kConstBits;
    std::int32_t tmp1 = (z2 - z3) << kConstBits;

    const std::int32_t tmp10 = tmp0 + tmp3;
    const std::int32_t tmp13 = tmp0 - tmp3;
    const std::int32_t tmp11 = tmp1 + tmp2;
    const std::int32_t tmp12 = tmp1 - tmp2;

    tmp0 = p[8 * 7];
    tmp1 = p[8 * 5];
    tmp2 = p[8 * 3];
    tmp3 = p[8 * 1];

    z1 = tmp0 + tmp3;
    z2 = tmp1 + tmp2;
    z3 = tmp0 + tmp2;
    std::int32_t z4 = tmp1 + tmp3;
    const std::int32_t z5 = multiply(z3 + z4, FIX_1_175875602);

    tmp0 = multiply(tmp0, FIX_0_298631336);
    tmp1 = multiply(tmp1, FIX_2_053119869);
    tmp2 = multiply(tmp2, FIX_3_072711026);
    tmp3 = multiply(tmp3, FIX_1_501321110);
    z1 = -multiply(z1, FIX_0_899976223);
    z2 = -multiply(z2, FIX_2_562915447);
    z3 = -multiply(z3, FIX_1_961570560);
    z4 = -multiply(z4, FIX_0_390180644);
    z3 += z5;
    z4 += z5;

    tmp0 += z1 + z3;
    tmp1 += z2 + z4;
    tmp2 += z2 + z3;
    tmp3 += z1 + z4;

    const int shift = kConstBits - kPass1Bits;
    w[0] = descale(tmp10 + tmp3, shift);
    w[8 * 7] = descale(tmp10 - tmp3, shift);
    w[8 * 1] = descale(tmp11 + tmp2, shift);
    w[8 * 6] = descale(tmp11 - tmp2, shift);
    w[8 * 2] = descale(tmp12 + tmp1, shift);
    w[8 * 5] = descale(tmp12 - tmp1, shift);
    w[8 * 3] = descale(tmp13 + tmp0, shift);
    w[8 * 4] = descale(tmp13 - tmp0, shift);
  }

  const int center = 1 << (maxValue <= 255 ? 7 : (maxValue <= 4095 ? 11 : 15));
  for (int row = 0; row < 8; ++row) {
    const std::int32_t* w = workspace + row * 8;
    std::uint16_t* out = output + row * stride;

    std::int32_t z2 = w[2];
    std::int32_t z3 = w[6];
    std::int32_t z1 = multiply(z2 + z3, FIX_0_541196100);
    std::int32_t tmp2 = z1 - multiply(z3, FIX_1_847759065);
    std::int32_t tmp3 = z1 + multiply(z2, FIX_0_765366865);

    std::int32_t tmp0 = (w[0] + w[4]) << kConstBits;
    std::int32_t tmp1 = (w[0] - w[4]) << kConstBits;

    const std::int32_t tmp10 = tmp0 + tmp3;
    const std::int32_t tmp13 = tmp0 - tmp3;
    const std::int32_t tmp11 = tmp1 + tmp2;
    const std::int32_t tmp12 = tmp1 - tmp2;

    tmp0 = w[7];
    tmp1 = w[5];
    tmp2 = w[3];
    tmp3 = w[1];

    z1 = tmp0 + tmp3;
    z2 = tmp1 + tmp2;
    z3 = tmp0 + tmp2;
    std::int32_t z4 = tmp1 + tmp3;
    const std::int32_t z5 = multiply(z3 + z4, FIX_1_175875602);

    tmp0 = multiply(tmp0, FIX_0_298631336);
    tmp1 = multiply(tmp1, FIX_2_053119869);
    tmp2 = multiply(tmp2, FIX_3_072711026);
    tmp3 = multiply(tmp3, FIX_1_501321110);
    z1 = -multiply(z1, FIX_0_899976223);
    z2 = -multiply(z2, FIX_2_562915447);
    z3 = -multiply(z3, FIX_1_961570560);
    z4 = -multiply(z4, FIX_0_390180644);
    z3 += z5;
    z4 += z5;

    tmp0 += z1 + z3;
    tmp1 += z2 + z4;
    tmp2 += z2 + z3;
    tmp3 += z1 + z4;

    const int shift = kConstBits + kPass1Bits + 3;
    // Индексы идут парами через середину: 0/7, 1/6, 2/5, 3/4. Писать их
    // подряд 0..7 нельзя — половина отсчётов встала бы не на место.
    const std::int32_t values[8] = {
        descale(tmp10 + tmp3, shift) + center, descale(tmp11 + tmp2, shift) + center,
        descale(tmp12 + tmp1, shift) + center, descale(tmp13 + tmp0, shift) + center,
        descale(tmp13 - tmp0, shift) + center, descale(tmp12 - tmp1, shift) + center,
        descale(tmp11 - tmp2, shift) + center, descale(tmp10 - tmp3, shift) + center};
    for (int i = 0; i < 8; ++i) {
      int value = values[i];
      value = value < 0 ? 0 : (value > maxValue ? maxValue : value);
      out[i] = static_cast<std::uint16_t>(value);
    }
  }
}
#undef FIX_0_298631336
#undef FIX_0_390180644
#undef FIX_0_541196100
#undef FIX_0_765366865
#undef FIX_0_899976223
#undef FIX_1_175875602
#undef FIX_1_501321110
#undef FIX_1_847759065
#undef FIX_1_961570560
#undef FIX_2_053119869
#undef FIX_2_562915447
#undef FIX_3_072711026

struct QuantTable {
  bool present = false;
  int precision = 0;
  std::int32_t values[64] = {0};
};

struct Component {
  int id = 0;
  int h = 1;
  int v = 1;
  int quantIndex = 0;
  int dcIndex = 0;
  int acIndex = 0;
  int width = 0;
  int height = 0;
  int blocksWide = 0;
  int blocksHigh = 0;
  std::vector<std::uint16_t> plane;
  std::int32_t dcPrediction = 0;
};

struct Frame {
  int width = 0;
  int height = 0;
  int precision = 8;
  int maxH = 1;
  int maxV = 1;
  int mcusWide = 0;
  int mcusHigh = 0;
  std::vector<Component> components;
};

int clampToPrecision(int value, int precision) {
  const int maxValue = (1 << precision) - 1;
  return value < 0 ? 0 : (value > maxValue ? maxValue : value);
}

bool decodeHuffmanBlock(codec::JpegBitReader& reader, const codec::HuffmanTable& dcTable,
                        const codec::HuffmanTable& acTable, Component& component,
                        const QuantTable& quant, Frame& frame, int blockX, int blockY) {
  std::int32_t block[64] = {0};

  int symbol = 0;
  if (!dcTable.decode(reader, symbol)) return false;
  if (symbol > 16) return false;
  std::uint32_t bits = 0;
  if (symbol > 0 && !reader.getBits(symbol, bits)) return false;
  // Отрицательные разности хранятся как дополнение до (1 << symbol) - 1.
  std::int32_t difference = static_cast<std::int32_t>(bits);
  if (symbol > 0 && bits < (1u << (symbol - 1))) {
    difference -= (1 << symbol) - 1;
  }
  component.dcPrediction += difference;
  block[0] = component.dcPrediction * quant.values[0];

  int k = 1;
  while (k < 64) {
    int runSize = 0;
    if (!acTable.decode(reader, runSize)) return false;
    const int run = runSize >> 4;
    const int size = runSize & 0x0F;
    if (size == 0) {
      if (run == 15) {
        k += 16;
        continue;
      }
      break;  // EOB
    }
    k += run;
    if (k > 63) return false;
    std::uint32_t value = 0;
    if (!reader.getBits(size, value)) return false;
    std::int32_t coefficient = static_cast<std::int32_t>(value);
    if (value < (1u << (size - 1))) coefficient -= (1 << size) - 1;
    block[kZigZag[k]] = coefficient * quant.values[k];
    ++k;
  }

  const int maxValue = (1 << frame.precision) - 1;
  // Блок за пределами плоскости — это выравнивание последнего MCU: коэффициенты
  // декодируются (они часть потока), но писать их некуда.
  if (blockX >= component.blocksWide || blockY >= component.blocksHigh) return true;
  const int stride = component.blocksWide * 8;
  const int offsetX = blockX * 8;
  const int offsetY = blockY * 8;
  inverseDct(block, component.plane.data() + static_cast<std::size_t>(offsetY) * stride + offsetX,
             stride, maxValue);
  return true;
}

}  // namespace

// JPEG Baseline и Extended Sequential (SOF0/SOF1, Huffman): ДКП + квантование,
// 8 и 12 бит на отсчёт. Прогрессивный JPEG (SOF2) сюда не входит.
bool decodeJpegBaselineFrame(const std::uint8_t* data, std::size_t size, int bitsAllocated,
                             CodecImage& image, std::size_t& consumed, std::string& error) {
  (void)bitsAllocated;
  consumed = size;
  if (size < 4 || data[0] != 0xFF || data[1] != 0xD8) {
    error = "JPEG: missing SOI";
    return false;
  }

  // Прогрессивный JPEG помечен маркером SOF2 и декодируется отдельным
  // проходом: там несколько сканов накапливают одни и те же коэффициенты.
  for (std::size_t scan = 2; scan + 1 < size; ++scan) {
    if (data[scan] != 0xFF || data[scan + 1] != 0xC2) continue;
    return decodeJpegProgressiveFrame(data, size, image, consumed, error);
  }

  QuantTable quantTables[4];
  codec::HuffmanTable dcTables[4];
  codec::HuffmanTable acTables[4];
  Frame frame;
  int restartInterval = 0;
  int adobeTransform = -1;
  bool jfif = false;
  bool sawFrame = false;

  std::size_t pos = 2;
  while (pos + 4 <= size) {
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
    pos += length;

    if (marker == 0xDB) {  // DQT
      std::size_t i = 0;
      while (i < segmentLength) {
        const int precision = segment[i] >> 4;
        const int index = segment[i] & 0x0F;
        ++i;
        if (index > 3) break;
        const std::size_t bytes = precision == 0 ? 64 : 128;
        if (i + bytes > segmentLength) break;
        for (int k = 0; k < 64; ++k) {
          quantTables[index].values[k] =
              precision == 0 ? segment[i + static_cast<std::size_t>(k)]
                             : codec::readU16BE(segment + i + static_cast<std::size_t>(k) * 2);
          if (quantTables[index].values[k] == 0) quantTables[index].values[k] = 1;
        }
        quantTables[index].precision = precision;
        quantTables[index].present = true;
        i += bytes;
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
        if (tableId < 4) {
          if (tableClass == 0) {
            dcTables[tableId].build(counts, segment + i + 17);
          } else {
            acTables[tableId].build(counts, segment + i + 17);
          }
        }
        i += 17 + static_cast<std::size_t>(total);
      }
    } else if (marker == 0xC0 || marker == 0xC1) {  // SOF0/SOF1
      if (segmentLength < 6) {
        error = "JPEG: short SOF";
        return false;
      }
      frame.precision = segment[0];
      frame.height = codec::readU16BE(segment + 1);
      frame.width = codec::readU16BE(segment + 3);
      const int components = segment[5];
      if (frame.width <= 0 || frame.height <= 0 || components <= 0 || components > 4) {
        error = "JPEG: bad frame size";
        return false;
      }
      if (segmentLength < 6 + static_cast<std::size_t>(components) * 3) {
        error = "JPEG: truncated SOF";
        return false;
      }
      frame.components.clear();
      frame.maxH = 1;
      frame.maxV = 1;
      for (int i = 0; i < components; ++i) {
        Component component;
        component.id = segment[6 + i * 3];
        component.h = segment[7 + i * 3] >> 4;
        component.v = segment[7 + i * 3] & 0x0F;
        component.quantIndex = segment[8 + i * 3];
        if (component.h < 1) component.h = 1;
        if (component.v < 1) component.v = 1;
        if (component.h > 4) component.h = 4;
        if (component.v > 4) component.v = 4;
        frame.maxH = std::max(frame.maxH, component.h);
        frame.maxV = std::max(frame.maxV, component.v);
        frame.components.push_back(component);
      }
      frame.mcusWide = (frame.width + frame.maxH * 8 - 1) / (frame.maxH * 8);
      frame.mcusHigh = (frame.height + frame.maxV * 8 - 1) / (frame.maxV * 8);
      for (Component& component : frame.components) {
        component.width = (frame.width * component.h + frame.maxH - 1) / frame.maxH;
        component.height = (frame.height * component.v + frame.maxV - 1) / frame.maxV;
        // Плоскость выравнивается по целым блокам: ДКП всегда пишет 8x8.
        component.blocksWide = (component.width + 7) / 8;
        component.blocksHigh = (component.height + 7) / 8;
        component.plane.assign(
            static_cast<std::size_t>(component.blocksWide * 8) * component.blocksHigh * 8, 0);
      }
      sawFrame = true;
    } else if (marker == 0xC2) {
      error = "progressive JPEG is not supported";
      return false;
    } else if (marker == 0xC3) {
      error = "JPEG lossless arrived at the baseline decoder";
      return false;
    } else if (marker == 0xDD) {  // DRI
      if (segmentLength >= 2) restartInterval = codec::readU16BE(segment);
    } else if (marker == 0xE0 && segmentLength >= 5 && std::memcmp(segment, "JFIF", 4) == 0) {
      jfif = true;
    } else if (marker == 0xEE && segmentLength >= 12 && std::memcmp(segment, "Adobe", 5) == 0) {
      adobeTransform = segment[11];
    } else if (marker == 0xDA) {  // SOS
      if (!sawFrame) {
        error = "JPEG: scan before frame header";
        return false;
      }
      if (segmentLength < 1) {
        error = "JPEG: short SOS";
        return false;
      }
      const int scanComponents = segment[0];
      if (scanComponents < 1 || scanComponents > 4) {
        error = "JPEG: bad scan component count";
        return false;
      }
      if (segmentLength < 1 + static_cast<std::size_t>(scanComponents) * 2 + 3) {
        error = "JPEG: truncated SOS";
        return false;
      }
      std::vector<int> scanIndex(static_cast<std::size_t>(scanComponents));
      for (int i = 0; i < scanComponents; ++i) {
        const int id = segment[1 + i * 2];
        const int tables = segment[2 + i * 2];
        int found = -1;
        for (std::size_t c = 0; c < frame.components.size(); ++c) {
          if (frame.components[c].id == id) {
            found = static_cast<int>(c);
            break;
          }
        }
        if (found < 0) {
          error = "JPEG: scan references an unknown component";
          return false;
        }
        scanIndex[static_cast<std::size_t>(i)] = found;
        frame.components[static_cast<std::size_t>(found)].dcIndex = tables >> 4;
        frame.components[static_cast<std::size_t>(found)].acIndex = tables & 0x0F;
      }

      codec::JpegBitReader reader(data + pos, size - pos);
      for (Component& component : frame.components) component.dcPrediction = 0;

      bool ok = true;
      if (scanComponents == 1) {
        Component& component = frame.components[static_cast<std::size_t>(scanIndex[0])];
        const QuantTable& quant = quantTables[component.quantIndex];
        const codec::HuffmanTable& dc = dcTables[component.dcIndex];
        const codec::HuffmanTable& ac = acTables[component.acIndex];
        int blocks = 0;
        for (int by = 0; by < component.blocksHigh && ok; ++by) {
          for (int bx = 0; bx < component.blocksWide && ok; ++bx) {
            ok = decodeHuffmanBlock(reader, dc, ac, component, quant, frame, bx, by);
            if (restartInterval > 0 && ++blocks % restartInterval == 0 && ok) {
              if (!reader.skipRestart()) {
                ok = false;
                break;
              }
              component.dcPrediction = 0;
            }
          }
        }
      } else {
        int mcus = 0;
        for (int my = 0; my < frame.mcusHigh && ok; ++my) {
          for (int mx = 0; mx < frame.mcusWide && ok; ++mx) {
            for (int i = 0; i < scanComponents && ok; ++i) {
              Component& component = frame.components[static_cast<std::size_t>(scanIndex[i])];
              const QuantTable& quant = quantTables[component.quantIndex];
              const codec::HuffmanTable& dc = dcTables[component.dcIndex];
              const codec::HuffmanTable& ac = acTables[component.acIndex];
              for (int vy = 0; vy < component.v && ok; ++vy) {
                for (int vx = 0; vx < component.h && ok; ++vx) {
                  ok = decodeHuffmanBlock(reader, dc, ac, component, quant, frame,
                                          mx * component.h + vx, my * component.v + vy);
                }
              }
            }
            if (restartInterval > 0 && ++mcus % restartInterval == 0 && ok) {
              if (!reader.skipRestart()) {
                ok = false;
                break;
              }
              for (Component& component : frame.components) component.dcPrediction = 0;
            }
          }
        }
      }
      if (!ok) {
        error = "JPEG: corrupted entropy data";
        return false;
      }
      // Энтропийный сегмент закончился: продолжаем разбор со следующего маркера.
      pos += reader.position();
      // Пропускаем остаток байтов до маркера (там может быть заполнение).
      while (pos + 1 < size && !(data[pos] == 0xFF && data[pos + 1] != 0x00 &&
                                 !(data[pos + 1] >= 0xD0 && data[pos + 1] <= 0xD7))) {
        ++pos;
      }
    }
  }

  if (!sawFrame) {
    error = "JPEG: no frame header";
    return false;
  }
  if (frame.components.empty()) {
    error = "JPEG: no components";
    return false;
  }

  const int components = static_cast<int>(frame.components.size());
  image.width = frame.width;
  image.height = frame.height;
  image.bitsPerSample = frame.precision;

  // Цвет: три компонента после декодирования приводим к RGB. YCbCr — если
  // стоит JFIF/Adobe transform=1, либо если файл не помечен как RGB.
  bool ycbcr = false;
  if (components == 3) {
    if (adobeTransform == 0) {
      ycbcr = false;
    } else if (adobeTransform == 1) {
      ycbcr = true;
    } else if (jfif) {
      ycbcr = true;
    } else {
      const int id0 = frame.components[0].id;
      const int id1 = frame.components[1].id;
      const int id2 = frame.components[2].id;
      const bool isRgbIds = (id0 == 'R' && id1 == 'G' && id2 == 'B');
      ycbcr = !isRgbIds;
    }
  }

  image.components = components == 3 ? 3 : 1;
  const std::size_t pixelCount =
      static_cast<std::size_t>(frame.width) * static_cast<std::size_t>(frame.height);
  image.samples.assign(pixelCount * static_cast<std::size_t>(image.components), 0);

  if (components == 1) {
    const Component& component = frame.components[0];
    const int stride = component.blocksWide * 8;
    for (int y = 0; y < frame.height; ++y) {
      const std::uint16_t* row = component.plane.data() + static_cast<std::size_t>(y) * stride;
      for (int x = 0; x < frame.width; ++x) {
        image.samples[static_cast<std::size_t>(y) * frame.width + x] = row[x];
      }
    }
    return true;
  }

  const Component* planes[3] = {&frame.components[0], &frame.components[1], &frame.components[2]};
  int strides[3] = {0, 0, 0};
  for (int c = 0; c < 3; ++c) strides[c] = planes[c]->blocksWide * 8;

  for (int y = 0; y < frame.height; ++y) {
    for (int x = 0; x < frame.width; ++x) {
      int values[3] = {0, 0, 0};
      for (int c = 0; c < 3; ++c) {
        const Component& component = *planes[c];
        // Апсемплинг хрома-каналов: повтор ближайшего отсчёта.
        const int sx = std::min(component.width - 1, x * component.h / frame.maxH);
        const int sy = std::min(component.height - 1, y * component.v / frame.maxV);
        values[c] = component.plane[static_cast<std::size_t>(sy) * strides[c] + sx];
      }
      int red = values[0];
      int green = values[0];
      int blue = values[0];
      if (ycbcr) {
        const int luma = values[0] << 16;
        const int cb = values[1] - (1 << (frame.precision - 1));
        const int cr = values[2] - (1 << (frame.precision - 1));
        red = (luma + 91881 * cr) >> 16;
        green = (luma - 22554 * cb - 46802 * cr) >> 16;
        blue = (luma + 116130 * cb) >> 16;
      } else {
        red = values[0];
        green = values[1];
        blue = values[2];
      }
      const std::size_t index =
          (static_cast<std::size_t>(y) * frame.width + x) * 3;
      image.samples[index] = clampToPrecision(red, frame.precision);
      image.samples[index + 1] = clampToPrecision(green, frame.precision);
      image.samples[index + 2] = clampToPrecision(blue, frame.precision);
    }
  }
  return true;
}

int jpegZigZagAt(int position) {
  if (position < 0 || position >= 64) return 0;
  return kZigZag[position];
}

void jpegInverseDct(const std::int32_t* input, std::uint16_t* output, int stride, int maxValue) {
  inverseDct(input, output, stride, maxValue);
}

}  // namespace pet
