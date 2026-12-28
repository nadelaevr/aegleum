// Минимальный ZIP-ридер для «перетащил архив — открыл исследование».
// Нужен только центральный каталог и stored/deflate: остальное (шифрование,
// zip64, LZMA) честно отвергаем, чтобы не открывать половину архива молча.

#include "zip_extract.hpp"
#include "inflate.hpp"

#include <cstring>
#include <filesystem>
#include <fstream>
#include <system_error>

namespace pet {
namespace {

namespace fs = std::filesystem;

std::uint16_t read16(const std::uint8_t* p) {
  return static_cast<std::uint16_t>(p[0] | (p[1] << 8));
}
std::uint32_t read32(const std::uint8_t* p) {
  return static_cast<std::uint32_t>(p[0]) | (static_cast<std::uint32_t>(p[1]) << 8) |
         (static_cast<std::uint32_t>(p[2]) << 16) | (static_cast<std::uint32_t>(p[3]) << 24);
}


// Путь из UTF-8 без исключений. На Windows (libc++) fs::u8path бросает
// std::runtime_error("locale not supported") на байтах, которые не являются
// корректным UTF-8, и необработанное исключение в рабочем потоке валит
// весь просмотрщик.
fs::path pathFromUtf8(const std::string& text) {
  try {
    return fs::u8path(text);
  } catch (...) {
    return fs::path(text);
  }
}

bool validUtf8(const std::string& text) {
  std::size_t i = 0;
  while (i < text.size()) {
    const unsigned char c = static_cast<unsigned char>(text[i]);
    std::size_t more = 0;
    std::uint32_t cp = 0;
    if (c < 0x80) { ++i; continue; }
    else if ((c & 0xE0) == 0xC0) { more = 1; cp = c & 0x1F; }
    else if ((c & 0xF0) == 0xE0) { more = 2; cp = c & 0x0F; }
    else if ((c & 0xF8) == 0xF0) { more = 3; cp = c & 0x07; }
    else return false;
    if (i + more >= text.size()) return false;
    for (std::size_t k = 1; k <= more; ++k) {
      const unsigned char cc = static_cast<unsigned char>(text[i + k]);
      if ((cc & 0xC0) != 0x80) return false;
      cp = (cp << 6) | (cc & 0x3F);
    }
    if ((more == 1 && cp < 0x80) || (more == 2 && cp < 0x800) || (more == 3 && cp < 0x10000) ||
        cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF))
      return false;
    i += more + 1;
  }
  return true;
}

void appendUtf8(std::string& out, std::uint32_t cp) {
  if (cp < 0x80) {
    out.push_back(static_cast<char>(cp));
  } else if (cp < 0x800) {
    out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
    out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
  } else {
    out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
    out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
  }
}

// CP866 0x80..0xFF.
const std::uint16_t kCp866[128] = {
    0x0410,0x0411,0x0412,0x0413,0x0414,0x0415,0x0416,0x0417,0x0418,0x0419,0x041A,0x041B,0x041C,0x041D,0x041E,0x041F,
    0x0420,0x0421,0x0422,0x0423,0x0424,0x0425,0x0426,0x0427,0x0428,0x0429,0x042A,0x042B,0x042C,0x042D,0x042E,0x042F,
    0x0430,0x0431,0x0432,0x0433,0x0434,0x0435,0x0436,0x0437,0x0438,0x0439,0x043A,0x043B,0x043C,0x043D,0x043E,0x043F,
    0x2591,0x2592,0x2593,0x2502,0x2524,0x2561,0x2562,0x2556,0x2555,0x2563,0x2551,0x2557,0x255D,0x255C,0x255B,0x2510,
    0x2514,0x2534,0x252C,0x251C,0x2500,0x253C,0x255E,0x255F,0x255A,0x2554,0x2569,0x2566,0x2560,0x2550,0x256C,0x2567,
    0x2568,0x2564,0x2565,0x2559,0x2558,0x2552,0x2553,0x256B,0x256A,0x2518,0x250C,0x2588,0x2584,0x258C,0x2590,0x2580,
    0x0440,0x0441,0x0442,0x0443,0x0444,0x0445,0x0446,0x0447,0x0448,0x0449,0x044A,0x044B,0x044C,0x044D,0x044E,0x044F,
    0x0401,0x0451,0x0404,0x0454,0x0407,0x0457,0x040E,0x045E,0x00B0,0x2219,0x00B7,0x221A,0x2116,0x00A4,0x25A0,0x00A0};

// CP1251 0x80..0xFF (0 — не определено).
const std::uint16_t kCp1251[128] = {
    0x0402,0x0403,0x201A,0x0453,0x201E,0x2026,0x2020,0x2021,0x20AC,0x2030,0x0409,0x2039,0x040A,0x040C,0x040B,0x040F,
    0x0452,0x2018,0x2019,0x201C,0x201D,0x2022,0x2013,0x2014,0x0000,0x2122,0x0459,0x203A,0x045A,0x045C,0x045B,0x045F,
    0x00A0,0x040E,0x045E,0x0408,0x00A4,0x0490,0x00A6,0x00A7,0x0401,0x00A9,0x0404,0x00AB,0x00AC,0x00AD,0x00AE,0x0407,
    0x00B0,0x00B1,0x0406,0x0456,0x0491,0x00B5,0x00B6,0x00B7,0x0451,0x2116,0x0454,0x00BB,0x0458,0x0405,0x0455,0x0457,
    0x0410,0x0411,0x0412,0x0413,0x0414,0x0415,0x0416,0x0417,0x0418,0x0419,0x041A,0x041B,0x041C,0x041D,0x041E,0x041F,
    0x0420,0x0421,0x0422,0x0423,0x0424,0x0425,0x0426,0x0427,0x0428,0x0429,0x042A,0x042B,0x042C,0x042D,0x042E,0x042F,
    0x0430,0x0431,0x0432,0x0433,0x0434,0x0435,0x0436,0x0437,0x0438,0x0439,0x043A,0x043B,0x043C,0x043D,0x043E,0x043F,
    0x0440,0x0441,0x0442,0x0443,0x0444,0x0445,0x0446,0x0447,0x0448,0x0449,0x044A,0x044B,0x044C,0x044D,0x044E,0x044F};

std::string decodeLegacy(const std::string& raw, const std::uint16_t* table) {
  std::string out;
  out.reserve(raw.size() * 2);
  for (unsigned char c : raw) {
    if (c < 0x80) { out.push_back(static_cast<char>(c)); continue; }
    std::uint32_t cp = table[c - 0x80];
    if (cp == 0) cp = 0xFFFD;
    appendUtf8(out, cp);
  }
  return out;
}

// Имя файла внутри zip: бит 11 флагов — UTF-8. Иначе обычно OEM-кодировка
// DOS (CP866 на русской Windows: так пишут Проводник, WinRAR, архивы с
// дисков исследований), реже CP1251. Результат всегда корректный UTF-8.
std::string zipEntryNameUtf8(const std::string& raw, std::uint16_t flags) {
  if ((flags & 0x0800u) != 0 || validUtf8(raw)) {
    if (validUtf8(raw)) return raw;
  }
  // CP866: буквы 0x80..0xAF и 0xE0..0xEF, Ё/ё = 0xF0/0xF1; 0xB0..0xDF —
  // псевдографика. CP1251: буквы 0xC0..0xFF. Если есть байты 0x80..0xAF —
  // это CP866; если есть псевдографический диапазон или 0xF2..0xFF — CP1251.
  bool high = false;
  bool oemLetters = false;
  bool ansiOnly = false;
  for (unsigned char c : raw) {
    if (c < 0x80) continue;
    high = true;
    if (c >= 0x80 && c <= 0xAF) oemLetters = true;
    if ((c >= 0xB0 && c <= 0xDF) || c >= 0xF2) ansiOnly = true;
  }
  if (!high) return raw;
  if (oemLetters) return decodeLegacy(raw, kCp866);
  if (ansiOnly) return decodeLegacy(raw, kCp1251);
  // Только 0xE0..0xF1: неоднозначно, берём CP866 (обычный вариант Windows).
  return decodeLegacy(raw, kCp866);
}

// Безопасный относительный путь: ни диска, ни выхода вверх.
bool safeName(const std::string& raw, std::string& out) {
  std::string name;
  name.reserve(raw.size());
  for (char c : raw) name.push_back(c == '\\' ? '/' : c);
  if (name.empty() || name[0] == '/') return false;
  if (name.size() > 1 && name[1] == ':') return false;
  std::string clean;
  std::size_t start = 0;
  while (start <= name.size()) {
    const std::size_t slash = name.find('/', start);
    const std::string part =
        name.substr(start, slash == std::string::npos ? std::string::npos : slash - start);
    if (part == "..") return false;
    if (!part.empty() && part != ".") {
      if (!clean.empty()) clean.push_back('/');
      clean += part;
    }
    if (slash == std::string::npos) break;
    start = slash + 1;
  }
  if (clean.empty()) return false;
  out = clean;
  return true;
}

}  // namespace

int extractZip(const std::uint8_t* data, std::size_t size, const std::string& targetFolder,
               std::string& error, ZipProgress progress) {
  error.clear();
  if (!data || size < 22) {
    error = "архив пуст или слишком мал";
    return -1;
  }
  // End of central directory: ищем с конца, комментарий бывает до 64 КБ.
  std::size_t eocd = std::string::npos;
  const std::size_t limit = size > 65557 ? size - 65557 : 0;
  for (std::size_t at = size - 22;; --at) {
    if (read32(data + at) == 0x06054b50u) {
      eocd = at;
      break;
    }
    if (at == limit) break;
  }
  if (eocd == std::string::npos) {
    error = "не zip-архив: нет центрального каталога";
    return -1;
  }
  const std::uint16_t count = read16(data + eocd + 10);
  const std::uint32_t directoryOffset = read32(data + eocd + 16);
  if (count == 0xffff || directoryOffset == 0xffffffffu) {
    error = "zip64 не поддерживается";
    return -1;
  }
  std::error_code code;
  fs::create_directories(pathFromUtf8(targetFolder), code);
  if (code) {
    error = "не создать папку: " + code.message();
    return -1;
  }
  int written = 0;
  std::size_t at = directoryOffset;
  for (std::uint16_t entry = 0; entry < count; ++entry) {
    if (progress) progress(entry, count);
    if (at + 46 > size || read32(data + at) != 0x02014b50u) {
      error = "повреждён центральный каталог";
      return -1;
    }
    const std::uint16_t flags = read16(data + at + 8);
    const std::uint16_t method = read16(data + at + 10);
    const std::uint32_t compressed = read32(data + at + 20);
    const std::uint32_t uncompressed = read32(data + at + 24);
    const std::uint16_t nameLength = read16(data + at + 28);
    const std::uint16_t extraLength = read16(data + at + 30);
    const std::uint16_t commentLength = read16(data + at + 32);
    const std::uint32_t localOffset = read32(data + at + 42);
    if (at + 46 + nameLength > size) {
      error = "повреждён центральный каталог";
      return -1;
    }
    const std::string rawName = zipEntryNameUtf8(
        std::string(reinterpret_cast<const char*>(data + at + 46), nameLength), flags);
    at += 46u + nameLength + extraLength + commentLength;
    if (!rawName.empty() && rawName.back() == '/') continue;
    std::string name;
    if (!safeName(rawName, name)) {
      error = "опасный путь в архиве: " + rawName;
      return -1;
    }
    if (flags & 0x0001u) {
      error = "зашифрованный архив не поддерживается";
      return -1;
    }
    if (method != 0 && method != 8) {
      error = "метод сжатия " + std::to_string(method) + " не поддерживается";
      return -1;
    }
    if (localOffset + 30 > size || read32(data + localOffset) != 0x04034b50u) {
      error = "повреждён локальный заголовок";
      return -1;
    }
    const std::uint16_t localName = read16(data + localOffset + 26);
    const std::uint16_t localExtra = read16(data + localOffset + 28);
    const std::size_t dataStart = static_cast<std::size_t>(localOffset) + 30 + localName + localExtra;
    if (dataStart + compressed > size) {
      error = "файл в архиве обрезан";
      return -1;
    }
    std::vector<std::uint8_t> payload;
    if (method == 0) {
      payload.assign(data + dataStart, data + dataStart + compressed);
    } else {
      std::string inflateError;
      if (!zlibInflate(data + dataStart, compressed, payload, inflateError)) {
        error = "deflate: " + inflateError;
        return -1;
      }
    }
    if (uncompressed != 0 && payload.size() != uncompressed) {
      error = "размер после распаковки не совпал: " + name;
      return -1;
    }
    const fs::path target = pathFromUtf8(targetFolder) / pathFromUtf8(name);
    fs::create_directories(target.parent_path(), code);
    if (code) {
      error = "не создать папку: " + code.message();
      return -1;
    }
    std::ofstream out(target, std::ios::binary | std::ios::trunc);
    if (!out) {
      error = "не записать файл: " + name;
      return -1;
    }
    out.write(reinterpret_cast<const char*>(payload.data()),
              static_cast<std::streamsize>(payload.size()));
    if (!out) {
      error = "не записать файл: " + name;
      return -1;
    }
    ++written;
  }
  if (progress) progress(count, count);
  if (written == 0) {
    error = "в архиве нет файлов";
    return -1;
  }
  return written;
}

int extractZip(const std::string& archivePath, const std::string& targetFolder,
               std::string& error, ZipProgress progress) {
  std::ifstream in(pathFromUtf8(archivePath), std::ios::binary);
  if (!in) {
    error = "не открыть архив";
    return -1;
  }
  in.seekg(0, std::ios::end);
  const std::streamoff length = in.tellg();
  if (length <= 0 || length > (2ll << 30)) {
    error = "архив пуст или больше 2 ГБ";
    return -1;
  }
  in.seekg(0, std::ios::beg);
  std::vector<std::uint8_t> bytes(static_cast<std::size_t>(length));
  in.read(reinterpret_cast<char*>(bytes.data()), length);
  if (!in) {
    error = "не прочитать архив";
    return -1;
  }
  return extractZip(bytes.data(), bytes.size(), targetFolder, error, std::move(progress));
}

}  // namespace pet

// ---------------------------------------------------------------------------
// Потоковая распаковка DICOM из архива.
//
// Отличие от extractZip: архив не читается целиком в память, а центральный
// каталог подтягивается с диска; каждый файл распаковывается отдельным
// потоком и сразу проверяется на DICM. Посторонние файлы (снимки, PDF,
// отчёты) не распаковываются вовсе — именно они и делали открытие архива
// медленным.

#include <atomic>
#include <cctype>
#include <chrono>
#include <thread>

namespace pet {
namespace {

struct StreamEntry {
  std::string name;
  std::uint16_t flags = 0;
  std::uint16_t method = 0;
  std::uint64_t compressed = 0;
  std::uint64_t uncompressed = 0;
  std::uint64_t offset = 0;
};

bool hasSuffix(const std::string& text, const char* suffix) {
  const std::size_t length = std::strlen(suffix);
  if (text.size() < length) return false;
  for (std::size_t i = 0; i < length; ++i) {
    const char a = static_cast<char>(std::tolower(static_cast<unsigned char>(text[text.size() - length + i])));
    const char b = static_cast<char>(std::tolower(static_cast<unsigned char>(suffix[i])));
    if (a != b) return false;
  }
  return true;
}

// Явно не DICOM: такие файлы даже не распаковываем.
bool obviouslyNotDicom(const std::string& name) {
  static const char* kSkip[] = {
      ".jpg", ".jpeg", ".png", ".bmp", ".gif", ".tif", ".tiff", ".pdf", ".txt",
      ".xml", ".html", ".htm", ".json", ".csv", ".zip", ".gz", ".tar", ".7z",
      ".exe", ".dll", ".doc", ".docx", ".xls", ".xlsx", ".ppt", ".pptx", ".nii",
      ".mp4", ".avi", ".mov", ".mkv", ".ini", ".log", ".url", ".lnk", ".js", ".css"};
  for (const char* suffix : kSkip) {
    if (hasSuffix(name, suffix)) return true;
  }
  return false;
}

bool looksLikeDicomFile(const std::string& name, const std::vector<std::uint8_t>& bytes) {
  if (bytes.size() >= 132 && std::memcmp(bytes.data() + 128, "DICM", 4) == 0) return true;
  // Часть архивов содержит файлы без преамбулы: верим расширению.
  return hasSuffix(name, ".dcm") || hasSuffix(name, ".dicom") || hasSuffix(name, ".ima");
}

}  // namespace

int extractZipStreaming(const std::string& archivePath, const std::string& targetFolder,
                        std::string& error, ZipStreamProgress progress,
                        ZipStreamSummary* summary, const std::atomic<bool>* cancel,
                        int threads) {
  error.clear();
  if (summary) *summary = ZipStreamSummary{};
  std::ifstream in(pathFromUtf8(archivePath), std::ios::binary);
  if (!in) {
    error = "не открыть архив";
    return -1;
  }
  in.seekg(0, std::ios::end);
  const std::streamoff length = in.tellg();
  if (length < 22) {
    error = "архив пуст или слишком мал";
    return -1;
  }
  const std::uint64_t fileSize = static_cast<std::uint64_t>(length);
  // End of central directory: читаем только хвост (комментарий до 64 КБ).
  const std::uint64_t tailSize = std::min<std::uint64_t>(fileSize, 65557);
  std::vector<std::uint8_t> tail(static_cast<std::size_t>(tailSize));
  in.seekg(static_cast<std::streamoff>(fileSize - tailSize), std::ios::beg);
  in.read(reinterpret_cast<char*>(tail.data()), static_cast<std::streamsize>(tail.size()));
  if (!in) {
    error = "не прочитать хвост архива";
    return -1;
  }
  std::size_t eocd = std::string::npos;
  for (std::size_t at = tail.size(); at-- > 0;) {
    if (at + 22 <= tail.size() && read32(tail.data() + at) == 0x06054b50u) {
      eocd = at;
      break;
    }
  }
  if (eocd == std::string::npos) {
    error = "не zip-архив: нет центрального каталога";
    return -1;
  }
  const std::uint16_t count = read16(tail.data() + eocd + 10);
  const std::uint32_t cdSize = read32(tail.data() + eocd + 12);
  const std::uint32_t cdOffset = read32(tail.data() + eocd + 16);
  if (count == 0xFFFF || cdOffset == 0xFFFFFFFFu) {
    error = "zip64 не поддерживается";
    return -1;
  }
  if (static_cast<std::uint64_t>(cdOffset) + cdSize > fileSize) {
    error = "повреждён центральный каталог";
    return -1;
  }
  std::vector<std::uint8_t> directory(cdSize);
  in.seekg(static_cast<std::streamoff>(cdOffset), std::ios::beg);
  if (cdSize > 0) {
    in.read(reinterpret_cast<char*>(directory.data()), static_cast<std::streamsize>(directory.size()));
    if (!in) {
      error = "не прочитать центральный каталог";
      return -1;
    }
  }

  std::vector<StreamEntry> entries;
  entries.reserve(count);
  std::uint64_t totalBytes = 0;
  std::size_t at = 0;
  for (std::uint16_t index = 0; index < count; ++index) {
    if (at + 46 > directory.size() || read32(directory.data() + at) != 0x02014b50u) {
      error = "повреждён центральный каталог";
      return -1;
    }
    const std::uint16_t flags = read16(directory.data() + at + 8);
    const std::uint16_t method = read16(directory.data() + at + 10);
    const std::uint32_t compressed = read32(directory.data() + at + 20);
    const std::uint32_t uncompressed = read32(directory.data() + at + 24);
    const std::uint16_t nameLength = read16(directory.data() + at + 28);
    const std::uint16_t extraLength = read16(directory.data() + at + 30);
    const std::uint16_t commentLength = read16(directory.data() + at + 32);
    const std::uint32_t localOffset = read32(directory.data() + at + 42);
    if (at + 46 + nameLength > directory.size()) {
      error = "повреждён центральный каталог";
      return -1;
    }
    const std::string name = zipEntryNameUtf8(
        std::string(reinterpret_cast<const char*>(directory.data() + at + 46), nameLength), flags);
    at += 46u + nameLength + extraLength + commentLength;
    if (name.empty() || name.back() == '/' || name.back() == '\\') continue;
    if (flags & 0x0001u) continue;  // шифрование
    if (method != 0 && method != 8) continue;
    if (obviouslyNotDicom(name)) continue;
    if (compressed > (512ull << 20)) continue;
    StreamEntry entry;
    entry.name = name;
    entry.flags = flags;
    entry.method = method;
    entry.compressed = compressed;
    entry.uncompressed = uncompressed;
    entry.offset = localOffset;
    entries.push_back(entry);
    totalBytes += compressed;
  }

  std::error_code code;
  fs::create_directories(pathFromUtf8(targetFolder), code);
  if (code) {
    error = "не создать папку: " + code.message();
    return -1;
  }

  std::atomic<std::size_t> next{0};
  std::atomic<std::uint64_t> doneBytes{0};
  std::atomic<int> doneFiles{0};
  std::atomic<int> written{0};
  std::atomic<int> skipped{0};
  std::atomic<int> failed{0};
  std::atomic<bool> stop{false};
  const int totalFiles = static_cast<int>(entries.size());

  auto workerBody = [&]() {
    std::ifstream stream(pathFromUtf8(archivePath), std::ios::binary);
    if (!stream) {
      stop.store(true);
      return;
    }
    while (!stop.load()) {
      if (cancel != nullptr && cancel->load()) {
        stop.store(true);
        break;
      }
      const std::size_t index = next.fetch_add(1);
      if (index >= entries.size()) break;
      const StreamEntry& entry = entries[index];
      std::uint8_t header[30]{};
      stream.seekg(static_cast<std::streamoff>(entry.offset), std::ios::beg);
      stream.read(reinterpret_cast<char*>(header), sizeof(header));
      if (!stream || read32(header) != 0x04034b50u) {
        failed.fetch_add(1);
        doneBytes.fetch_add(entry.compressed);
        doneFiles.fetch_add(1);
        continue;
      }
      const std::uint16_t nameLength = read16(header + 26);
      const std::uint16_t extraLength = read16(header + 28);
      const std::uint64_t dataStart = entry.offset + 30 + nameLength + extraLength;
      if (dataStart + entry.compressed > fileSize) {
        failed.fetch_add(1);
        doneBytes.fetch_add(entry.compressed);
        doneFiles.fetch_add(1);
        continue;
      }
      std::vector<std::uint8_t> packed(static_cast<std::size_t>(entry.compressed));
      stream.seekg(static_cast<std::streamoff>(dataStart), std::ios::beg);
      if (entry.compressed > 0) {
        stream.read(reinterpret_cast<char*>(packed.data()),
                    static_cast<std::streamsize>(packed.size()));
      }
      if (!stream) {
        failed.fetch_add(1);
        doneBytes.fetch_add(entry.compressed);
        doneFiles.fetch_add(1);
        continue;
      }
      std::vector<std::uint8_t> payload;
      if (entry.method == 0) {
        payload = std::move(packed);
      } else {
        std::string inflateError;
        if (!zlibInflate(packed.data(), packed.size(), payload, inflateError)) {
          failed.fetch_add(1);
          doneBytes.fetch_add(entry.compressed);
          doneFiles.fetch_add(1);
          continue;
        }
      }
      if (!looksLikeDicomFile(entry.name, payload)) {
        skipped.fetch_add(1);
        doneBytes.fetch_add(entry.compressed);
        doneFiles.fetch_add(1);
        continue;
      }
      std::string relative;
      if (!safeName(entry.name, relative)) {
        failed.fetch_add(1);
        doneBytes.fetch_add(entry.compressed);
        doneFiles.fetch_add(1);
        continue;
      }
      const fs::path target = pathFromUtf8(targetFolder) / pathFromUtf8(relative);
      std::error_code dirCode;
      fs::create_directories(target.parent_path(), dirCode);
      std::ofstream out(target, std::ios::binary | std::ios::trunc);
      if (out) {
        out.write(reinterpret_cast<const char*>(payload.data()),
                  static_cast<std::streamsize>(payload.size()));
      }
      if (!out) {
        failed.fetch_add(1);
      } else {
        written.fetch_add(1);
      }
      doneBytes.fetch_add(entry.compressed);
      doneFiles.fetch_add(1);
    }
  };
  // Необработанное исключение в std::thread — это std::terminate и падение
  // всего просмотрщика, поэтому поток гасим сам и помечаем остановку.
  auto worker = [&]() {
    try {
      workerBody();
    } catch (...) {
      stop.store(true);
      failed.fetch_add(1);
    }
  };

  if (entries.empty()) {
    error = "в архиве нет файлов, похожих на DICOM";
    return -1;
  }
  int workerCount = threads > 0 ? threads : 4;
  workerCount = std::max(1, std::min(workerCount, totalFiles));
  std::vector<std::thread> workers;
  workers.reserve(static_cast<std::size_t>(workerCount));
  for (int i = 0; i < workerCount; ++i) workers.emplace_back(worker);
  while (true) {
    const int done = doneFiles.load();
    if (progress.onProgress) {
      progress.onProgress(doneBytes.load(), totalBytes, done, totalFiles);
    }
    if (done >= totalFiles || stop.load()) break;
    std::this_thread::sleep_for(std::chrono::milliseconds(60));
  }
  for (std::thread& thread : workers) thread.join();
  if (progress.onProgress) {
    progress.onProgress(doneBytes.load(), totalBytes, doneFiles.load(), totalFiles);
  }
  if (summary) {
    summary->written = written.load();
    summary->skipped = skipped.load();
    summary->failed = failed.load();
  }
  if (cancel != nullptr && cancel->load()) {
    error = "распаковка отменена";
    return -1;
  }
  if (written.load() == 0) {
    error = failed.load() > 0 ? "не удалось распаковать DICOM из архива"
                              : "в архиве нет DICOM-файлов";
    return -1;
  }
  return written.load();
}

}  // namespace pet
