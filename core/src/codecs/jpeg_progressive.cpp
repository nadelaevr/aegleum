// Прогрессивный JPEG (SOF2): одна и та же картинка передаётся несколькими
// сканами — сначала грубая версия, потом уточнения. Поэтому коэффициенты
// приходится держать в памяти до последнего скана и только потом делать ДКП.
//
// Реализованы все четыре вида скана по T.81, Annex G: DC первый и уточняющий,
// AC первый и уточняющий (спектральный отбор Ss..Se и последовательное
// приближение Ah/Al). Опорный алгоритм — jdphuff.c из libjpeg.

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <vector>

#include "codec_internal.hpp"

namespace pet {
namespace {

// Естественный порядок -> зигзаг: по нему квантователь сопоставляется
// коэффициенту.
struct ZigZagBackwards {
  int map[64];
  ZigZagBackwards() {
    for (int i = 0; i < 64; ++i) map[i] = 0;
    for (int i = 0; i < 64; ++i) map[jpegZigZagAt(i)] = i;
  }
};

const ZigZagBackwards kZigZagBackwards;

int extend(std::int32_t value, int bits) {
  if (bits == 0) return 0;
  if (value < (1 << (bits - 1))) return value - (1 << bits) + 1;
  return value;
}

struct QuantTable {
  int values[64] = {1};
  bool present = false;
};

struct Component {
  int id = 0;
  int h = 1;
  int v = 1;
  int quantIndex = 0;
  int blocksWide = 0;
  int blocksHigh = 0;
  int width = 0;
  int height = 0;
  std::vector<std::int16_t> coefficients;  // естественный порядок, 64 на блок
  std::vector<std::uint16_t> plane;
  int dcPrediction = 0;
};

struct Frame {
  int precision = 8;
  int width = 0;
  int height = 0;
  int maxH = 1;
  int maxV = 1;
  int components = 0;
  Component list[4];
};

std::int16_t* blockAt(Component& component, int blockX, int blockY) {
  const std::size_t index =
      (static_cast<std::size_t>(blockY) * static_cast<std::size_t>(component.blocksWide) +
       static_cast<std::size_t>(blockX)) *
      64;
  return component.coefficients.data() + index;
}

}  // namespace

bool decodeJpegProgressiveFrame(const std::uint8_t* data, std::size_t size, CodecImage& image,
                                std::size_t& consumed, std::string& error) {
  consumed = size;
  if (size < 4 || data[0] != 0xFF || data[1] != 0xD8) {
    error = "JPEG: missing SOI";
    return false;
  }

  QuantTable quantTables[4];
  codec::HuffmanTable dcTables[4];
  codec::HuffmanTable acTables[4];
  Frame frame;
  int restartInterval = 0;
  int adobeTransform = -1;
  bool sawFrame = false;
  bool sawScan = false;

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
        if (index >= 4) {
          error = "JPEG: bad quant table index";
          return false;
        }
        const int words = precision == 0 ? 1 : 2;
        if (i + static_cast<std::size_t>(words) * 64 > segmentLength) {
          error = "JPEG: short quant table";
          return false;
        }
        for (int k = 0; k < 64; ++k) {
          const int value = words == 1 ? segment[i + static_cast<std::size_t>(k)]
                                       : codec::readU16BE(segment + i + static_cast<std::size_t>(k) * 2);
          quantTables[index].values[k] = value == 0 ? 1 : value;
        }
        quantTables[index].present = true;
        i += static_cast<std::size_t>(words) * 64;
      }
    } else if (marker == 0xC4) {  // DHT
      std::size_t i = 0;
      while (i < segmentLength) {
        const int tableClass = segment[i] >> 4;
        const int index = segment[i] & 0x0F;
        ++i;
        if (index >= 4 || i + 16 > segmentLength) {
          error = "JPEG: bad huffman table";
          return false;
        }
        const std::uint8_t* counts = segment + i;
        int total = 0;
        for (int k = 0; k < 16; ++k) total += counts[k];
        i += 16;
        if (i + static_cast<std::size_t>(total) > segmentLength) {
          error = "JPEG: short huffman table";
          return false;
        }
        if (tableClass == 0) {
          dcTables[index].build(counts, segment + i);
        } else {
          acTables[index].build(counts, segment + i);
        }
        i += static_cast<std::size_t>(total);
      }
    } else if (marker == 0xC2) {  // SOF2
      if (segmentLength < 6) {
        error = "JPEG: short SOF";
        return false;
      }
      frame.precision = segment[0];
      frame.height = codec::readU16BE(segment + 1);
      frame.width = codec::readU16BE(segment + 3);
      frame.components = segment[5];
      if (frame.components < 1 || frame.components > 4) {
        error = "JPEG: bad component count";
        return false;
      }
      if (segmentLength < 6 + static_cast<std::size_t>(frame.components) * 3) {
        error = "JPEG: truncated SOF";
        return false;
      }
      for (int i = 0; i < frame.components; ++i) {
        Component& component = frame.list[i];
        component.id = segment[6 + i * 3];
        component.h = segment[7 + i * 3] >> 4;
        component.v = segment[7 + i * 3] & 0x0F;
        component.quantIndex = segment[8 + i * 3];
        if (component.h < 1) component.h = 1;
        if (component.v < 1) component.v = 1;
        frame.maxH = std::max(frame.maxH, component.h);
        frame.maxV = std::max(frame.maxV, component.v);
      }
      for (int i = 0; i < frame.components; ++i) {
        Component& component = frame.list[i];
        component.blocksWide = (frame.width * component.h + frame.maxH * 8 - 1) / (frame.maxH * 8);
        component.blocksHigh = (frame.height * component.v + frame.maxV * 8 - 1) / (frame.maxV * 8);
        component.width = component.blocksWide * 8;
        component.height = component.blocksHigh * 8;
        component.coefficients.assign(
            static_cast<std::size_t>(component.blocksWide) * component.blocksHigh * 64, 0);
      }
      sawFrame = true;
    } else if (marker == 0xDD) {  // DRI
      if (segmentLength >= 2) restartInterval = codec::readU16BE(segment);
    } else if (marker == 0xEE) {  // APP14: Adobe
      if (segmentLength >= 12 && std::memcmp(segment, "Adobe", 5) == 0) {
        adobeTransform = segment[11];
      }
    } else if (marker == 0xDA) {  // SOS
      if (!sawFrame) {
        error = "JPEG: scan before frame header";
        return false;
      }
      const int scanComponents = segment[0];
      if (scanComponents < 1 || scanComponents > 4) {
        error = "JPEG: bad scan component count";
        return false;
      }
      if (segmentLength < 1 + static_cast<std::size_t>(scanComponents) * 2 + 3) {
        error = "JPEG: short SOS";
        return false;
      }
      int scanIndex[4] = {0, 0, 0, 0};
      int dcSelector[4] = {0, 0, 0, 0};
      int acSelector[4] = {0, 0, 0, 0};
      for (int i = 0; i < scanComponents; ++i) {
        const int id = segment[1 + i * 2];
        int found = -1;
        for (int c = 0; c < frame.components; ++c) {
          if (frame.list[c].id == id) found = c;
        }
        if (found < 0) {
          error = "JPEG: scan references an unknown component";
          return false;
        }
        scanIndex[i] = found;
        dcSelector[i] = segment[2 + i * 2] >> 4;
        acSelector[i] = segment[2 + i * 2] & 0x0F;
      }
      const std::size_t tail = 1 + static_cast<std::size_t>(scanComponents) * 2;
      const int spectralStart = segment[tail];
      const int spectralEnd = segment[tail + 1];
      const int approximation = segment[tail + 2];
      const int successiveHigh = approximation >> 4;
      const int successiveLow = approximation & 0x0F;

      codec::JpegBitReader reader(data + pos, size - pos);
      // Состояние скана.
      int eobRun = 0;
      auto receive = [&](int bits, std::int32_t& value) -> bool {
        if (bits == 0) {
          value = 0;
          return true;
        }
        std::uint32_t raw = 0;
        if (!reader.getBits(bits, raw)) return false;
        value = static_cast<std::int32_t>(raw);
        return true;
      };

      // Один блок: DC и AC, первый проход или уточнение.
      auto decodeBlock = [&](Component& component, int blockX, int blockY, int dcTable,
                             int acTable) -> bool {
        std::int16_t* block = blockAt(component, blockX, blockY);
        const int lowBit = 1 << successiveLow;
        if (spectralStart == 0) {
          // DC-скан.
          if (successiveHigh == 0) {
            int symbol = 0;
            if (!dcTables[dcTable].decode(reader, symbol)) {
              error = "JPEG: bad DC code";
              return false;
            }
            std::int32_t diff = 0;
            if (!receive(symbol, diff)) {
              error = "JPEG: truncated DC";
              return false;
            }
            component.dcPrediction += extend(diff, symbol);
            block[0] = static_cast<std::int16_t>(component.dcPrediction * lowBit);
          } else {
            int bit = 0;
            if (!reader.getBit(bit)) {
              error = "JPEG: truncated DC refinement";
              return false;
            }
            if (bit && (block[0] & lowBit) == 0) {
              block[0] = static_cast<std::int16_t>(block[0] + (block[0] >= 0 ? lowBit : -lowBit));
            }
          }
          return true;
        }

        // AC-скан.
        if (successiveHigh == 0) {
          if (eobRun > 0) {
            --eobRun;
            return true;
          }
          for (int k = spectralStart; k <= spectralEnd; ++k) {
            int symbol = 0;
            if (!acTables[acTable].decode(reader, symbol)) {
              error = "JPEG: bad AC code";
              return false;
            }
            const int run = symbol >> 4;
            const int bits = symbol & 0x0F;
            if (bits == 0) {
              if (run != 15) {
                std::int32_t extra = 0;
                if (!receive(run, extra)) {
                  error = "JPEG: truncated EOB run";
                  return false;
                }
                // EOBn: n блоков после текущего — нулевые. Счётчик
                // уменьшается в начале следующего блока, поэтому «минус
                // один» здесь сдвигал бы весь поток на блок.
                eobRun = (1 << run) + static_cast<int>(extra) - 1;
                break;
              }
              k += 15;
              continue;
            }
            k += run;
            if (k > spectralEnd) {
              error = "JPEG: AC run out of range";
              return false;
            }
            std::int32_t value = 0;
            if (!receive(bits, value)) {
              error = "JPEG: truncated AC value";
              return false;
            }
            block[jpegZigZagAt(k)] =
                static_cast<std::int16_t>(extend(value, bits) * lowBit);
          }
          return true;
        }

        // Уточнение AC: к уже ненулевым коэффициентам добавляется бит.
        // Счётчик k общий для прохода по коэффициентам и для EOB-прохода:
        // в EOB-проходе читаются биты только у тех коэффициентов, которые
        // ещё не были пройдены. Если начинать его заново с Ss, биты
        // читаются дважды и поток разъезжается — именно на этом ломался
        // второй проход уточнения.
        int k = spectralStart;
        if (eobRun == 0) {
          while (k <= spectralEnd) {
            int symbol = 0;
            if (!acTables[acTable].decode(reader, symbol)) {
              error = "JPEG: bad AC refinement code";
              return false;
            }
            int run = symbol >> 4;
            int bits = symbol & 0x0F;
            int newValue = 0;
            if (bits != 0) {
              if (bits != 1) {
                error = "JPEG: bad AC refinement size";
                return false;
              }
              int bit = 0;
              if (!reader.getBit(bit)) {
                error = "JPEG: truncated AC refinement";
                return false;
              }
              newValue = bit ? lowBit : -lowBit;
            } else if (run != 15) {
              std::int32_t extra = 0;
              if (!receive(run, extra)) {
                error = "JPEG: truncated refinement EOB";
                return false;
              }
              eobRun = (1 << run) + static_cast<int>(extra);
              break;
            }
            // Проходим по коэффициентам: ненулевым добавляем бит коррекции,
            // нулевые считаем, пока не дойдём до целевого.
            while (k <= spectralEnd) {
              std::int16_t* coefficient = block + jpegZigZagAt(k);
              if (*coefficient != 0) {
                int bit = 0;
                if (!reader.getBit(bit)) {
                  error = "JPEG: truncated correction bit";
                  return false;
                }
                if (bit && (*coefficient & lowBit) == 0) {
                  *coefficient = static_cast<std::int16_t>(
                      *coefficient + (*coefficient >= 0 ? lowBit : -lowBit));
                }
              } else {
                if (--run < 0) break;
              }
              ++k;
            }
            if (newValue != 0) {
              if (k > spectralEnd) break;
              block[jpegZigZagAt(k)] = static_cast<std::int16_t>(newValue);
            }
            ++k;
          }
        }
        if (eobRun > 0) {
          for (; k <= spectralEnd; ++k) {
            std::int16_t* coefficient = block + jpegZigZagAt(k);
            if (*coefficient == 0) continue;
            int bit = 0;
            if (!reader.getBit(bit)) {
              error = "JPEG: truncated EOB correction";
              return false;
            }
            if (bit && (*coefficient & lowBit) == 0) {
              *coefficient = static_cast<std::int16_t>(
                  *coefficient + (*coefficient >= 0 ? lowBit : -lowBit));
            }
          }
          --eobRun;
        }
        return true;
      };
      int mcusH = 0;
      int mcusV = 0;
      if (scanComponents == 1) {
        Component& component = frame.list[scanIndex[0]];
        mcusH = component.blocksWide;
        mcusV = component.blocksHigh;
      } else {
        mcusH = (frame.width + frame.maxH * 8 - 1) / (frame.maxH * 8);
        mcusV = (frame.height + frame.maxV * 8 - 1) / (frame.maxV * 8);
      }

      int mcu = 0;
      for (int my = 0; my < mcusV; ++my) {
        for (int mx = 0; mx < mcusH; ++mx, ++mcu) {
          if (restartInterval > 0 && mcu > 0 && mcu % restartInterval == 0) {
            for (int i = 0; i < scanComponents; ++i) {
              frame.list[scanIndex[i]].dcPrediction = 0;
            }
            eobRun = 0;
            if (!reader.skipRestart()) {
              error = "JPEG: restart marker expected";
              return false;
            }
          }
          if (scanComponents == 1) {
            Component& component = frame.list[scanIndex[0]];
            if (!decodeBlock(component, mx, my, dcSelector[0], acSelector[0])) return false;
            continue;
          }
          bool ok = true;
          for (int i = 0; i < scanComponents && ok; ++i) {
            Component& component = frame.list[scanIndex[i]];
            for (int v = 0; v < component.v && ok; ++v) {
              for (int h = 0; h < component.h && ok; ++h) {
                const int blockX = mx * component.h + h;
                const int blockY = my * component.v + v;
                ok = decodeBlock(component, blockX, blockY, dcSelector[i], acSelector[i]);
              }
            }
          }
          if (!ok) return false;
        }
      }

      // Дальше идёт маркер: битовый поток на нём останавливается.
      pos += reader.position();
      sawScan = true;
    }
  }

  if (!sawFrame || !sawScan) {
    error = "JPEG: no progressive frame";
    return false;
  }

  const int maxValue = (1 << frame.precision) - 1;
  const bool ycbcr = frame.components == 3 && adobeTransform != 0;

  // Квантование и обратное ДКП: до этого коэффициенты копились как есть.
  for (int c = 0; c < frame.components; ++c) {
    Component& component = frame.list[c];
    const QuantTable& quant = quantTables[component.quantIndex];
    component.plane.assign(
        static_cast<std::size_t>(component.blocksWide) * 8 * component.blocksHigh * 8, 0);
    const int stride = component.blocksWide * 8;
    for (int by = 0; by < component.blocksHigh; ++by) {
      for (int bx = 0; bx < component.blocksWide; ++bx) {
        const std::int16_t* source = blockAt(component, bx, by);
        std::int32_t block[64];
        for (int i = 0; i < 64; ++i) {
          block[i] = static_cast<std::int32_t>(source[i]) * quant.values[kZigZagBackwards.map[i]];
        }
        jpegInverseDct(block, component.plane.data() + static_cast<std::size_t>(by) * 8 * stride +
                                    static_cast<std::size_t>(bx) * 8,
                       stride, maxValue);
      }
    }
  }

  image.width = frame.width;
  image.height = frame.height;
  image.bitsPerSample = frame.precision;
  image.components = frame.components == 3 ? 3 : 1;
  const std::size_t pixelCount =
      static_cast<std::size_t>(frame.width) * static_cast<std::size_t>(frame.height);
  image.samples.assign(pixelCount * static_cast<std::size_t>(image.components), 0);

  auto clampValue = [&](int value) {
    return value < 0 ? 0 : (value > maxValue ? maxValue : value);
  };

  if (frame.components == 1) {
    const Component& component = frame.list[0];
    const int stride = component.blocksWide * 8;
    for (int y = 0; y < frame.height; ++y) {
      const std::uint16_t* row = component.plane.data() + static_cast<std::size_t>(y) * stride;
      for (int x = 0; x < frame.width; ++x) {
        image.samples[static_cast<std::size_t>(y) * frame.width + x] = row[x];
      }
    }
    return true;
  }

  for (int y = 0; y < frame.height; ++y) {
    for (int x = 0; x < frame.width; ++x) {
      int values[3] = {0, 0, 0};
      for (int c = 0; c < 3; ++c) {
        const Component& component = frame.list[c];
        const int stride = component.blocksWide * 8;
        // Апсемплинг хрома-каналов: повтор ближайшего отсчёта.
        const int sx = std::min(component.width - 1, x * component.h / frame.maxH);
        const int sy = std::min(component.height - 1, y * component.v / frame.maxV);
        values[c] = component.plane[static_cast<std::size_t>(sy) * stride + sx];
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
      const std::size_t index = (static_cast<std::size_t>(y) * frame.width + x) * 3;
      image.samples[index] = clampValue(red);
      image.samples[index + 1] = clampValue(green);
      image.samples[index + 2] = clampValue(blue);
    }
  }
  return true;
}

}  // namespace pet
