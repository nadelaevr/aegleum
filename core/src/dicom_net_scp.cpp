// Storage SCP: приём C-ECHO/C-FIND/C-STORE и пересылка по C-MOVE.

#include "dicom_net.hpp"
#include "dicom_net_internal.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <atomic>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>

namespace pet {
namespace {

namespace d = pacs_detail;

struct RequestedContext {
  std::uint8_t id = 0;
  std::string abstractSyntax;
  std::vector<std::string> syntaxes;
  std::uint8_t result = 3;  // abstract-syntax-not-supported
  std::string chosenSyntax = d::kExplicitLe;
};

bool knownClass(const std::string& uid) {
  return uid == d::kVerification || uid == d::kStudyRootFind || uid == d::kStudyRootMove ||
         d::isStorageClass(uid);
}

std::vector<RequestedContext> parseRequest(const std::vector<std::uint8_t>& body,
                                           std::string& calledAe, std::string& callingAe,
                                           std::uint32_t& maxPdu) {
  calledAe = d::trim(std::string(reinterpret_cast<const char*>(body.data() + 4), 16));
  callingAe = d::trim(std::string(reinterpret_cast<const char*>(body.data() + 20), 16));
  std::vector<RequestedContext> contexts;
  std::size_t pos = 68;
  while (pos + 4 <= body.size()) {
    const std::uint8_t type = body[pos];
    const std::size_t length = d::u16be(body.data() + pos + 2);
    const std::size_t end = std::min(body.size(), pos + 4 + length);
    if (type == 0x20 && length >= 4) {
      RequestedContext context;
      context.id = body[pos + 4];
      std::size_t p = pos + 8;
      while (p + 4 <= end) {
        const std::uint8_t subType = body[p];
        const std::size_t subLength = d::u16be(body.data() + p + 2);
        // UID в пункте ассоциации добит нулём до чётной длины — срезаем.
        const std::string value =
            d::trim(std::string(reinterpret_cast<const char*>(body.data() + p + 4), subLength));
        if (subType == 0x30) context.abstractSyntax = value;
        if (subType == 0x40) context.syntaxes.push_back(value);
        p += 4 + subLength;
      }
      contexts.push_back(context);
    } else if (type == 0x50) {
      std::size_t p = pos + 4;
      while (p + 4 <= end) {
        const std::uint8_t subType = body[p];
        const std::size_t subLength = d::u16be(body.data() + p + 2);
        if (subType == 0x51 && subLength >= 4) {
          maxPdu = std::min<std::uint32_t>(d::kMaxPdu, d::u32be(body.data() + p + 4));
        }
        p += 4 + subLength;
      }
    }
    pos = end;
  }
  return contexts;
}

std::vector<std::uint8_t> buildAccept(const std::string& calledAe, const std::string& callingAe,
                                      std::vector<RequestedContext>& contexts,
                                      std::uint32_t maxPdu) {
  std::vector<std::uint8_t> body;
  d::putU16be(body, 0x0001);
  d::putU16be(body, 0x0000);
  // AE-заголовки — ровно 16 байт, добитые пробелами (PS3.8).
  for (int i = 0; i < 16; ++i) {
    body.push_back(i < static_cast<int>(calledAe.size()) ? calledAe[i] : ' ');
  }
  for (int i = 0; i < 16; ++i) {
    body.push_back(i < static_cast<int>(callingAe.size()) ? callingAe[i] : ' ');
  }
  for (int i = 0; i < 32; ++i) body.push_back(0);
  d::appendUidItem(body, 0x10, d::kApplicationContext);
  for (RequestedContext& context : contexts) {
    if (!knownClass(context.abstractSyntax)) {
      context.result = 3;
    } else {
      bool found = false;
      for (const std::string& syntax : context.syntaxes) {
        if (syntax == d::kExplicitLe || syntax == d::kImplicitLe) {
          context.chosenSyntax = syntax;
          found = true;
          break;
        }
      }
      if (!found) {
        for (const std::string& syntax : context.syntaxes) {
          if (d::isSupportedTransferSyntax(syntax)) {
            context.chosenSyntax = syntax;
            found = true;
            break;
          }
        }
      }
      context.result = found ? 0 : 4;  // 4 = transfer syntaxes not supported
    }
    std::vector<std::uint8_t> item;
    item.push_back(context.id);
    item.push_back(0);
    item.push_back(context.result);
    item.push_back(0);
    d::appendUidItem(item, 0x40, context.chosenSyntax);
    d::appendAssocItem(body, 0x21, item);
  }
  std::vector<std::uint8_t> user;
  std::vector<std::uint8_t> maxLength;
  maxLength.push_back(static_cast<std::uint8_t>((maxPdu >> 24) & 0xFF));
  maxLength.push_back(static_cast<std::uint8_t>((maxPdu >> 16) & 0xFF));
  maxLength.push_back(static_cast<std::uint8_t>((maxPdu >> 8) & 0xFF));
  maxLength.push_back(static_cast<std::uint8_t>(maxPdu & 0xFF));
  d::appendAssocItem(user, 0x51, maxLength);
  d::appendUidItem(user, 0x52, d::kImplementationClass);
  d::appendAssocText(user, 0x55, std::string("PETVIEWER_SCP_1"));
  d::appendAssocItem(body, 0x50, user);
  return body;
}

std::vector<std::uint8_t> responseCommand(std::uint16_t field, std::uint16_t messageId,
                                          const std::string& sopClass, std::uint16_t status,
                                          bool hasDataset,
                                          const std::vector<d::Element>& extra) {
  std::vector<d::Element> all;
  d::addCommandU16(all, 0x0120, messageId);
  d::addCommandU16(all, 0x0900, status);
  for (const d::Element& item : extra) all.push_back(item);
  return d::buildCommand(field, messageId, sopClass, hasDataset, all,
                         /*withPriority=*/false, /*withMessageId=*/false);
}

std::vector<d::Element> readDataset(const std::filesystem::path& file,
                                    std::vector<std::uint8_t>& bytes, std::string& syntax) {
  std::ifstream stream(file, std::ios::binary);
  if (!stream) return {};
  stream.seekg(0, std::ios::end);
  const std::streamoff size = stream.tellg();
  if (size <= 0) return {};
  stream.seekg(0, std::ios::beg);
  bytes.resize(static_cast<std::size_t>(size));
  stream.read(reinterpret_cast<char*>(bytes.data()), size);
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
  if (pos >= bytes.size()) return {};
  return d::parseElements(bytes.data() + pos, bytes.size() - pos, syntax == d::kExplicitLe);
}

std::vector<std::uint8_t> studyIdentifier(const PacsStudy& study) {
  std::vector<std::uint8_t> out;
  d::appendExplicit(out, 0x0008, 0x0052, "CS", "STUDY");
  d::appendExplicit(out, 0x0010, 0x0010, "PN", study.patientName);
  d::appendExplicit(out, 0x0010, 0x0020, "LO", study.patientId);
  d::appendExplicit(out, 0x0008, 0x0020, "DA", study.studyDate);
  d::appendExplicit(out, 0x0020, 0x000D, "UI", study.studyInstanceUid);
  d::appendExplicit(out, 0x0008, 0x1030, "LO", study.studyDescription);
  d::appendExplicit(out, 0x0008, 0x0061, "CS", study.modalities);
  d::appendExplicit(out, 0x0020, 0x1206, "IS", std::to_string(study.seriesCount));
  return out;
}

std::vector<std::uint8_t> seriesIdentifier(const PacsSeries& series) {
  std::vector<std::uint8_t> out;
  d::appendExplicit(out, 0x0008, 0x0052, "CS", "SERIES");
  d::appendExplicit(out, 0x0020, 0x000D, "UI", series.studyInstanceUid);
  d::appendExplicit(out, 0x0020, 0x000E, "UI", series.seriesInstanceUid);
  d::appendExplicit(out, 0x0008, 0x0060, "CS", series.modality);
  d::appendExplicit(out, 0x0008, 0x103E, "LO", series.seriesDescription);
  d::appendExplicit(out, 0x0020, 0x0011, "IS", series.seriesNumber);
  d::appendExplicit(out, 0x0020, 0x1209, "IS", std::to_string(series.imageCount));
  return out;
}

bool matches(const std::string& value, const std::string& pattern) {
  return pattern.empty() || pattern == "*" || value == pattern;
}

std::vector<std::filesystem::path> dicomFiles(const std::filesystem::path& folder) {
  std::vector<std::filesystem::path> files;
  std::error_code code;
  if (!std::filesystem::exists(folder, code)) return files;
  for (const auto& entry : std::filesystem::directory_iterator(folder, code)) {
    if (entry.is_regular_file(code)) files.push_back(entry.path());
  }
  std::sort(files.begin(), files.end());
  return files;
}

bool skipUndefinedSequence(const std::uint8_t* data, std::size_t size, std::size_t pos,
                           bool explicitVr, std::size_t& next, int depth) {
  if (depth > 32) return false;
  while (pos + 8 <= size) {
    const auto group = d::u16le(data + pos);
    const auto element = d::u16le(data + pos + 2);
    const auto length = d::u32le(data + pos + 4);
    pos += 8;
    if (group != 0xFFFE) return false;
    if (element == 0xE0DD) {
      next = pos;
      return true;
    }
    if (element != 0xE000) return false;
    if (length != 0xFFFFFFFFu) {
      if (length > size - pos) return false;
      pos += length;
      continue;
    }
    bool ended = false;
    while (pos + 8 <= size) {
      const auto g = d::u16le(data + pos);
      const auto e = d::u16le(data + pos + 2);
      std::size_t h = 8;
      std::uint32_t len = d::u32le(data + pos + 4);
      std::string vr;
      if (explicitVr && g != 0xFFFE) {
        vr.assign(reinterpret_cast<const char*>(data + pos + 4), 2);
        const bool longForm = vr == "OB" || vr == "OW" || vr == "OF" || vr == "SQ" ||
                              vr == "UT" || vr == "UN" || vr == "OD" || vr == "OL" ||
                              vr == "OV" || vr == "UC" || vr == "UR" || vr == "SV" ||
                              vr == "UV";
        if (longForm) {
          h = 12;
          if (pos + h > size) return false;
          len = d::u32le(data + pos + 8);
        }
        else {
          len = d::u16le(data + pos + 6);
        }
      }
      pos += h;
      if (g == 0xFFFE && e == 0xE00D) {
        ended = true;
        break;
      }
      if (len == 0xFFFFFFFFu) {
        std::size_t after = 0;
        if (!skipUndefinedSequence(data, size, pos, explicitVr && vr != "UN", after, depth + 1))
          return false;
        pos = after;
      } else {
        if (len > size - pos) return false;
        pos += len;
      }
    }
    if (!ended) return false;
  }
  return false;
}

std::string sopInstanceInDataset(const std::vector<std::uint8_t>& dataset, bool explicitVr) {
  // (0008,0018) стоит в начале набора. Дальше пиксели не читаем: на большом
  // срезе разбор всего файла только ради UID зря копирует сотни килобайт.
  std::size_t pos = 0;
  const std::uint8_t* data = dataset.data();
  const std::size_t size = dataset.size();
  while (pos + 8 <= size) {
    const std::uint16_t group = d::u16le(data + pos);
    const std::uint16_t element = d::u16le(data + pos + 2);
    if (group > 0x0008 || (group == 0x0008 && element > 0x0018)) return {};
    std::size_t header = 8;
    std::uint32_t length = d::u32le(data + pos + 4);
    if (explicitVr) {
      const std::string vr(reinterpret_cast<const char*>(data + pos + 4), 2);
      const bool longForm = vr == "OB" || vr == "OW" || vr == "OF" || vr == "SQ" || vr == "UT" ||
                            vr == "UN" || vr == "OD" || vr == "OL" || vr == "OV" || vr == "UC" ||
                            vr == "UR";
      header = longForm ? 12 : 8;
      if (pos + header > size) return {};
      length = longForm ? d::u32le(data + pos + 8) : d::u16le(data + pos + 6);
    }
    if (length == 0xFFFFFFFFu) {
      // Последовательность неопределённой длины перед (0008,0018):
      // пропускаем её с учётом вложенности, не читая вложенные UID.
      std::size_t next = 0;
      const bool unknown = explicitVr && data[pos + 4] == 'U' && data[pos + 5] == 'N';
      if (!skipUndefinedSequence(data, size, pos + header, explicitVr && !unknown, next, 0)) return {};
      pos = next;
      continue;
    }
    if (pos + header + length > size) return {};
    if (group == 0x0008 && element == 0x0018) {
      std::string uid(reinterpret_cast<const char*>(data + pos + header), length);
      while (!uid.empty() && (uid.back() == '\0' || uid.back() == ' ')) uid.pop_back();
      return uid;
    }
    pos += header + length;
  }
  return {};
}

std::string resolveSopInstance(const std::vector<d::Element>& command,
                               const std::vector<std::uint8_t>& dataset, bool explicitVr) {
  // Сначала UID из самого набора: у части PACS командный тег пустой или один
  // и тот же на все срезы, и файлы затирают друг друга (unknown.dcm).
  const std::string fromDataset = sopInstanceInDataset(dataset, explicitVr);
  if (!fromDataset.empty()) return fromDataset;
  // Affected SOP Instance UID по PS3.7 — (0000,1000), не (0000,0003).
  const std::string affected = d::textOf(command, 0x0000, 0x1000);
  if (!affected.empty()) return affected;
  return d::textOf(command, 0x0000, 0x0003);
}

std::string saveDataset(const std::filesystem::path& folder, const std::string& sopInstance,
                        const std::string& sopClass, const std::string& syntax,
                        const std::vector<std::uint8_t>& dataset, bool* saved = nullptr) {
  if (saved) *saved = false;
  std::vector<std::uint8_t> meta;
  // PS3.10: File Meta Information Version обязателен, OB из двух байтов.
  d::appendExplicit(meta, 0x0002, 0x0001, "OB", std::string("\0\1", 2));
  d::appendExplicit(meta, 0x0002, 0x0002, "UI", sopClass);
  d::appendExplicit(meta, 0x0002, 0x0003, "UI", sopInstance);
  d::appendExplicit(meta, 0x0002, 0x0010, "UI", syntax);
  d::appendExplicit(meta, 0x0002, 0x0012, "UI", d::kImplementationClass);
  std::vector<std::uint8_t> groupLength;
  d::putU32(groupLength, static_cast<std::uint32_t>(meta.size()));
  std::vector<std::uint8_t> file(128, 0);
  file.insert(file.end(), {'D', 'I', 'C', 'M'});
  d::appendExplicit(file, 0x0002, 0x0000, "UL",
                    std::string(groupLength.begin(), groupLength.end()));
  file.insert(file.end(), meta.begin(), meta.end());
  file.insert(file.end(), dataset.begin(), dataset.end());
  std::string name = sopInstance.empty() ? "unknown.dcm" : sopInstance + ".dcm";
  for (char& ch : name) {
    if (!std::isalnum(static_cast<unsigned char>(ch)) && ch != '.' && ch != '-' && ch != '_') {
      ch = '_';
    }
  }
  // Без UID разные срезы не должны затирать друг друга под именем unknown.dcm.
  if (sopInstance.empty()) {
    static std::atomic<std::uint64_t> serial{0};
    for (;;) {
      const std::string candidate = "unknown-" + std::to_string(++serial) + ".dcm";
      std::error_code existsCode;
      if (!std::filesystem::exists(folder / candidate, existsCode)) {
        name = candidate;
        break;
      }
    }
  }
  // Пишем во временное имя и переименовываем: вьюер может открыть папку,
  // пока приём ещё идёт, и не должен увидеть недописанный срез.
  const std::filesystem::path partial = folder / (name + ".part");
  bool written = false;
  {
    std::ofstream stream(partial, std::ios::binary);
    stream.write(reinterpret_cast<const char*>(file.data()), static_cast<std::streamsize>(file.size()));
    stream.close();
    written = !stream.fail();
  }
  std::error_code code;
  if (written) {
    std::filesystem::rename(partial, folder / name, code);
    if (code) {
      std::filesystem::remove(folder / name, code);
      code.clear();
      std::filesystem::rename(partial, folder / name, code);
    }
  }
  if (!written || code) {
    std::error_code ignored;
    std::filesystem::remove(partial, ignored);
    return name;
  }
  if (saved) *saved = true;
  return name;
}

class ScpConnection {
 public:
  ScpConnection(d::SocketHandle socket, const PacsScpOptions& options, PacsScp& owner)
      : socket_(socket), options_(options), owner_(owner) {}

  void attach(d::SocketHandle socket) { association_.socket = socket; }

  bool run(std::string& error) {
    std::uint8_t type = 0;
    std::vector<std::uint8_t> body;
    if (!association_.readPdu(type, body, error)) return false;
    if (type != 0x01) {
      error = "expected A-ASSOCIATE-RQ";
      return false;
    }
    std::string calledAe, callingAe;
    std::uint32_t maxPdu = d::kMaxPdu;
    std::vector<RequestedContext> contexts = parseRequest(body, calledAe, callingAe, maxPdu);
    association_.maxPdu = maxPdu;
    const std::vector<std::uint8_t> accept = buildAccept(calledAe, callingAe, contexts, maxPdu);
    if (!association_.sendPdu(0x02, accept, error)) return false;
    for (const RequestedContext& context : contexts) {
      if (context.result == 0) {
        d::Context accepted;
        accepted.id = context.id;
        accepted.sopClass = context.abstractSyntax;
        accepted.transferSyntax = context.chosenSyntax;
        association_.contexts.push_back(accepted);
      }
    }
    while (true) {
      std::vector<d::Element> command;
      std::vector<std::uint8_t> dataset;
      std::uint8_t pcid = 0;
      if (!association_.readDimse(command, dataset, pcid, error)) return false;
      const std::uint16_t field = d::u16Of(command, 0x0000, 0x0100);
      const std::uint16_t messageId = d::u16Of(command, 0x0000, 0x0110);
      const std::string sopClass = d::textOf(command, 0x0000, 0x0002);
      if (field == 0x0030) {
        if (!reply(pcid, responseCommand(0x8030, messageId, sopClass, 0x0000, false, {}),
                   nullptr, error)) return false;
      } else if (field == 0x0020) {
        if (!handleFind(pcid, messageId, sopClass, dataset, error)) return false;
      } else if (field == 0x0001) {
        if (!handleStore(pcid, messageId, sopClass, command, dataset, error)) return false;
      } else if (field == 0x0021) {
        if (!handleMove(pcid, messageId, sopClass, command, dataset, error)) return false;
      } else if (field == 0x0000 || field == 0x0FFF) {
        // A-RELEASE-RQ / A-ABORT обрабатываются на уровне PDU.
        std::uint8_t responseType = 0;
        std::vector<std::uint8_t> responseBody;
        association_.sendPdu(0x06, {0, 0, 0, 0}, error);
        (void)responseType;
        (void)responseBody;
        return true;
      } else {
        error = "unsupported DIMSE command 0x" + std::to_string(field);
        return false;
      }
    }
  }

 private:
  bool reply(std::uint8_t pcid, const std::vector<std::uint8_t>& command,
             const std::vector<std::uint8_t>* dataset, std::string& error) {
    return association_.sendDimse(pcid, command, dataset, error);
  }

  const d::Context* context(std::uint8_t pcid) const {
    for (const d::Context& item : association_.contexts) {
      if (item.id == pcid) return &item;
    }
    return nullptr;
  }

  bool handleFind(std::uint8_t pcid, std::uint16_t messageId, const std::string& sopClass,
                  const std::vector<std::uint8_t>& identifier, std::string& error) {
    const d::Context* ctx = context(pcid);
    const bool explicitVr = ctx == nullptr || ctx->transferSyntax == d::kExplicitLe;
    const std::vector<d::Element> query =
        d::parseElements(identifier.data(), identifier.size(), explicitVr);
    const std::string level = d::textOf(query, 0x0008, 0x0052);
    std::map<std::string, PacsStudy> studies;
    std::map<std::string, PacsSeries> series;
    for (const std::filesystem::path& file : dicomFiles(options_.folder)) {
      std::vector<std::uint8_t> bytes;
      std::string syntax;
      const std::vector<d::Element> fields = readDataset(file, bytes, syntax);
      if (fields.empty()) continue;
      const std::string studyUid = d::textOf(fields, 0x0020, 0x000D);
      const std::string seriesUid = d::textOf(fields, 0x0020, 0x000E);
      const std::string modality = d::textOf(fields, 0x0008, 0x0060);
      PacsStudy& study = studies[studyUid];
      study.studyInstanceUid = studyUid;
      study.patientName = d::textOf(fields, 0x0010, 0x0010);
      study.patientId = d::textOf(fields, 0x0010, 0x0020);
      study.studyDate = d::textOf(fields, 0x0008, 0x0020);
      study.studyDescription = d::textOf(fields, 0x0008, 0x1030);
      if (study.modalities.find(modality) == std::string::npos) {
        if (!study.modalities.empty()) study.modalities += "\\";
        study.modalities += modality;
      }
      PacsSeries& entry = series[seriesUid];
      entry.studyInstanceUid = studyUid;
      entry.seriesInstanceUid = seriesUid;
      entry.modality = modality;
      entry.seriesDescription = d::textOf(fields, 0x0008, 0x103E);
      entry.seriesNumber = d::textOf(fields, 0x0020, 0x0011);
      ++entry.imageCount;
    }
    for (auto& item : studies) {
      item.second.seriesCount = 0;
      for (const auto& entry : series) {
        if (entry.second.studyInstanceUid == item.first) ++item.second.seriesCount;
      }
    }
    const std::string wantedStudy = d::textOf(query, 0x0020, 0x000D);
    if (level == "SERIES") {
      for (const auto& entry : series) {
        if (!matches(entry.second.studyInstanceUid, wantedStudy)) continue;
        const std::vector<std::uint8_t> answer = seriesIdentifier(entry.second);
        if (!sendFindPending(pcid, messageId, sopClass, answer, error)) return false;
      }
    } else {
      for (const auto& item : studies) {
        if (!matches(item.second.patientName, d::textOf(query, 0x0010, 0x0010))) continue;
        if (!matches(item.second.patientId, d::textOf(query, 0x0010, 0x0020))) continue;
        if (!matches(item.second.studyDate, d::textOf(query, 0x0008, 0x0020))) continue;
        if (!matches(item.second.studyInstanceUid, wantedStudy)) continue;
        const std::vector<std::uint8_t> answer = studyIdentifier(item.second);
        if (!sendFindPending(pcid, messageId, sopClass, answer, error)) return false;
      }
    }
    return reply(pcid, responseCommand(0x8020, messageId, sopClass, d::kStatusSuccess, false, {}),
                 nullptr, error);
  }

  bool sendFindPending(std::uint8_t pcid, std::uint16_t messageId, const std::string& sopClass,
                       const std::vector<std::uint8_t>& dataset, std::string& error) {
    return reply(pcid,
                 responseCommand(0x8020, messageId, sopClass, d::kStatusPending, true, {}),
                 &dataset, error);
  }

  bool handleStore(std::uint8_t pcid, std::uint16_t messageId, const std::string& sopClass,
                   const std::vector<d::Element>& command,
                   const std::vector<std::uint8_t>& dataset, std::string& error) {
    const d::Context* ctx = context(pcid);
    if (ctx == nullptr) {
      error = "C-STORE on unknown presentation context";
      return false;
    }
    const std::string syntax = ctx->transferSyntax;
    const bool explicitVr = syntax != d::kImplicitLe;
    const std::string sopInstance = resolveSopInstance(command, dataset, explicitVr);
    const std::string fileClass = sopClass.empty() ? ctx->sopClass : sopClass;
    std::error_code code;
    std::filesystem::create_directories(options_.folder, code);
    bool saved = false;
    const std::string fileName =
        saveDataset(options_.folder, sopInstance, fileClass, syntax, dataset, &saved);
    if (!saved) {
      return reply(pcid, responseCommand(0x8001, messageId, sopClass, 0xA700, false, {}),
                   nullptr, error);
    }
    owner_.noteReceived(options_.folder / fileName);
    std::vector<d::Element> extra;
    if (!sopInstance.empty()) d::addCommandText(extra, 0x1000, "UI", sopInstance);
    return reply(pcid, responseCommand(0x8001, messageId, sopClass, d::kStatusSuccess, false, extra),
                 nullptr, error);
  }

  bool handleMove(std::uint8_t pcid, std::uint16_t messageId, const std::string& sopClass,
                  const std::vector<d::Element>& command,
                  const std::vector<std::uint8_t>& identifier, std::string& error) {
    const std::string destinationAe = d::textOf(command, 0x0000, 0x0600);
    const PacsNode* destination = options_.directory.find(destinationAe);
    const d::Context* ctx = context(pcid);
    const bool explicitVr = ctx == nullptr || ctx->transferSyntax == d::kExplicitLe;
    const std::vector<d::Element> query =
        d::parseElements(identifier.data(), identifier.size(), explicitVr);
    const std::string studyUid = d::textOf(query, 0x0020, 0x000D);
    if (destination == nullptr) {
      std::vector<d::Element> extra;
      d::addCommandText(extra, 0x0902, "LO", "unknown move destination");
      return reply(pcid, responseCommand(0x8021, messageId, sopClass, 0xA801, false, extra),
                   nullptr, error);
    }
    std::vector<std::filesystem::path> files;
    for (const std::filesystem::path& file : dicomFiles(options_.folder)) {
      std::vector<std::uint8_t> bytes;
      std::string syntax;
      const std::vector<d::Element> fields = readDataset(file, bytes, syntax);
      if (!fields.empty() && d::textOf(fields, 0x0020, 0x000D) == studyUid) files.push_back(file);
    }
    std::size_t completed = 0;
    std::size_t failed = 0;
    for (const std::filesystem::path& file : files) {
      PacsClient client(options_.aeTitle);
      std::string storeError;
      if (client.store(*destination, file, storeError)) {
        ++completed;
      } else {
        ++failed;
      }
    }
    std::vector<d::Element> pending;
    addCount(pending, 0x1020, 0);
    addCount(pending, 0x1021, completed);
    addCount(pending, 0x1022, failed);
    addCount(pending, 0x1023, 0);
    if (!reply(pcid, responseCommand(0x8021, messageId, sopClass, d::kStatusPending, false,
                                     pending), nullptr, error)) return false;
    return reply(pcid,
                 responseCommand(0x8021, messageId, sopClass,
                                 failed > 0 ? d::kStatusWarning : d::kStatusSuccess, false, pending),
                 nullptr, error);
  }

  void addCount(std::vector<d::Element>& extra, std::uint16_t element, std::size_t count) {
    std::vector<std::uint8_t> bytes;
    d::putU16(bytes, static_cast<std::uint16_t>(std::min<std::size_t>(count, 0xFFFF)));
    d::addCommandElement(extra, 0x0000, element, "US", bytes);
  }

  d::Association association_{};
  d::SocketHandle socket_;
  const PacsScpOptions& options_;
  PacsScp& owner_;
};

}  // namespace

PacsScp::~PacsScp() { stop(); }

std::vector<std::filesystem::path> PacsScp::received() const {
  std::lock_guard<std::mutex> guard(mutex_);
  return received_;
}

void PacsScp::noteReceived(const std::filesystem::path& file) {
  std::lock_guard<std::mutex> guard(mutex_);
  received_.push_back(file);
  receivedSerial_.fetch_add(1);
}

bool PacsScp::start(const PacsScpOptions& options, std::string& error) {
  if (running_.load()) {
    error = "PACS SCP already running";
    return false;
  }
  options_ = options;
  std::error_code code;
  std::filesystem::create_directories(options_.folder, code);
#ifdef _WIN32
  WSADATA wsa{};
  if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
    error = "WSAStartup failed";
    return false;
  }
#endif
  addrinfo hints{};
  hints.ai_family = AF_INET;
  hints.ai_socktype = SOCK_STREAM;
  hints.ai_flags = AI_PASSIVE;
  addrinfo* result = nullptr;
  if (getaddrinfo(options_.host.c_str(), std::to_string(options_.port).c_str(), &hints, &result) != 0 ||
      result == nullptr) {
    error = "cannot resolve bind address " + options_.host;
    return false;
  }
  d::SocketHandle listener = ::socket(result->ai_family, result->ai_socktype, result->ai_protocol);
  if (listener == d::kInvalidSocket) {
    freeaddrinfo(result);
    error = "cannot create listening socket";
    return false;
  }
  int reuse = 1;
  setsockopt(listener, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&reuse),
             sizeof(reuse));
  bool bound = ::bind(listener, result->ai_addr, static_cast<int>(result->ai_addrlen)) == 0;
  freeaddrinfo(result);
  if (!bound || ::listen(listener, 8) != 0) {
    d::closeSocket(listener);
    error = "cannot bind/listen on " + options_.host + ":" + std::to_string(options_.port);
    return false;
  }
  sockaddr_in address{};
  d::SockLen length = sizeof(address);
  if (getsockname(listener, reinterpret_cast<sockaddr*>(&address), &length) == 0) {
    port_.store(ntohs(address.sin_port));
  }
  listenSocket_ = static_cast<std::intptr_t>(listener);
  running_.store(true);
  thread_ = std::thread([this] { serve(); });
  return true;
}

void PacsScp::stop() {
  if (!running_.exchange(false) && !thread_.joinable()) return;
  if (listenSocket_ != -1) {
    d::closeSocket(static_cast<d::SocketHandle>(listenSocket_));
    listenSocket_ = -1;
  }
  if (thread_.joinable()) thread_.join();
}

void PacsScp::serve() {
  while (running_.load()) {
    fd_set set;
    FD_ZERO(&set);
    if (listenSocket_ == -1) break;
    const d::SocketHandle listener = static_cast<d::SocketHandle>(listenSocket_);
    FD_SET(listener, &set);
    timeval timeout{0, 200000};
    const int ready = select(static_cast<int>(listener) + 1, &set, nullptr, nullptr, &timeout);
    if (ready <= 0) continue;
    sockaddr_in remote{};
    d::SockLen length = sizeof(remote);
    const d::SocketHandle client =
        ::accept(listener, reinterpret_cast<sockaddr*>(&remote), &length);
    if (client == d::kInvalidSocket) continue;
    d::setTimeouts(client);
    // association_ внутри ScpConnection должна использовать принятый сокет.
    ScpConnection connection(client, options_, *this);
    // readPdu работает с association_.socket: задаём его через конструктор ниже.
    connection.attach(client);
    std::string error;
    active_.fetch_add(1);
    connection.run(error);
    active_.fetch_sub(1);
    // association_ в ScpConnection владеет сокетом и закроет его в деструкторе.
  }
}

}  // namespace pet
