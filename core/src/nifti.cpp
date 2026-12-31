#include "nifti.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>

#include "inflate.hpp"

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

// Заголовок NIfTI-1 всегда 348 байт; big-endian отличается порядком байт в
// поле sizeof_hdr, поэтому его и проверяем первым.
constexpr std::size_t kNiftiHeaderSize = 348;
constexpr std::size_t kNifti2HeaderSize = 540;

std::uint16_t readU16(const std::uint8_t* p, bool bigEndian) {
  const std::uint16_t a = p[0];
  const std::uint16_t b = p[1];
  return bigEndian ? static_cast<std::uint16_t>((a << 8) | b) : static_cast<std::uint16_t>((b << 8) | a);
}

std::uint32_t readU32(const std::uint8_t* p, bool bigEndian) {
  std::uint32_t value = 0;
  if (bigEndian) {
    for (int i = 0; i < 4; ++i) value = (value << 8) | p[i];
  } else {
    for (int i = 3; i >= 0; --i) value = (value << 8) | p[i];
  }
  return value;
}

float readF32(const std::uint8_t* p, bool bigEndian) {
  const std::uint32_t bits = readU32(p, bigEndian);
  float value = 0.0f;
  std::memcpy(&value, &bits, sizeof(value));
  return value;
}

double readValue(const std::uint8_t* p, int datatype, bool bigEndian, std::size_t bytesPerVoxel) {
  switch (datatype) {
    case 2:   // uint8
      return p[0];
    case 256:  // int8
      return static_cast<std::int8_t>(p[0]);
    case 4: {  // int16
      const std::uint16_t raw = readU16(p, bigEndian);
      return static_cast<std::int16_t>(raw);
    }
    case 512:  // uint16
      return readU16(p, bigEndian);
    case 8: {  // int32
      const std::uint32_t raw = readU32(p, bigEndian);
      return static_cast<std::int32_t>(raw);
    }
    case 768:  // uint32
      return static_cast<double>(readU32(p, bigEndian));
    case 16:  // float32
      return readF32(p, bigEndian);
    case 64: {  // float64
      const std::uint64_t raw = bigEndian
                                    ? (static_cast<std::uint64_t>(readU32(p, true)) << 32) |
                                          readU32(p + 4, true)
                                    : (static_cast<std::uint64_t>(readU32(p + 4, false)) << 32) |
                                          readU32(p, false);
      double value = 0.0;
      std::memcpy(&value, &raw, sizeof(value));
      return value;
    }
    default:
      break;
  }
  (void)bytesPerVoxel;
  return 0.0;
}

int datatypeBytes(int datatype) {
  switch (datatype) {
    case 2:
    case 256:
      return 1;
    case 4:
    case 512:
      return 2;
    case 8:
    case 768:
    case 16:
      return 4;
    case 64:
      return 8;
    default:
      return 0;
  }
}

// gzip: 10 байт заголовка плюс необязательные поля, дальше сырой deflate.
// zlibInflate понимает и «сырой» deflate по RFC 1951, и zlib-обёртку, поэтому
// gzip-контейнер нужно только распаковать по границе.
bool gunzip(const std::uint8_t* data, std::size_t size, std::vector<std::uint8_t>& out,
            std::string& error) {
  if (size < 18 || data[0] != 0x1F || data[1] != 0x8B) {
    error = "не gzip-поток";
    return false;
  }
  const std::uint8_t flags = data[3];
  std::size_t offset = 10;
  if (flags & 0x04) {  // FEXTRA
    if (offset + 2 > size) {
      error = "обрезанный gzip-заголовок";
      return false;
    }
    const std::size_t extra = data[offset] | (static_cast<std::size_t>(data[offset + 1]) << 8);
    offset += 2 + extra;
  }
  const auto skipZeroTerminated = [&]() {
    while (offset < size && data[offset] != 0) ++offset;
    if (offset < size) ++offset;
  };
  if (flags & 0x08) skipZeroTerminated();                 // FNAME
  if (flags & 0x10) skipZeroTerminated();                 // FCOMMENT
  if (flags & 0x02) offset += 2;                          // FHCRC
  if (offset >= size) {
    error = "gzip без данных";
    return false;
  }
  return zlibInflate(data + offset, size - offset, out, error);
}

}  // namespace

double NiftiVolume::voxelMm3() const {
  if (!valid()) return 0.0;
  // det(direction) для ортонормированных осей равен ±1 (π/2 повороты).
  double det = 0.0;
  det += direction[0][0] * (direction[1][1] * direction[2][2] - direction[1][2] * direction[2][1]);
  det -= direction[1][0] * (direction[0][1] * direction[2][2] - direction[0][2] * direction[2][1]);
  det += direction[2][0] * (direction[0][1] * direction[1][2] - direction[0][2] * direction[1][1]);
  const double volume = std::fabs(static_cast<double>(spacing[0]) *
                                  static_cast<double>(spacing[1]) *
                                  static_cast<double>(spacing[2]) * det);
  return volume > 0.0 ? volume : 0.0;
}

bool NiftiVolume::sampleMm(const double mm[3], double& value) const {
  if (!valid()) return false;
  double index[3] = {0.0, 0.0, 0.0};
  for (int axis = 0; axis < 3; ++axis) {
    const double spacingMm = std::max(1e-6, static_cast<double>(spacing[axis]));
    double along = 0.0;
    for (int component = 0; component < 3; ++component) {
      along += (mm[component] - static_cast<double>(origin[component])) *
               static_cast<double>(direction[axis][component]);
    }
    index[axis] = along / spacingMm;
  }
  return sampleIndex(index, value);
}

bool NiftiVolume::sampleIndex(const double index[3], double& value) const {
  if (!valid()) return false;
  int voxel[3] = {0, 0, 0};
  for (int axis = 0; axis < 3; ++axis) {
    if (index[axis] < -0.5 || index[axis] > static_cast<double>(dim[axis]) - 0.5) return false;
    voxel[axis] = std::clamp(static_cast<int>(std::llround(index[axis])), 0, dim[axis] - 1);
  }
  const int frame = std::clamp(activeFrame, 0, frames - 1);
  const std::size_t at = static_cast<std::size_t>(frame) * voxelCount() +
                         (static_cast<std::size_t>(voxel[2]) * static_cast<std::size_t>(dim[1]) +
                          static_cast<std::size_t>(voxel[1])) *
                             static_cast<std::size_t>(dim[0]) +
                         static_cast<std::size_t>(voxel[0]);
  if (at >= values.size()) return false;
  value = values[at];
  return true;
}

bool NiftiVolume::extractFrame(int frame, std::vector<float>& out) const {
  out.clear();
  if (!valid() || frame < 0 || frame >= frames) return false;
  const std::size_t count = voxelCount();
  const std::size_t base = static_cast<std::size_t>(frame) * count;
  out.assign(values.begin() + static_cast<std::ptrdiff_t>(base),
             values.begin() + static_cast<std::ptrdiff_t>(base + count));
  return true;
}

bool isNiftiPath(const std::string& path) {
  std::string lower = path;
  std::transform(lower.begin(), lower.end(), lower.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  const auto endsWith = [&](const char* suffix) {
    const std::size_t size = std::strlen(suffix);
    return lower.size() >= size && lower.compare(lower.size() - size, size, suffix) == 0;
  };
  return endsWith(".nii") || endsWith(".nii.gz");
}

bool parseNifti(const std::uint8_t* data, std::size_t size, NiftiVolume& volume,
                std::string& error) {
  volume = NiftiVolume();
  if (data == nullptr || size < kNiftiHeaderSize) {
    error = "файл короче заголовка NIfTI";
    return false;
  }
  bool bigEndian = false;
  const std::uint32_t headerSize = readU32(data, false);
  if (headerSize == kNiftiHeaderSize) {
    bigEndian = false;
  } else if (readU32(data, true) == kNiftiHeaderSize) {
    bigEndian = true;
  } else {
    error = "не NIfTI-1 (sizeof_hdr != 348)";
    return false;
  }

  const int dimCount = readU16(data + 40, bigEndian);
  int dim[8] = {0, 0, 0, 0, 0, 0, 0, 0};
  for (int i = 0; i < 8; ++i) dim[i] = static_cast<std::int16_t>(readU16(data + 40 + 2 * i, bigEndian));
  if (dimCount < 3 || dim[1] <= 0 || dim[2] <= 0 || dim[3] <= 0) {
    error = "некорректные размеры NIfTI";
    return false;
  }
  const int nFrames = (dimCount >= 4 && dim[4] > 1) ? dim[4] : 1;
  if (nFrames <= 0) {
    error = "некорректное число кадров NIfTI";
    return false;
  }
  const int datatype = readU16(data + 70, bigEndian);
  const int bytes = datatypeBytes(datatype);
  if (bytes == 0) {
    error = "неизвестный тип данных NIfTI";
    return false;
  }
  float pixdim[8] = {1, 1, 1, 1, 1, 1, 1, 1};
  for (int i = 0; i < 8; ++i) pixdim[i] = readF32(data + 76 + 4 * i, bigEndian);
  const float voxOffset = readF32(data + 108, bigEndian);
  const double slope = readF32(data + 112, bigEndian);
  const double intercept = readF32(data + 116, bigEndian);
  const int qformCode = static_cast<std::int16_t>(readU16(data + 252, bigEndian));
  const int sformCode = static_cast<std::int16_t>(readU16(data + 254, bigEndian));

  NiftiVolume parsed;
  parsed.dim[0] = dim[1];
  parsed.dim[1] = dim[2];
  parsed.dim[2] = dim[3];
  parsed.frames = nFrames;
  parsed.activeFrame = 0;
  {
    const float ts = pixdim[4];
    parsed.timeSpacing = (std::isfinite(ts) && std::fabs(ts) > 1e-12f) ? std::fabs(ts) : 1.0f;
  }
  for (int axis = 0; axis < 3; ++axis) {
    const float value = pixdim[axis + 1];
    parsed.spacing[axis] = (std::isfinite(value) && std::fabs(value) > 1e-6f) ? std::fabs(value) : 1.0f;
  }

  bool haveGeometry = false;
  if (sformCode > 0) {
    float rows[3][4] = {{0, 0, 0, 0}, {0, 0, 0, 0}, {0, 0, 0, 0}};
    for (int row = 0; row < 3; ++row) {
      for (int column = 0; column < 4; ++column) {
        rows[row][column] = readF32(data + 280 + (4 * row + column) * 4, bigEndian);
      }
    }
    // srow столбец axis — это направление оси axis, масштабированное шагом.
    for (int axis = 0; axis < 3; ++axis) {
      double length = 0.0;
      for (int component = 0; component < 3; ++component) {
        length += static_cast<double>(rows[component][axis]) * rows[component][axis];
      }
      length = std::sqrt(length);
      if (length < 1e-6) {
        // Вырожденная ось: доверяем pixdim и единичному направлению.
        parsed.direction[axis][0] = parsed.direction[axis][1] = parsed.direction[axis][2] = 0.0f;
        parsed.direction[axis][axis] = 1.0f;
        continue;
      }
      parsed.spacing[axis] = static_cast<float>(length);
      for (int component = 0; component < 3; ++component) {
        parsed.direction[axis][component] = static_cast<float>(rows[component][axis] / length);
      }
    }
    for (int component = 0; component < 3; ++component) {
      parsed.origin[component] = rows[component][3];
    }
    haveGeometry = true;
  }
  if (!haveGeometry && qformCode > 0) {
    // qform: кватернион (b,c,d) при a = sqrt(1-b²-c²-d²), qfac из pixdim[0].
    const double b = readF32(data + 256, bigEndian);
    const double c = readF32(data + 260, bigEndian);
    const double d = readF32(data + 264, bigEndian);
    const double aSquared = 1.0 - b * b - c * c - d * d;
    const double a = aSquared > 0.0 ? std::sqrt(aSquared) : 0.0;
    const double rotation[3][3] = {
        {a * a + b * b - c * c - d * d, 2.0 * (b * c - a * d), 2.0 * (b * d + a * c)},
        {2.0 * (b * c + a * d), a * a + c * c - b * b - d * d, 2.0 * (c * d - a * b)},
        {2.0 * (b * d - a * c), 2.0 * (c * d + a * b), a * a + d * d - c * c - b * b}};
    const double qfac = pixdim[0] < 0.0f ? -1.0 : 1.0;
    for (int axis = 0; axis < 3; ++axis) {
      const double step = axis == 2 ? parsed.spacing[2] * qfac : parsed.spacing[axis];
      for (int component = 0; component < 3; ++component) {
        parsed.direction[axis][component] =
            static_cast<float>(rotation[component][axis]);
      }
      if (axis == 2 && qfac < 0.0) {
        for (int component = 0; component < 3; ++component) {
          parsed.direction[2][component] = -parsed.direction[2][component];
        }
      }
      (void)step;
    }
    for (int component = 0; component < 3; ++component) {
      parsed.origin[component] = readF32(data + 268 + 4 * component, bigEndian);
    }
    haveGeometry = true;
  }
  if (!haveGeometry) {
    for (int axis = 0; axis < 3; ++axis) {
      parsed.direction[axis][0] = parsed.direction[axis][1] = parsed.direction[axis][2] = 0.0f;
      parsed.direction[axis][axis] = 1.0f;
    }
  }

  const std::size_t voxels = static_cast<std::size_t>(parsed.dim[0]) *
                             static_cast<std::size_t>(parsed.dim[1]) *
                             static_cast<std::size_t>(parsed.dim[2]);
  const std::size_t total = voxels * static_cast<std::size_t>(parsed.frames);
  const std::size_t dataOffset =
      static_cast<std::size_t>(std::max(0.0f, voxOffset)) > 0
          ? static_cast<std::size_t>(std::llround(voxOffset))
          : kNiftiHeaderSize;
  if (dataOffset > size) {
    error = "vox_offset за пределами файла";
    return false;
  }
  const std::size_t needed = total * static_cast<std::size_t>(bytes);
  if (dataOffset + needed > size) {
    error = "данные NIfTI обрезаны";
    return false;
  }

  parsed.values.resize(total);
  const std::uint8_t* voxelsData = data + dataOffset;
  float minimum = std::numeric_limits<float>::max();
  float maximum = std::numeric_limits<float>::lowest();
  const bool scale = slope != 0.0 && std::isfinite(slope);
  for (std::size_t i = 0; i < total; ++i) {
    double raw = readValue(voxelsData + i * static_cast<std::size_t>(bytes), datatype, bigEndian,
                           static_cast<std::size_t>(bytes));
    if (scale) raw = raw * slope + (std::isfinite(intercept) ? intercept : 0.0);
    const float value = static_cast<float>(raw);
    parsed.values[i] = value;
    if (std::isfinite(value)) {
      minimum = std::min(minimum, value);
      maximum = std::max(maximum, value);
    }
  }
  if (total == 0 || minimum > maximum) {
    error = "в NIfTI нет значений";
    return false;
  }
  parsed.minValue = minimum;
  parsed.maxValue = maximum;
  volume = std::move(parsed);
  return true;
}

bool loadNiftiFile(const std::string& path, NiftiVolume& volume, std::string& error) {
  std::vector<std::uint8_t> bytes;
#ifdef _WIN32
  const int wideLength = MultiByteToWideChar(CP_UTF8, 0, path.c_str(), -1, nullptr, 0);
  std::wstring widePath(static_cast<std::size_t>(std::max(1, wideLength)), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, path.c_str(), -1, widePath.data(), wideLength);
  if (!widePath.empty() && widePath.back() == L'\0') widePath.pop_back();
  FILE* file = _wfopen(widePath.c_str(), L"rb");
#else
  FILE* file = std::fopen(path.c_str(), "rb");
#endif
  if (file == nullptr) {
    error = "не удалось открыть " + path;
    return false;
  }
  std::fseek(file, 0, SEEK_END);
  const long size = std::ftell(file);
  std::fseek(file, 0, SEEK_SET);
  if (size > 0) {
    bytes.resize(static_cast<std::size_t>(size));
    const std::size_t got = std::fread(bytes.data(), 1, bytes.size(), file);
    bytes.resize(got);
  }
  std::fclose(file);
  if (bytes.size() < 2) {
    error = "файл пуст: " + path;
    return false;
  }

  std::vector<std::uint8_t> unpacked;
  const bool gzip = bytes[0] == 0x1F && bytes[1] == 0x8B;
  if (gzip) {
    std::string gzipError;
    if (!gunzip(bytes.data(), bytes.size(), unpacked, gzipError)) {
      error = "gzip: " + gzipError;
      return false;
    }
    return parseNifti(unpacked.data(), unpacked.size(), volume, error);
  }
  return parseNifti(bytes.data(), bytes.size(), volume, error);
}

bool saveNiftiFile(const std::string& path, const NiftiVolume& volume, std::string& error) {
  if (!volume.valid()) {
    error = "некорректный объём NIfTI для сохранения";
    return false;
  }
  std::uint8_t header[352];
  std::memset(header, 0, sizeof(header));
  auto writeU16 = [&](std::size_t off, std::uint16_t v) {
    header[off] = static_cast<std::uint8_t>(v & 0xFFu);
    header[off + 1] = static_cast<std::uint8_t>((v >> 8) & 0xFFu);
  };
  auto writeU32 = [&](std::size_t off, std::uint32_t v) {
    header[off] = static_cast<std::uint8_t>(v & 0xFFu);
    header[off + 1] = static_cast<std::uint8_t>((v >> 8) & 0xFFu);
    header[off + 2] = static_cast<std::uint8_t>((v >> 16) & 0xFFu);
    header[off + 3] = static_cast<std::uint8_t>((v >> 24) & 0xFFu);
  };
  auto writeF32 = [&](std::size_t off, float v) {
    std::uint32_t bits = 0;
    std::memcpy(&bits, &v, sizeof(bits));
    writeU32(off, bits);
  };

  writeU32(0, kNiftiHeaderSize);
  const std::uint16_t ndim = volume.frames > 1 ? 4u : 3u;
  writeU16(40, ndim);
  writeU16(42, static_cast<std::uint16_t>(volume.dim[0]));
  writeU16(44, static_cast<std::uint16_t>(volume.dim[1]));
  writeU16(46, static_cast<std::uint16_t>(volume.dim[2]));
  writeU16(48, static_cast<std::uint16_t>(volume.frames));
  writeU16(50, 1);
  writeU16(52, 1);
  writeU16(54, 1);
  writeU16(70, 16);   // DT_FLOAT32
  writeU16(72, 32);   // bitpix
  writeF32(76, 1.0f); // pixdim[0]
  writeF32(80, volume.spacing[0]);
  writeF32(84, volume.spacing[1]);
  writeF32(88, volume.spacing[2]);
  writeF32(92, volume.timeSpacing);
  writeF32(108, 352.0f); // vox_offset
  writeF32(112, 1.0f);   // scl_slope
  writeF32(116, 0.0f);   // scl_inter
  header[123] = 2;       // xyzt_units = mm
  writeU16(252, 0);      // qform_code
  writeU16(254, 1);      // sform_code = NIFTI_XFORM_SCANNER_ANAT
  for (int row = 0; row < 3; ++row) {
    for (int col = 0; col < 3; ++col) {
      const float val = volume.direction[col][row] * volume.spacing[col];
      writeF32(280 + static_cast<std::size_t>(4 * row + col) * 4, val);
    }
    writeF32(280 + static_cast<std::size_t>(4 * row + 3) * 4, volume.origin[row]);
  }
  header[344] = 'n';
  header[345] = '+';
  header[346] = '1';
  header[347] = '\0';

#ifdef _WIN32
  const int wideLength = MultiByteToWideChar(CP_UTF8, 0, path.c_str(), -1, nullptr, 0);
  std::wstring widePath(static_cast<std::size_t>(std::max(1, wideLength)), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, path.c_str(), -1, widePath.data(), wideLength);
  if (!widePath.empty() && widePath.back() == L'\0') widePath.pop_back();
  FILE* file = _wfopen(widePath.c_str(), L"wb");
#else
  FILE* file = std::fopen(path.c_str(), "wb");
#endif
  if (file == nullptr) {
    error = "не удалось создать " + path;
    return false;
  }
  const std::size_t voxCount = volume.values.size();
  const std::size_t payloadBytes = voxCount * sizeof(float);
  const bool wantGzip = path.size() >= 3 &&
                        (path[path.size() - 3] == '.') &&
                        (path[path.size() - 2] == 'g' || path[path.size() - 2] == 'G') &&
                        (path[path.size() - 1] == 'z' || path[path.size() - 1] == 'Z');
  bool writeOk = false;
  if (wantGzip) {
    // RFC 1952 gzip container with stored deflate blocks (zero external deps, 100% standard .nii.gz).
    static std::uint32_t crcTable[256];
    static bool crcReady = false;
    if (!crcReady) {
      for (std::uint32_t i = 0; i < 256; ++i) {
        std::uint32_t v = i;
        for (int b = 0; b < 8; ++b) v = (v & 1u) ? (0xEDB88320u ^ (v >> 1)) : (v >> 1);
        crcTable[i] = v;
      }
      crcReady = true;
    }
    auto updateCrc = [&](std::uint32_t crc, const std::uint8_t* p, std::size_t n) {
      for (std::size_t i = 0; i < n; ++i) crc = crcTable[(crc ^ p[i]) & 0xFFu] ^ (crc >> 8);
      return crc;
    };
    const std::uint8_t gzHdr[10] = {0x1F, 0x8B, 0x08, 0x00, 0, 0, 0, 0, 0x00, 0x03};
    writeOk = (std::fwrite(gzHdr, 1, sizeof(gzHdr), file) == sizeof(gzHdr));
    const std::size_t totalRaw = sizeof(header) + payloadBytes;
    const auto* voxBytes = reinterpret_cast<const std::uint8_t*>(volume.values.data());
    std::uint32_t crc = 0xFFFFFFFFu;
    std::size_t off = 0;
    while (writeOk && off < totalRaw) {
      const std::size_t chunk = std::min<std::size_t>(65535u, totalRaw - off);
      const bool last = (off + chunk >= totalRaw);
      const std::uint16_t len = static_cast<std::uint16_t>(chunk);
      const std::uint16_t nlen = static_cast<std::uint16_t>(~len);
      const std::uint8_t blk[5] = {
          static_cast<std::uint8_t>(last ? 1u : 0u),
          static_cast<std::uint8_t>(len & 0xFFu),
          static_cast<std::uint8_t>((len >> 8) & 0xFFu),
          static_cast<std::uint8_t>(nlen & 0xFFu),
          static_cast<std::uint8_t>((nlen >> 8) & 0xFFu),
      };
      if (std::fwrite(blk, 1, sizeof(blk), file) != sizeof(blk)) {
        writeOk = false;
        break;
      }
      std::size_t rem = chunk;
      std::size_t cur = off;
      if (cur < sizeof(header)) {
        const std::size_t take = std::min(rem, sizeof(header) - cur);
        if (std::fwrite(header + cur, 1, take, file) != take) {
          writeOk = false;
          break;
        }
        crc = updateCrc(crc, header + cur, take);
        cur += take;
        rem -= take;
      }
      if (rem > 0) {
        const std::size_t vOff = cur - sizeof(header);
        if (std::fwrite(voxBytes + vOff, 1, rem, file) != rem) {
          writeOk = false;
          break;
        }
        crc = updateCrc(crc, voxBytes + vOff, rem);
      }
      off += chunk;
    }
    if (writeOk) {
      crc ^= 0xFFFFFFFFu;
      const std::uint32_t isize = static_cast<std::uint32_t>(totalRaw & 0xFFFFFFFFu);
      const std::uint8_t trailer[8] = {
          static_cast<std::uint8_t>(crc & 0xFFu),
          static_cast<std::uint8_t>((crc >> 8) & 0xFFu),
          static_cast<std::uint8_t>((crc >> 16) & 0xFFu),
          static_cast<std::uint8_t>((crc >> 24) & 0xFFu),
          static_cast<std::uint8_t>(isize & 0xFFu),
          static_cast<std::uint8_t>((isize >> 8) & 0xFFu),
          static_cast<std::uint8_t>((isize >> 16) & 0xFFu),
          static_cast<std::uint8_t>((isize >> 24) & 0xFFu),
      };
      writeOk = (std::fwrite(trailer, 1, sizeof(trailer), file) == sizeof(trailer));
    }
  } else {
    const std::size_t hdrWritten = std::fwrite(header, 1, sizeof(header), file);
    const std::size_t voxWritten =
        voxCount > 0 ? std::fwrite(volume.values.data(), sizeof(float), voxCount, file) : 0;
    writeOk = (hdrWritten == sizeof(header) && voxWritten == voxCount);
  }
  std::fclose(file);
  if (!writeOk) {
    error = "не удалось записать данные NIfTI в " + path;
    return false;
  }
  return true;
}

NiftiSlice niftiSliceForAxis(const NiftiVolume& volume, int worldAxis, const double mm[3]) {
  NiftiSlice slice;
  if (!volume.valid() || worldAxis < 0 || worldAxis > 2) return slice;
  int best = 0;
  double bestDot = -1.0;
  for (int axis = 0; axis < 3; ++axis) {
    const double dot = std::fabs(static_cast<double>(volume.direction[axis][worldAxis]));
    if (dot > bestDot) {
      bestDot = dot;
      best = axis;
    }
  }
  slice.fixedAxis = best;
  slice.uAxis = (best + 1) % 3;
  slice.vAxis = (best + 2) % 3;
  double index[3] = {0.0, 0.0, 0.0};
  for (int axis = 0; axis < 3; ++axis) {
    const double spacingMm = std::max(1e-6, static_cast<double>(volume.spacing[axis]));
    double along = 0.0;
    for (int component = 0; component < 3; ++component) {
      along += (mm[component] - static_cast<double>(volume.origin[component])) *
               static_cast<double>(volume.direction[axis][component]);
    }
    index[axis] = along / spacingMm;
  }
  slice.slice = static_cast<int>(std::llround(index[best]));
  slice.valid = true;
  return slice;
}

void niftiAffineRasToLps(NiftiVolume& volume) {
  volume.origin[0] = -volume.origin[0];
  volume.origin[1] = -volume.origin[1];
  for (int axis = 0; axis < 3; ++axis) {
    volume.direction[axis][0] = -volume.direction[axis][0];
    volume.direction[axis][1] = -volume.direction[axis][1];
  }
}

bool niftiToViewerVolume(const NiftiVolume& src, const std::string& pathUtf8,
                         NiftiViewerVolume& out, std::string& error, int frame) {
  out = NiftiViewerVolume();
  if (!src.valid()) {
    error = "NIfTI пуст или повреждён";
    return false;
  }
  const int sw = src.dim[0];
  const int sh = src.dim[1];
  const int sd = src.dim[2];
  const int useFrame = std::clamp(frame, 0, src.frames - 1);
  const std::size_t srcPlane = static_cast<std::size_t>(sw) * static_cast<std::size_t>(sh);
  const std::size_t srcCount = srcPlane * static_cast<std::size_t>(sd);
  const std::size_t base = static_cast<std::size_t>(useFrame) * srcCount;
  if (src.values.size() < base + srcCount) {
    error = "в NIfTI мало вокселей";
    return false;
  }

  // Канонический LPS-аксиальный объём: +X Left, +Y Posterior, +Z Superior.
  // Ищем, какая ось хранения лучше совпадает с каждой осью LPS, и при
  // необходимости переставляем/отражаем. Для осевых MNI это тот же flip i/j,
  // что раньше; для косых (fMRI anat) стек наконец становится настоящей
  // аксиальной плоскостью, а не «белым прямоугольником» с метками I/S.
  double dirLps[3][3];
  for (int axis = 0; axis < 3; ++axis) {
    dirLps[axis][0] = -static_cast<double>(src.direction[axis][0]);
    dirLps[axis][1] = -static_cast<double>(src.direction[axis][1]);
    dirLps[axis][2] = static_cast<double>(src.direction[axis][2]);
  }
  int perm[3] = {0, 1, 2};
  int flip[3] = {0, 0, 0};
  bool used[3] = {false, false, false};
  for (int lps = 0; lps < 3; ++lps) {
    double best = 0.0;
    int bestAxis = -1;
    for (int axis = 0; axis < 3; ++axis) {
      if (used[axis]) continue;
      const double dot = dirLps[axis][lps];
      if (bestAxis < 0 || std::fabs(dot) > std::fabs(best)) {
        best = dot;
        bestAxis = axis;
      }
    }
    if (bestAxis < 0) bestAxis = lps;
    perm[lps] = bestAxis;
    flip[lps] = best < 0.0 ? 1 : 0;
    used[bestAxis] = true;
  }
  const int srcDim[3] = {sw, sh, sd};
  const int w = srcDim[perm[0]];
  const int h = srcDim[perm[1]];
  const int d = srcDim[perm[2]];
  const std::size_t count = static_cast<std::size_t>(w) * static_cast<std::size_t>(h) *
                            static_cast<std::size_t>(d);

  double lo = static_cast<double>(src.minValue);
  double hi = static_cast<double>(src.maxValue);
  if (!(hi > lo)) {
    lo = 0.0;
    hi = 1.0;
  }
  const double span = hi - lo;
  double scale = 1000.0 / span;
  const double maxAbs = std::max(std::abs(lo), std::abs(hi));
  if (maxAbs * scale > 30000.0) scale = 30000.0 / maxAbs;
  if (scale < 1e-6) scale = 1.0;

  out.voxels.resize(count);
  double sMin = 1e300;
  double sMax = -1e300;
  for (int z = 0; z < d; ++z) {
    for (int y = 0; y < h; ++y) {
      for (int x = 0; x < w; ++x) {
        int srcIndex3[3] = {0, 0, 0};
        const int packed[3] = {x, y, z};
        for (int lps = 0; lps < 3; ++lps) {
          const int axis = perm[lps];
          srcIndex3[axis] = flip[lps] ? (srcDim[axis] - 1 - packed[lps]) : packed[lps];
        }
        const std::size_t srcIndex =
            base + (static_cast<std::size_t>(srcIndex3[2]) * static_cast<std::size_t>(sh) +
                    static_cast<std::size_t>(srcIndex3[1])) *
                       static_cast<std::size_t>(sw) +
                   static_cast<std::size_t>(srcIndex3[0]);
        const std::size_t dstIndex =
            (static_cast<std::size_t>(z) * static_cast<std::size_t>(h) +
             static_cast<std::size_t>(y)) *
                static_cast<std::size_t>(w) +
            static_cast<std::size_t>(x);
        const double v = static_cast<double>(src.values[srcIndex]);
        double scaled = (v - lo) * scale;
        if (!std::isfinite(scaled)) scaled = 0.0;
        if (scaled > 32767.0) scaled = 32767.0;
        if (scaled < -32768.0) scaled = -32768.0;
        const auto q = static_cast<std::int16_t>(std::lround(scaled));
        out.voxels[dstIndex] = q;
        sMin = std::min(sMin, static_cast<double>(q));
        sMax = std::max(sMax, static_cast<double>(q));
      }
    }
  }
  out.valueScale = scale;
  out.valueOffset = lo;

  DicomSeries& series = out.series;
  series.width = w;
  series.height = h;
  series.modality = "NIfTI";
  series.description = pathUtf8.empty() ? "NIfTI" : pathUtf8;
  const auto slash = series.description.find_last_of("/\\");
  if (slash != std::string::npos) series.description = series.description.substr(slash + 1);
  series.seriesInstanceUid = "nifti." + std::to_string(w) + "x" + std::to_string(h) + "x" +
                             std::to_string(d) + "x" + std::to_string(src.frames) + "." +
                             std::to_string(count) + ".f" + std::to_string(useFrame);
  series.studyInstanceUid = series.seriesInstanceUid;
  series.studyDescription =
      src.frames > 1 ? "NIfTI 4D " + std::to_string(src.frames) + " frames" : "NIfTI volume";
  series.bitsAllocated = 16;
  series.bitsStored = 16;
  series.pixelRepresentation = 1;
  // stored = (value - lo) * scale  →  value = stored / scale + lo: держим
  // это в DICOM-полях rescale, чтобы измерения переводились в исходные
  // единицы карты (z-оценки, SUV, активность) там же, где их показывают.
  series.rescaleSlope = 1.0 / scale;
  series.rescaleIntercept = lo;
  const float srcSpacing[3] = {
      src.spacing[0] > 0.0f ? src.spacing[0] : 1.0f,
      src.spacing[1] > 0.0f ? src.spacing[1] : 1.0f,
      src.spacing[2] > 0.0f ? src.spacing[2] : 1.0f,
  };
  series.columnSpacing = static_cast<double>(srcSpacing[perm[0]]);
  series.pixelSpacing = static_cast<double>(srcSpacing[perm[1]]);
  series.sliceSpacing = static_cast<double>(srcSpacing[perm[2]]);
  series.sliceThickness = series.sliceSpacing;
  // Точные LPS-направления упакованного объёма (для осевых = канонический LPS,
  // для косых серий сохраняет наклон 1-в-1 без сдвига оверлеев).
  const double sign0 = flip[0] ? -1.0 : 1.0;
  const double sign1 = flip[1] ? -1.0 : 1.0;
  const double sign2 = flip[2] ? -1.0 : 1.0;
  for (int c = 0; c < 3; ++c) {
    series.rowDirection[c] = sign0 * dirLps[perm[0]][c];
    series.columnDirection[c] = sign1 * dirLps[perm[1]][c];
    series.normalDirection[c] = sign2 * dirLps[perm[2]][c];
  }
  // Origin: LPS-координата вокселя (0,0,0) упакованного объёма.
  double originRas[3] = {static_cast<double>(src.origin[0]), static_cast<double>(src.origin[1]),
                         static_cast<double>(src.origin[2])};
  for (int lps = 0; lps < 3; ++lps) {
    const int axis = perm[lps];
    const int srcIndex = flip[lps] ? (srcDim[axis] - 1) : 0;
    for (int c = 0; c < 3; ++c) {
      originRas[c] += static_cast<double>(srcIndex) * static_cast<double>(srcSpacing[axis]) *
                      static_cast<double>(src.direction[axis][c]);
    }
  }
  series.origin[0] = -originRas[0];
  series.origin[1] = -originRas[1];
  series.origin[2] = originRas[2];
  series.hasOrientation = true;
  series.hasOrigin = true;
  const double mid = 0.5 * (sMin + sMax);
  const double widthWl = std::max(1.0, sMax - sMin);
  series.windowCenter = mid;
  series.windowWidth = widthWl;
  series.slices.clear();
  series.slices.reserve(static_cast<std::size_t>(d));
  for (int z = 0; z < d; ++z) {
    DicomSlice slice;
    slice.path = pathUtf8.empty() ? ("nifti:#" + std::to_string(z))
                                  : (pathUtf8 + "#" + std::to_string(z));
    slice.instanceNumber = z + 1;
    slice.position = series.sliceSpacing * static_cast<double>(z);
    slice.sliceLocation = slice.position;
    series.slices.push_back(slice);
  }
  return true;
}

}  // namespace pet
