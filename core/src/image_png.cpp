#include "image_png.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace pet {
namespace {

std::FILE* openUtf8File(const std::string& path, const char* mode) {
#ifdef _WIN32
  const int wLen = MultiByteToWideChar(CP_UTF8, 0, path.c_str(), -1, nullptr, 0);
  if (wLen <= 0) return nullptr;
  std::wstring wPath(static_cast<std::size_t>(wLen), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, path.c_str(), -1, wPath.data(), wLen);
  if (!wPath.empty() && wPath.back() == L'\0') wPath.pop_back();
  std::wstring wMode;
  for (const char* p = mode; p && *p; ++p) wMode.push_back(static_cast<wchar_t>(*p));
  return _wfopen(wPath.c_str(), wMode.c_str());
#else
  return std::fopen(path.c_str(), mode);
#endif
}

const std::uint8_t kSignature[8] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};

std::uint32_t crc32Of(const std::uint8_t* data, std::size_t length) {
  static std::uint32_t table[256];
  static bool ready = false;
  if (!ready) {
    for (std::uint32_t i = 0; i < 256; ++i) {
      std::uint32_t value = i;
      for (int bit = 0; bit < 8; ++bit) {
        value = (value & 1u) ? (0xEDB88320u ^ (value >> 1)) : (value >> 1);
      }
      table[i] = value;
    }
    ready = true;
  }
  std::uint32_t crc = 0xFFFFFFFFu;
  for (std::size_t i = 0; i < length; ++i) {
    crc = table[(crc ^ data[i]) & 0xFFu] ^ (crc >> 8);
  }
  return crc ^ 0xFFFFFFFFu;
}

std::uint32_t adler32Of(const std::uint8_t* data, std::size_t length) {
  std::uint32_t a = 1;
  std::uint32_t b = 0;
  for (std::size_t i = 0; i < length; ++i) {
    a = (a + data[i]) % 65521u;
    b = (b + a) % 65521u;
  }
  return (b << 16) | a;
}

void putU32(std::vector<std::uint8_t>& out, std::uint32_t value) {
  out.push_back(static_cast<std::uint8_t>((value >> 24) & 0xFFu));
  out.push_back(static_cast<std::uint8_t>((value >> 16) & 0xFFu));
  out.push_back(static_cast<std::uint8_t>((value >> 8) & 0xFFu));
  out.push_back(static_cast<std::uint8_t>(value & 0xFFu));
}

std::uint32_t readU32(const std::uint8_t* data) {
  return (static_cast<std::uint32_t>(data[0]) << 24) |
         (static_cast<std::uint32_t>(data[1]) << 16) |
         (static_cast<std::uint32_t>(data[2]) << 8) | static_cast<std::uint32_t>(data[3]);
}

// Чанк PNG: длина, тип, данные, CRC по типу и данным.
void appendChunk(std::vector<std::uint8_t>& out, const char type[5],
                 const std::vector<std::uint8_t>& payload) {
  putU32(out, static_cast<std::uint32_t>(payload.size()));
  const std::size_t from = out.size();
  out.insert(out.end(), type, type + 4);
  out.insert(out.end(), payload.begin(), payload.end());
  const std::uint32_t crc = crc32Of(out.data() + from, out.size() - from);
  putU32(out, crc);
}

// zlib-поток из stored-блоков deflate: 0x78 0x01, блоки по 65535 байт,
// затем adler32 несжатых данных.
std::vector<std::uint8_t> zlibStored(const std::vector<std::uint8_t>& raw) {
  std::vector<std::uint8_t> out;
  out.reserve(raw.size() + raw.size() / 65535 * 5 + 16);
  out.push_back(0x78);
  out.push_back(0x01);
  std::size_t offset = 0;
  do {
    const std::size_t chunk = std::min<std::size_t>(65535, raw.size() - offset);
    const bool last = offset + chunk >= raw.size();
    out.push_back(last ? 1 : 0);
    const std::uint16_t len = static_cast<std::uint16_t>(chunk);
    const std::uint16_t nlen = static_cast<std::uint16_t>(~len);
    out.push_back(static_cast<std::uint8_t>(len & 0xFFu));
    out.push_back(static_cast<std::uint8_t>((len >> 8) & 0xFFu));
    out.push_back(static_cast<std::uint8_t>(nlen & 0xFFu));
    out.push_back(static_cast<std::uint8_t>((nlen >> 8) & 0xFFu));
    out.insert(out.end(), raw.begin() + static_cast<std::ptrdiff_t>(offset),
               raw.begin() + static_cast<std::ptrdiff_t>(offset + chunk));
    offset += chunk;
  } while (offset < raw.size());
  putU32(out, adler32Of(raw.data(), raw.size()));
  return out;
}

bool readFile(const std::string& path, std::vector<std::uint8_t>& data) {
  std::FILE* file = openUtf8File(path, "rb");
  if (file == nullptr) return false;
  std::fseek(file, 0, SEEK_END);
  const long size = std::ftell(file);
  std::fseek(file, 0, SEEK_SET);
  if (size < 0) {
    std::fclose(file);
    return false;
  }
  data.resize(static_cast<std::size_t>(size));
  const std::size_t read = std::fread(data.data(), 1, data.size(), file);
  std::fclose(file);
  return read == data.size();
}

}  // namespace

bool writePngRgba(const std::string& path, int width, int height,
                  const std::uint8_t* rgba) {
  if (path.empty() || width <= 0 || height <= 0 || rgba == nullptr) return false;
  if (width > 20000 || height > 20000) return false;

  // Строки с фильтром 0 (None): предсказание не нужно, данные и так несжатые.
  std::vector<std::uint8_t> raw;
  raw.reserve(static_cast<std::size_t>(height) * (static_cast<std::size_t>(width) * 4 + 1));
  for (int y = 0; y < height; ++y) {
    raw.push_back(0);
    const std::uint8_t* row = rgba + static_cast<std::size_t>(y) * width * 4;
    raw.insert(raw.end(), row, row + static_cast<std::size_t>(width) * 4);
  }

  std::vector<std::uint8_t> header;
  putU32(header, static_cast<std::uint32_t>(width));
  putU32(header, static_cast<std::uint32_t>(height));
  header.push_back(8);  // глубина цвета
  header.push_back(6);  // тип цвета: RGBA
  header.push_back(0);  // сжатие deflate
  header.push_back(0);  // фильтрация
  header.push_back(0);  // без чересстрочности

  std::vector<std::uint8_t> file;
  file.insert(file.end(), kSignature, kSignature + 8);
  appendChunk(file, "IHDR", header);
  appendChunk(file, "IDAT", zlibStored(raw));
  appendChunk(file, "IEND", {});

  std::FILE* out = openUtf8File(path, "wb");
  if (out == nullptr) return false;
  const std::size_t written = std::fwrite(file.data(), 1, file.size(), out);
  const bool ok = std::fclose(out) == 0 && written == file.size();
  return ok;
}

bool readPngRgba(const std::string& path, int& width, int& height,
                 std::vector<std::uint8_t>& rgba, std::string& error) {
  error.clear();
  width = 0;
  height = 0;
  rgba.clear();
  std::vector<std::uint8_t> file;
  if (!readFile(path, file)) {
    error = "файл не читается";
    return false;
  }
  if (file.size() < 8 || std::memcmp(file.data(), kSignature, 8) != 0) {
    error = "нет сигнатуры PNG";
    return false;
  }
  std::size_t pos = 8;
  std::vector<std::uint8_t> idat;
  bool sawHeader = false;
  bool sawEnd = false;
  while (pos + 12 <= file.size()) {
    const std::uint32_t length = readU32(file.data() + pos);
    if (pos + 12 + length > file.size()) {
      error = "чанк выходит за файл";
      return false;
    }
    const char* type = reinterpret_cast<const char*>(file.data() + pos + 4);
    const std::uint32_t expect = readU32(file.data() + pos + 8 + length);
    const std::uint32_t actual = crc32Of(file.data() + pos + 4, 4 + length);
    if (expect != actual) {
      error = std::string("CRC чанка ") + std::string(type, 4) + " не сходится";
      return false;
    }
    const std::uint8_t* payload = file.data() + pos + 8;
    if (std::memcmp(type, "IHDR", 4) == 0) {
      if (length != 13) {
        error = "IHDR неверной длины";
        return false;
      }
      width = static_cast<int>(readU32(payload));
      height = static_cast<int>(readU32(payload + 4));
      if (payload[8] != 8 || payload[9] != 6 || payload[10] != 0 || payload[11] != 0 ||
          payload[12] != 0) {
        error = "поддерживается только 8-битный RGBA без чересстрочности";
        return false;
      }
      sawHeader = true;
    } else if (std::memcmp(type, "IDAT", 4) == 0) {
      idat.insert(idat.end(), payload, payload + length);
    } else if (std::memcmp(type, "IEND", 4) == 0) {
      sawEnd = true;
      break;
    }
    pos += 12 + length;
  }
  if (!sawHeader || !sawEnd) {
    error = "нет IHDR или IEND";
    return false;
  }
  if (idat.size() < 6) {
    error = "пустой IDAT";
    return false;
  }
  if (idat[0] != 0x78) {
    error = "IDAT не похож на zlib";
    return false;
  }
  // Только stored-блоки: разбор без полноценного inflate.
  std::vector<std::uint8_t> raw;
  std::size_t at = 2;
  bool last = false;
  while (!last) {
    if (at + 5 > idat.size()) {
      error = "обрыв deflate-блока";
      return false;
    }
    const std::uint8_t header = idat[at];
    if ((header >> 1) & 0x03u) {
      error = "сжатый deflate-блок: этот файл писан не нами";
      return false;
    }
    last = (header & 1u) != 0;
    const std::uint16_t len = static_cast<std::uint16_t>(idat[at + 1]) |
                              static_cast<std::uint16_t>(idat[at + 2] << 8);
    const std::uint16_t nlen = static_cast<std::uint16_t>(idat[at + 3]) |
                               static_cast<std::uint16_t>(idat[at + 4] << 8);
    if (static_cast<std::uint16_t>(~len) != nlen) {
      error = "LEN/NLEN не сходятся";
      return false;
    }
    if (at + 5 + len > idat.size()) {
      error = "блок длиннее потока";
      return false;
    }
    raw.insert(raw.end(), idat.begin() + static_cast<std::ptrdiff_t>(at + 5),
               idat.begin() + static_cast<std::ptrdiff_t>(at + 5 + len));
    at += 5 + len;
  }
  if (at + 4 > idat.size()) {
    error = "нет adler32";
    return false;
  }
  const std::uint32_t expectAdler = readU32(idat.data() + at);
  if (expectAdler != adler32Of(raw.data(), raw.size())) {
    error = "adler32 не сходится";
    return false;
  }
  const std::size_t stride = static_cast<std::size_t>(width) * 4;
  if (raw.size() != static_cast<std::size_t>(height) * (stride + 1)) {
    error = "размер данных не совпал с width/height";
    return false;
  }
  rgba.resize(static_cast<std::size_t>(width) * height * 4);
  for (int y = 0; y < height; ++y) {
    const std::uint8_t filter = raw[static_cast<std::size_t>(y) * (stride + 1)];
    if (filter != 0) {
      error = "фильтр строки не поддерживается";
      return false;
    }
    std::memcpy(rgba.data() + static_cast<std::size_t>(y) * stride,
                raw.data() + static_cast<std::size_t>(y) * (stride + 1) + 1, stride);
  }
  return true;
}

}  // namespace pet
