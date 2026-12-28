// DIMSE SCU: C-ECHO, C-FIND, C-STORE, C-MOVE и пересылка исследований.

#include "dicom_net.hpp"
#include "dicom_net_internal.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace pet {
namespace {

namespace d = pacs_detail;

struct Field {
  std::uint16_t group;
  std::uint16_t element;
  const char* vr;
  std::string value;
};

// Identifier кодируется в синтаксисе, который принял узел. PACS_A/W/C
// принимают только Implicit VR LE (1.2.840.10008.1.2): explicit-набор они
// не разбирают и рвут ассоциацию A-ABORT (source 0, reason 1).
std::vector<std::uint8_t> buildIdentifier(const std::vector<Field>& fields,
                                         const std::string& transferSyntax) {
  std::vector<std::uint8_t> out;
  const bool explicitVr = transferSyntax != d::kImplicitLe;
  // Порядок тегов по возрастанию обязателен (PS3.5): PACS_A/W/C (Jemys Medical)
  // на непосортированном identifier отвечают A-ABORT (source 0, reason 1).
  std::vector<Field> ordered = fields;
  std::stable_sort(ordered.begin(), ordered.end(), [](const Field& a, const Field& b) {
    return (static_cast<std::uint32_t>(a.group) << 16 | a.element) <
           (static_cast<std::uint32_t>(b.group) << 16 | b.element);
  });
  for (const Field& field : ordered) {
    if (explicitVr) {
      d::appendExplicit(out, field.group, field.element, field.vr, field.value);
      continue;
    }
    d::putU16(out, field.group);
    d::putU16(out, field.element);
    std::vector<std::uint8_t> bytes(field.value.begin(), field.value.end());
    if (bytes.size() % 2 != 0) bytes.push_back(std::string(field.vr) == "UI" ? '\0' : ' ');
    d::putU32(out, static_cast<std::uint32_t>(bytes.size()));
    out.insert(out.end(), bytes.begin(), bytes.end());
  }
  return out;
}

std::string statusText(std::uint16_t status) {
  char buffer[16];
  std::snprintf(buffer, sizeof(buffer), "0x%04X", status);
  return std::string(buffer);
}

// Смещение набора данных в файле DICOM Part 10: преамбула и метагруппа 0002
// в C-STORE не передаются, но объявленный TransferSyntaxUID нужен для контекста.
std::size_t datasetOffset(const std::vector<std::uint8_t>& bytes, std::string& syntax) {
  std::size_t pos = 0;
  syntax = d::kImplicitLe;
  if (bytes.size() >= 132 && std::memcmp(bytes.data() + 128, "DICM", 4) == 0) pos = 132;
  while (pos + 8 <= bytes.size()) {
    const std::uint16_t group = d::u16le(bytes.data() + pos);
    const std::uint16_t element = d::u16le(bytes.data() + pos + 2);
    if (group != 0x0002) break;
    const std::string vr(reinterpret_cast<const char*>(bytes.data() + pos + 4), 2);
    const bool longForm = vr == "OB" || vr == "OW" || vr == "OF" || vr == "SQ" ||
                          vr == "UT" || vr == "UN" || vr == "OD" || vr == "OL" ||
                          vr == "OV" || vr == "UR" || vr == "UC";
    const std::size_t header = longForm ? 12 : 8;
    const std::size_t length = longForm ? d::u32le(bytes.data() + pos + 8)
                                        : d::u16le(bytes.data() + pos + 6);
    if (length == 0xFFFFFFFFu || pos + header + length > bytes.size()) break;
    if (element == 0x0010) {
      syntax = d::trim(std::string(reinterpret_cast<const char*>(bytes.data() + pos + header),
                                   length));
    }
    pos += header + length;
  }
  return pos;
}

std::vector<std::uint8_t> readFileBytes(const std::filesystem::path& path, std::string& error) {
  std::ifstream stream(path, std::ios::binary);
  if (!stream) {
    error = "cannot open " + path.string();
    return {};
  }
  stream.seekg(0, std::ios::end);
  const std::streamoff size = stream.tellg();
  if (size <= 0) {
    error = "empty file " + path.string();
    return {};
  }
  stream.seekg(0, std::ios::beg);
  std::vector<std::uint8_t> bytes(static_cast<std::size_t>(size));
  stream.read(reinterpret_cast<char*>(bytes.data()), size);
  return bytes;
}

bool openScu(d::Association& association, const PacsNode& node, const std::string& localAe,
             const std::vector<std::string>& sopClasses, std::string& error) {
  if (sopClasses.empty() || !association.connectAsScu(node, localAe, sopClasses, error)) {
    if (error.empty()) error = "no SOP classes requested";
    return false;
  }
  return true;
}

bool readResponse(d::Association& association, std::vector<d::Element>& command,
                  std::vector<std::uint8_t>& dataset, std::uint8_t& pcid, std::string& error) {
  return association.readDimse(command, dataset, pcid, error);
}

std::uint16_t responseStatus(const std::vector<d::Element>& command) {
  return d::u16Of(command, 0x0000, 0x0900);
}

bool closeScu(d::Association& association) {
  std::string ignored;
  return association.release(ignored);
}

}  // namespace

const PacsNode* PacsDirectory::find(const std::string& aeTitle) const {
  for (const PacsNode& node : nodes) {
    if (node.aeTitle == aeTitle) return &node;
  }
  return nullptr;
}

bool PacsDirectory::add(const PacsNode& node, std::string& error) {
  if (node.aeTitle.empty() || node.aeTitle.size() > 16 || node.port == 0) {
    error = "AE title must be 1..16 characters and port must be non-zero";
    return false;
  }
  for (PacsNode& existing : nodes) {
    if (existing.aeTitle == node.aeTitle) {
      existing = node;
      return true;
    }
  }
  nodes.push_back(node);
  return true;
}

bool loadPacsDirectory(const std::string& text, PacsDirectory& directory, std::string& error) {
  directory.nodes.clear();
  std::istringstream stream(text);
  std::string line;
  int number = 0;
  while (std::getline(stream, line)) {
    ++number;
    if (!line.empty() && line.back() == '\r') line.pop_back();
    if (line.empty() || line[0] == '#') continue;
    const std::size_t first = line.find('|');
    const std::size_t second = first == std::string::npos ? std::string::npos : line.find('|', first + 1);
    if (first == std::string::npos || second == std::string::npos) {
      error = "line " + std::to_string(number) + ": expected AE|host|port";
      return false;
    }
    const std::string portText = line.substr(second + 1);
    char* end = nullptr;
    const long port = std::strtol(portText.c_str(), &end, 10);
    if (end == portText.c_str() || port < 1 || port > 65535) {
      error = "line " + std::to_string(number) + ": bad port";
      return false;
    }
    PacsNode node;
    node.aeTitle = line.substr(0, first);
    node.host = line.substr(first + 1, second - first - 1);
    node.port = static_cast<std::uint16_t>(port);
    if (!directory.add(node, error)) {
      error = "line " + std::to_string(number) + ": " + error;
      return false;
    }
  }
  return true;
}

std::string savePacsDirectory(const PacsDirectory& directory) {
  std::string out;
  for (const PacsNode& node : directory.nodes) {
    out += node.aeTitle + "|" + node.host + "|" + std::to_string(node.port) + "\n";
  }
  return out;
}

bool PacsClient::echo(const PacsNode& node, std::string& error) const {
  d::Association association;
  if (!openScu(association, node, localAe_, {d::kVerification}, error)) return false;
  const d::Context* context = association.contextFor(d::kVerification);
  if (!context) {
    error = "Verification SOP Class not accepted";
    return false;
  }
  if (!association.sendDimse(
          context->id,
          d::buildCommand(0x0030, 1, d::kVerification, false, {}, /*withPriority=*/false),
          nullptr, error)) {
    return false;
  }
  std::vector<d::Element> command;
  std::vector<std::uint8_t> dataset;
  std::uint8_t pcid = 0;
  if (!readResponse(association, command, dataset, pcid, error)) {
    error += " (pcid=" + std::to_string(context->id) + ", syntax=" +
             context->transferSyntax + ")";
    return false;
  }
  const std::uint16_t status = responseStatus(command);
  closeScu(association);
  if (status != d::kStatusSuccess) {
    error = "C-ECHO status " + statusText(status);
    return false;
  }
  return true;
}

bool PacsClient::findStudies(const PacsNode& node, const PacsQuery& query,
                             std::vector<PacsStudy>& studies, std::string& error) const {
  studies.clear();
  // "*" в имени — не DICOM-wildcard на строгих узлах (PACS_A/W/C): шлют A-ABORT.
  PacsQuery q = query;
  if (q.patientName == "*" || q.patientName == "%") q.patientName.clear();

  auto parsePending = [&](const d::Context* context, const std::vector<std::uint8_t>& dataset) {
    const std::vector<d::Element> fields =
        d::parseElements(dataset.data(), dataset.size(), context->transferSyntax == d::kExplicitLe);
    PacsStudy study;
    study.patientName = d::textOf(fields, 0x0010, 0x0010);
    study.patientId = d::textOf(fields, 0x0010, 0x0020);
    study.studyDate = d::textOf(fields, 0x0008, 0x0020);
    study.studyDescription = d::textOf(fields, 0x0008, 0x1030);
    study.studyInstanceUid = d::textOf(fields, 0x0020, 0x000D);
    study.modalities = d::textOf(fields, 0x0008, 0x0061);
    study.seriesCount = static_cast<int>(
        std::strtol(d::textOf(fields, 0x0020, 0x1206).c_str(), nullptr, 10));
    study.patientBirthDate = d::textOf(fields, 0x0010, 0x0030);
    study.accessionNumber = d::textOf(fields, 0x0008, 0x0050);
    study.studyTime = d::textOf(fields, 0x0008, 0x0030);
    studies.push_back(std::move(study));
  };

  auto runFind = [&](const char* sopClass, const char* level) -> bool {
    studies.clear();
    error.clear();
    d::Association association;
    if (!openScu(association, node, localAe_, {sopClass}, error)) return false;
    const d::Context* context = association.contextFor(sopClass);
    if (!context) {
      error = std::string(sopClass) + " not accepted";
      return false;
    }
    // Минимальный identifier: строгие GE/PACS_* рвут ассоциацию на лишних return key.
    std::vector<Field> fields;
    fields.push_back({0x0008, 0x0005, "CS", "ISO_IR 100"});
    fields.push_back({0x0008, 0x0052, "CS", level});
    fields.push_back({0x0010, 0x0010, "PN", q.patientName});
    fields.push_back({0x0010, 0x0020, "LO", q.patientId});
    fields.push_back({0x0008, 0x0020, "DA", q.studyDate});
    if (!q.studyInstanceUid.empty()) fields.push_back({0x0020, 0x000D, "UI", q.studyInstanceUid});
    else fields.push_back({0x0020, 0x000D, "UI", ""});
    fields.push_back({0x0008, 0x1030, "LO", ""});
    fields.push_back({0x0008, 0x0061, "CS", ""});
    fields.push_back({0x0020, 0x1206, "IS", ""});
    fields.push_back({0x0010, 0x0030, "DA", ""});
    fields.push_back({0x0008, 0x0050, "SH", ""});
    fields.push_back({0x0008, 0x0030, "TM", ""});
    const std::vector<std::uint8_t> identifier = buildIdentifier(fields, context->transferSyntax);
    if (!association.sendDimse(context->id, d::buildCommand(0x0020, 1, sopClass, true, {}),
                               &identifier, error)) {
      return false;
    }
    while (true) {
      std::vector<d::Element> command;
      std::vector<std::uint8_t> dataset;
      std::uint8_t pcid = 0;
      if (!readResponse(association, command, dataset, pcid, error)) return false;
      const std::uint16_t status = responseStatus(command);
      if (status == d::kStatusPending && !dataset.empty()) {
        parsePending(context, dataset);
        continue;
      }
      closeScu(association);
      if (status != d::kStatusSuccess && status != d::kStatusWarning) {
        error = "C-FIND status " + statusText(status);
        return false;
      }
      return true;
    }
  };

  if (runFind(d::kStudyRootFind, "STUDY")) return true;
  const std::string studyError = error;
  // Строгие PACS_* иногда принимают только Patient Root.
  if (runFind(d::kPatientRootFind, "STUDY")) return true;
  if (error.empty()) error = studyError;
  else error = studyError + "; PatientRoot: " + error;
  return false;
}

bool PacsClient::findSeries(const PacsNode& node, const std::string& studyUid,
                            std::vector<PacsSeries>& series, std::string& error) const {
  series.clear();
  d::Association association;
  if (!openScu(association, node, localAe_, {d::kStudyRootFind}, error)) return false;
  const d::Context* context = association.contextFor(d::kStudyRootFind);
  if (!context) {
    error = "Study Root FIND not accepted";
    return false;
  }
  const std::vector<std::uint8_t> identifier = buildIdentifier({
      {0x0008, 0x0052, "CS", "SERIES"},
      {0x0020, 0x000D, "UI", studyUid},
      {0x0020, 0x000E, "UI", ""},
      {0x0008, 0x0060, "CS", ""},
      {0x0008, 0x103E, "LO", ""},
      {0x0020, 0x0011, "IS", ""},
      {0x0020, 0x1209, "IS", ""},
  }, context->transferSyntax);
  if (!association.sendDimse(context->id,
                             d::buildCommand(0x0020, 1, d::kStudyRootFind, true, {}),
                             &identifier, error)) {
    return false;
  }
  while (true) {
    std::vector<d::Element> command;
    std::vector<std::uint8_t> dataset;
    std::uint8_t pcid = 0;
    if (!readResponse(association, command, dataset, pcid, error)) return false;
    const std::uint16_t status = responseStatus(command);
    if (status == d::kStatusPending && !dataset.empty()) {
      const std::vector<d::Element> fields =
          d::parseElements(dataset.data(), dataset.size(), context->transferSyntax == d::kExplicitLe);
      PacsSeries entry;
      entry.studyInstanceUid = d::textOf(fields, 0x0020, 0x000D);
      entry.seriesInstanceUid = d::textOf(fields, 0x0020, 0x000E);
      entry.modality = d::textOf(fields, 0x0008, 0x0060);
      entry.seriesDescription = d::textOf(fields, 0x0008, 0x103E);
      entry.seriesNumber = d::textOf(fields, 0x0020, 0x0011);
      entry.imageCount = static_cast<int>(
          std::strtol(d::textOf(fields, 0x0020, 0x1209).c_str(), nullptr, 10));
      series.push_back(std::move(entry));
      continue;
    }
    closeScu(association);
    if (status != d::kStatusSuccess && status != d::kStatusWarning) {
      error = "C-FIND SERIES status " + statusText(status);
      return false;
    }
    return true;
  }
}

bool PacsClient::storeDataset(const PacsNode& node, const std::string& sopClassUid,
                              const std::string& sopInstanceUid,
                              const std::vector<std::uint8_t>& dataset,
                              const std::string& transferSyntax, std::string& error,
                              int uidPlacement) const {
  d::Association association;
  if (transferSyntax != d::kExplicitLe && d::isSupportedTransferSyntax(transferSyntax)) {
    // Предлагаем исходный синтаксис: сжатые и Implicit VR данные уходят без изменений.
    if (!association.connectAsScu(node, localAe_, d::storageClasses(), error, transferSyntax))
      return false;
  } else if (!openScu(association, node, localAe_, d::storageClasses(), error)) {
    return false;
  }
  const d::Context* context = association.contextFor(sopClassUid);
  if (!context) {
    error = "Storage SOP Class " + sopClassUid + " not accepted";
    return false;
  }
  if (context->transferSyntax != transferSyntax) {
    error = "transfer syntax mismatch: PACS accepted " + context->transferSyntax +
            ", file uses " + transferSyntax;
    return false;
  }
  std::vector<d::Element> extra;
  // Affected SOP Instance UID — (0000,1000). (0000,0003) это Requested SOP
  // Class UID; свой клиент раньше клал туда instance UID, и loopback сходился
  // только сам с собой. Реальный PACS пишет (0000,1000).
  if (uidPlacement != 2) {
    d::addCommandText(extra, 0x1000, "UI", sopInstanceUid);
  }
  if (uidPlacement == 0) {
    d::addCommandText(extra, 0x0003, "UI", sopInstanceUid);
  }
  if (!association.sendDimse(context->id,
                             d::buildCommand(0x0001, 1, sopClassUid, true, extra), &dataset,
                             error)) {
    return false;
  }
  std::vector<d::Element> command;
  std::vector<std::uint8_t> reply;
  std::uint8_t pcid = 0;
  if (!readResponse(association, command, reply, pcid, error)) return false;
  const std::uint16_t status = responseStatus(command);
  closeScu(association);
  if (status != d::kStatusSuccess && status != d::kStatusWarning) {
    error = "C-STORE status " + statusText(status);
    return false;
  }
  return true;
}

bool PacsClient::store(const PacsNode& node, const std::filesystem::path& file,
                       std::string& error) const {
  const std::vector<std::uint8_t> bytes = readFileBytes(file, error);
  if (bytes.empty()) return false;
  std::string syntax;
  const std::size_t offset = datasetOffset(bytes, syntax);
  if (offset >= bytes.size()) {
    error = "no dataset in " + file.string();
    return false;
  }
  const std::vector<std::uint8_t> dataset(bytes.begin() + static_cast<std::ptrdiff_t>(offset),
                                          bytes.end());
  const std::vector<d::Element> fields =
      d::parseElements(dataset.data(), dataset.size(), syntax != d::kImplicitLe);
  const std::string sopClass = d::textOf(fields, 0x0008, 0x0016);
  const std::string sopInstance = d::textOf(fields, 0x0008, 0x0018);
  if (sopClass.empty() || sopInstance.empty()) {
    error = "missing SOP Class/Instance UID in " + file.string();
    return false;
  }
  if (!d::isSupportedTransferSyntax(syntax)) {
    error = "unsupported transfer syntax " + syntax;
    return false;
  }
  return storeDataset(node, sopClass, sopInstance, dataset, syntax, error);
}

bool PacsClient::forwardStudy(const PacsNode& source, const std::string& destinationAe,
                              const std::string& studyUid, std::string& error) const {
  d::Association association;
  if (!openScu(association, source, localAe_, {d::kStudyRootMove}, error)) return false;
  const d::Context* context = association.contextFor(d::kStudyRootMove);
  if (!context) {
    error = "Study Root MOVE not accepted";
    return false;
  }
  const std::vector<std::uint8_t> identifier = buildIdentifier({
      {0x0008, 0x0052, "CS", "STUDY"},
      {0x0020, 0x000D, "UI", studyUid},
  }, context->transferSyntax);
  std::vector<d::Element> extra;
  d::addCommandText(extra, 0x0600, "AE", destinationAe);
  if (!association.sendDimse(context->id,
                             d::buildCommand(0x0021, 1, d::kStudyRootMove, true, extra),
                             &identifier, error)) {
    return false;
  }
  while (true) {
    std::vector<d::Element> command;
    std::vector<std::uint8_t> dataset;
    std::uint8_t pcid = 0;
    if (!readResponse(association, command, dataset, pcid, error)) return false;
    const std::uint16_t status = responseStatus(command);
    if (status == d::kStatusPending) continue;
    closeScu(association);
    if (status == d::kStatusSuccess || status == d::kStatusWarning) return true;
    const std::string comment = d::textOf(command, 0x0000, 0x0902);
    error = "C-MOVE status " + statusText(status) +
            (comment.empty() ? "" : ": " + comment) +
            " (destination " + destinationAe + ", study " + studyUid + ")";
    return false;
  }
}

bool PacsClient::forwardSeries(const PacsNode& source, const std::string& destinationAe,
                               const std::string& studyUid, const std::string& seriesUid,
                               std::string& error) const {
  d::Association association;
  if (!openScu(association, source, localAe_, {d::kStudyRootMove}, error)) return false;
  const d::Context* context = association.contextFor(d::kStudyRootMove);
  if (!context) {
    error = "Study Root MOVE not accepted";
    return false;
  }
  const std::vector<std::uint8_t> identifier = buildIdentifier({
      {0x0008, 0x0052, "CS", "SERIES"},
      {0x0020, 0x000D, "UI", studyUid},
      {0x0020, 0x000E, "UI", seriesUid},
  }, context->transferSyntax);
  std::vector<d::Element> extra;
  d::addCommandText(extra, 0x0600, "AE", destinationAe);
  if (!association.sendDimse(context->id,
                             d::buildCommand(0x0021, 1, d::kStudyRootMove, true, extra),
                             &identifier, error)) {
    return false;
  }
  while (true) {
    std::vector<d::Element> command;
    std::vector<std::uint8_t> dataset;
    std::uint8_t pcid = 0;
    if (!readResponse(association, command, dataset, pcid, error)) return false;
    const std::uint16_t status = responseStatus(command);
    if (status == d::kStatusPending) continue;
    closeScu(association);
    if (status == d::kStatusSuccess || status == d::kStatusWarning) return true;
    const std::string comment = d::textOf(command, 0x0000, 0x0902);
    error = "C-MOVE SERIES status " + statusText(status) +
            (comment.empty() ? "" : ": " + comment) +
            " (destination " + destinationAe + ", study " + studyUid +
            ", series " + seriesUid + ")";
    return false;
  }
}

bool PacsClient::forwardViaLocal(const PacsNode& source, const PacsNode& destination,
                                 const std::string& studyUid, const PacsDirectory& directory,
                                 PacsProgress progress, std::string& error,
                                 std::uint16_t localPort) const {
  const std::filesystem::path folder =
      std::filesystem::temp_directory_path() / ("pet-pacs-forward-" + localAe_);
  std::error_code code;
  std::filesystem::remove_all(folder, code);
  std::filesystem::create_directories(folder, code);
  // Порт прослушивания должен совпадать с тем, что прописан для нашего AE
  // в каталоге узлов: PACS шлёт C-STORE именно туда. Иначе локальный SCP
  // поднимается на случайном порту и не получает ни одного файла.
  std::uint16_t port = localPort;
  if (port == 0) {
    if (const PacsNode* self = directory.find(localAe_)) port = self->port;
  }
  PacsScpOptions options;
  options.aeTitle = localAe_;
  options.port = port;
  options.folder = folder;
  options.directory = directory;
  PacsScp local;
  if (!local.start(options, error)) return false;
  const bool moved = forwardStudy(source, localAe_, studyUid, error);
  const std::vector<std::filesystem::path> files = local.received();
  local.stop();
  if (!moved) return false;
  if (files.empty()) {
    error = "C-MOVE completed but no files were received";
    return false;
  }
  std::size_t done = 0;
  for (const std::filesystem::path& file : files) {
    if (!store(destination, file, error)) return false;
    ++done;
    if (progress.onFile) progress.onFile(done, files.size());
  }
  std::filesystem::remove_all(folder, code);
  return true;
}

}  // namespace pet
