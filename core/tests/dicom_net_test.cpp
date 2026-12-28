// Проверка DIMSE на loopback: два узла PACS, запросы и пересылка исследования.

#include "dicom_net.hpp"

#include <chrono>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <thread>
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
  out.push_back(static_cast<std::uint8_t>(value >> 8));
}
void putU32(std::vector<std::uint8_t>& out, std::uint32_t value) {
  for (int i = 0; i < 4; ++i) out.push_back(static_cast<std::uint8_t>(value >> (8 * i)));
}

void element(std::vector<std::uint8_t>& out, std::uint16_t group, std::uint16_t tag,
             const char* vr, const std::string& value) {
  putU16(out, group);
  putU16(out, tag);
  const std::string type(vr);
  out.insert(out.end(), type.begin(), type.end());
  std::vector<std::uint8_t> bytes(value.begin(), value.end());
  if (bytes.size() % 2 != 0) bytes.push_back(type == "UI" ? '\0' : ' ');
  const bool longForm = type == "OB" || type == "OW" || type == "SQ" || type == "UN";
  if (longForm) {
    putU16(out, 0);
    putU32(out, static_cast<std::uint32_t>(bytes.size()));
  } else {
    putU16(out, static_cast<std::uint16_t>(bytes.size()));
  }
  out.insert(out.end(), bytes.begin(), bytes.end());
}

std::vector<std::uint8_t> makeImage(const std::string& sopInstance) {
  std::vector<std::uint8_t> meta;
  element(meta, 0x0002, 0x0010, "UI", "1.2.840.10008.1.2.1");
  element(meta, 0x0002, 0x0002, "UI", "1.2.840.10008.5.1.4.1.1.2");
  element(meta, 0x0002, 0x0003, "UI", sopInstance);
  std::vector<std::uint8_t> groupLength;
  putU32(groupLength, static_cast<std::uint32_t>(meta.size()));

  std::vector<std::uint8_t> out(128, 0);
  out.insert(out.end(), {'D', 'I', 'C', 'M'});
  element(out, 0x0002, 0x0000, "UL", std::string(groupLength.begin(), groupLength.end()));
  out.insert(out.end(), meta.begin(), meta.end());
  element(out, 0x0008, 0x0016, "UI", "1.2.840.10008.5.1.4.1.1.2");
  element(out, 0x0008, 0x0018, "UI", sopInstance);
  element(out, 0x0008, 0x0060, "CS", "CT");
  element(out, 0x0010, 0x0010, "PN", "TEST^PATIENT");
  element(out, 0x0010, 0x0020, "LO", "P1");
  element(out, 0x0008, 0x0020, "DA", "20261212");
  element(out, 0x0008, 0x1030, "LO", "BRAIN PET/CT");
  element(out, 0x0020, 0x000D, "UI", "1.2.3.9");
  element(out, 0x0020, 0x000E, "UI", "1.2.3.10");
  element(out, 0x0008, 0x103E, "LO", "AXIAL");
  element(out, 0x0020, 0x0011, "IS", "1");
  std::vector<std::uint8_t> rows;
  putU16(rows, 2);
  element(out, 0x0028, 0x0010, "US", std::string(rows.begin(), rows.end()));
  element(out, 0x0028, 0x0011, "US", std::string(rows.begin(), rows.end()));
  element(out, 0x7FE0, 0x0010, "OW", std::string(8, '\0'));
  return out;
}

void write(const fs::path& path, const std::vector<std::uint8_t>& bytes) {
  std::ofstream stream(path, std::ios::binary);
  stream.write(reinterpret_cast<const char*>(bytes.data()),
               static_cast<std::streamsize>(bytes.size()));
}

bool waitFor(const std::function<bool()>& ready, int seconds = 8) {
  for (int i = 0; i < seconds * 20; ++i) {
    if (ready()) return true;
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
  }
  return ready();
}

}  // namespace

int main() {
  const fs::path base = fs::temp_directory_path() / "pet-dicom-net-test";
  std::error_code cleanup;
  fs::remove_all(base, cleanup);
  const fs::path folderA = base / "pacsA";
  const fs::path folderB = base / "pacsB";
  fs::create_directories(folderA);
  fs::create_directories(folderB);
  const std::string studyUid = "1.2.3.9";
  const std::string instance = "1.2.3.4.5.6.7";
  write(folderA / "image.dcm", makeImage(instance));

  pet::PacsDirectory directory;
  std::string error;
  CHECK(pet::loadPacsDirectory("# узлы\n", directory, error));
  CHECK(directory.nodes.empty());
  CHECK(pet::loadPacsDirectory("PACSA|127.0.0.1|11120\nPACSB|127.0.0.1|11121\n",
                               directory, error));
  CHECK(directory.nodes.size() == 2u);
  CHECK(directory.find("PACSB") != nullptr);
  CHECK(pet::savePacsDirectory(directory).find("PACSA|127.0.0.1|11120") != std::string::npos);
  CHECK(!pet::loadPacsDirectory("BROKEN|line", directory, error));
  CHECK(!error.empty());

  pet::PacsScpOptions optionsA;
  optionsA.aeTitle = "PACSA";
  optionsA.folder = folderA;
  pet::PacsScpOptions optionsB;
  optionsB.aeTitle = "PACSB";
  optionsB.folder = folderB;
  pet::PacsScp scpA, scpB;
  bool startedA = scpA.start(optionsA, error);
  if (!startedA) std::cerr << "PACSA start: " << error << "\n";
  bool startedB = scpB.start(optionsB, error);
  if (!startedB) std::cerr << "PACSB start: " << error << "\n";
  CHECK(startedA);
  CHECK(startedB);
  if (!startedA || !startedB) return 1;
  // Сначала узнаём свободные порты, затем перезапускаем узлы уже с картой
  // маршрутов: C-MOVE разрешает AE-заголовок получателя по этой карте.
  const std::uint16_t portA = scpA.port();
  const std::uint16_t portB = scpB.port();
  scpA.stop();
  scpB.stop();
  pet::PacsNode nodeA{"PACSA", "127.0.0.1", portA};
  pet::PacsNode nodeB{"PACSB", "127.0.0.1", portB};
  pet::PacsDirectory route;
  std::string routeError;
  CHECK(route.add(nodeA, routeError));
  CHECK(route.add(nodeB, routeError));
  optionsA.port = portA;
  optionsB.port = portB;
  optionsA.directory = route;
  optionsB.directory = route;
  startedA = scpA.start(optionsA, error);
  startedB = scpB.start(optionsB, error);
  if (!startedA) std::cerr << "PACSA restart: " << error << "\n";
  if (!startedB) std::cerr << "PACSB restart: " << error << "\n";
  CHECK(startedA);
  CHECK(startedB);
  if (!startedA || !startedB) return 1;

  pet::PacsClient client("PETVIEWER");
  CHECK(client.echo(nodeA, error));
  CHECK(client.echo(nodeB, error));

  std::vector<pet::PacsStudy> studies;
  const bool found = client.findStudies(nodeA, {}, studies, error);
  if (!found) std::cerr << "findStudies: " << error << "\n";
  CHECK(found);
  CHECK(studies.size() == 1u);
  if (!studies.empty()) {
    CHECK(studies[0].studyInstanceUid == studyUid);
    CHECK(studies[0].patientName == "TEST^PATIENT");
    CHECK(studies[0].patientId == "P1");
    CHECK(studies[0].studyDate == "20261212");
    CHECK(studies[0].modalities == "CT");
    CHECK(studies[0].seriesCount == 1);
  }
  std::vector<pet::PacsStudy> narrowed;
  pet::PacsQuery query;
  query.patientId = "P1";
  CHECK(client.findStudies(nodeA, query, narrowed, error));
  CHECK(narrowed.size() == 1u);
  narrowed.clear();
  query.patientId = "NOBODY";
  CHECK(client.findStudies(nodeA, query, narrowed, error));
  CHECK(narrowed.empty());

  std::vector<pet::PacsSeries> series;
  const bool foundSeries = client.findSeries(nodeA, studyUid, series, error);
  if (!foundSeries) std::cerr << "findSeries: " << error << "\n";
  CHECK(foundSeries);
  CHECK(series.size() == 1u);
  if (!series.empty()) {
    CHECK(series[0].seriesInstanceUid == "1.2.3.10");
    CHECK(series[0].modality == "CT");
    CHECK(series[0].imageCount == 1);
  }

  // Прямая пересылка между PACS: PACSA сам открывает соединение к PACSB.
  const bool forwarded = client.forwardStudy(nodeA, "PACSB", studyUid, error);
  if (!forwarded) std::cerr << "forwardStudy: " << error << "\n";
  CHECK(forwarded);
  CHECK(waitFor([&] { return !scpB.received().empty(); }));
  CHECK(fs::exists(folderB / (instance + ".dcm")));
  std::vector<pet::PacsStudy> atB;
  CHECK(client.findStudies(nodeB, {}, atB, error));
  CHECK(atB.size() == 1u);
  if (!atB.empty()) CHECK(atB[0].studyInstanceUid == studyUid);

  // Неизвестный получатель: честная ошибка, а не «тихий успех».
  CHECK(!client.forwardStudy(nodeA, "UNKNOWN_AE", studyUid, error));
  CHECK(error.find("0xA801") != std::string::npos);

  // Запасной путь: забрать исследование локально и отправить получателю.
  pet::PacsDirectory localRoute = route;
  std::string addError;
  CHECK(localRoute.add({"PETVIEWER", "127.0.0.1", 11234}, addError));
  optionsA.directory = localRoute;
  scpA.stop();
  CHECK(scpA.start(optionsA, error));
  std::size_t progressCalls = 0;
  pet::PacsProgress progress;
  progress.onFile = [&](std::size_t done, std::size_t total) {
    if (done == total) ++progressCalls;
  };
  const fs::path folderC = base / "pacsC";
  fs::create_directories(folderC);
  pet::PacsScpOptions optionsC;
  optionsC.aeTitle = "PACSC";
  optionsC.folder = folderC;
  optionsC.directory = route;
  pet::PacsScp scpC;
  CHECK(scpC.start(optionsC, error));
  pet::PacsNode nodeC{"PACSC", "127.0.0.1", scpC.port()};
  const bool viaLocal = client.forwardViaLocal(nodeA, nodeC, studyUid, route, progress, error,
                                               11234);
  if (!viaLocal) std::cerr << "forwardViaLocal: " << error << "\n";
  CHECK(viaLocal);
  CHECK(progressCalls == 1u);
  CHECK(fs::exists(folderC / (instance + ".dcm")));

  // Несколько экземпляров одного исследования не должны схлопнуться в один файл.
  const std::string instance2 = "1.2.3.4.5.6.8";
  const std::string instance3 = "1.2.3.4.5.6.9";
  write(folderA / "image2.dcm", makeImage(instance2));
  write(folderA / "image3.dcm", makeImage(instance3));
  const bool movedMany = client.forwardStudy(nodeA, "PACSB", studyUid, error);
  if (!movedMany) std::cerr << "forwardStudy many: " << error << "\n";
  CHECK(movedMany);
  CHECK(waitFor([&] {
    return fs::exists(folderB / (instance2 + ".dcm")) && fs::exists(folderB / (instance3 + ".dcm"));
  }));
  CHECK(fs::exists(folderB / (instance + ".dcm")));
  CHECK(fs::exists(folderB / (instance2 + ".dcm")));
  CHECK(fs::exists(folderB / (instance3 + ".dcm")));

  auto datasetOf = [](const std::string& sop) {
    std::vector<std::uint8_t> out;
    element(out, 0x0008, 0x0016, "UI", "1.2.840.10008.5.1.4.1.1.2");
    element(out, 0x0008, 0x0018, "UI", sop);
    element(out, 0x0008, 0x0060, "CS", "CT");
    element(out, 0x0020, 0x000D, "UI", "1.2.3.11");
    element(out, 0x0020, 0x000E, "UI", "1.2.3.12");
    std::vector<std::uint8_t> rows;
    putU16(rows, 2);
    element(out, 0x0028, 0x0010, "US", std::string(rows.begin(), rows.end()));
    element(out, 0x0028, 0x0011, "US", std::string(rows.begin(), rows.end()));
    element(out, 0x7FE0, 0x0010, "OW", std::string(8, '\0'));
    return out;
  };
  const std::string syntax = "1.2.840.10008.1.2.1";
  const std::string sopClass = "1.2.840.10008.5.1.4.1.1.2";
  // Командный UID один и тот же, в наборе — разные: так ведёт себя PACS,
  // который не кладёт Affected SOP Instance UID, и срезы затирали unknown.dcm.
  const char* distinct[] = {"1.2.9.1", "1.2.9.2", "1.2.9.3"};
  for (const char* uid : distinct) {
    const bool stored = client.storeDataset(nodeB, sopClass, "1.2.9.SAME", datasetOf(uid), syntax,
                                            error, 2);
    if (!stored) std::cerr << "store dataset-only " << uid << ": " << error << "\n";
    CHECK(stored);
  }
  for (const char* uid : distinct) CHECK(fs::exists(folderB / (std::string(uid) + ".dcm")));
  CHECK(!fs::exists(folderB / "unknown.dcm"));
  CHECK(!fs::exists(folderB / "1.2.9.SAME.dcm"));
  // Совместимый отправитель пишет только (0000,1000).
  const char* affected[] = {"1.2.9.4", "1.2.9.5"};
  for (const char* uid : affected) {
    CHECK(client.storeDataset(nodeB, sopClass, uid, datasetOf(uid), syntax, error, 1));
    CHECK(fs::exists(folderB / (std::string(uid) + ".dcm")));
  }

  scpA.stop();
  scpB.stop();
  scpC.stop();
  fs::remove_all(base, cleanup);
  if (failures != 0) {
    std::cerr << failures << " check(s) failed\n";
    return 1;
  }
  std::cout << "dicom net tests passed\n";
  return 0;
}
