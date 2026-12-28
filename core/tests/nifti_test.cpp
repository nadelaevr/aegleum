// NIfTI-1: карта результата читается без внешних библиотек и переводится в
// миллиметры через sform. От этого зависит слой наложения и то, что порог по
// карте меняется в вьюере, а не в сайдкаре.
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

#include "nifti.hpp"
#include "view_navigation.hpp"
#include <fstream>
#include <iterator>
#include <limits>

namespace {

int failures = 0;

void check(bool ok, const std::string& what) {
  std::printf("%s: %s\n", ok ? "ok" : "FAILED", what.c_str());
  if (!ok) ++failures;
}

void putU16(std::vector<std::uint8_t>& out, std::size_t offset, std::uint16_t value) {
  out[offset] = static_cast<std::uint8_t>(value & 0xFF);
  out[offset + 1] = static_cast<std::uint8_t>((value >> 8) & 0xFF);
}
void putU32(std::vector<std::uint8_t>& out, std::size_t offset, std::uint32_t value) {
  for (int i = 0; i < 4; ++i) out[offset + i] = static_cast<std::uint8_t>((value >> (8 * i)) & 0xFF);
}
void putF32(std::vector<std::uint8_t>& out, std::size_t offset, float value) {
  std::uint32_t bits = 0;
  std::memcpy(&bits, &value, sizeof(bits));
  putU32(out, offset, bits);
}

// Простой NIfTI-1: 2x2x2 float32, шаг 2 мм в X, 3 мм в Y, 4 мм в Z,
// начало в (-10, -20, -30), sform с отрицательным X (LPS, как у большинства
// инструментов) — проверяем и знак направления.
std::vector<std::uint8_t> makeVolume() {
  const int dims[3] = {2, 2, 2};
  const std::size_t voxels = 8;
  // vox_offset = 352: заголовок 348 байт плюс 4 байта выравнивания.
  std::vector<std::uint8_t> bytes(352 + voxels * 4, 0);
  putU32(bytes, 0, 348);
  putU16(bytes, 40, 3);  // dim[0]
  putU16(bytes, 42, static_cast<std::uint16_t>(dims[0]));
  putU16(bytes, 44, static_cast<std::uint16_t>(dims[1]));
  putU16(bytes, 46, static_cast<std::uint16_t>(dims[2]));
  putU16(bytes, 48, 1);
  putU16(bytes, 70, 16);     // float32
  putU16(bytes, 72, 32);
  putF32(bytes, 76, 1.0f);   // qfac
  putF32(bytes, 80, 2.0f);   // pixdim[1]
  putF32(bytes, 84, 3.0f);
  putF32(bytes, 88, 4.0f);
  putF32(bytes, 108, 352.0f);  // vox_offset
  putU16(bytes, 254, 1);       // sform_code
  // srow_x / y / z: ось i по -X, ось j по +Y, ось k по +Z.
  putF32(bytes, 280, -2.0f);
  putF32(bytes, 284, 0.0f);
  putF32(bytes, 288, 0.0f);
  putF32(bytes, 292, -10.0f);
  putF32(bytes, 296, 0.0f);
  putF32(bytes, 300, 3.0f);
  putF32(bytes, 304, 0.0f);
  putF32(bytes, 308, -20.0f);
  putF32(bytes, 312, 0.0f);
  putF32(bytes, 316, 0.0f);
  putF32(bytes, 320, 4.0f);
  putF32(bytes, 324, -30.0f);
  for (std::size_t i = 0; i < voxels; ++i) {
    putF32(bytes, 352 + i * 4, static_cast<float>(i) * 0.5f);
  }
  return bytes;
}


// gzip с несжатыми блоками deflate: проверяем чтение .nii.gz без внешних библиотек.
std::vector<std::uint8_t> gzipStored(const std::vector<std::uint8_t>& data) {
  std::vector<std::uint8_t> out = {0x1f, 0x8b, 8, 0, 0, 0, 0, 0, 0, 255};
  std::size_t pos = 0;
  do {
    const std::size_t n = std::min<std::size_t>(65535, data.size() - pos);
    const bool last = pos + n == data.size();
    out.push_back(last ? 1 : 0);
    const auto len = static_cast<std::uint16_t>(n);
    const auto nlen = static_cast<std::uint16_t>(~len);
    out.push_back(static_cast<std::uint8_t>(len & 0xff));
    out.push_back(static_cast<std::uint8_t>(len >> 8));
    out.push_back(static_cast<std::uint8_t>(nlen & 0xff));
    out.push_back(static_cast<std::uint8_t>(nlen >> 8));
    out.insert(out.end(), data.begin() + static_cast<std::ptrdiff_t>(pos),
               data.begin() + static_cast<std::ptrdiff_t>(pos + n));
    pos += n;
  } while (pos < data.size());
  std::uint32_t crc = 0xffffffffu;
  for (std::uint8_t b : data) {
    crc ^= b;
    for (int k = 0; k < 8; ++k) crc = (crc >> 1) ^ (0xedb88320u & (0u - (crc & 1u)));
  }
  crc ^= 0xffffffffu;
  const auto size = static_cast<std::uint32_t>(data.size());
  for (int k = 0; k < 4; ++k) out.push_back(static_cast<std::uint8_t>(crc >> (8 * k)));
  for (int k = 0; k < 4; ++k) out.push_back(static_cast<std::uint8_t>(size >> (8 * k)));
  return out;
}

void testAnisotropicDisplay() {
  const auto folder = std::filesystem::temp_directory_path() / "pet-nifti-anisotropic-test";
  std::filesystem::create_directories(folder);
  struct Case {
    int dim[3];
    float spacing[3];
    bool permuted;
  };
  const Case cases[] = {
      {{28, 51, 6}, {2.0f, 0.5f, 3.0f}, false},
      {{40, 20, 5}, {0.5f, 2.0f, 1.5f}, false},
      {{16, 16, 4}, {1.0f, 1.0f, 1.0f}, false},
      {{12, 18, 24}, {0.75f, 1.5f, 2.5f}, true},
  };
  for (const Case& c : cases) {
    pet::NiftiVolume v;
    for (int i = 0; i < 3; ++i) {
      v.dim[i] = c.dim[i];
      v.spacing[i] = c.spacing[i];
      for (int j = 0; j < 3; ++j) v.direction[i][j] = 0.0f;
    }
    if (!c.permuted) {
      v.direction[0][0] = -1.0f;
      v.direction[1][1] = -1.0f;
      v.direction[2][2] = 1.0f;
    } else {
      // Ось хранения 0 -> верх, 1 -> влево, 2 -> назад.
      v.direction[0][2] = 1.0f;
      v.direction[1][0] = -1.0f;
      v.direction[2][1] = -1.0f;
    }
    v.values.resize(v.voxelCount());
    for (std::size_t i = 0; i < v.values.size(); ++i) v.values[i] = static_cast<float>(i);
    v.minValue = 0.0f;
    v.maxValue = static_cast<float>(v.values.size() - 1);
    const auto plain = folder / "anisotropic.nii";
    const auto packed = folder / "anisotropic.nii.gz";
    std::string error;
    check(pet::saveNiftiFile(plain.string(), v, error), "save anisotropic nifti");
    {
      std::ifstream in(plain, std::ios::binary);
      std::vector<std::uint8_t> bytes((std::istreambuf_iterator<char>(in)),
                                      std::istreambuf_iterator<char>());
      const auto gz = gzipStored(bytes);
      std::ofstream out(packed, std::ios::binary);
      out.write(reinterpret_cast<const char*>(gz.data()), static_cast<std::streamsize>(gz.size()));
    }
    for (const auto& path : {plain, packed}) {
      pet::NiftiVolume loaded;
      pet::NiftiViewerVolume view;
      const bool ok = pet::loadNiftiFile(path.string(), loaded, error) &&
                      pet::niftiToViewerVolume(loaded, path.string(), view, error);
      check(ok, "load anisotropic " + path.filename().string());
      if (!ok) continue;
      const int x = c.permuted ? 1 : 0;
      const int y = c.permuted ? 2 : 1;
      const int z = c.permuted ? 0 : 2;
      const auto& ser = view.series;
      check(ser.width == c.dim[x] && ser.height == c.dim[y], "anisotropic nifti dimensions");
      check(std::fabs(ser.columnSpacing - c.spacing[x]) < 1e-5 &&
                std::fabs(ser.pixelSpacing - c.spacing[y]) < 1e-5 &&
                std::fabs(ser.sliceSpacing - c.spacing[z]) < 1e-5,
            "anisotropic nifti spacing preserved");
      const double expected = (c.dim[x] * static_cast<double>(c.spacing[x])) /
                              (c.dim[y] * static_cast<double>(c.spacing[y]));
      check(std::fabs(pet::stackPhysicalAspect(ser.width, ser.height, ser) - expected) < 1e-5,
            "initial stack uses physical nifti aspect");
    }
  }
  std::error_code ec;
  std::filesystem::remove_all(folder, ec);

  pet::DicomSeries dicom;
  dicom.columnSpacing = 0.5;
  dicom.pixelSpacing = 1.5;
  check(std::fabs(pet::stackPhysicalAspect(300, 100, dicom) - 1.0f) < 1e-5f,
        "anisotropic dicom physical aspect");
  dicom.columnSpacing = 0.0;
  check(std::fabs(pet::stackPhysicalAspect(300, 100, dicom) - 3.0f) < 1e-5f,
        "missing spacing falls back to pixel aspect");
  dicom.columnSpacing = std::numeric_limits<double>::quiet_NaN();
  check(std::fabs(pet::stackPhysicalAspect(300, 100, dicom) - 3.0f) < 1e-5f,
        "invalid spacing falls back to pixel aspect");
}

void testScrollSpeed() {
  pet::WheelScrollState w;
  bool smallOk = true;
  for (int i = 0; i < 10; ++i)
    smallOk = smallOk && pet::wheelScrollSteps(w, -120, 1000 + i * 20, 60, 0, 0, "a") == 1;
  check(smallOk, "small series wheel stays one slice");

  w = {};
  check(pet::wheelScrollSteps(w, -120, 1000, 512, 0, 0, "a") == 1, "first wheel notch precise");
  check(pet::wheelScrollSteps(w, -120, 1400, 512, 0, 0, "a") == 1, "slow wheel notch precise");
  int accelerated = 0;
  for (int i = 1; i <= 5; ++i)
    accelerated = pet::wheelScrollSteps(w, -120, 1400 + i * 30, 512, 0, 0, "a");
  check(accelerated == 1, "rapid wheel stays one slice on large series");
  check(pet::wheelScrollSteps(w, 120, 1580, 512, 0, 0, "a") == -1, "wheel reversal resets speed");
  check(pet::wheelScrollSteps(w, 120, 1600, 512, 1, 2, "a") == -1, "wheel pane change resets speed");

  w = {};
  int sum = 0;
  for (int i = 0; i < 4; ++i) sum += pet::wheelScrollSteps(w, -30, 1000 + i * 300, 40, 0, 0, "a");
  check(sum == 0, "isolated partial wheel events do not jump");
  w = {};
  sum = 0;
  for (int i = 0; i < 4; ++i) sum += pet::wheelScrollSteps(w, -30, 1000 + i * 10, 40, 0, 0, "a");
  check(sum == 1, "high resolution wheel accumulates to one notch");

  check(pet::dragScrollOffset(0, 512, 800) == 0, "drag starts at zero");
  check(pet::dragScrollOffset(4, 512, 800) == 1, "small drag moves one slice");
  check(pet::dragScrollOffset(400, 512, 800) == 511, "half pane drag traverses large series");
  check(pet::dragScrollOffset(-400, 512, 800) == -511, "drag is symmetric");
  check(pet::dragScrollOffset(60, 20, 800) == 10, "small series drag is faster");
  bool monotonic = true;
  int previous = 0;
  for (int y = 0; y <= 800; ++y) {
    const int current = pet::dragScrollOffset(y, 512, 800);
    if (current < previous) monotonic = false;
    previous = current;
  }
  check(monotonic, "drag mapping is monotonic");
}

}  // namespace

int main() {
  const std::vector<std::uint8_t> bytes = makeVolume();
  const std::filesystem::path folder =
      std::filesystem::temp_directory_path() / "pet-nifti-test";
  std::filesystem::create_directories(folder);
  const std::filesystem::path path = folder / "map.nii";
  {
    std::FILE* file = std::fopen(path.string().c_str(), "wb");
    std::fwrite(bytes.data(), 1, bytes.size(), file);
    std::fclose(file);
  }

  pet::NiftiVolume volume;
  std::string error;
  const bool loaded = pet::loadNiftiFile(path.string(), volume, error);
  check(loaded, "load nii" + (error.empty() ? std::string() : " (" + error + ")"));
  check(volume.valid(), "volume valid");
  check(volume.dim[0] == 2 && volume.dim[1] == 2 && volume.dim[2] == 2, "dims 2x2x2");
  check(std::fabs(volume.spacing[0] - 2.0f) < 1e-4 && std::fabs(volume.spacing[1] - 3.0f) < 1e-4 &&
            std::fabs(volume.spacing[2] - 4.0f) < 1e-4,
        "spacing from sform");
  check(std::fabs(volume.origin[0] + 10.0f) < 1e-4 && std::fabs(volume.origin[2] + 30.0f) < 1e-4,
        "origin from sform");
  check(volume.direction[0][0] < 0.0f, "direction keeps LPS sign");
  check(std::fabs(volume.minValue) < 1e-6 && std::fabs(volume.maxValue - 3.5f) < 1e-6, "min/max");
  check(std::fabs(volume.voxelMm3() - 24.0) < 1e-6, "voxel volume 2*3*4");

  // Точка в мм → индекс: (0,0,0) сетки лежит в (-10,-20,-30), шаг 2 мм по -X.
  double value = -1.0;
  const double inside[3] = {-10.0, -20.0, -30.0};
  check(volume.sampleMm(inside, value) && std::fabs(value) < 1e-6, "sampleMm origin voxel");
  const double next[3] = {-12.0, -20.0, -30.0};  // шаг по X
  check(volume.sampleMm(next, value) && std::fabs(value - 0.5) < 1e-6, "sampleMm steps along -X");
  const double outside[3] = {100.0, 100.0, 100.0};
  check(!volume.sampleMm(outside, value), "sampleMm outside");

  // .nii.gz без данных — понятная ошибка, а не падение.
  const std::filesystem::path gz = folder / "broken.nii.gz";
  {
    std::FILE* file = std::fopen(gz.string().c_str(), "wb");
    const std::uint8_t header[12] = {0x1F, 0x8B, 0x08, 0x00, 0, 0, 0, 0, 0, 0, 0x78, 0x9C};
    std::fwrite(header, 1, sizeof(header), file);
    std::fclose(file);
  }
  pet::NiftiVolume broken;
  const bool gzLoaded = pet::loadNiftiFile(gz.string(), broken, error);
  check(!gzLoaded && !error.empty(), "broken gz reports error");

  // 4D больше не отклоняется — см. блок ниже.

  check(pet::isNiftiPath("C:/tools/out/ai_map.NII.GZ"), "isNiftiPath upper");
  check(!pet::isNiftiPath("C:/tools/out/ai_map.nii.txt"), "isNiftiPath rejects txt");

  std::filesystem::remove_all(folder);
  std::printf("%s\n", failures == 0 ? "nifti: all checks passed" : "nifti: FAILURES");

  // 4D frames
  {
    const std::size_t voxels = 8;
    const std::size_t frames = 2;
    std::vector<std::uint8_t> bytes4(352 + voxels * frames * 4, 0);
    putU32(bytes4, 0, 348);
    putU16(bytes4, 40, 4);
    putU16(bytes4, 42, 2);
    putU16(bytes4, 44, 2);
    putU16(bytes4, 46, 2);
    putU16(bytes4, 48, 2);
    putU16(bytes4, 70, 16);
    putU16(bytes4, 72, 32);
    putF32(bytes4, 76, 1.0f);
    putF32(bytes4, 80, 1.0f);
    putF32(bytes4, 84, 1.0f);
    putF32(bytes4, 88, 1.0f);
    putF32(bytes4, 92, 2.5f);
    putF32(bytes4, 108, 352.0f);
    bytes4[344] = 'n'; bytes4[345] = '+'; bytes4[346] = '1';
    for (std::size_t f = 0; f < frames; ++f) {
      for (std::size_t i = 0; i < voxels; ++i) {
        float value = static_cast<float>(10 * f + i);
        std::memcpy(bytes4.data() + 352 + (f * voxels + i) * 4, &value, 4);
      }
    }
    pet::NiftiVolume vol4;
    std::string err4;
    check(pet::parseNifti(bytes4.data(), bytes4.size(), vol4, err4), "parse 4D");
    check(vol4.frames == 2, "4D frames==2");
    check(std::fabs(vol4.timeSpacing - 2.5f) < 1e-5f, "4D timeSpacing");
    double value4 = 0.0;
    vol4.activeFrame = 1;
    double idx0[3] = {0.0, 0.0, 0.0};
    check(vol4.sampleIndex(idx0, value4) && std::fabs(value4 - 10.0) < 1e-5, "4D frame1 voxel0");
    std::vector<float> frame0;
    check(vol4.extractFrame(0, frame0) && frame0.size() == 8 && std::fabs(frame0[0] - 0.0f) < 1e-5f,
          "extractFrame0");
    pet::NiftiViewerVolume packed4;
    check(pet::niftiToViewerVolume(vol4, "t.nii", packed4, err4, 1), "pack frame1");
    check(packed4.voxels.size() == 8, "packed size frame1");
    check(packed4.series.studyDescription == "NIfTI 4D 2 frames",
          "4D study description survives");
    double restMin = 1e9, restMax = -1e9;
    for (std::int16_t stored : packed4.voxels) {
      const double restored =
          static_cast<double>(stored) * packed4.series.rescaleSlope + packed4.series.rescaleIntercept;
      restMin = std::min(restMin, restored);
      restMax = std::max(restMax, restored);
    }
    check(std::fabs(restMin - 10.0) < 0.05 && std::fabs(restMax - 17.0) < 0.05,
          "rescale restores original values");
  }

  testAnisotropicDisplay();
  testScrollSpeed();
  check(pet::scrollOffsetFromThumbDrag(0, 0, 80, 20) == 0, "thumb drag starts unchanged");
  check(pet::scrollOffsetFromThumbDrag(0, 80, 80, 20) == 20, "thumb drag to end reaches last item");
  check(pet::scrollOffsetFromThumbDrag(4, 40, 80, 20) == 14, "thumb drag midpoint");
  check(pet::scrollOffsetFromThumbDrag(2, -100, 80, 20) == 0, "thumb drag clamps at start");
  check(pet::scrollOffsetFromThumbDrag(2, 400, 80, 20) == 20, "thumb drag clamps at end");
  check(pet::scrollOffsetFromTrackClick(10, 10, 100, 28) == 0, "track click top");
  check(pet::scrollOffsetFromTrackClick(110, 10, 100, 28) == 28, "track click bottom reaches last item");
  check(pet::scrollOffsetFromTrackClick(60, 10, 100, 28) == 14, "track click middle");

  return failures == 0 ? 0 : 1;
}
