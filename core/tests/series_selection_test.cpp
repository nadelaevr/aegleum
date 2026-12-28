// Выбор серии в папке и по DICOMDIR: список серий, открытие конкретного
// SeriesInstanceUID, иерархия записей DICOMDIR. Фикстуры собираем руками,
// чтобы тест не зависел от данных пациентов.

#include "dicom_series.hpp"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

namespace {

namespace fs = std::filesystem;

int failures = 0;
#define CHECK(condition)                                                       \
  do {                                                                         \
    if (!(condition)) {                                                        \
      std::cerr << "check failed: " #condition " (line " << __LINE__ << ")\n";  \
      ++failures;                                                              \
    }                                                                          \
  } while (false)

void putU16(std::vector<std::uint8_t>& out, std::uint16_t value) {
  out.push_back(static_cast<std::uint8_t>(value & 0xFF));
  out.push_back(static_cast<std::uint8_t>((value >> 8) & 0xFF));
}
void putU32(std::vector<std::uint8_t>& out, std::uint32_t value) {
  for (int i = 0; i < 4; ++i) out.push_back(static_cast<std::uint8_t>(value >> (8 * i)));
}

void writeElement(std::vector<std::uint8_t>& out, std::uint16_t group, std::uint16_t element,
                  const char* vr, const std::string& value) {
  putU16(out, group);
  putU16(out, element);
  const std::string text(vr);
  out.insert(out.end(), text.begin(), text.end());
  const bool longForm = text == "OB" || text == "OW" || text == "SQ" || text == "UN";
  if (longForm) {
    putU16(out, 0);
    putU32(out, static_cast<std::uint32_t>(value.size()));
  } else {
    putU16(out, static_cast<std::uint16_t>(value.size()));
  }
  out.insert(out.end(), value.begin(), value.end());
}

void writeNumeric(std::vector<std::uint8_t>& out, std::uint16_t group, std::uint16_t element,
                  std::uint16_t value) {
  std::vector<std::uint8_t> bytes;
  putU16(bytes, value);
  writeElement(out, group, element, "US", std::string(bytes.begin(), bytes.end()));
}

void writeFile(const fs::path& path, const std::vector<std::uint8_t>& bytes) {
  std::ofstream stream(path, std::ios::binary);
  stream.write(reinterpret_cast<const char*>(bytes.data()),
               static_cast<std::streamsize>(bytes.size()));
}

std::vector<std::uint8_t> makeDicom(int rows, int columns, double position, int instance,
                                    const std::string& seriesUid, const std::string& modality,
                                    const std::string& description) {
  std::vector<std::uint8_t> out(128, 0);
  out.insert(out.end(), {'D', 'I', 'C', 'M'});
  writeElement(out, 0x0002, 0x0010, "UI", "1.2.840.10008.1.2.1\0");
  writeElement(out, 0x0008, 0x0060, "CS", modality);
  writeElement(out, 0x0008, 0x103E, "LO", description);
  writeElement(out, 0x0020, 0x000E, "UI", seriesUid + "\0");
  writeElement(out, 0x0020, 0x0013, "IS", std::to_string(instance));
  writeElement(out, 0x0020, 0x0032, "DS", "0\\0\\" + std::to_string(position) + "\0");
  writeElement(out, 0x0020, 0x0037, "DS", "1\\0\\0\\0\\1\\0 ");
  writeNumeric(out, 0x0028, 0x0002, 1);
  writeNumeric(out, 0x0028, 0x0010, static_cast<std::uint16_t>(rows));
  writeNumeric(out, 0x0028, 0x0011, static_cast<std::uint16_t>(columns));
  writeNumeric(out, 0x0028, 0x0100, 16);
  writeNumeric(out, 0x0028, 0x0103, 0);
  writeElement(out, 0x0028, 0x0030, "DS", "0.5\\0.5 ");
  writeElement(out, 0x0028, 0x1052, "DS", "-1024");
  writeElement(out, 0x0028, 0x1053, "DS", "1");
  std::vector<std::uint8_t> pixels;
  pixels.reserve(static_cast<std::size_t>(rows) * columns * 2);
  for (int i = 0; i < rows * columns; ++i) {
    putU16(pixels, static_cast<std::uint16_t>(100 + instance * 10 + i));
  }
  writeElement(out, 0x7FE0, 0x0010, "OW", std::string(pixels.begin(), pixels.end()));
  return out;
}

// Одна запись DirectoryRecordSequence с определённой длиной item'а.
void appendDirRecord(std::vector<std::uint8_t>& out,
                     const std::vector<std::pair<std::uint32_t, std::string>>& fields) {
  std::vector<std::uint8_t> item;
  for (const auto& field : fields) {
    const std::uint16_t group = static_cast<std::uint16_t>(field.first >> 16);
    const std::uint16_t element = static_cast<std::uint16_t>(field.first & 0xFFFFu);
    const std::string& value = field.second;
    switch (field.first) {
      case 0x00040100: writeElement(item, group, element, "CS", value); break;
      case 0x00041510: writeElement(item, group, element, "LO", value); break;
      case 0x00041400: {
        std::vector<std::uint8_t> bytes(4, 0);
        writeElement(item, group, element, "UL", std::string(bytes.begin(), bytes.end()));
        break;
      }
      case 0x00080020: writeElement(item, group, element, "DA", value); break;
      case 0x00080030: writeElement(item, group, element, "TM", value); break;
      case 0x00080060: writeElement(item, group, element, "CS", value); break;
      case 0x00081030: writeElement(item, group, element, "LO", value); break;
      case 0x0008103E: writeElement(item, group, element, "LO", value); break;
      case 0x00100010: writeElement(item, group, element, "PN", value); break;
      case 0x0020000D: writeElement(item, group, element, "UI", value); break;
      case 0x0020000E: writeElement(item, group, element, "UI", value); break;
      case 0x00200011: writeElement(item, group, element, "IS", value); break;
      case 0x00041511: writeElement(item, group, element, "UI", value); break;
      default: break;
    }
  }
  putU16(out, 0xFFFE);
  putU16(out, 0xE000);
  putU32(out, static_cast<std::uint32_t>(item.size()));
  out.insert(out.end(), item.begin(), item.end());
}

std::vector<std::uint8_t> makeDicomDir(const std::string& ctUid, const std::string& petUid) {
  std::vector<std::uint8_t> out(128, 0);
  out.insert(out.end(), {'D', 'I', 'C', 'M'});
  writeElement(out, 0x0002, 0x0010, "UI", "1.2.840.10008.1.2.1\0");
  writeElement(out, 0x0002, 0x0001, "OB", std::string(2, '\0'));
  writeElement(out, 0x0004, 0x1220, "SQ", "");  // длина 0 -> заменим на undefined
  // writeElement(SQ) пишет длину 0: переопределяем как неопределённую.
  std::vector<std::uint8_t> dir(out.begin(), out.end() - 4);
  putU32(dir, 0xFFFFFFFFu);

  appendDirRecord(dir, {{0x00040100, "PATIENT"}, {0x00100010, "TEST^PATIENT"},
                        {0x00041400, ""}});
  appendDirRecord(dir, {{0x00040100, "STUDY"}, {0x0020000D, "1.2.3.9"},
                        {0x00080020, "20261212"}, {0x00081030, "BRAIN PET/CT"},
                        {0x00041400, ""}});
  appendDirRecord(dir, {{0x00040100, "SERIES"}, {0x0020000E, ctUid},
                        {0x00200011, "1"}, {0x00080060, "MR"},
                        {0x0008103E, "T1 AXIAL"}, {0x00041400, ""}});
  for (int i = 0; i < 3; ++i) {
    appendDirRecord(dir, {{0x00040100, "IMAGE"},
                          {0x00041510, "A\\s" + std::to_string(i) + ".dcm "},
                          {0x00041511, "1.2.3.100." + std::to_string(i)}});
  }
  appendDirRecord(dir, {{0x00040100, "SERIES"}, {0x0020000E, petUid},
                        {0x00200011, "2"}, {0x00080060, "PT"},
                        {0x0008103E, "PET AC"}, {0x00041400, ""}});
  for (int i = 0; i < 5; ++i) {
    appendDirRecord(dir, {{0x00040100, "IMAGE"},
                          {0x00041510, "B\\p" + std::to_string(i) + ".dcm "},
                          {0x00041511, "1.2.3.200." + std::to_string(i)}});
  }
  putU16(dir, 0xFFFE);
  putU16(dir, 0xE0DD);
  putU32(dir, 0);
  return dir;
}

}  // namespace

int main() {
  const fs::path folder = fs::temp_directory_path() / "pet-series-selection-test";
  std::error_code cleanup;
  fs::remove_all(folder, cleanup);
  fs::create_directories(folder / "A");
  fs::create_directories(folder / "B");
  const std::string ctUid = "1.2.3.100";
  const std::string petUid = "1.2.3.200";
  for (int i = 0; i < 3; ++i) {
    writeFile(folder / "A" / ("s" + std::to_string(i) + ".dcm"),
              makeDicom(4, 4, i * 2.0, i + 1, ctUid, "MR", "T1 AXIAL"));
  }
  for (int i = 0; i < 5; ++i) {
    writeFile(folder / "B" / ("p" + std::to_string(i) + ".dcm"),
              makeDicom(4, 4, i * 3.0, i + 1, petUid, "PT", "PET AC"));
  }

  std::string error;
  // Список серий из обычной папки: обе серии, с числом срезов.
  std::vector<pet::SeriesRecord> records;
  const bool listed = pet::listDicomSeries(folder.string(), records, error);
  if (!listed) std::cerr << "list failed: " << error << "\n";
  CHECK(listed);
  CHECK(records.size() == 2u);
  if (records.size() == 2) {
    CHECK(records[0].uid == ctUid);
    CHECK(records[0].modality == "MR");
    CHECK(records[0].description == "T1 AXIAL");
    CHECK(records[0].sliceCount == 3);
    CHECK(!records[0].firstPath.empty());
    CHECK(records[1].uid == petUid);
    CHECK(records[1].sliceCount == 5);
    CHECK(!records[1].fromDicomDir);
  }

  // Без UID сохраняется прежнее поведение: самая большая серия.
  pet::DicomSeries biggest;
  CHECK(pet::scanDicom(folder.string(), biggest, error));
  CHECK(biggest.seriesInstanceUid == petUid);
  CHECK(biggest.slices.size() == 5u);

  // Явный выбор: ту серию, что меньше, но нужна.
  for (const std::string& root : {folder.string(), (folder / "A" / "s0.dcm").string()}) {
    pet::DicomSeries chosen;
    const bool ok = pet::scanDicom(root, chosen, error, {}, ctUid);
    if (!ok) std::cerr << "preferred scan failed: " << error << "\n";
    CHECK(ok);
    CHECK(chosen.seriesInstanceUid == ctUid);
    CHECK(chosen.description == "T1 AXIAL");
    CHECK(chosen.slices.size() == 3u);
    if (!chosen.slices.empty()) {
      pet::DicomPixels pixels;
      CHECK(pet::loadDicomSlice(chosen.slices[0].path, chosen, pixels, error));
      CHECK(pixels.hu.size() == 16u);
    }
  }

  // Неизвестный UID — понятная ошибка со списком доступных серий.
  pet::DicomSeries missing;
  CHECK(!pet::scanDicom(folder.string(), missing, error, {}, "9.9.9"));
  CHECK(error.find("available") != std::string::npos);
  CHECK(error.find(ctUid) != std::string::npos);

  // DICOMDIR: иерархия, пути файлов и выбор серии по UID.
  const fs::path dirPath = folder / "DICOMDIR";
  writeFile(dirPath, makeDicomDir(ctUid, petUid));
  std::vector<pet::SeriesRecord> dirRecords;
  const bool dirListed = pet::listDicomSeries(dirPath.string(), dirRecords, error);
  if (!dirListed) std::cerr << "DICOMDIR list failed: " << error << "\n";
  CHECK(dirListed);
  CHECK(dirRecords.size() == 2u);
  if (dirRecords.size() == 2) {
    CHECK(dirRecords[0].fromDicomDir);
    CHECK(dirRecords[0].uid == ctUid);
    CHECK(dirRecords[0].seriesNumber == "1");
    CHECK(dirRecords[0].modality == "MR");
    CHECK(dirRecords[0].description == "T1 AXIAL");
    CHECK(dirRecords[0].patientName == "TEST^PATIENT");
    CHECK(dirRecords[0].studyUid == "1.2.3.9");
    CHECK(dirRecords[0].studyDate == "20261212");
    CHECK(dirRecords[0].studyDescription == "BRAIN PET/CT");
    CHECK(dirRecords[0].sliceCount == 3);
    CHECK(dirRecords[0].firstPath.find("s0.dcm") != std::string::npos);
    CHECK(dirRecords[1].uid == petUid);
    CHECK(dirRecords[1].seriesNumber == "2");
    CHECK(dirRecords[1].sliceCount == 5);
  }

  pet::DicomSeries fromDir;
  const bool dirOk = pet::scanDicom(dirPath.string(), fromDir, error, {}, ctUid);
  if (!dirOk) std::cerr << "DICOMDIR scan failed: " << error << "\n";
  CHECK(dirOk);
  CHECK(fromDir.seriesInstanceUid == ctUid);
  CHECK(fromDir.slices.size() == 3u);
  CHECK(fromDir.modality == "MR");

  // Папка с DICOMDIR внутри: список берётся из него, а не повторным обходом.
  std::vector<pet::SeriesRecord> rootRecords;
  CHECK(pet::listDicomSeries(folder.string(), rootRecords, error));
  CHECK(rootRecords.size() == 2u);
  if (!rootRecords.empty()) CHECK(rootRecords[0].fromDicomDir);

  fs::remove_all(folder, cleanup);
  if (failures != 0) {
    std::cerr << failures << " check(s) failed\n";
    return 1;
  }
  std::cout << "series selection tests passed\n";
  return 0;
}
