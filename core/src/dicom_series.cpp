// Минимальный читатель DICOM для нативного вьюера.
//
// Задача — открыть настоящую серию и покрутить её, поэтому парсер намеренно
// узкий: читаем только теги, которые нужны для показа среза (размер, HU,
// окно, порядок срезов). Сжатые синтаксисы (JPEG, RLE) пока не поддерживаются
// и дают понятную ошибку вместо мусора на экране.

#include "dicom_series.hpp"

#include "inflate.hpp"

#include "dicom_codec.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <thread>
#include <chrono>
#include <limits>
#include <list>
#include <map>
#include <mutex>
#include <functional>

namespace pet {
namespace {

namespace fs = std::filesystem;

// Пути внутри серии храним в UTF-8: на Windows это единственный способ не
// потерять кириллицу в пути, а std::filesystem принимает UTF-8 явно.
fs::path fromUtf8(const std::string& text) {
#if defined(__cpp_char8_t)
  return fs::path(std::u8string(reinterpret_cast<const char8_t*>(text.data()), text.size()));
#else
  return fs::u8path(text);
#endif
}

std::string toUtf8(const fs::path& path) {
#if defined(__cpp_char8_t)
  const std::u8string value = path.u8string();
  return std::string(reinterpret_cast<const char*>(value.data()), value.size());
#else
  return path.u8string();
#endif
}

std::uint16_t u16le(const std::uint8_t* p) {
  return static_cast<std::uint16_t>(p[0] | (static_cast<std::uint16_t>(p[1]) << 8));
}
std::uint16_t u16be(const std::uint8_t* p) {
  return static_cast<std::uint16_t>((static_cast<std::uint16_t>(p[0]) << 8) | p[1]);
}
std::uint32_t u32le(const std::uint8_t* p) {
  return static_cast<std::uint32_t>(p[0]) | (static_cast<std::uint32_t>(p[1]) << 8) |
         (static_cast<std::uint32_t>(p[2]) << 16) | (static_cast<std::uint32_t>(p[3]) << 24);
}
std::uint32_t u32be(const std::uint8_t* p) {
  return (static_cast<std::uint32_t>(p[0]) << 24) | (static_cast<std::uint32_t>(p[1]) << 16) |
         (static_cast<std::uint32_t>(p[2]) << 8) | static_cast<std::uint32_t>(p[3]);
}

constexpr std::uint32_t kUndefinedLength = 0xFFFFFFFFu;

bool readFile(const fs::path& path, std::vector<std::uint8_t>& data, std::string& error) {
  std::ifstream stream(path, std::ios::binary);
  // Антивирус или только что записанный файл иногда держит файл доли секунды.
  // Повтор не показывает «cannot open», если файл открывается сразу после.
  for (int attempt = 0; !stream && attempt < 4; ++attempt) {
    std::this_thread::sleep_for(std::chrono::milliseconds(40));
    stream.clear();
    stream.open(path, std::ios::binary);
  }
  if (!stream) {
    error = "cannot open " + path.string();
    return false;
  }
  stream.seekg(0, std::ios::end);
  const std::streamoff size = stream.tellg();
  if (size <= 0) {
    error = "empty file " + path.string();
    return false;
  }
  stream.seekg(0, std::ios::beg);
  data.resize(static_cast<std::size_t>(size));
  stream.read(reinterpret_cast<char*>(data.data()), size);
  if (!stream) {
    error = "cannot read " + path.string();
    return false;
  }
  return true;
}

// При сканировании папки пиксели не нужны: читаем только начало файла.
// Прежде каждый файл (включая многосрезовые ПЭТ на сотни МБ) читался целиком,
// из-за чего открытие большого исследования вешало UI-поток и раздувало память.
bool readFilePrefix(const fs::path& path, std::vector<std::uint8_t>& data,
                    std::size_t limit, std::string& error) {
  std::ifstream stream(path, std::ios::binary);
  for (int attempt = 0; !stream && attempt < 4; ++attempt) {
    std::this_thread::sleep_for(std::chrono::milliseconds(40));
    stream.clear();
    stream.open(path, std::ios::binary);
  }
  if (!stream) {
    error = "cannot open " + path.string();
    return false;
  }
  stream.seekg(0, std::ios::end);
  const std::streamoff size = stream.tellg();
  if (size <= 0) {
    error = "empty file " + path.string();
    return false;
  }
  stream.seekg(0, std::ios::beg);
  const std::size_t bytes = static_cast<std::size_t>(
      std::min<std::streamoff>(size, static_cast<std::streamoff>(limit)));
  data.resize(bytes);
  stream.read(reinterpret_cast<char*>(data.data()), static_cast<std::streamoff>(bytes));
  if (!stream) {
    error = "cannot read " + path.string();
    return false;
  }
  return true;
}

std::string trimValue(std::string text) {
  while (!text.empty() && (text.back() == '\0' || text.back() == ' ')) text.pop_back();
  while (!text.empty() && (text.front() == ' ')) text.erase(text.begin());
  return text;
}

double firstNumber(const std::string& text, double fallback) {
  const std::string value = trimValue(text);
  if (value.empty()) return fallback;
  char* end = nullptr;
  const double parsed = std::strtod(value.c_str(), &end);
  if (end == value.c_str() || !std::isfinite(parsed)) return fallback;
  return parsed;
}

std::vector<double> numberList(const std::string& text) {
  std::vector<double> values;
  const std::string value = trimValue(text);
  std::size_t start = 0;
  while (start <= value.size() && !value.empty()) {
    const std::size_t separator = value.find('\\', start);
    const std::string part =
        separator == std::string::npos ? value.substr(start) : value.substr(start, separator - start);
    values.push_back(firstNumber(part, 0.0));
    if (separator == std::string::npos) break;
    start = separator + 1;
  }
  return values;
}

struct Header {
  std::uint16_t group = 0;
  std::uint16_t element = 0;
  std::string vr;
  std::size_t headerSize = 0;
  std::size_t length = 0;
  bool undefined = false;
};

// Чтение заголовка элемента. Для Implicit VR поле vr остаётся пустым.
bool readHeader(const std::uint8_t* data, std::size_t size, std::size_t pos, bool explicitVr,
                bool little, Header& header) {
  if (pos + 8 > size) return false;
  header = Header{};
  header.group = little ? u16le(data + pos) : u16be(data + pos);
  header.element = little ? u16le(data + pos + 2) : u16be(data + pos + 2);

  // Элементы группы FFFE (начало item, разделители) VR не имеют никогда:
  // после номера сразу идёт четырёхбайтная длина. Без этой ветки разбор
  // падал на первом же item любой последовательности.
  if (header.group == 0xFFFE) {
    header.length = little ? u32le(data + pos + 4) : u32be(data + pos + 4);
    header.headerSize = 8;
    header.undefined = header.length == kUndefinedLength;
    return true;
  }

  if (!explicitVr) {
    header.length = little ? u32le(data + pos + 4) : u32be(data + pos + 4);
    header.headerSize = 8;
  } else {
    const char first = static_cast<char>(data[pos + 4]);
    const char second = static_cast<char>(data[pos + 5]);
    if (!std::isalpha(static_cast<unsigned char>(first)) ||
        !std::isalpha(static_cast<unsigned char>(second))) {
      return false;
    }
    header.vr.assign({first, second});
    const bool longForm = header.vr == "OB" || header.vr == "OW" || header.vr == "OF" ||
                          header.vr == "OD" || header.vr == "OL" || header.vr == "OV" ||
                          header.vr == "SQ" || header.vr == "UT" || header.vr == "UN" ||
                          header.vr == "UR" || header.vr == "UC";
    if (longForm) {
      if (pos + 12 > size) return false;
      header.length = little ? u32le(data + pos + 8) : u32be(data + pos + 8);
      header.headerSize = 12;
    } else {
      header.length = little ? u16le(data + pos + 6) : u16be(data + pos + 6);
      header.headerSize = 8;
    }
  }
  header.undefined = header.length == kUndefinedLength;
  return true;
}

// Пропуск элемента с неопределённой длиной: последовательности и инкапсулированный
// пиксель. Идём по вложенным элементам, пока не встретим разделитель нужного уровня.
std::size_t skipUndefined(const std::uint8_t* data, std::size_t size, std::size_t pos, bool explicitVr,
                          bool little) {
  std::size_t guard = 0;
  while (pos + 8 <= size && guard++ < 1000000) {
    Header header;
    if (!readHeader(data, size, pos, explicitVr, little, header)) return size;
    if (header.group == 0xFFFE) {
      const std::size_t itemLength = little ? u32le(data + pos + 4) : u32be(data + pos + 4);
      if (header.element == 0xE0DD) return pos + 8;  // разделитель последовательности
      if (itemLength == kUndefinedLength) {
        pos = skipUndefined(data, size, pos + 8, explicitVr, little);
      } else {
        pos += 8 + itemLength;
      }
      continue;
    }
    if (header.undefined) {
      pos = skipUndefined(data, size, pos + header.headerSize, explicitVr, little);
    } else {
      pos += header.headerSize + header.length;
    }
  }
  return size;
}

struct Tags {
  int rows = 0;
  int columns = 0;
  int bitsAllocated = 16;
  int bitsStored = 16;
  int pixelRepresentation = 0;
  int samplesPerPixel = 1;
  std::string photometric = "MONOCHROME2";
  int planarConfiguration = 0;
  int numberOfFrames = 1;
  double slope = 1.0;
  double intercept = 0.0;
  double windowCenter = 40.0;
  double windowWidth = 0.0;
  double spacing[2] = {1.0, 1.0};
  bool hasSpacing = false;
  double thickness = 0.0;
  double position[3] = {0.0, 0.0, 0.0};
  bool hasPosition = false;
  double orientation[6] = {1.0, 0.0, 0.0, 0.0, 1.0, 0.0};
  bool hasOrientation = false;
  int instance = 0;
  bool hasInstance = false;
  double sliceLocation = 0.0;
  bool hasSliceLocation = false;
  std::string description;
  std::string seriesUid;
  std::string modality;
  std::string patientName;
  std::string patientId;
  std::string patientBirthDate;
  std::string studyDate;
  std::string studyUid;
  std::string seriesNumber;
  std::string studyDescription;
  std::size_t pixelOffset = 0;
  std::size_t pixelLength = 0;
  bool hasPixelData = false;
  bool compressed = false;
  // Инкапсулированные пиксели: позиции item'ов (тег, данные, длина).
  // Нулевой элемент — Basic Offset Table.
  std::vector<std::array<std::size_t, 3>> fragments;
  std::string transferSyntax = "1.2.840.10008.1.2.1";
  // PALETTE COLOR: дескриптор (число записей, первое значение, бит на запись)
  // и положение самой таблицы в файле — по каналу R, G, B.
  int lutEntries[3] = {0, 0, 0};
  int lutFirst[3] = {0, 0, 0};
  int lutBits[3] = {0, 0, 0};
  std::size_t lutOffset[3] = {0, 0, 0};
  bool hasLut[3] = {false, false, false};
  // Позиции кадров многосрезового файла (PerFrameFunctionalGroupsSequence).
  std::vector<std::array<double, 3>> framePositions;
  // ПЭТ-метаданные для SUV: вес, доза, период полураспада, время инъекции.
  PetInfo pet;
};

bool readTextValue(const Header& header, const std::uint8_t* value, std::size_t length,
                   bool explicitVr, std::string& text) {
  const bool textVr = !explicitVr || header.vr == "LO" || header.vr == "SH" || header.vr == "CS" ||
                      header.vr == "UI" || header.vr == "DS" || header.vr == "IS" ||
                      header.vr == "LT" || header.vr == "ST" || header.vr == "PN" ||
                      header.vr == "DA" || header.vr == "TM" || header.vr == "AE" ||
                      header.vr == "AS" || header.vr == "UT";
  if (!textVr) return false;
  text = trimValue(std::string(reinterpret_cast<const char*>(value), length));
  return true;
}

bool readOrientation(const std::string& text, double* target) {
  const std::vector<double> values = numberList(text);
  if (values.size() < 6) return false;
  for (int i = 0; i < 6; ++i) target[i] = values[i];
  return true;
}

bool readPosition(const std::string& text, double* target) {
  const std::vector<double> values = numberList(text);
  if (values.size() < 3) return false;
  for (int i = 0; i < 3; ++i) target[i] = values[i];
  return true;
}

// Общий обход элементов, включая вложенные последовательности и item'ы.
// Возвращает позицию после разделителя, на котором остановился, — по ней
// внешний цикл продолжает разбор. Visitor получает каждый элемент.
template <typename Visitor>
std::size_t walkElements(const std::uint8_t* data, std::size_t size, std::size_t pos, std::size_t end,
                         bool explicitVr, bool little, int depth, Visitor&& visit) {
  std::size_t guard = 0;
  while (pos + 8 <= end && pos + 8 <= size && guard++ < 4000000) {
    Header header;
    if (!readHeader(data, size, pos, explicitVr, little, header)) return end;

    if (header.group == 0xFFFE) {
      // Разделитель: отдаём его посетителю (для дампа) и возвращаемся к тому,
      // кто вызвал обход — item или последовательность закончились.
      if (header.element == 0xE0DD || header.element == 0xE00D) {
        visit(header, nullptr, 0, depth);
        return pos + 8;
      }
      const std::size_t itemLength = header.length;
      visit(header, nullptr, 0, depth);
      if (itemLength == kUndefinedLength) {
        pos = walkElements(data, size, pos + 8, end, explicitVr, little, depth + 1, visit);
      } else {
        walkElements(data, size, pos + 8, std::min(end, pos + 8 + itemLength), explicitVr, little,
                     depth + 1, visit);
        pos += 8 + itemLength;
      }
      continue;
    }

    if (header.undefined) {
      visit(header, nullptr, 0, depth);
      pos = walkElements(data, size, pos + header.headerSize, end, explicitVr, little, depth + 1, visit);
      continue;
    }
    if (pos + header.headerSize + header.length > size) return end;

    visit(header, data + pos + header.headerSize, header.length, depth);
    pos += header.headerSize + header.length;
  }
  return end;
}

// Сбор геометрии из functional groups энхансед-серий.
void collectGroupTag(const Header& header, const std::uint8_t* value, std::size_t length,
                     bool explicitVr, Tags& tags,
                     std::vector<std::array<double, 3>>* positions) {
  std::string text;
  if (value == nullptr || !readTextValue(header, value, length, explicitVr, text)) return;
  if (header.group == 0x0020 && header.element == 0x0032) {
    std::array<double, 3> position{};
    if (positions != nullptr) {
      if (readPosition(text, position.data())) positions->push_back(position);
    } else if (!tags.hasPosition && readPosition(text, tags.position)) {
      tags.hasPosition = true;
    }
  } else if (header.group == 0x0020 && header.element == 0x0037) {
    if (!tags.hasOrientation && readOrientation(text, tags.orientation)) tags.hasOrientation = true;
  } else if (header.group == 0x0028 && header.element == 0x0030) {
    const std::vector<double> values = numberList(text);
    if (!values.empty() && !tags.hasSpacing) {
      tags.spacing[0] = values[0];
      tags.spacing[1] = values.size() > 1 ? values[1] : values[0];
      tags.hasSpacing = true;
    }
  } else if (header.group == 0x0018 && header.element == 0x0050) {
    if (tags.thickness <= 0.0) tags.thickness = firstNumber(text, 0.0);
  }
}

// Радиофармпрепарат: (0054,0016) RadiopharmaceuticalInformationSequence.
// Доза и время инъекции лежат внутри item'а, а не в корне файла.
void collectPetTag(const Header& header, const std::uint8_t* value, std::size_t length,
                   bool explicitVr, PetInfo& pet) {
  std::string text;
  if (value == nullptr || !readTextValue(header, value, length, explicitVr, text)) return;
  if (header.group == 0x0018 && header.element == 0x1074) {
    pet.totalDoseBq = firstNumber(text, pet.totalDoseBq);
  } else if (header.group == 0x0018 && header.element == 0x1075) {
    pet.halfLifeS = firstNumber(text, pet.halfLifeS);
  } else if (header.group == 0x0018 && header.element == 0x1072) {
    pet.injectionTime = text;
  } else if (header.group == 0x0018 && header.element == 0x1073) {
    pet.injectionTime = text;   // DateTime: дата и время одной строкой
  }
}

// Разбор набора данных (после метагруппы) в заданном синтаксисе.
bool parseDataset(const std::vector<std::uint8_t>& data, std::size_t pos, bool explicitVr, bool little,
                  bool compressed, const std::string& name, Tags& tags, std::string& error,
                  bool scanOnly = false) {
  tags.compressed = compressed;
  std::size_t guard = 0;
  while (pos + 8 <= data.size() && guard++ < 4000000) {
    Header header;
    if (!readHeader(data.data(), data.size(), pos, explicitVr, little, header)) break;

    // Верхний уровень: служебные элементы 0xFFFE сюда попадать не должны.
    if (header.group == 0xFFFE) break;

    if (header.undefined) {
      if (header.group == 0x7FE0 && header.element == 0x0010) {
        // Инкапсулированные (сжатые) пиксели — последовательность item'ов,
        // первый item всегда Basic Offset Table.
        std::size_t p = pos + header.headerSize;
        std::size_t itemGuard = 0;
        while (p + 8 <= data.size() && itemGuard++ < 100000) {
          Header item;
          if (!readHeader(data.data(), data.size(), p, true, true, item)) break;
          if (item.group != 0xFFFE) break;
          if (item.element == 0xE0DD) break;
          if (item.element != 0xE000 || item.length == kUndefinedLength) break;
          if (p + 8 + item.length > data.size()) break;
          tags.fragments.push_back({p, p + 8, item.length});
          p += 8 + item.length;
        }
        // В режиме сканирования сам поток фрагментов не нужен: префикс
        // файла может закончиться прямо на первом item.
        tags.hasPixelData = scanOnly || !tags.fragments.empty();
        break;
      }
      // Последовательность с неопределённой длиной. Functional groups несут
      // геометрию кадров, поэтому их разбираем, остальные просто пропускаем.
      if (header.group == 0x0054 && header.element == 0x0016) {
        walkElements(data.data(), data.size(), pos + header.headerSize, data.size(), explicitVr,
                     little, 0,
                     [&](const Header& inner, const std::uint8_t* innerValue, std::size_t innerLength,
                         int) {
                       collectPetTag(inner, innerValue, innerLength, explicitVr, tags.pet);
                     });
      }
      if (header.group == 0x5200 && header.element == 0x9230) {
        tags.framePositions.clear();
        walkElements(data.data(), data.size(), pos + header.headerSize, data.size(), explicitVr,
                     little, 0, [&](const Header& inner, const std::uint8_t* value, std::size_t length,
                                    int) { collectGroupTag(inner, value, length, explicitVr, tags, &tags.framePositions); });
      } else if (header.group == 0x5200 && header.element == 0x9229) {
        walkElements(data.data(), data.size(), pos + header.headerSize, data.size(), explicitVr,
                     little, 0, [&](const Header& inner, const std::uint8_t* value, std::size_t length,
                                    int) { collectGroupTag(inner, value, length, explicitVr, tags, nullptr); });
      }
      // Обходчик сам возвращает позицию после разделителя последовательности:
      // отдельный пропуск здесь не нужен и только расходится с разбором.
      pos = walkElements(data.data(), data.size(), pos + header.headerSize, data.size(), explicitVr,
                         little, 0,
                         [](const Header&, const std::uint8_t*, std::size_t, int) {});
      continue;
    }
    if (header.length > data.size() || pos + header.headerSize + header.length > data.size()) {
      // Обрезанный префикс: у PixelData известны смещение и длина из заголовка,
      // а все нужные теги уже собраны. Это нормальный конец сканирования.
      if (scanOnly && !header.undefined && header.group == 0x7FE0 &&
          header.element == 0x0010 && pos + header.headerSize <= data.size()) {
        tags.pixelOffset = pos + header.headerSize;
        tags.pixelLength = header.length;
        tags.hasPixelData = header.length != 0;
        break;
      }
      error = "truncated element in " + name;
      return false;
    }

    const std::uint8_t* value = data.data() + pos + header.headerSize;
    const std::size_t length = header.length;
    const bool textVr = !explicitVr || header.vr == "LO" || header.vr == "SH" || header.vr == "CS" ||
                        header.vr == "UI" || header.vr == "DS" || header.vr == "IS" ||
                        header.vr == "LT" || header.vr == "ST" || header.vr == "PN" ||
                        header.vr == "DA" || header.vr == "TM" || header.vr == "AE" ||
                        header.vr == "AS" || header.vr == "UT";

    auto readText = [&]() {
      return textVr ? trimValue(std::string(reinterpret_cast<const char*>(value), length))
                    : std::string();
    };
    auto readU16Value = [&](int fallback) {
      if (length < 2) return fallback;
      return static_cast<int>(little ? u16le(value) : u16be(value));
    };

    const std::uint16_t group = header.group;
    const std::uint16_t element = header.element;

    if (group == 0x0008 && element == 0x0060) {
      tags.modality = readText();
    } else if (group == 0x0008 && element == 0x103E) {
      tags.description = readText();
    } else if (group == 0x0020 && element == 0x000E) {
      tags.seriesUid = readText();
    } else if (group == 0x0020 && element == 0x0013) {
      // InstanceNumber — это IS (текст), а не US: однобайтовое "1" читалось как 0.
      tags.instance = static_cast<int>(firstNumber(readText(), 0.0));
      tags.hasInstance = true;
    } else if (group == 0x0020 && element == 0x0032) {
      if (readPosition(readText(), tags.position)) tags.hasPosition = true;
    } else if (group == 0x0020 && element == 0x0037) {
      if (readOrientation(readText(), tags.orientation)) tags.hasOrientation = true;
    } else if (group == 0x0020 && element == 0x1041) {
      tags.sliceLocation = firstNumber(readText(), 0.0);
      tags.hasSliceLocation = true;
    } else if (group == 0x0018 && element == 0x0050) {
      tags.thickness = firstNumber(readText(), 0.0);
    } else if (group == 0x0028 && element == 0x0002) {
      tags.samplesPerPixel = readU16Value(1);
    } else if (group == 0x0028 && element == 0x0004) {
      tags.photometric = readText();
      while (!tags.photometric.empty() && tags.photometric.back() == '\0') tags.photometric.pop_back();
    } else if (group == 0x0028 && element == 0x0006) {
      tags.planarConfiguration = readU16Value(0);
    } else if (group == 0x0028 && (element == 0x1101 || element == 0x1102 || element == 0x1103)) {
      // Red/Green/Blue Palette Color Lookup Table Descriptor: три US
      // (бывает SS), поэтому читаем как беззнаковые слова.
      const int channel = element - 0x1101;
      if (length >= 6) {
        tags.lutEntries[channel] = static_cast<int>(little ? u16le(value) : u16be(value));
        tags.lutFirst[channel] = static_cast<int>(little ? u16le(value + 2) : u16be(value + 2));
        tags.lutBits[channel] = static_cast<int>(little ? u16le(value + 4) : u16be(value + 4));
      }
    } else if (group == 0x0028 && (element == 0x1201 || element == 0x1202 || element == 0x1203)) {
      // Red/Green/Blue Palette Color Lookup Table Data (OW).
      const int channel = element - 0x1201;
      tags.lutOffset[channel] = pos + header.headerSize;
      tags.hasLut[channel] = length != 0;
    } else if (group == 0x0028 && element == 0x0008) {
      const double frames = firstNumber(readText(), 1.0);
      tags.numberOfFrames = frames < 1.0 ? 1 : static_cast<int>(frames);
    } else if (group == 0x0028 && element == 0x0010) {
      tags.rows = readU16Value(0);
    } else if (group == 0x0028 && element == 0x0011) {
      tags.columns = readU16Value(0);
    } else if (group == 0x0028 && element == 0x0030) {
      const std::vector<double> values = numberList(readText());
      if (!values.empty()) {
        tags.spacing[0] = values[0];
        tags.spacing[1] = values.size() > 1 ? values[1] : values[0];
        tags.hasSpacing = true;
      }
    } else if (group == 0x0028 && element == 0x0100) {
      tags.bitsAllocated = readU16Value(16);
    } else if (group == 0x0028 && element == 0x0101) {
      tags.bitsStored = readU16Value(16);
    } else if (group == 0x0028 && element == 0x0103) {
      tags.pixelRepresentation = readU16Value(0);
    } else if (group == 0x0028 && element == 0x1050) {
      tags.windowCenter = firstNumber(readText(), 40.0);
    } else if (group == 0x0028 && element == 0x1051) {
      tags.windowWidth = firstNumber(readText(), 0.0);
    } else if (group == 0x0028 && element == 0x1052) {
      // (0028,1052) Rescale Intercept, (0028,1053) Rescale Slope.
      tags.intercept = firstNumber(readText(), 0.0);
    } else if (group == 0x0028 && element == 0x1053) {
      tags.slope = firstNumber(readText(), 1.0);
    } else if (group == 0x5200 && element == 0x9229) {
      // Shared functional groups: ориентация, толщина и пиксельный шаг
      // энхансед-серии, которых нет в корне файла.
      walkElements(data.data(), data.size(), pos + header.headerSize, pos + header.headerSize + length,
                   explicitVr, little, 0,
                   [&](const Header& inner, const std::uint8_t* innerValue, std::size_t innerLength, int) {
                     collectGroupTag(inner, innerValue, innerLength, explicitVr, tags, nullptr);
                   });
    } else if (group == 0x5200 && element == 0x9230) {
      tags.framePositions.clear();
      walkElements(data.data(), data.size(), pos + header.headerSize, pos + header.headerSize + length,
                   explicitVr, little, 0,
                   [&](const Header& inner, const std::uint8_t* innerValue, std::size_t innerLength, int) {
                     collectGroupTag(inner, innerValue, innerLength, explicitVr, tags,
                                     &tags.framePositions);
                   });
    } else if (group == 0x0010 && element == 0x0010) {
      tags.patientName = readText();
    } else if (group == 0x0010 && element == 0x0020) {
      tags.patientId = readText();
    } else if (group == 0x0010 && element == 0x0030) {
      tags.patientBirthDate = readText();
    } else if (group == 0x0008 && element == 0x0020) {
      tags.studyDate = readText();
    } else if (group == 0x0020 && element == 0x000D) {
      tags.studyUid = readText();
    } else if (group == 0x0020 && element == 0x0011) {
      tags.seriesNumber = readText();
    } else if (group == 0x0008 && element == 0x1030) {
      tags.studyDescription = readText();
    } else if (group == 0x0010 && element == 0x1030) {
      tags.pet.weightKg = firstNumber(readText(), tags.pet.weightKg);
    } else if (group == 0x0010 && element == 0x1020) {
      // PatientSize: по стандарту метры. Рост 170 см, записанный как "170",
      // встречается достаточно часто, чтобы его молча принимать за 170 м.
      double height = firstNumber(readText(), 0.0);
      if (height > 3.0) height /= 100.0;
      if (height > 0.0) tags.pet.heightMeters = height;
    } else if (group == 0x0010 && element == 0x0040) {
      tags.pet.sex = readText();
    } else if (group == 0x0008 && element == 0x0021) {
      tags.pet.seriesDate = readText();
    } else if (group == 0x0008 && element == 0x0031) {
      tags.pet.seriesTime = readText();
    } else if (group == 0x0008 && element == 0x0022) {
      tags.pet.acquisitionDate = readText();
    } else if (group == 0x0008 && element == 0x0032) {
      tags.pet.acquisitionTime = readText();
    } else if (group == 0x0054 && element == 0x1001) {
      tags.pet.units = readText();
    } else if (group == 0x0054 && element == 0x1102) {
      tags.pet.decayCorrection = readText();
    } else if (group == 0x0054 && element == 0x0016) {
      // RadiopharmaceuticalInformationSequence: бывает с определённой длиной.
      walkElements(data.data(), data.size(), pos + header.headerSize,
                   pos + header.headerSize + length, explicitVr, little, 0,
                   [&](const Header& inner, const std::uint8_t* innerValue, std::size_t innerLength,
                       int) { collectPetTag(inner, innerValue, innerLength, explicitVr, tags.pet); });
    } else if (group == 0x7FE0 && element == 0x0010) {
      tags.pixelOffset = pos + header.headerSize;
      tags.pixelLength = length;
      tags.hasPixelData = length != 0;
      break;  // пиксельные данные — последний нужный нам элемент
    }

    pos += header.headerSize + length;
  }

  if (tags.rows <= 0 || tags.columns <= 0) {
    error = "no image geometry in " + name;
    return false;
  }
  if (!tags.hasPixelData) {
    error = compressed ? "compressed pixel data is not supported yet (" + tags.transferSyntax + ")"
                       : "no pixel data in " + name;
    return false;
  }
  return true;
}

// Разбор подготовленного буфера: файл читается один раз, и срез декодируется
// из тех же байтов, без повторного открытия.

// Deflated Explicit VR LE (1.2.840.10008.1.2.1.99): метагруппа 0002 лежит
// открытым текстом, а весь набор данных после неё сжат zlib. Распаковываем его
// один раз при чтении файла, дальше всё работает как с обычным Explicit VR LE:
// смещения PixelData должны указывать на тот же буфер, который разбирается.
bool inflateIfDeflated(std::vector<std::uint8_t>& data, std::string& error) {
  std::size_t pos = 0;
  if (data.size() >= 132 && std::memcmp(data.data() + 128, "DICM", 4) == 0) pos = 132;
  bool deflated = false;
  while (pos + 8 <= data.size()) {
    Header header;
    if (!readHeader(data.data(), data.size(), pos, true, true, header)) break;
    if (header.group != 0x0002) break;
    if (header.element == 0x0010 && pos + header.headerSize + header.length <= data.size()) {
      std::string syntax(reinterpret_cast<const char*>(data.data() + pos + header.headerSize),
                         header.length);
      while (!syntax.empty() && (syntax.back() == '\0' || syntax.back() == ' ')) syntax.pop_back();
      if (syntax == "1.2.840.10008.1.2.1.99") deflated = true;
    }
    if (header.undefined) {
      pos = skipUndefined(data.data(), data.size(), pos + header.headerSize, true, true);
    } else {
      pos += header.headerSize + header.length;
    }
  }
  if (!deflated) return true;
  if (pos >= data.size()) {
    error = "deflated dataset is missing";
    return false;
  }
  std::vector<std::uint8_t> inflated(data.begin(), data.begin() + static_cast<std::ptrdiff_t>(pos));
  std::string inflateError;
  if (!zlibInflate(data.data() + pos, data.size() - pos, inflated, inflateError)) {
    error = inflateError;
    return false;
  }
  data = std::move(inflated);
  return true;
}

bool parseBuffer(const std::vector<std::uint8_t>& data, const std::string& name, Tags& tags,
                 std::string& error, bool scanOnly = false) {
  std::size_t pos = 0;
  if (data.size() < 132 || std::memcmp(data.data() + 128, "DICM", 4) != 0) {
    // Файл без преамбулы: встречается на дисках, куда снимки скопировали сырыми.
  } else {
    pos = 132;
  }

  // Метагруппа 0002 всегда Explicit VR Little Endian.
  while (pos + 8 <= data.size()) {
    Header header;
    if (!readHeader(data.data(), data.size(), pos, true, true, header)) break;
    if (header.group != 0x0002) break;
    if (header.element == 0x0010 && header.headerSize + pos + header.length <= data.size()) {
      tags.transferSyntax.assign(reinterpret_cast<const char*>(data.data() + pos + header.headerSize),
                                 header.length);
      tags.transferSyntax = trimValue(tags.transferSyntax);
    }
    if (header.undefined) {
      pos = skipUndefined(data.data(), data.size(), pos + header.headerSize, true, true);
    } else {
      pos += header.headerSize + header.length;
    }
  }

  const std::string syntax = tags.transferSyntax;
  bool explicitVr = true;
  bool little = true;
  bool compressed = false;
  if (syntax == "1.2.840.10008.1.2") {
    explicitVr = false;
  } else if (syntax == "1.2.840.10008.1.2.2") {
    little = false;
  } else if (syntax.rfind("1.2.840.10008.1.2.1", 0) != 0) {
    // Всё остальное — сжатый пиксель (JPEG, JPEG-LS, JPEG 2000, RLE) или
    // deflate. Разбирать такой набор как несжатый нельзя.
    compressed = true;
  }

  // Порядок попыток: заявленный синтаксис, затем остальные варианты. Файлы
  // без преамбулы часто оказываются Implicit VR Little Endian, хотя по
  // расширению этого не видно.
  struct Mode {
    bool explicitVr;
    bool little;
  };
  const Mode declared{explicitVr, little};
  const Mode alternatives[3] = {{false, true}, {true, true}, {true, false}};
  std::string firstError;
  bool triedDeclared = false;
  for (int pass = 0; pass < 4; ++pass) {
    Mode mode = declared;
    if (pass == 0) {
      triedDeclared = true;
    } else {
      mode = alternatives[pass - 1];
      if (mode.explicitVr == declared.explicitVr && mode.little == declared.little) continue;
    }
    Tags attempt;
    attempt.transferSyntax = tags.transferSyntax;
    std::string attemptError;
    if (parseDataset(data, pos, mode.explicitVr, mode.little, compressed, name, attempt,
                      attemptError, scanOnly)) {
      tags = std::move(attempt);
      return true;
    }
    if (firstError.empty()) firstError = attemptError;
  }

  error = firstError.empty() ? "cannot parse " + name : firstError;
  (void)triedDeclared;
  return false;
}

bool parseFile(const fs::path& path, Tags& tags, std::string& error) {
  std::vector<std::uint8_t> data;
  if (!readFile(path, data, error)) return false;
  if (!inflateIfDeflated(data, error)) return false;
  return parseBuffer(data, path.string(), tags, error);
}
// Разбор только заголовков: если до PixelData больше 2 МБ (энхансед-серии
// с длинными functional groups) или файл deflated, дочитываем файл целиком —
// но только такой, а не все подряд.
bool parseFileForScan(const fs::path& path, Tags& tags, std::string& error,
                      std::uintmax_t& bytesRead) {
  constexpr std::size_t kPrefix = 2ull * 1024 * 1024;
  std::vector<std::uint8_t> prefix;
  if (!readFilePrefix(path, prefix, kPrefix, error)) return false;
  bytesRead += prefix.size();
  std::string scanError;
  if (parseBuffer(prefix, path.string(), tags, scanError, true)) return true;
  std::vector<std::uint8_t> full;
  if (!readFile(path, full, error)) return false;
  bytesRead += full.size();
  if (!inflateIfDeflated(full, error)) return false;
  if (parseBuffer(full, path.string(), tags, error)) return true;
  if (error.empty()) error = scanError;
  return false;
}

struct Candidate {
  DicomSlice slice;
  Tags tags;
};

namespace {

// Собирает байты одного кадра из инкапсулированного потока пиксельных данных.
bool collectFrameBytes(const std::vector<std::uint8_t>& data, const Tags& tags, int frame,
                       int frames, std::vector<std::uint8_t>& out, std::string& error) {
  if (tags.fragments.size() < 2) {
    error = "encapsulated pixel data without fragments";
    return false;
  }
  const std::size_t botData = tags.fragments[0][1];
  const std::size_t botLength = tags.fragments[0][2];
  std::size_t begin = 1;
  std::size_t end = tags.fragments.size();
  if (botLength >= static_cast<std::size_t>(frames) * 4 && botData + botLength <= data.size()) {
    // Смещения в Basic Offset Table считаются от тега первого фрагмента.
    const std::size_t base = tags.fragments[1][0];
    auto locate = [&](int index, std::size_t& result) -> bool {
      if (index >= frames) {
        result = tags.fragments.size();
        return true;
      }
      const std::uint32_t offset =
          u32le(data.data() + botData + static_cast<std::size_t>(index) * 4);
      for (std::size_t i = 1; i < tags.fragments.size(); ++i) {
        if (tags.fragments[i][0] == base + offset) {
          result = i;
          return true;
        }
      }
      return false;
    };
    if (!locate(frame, begin) || !locate(frame + 1, end)) {
      error = "bad basic offset table";
      return false;
    }
  } else if (frames > 1) {
    error = "multi-frame compressed data without a basic offset table";
    return false;
  }
  out.clear();
  for (std::size_t i = begin; i < end; ++i) {
    const std::size_t offset = tags.fragments[i][1];
    const std::size_t length = tags.fragments[i][2];
    if (offset + length > data.size()) {
      error = "pixel fragment outside the file";
      return false;
    }
    out.insert(out.end(), data.begin() + static_cast<std::ptrdiff_t>(offset),
               data.begin() + static_cast<std::ptrdiff_t>(offset + length));
  }
  if (out.empty()) {
    error = "empty pixel fragment";
    return false;
  }
  return true;
}

// Значение из декодера — битовый шаблон; для знаковых данных это int16/int8.
std::int32_t interpretSample(std::int32_t value, int bits, int representation) {
  if (representation == 0) return value;
  if (bits == 8) return static_cast<std::int8_t>(value & 0xFF);
  return static_cast<std::int16_t>(value & 0xFFFF);
}

}  // namespace

// YCbCr -> RGB для несжатых цветных срезов (JPEG-декодер делает это сам).
inline void ybrToRgb(int y, int cb, int cr, std::uint8_t& r, std::uint8_t& g, std::uint8_t& b) {
  const int luma = y << 16;
  const int blue = cb - 128;
  const int red = cr - 128;
  auto clamp = [](int value) {
    return static_cast<std::uint8_t>(value < 0 ? 0 : (value > 255 ? 255 : value));
  };
  r = clamp((luma + 91881 * red) >> 16);
  g = clamp((luma - 22554 * blue - 46802 * red) >> 16);
  b = clamp((luma + 116130 * blue) >> 16);
}

// Цветной срез: результат всегда RGB, по три байта на пиксель.
bool decodeColourPixels(const std::vector<std::uint8_t>& data, const Tags& tags, int frame,
                        DicomPixels& pixels, std::string& error) {
  const std::string& photometric = tags.photometric;
  const bool palette = photometric == "PALETTE COLOR";
  if (palette) {
    error = "palette colour images are not supported";
    return false;
  }
  const int frames = tags.numberOfFrames > 0 ? tags.numberOfFrames : 1;
  const int safeFrame = frame < 0 ? 0 : (frame >= frames ? frames - 1 : frame);
  const std::size_t count =
      static_cast<std::size_t>(tags.rows) * static_cast<std::size_t>(tags.columns);

  pixels.color = true;
  pixels.width = tags.columns;
  pixels.height = tags.rows;
  pixels.hu.clear();
  pixels.rgb.assign(count * 3, 0);

  if (tags.compressed) {
    std::vector<std::uint8_t> frameData;
    if (!collectFrameBytes(data, tags, safeFrame, frames, frameData, error)) return false;
    CodecImage image;
    std::size_t consumed = 0;
    std::string codecError;
    if (!decodeCompressedFrame(tags.transferSyntax, frameData.data(), frameData.size(), tags.rows,
                               tags.columns, tags.bitsAllocated, tags.bitsStored,
                               tags.pixelRepresentation, image, consumed, codecError)) {
      error = codecError;
      return false;
    }
    const int components = image.components > 0 ? image.components : 1;
    if (image.width != tags.columns || image.height != tags.rows ||
        image.samples.size() < count * static_cast<std::size_t>(components)) {
      error = "decoder returned a different image size";
      return false;
    }
    // 12-битные цветные данные приводим к 8 битам.
    const int maxValue = (1 << (image.bitsPerSample > 0 ? image.bitsPerSample : 8)) - 1;
    const int shift = maxValue > 255 ? 8 : 0;
    for (std::size_t i = 0; i < count; ++i) {
      std::uint8_t values[3];
      for (int c = 0; c < 3; ++c) {
        const std::size_t source = components == 3 ? i * 3 + static_cast<std::size_t>(c) : i;
        int value = image.samples[source];
        if (shift > 0) value >>= shift;
        values[c] = static_cast<std::uint8_t>(value < 0 ? 0 : (value > 255 ? 255 : value));
      }
      pixels.rgb[i * 3] = values[0];
      pixels.rgb[i * 3 + 1] = values[1];
      pixels.rgb[i * 3 + 2] = values[2];
    }
    return true;
  }

  const int bytesPerSample = tags.bitsAllocated == 8 ? 1 : tags.bitsAllocated == 16 ? 2 : 0;
  if (bytesPerSample != 1) {
    error = "only 8-bit uncompressed colour is supported";
    return false;
  }
  if (tags.pixelOffset + tags.pixelLength > data.size()) {
    error = "pixel data outside file";
    return false;
  }
  const std::uint8_t* source = data.data() + tags.pixelOffset +
                               count * 3 * static_cast<std::size_t>(safeFrame);
  const bool ybr = photometric.rfind("YBR", 0) == 0;
  const bool subsampled = photometric == "YBR_FULL_422" || photometric == "YBR_PARTIAL_422";

  if (tags.planarConfiguration == 1) {
    // Плоскости лежат одна за другой: сначала все R, потом G и B.
    const std::size_t plane = count;
    for (std::size_t i = 0; i < count; ++i) {
      int values[3];
      for (int c = 0; c < 3; ++c) values[c] = source[static_cast<std::size_t>(c) * plane + i];
      if (ybr) {
        ybrToRgb(values[0], values[1], values[2], pixels.rgb[i * 3], pixels.rgb[i * 3 + 1],
                 pixels.rgb[i * 3 + 2]);
      } else {
        for (int c = 0; c < 3; ++c) pixels.rgb[i * 3 + c] = static_cast<std::uint8_t>(values[c]);
      }
    }
    return true;
  }

  if (subsampled) {
    // 4:2:2 — на два пикселя приходится одна пара хромы.
    for (int y = 0; y < tags.rows; ++y) {
      const std::uint8_t* row = source + static_cast<std::size_t>(y) * tags.columns * 2;
      for (int x = 0; x < tags.columns; x += 2) {
        const int luma0 = row[x];
        const int luma1 = x + 1 < tags.columns ? row[x + 1] : luma0;
        const int cb = row[tags.columns + x / 2];
        const int cr = row[tags.columns + x / 2];
        const std::size_t base = static_cast<std::size_t>(y) * tags.columns + x;
        ybrToRgb(luma0, cb, cr, pixels.rgb[base * 3], pixels.rgb[base * 3 + 1],
                 pixels.rgb[base * 3 + 2]);
        if (x + 1 < tags.columns) {
          ybrToRgb(luma1, cb, cr, pixels.rgb[(base + 1) * 3], pixels.rgb[(base + 1) * 3 + 1],
                   pixels.rgb[(base + 1) * 3 + 2]);
        }
      }
    }
    return true;
  }

  for (std::size_t i = 0; i < count; ++i) {
    const std::uint8_t* pixel = source + i * 3;
    if (ybr) {
      ybrToRgb(pixel[0], pixel[1], pixel[2], pixels.rgb[i * 3], pixels.rgb[i * 3 + 1],
               pixels.rgb[i * 3 + 2]);
    } else {
      pixels.rgb[i * 3] = pixel[0];
      pixels.rgb[i * 3 + 1] = pixel[1];
      pixels.rgb[i * 3 + 2] = pixel[2];
    }
  }
  return true;
}

bool decodePixels(const std::vector<std::uint8_t>& data, const Tags& tags, int frame,
                  DicomPixels& pixels, std::string& error) {
  if (tags.samplesPerPixel == 3) {
    return decodeColourPixels(data, tags, frame, pixels, error);
  }
  if (tags.samplesPerPixel != 1) {
    error = "unsupported samples per pixel " + std::to_string(tags.samplesPerPixel);
    return false;
  }
  pixels.color = false;
  pixels.rgb.clear();
  if (tags.rows <= 0 || tags.columns <= 0 || tags.rows > 16384 || tags.columns > 16384) {
    error = "image has invalid size";
    return false;
  }

  const int frames = tags.numberOfFrames > 0 ? tags.numberOfFrames : 1;
  const int safeFrame = frame < 0 ? 0 : (frame >= frames ? frames - 1 : frame);
  const std::size_t count =
      static_cast<std::size_t>(tags.rows) * static_cast<std::size_t>(tags.columns);
  // Ложные Rows/Columns из битого заголовка не должны убивать процесс bad_alloc.
  if (count > 64ull * 1024 * 1024) {
    error = "image is too large";
    return false;
  }

  std::vector<std::int32_t> stored(count, 0);

  if (tags.compressed) {
    std::vector<std::uint8_t> frameData;
    if (!collectFrameBytes(data, tags, safeFrame, frames, frameData, error)) return false;
    CodecImage image;
    std::size_t consumed = 0;
    if (!decodeCompressedFrame(tags.transferSyntax, frameData.data(), frameData.size(), tags.rows,
                               tags.columns, tags.bitsAllocated, tags.bitsStored,
                               tags.pixelRepresentation, image, consumed, error)) {
      return false;
    }
    if (image.width != tags.columns || image.height != tags.rows ||
        image.samples.size() != count) {
      error = "decoder returned a different image size";
      return false;
    }
    for (std::size_t i = 0; i < count; ++i) {
      stored[i] = interpretSample(image.samples[i], tags.bitsAllocated, tags.pixelRepresentation);
    }
  } else {
    const int bytesPerSample = tags.bitsAllocated == 8 ? 1 : tags.bitsAllocated == 16 ? 2 : 0;
    if (bytesPerSample == 0) {
      error = "unsupported BitsAllocated " + std::to_string(tags.bitsAllocated);
      return false;
    }
    const bool little = tags.transferSyntax != "1.2.840.10008.1.2.2";
    if (tags.pixelOffset + tags.pixelLength > data.size()) {
      error = "pixel data outside file";
      return false;
    }
    const std::size_t expected = count * static_cast<std::size_t>(bytesPerSample);
    if (tags.pixelLength < expected * static_cast<std::size_t>(frames)) {
      // Иногда NumberOfFrames врёт: соглашаемся с длиной, если хотя бы один кадр есть.
      if (tags.pixelLength < expected) {
        error = "pixel data shorter than image size";
        return false;
      }
    }
    const std::uint8_t* source =
        data.data() + tags.pixelOffset + expected * static_cast<std::size_t>(safeFrame);
    for (std::size_t i = 0; i < count; ++i) {
      if (bytesPerSample == 1) {
        stored[i] = tags.pixelRepresentation == 1 ? static_cast<std::int8_t>(source[i])
                                                  : static_cast<int>(source[i]);
      } else {
        const std::uint16_t raw = little ? u16le(source + i * 2) : u16be(source + i * 2);
        stored[i] = tags.pixelRepresentation == 1 ? static_cast<std::int16_t>(raw)
                                                  : static_cast<int>(raw);
      }
    }
  }

  // PALETTE COLOR: значение пикселя — индекс в таблице цветов, а не яркость.
  // Такие срезы встречаются у старых УЗИ, ангиографии и вторичных серий.
  if (tags.photometric == "PALETTE COLOR") {
    if (!tags.hasLut[0] || !tags.hasLut[1] || !tags.hasLut[2]) {
      error = "palette colour image without palette data";
      return false;
    }
    pixels.width = tags.columns;
    pixels.height = tags.rows;
    pixels.color = true;
    pixels.hu.clear();
    pixels.rgb.assign(count * 3, 0);
    const bool lutLittle = tags.transferSyntax != "1.2.840.10008.1.2.2";
    auto entryValue = [&](int channel, int entry) -> std::uint8_t {
      const std::size_t base = tags.lutOffset[channel];
      if (tags.lutBits[channel] <= 8) {
        const std::size_t index = base + static_cast<std::size_t>(entry);
        if (index >= data.size()) return 0;
        return data[index];
      }
      const std::size_t index = base + static_cast<std::size_t>(entry) * 2;
      if (index + 1 >= data.size()) return 0;
      const std::uint16_t raw =
          lutLittle ? u16le(data.data() + index) : u16be(data.data() + index);
      return static_cast<std::uint8_t>(raw >> 8);
    };
    for (std::size_t i = 0; i < count; ++i) {
      for (int channel = 0; channel < 3; ++channel) {
        int entry = stored[i] - tags.lutFirst[channel];
        const int entries = tags.lutEntries[channel];
        if (entry < 0) entry = 0;
        if (entries > 0 && entry >= entries) entry = entries - 1;
        pixels.rgb[i * 3 + static_cast<std::size_t>(channel)] = entryValue(channel, entry);
      }
    }
    return true;
  }

  pixels.width = tags.columns;
  pixels.height = tags.rows;
  pixels.usedSlope = tags.slope;
  pixels.usedIntercept = tags.intercept;
  pixels.rawSampleCount = 0;
  for (std::size_t i = 0; i < 8 && i < count; ++i) {
    pixels.rawSample[i] = stored[i];
    ++pixels.rawSampleCount;
  }
  pixels.hu.resize(count);

  const double slope = tags.slope;
  const double intercept = tags.intercept;

  if (slope == 1.0 && intercept == std::floor(intercept) && std::fabs(intercept) < 32768.0) {
    const int shift = static_cast<int>(intercept);
    for (std::size_t i = 0; i < count; ++i) {
      int value = stored[i] + shift;
      value = value < -32768 ? -32768 : (value > 32767 ? 32767 : value);
      pixels.hu[i] = static_cast<std::int16_t>(value);
    }
    return true;
  }

  for (std::size_t i = 0; i < count; ++i) {
    double value = static_cast<double>(stored[i]) * slope + intercept;
    value = value < -32768.0 ? -32768.0 : value;
    value = value > 32767.0 ? 32767.0 : value;
    pixels.hu[i] = static_cast<std::int16_t>(value < 0.0 ? value - 0.5 : value + 0.5);
  }
  return true;
}

// Кэш «тяжёлых» файлов: у многосрезовых серий (PET, энхансед-MR) весь стек
// лежит в одном файле, и без кэша каждый кадр перечитывал бы с диска десятки
// и сотни мегабайт. Мелкие файлы (обычный срез) не кэшируем — они и так быстрые.
const std::vector<std::uint8_t>* cachedFileBytes(const std::string& path, std::string& error) {
  constexpr std::uintmax_t kThreshold = 8ull * 1024 * 1024;
  constexpr std::size_t kEntries = 2;
  static std::list<std::pair<std::string, std::vector<std::uint8_t>>> cache;

  for (auto it = cache.begin(); it != cache.end(); ++it) {
    if (it->first == path) {
      if (it != cache.begin()) cache.splice(cache.begin(), cache, it);
      return &cache.front().second;
    }
  }

  std::error_code code;
  const std::uintmax_t size = fs::file_size(fromUtf8(path), code);
  if (code || size < kThreshold) return nullptr;

  std::vector<std::uint8_t> data;
  if (!readFile(fromUtf8(path), data, error)) return nullptr;
  cache.emplace_front(path, std::move(data));
  while (cache.size() > kEntries) cache.pop_back();
  return &cache.front().second;
}

double projectPosition(const Tags& tags, const double position[3]) {
  double normal[3] = {0.0, 0.0, 1.0};
  if (tags.hasOrientation) {
    const double* row = tags.orientation;
    const double* column = tags.orientation + 3;
    normal[0] = row[1] * column[2] - row[2] * column[1];
    normal[1] = row[2] * column[0] - row[0] * column[2];
    normal[2] = row[0] * column[1] - row[1] * column[0];
  }
  return position[0] * normal[0] + position[1] * normal[1] + position[2] * normal[2];
}

double slicePosition(const Tags& tags) {
  if (tags.hasPosition) {
    double normal[3] = {0.0, 0.0, 1.0};
    if (tags.hasOrientation) {
      const double* row = tags.orientation;
      const double* column = tags.orientation + 3;
      normal[0] = row[1] * column[2] - row[2] * column[1];
      normal[1] = row[2] * column[0] - row[0] * column[2];
      normal[2] = row[0] * column[1] - row[1] * column[0];
    }
    return tags.position[0] * normal[0] + tags.position[1] * normal[1] + tags.position[2] * normal[2];
  }
  if (tags.hasSliceLocation) return tags.sliceLocation;
  if (tags.hasInstance) return static_cast<double>(tags.instance);
  return 0.0;
}


std::string asciiLower(std::string text) {
  for (char& ch : text) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
  return text;
}

bool isDicomDirName(const fs::path& path) {
  return asciiLower(path.filename().string()) == "dicomdir";
}

// DICOMDIR лежит в корне исследования; имя по стандарту ровно "DICOMDIR",
// но после копирования на Windows регистр может быть любым.
bool findDicomDir(const fs::path& given, fs::path& dirFile) {
  std::error_code code;
  if (fs::is_regular_file(given, code)) {
    if (isDicomDirName(given)) {
      dirFile = given;
      return true;
    }
    return false;
  }
  if (!fs::is_directory(given, code)) return false;
  for (const auto& entry : fs::directory_iterator(
           given, fs::directory_options::skip_permission_denied, code)) {
    if (entry.is_regular_file(code) && isDicomDirName(entry.path())) {
      dirFile = entry.path();
      return true;
    }
  }
  return false;
}

struct DirRecord {
  std::string type;
  std::string fileId;
  std::string seriesUid;
  std::string modality;
  std::string description;
  std::string seriesNumber;
  std::string studyUid;
  std::string studyDescription;
  std::string patientName;
  std::string studyDate;
};

struct DicomDirData {
  std::vector<SeriesRecord> records;
  // Серия -> путь файла изображения. Ключ "<no uid>" для записей без UID.
  std::vector<std::pair<std::string, fs::path>> images;
};

// DICOMDIR — обычный DICOM-файл с DirectoryRecordSequence (0004,1220).
// Записи PATIENT/STUDY/SERIES/IMAGE идут линейно, IMAGE несёт
// ReferencedFileID (0004,1510): относительный путь с разделителями '\\'.
bool parseDicomDir(const fs::path& path, DicomDirData& out, std::string& error) {
  std::vector<std::uint8_t> data;
  if (!readFile(path, data, error)) return false;
  std::size_t pos =
      (data.size() >= 132 && std::memcmp(data.data() + 128, "DICM", 4) == 0) ? 132 : 0;
  // Метагруппа 0002: у DICOMDIR она всегда Explicit VR Little Endian.
  while (pos + 8 <= data.size()) {
    Header header;
    if (!readHeader(data.data(), data.size(), pos, true, true, header)) break;
    if (header.group != 0x0002) break;
    const std::size_t step = header.headerSize + (header.undefined ? 0 : header.length);
    if (step == 0) break;
    pos += step;
  }
  Header sequence{};
  std::size_t seqPos = pos;
  bool found = false;
  while (seqPos + 8 <= data.size()) {
    Header header;
    if (!readHeader(data.data(), data.size(), seqPos, true, true, header)) break;
    if (header.group == 0xFFFE) break;
    if (header.group == 0x0004 && header.element == 0x1220) {
      sequence = header;
      found = true;
      break;
    }
    const std::size_t step = header.headerSize + (header.undefined ? 0 : header.length);
    if (step == 0) break;
    seqPos += step;
  }
  if (!found) {
    error = "no DirectoryRecordSequence in " + toUtf8(path);
    return false;
  }
  const std::size_t content = seqPos + sequence.headerSize;
  const std::size_t end = sequence.undefined
                              ? data.size()
                              : std::min(data.size(), content + sequence.length);

  std::vector<DirRecord> records;
  DirRecord current;
  bool inItem = false;
  auto flush = [&]() {
    if (!inItem) return;
    records.push_back(current);
    current = DirRecord{};
    inItem = false;
  };
  walkElements(data.data(), data.size(), content, end, true, true, 0,
               [&](const Header& header, const std::uint8_t* value, std::size_t length,
                   int depth) {
                 if (header.group == 0xFFFE) {
                   if (header.element == 0xE000) {
                     flush();
                     inItem = true;
                   } else if (header.element == 0xE00D || header.element == 0xE0DD) {
                     flush();
                   }
                   return;
                 }
                 if (!inItem || depth != 1 || value == nullptr) return;
                 std::string text;
                 if (!readTextValue(header, value, length, true, text)) return;
                 if (header.group == 0x0004 && header.element == 0x0100) {
                   current.type = text;
                 } else if (header.group == 0x0004 && header.element == 0x1510) {
                   current.fileId = text;
                 } else if (header.group == 0x0020 && header.element == 0x000E) {
                   current.seriesUid = text;
                 } else if (header.group == 0x0020 && header.element == 0x0011) {
                   current.seriesNumber = text;
                 } else if (header.group == 0x0020 && header.element == 0x000D) {
                   current.studyUid = text;
                 } else if (header.group == 0x0008 && header.element == 0x0060) {
                   current.modality = text;
                 } else if (header.group == 0x0008 && header.element == 0x103E) {
                   current.description = text;
                 } else if (header.group == 0x0008 && header.element == 0x1030) {
                   current.studyDescription = text;
                 } else if (header.group == 0x0008 && header.element == 0x0020) {
                   current.studyDate = text;
                 } else if (header.group == 0x0010 && header.element == 0x0010) {
                   current.patientName = text;
                 }
               });
  flush();

  const fs::path base = path.parent_path();
  std::string patient, studyUid, studyDate, studyDescription, currentSeriesUid;
  for (const DirRecord& record : records) {
    if (record.type == "PATIENT") {
      patient = record.patientName;
      currentSeriesUid.clear();
    } else if (record.type == "STUDY") {
      studyUid = record.studyUid;
      studyDate = record.studyDate;
      studyDescription = record.studyDescription;
      currentSeriesUid.clear();
    } else if (record.type == "SERIES") {
      SeriesRecord entry;
      entry.uid = record.seriesUid;
      entry.description = record.description;
      entry.modality = record.modality;
      entry.seriesNumber = record.seriesNumber;
      entry.studyUid = studyUid;
      entry.studyDescription = studyDescription;
      entry.patientName = patient;
      entry.studyDate = studyDate;
      entry.fromDicomDir = true;
      out.records.push_back(entry);
      currentSeriesUid = record.seriesUid;
    } else if (record.type == "IMAGE" && !record.fileId.empty()) {
      fs::path file = base;
      std::string component;
      for (const char ch : record.fileId) {
        if (ch == '\\' || ch == '/') {
          if (!component.empty()) file /= fromUtf8(component);
          component.clear();
        } else {
          component.push_back(ch);
        }
      }
      if (!component.empty()) file /= fromUtf8(component);
      const std::string key = currentSeriesUid.empty() ? std::string("<no uid>") : currentSeriesUid;
      out.images.emplace_back(key, file);
      for (auto it = out.records.rbegin(); it != out.records.rend(); ++it) {
        if (it->uid == currentSeriesUid) {
          ++it->sliceCount;
          if (it->firstPath.empty()) it->firstPath = toUtf8(file);
          break;
        }
      }
    }
  }
  if (out.images.empty()) error = "no referenced image files in " + toUtf8(path);
  return !out.images.empty();
}

struct ScanGroupResult {
  std::map<std::string, std::vector<Candidate>> bySeries;
  std::vector<std::string> order;
  int skipped = 0;
  std::string firstError;
  std::string skippedReason;
  std::string walkError;
  bool capped = false;
  bool fromDicomDir = false;
  DicomDirData dir;
};

// Общая для списка серий и загрузки серии часть: собрать файлы, разобрать
// заголовки и разложить срезы по SeriesInstanceUID.
ScanGroupResult collectScanGroups(const fs::path& given, const std::string& pathUtf8,
                                 std::string& error, const ScanProgress& progress,
                                 const std::vector<std::string>* explicitFiles = nullptr) {
  ScanGroupResult result;
  constexpr std::size_t kMaxFiles = 50000;
  constexpr std::uintmax_t kMaxScanBytes = 2048ull * 1024 * 1024;  // крупные PACS-исследования (2k+ файлов)
  std::uintmax_t bytesRead = 0;
  std::error_code code;
  std::vector<fs::path> files;

  fs::path dicomDir;
  if (findDicomDir(given, dicomDir)) {
    DicomDirData dir;
    std::string dirError;
    if (parseDicomDir(dicomDir, dir, dirError) && !dir.images.empty()) {
      for (const auto& image : dir.images) files.push_back(image.second);
      result.fromDicomDir = true;
      result.dir = std::move(dir);
    } else if (!dirError.empty()) {
      result.walkError = dirError;
    }
  }

  if (files.empty()) {
    if (fs::is_directory(given, code)) {
      try {
        for (const auto& entry : fs::recursive_directory_iterator(
                 given, fs::directory_options::skip_permission_denied, code)) {
          if (files.size() >= kMaxFiles) break;
          if (entry.is_regular_file(code)) files.push_back(entry.path());
        }
      } catch (const std::exception& e) {
        if (!result.walkError.empty()) result.walkError += " | ";
        result.walkError += e.what();
      }
    } else {
      // Один файл вместо папки: если это DICOM, серию собираем из соседних
      // файлов папки — иначе перетащенный файл открылся бы одним срезом.
      Tags probe;
      std::string probeError;
      const bool givenIsDicom = parseFile(given, probe, probeError);
      bool found = false;
      const fs::path parent = given.parent_path();
      if (givenIsDicom && !parent.empty()) {
        for (const auto& entry : fs::directory_iterator(
                 parent, fs::directory_options::skip_permission_denied, code)) {
          if (files.size() >= kMaxFiles) break;
          if (entry.is_regular_file(code)) files.push_back(entry.path());
        }
        found = !files.empty();
      }
      if (!found) files.push_back(given);
    }
  }
  if (explicitFiles && !explicitFiles->empty()) {
    // Точный список серии: ни обход папки, ни DICOMDIR не нужны.
    // Относительные пути (PACS-стрим отдаёт только имя файла) считаем от
    // папки given; абсолютные из listDicomSeries не трогаем — иначе серии
    // с сайдбара перестанут открываться.
    files.clear();
    files.reserve(explicitFiles->size());
    std::error_code baseCode;
    const fs::path base = fs::is_directory(given, baseCode) ? given : given.parent_path();
    for (const std::string& item : *explicitFiles) {
      fs::path path = fromUtf8(item);
      if (!path.is_absolute() && !base.empty() && !fs::exists(path, baseCode)) {
        path = base / path;
      }
      files.push_back(std::move(path));
    }
  }
  std::sort(files.begin(), files.end());

  std::size_t index = 0;
  for (const fs::path& file : files) {
    if (bytesRead >= kMaxScanBytes) {
      result.capped = true;
      break;
    }
    if (progress && (index % 16 == 0)) progress(index, files.size());
    ++index;
    Tags tags;
    std::string fileError;
    if (!parseFileForScan(file, tags, fileError, bytesRead)) {
      if (result.firstError.empty()) result.firstError = fileError;
      ++result.skipped;
      continue;
    }
    // При DICOMDIR UID серии уже известен из записи SERIES: для файлов без
    // собственного UID не создаём отдельную фиктивную серию.
    std::string key = tags.seriesUid.empty() ? std::string("<no uid>") : tags.seriesUid;
    if (result.fromDicomDir && !tags.seriesUid.empty()) {
      bool known = false;
      for (const auto& image : result.dir.images) {
        if (image.first == key && image.second == file) {
          known = true;
          break;
        }
      }
      if (!known) {
        for (const SeriesRecord& record : result.dir.records) {
          if (record.uid == key) {
            known = true;
            break;
          }
        }
      }
      if (!known) key = "<no uid>";
    }
    if (result.bySeries.find(key) == result.bySeries.end()) result.order.push_back(key);
    std::vector<Candidate>& bucket = result.bySeries[key];

    const int frames = tags.numberOfFrames > 0 ? tags.numberOfFrames : 1;
    const bool perFrame = tags.framePositions.size() == static_cast<std::size_t>(frames);
    const double basePosition = slicePosition(tags);
    for (int frameIndex = 0; frameIndex < frames; ++frameIndex) {
      Candidate candidate;
      candidate.tags = tags;
      candidate.slice.path = toUtf8(file);
      candidate.slice.frame = frameIndex;
      candidate.slice.instanceNumber = tags.instance;
      candidate.slice.sliceLocation = tags.sliceLocation;
      if (perFrame) {
        candidate.slice.position = projectPosition(tags, tags.framePositions[frameIndex].data());
        for (int i = 0; i < 3; ++i) {
          candidate.slice.imagePosition[i] = tags.framePositions[frameIndex][static_cast<std::size_t>(i)];
        }
        candidate.slice.hasImagePosition = true;
      } else if (frames > 1) {
        candidate.slice.position = basePosition * 1000.0 + static_cast<double>(frameIndex);
        candidate.slice.instanceNumber = tags.instance * 1000 + frameIndex;
        if (tags.hasPosition) {
          for (int i = 0; i < 3; ++i) candidate.slice.imagePosition[i] = tags.position[i];
          candidate.slice.hasImagePosition = true;
        }
      } else {
        candidate.slice.position = basePosition;
        if (tags.hasPosition) {
          for (int i = 0; i < 3; ++i) candidate.slice.imagePosition[i] = tags.position[i];
          candidate.slice.hasImagePosition = true;
        }
      }
      bucket.push_back(std::move(candidate));
    }
  }
  if (progress) progress(files.size(), files.size());

  if (result.bySeries.empty()) {
    error = result.firstError.empty() ? "no DICOM files found in " + pathUtf8 : result.firstError;
    if (!result.walkError.empty()) error += " | " + result.walkError;
    return result;
  }
  if (result.skipped > 0) result.skippedReason = result.firstError;
  if (result.capped || !result.walkError.empty()) {
    if (!result.skippedReason.empty()) result.skippedReason += " | ";
    result.skippedReason += result.capped ? "scan byte budget reached" : result.walkError;
  }
  return result;
}

}  // namespace

// Последний полный обход папки. Открытие серии и список серий идут подряд,
// и второй обход той же сетевой папки держал окно после «100%».
std::string g_cachedGroupPath;
ScanGroupResult g_cachedGroups;
bool g_cachedGroupsValid = false;

bool scanDicom(const std::string& path, DicomSeries& series, std::string& error,
               ScanProgress progress, const std::string& preferredSeriesUid,
               const std::vector<std::string>* files) {
  try {
  series = DicomSeries{};
  error.clear();

  const fs::path given = fromUtf8(path);
  std::error_code code;
  if (!fs::exists(given, code)) {
    error = "path does not exist: " + path;
    return false;
  }

  const ScanGroupResult groups = collectScanGroups(given, path, error, progress, files);
  if (!files || files->empty()) {
    g_cachedGroupPath = path;
    g_cachedGroups = groups;
    g_cachedGroupsValid = !groups.bySeries.empty();
  }
  if (groups.bySeries.empty()) return false;

  std::string bestKey = groups.order.front();
  if (!preferredSeriesUid.empty()) {
    if (groups.bySeries.find(preferredSeriesUid) == groups.bySeries.end()) {
      error = "series " + preferredSeriesUid + " not found; available: ";
      int shown = 0;
      for (const std::string& key : groups.order) {
        if (shown++ > 0) error += ", ";
        if (shown > 5) { error += "..."; break; }
        error += key;
      }
      return false;
    }
    bestKey = preferredSeriesUid;
  } else {
    for (const std::string& key : groups.order) {
      if (groups.bySeries.at(key).size() > groups.bySeries.at(bestKey).size()) bestKey = key;
    }
  }
  const auto& bySeries = groups.bySeries;
  const int skipped = groups.skipped;
  const std::string& firstError = groups.firstError;
  const bool capped = groups.capped;
  const std::string& walkError = groups.walkError;
  std::vector<Candidate> chosen = bySeries.at(bestKey);


  // Геометрия и окно берутся из первого среза: внутри серии они одинаковы.
  const Tags& first = chosen.front().tags;
  series.width = first.columns;
  series.height = first.rows;
  series.transferSyntax = first.transferSyntax;
  // PixelSpacing = [шаг по строкам, шаг по столбцам]; для MPR они нужны
  // раздельно: горизонталь и вертикаль плоскости могут иметь разный шаг.
  if (first.hasSpacing) {
    series.pixelSpacing = first.spacing[0];
    series.columnSpacing = first.spacing[1];
  }
  if (first.hasOrientation) {
    for (int i = 0; i < 3; ++i) {
      series.rowDirection[i] = first.orientation[i];
      series.columnDirection[i] = first.orientation[i + 3];
    }
    series.normalDirection[0] = series.rowDirection[1] * series.columnDirection[2] -
                                series.rowDirection[2] * series.columnDirection[1];
    series.normalDirection[1] = series.rowDirection[2] * series.columnDirection[0] -
                                series.rowDirection[0] * series.columnDirection[2];
    series.normalDirection[2] = series.rowDirection[0] * series.columnDirection[1] -
                                series.rowDirection[1] * series.columnDirection[0];
    series.hasOrientation = true;
  }
  series.bitsAllocated = first.bitsAllocated;
  series.bitsStored = first.bitsStored;
  series.pixelRepresentation = first.pixelRepresentation;
  series.color = first.samplesPerPixel == 3 || first.photometric == "PALETTE COLOR";
  series.rescaleSlope = first.slope;
  series.rescaleIntercept = first.intercept;
  series.windowCenter = first.windowCenter;
  series.windowWidth = first.windowWidth;
  series.pixelSpacing = first.spacing[0];
  series.sliceThickness = first.thickness;
  series.frameCount = first.numberOfFrames > 0 ? first.numberOfFrames : 1;
  series.description = first.description;
  series.modality = first.modality;
  series.patientName = first.patientName;
  series.studyInstanceUid = first.studyUid;
  series.studyDescription = first.studyDescription;
  series.patientId = first.patientId;
  series.patientBirthDate = first.patientBirthDate;
  series.studyDate = first.studyDate;
  // ПЭТ-метаданные нужны для SUVbw; в корне серии они одинаковы у всех срезов.
  series.pet = first.pet;
  series.seriesInstanceUid = first.seriesUid;
  series.seriesNumber = first.seriesNumber;
  series.skippedFiles = skipped;
  if (skipped > 0) series.skippedReason = firstError;
  if (capped || !walkError.empty()) {
    if (!series.skippedReason.empty()) series.skippedReason += " | ";
    series.skippedReason += capped ? "scan byte budget reached" : walkError;
  }

  // Шаг по фактическим позициям, не по SliceThickness. Толщина часто вдвое
  // больше шага (перекрытие реконструкции): если подставить её, объём
  // растягивается, MIP выглядит сплющенным, а ПЭТ садится мимо анатомии.
  // Медиана соседних интервалов не зависит от порядка файлов и не боится
  // пары дубликатов.
  std::vector<double> positions;
  positions.reserve(chosen.size());
  for (const Candidate& candidate : chosen) positions.push_back(candidate.slice.position);
  std::sort(positions.begin(), positions.end());
  std::vector<double> deltas;
  deltas.reserve(positions.size());
  for (std::size_t i = 1; i < positions.size(); ++i) {
    const double delta = positions[i] - positions[i - 1];
    if (delta > 0.001) deltas.push_back(delta);
  }
  if (!deltas.empty()) {
    const std::size_t mid = deltas.size() / 2;
    std::nth_element(deltas.begin(), deltas.begin() + static_cast<std::ptrdiff_t>(mid),
                     deltas.end());
    series.sliceSpacing = deltas[mid];
  } else if (series.sliceThickness > 0.0) {
    series.sliceSpacing = series.sliceThickness;
  }

  std::stable_sort(chosen.begin(), chosen.end(),
                   [](const Candidate& left, const Candidate& right) {
                     if (left.slice.position != right.slice.position) {
                       return left.slice.position < right.slice.position;
                     }
                     if (left.slice.instanceNumber != right.slice.instanceNumber) {
                       return left.slice.instanceNumber < right.slice.instanceNumber;
                     }
                     return left.slice.path < right.slice.path;
                   });

  if (chosen.front().tags.hasPosition) {
    for (int i = 0; i < 3; ++i) series.origin[i] = chosen.front().tags.position[i];
    series.hasOrigin = true;
  }

  series.slices.reserve(chosen.size());
  for (Candidate& candidate : chosen) series.slices.push_back(std::move(candidate.slice));
  return true;
  } catch (const std::exception& e) {
    error = std::string("load failed: ") + e.what();
    return false;
  } catch (...) {
    error = "load failed: unknown exception";
    return false;
  }
}

bool listDicomSeries(const std::string& path, std::vector<SeriesRecord>& records,
                     std::string& error, ScanProgress progress) {
  try {
    records.clear();
    error.clear();
    const fs::path given = fromUtf8(path);
    std::error_code code;
    if (!fs::exists(given, code)) {
      error = "path does not exist: " + path;
      return false;
    }
    ScanGroupResult groups;
    if (g_cachedGroupsValid && g_cachedGroupPath == path) {
      groups = g_cachedGroups;
    } else {
      groups = collectScanGroups(given, path, error, progress);
      if (!groups.bySeries.empty()) {
        g_cachedGroupPath = path;
        g_cachedGroups = groups;
        g_cachedGroupsValid = true;
      }
    }
    if (groups.bySeries.empty()) return false;
    for (const std::string& key : groups.order) {
      const std::vector<Candidate>& bucket = groups.bySeries.at(key);
      if (bucket.empty()) continue;
      const Tags& first = bucket.front().tags;
      SeriesRecord record;
      record.uid = key == "<no uid>" ? std::string() : key;
      record.description = first.description;
      record.modality = first.modality;
      record.sliceCount = static_cast<int>(bucket.size());
      record.firstPath = bucket.front().slice.path;
      {
        std::vector<const Candidate*> ordered;
        ordered.reserve(bucket.size());
        for (const Candidate& candidate : bucket) ordered.push_back(&candidate);
        std::stable_sort(ordered.begin(), ordered.end(),
                         [](const Candidate* left, const Candidate* right) {
                           if (left->slice.position != right->slice.position) {
                             return left->slice.position < right->slice.position;
                           }
                           return left->slice.instanceNumber < right->slice.instanceNumber;
                         });
        record.previewPath = ordered[ordered.size() / 2]->slice.path;
      }
      // Уникальные файлы этой серии (один файл может дать несколько кадров).
      record.files.reserve(bucket.size());
      for (const Candidate& candidate : bucket) {
        if (record.files.empty() || record.files.back() != candidate.slice.path) {
          record.files.push_back(candidate.slice.path);
        }
      }
      record.fromDicomDir = groups.fromDicomDir;
      // Контекст исследования из срезов (нужен для групп в сайдбаре).
      record.studyUid = first.studyUid;
      record.studyDescription = first.studyDescription;
      record.patientName = first.patientName;
      record.studyDate = first.studyDate;
      record.seriesNumber = first.seriesNumber;
      // Из DICOMDIR добираем номер серии и то, чего нет в срезах.
      if (groups.fromDicomDir) {
        for (const SeriesRecord& entry : groups.dir.records) {
          if (entry.uid == key || (key == "<no uid>" && entry.uid.empty())) {
            if (record.seriesNumber.empty()) record.seriesNumber = entry.seriesNumber;
            if (record.studyUid.empty()) record.studyUid = entry.studyUid;
            if (record.studyDescription.empty()) record.studyDescription = entry.studyDescription;
            if (record.patientName.empty()) record.patientName = entry.patientName;
            if (record.studyDate.empty()) record.studyDate = entry.studyDate;
            if (record.description.empty()) record.description = entry.description;
            if (record.modality.empty()) record.modality = entry.modality;
            break;
          }
        }
      }
      records.push_back(std::move(record));
    }
    return !records.empty();
  } catch (const std::exception& e) {
    error = std::string("series listing failed: ") + e.what();
    return false;
  } catch (...) {
    error = "series listing failed: unknown exception";
    return false;
  }
}

// Только проверка синтаксиса передачи (Deflated Explicit VR LE) по метагруппе
// 0002 — без копии файла. Раньше loadDicomSlice копировал весь файл и сравнивал
// его с оригиналом побайтно даже для обычного несжатого DICOM.
bool isDeflatedTransferSyntax(const std::vector<std::uint8_t>& data) {
  std::size_t pos = 0;
  if (data.size() >= 132 && std::memcmp(data.data() + 128, "DICM", 4) == 0) pos = 132;
  while (pos + 8 <= data.size()) {
    Header header;
    if (!readHeader(data.data(), data.size(), pos, true, true, header)) break;
    if (header.group != 0x0002) break;
    if (header.element == 0x0010 && pos + header.headerSize + header.length <= data.size()) {
      std::string syntax(reinterpret_cast<const char*>(data.data() + pos + header.headerSize),
                         header.length);
      while (!syntax.empty() && (syntax.back() == '\0' || syntax.back() == ' ')) syntax.pop_back();
      if (syntax == "1.2.840.10008.1.2.1.99") return true;
    }
    if (header.undefined) {
      pos = skipUndefined(data.data(), data.size(), pos + header.headerSize, true, true);
    } else {
      pos += header.headerSize + header.length;
    }
  }
  return false;
}

// Кэш файлов и фоновая предзагрузка срезов могут читать DICOM одновременно.
std::mutex& dicomFileCacheMutex() {
  static std::mutex mutex;
  return mutex;
}

bool loadDicomSlice(const std::string& path, const DicomSeries& series, DicomPixels& pixels,
                    std::string& error, int frame) {
  pixels = DicomPixels{};
  // cachedFileBytes отдаёт указатель внутрь общего кэша: держим мьютекс, пока
  // буфер используется, иначе параллельная загрузка может его вытеснить.
  std::lock_guard<std::mutex> fileCacheLock(dicomFileCacheMutex());
  std::vector<std::uint8_t> local;
  const std::vector<std::uint8_t>* cached = cachedFileBytes(path, error);
  if (cached == nullptr) {
    if (!readFile(fromUtf8(path), local, error)) return false;
    cached = &local;
  }
  std::vector<std::uint8_t> inflated;
  const std::vector<std::uint8_t>* source = cached;
  // Deflate распаковывается в копию: кэш держит исходные байты файла.
  if (cached->size() >= 4 && isDeflatedTransferSyntax(*cached)) {
    inflated = *cached;
    if (!inflateIfDeflated(inflated, error)) return false;
    source = &inflated;
  }
  const std::vector<std::uint8_t>& data = *source;
  Tags tags;
  if (!parseBuffer(data, path, tags, error)) return false;
  (void)series;
  return decodePixels(data, tags, frame, pixels, error);
}

namespace {

std::string formatElementLine(const Header& header, const std::uint8_t* value, std::size_t length,
                              int depth, bool explicitVr) {
  char buffer[600];
  const std::string indent(static_cast<std::size_t>(depth) * 2, ' ');
  const std::string vrt = header.vr.empty() ? std::string("  ") : header.vr;
  if (header.group == 0xFFFE) {
    std::snprintf(buffer, sizeof(buffer), "%sFFFE,%04X len=%s", indent.c_str(), header.element,
                  header.undefined ? "undefined" : std::to_string(length).c_str());
    return std::string(buffer) + "\n";
  }
  std::string text;
  const bool printable = value != nullptr && length > 0 && length < 512 &&
                         readTextValue(header, value, length, explicitVr, text);
  if (printable) {
    std::string shown = text;
    std::replace(shown.begin(), shown.end(), '\n', ' ');
    if (shown.size() > 60) shown = shown.substr(0, 60) + "...";
    std::snprintf(buffer, sizeof(buffer), "%s%04X,%04X %s len=%zu %s", indent.c_str(), header.group,
                  header.element, vrt.c_str(), length, shown.c_str());
  } else if (header.undefined) {
    std::snprintf(buffer, sizeof(buffer), "%s%04X,%04X %s len=undefined", indent.c_str(),
                  header.group, header.element, vrt.c_str());
  } else {
    std::snprintf(buffer, sizeof(buffer), "%s%04X,%04X %s len=%zu", indent.c_str(), header.group,
                  header.element, vrt.c_str(), length);
  }
  return std::string(buffer) + "\n";
}

}  // namespace

std::string dumpDicomElements(const std::string& path, std::size_t limit) {
  std::vector<std::uint8_t> data;
  std::string error;
  if (!readFile(fromUtf8(path), data, error)) return error + "\n";

  std::size_t pos = 0;
  std::string out;
  if (data.size() >= 132 && std::memcmp(data.data() + 128, "DICM", 4) == 0) {
    pos = 132;
    out += "preamble: DICM\n";
  } else {
    out += "preamble: none\n";
  }

  // Метагруппа 0002 всегда Explicit VR Little Endian.
  std::string syntax = "1.2.840.10008.1.2.1";
  while (pos + 8 <= data.size()) {
    Header header;
    if (!readHeader(data.data(), data.size(), pos, true, true, header)) break;
    if (header.group != 0x0002) break;
    out += formatElementLine(header, data.data() + pos + header.headerSize, header.length, 0, true);
    if (limit > 0) --limit;
    if (header.element == 0x0010 && pos + header.headerSize + header.length <= data.size()) {
      syntax = trimValue(std::string(reinterpret_cast<const char*>(data.data() + pos + header.headerSize),
                                     header.length));
    }
    pos += header.headerSize + header.length;
  }

  bool explicitVr = true;
  bool little = true;
  if (syntax == "1.2.840.10008.1.2") {
    explicitVr = false;
  } else if (syntax == "1.2.840.10008.1.2.2") {
    little = false;
  }
  out += "transfer syntax: " + syntax + (explicitVr ? " (explicit)" : " (implicit)") +
         (little ? " little" : " big") + " endian\n";

  if (pos + 8 <= data.size()) {
    Header probe;
    if (!readHeader(data.data(), data.size(), pos, explicitVr, little, probe)) {
      out += "declared syntax does not parse; dumping as implicit little endian\n";
      explicitVr = false;
      little = true;
    }
  }
  std::size_t shown = 0;
  // Ограничение по числу строк, а не по глубине: глубокие группы информативнее
  // корневых тегов, когда файл не открывается.
  walkElements(data.data(), data.size(), pos, data.size(), explicitVr, little, 0,
               [&](const Header& header, const std::uint8_t* value, std::size_t length, int depth) {
                 if (limit != 0 && shown >= limit) return;
                 out += formatElementLine(header, value, length, depth, explicitVr);
                 ++shown;
               });
  if (limit != 0 && shown >= limit) out += "... (truncated)\n";
  return out;
}


bool splitInterleavedSeries(const DicomSeries& input, std::vector<DicomSeries>& parts,
                            std::string& error) {
  parts.clear();
  if (input.slices.size() < 4) {
    error = "слишком мало срезов для split";
    return false;
  }
  // Квантуем позицию (мм) — одинаковые плоскости попадают в один ключ.
  struct Bucket {
    double key = 0.0;
    std::vector<DicomSlice> slices;
  };
  std::vector<Bucket> buckets;
  auto quant = [](double p) { return std::round(p * 20.0) / 20.0; };  // 0.05 мм
  for (const DicomSlice& slice : input.slices) {
    const double key = quant(slice.position);
    Bucket* bucket = nullptr;
    for (Bucket& b : buckets) {
      if (std::abs(b.key - key) < 1e-6) {
        bucket = &b;
        break;
      }
    }
    if (!bucket) {
      buckets.push_back(Bucket{key, {}});
      bucket = &buckets.back();
    }
    bucket->slices.push_back(slice);
  }
  if (buckets.size() < 2) {
    error = "все срезы на одной позиции — не чередование объёмов";
    return false;
  }
  std::vector<int> counts;
  counts.reserve(buckets.size());
  for (Bucket& b : buckets) {
    std::sort(b.slices.begin(), b.slices.end(),
              [](const DicomSlice& a, const DicomSlice& b) {
                if (a.instanceNumber != b.instanceNumber) return a.instanceNumber < b.instanceNumber;
                if (a.frame != b.frame) return a.frame < b.frame;
                return a.path < b.path;
              });
    counts.push_back(static_cast<int>(b.slices.size()));
  }
  std::sort(counts.begin(), counts.end());
  const int k = counts[counts.size() / 2];  // медиана
  if (k < 2) {
    error = "на позициях по одному срезу — чередования нет";
    return false;
  }
  // Требуем, чтобы большинство позиций имело ровно K срезов.
  int match = 0;
  for (int c : counts) if (c == k) ++match;
  if (match * 2 < static_cast<int>(counts.size())) {
    error = "число срезов на позициях разное — не похоже на ровное чередование";
    return false;
  }
  parts.resize(static_cast<std::size_t>(k));
  for (int i = 0; i < k; ++i) {
    parts[static_cast<std::size_t>(i)] = input;
    parts[static_cast<std::size_t>(i)].slices.clear();
    parts[static_cast<std::size_t>(i)].seriesInstanceUid =
        input.seriesInstanceUid.empty()
            ? ("split." + std::to_string(i + 1))
            : (input.seriesInstanceUid + ".split" + std::to_string(i + 1));
    const std::string suffix = " [split " + std::to_string(i + 1) + "/" + std::to_string(k) + "]";
    parts[static_cast<std::size_t>(i)].description = input.description + suffix;
  }
  for (Bucket& b : buckets) {
    if (static_cast<int>(b.slices.size()) < k) continue;
    for (int i = 0; i < k; ++i) {
      parts[static_cast<std::size_t>(i)].slices.push_back(b.slices[static_cast<std::size_t>(i)]);
    }
  }
  for (DicomSeries& part : parts) {
    std::sort(part.slices.begin(), part.slices.end(),
              [](const DicomSlice& a, const DicomSlice& b) { return a.position < b.position; });
    syncSeriesOriginFromSlices(part);
  }
  if (parts.front().slices.size() < 2) {
    error = "после split слишком мало срезов";
    parts.clear();
    return false;
  }
  return true;
}

void syncSeriesOriginFromSlices(DicomSeries& series) {
  if (series.slices.empty()) return;
  const DicomSlice& first = series.slices.front();
  if (first.hasImagePosition) {
    for (int i = 0; i < 3; ++i) series.origin[i] = first.imagePosition[i];
    series.hasOrigin = true;
  }
  if (series.slices.size() >= 2) {
    std::vector<double> deltas;
    deltas.reserve(series.slices.size() - 1);
    for (std::size_t i = 1; i < series.slices.size(); ++i) {
      const double d = std::fabs(series.slices[i].position - series.slices[i - 1].position);
      if (d > 0.001) deltas.push_back(d);
    }
    if (!deltas.empty()) {
      const std::size_t mid = deltas.size() / 2;
      std::nth_element(deltas.begin(), deltas.begin() + static_cast<std::ptrdiff_t>(mid),
                       deltas.end());
      series.sliceSpacing = deltas[mid];
    }
  }
}

static void seriesUnitNormal(const DicomSeries& series, double normal[3]) {
  if (series.hasOrientation) {
    const double* r = series.rowDirection;
    const double* c = series.columnDirection;
    normal[0] = r[1] * c[2] - r[2] * c[1];
    normal[1] = r[2] * c[0] - r[0] * c[2];
    normal[2] = r[0] * c[1] - r[1] * c[0];
    const double len = std::sqrt(normal[0] * normal[0] + normal[1] * normal[1] + normal[2] * normal[2]);
    if (len > 1e-9) {
      normal[0] /= len;
      normal[1] /= len;
      normal[2] /= len;
      return;
    }
  }
  normal[0] = 0.0;
  normal[1] = 0.0;
  normal[2] = 1.0;
}

bool sliceCenterMm(const DicomSeries& series, int sliceIndex, double outMm[3]) {
  if (series.slices.empty()) return false;
  const int idx = std::clamp(sliceIndex, 0, static_cast<int>(series.slices.size()) - 1);
  const DicomSlice& s = series.slices[static_cast<std::size_t>(idx)];
  const double sx = series.columnSpacing > 0.0 ? series.columnSpacing : 1.0;
  const double sy = series.pixelSpacing > 0.0 ? series.pixelSpacing : 1.0;
  const double halfW = std::max(series.width, 0) * 0.5 * sx;
  const double halfH = std::max(series.height, 0) * 0.5 * sy;
  if (s.hasImagePosition) {
    for (int i = 0; i < 3; ++i) {
      outMm[i] = s.imagePosition[i] + series.rowDirection[i] * halfW +
                 series.columnDirection[i] * halfH;
    }
    return true;
  }
  double normal[3];
  seriesUnitNormal(series, normal);
  const double sz = series.sliceSpacing > 0.001 ? series.sliceSpacing
                    : (series.sliceThickness > 0.001 ? series.sliceThickness : 1.0);
  for (int i = 0; i < 3; ++i) {
    outMm[i] = series.origin[i] + series.rowDirection[i] * halfW +
               series.columnDirection[i] * halfH + normal[i] * (static_cast<double>(idx) * sz);
  }
  return true;
}

int closestSliceIndexByPositionMm(const DicomSeries& series, const double pointMm[3]) {
  const int count = static_cast<int>(series.slices.size());
  if (count <= 1) return 0;
  double normal[3];
  seriesUnitNormal(series, normal);
  const double targetPos = pointMm[0] * normal[0] + pointMm[1] * normal[1] + pointMm[2] * normal[2];
  bool anyHasIpp = false;
  for (const DicomSlice& s : series.slices) {
    if (s.hasImagePosition) {
      anyHasIpp = true;
      break;
    }
  }
  int bestIdx = 0;
  double bestDist = 1e30;
  for (int i = 0; i < count; ++i) {
    const DicomSlice& s = series.slices[static_cast<std::size_t>(i)];
    const double pos = s.hasImagePosition
                           ? (s.imagePosition[0] * normal[0] + s.imagePosition[1] * normal[1] +
                              s.imagePosition[2] * normal[2])
                           : (anyHasIpp ? s.position : s.position);
    const double dist = std::fabs(pos - targetPos);
    if (dist < bestDist) {
      bestDist = dist;
      bestIdx = i;
    }
  }
  return bestIdx;
}

}  // namespace pet
