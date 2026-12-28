#include <thread>
#include <atomic>
#include <algorithm>
// Тест читателя DICOM: собираем файлы руками, чтобы проверять разбор тегов
// без внешних данных. Синтаксис — Explicit VR Little Endian.

#include "dicom_series.hpp"

#include <cmath>
#include <cstdio>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

namespace {

namespace fs = std::filesystem;

// В Release MSVC определяет NDEBUG и assert превращается в пустоту: тесты
// проходили, ничего не проверяя. Своя проверка работает в любой сборке.
int failures = 0;

#define CHECK(condition)                                                     \
  do {                                                                       \
    if (!(condition)) {                                                      \
      std::cerr << "check failed: " #condition " (line " << __LINE__ << ")\n"; \
      ++failures;                                                            \
    }                                                                        \
  } while (false)

void putU16(std::vector<std::uint8_t>& out, std::uint16_t value) {
  out.push_back(static_cast<std::uint8_t>(value & 0xFF));
  out.push_back(static_cast<std::uint8_t>((value >> 8) & 0xFF));
}
void putU32(std::vector<std::uint8_t>& out, std::uint32_t value) {
  for (int i = 0; i < 4; ++i) out.push_back(static_cast<std::uint8_t>((value >> (8 * i)) & 0xFF));
}

void writeElement(std::vector<std::uint8_t>& out, std::uint16_t group, std::uint16_t element,
                  const char* vr, const std::string& value) {
  putU16(out, group);
  putU16(out, element);
  const std::string vrText(vr);
  out.insert(out.end(), vrText.begin(), vrText.end());
  const bool longForm = vrText == "OB" || vrText == "OW" || vrText == "SQ" || vrText == "UN";
  if (longForm) {
    putU16(out, 0);
    putU32(out, static_cast<std::uint32_t>(value.size()));
  } else {
    putU16(out, static_cast<std::uint16_t>(value.size()));
  }
  out.insert(out.end(), value.begin(), value.end());
}

void writeBinary(std::vector<std::uint8_t>& out, std::uint16_t group, std::uint16_t element,
                 const char* vr, const std::vector<std::uint8_t>& bytes) {
  putU16(out, group);
  putU16(out, element);
  const std::string vrText(vr);
  out.insert(out.end(), vrText.begin(), vrText.end());
  const bool longForm = vrText == "OB" || vrText == "OW" || vrText == "SQ" || vrText == "UN";
  if (longForm) {
    putU16(out, 0);
    putU32(out, static_cast<std::uint32_t>(bytes.size()));
  } else {
    putU16(out, static_cast<std::uint16_t>(bytes.size()));
  }
  out.insert(out.end(), bytes.begin(), bytes.end());
}

void writeNumeric(std::vector<std::uint8_t>& out, std::uint16_t group, std::uint16_t element,
                  const char* vr, std::uint16_t value) {
  std::vector<std::uint8_t> bytes;
  putU16(bytes, value);
  writeBinary(out, group, element, vr == nullptr ? "US" : vr, bytes);
}

std::vector<std::uint8_t> makeDicom(int rows, int columns, double position, int instance,
                                    std::int16_t storedValue, const std::string& seriesUid = "1.2.3.4.5.6",
                                    double thickness = 0.0) {
  std::vector<std::uint8_t> out(128, 0);
  out.insert(out.end(), {'D', 'I', 'C', 'M'});

  // Метагруппа: явный VR, little endian.
  writeElement(out, 0x0002, 0x0010, "UI", "1.2.840.10008.1.2.1\0");

  writeElement(out, 0x0008, 0x0060, "CS", "CT");
  writeElement(out, 0x0008, 0x103E, "LO", "TEST SERIES");
  writeElement(out, 0x0020, 0x000E, "UI", seriesUid + "\0");
  writeElement(out, 0x0020, 0x0013, "IS", std::to_string(instance));
  writeElement(out, 0x0020, 0x0032, "DS", "0\\0\\" + std::to_string(position) + "\0");
  writeElement(out, 0x0020, 0x0037, "DS", "1\\0\\0\\0\\1\\0 ");
  if (thickness > 0.0) {
    // Чётная длина DS: "1.2" дополнили бы нулём и сломали бы разбор.
    char thicknessText[32];
    std::snprintf(thicknessText, sizeof(thicknessText), "%.4f", thickness);
    std::string thicknessValue(thicknessText);
    if (thicknessValue.size() % 2 != 0) thicknessValue.push_back(' ');
    writeElement(out, 0x0018, 0x0050, "DS", thicknessValue);
  }

  writeNumeric(out, 0x0028, 0x0002, "US", 1);
  writeNumeric(out, 0x0028, 0x0010, "US", static_cast<std::uint16_t>(rows));
  writeNumeric(out, 0x0028, 0x0011, "US", static_cast<std::uint16_t>(columns));
  writeNumeric(out, 0x0028, 0x0100, "US", 16);
  writeNumeric(out, 0x0028, 0x0103, "US", 0);
  writeElement(out, 0x0028, 0x0030, "DS", "0.5\\0.5 ");
  writeElement(out, 0x0028, 0x1050, "DS", "40");
  writeElement(out, 0x0028, 0x1051, "DS", "400");
  writeElement(out, 0x0028, 0x1052, "DS", "-1024");
  writeElement(out, 0x0028, 0x1053, "DS", "1");

  std::vector<std::uint8_t> pixels;
  pixels.reserve(static_cast<std::size_t>(rows) * static_cast<std::size_t>(columns) * 2);
  for (int i = 0; i < rows * columns; ++i) {
    putU16(pixels, static_cast<std::uint16_t>(storedValue + i));
  }
  writeBinary(out, 0x7FE0, 0x0010, "OW", pixels);
  return out;
}

// Многосрезовый файл: весь стек в одном файле, как у энхансед-серий и PET.
std::vector<std::uint8_t> makeMultiFrame(int rows, int columns, int frames, const std::string& seriesUid) {
  std::vector<std::uint8_t> out(128, 0);
  out.insert(out.end(), {'D', 'I', 'C', 'M'});
  writeElement(out, 0x0002, 0x0010, "UI", "1.2.840.10008.1.2.1\0");
  writeElement(out, 0x0008, 0x0060, "CS", "MR");
  writeElement(out, 0x0008, 0x103E, "LO", "MULTIFRAME");
  writeElement(out, 0x0020, 0x000E, "UI", seriesUid + "\0");
  writeElement(out, 0x0020, 0x0013, "IS", "1");
  writeNumeric(out, 0x0028, 0x0002, "US", 1);
  writeElement(out, 0x0028, 0x0008, "IS", std::to_string(frames));
  writeNumeric(out, 0x0028, 0x0010, "US", static_cast<std::uint16_t>(rows));
  writeNumeric(out, 0x0028, 0x0011, "US", static_cast<std::uint16_t>(columns));
  writeNumeric(out, 0x0028, 0x0100, "US", 16);
  writeNumeric(out, 0x0028, 0x0103, "US", 0);

  std::vector<std::uint8_t> pixels;
  for (int frame = 0; frame < frames; ++frame) {
    for (int i = 0; i < rows * columns; ++i) {
      putU16(pixels, static_cast<std::uint16_t>(100 * frame + i));
    }
  }
  writeBinary(out, 0x7FE0, 0x0010, "OW", pixels);
  return out;
}

// Файл без 128-байтного преамбула и без DICM, Implicit VR Little Endian.
void writeImplicit(std::vector<std::uint8_t>& out, std::uint16_t group, std::uint16_t element,
                   const std::string& value) {
  putU16(out, group);
  putU16(out, element);
  putU32(out, static_cast<std::uint32_t>(value.size()));
  out.insert(out.end(), value.begin(), value.end());
}

std::vector<std::uint8_t> makeImplicitNoPreamble(int rows, int columns, std::int16_t storedValue) {
  std::vector<std::uint8_t> out;
  writeImplicit(out, 0x0008, 0x0060, "CT");
  writeImplicit(out, 0x0020, 0x000E, "7.7.7.7");
  writeImplicit(out, 0x0020, 0x0013, "1");
  writeImplicit(out, 0x0020, 0x0032, "0\\0\\0");
  writeImplicit(out, 0x0028, 0x0010, std::string{static_cast<char>(rows & 0xFF), static_cast<char>((rows >> 8) & 0xFF)});
  writeImplicit(out, 0x0028, 0x0011, std::string{static_cast<char>(columns & 0xFF), static_cast<char>((columns >> 8) & 0xFF)});
  writeImplicit(out, 0x0028, 0x0100, std::string{16, 0});
  writeImplicit(out, 0x0028, 0x0103, std::string{0, 0});
  std::string pixels;
  for (int i = 0; i < rows * columns; ++i) {
    const std::uint16_t value = static_cast<std::uint16_t>(storedValue + i);
    pixels.push_back(static_cast<char>(value & 0xFF));
    pixels.push_back(static_cast<char>((value >> 8) & 0xFF));
  }
  writeImplicit(out, 0x7FE0, 0x0010, pixels);
  return out;
}

// Энхансед-серия: геометрия лежит в Shared/PerFrame functional groups, а не в
// корне файла. Именно такие файлы чаще всего и не открываются.
void beginSequence(std::vector<std::uint8_t>& out, std::uint16_t group, std::uint16_t element) {
  putU16(out, group);
  putU16(out, element);
  out.insert(out.end(), {'S', 'Q'});
  putU16(out, 0);
  putU32(out, 0xFFFFFFFFu);  // неопределённая длина
}

void beginItem(std::vector<std::uint8_t>& out) {
  putU16(out, 0xFFFE);
  putU16(out, 0xE000);
  putU32(out, 0xFFFFFFFFu);
}

void endDelimiter(std::vector<std::uint8_t>& out, std::uint16_t element) {
  putU16(out, 0xFFFE);
  putU16(out, element);
  putU32(out, 0);
}

std::vector<std::uint8_t> makeEnhanced(int rows, int columns, int frames) {
  std::vector<std::uint8_t> out(128, 0);
  out.insert(out.end(), {'D', 'I', 'C', 'M'});
  writeElement(out, 0x0002, 0x0010, "UI", "1.2.840.10008.1.2.1\0");
  writeElement(out, 0x0008, 0x0008, "CS", "ORIGINAL\\PRIMARY\\M\\ND");
  writeElement(out, 0x0008, 0x0060, "CS", "MR");
  writeElement(out, 0x0020, 0x000E, "UI", "1.2.3.4.5.8\0");
  writeElement(out, 0x0028, 0x0008, "IS", std::to_string(frames));
  writeNumeric(out, 0x0028, 0x0010, "US", static_cast<std::uint16_t>(rows));
  writeNumeric(out, 0x0028, 0x0011, "US", static_cast<std::uint16_t>(columns));
  writeNumeric(out, 0x0028, 0x0100, "US", 16);
  writeNumeric(out, 0x0028, 0x0103, "US", 0);

  // Shared: ориентация и пиксельный шаг.
  beginSequence(out, 0x5200, 0x9229);
  beginItem(out);
  beginSequence(out, 0x0020, 0x9116);
  beginItem(out);
  writeElement(out, 0x0020, 0x0037, "DS", "1\\0\\0\\0\\1\\0");
  endDelimiter(out, 0xE00D);
  endDelimiter(out, 0xE0DD);
  beginSequence(out, 0x0028, 0x9110);
  beginItem(out);
  writeElement(out, 0x0028, 0x0030, "DS", "0.7\\0.7");
  writeElement(out, 0x0018, 0x0050, "DS", "3.0");
  endDelimiter(out, 0xE00D);
  endDelimiter(out, 0xE0DD);
  endDelimiter(out, 0xE00D);
  endDelimiter(out, 0xE0DD);

  // Per-frame: по позиции на кадр.
  beginSequence(out, 0x5200, 0x9230);
  for (int frame = 0; frame < frames; ++frame) {
    beginItem(out);
    beginSequence(out, 0x0020, 0x9113);
    beginItem(out);
    writeElement(out, 0x0020, 0x0032, "DS", "0\\0\\" + std::to_string(frame * 3));
    endDelimiter(out, 0xE00D);
    endDelimiter(out, 0xE0DD);
    endDelimiter(out, 0xE00D);
  }
  endDelimiter(out, 0xE0DD);

  std::vector<std::uint8_t> pixels;
  for (int frame = 0; frame < frames; ++frame) {
    for (int i = 0; i < rows * columns; ++i) {
      putU16(pixels, static_cast<std::uint16_t>(200 * frame + i));
    }
  }
  writeBinary(out, 0x7FE0, 0x0010, "OW", pixels);
  return out;
}

void writeFile(const fs::path& path, const std::vector<std::uint8_t>& bytes) {
  std::ofstream stream(path, std::ios::binary);
  stream.write(reinterpret_cast<const char*>(bytes.data()),
               static_cast<std::streamsize>(bytes.size()));
}

// PALETTE COLOR: значение пикселя — индекс в таблице цветов. Такие срезы
// отдают УЗИ-аппараты и вторичные серии; без разбора они не открывались.
void testPaletteColour(const fs::path& root) {
  // Отдельная папка: scanDicom по общей папке выбрал бы самую большую серию,
  // а здесь она единственная.
  const fs::path folder = root / "palette";
  fs::create_directories(folder);
  std::vector<std::uint8_t> out(128, 0);
  out.insert(out.end(), {'D', 'I', 'C', 'M'});
  writeElement(out, 0x0002, 0x0010, "UI", "1.2.840.10008.1.2.1\0");
  writeElement(out, 0x0008, 0x0060, "CS", "US");
  writeElement(out, 0x0008, 0x103E, "LO", "PALETTE ");
  writeElement(out, 0x0020, 0x000E, "UI", "1.2.3.4.5.6.7\0");
  writeElement(out, 0x0020, 0x0013, "IS", "1");
  writeElement(out, 0x0028, 0x0002, "US", std::string("\x01\x00", 2));
  writeElement(out, 0x0028, 0x0004, "CS", "PALETTE COLOR ");
  writeElement(out, 0x0028, 0x0010, "US", std::string("\x02\x00", 2));
  writeElement(out, 0x0028, 0x0011, "US", std::string("\x02\x00", 2));
  writeElement(out, 0x0028, 0x0100, "US", std::string("\x08\x00", 2));
  writeElement(out, 0x0028, 0x0101, "US", std::string("\x08\x00", 2));
  writeElement(out, 0x0028, 0x0103, "US", std::string("\x00\x00", 2));
  // Дескрипторы: 4 записи, первая запись 0, 8 бит на запись.
  for (std::uint16_t element = 0x1101; element <= 0x1103; ++element) {
    std::vector<std::uint8_t> descriptor;
    putU16(descriptor, 4);
    putU16(descriptor, 0);
    putU16(descriptor, 8);
    writeBinary(out, 0x0028, element, "US", descriptor);
  }
  const std::vector<std::uint8_t> red = {0, 255, 0, 128};
  const std::vector<std::uint8_t> green = {0, 0, 255, 128};
  const std::vector<std::uint8_t> blue = {0, 0, 0, 255};
  writeBinary(out, 0x0028, 0x1201, "OW", red);
  writeBinary(out, 0x0028, 0x1202, "OW", green);
  writeBinary(out, 0x0028, 0x1203, "OW", blue);
  const std::vector<std::uint8_t> indices = {0, 1, 2, 3};
  writeBinary(out, 0x7FE0, 0x0010, "OB", indices);

  const fs::path path = folder / "palette.dcm";
  {
    std::ofstream file(path, std::ios::binary);
    file.write(reinterpret_cast<const char*>(out.data()),
               static_cast<std::streamsize>(out.size()));
  }

  pet::DicomSeries series;
  std::string error;
  if (!pet::scanDicom(path.string(), series, error)) {
    std::cerr << "palette scan: " << error << "\n";
    ++failures;
    return;
  }
  CHECK(series.color);
  CHECK(series.width == 2 && series.height == 2);
  pet::DicomPixels pixels;
  if (!pet::loadDicomSlice(series.slices[0].path, series, pixels, error, 0)) {
    std::cerr << "palette slice: " << error << "\n";
    ++failures;
    return;
  }
  CHECK(pixels.color);
  CHECK(pixels.rgb.size() == 4u * 3u);
  if (pixels.rgb.size() == 4u * 3u) {
    CHECK(pixels.rgb[0] == 0 && pixels.rgb[1] == 0 && pixels.rgb[2] == 0);
    CHECK(pixels.rgb[3] == 255 && pixels.rgb[4] == 0 && pixels.rgb[5] == 0);
    CHECK(pixels.rgb[6] == 0 && pixels.rgb[7] == 255 && pixels.rgb[8] == 0);
    CHECK(pixels.rgb[9] == 128 && pixels.rgb[10] == 128 && pixels.rgb[11] == 255);
  }
}

}  // namespace

int main() {
  const fs::path folder = fs::temp_directory_path() / "pet-viewer-dicom-test";
  // Фикстуры лежат в репозитории; путь передаёт CMake, чтобы тест работал
  // из любого каталога сборки.
#ifndef FIXTURES
#define FIXTURES "core/tests/fixtures"
#endif

  fs::create_directories(folder);

  // Имена файлов нарочно не совпадают с порядком срезов.
  writeFile(folder / "b.dcm", makeDicom(4, 3, -5.0, 2, 1000));
  writeFile(folder / "a.dcm", makeDicom(4, 3, 0.0, 1, 0));
  writeFile(folder / "c.dcm", makeDicom(4, 3, 5.0, 3, 2000));
  writeFile(folder / "notes.txt", std::vector<std::uint8_t>(64, 'x'));
  // Вложенная папка с другой (короткой) серией: должна найтись рекурсивно,
  // но выбрана будет большая серия.
  fs::create_directories(folder / "other");
  writeFile(folder / "other" / "topogram.dcm", makeDicom(2, 2, 0.0, 1, 0, "9.9.9.9"));

  pet::DicomSeries series;
  std::string error;
  const bool scanned = pet::scanDicom(folder.string(), series, error);
  if (!scanned) std::cerr << "scan failed: " << error << "\n";
  CHECK(scanned);

  CHECK(series.width == 3);
  CHECK(series.height == 4);
  CHECK(series.slices.size() == 3u);
  CHECK(series.skippedFiles == 1);  // notes.txt (файл остаётся не-DICOM)
  CHECK(series.description == "TEST SERIES");
  CHECK(series.seriesInstanceUid == "1.2.3.4.5.6");
  CHECK(std::fabs(series.windowCenter - 40.0) < 1e-9);
  CHECK(std::fabs(series.windowWidth - 400.0) < 1e-9);
  CHECK(std::fabs(series.rescaleIntercept + 1024.0) < 1e-9);
  CHECK(std::fabs(series.pixelSpacing - 0.5) < 1e-9);

  // Порядок срезов задаётся ImagePositionPatient, а не именем файла.
  CHECK(series.slices[0].instanceNumber == 2);
  CHECK(series.slices[1].instanceNumber == 1);
  CHECK(series.slices[2].instanceNumber == 3);
  CHECK(std::fabs(series.slices[0].position + 5.0) < 1e-9);
  CHECK(std::fabs(series.slices[2].position - 5.0) < 1e-9);
  // Позиции -5, 0, 5: шаг 5 мм, а не толщина среза (её в файле нет).
  CHECK(std::fabs(series.sliceSpacing - 5.0) < 1e-6);

  pet::DicomPixels pixels;
  const bool loaded = pet::loadDicomSlice(series.slices[0].path, series, pixels, error);
  if (!loaded) std::cerr << "load failed: " << error << "\n";
  CHECK(loaded);
  CHECK(pixels.width == 3);
  CHECK(pixels.height == 4);
  CHECK(pixels.hu.size() == 12u);
  // Первый по позиции срез — b.dcm: stored 1000, Intercept -1024 → -24 HU.
  CHECK(pixels.hu[0] == -24);
  CHECK(pixels.hu[1] == -23);

  // Один файл вместо папки: серия собирается по соседям.
  pet::DicomSeries single;
  CHECK(pet::scanDicom((folder / "b.dcm").string(), single, error));
  CHECK(single.slices.size() == 3u);

  // Не-DICOM путь должен давать понятную ошибку, а не падение.
  pet::DicomSeries broken;
  CHECK(!pet::scanDicom((folder / "notes.txt").string(), broken, error));
  CHECK(!error.empty());

  // Многосрезовый файл: один файл — три среза, порядок по номеру кадра.
  const fs::path multi = folder / "multiframe";
  fs::create_directories(multi);
  writeFile(multi / "stack.dcm", makeMultiFrame(4, 3, 3, "1.2.3.4.5.7"));
  {
    pet::DicomSeries stack;
    const bool stackScanned = pet::scanDicom(multi.string(), stack, error);
    if (!stackScanned) std::cerr << "multiframe scan failed: " << error << "\n";
    CHECK(stackScanned);
    CHECK(stack.slices.size() == 3u);
    CHECK(stack.slices[0].frame == 0);
    CHECK(stack.slices[1].frame == 1);
    CHECK(stack.slices[2].frame == 2);

    pet::DicomPixels framePixels;
    const bool frameLoaded =
        pet::loadDicomSlice(stack.slices[1].path, stack, framePixels, error, stack.slices[1].frame);
    if (!frameLoaded) std::cerr << "multiframe load failed: " << error << "\n";
    CHECK(frameLoaded);
    CHECK(framePixels.hu.size() == 12u);
    // Второй кадр начинается со 100, а не с 0: смещение по кадру учтено.
    CHECK(framePixels.hu[0] == 100);
    CHECK(framePixels.hu[1] == 101);
  }

  // Файл без преамбулы в Implicit VR: синтаксис определяется по данным.
  const fs::path implicit = folder / "implicit";
  fs::create_directories(implicit);
  writeFile(implicit / "raw.dcm", makeImplicitNoPreamble(2, 2, 500));
  {
    pet::DicomSeries raw;
    const bool rawScanned = pet::scanDicom(implicit.string(), raw, error);
    if (!rawScanned) std::cerr << "implicit scan failed: " << error << "\n";
    CHECK(rawScanned);
    CHECK(raw.width == 2);
    CHECK(raw.height == 2);
    CHECK(raw.slices.size() == 1u);
    pet::DicomPixels rawPixels;
    CHECK(pet::loadDicomSlice(raw.slices[0].path, raw, rawPixels, error, 0));
    CHECK(rawPixels.hu[0] == 500);
  }

  // Дамп тегов: по нему видно структуру файла, который не открывается.
  {
    const std::string dump = pet::dumpDicomElements((multi / "stack.dcm").string());
    CHECK(dump.find("0028,0008") != std::string::npos);
    CHECK(dump.find("transfer syntax: 1.2.840.10008.1.2.1") != std::string::npos);
    const std::string rawDump = pet::dumpDicomElements((implicit / "raw.dcm").string());
    CHECK(rawDump.find("preamble: none") != std::string::npos);
    CHECK(rawDump.find("0028,0010") != std::string::npos);
  }

  // Энхансед-серия: позиции кадров из PerFrameFunctionalGroupsSequence,
  // ориентация и шаг — из Shared. Раньше такой файл давал "no image geometry".
  const fs::path enhancedFolder = folder / "enhanced";
  fs::create_directories(enhancedFolder);
  writeFile(enhancedFolder / "IMG-0001-00001.dcm", makeEnhanced(4, 3, 3));
  {
    pet::DicomSeries enhanced;
    const bool enhancedScanned = pet::scanDicom(enhancedFolder.string(), enhanced, error);
    if (!enhancedScanned) std::cerr << "enhanced scan failed: " << error << "\n";
    CHECK(enhancedScanned);
    CHECK(enhanced.width == 3);
    CHECK(enhanced.height == 4);
    CHECK(enhanced.slices.size() == 3u);
    CHECK(enhanced.frameCount == 3);
    // Порядок задан ImagePositionPatient из per-frame групп: 0, 3, 6 мм.
    CHECK(std::fabs(enhanced.slices[0].position - 0.0) < 1e-6);
    CHECK(std::fabs(enhanced.slices[1].position - 3.0) < 1e-6);
    CHECK(std::fabs(enhanced.slices[2].position - 6.0) < 1e-6);
    CHECK(std::fabs(enhanced.pixelSpacing - 0.7) < 1e-9);
    CHECK(std::fabs(enhanced.sliceThickness - 3.0) < 1e-9);

    pet::DicomPixels lastFrame;
    CHECK(pet::loadDicomSlice(enhanced.slices[2].path, enhanced, lastFrame, error, 2));
    CHECK(lastFrame.hu[0] == 400);
  }


  // Deflated Explicit VR LE: набор данных сжат zlib целиком.
  {
    pet::DicomSeries series;
    std::string error;
    CHECK(pet::scanDicom(std::string(FIXTURES) + "/deflated_series", series, error));
    CHECK(series.slices.size() == 3);
    CHECK(series.transferSyntax == "1.2.840.10008.1.2.1.99");
    CHECK(series.width == 64 && series.height == 64);
    if (!series.slices.empty()) {
      pet::DicomPixels pixels;
      if (pet::loadDicomSlice(series.slices[0].path, series, pixels, error, 0)) {
        CHECK(pixels.hu.size() == 64u * 64u);
        CHECK(!pixels.hu.empty() && pixels.hu[0] == -200);
      } else {
        std::cerr << "deflated series: " << error << "\n";
        ++failures;
      }
    }
  }

  // Толщина 1.2 мм при шаге 0.6 мм — типичное перекрытие. Шаг обязан быть 0.6,
  // иначе объём растягивается вдвое и фьюжн садится мимо анатомии.
  {
    const fs::path thick = folder / "thick";
    fs::create_directories(thick);
    writeFile(thick / "a.dcm", makeDicom(2, 2, 0.0, 1, 0, "1.2.3.4.5.8", 1.2));
    writeFile(thick / "b.dcm", makeDicom(2, 2, 0.6, 2, 0, "1.2.3.4.5.8", 1.2));
    pet::DicomSeries spaced;
    const bool thickScanned = pet::scanDicom(thick.string(), spaced, error);
    if (!thickScanned) std::cerr << "thick scan failed: " << error << "\n";
    CHECK(thickScanned);
    CHECK(std::fabs(spaced.sliceThickness - 1.2) < 1e-3);
    CHECK(std::fabs(spaced.sliceSpacing - 0.6) < 1e-3);
  }

  testPaletteColour(folder);

  // Прогресс сканирования: без него вьюер не прокачивает сообщения Windows
  // и на большой папке получает AppHangTransient.
  {
    pet::DicomSeries progressSeries;
    std::string error;
    int calls = 0;
    std::size_t lastDone = 0;
    std::size_t lastTotal = 0;
    const bool ok = pet::scanDicom(std::string(FIXTURES) + "/series/plain",
                                   progressSeries, error,
                                   [&](std::size_t done, std::size_t total) {
                                     ++calls;
                                     lastDone = done;
                                     lastTotal = total;
                                   });
    if (!ok) std::cerr << "progress scan failed: " << error << "\n";
    CHECK(ok);
    CHECK(calls > 0);
    CHECK(lastTotal >= 3);
    CHECK(lastDone == lastTotal);
    CHECK(progressSeries.slices.size() >= 3);
  }

  // Синхронизация двух 319-срезовых КТ-кернелов (Bone vs Native) с разным
  // порядком InstanceNumber / потоковой вставки из PACS и противоположной нормалью.
  {
    auto makeHeadKernel = [](bool reverseArrival, bool flippedNormal) {
      pet::DicomSeries s;
      s.width = 512;
      s.height = 512;
      s.pixelSpacing = 0.5;
      s.columnSpacing = 0.5;
      s.sliceThickness = 0.625;
      s.hasOrientation = true;
      s.rowDirection[0] = 1.0; s.rowDirection[1] = 0.0; s.rowDirection[2] = 0.0;
      s.columnDirection[0] = 0.0; s.columnDirection[1] = flippedNormal ? -1.0 : 1.0; s.columnDirection[2] = 0.0;
      s.normalDirection[0] = 0.0; s.normalDirection[1] = 0.0; s.normalDirection[2] = flippedNormal ? -1.0 : 1.0;
      const double nz = flippedNormal ? -1.0 : 1.0;

      // Имитируем потоковую вставку PACS (pacsIngestOne): сначала приходит
      // произвольный срез (верхушка черепа или середина), затем остальные.
      for (int k = 0; k < 319; ++k) {
        const int zIdx = reverseArrival ? (318 - k) : ((k + 150) % 319);
        const double zMm = -100.0 + zIdx * 0.625;
        pet::DicomSlice sl;
        sl.path = "slice_" + std::to_string(zIdx) + ".dcm";
        sl.instanceNumber = reverseArrival ? (k + 1) : (zIdx + 1);
        sl.imagePosition[0] = -128.0;
        sl.imagePosition[1] = -128.0;
        sl.imagePosition[2] = zMm;
        sl.hasImagePosition = true;
        sl.position = zMm * nz;
        auto at = std::lower_bound(s.slices.begin(), s.slices.end(), sl,
                                   [](const pet::DicomSlice& a, const pet::DicomSlice& b) {
                                     return a.position < b.position;
                                   });
        s.slices.insert(at, sl);
        if (k == 0) {
          // Старый баг: origin записывался от первого пришедшего файла!
          for (int i = 0; i < 3; ++i) s.origin[i] = sl.imagePosition[i];
          s.hasOrigin = true;
        }
        pet::syncSeriesOriginFromSlices(s);
      }
      return s;
    };

    const pet::DicomSeries bone = makeHeadKernel(/*reverseArrival=*/true, /*flippedNormal=*/false);
    const pet::DicomSeries native = makeHeadKernel(/*reverseArrival=*/false, /*flippedNormal=*/false);
    const pet::DicomSeries flipped = makeHeadKernel(/*reverseArrival=*/true, /*flippedNormal=*/true);

    CHECK(std::fabs(bone.origin[2] - (-100.0)) < 1e-6);
    CHECK(std::fabs(native.origin[2] - (-100.0)) < 1e-6);
    CHECK(std::fabs(bone.sliceSpacing - 0.625) < 1e-6);
    CHECK(std::fabs(native.sliceSpacing - 0.625) < 1e-6);
    CHECK(std::fabs(flipped.origin[2] - (-100.0 + 318 * 0.625)) < 1e-6);

    // Срез 219/319 (индекс 218) в костном кернеле обязан совпасть с тем же
    // физическим Z в мозговом кернеле и в серии с обратной нормалью.
    double mm[3] = {0, 0, 0};
    CHECK(pet::sliceCenterMm(bone, 218, mm));
    CHECK(std::fabs(mm[2] - (-100.0 + 218 * 0.625)) < 1e-6);

    const int nativeIdx = pet::closestSliceIndexByPositionMm(native, mm);
    CHECK(nativeIdx == 218);
    CHECK(std::fabs(native.slices[static_cast<std::size_t>(nativeIdx)].imagePosition[2] - mm[2]) < 1e-6);

    const int flippedIdx = pet::closestSliceIndexByPositionMm(flipped, mm);
    CHECK(flippedIdx == 318 - 218);
    CHECK(std::fabs(flipped.slices[static_cast<std::size_t>(flippedIdx)].imagePosition[2] - mm[2]) < 1e-6);
  }

  // 1.1.14: loadDicomSlice больше не копирует и не сравнивает весь файл ради
  // проверки deflate. Результат обязан совпасть для несжатых, сжатых и
  // deflated файлов, в том числе при параллельном чтении из фонового потока
  // предзагрузки (общий кэш больших файлов защищён мьютексом).
  {
    const char* folders[] = {"plain", "jpeg2000", "jpegls", "rle", "deflated"};
    for (const char* name : folders) {
      pet::DicomSeries series;
      std::string error;
      const std::string root = std::string(FIXTURES) + "/series/" + name;
      if (!pet::scanDicom(root, series, error) || series.slices.empty()) {
        std::cerr << "1.1.14 load: cannot scan " << root << ": " << error << "\n";
        ++failures;
        continue;
      }
      std::vector<std::vector<std::int16_t>> reference;
      for (const pet::DicomSlice& slice : series.slices) {
        pet::DicomPixels pixels;
        CHECK(pet::loadDicomSlice(slice.path, series, pixels, error, slice.frame));
        CHECK(!pixels.hu.empty());
        reference.push_back(pixels.hu);
      }
      std::atomic<int> mismatches{0};
      std::vector<std::thread> workers;
      for (int t = 0; t < 3; ++t) {
        workers.emplace_back([&] {
          for (int repeat = 0; repeat < 4; ++repeat) {
            for (std::size_t i = 0; i < series.slices.size(); ++i) {
              pet::DicomPixels pixels;
              std::string threadError;
              if (!pet::loadDicomSlice(series.slices[i].path, series, pixels, threadError,
                                       series.slices[i].frame) ||
                  pixels.hu != reference[i]) {
                ++mismatches;
              }
            }
          }
        });
      }
      for (std::thread& worker : workers) worker.join();
      if (mismatches != 0) {
        std::cerr << "1.1.14 load mismatch in " << name << ": " << mismatches << "\n";
        ++failures;
      }
    }
  }

  fs::remove_all(folder);
  if (failures != 0) {
    std::cerr << failures << " check(s) failed\n";
    return 1;
  }
  std::cout << "dicom series tests passed\n";
  return 0;
}
