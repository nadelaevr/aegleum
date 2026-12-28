#include "dicom_export.hpp"

#include "inflate.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <iterator>
#include <limits>
#include <locale>
#include <map>
#include <optional>
#include <set>
#include <sstream>

namespace pet {
namespace {

namespace fs = std::filesystem;
using Bytes = std::vector<std::uint8_t>;

constexpr const char* kImplicit = "1.2.840.10008.1.2";
constexpr const char* kExplicit = "1.2.840.10008.1.2.1";
constexpr const char* kBigEndian = "1.2.840.10008.1.2.2";
constexpr const char* kDeflated = "1.2.840.10008.1.2.1.99";
constexpr const char* kImplementation = "1.2.826.0.1.3680043.10.1077";
constexpr std::uint32_t kUndefined = 0xFFFFFFFFu;

std::string utf8(const fs::path& p) {
  const auto s = p.u8string();
  return std::string(s.begin(), s.end());
}

fs::path fromUtf8(const std::string& s) {
  return fs::path(std::u8string(s.begin(), s.end()));
}

std::string clean(std::string s) {
  const auto bad = [](char c) { return c == '\0' || c == ' ' || c == '\r' || c == '\n' || c == '\t'; };
  while (!s.empty() && bad(s.back())) s.pop_back();
  std::size_t i = 0;
  while (i < s.size() && bad(s[i])) ++i;
  return s.substr(i);
}

std::optional<long long> integer(const std::string& raw) {
  std::string s = clean(raw);
  if (s.empty()) return std::nullopt;
  const char* begin = s.data();
  const char* end = begin + s.size();
  if (*begin == '+') ++begin;
  long long value = 0;
  const auto r = std::from_chars(begin, end, value);
  if (r.ec != std::errc() || r.ptr != end || begin == end) return std::nullopt;
  return value;
}

std::optional<double> decimal(const std::string& raw) {
  const std::string s = clean(raw);
  if (s.empty()) return std::nullopt;
  // Допустимы только символы DICOM DS; локаль классическая.
  for (char c : s) {
    if (!((c >= '0' && c <= '9') || c == '+' || c == '-' || c == '.' || c == 'e' || c == 'E'))
      return std::nullopt;
  }
  std::istringstream in(s);
  in.imbue(std::locale::classic());
  double value = 0;
  in >> std::noskipws >> value;
  if (in.fail() || !in.eof() || !std::isfinite(value)) return std::nullopt;
  return value;
}

bool longVr(const std::string& vr) {
  return vr == "OB" || vr == "OD" || vr == "OF" || vr == "OL" || vr == "OV" ||
         vr == "OW" || vr == "SQ" || vr == "SV" || vr == "UC" || vr == "UN" ||
         vr == "UR" || vr == "UT" || vr == "UV";
}

bool knownVr(const std::string& vr) {
  static const std::set<std::string> vrs = {
      "AE", "AS", "AT", "CS", "DA", "DS", "DT", "FL", "FD", "IS", "LO", "LT",
      "OB", "OD", "OF", "OL", "OV", "OW", "PN", "SH", "SL", "SQ", "SS", "ST",
      "SV", "TM", "UC", "UI", "UL", "UN", "UR", "US", "UT", "UV"};
  return vrs.count(vr) != 0;
}

// Читает только заголовки и перескакивает через большие значения.
class Source {
 public:
  explicit Source(const fs::path& path) : in_(path, std::ios::binary) {
    if (!in_) return;
    in_.seekg(0, std::ios::end);
    const auto end = in_.tellg();
    if (end < 0) return;
    size_ = static_cast<std::uint64_t>(end);
    ok_ = true;
  }

  bool ok() const { return ok_; }
  std::uint64_t size() const { return memory_ ? data_.size() : size_; }

  bool read(std::uint64_t pos, void* out, std::size_t n) {
    if (pos > size() || n > size() - pos) return false;
    if (n == 0) return true;
    if (memory_) {
      std::memcpy(out, data_.data() + pos, n);
      return true;
    }
    auto* dst = static_cast<std::uint8_t*>(out);
    while (n > 0) {
      if (pos < cachePos_ || pos >= cachePos_ + cacheSize_) {
        const std::size_t want = static_cast<std::size_t>(
            std::min<std::uint64_t>(cache_.size(), size_ - pos));
        in_.clear();
        in_.seekg(static_cast<std::streamoff>(pos));
        in_.read(reinterpret_cast<char*>(cache_.data()), static_cast<std::streamsize>(want));
        if (static_cast<std::size_t>(in_.gcount()) != want) return false;
        cachePos_ = pos;
        cacheSize_ = want;
      }
      const std::size_t offset = static_cast<std::size_t>(pos - cachePos_);
      const std::size_t take = std::min(n, cacheSize_ - offset);
      std::memcpy(dst, cache_.data() + offset, take);
      dst += take;
      pos += take;
      n -= take;
    }
    return true;
  }

  std::string str(std::uint64_t pos, std::size_t n) {
    std::string s(n, '\0');
    if (!read(pos, s.data(), n)) return {};
    return s;
  }

  bool inflate(std::uint64_t start) {
    if (size() - start > static_cast<std::uint64_t>(std::numeric_limits<std::size_t>::max()))
      return false;
    Bytes head(static_cast<std::size_t>(start));
    Bytes packed(static_cast<std::size_t>(size() - start));
    if (!read(0, head.data(), head.size()) || !read(start, packed.data(), packed.size()))
      return false;
    std::string error;
    if (!zlibInflate(packed.data(), packed.size(), head, error)) return false;
    data_ = std::move(head);
    memory_ = true;
    return true;
  }

 private:
  std::ifstream in_;
  std::uint64_t size_ = 0;
  bool ok_ = false;
  bool memory_ = false;
  Bytes data_;
  std::array<std::uint8_t, 16384> cache_{};
  std::uint64_t cachePos_ = 0;
  std::size_t cacheSize_ = 0;
};

struct Mode {
  bool explicitVr = true;
  bool little = true;
};

Mode modeOf(const std::string& syntax) {
  if (syntax == kImplicit) return {false, true};
  if (syntax == kBigEndian) return {true, false};
  return {true, true};
}

std::uint16_t get16(const std::uint8_t* p, bool little = true) {
  return little ? static_cast<std::uint16_t>(p[0] | (p[1] << 8))
                : static_cast<std::uint16_t>((p[0] << 8) | p[1]);
}
std::uint32_t get32(const std::uint8_t* p, bool little = true) {
  std::uint32_t v = 0;
  for (int i = 0; i < 4; ++i) {
    const int shift = little ? i * 8 : (3 - i) * 8;
    v |= static_cast<std::uint32_t>(p[i]) << shift;
  }
  return v;
}

struct Header {
  std::uint16_t group = 0;
  std::uint16_t element = 0;
  std::string vr;
  std::uint32_t length = 0;
  std::uint64_t start = 0;
  std::uint64_t value = 0;
};

bool header(Source& src, std::uint64_t pos, Mode mode, Header& h) {
  std::uint8_t b[12]{};
  if (!src.read(pos, b, 8)) return false;
  h.group = get16(b, mode.little);
  h.element = get16(b + 2, mode.little);
  h.start = pos;
  h.vr.clear();
  if (mode.explicitVr && h.group != 0xFFFE) {
    h.vr.assign(reinterpret_cast<const char*>(b + 4), 2);
    if (!knownVr(h.vr)) return false;
    if (longVr(h.vr)) {
      if (!src.read(pos, b, 12)) return false;
      h.length = get32(b + 8, mode.little);
      h.value = pos + 12;
    } else {
      h.length = get16(b + 6, mode.little);
      h.value = pos + 8;
    }
  } else {
    h.length = get32(b + 4, mode.little);
    h.value = pos + 8;
  }
  return true;
}

// Пропуск элемента; вложенные последовательности не попадают в корневые теги.
bool skip(Source& src, const Header& h, Mode mode, std::uint64_t& next, int depth = 0);

bool skipSequence(Source& src, std::uint64_t pos, Mode mode, std::uint64_t& next, int depth) {
  if (depth > 64) return false;
  while (pos < src.size()) {
    Header item;
    if (!header(src, pos, mode, item)) return false;
    if (item.group != 0xFFFE) return false;
    if (item.element == 0xE0DD) {
      next = item.value;
      return true;
    }
    if (item.element != 0xE000) return false;
    if (item.length != kUndefined) {
      if (item.length > src.size() - item.value) return false;
      pos = item.value + item.length;
      continue;
    }
    pos = item.value;
    bool ended = false;
    while (pos < src.size()) {
      Header inner;
      if (!header(src, pos, mode, inner)) return false;
      if (inner.group == 0xFFFE && inner.element == 0xE00D) {
        pos = inner.value;
        ended = true;
        break;
      }
      if (!skip(src, inner, mode, pos, depth + 1)) return false;
    }
    if (!ended) return false;
  }
  return false;
}

bool skip(Source& src, const Header& h, Mode mode, std::uint64_t& next, int depth) {
  if (h.length != kUndefined) {
    if (h.length > src.size() - h.value) return false;
    next = h.value + h.length;
    return true;
  }
  // UN с неопределённой длиной содержит Implicit VR Little Endian (PS3.5 6.2.2).
  if (h.vr == "UN") mode = {false, true};
  return skipSequence(src, h.value, mode, next, depth + 1);
}

struct MetaElement {
  std::string vr;
  std::string value;
};

struct Info {
  fs::path path;
  bool recognized = false;
  bool part10 = false;
  bool validMeta = false;
  std::uint64_t dataset = 0;
  std::string syntax;
  std::map<std::uint16_t, MetaElement> meta;
  std::string sopClass, sopInstance, seriesUid;
  std::optional<long long> seriesNumber, instance, acquisition, temporal;
  std::optional<double> location;
};

Mode detect(Source& src, std::uint64_t pos) {
  std::uint8_t b[8]{};
  if (!src.read(pos, b, 8)) return {false, true};
  const std::string vr(reinterpret_cast<const char*>(b + 4), 2);
  // В big endian старший байт группы идёт первым.
  if (b[0] == 0 && b[1] != 0 && b[3] == 0 && knownVr(vr)) return {true, false};
  if (b[1] == 0 && b[0] != 0) {
    if (knownVr(vr)) return {true, true};
    return {false, true};
  }
  if (b[0] == 0 && b[1] != 0) return {true, false};
  return {false, true};
}

std::string syntaxOf(Mode mode) {
  if (!mode.little) return kBigEndian;
  return mode.explicitVr ? kExplicit : kImplicit;
}

void parseDataset(Source& src, Info& info, Mode mode) {
  std::uint64_t pos = info.dataset;
  int found = 0;
  while (pos + 8 <= src.size()) {
    Header h;
    if (!header(src, pos, mode, h)) break;
    if (h.group == 0x7FE0 || h.group == 0xFFFE) break;
    if (h.length != kUndefined && h.length <= 256) {
      const std::string v = src.str(h.value, h.length);
      const std::uint32_t tag = (static_cast<std::uint32_t>(h.group) << 16) | h.element;
      switch (tag) {
        case 0x00080016: info.sopClass = clean(v); ++found; break;
        case 0x00080018: info.sopInstance = clean(v); ++found; break;
        case 0x0020000E: info.seriesUid = clean(v); ++found; break;
        case 0x00200011: info.seriesNumber = integer(v); ++found; break;
        case 0x00200012: info.acquisition = integer(v); ++found; break;
        case 0x00200013: info.instance = integer(v); ++found; break;
        case 0x00200100:
          if (v.size() == 4) {
            info.temporal = get32(reinterpret_cast<const std::uint8_t*>(v.data()), mode.little);
          } else if (!v.empty()) {
            info.temporal = integer(v);
          }
          ++found;
          break;
        case 0x00201041: info.location = decimal(v); ++found; break;
        default: break;
      }
    }
    std::uint64_t next = 0;
    if (!skip(src, h, mode, next) || next <= pos) break;
    pos = next;
    // Все нужные теги находятся не позже (0020,1041).
    if (h.group > 0x0020 || (h.group == 0x0020 && h.element >= 0x1041)) break;
  }
  if (found > 0) info.recognized = true;
}

Info inspect(const fs::path& path) {
  Info info;
  info.path = path;
  Source src(path);
  if (!src.ok()) return info;
  info.part10 = src.size() >= 132 && src.str(128, 4) == "DICM";
  std::uint64_t pos = info.part10 ? 132 : 0;
  bool metaOrdered = true;
  bool haveGroup = false;
  std::uint32_t groupLength = 0;
  std::uint64_t metaStart = pos;
  int previous = -1;
  bool metaBroken = false;

  while (pos + 8 <= src.size()) {
    std::uint8_t tag[4]{};
    if (!src.read(pos, tag, 4) || get16(tag) != 0x0002) break;
    Header h;
    if (!header(src, pos, {true, true}, h) || h.length == kUndefined ||
        h.length > src.size() - h.value || h.length > 1024 * 1024) {
      metaBroken = true;
      break;
    }
    if (static_cast<int>(h.element) <= previous) metaOrdered = false;
    previous = h.element;
    const std::string value = src.str(h.value, h.length);
    if (h.element == 0x0000) {
      haveGroup = h.vr == "UL" && h.length == 4;
      if (haveGroup) groupLength = get32(reinterpret_cast<const std::uint8_t*>(value.data()));
      metaStart = h.value + h.length;
    } else {
      info.meta[h.element] = {h.vr, value};
    }
    pos = h.value + h.length;
  }
  info.dataset = pos;

  const auto metaText = [&](std::uint16_t e) {
    const auto it = info.meta.find(e);
    return it == info.meta.end() ? std::string() : clean(it->second.value);
  };
  info.syntax = metaText(0x0010);
  Mode mode;
  if (!info.syntax.empty()) {
    mode = modeOf(info.syntax);
  } else {
    mode = detect(src, pos);
    info.syntax = syntaxOf(mode);
  }
  if (info.syntax == kDeflated) {
    if (!src.inflate(pos)) {
      info.recognized = !metaText(0x0003).empty();
    } else {
      parseDataset(src, info, mode);
    }
  } else {
    parseDataset(src, info, mode);
  }
  if (info.sopClass.empty()) info.sopClass = metaText(0x0002);
  if (info.sopInstance.empty()) info.sopInstance = metaText(0x0003);
  if (info.part10 && !metaText(0x0003).empty()) info.recognized = true;

  bool valid = info.part10 && !metaBroken && metaOrdered && haveGroup &&
               groupLength == pos - metaStart && metaStart == 144;
  const auto version = info.meta.find(0x0001);
  valid = valid && version != info.meta.end() && version->second.vr == "OB" &&
          version->second.value == std::string("\0\1", 2);
  for (const std::uint16_t e : {std::uint16_t(0x0002), std::uint16_t(0x0003),
                               std::uint16_t(0x0010), std::uint16_t(0x0012)}) {
    const auto it = info.meta.find(e);
    if (it == info.meta.end() || it->second.vr != "UI" || clean(it->second.value).empty()) {
      valid = false;
      continue;
    }
    const std::string& v = it->second.value;
    if (v.size() % 2 != 0 || v.back() == ' ') valid = false;
  }
  for (const auto& [e, m] : info.meta) {
    (void)e;
    if (m.value.size() % 2 != 0) valid = false;
  }
  info.validMeta = valid;
  return info;
}

void put16(Bytes& out, std::uint16_t v) {
  out.push_back(static_cast<std::uint8_t>(v & 0xFF));
  out.push_back(static_cast<std::uint8_t>(v >> 8));
}
void put32(Bytes& out, std::uint32_t v) {
  for (int i = 0; i < 4; ++i) out.push_back(static_cast<std::uint8_t>(v >> (8 * i)));
}

void appendMeta(Bytes& out, std::uint16_t element, MetaElement m) {
  if (m.value.size() % 2 != 0) {
    const bool zero = m.vr == "UI" || m.vr == "OB" || m.vr == "OW" || m.vr == "UN" ||
                      m.vr == "OF" || m.vr == "OD";
    m.value.push_back(zero ? '\0' : ' ');
  }
  put16(out, 0x0002);
  put16(out, element);
  out.insert(out.end(), m.vr.begin(), m.vr.end());
  if (longVr(m.vr)) {
    put16(out, 0);
    put32(out, static_cast<std::uint32_t>(m.value.size()));
  } else {
    put16(out, static_cast<std::uint16_t>(m.value.size()));
  }
  out.insert(out.end(), m.value.begin(), m.value.end());
}

Bytes repairedHeader(const Info& info) {
  auto meta = info.meta;
  meta[0x0001] = {"OB", std::string("\0\1", 2)};
  const auto setUid = [&](std::uint16_t e, const std::string& value) {
    meta[e] = {"UI", clean(value)};
  };
  setUid(0x0002, info.sopClass);
  setUid(0x0003, info.sopInstance);
  setUid(0x0010, info.syntax);
  const auto impl = meta.find(0x0012);
  if (impl == meta.end() || clean(impl->second.value).empty()) {
    setUid(0x0012, kImplementation);
  } else {
    setUid(0x0012, impl->second.value);
  }
  Bytes body;
  for (const auto& [e, m] : meta) {
    if (!longVr(m.vr) && m.value.size() > 0xFFFE) continue;
    appendMeta(body, e, m);
  }
  Bytes out(128, 0);
  out.insert(out.end(), {'D', 'I', 'C', 'M'});
  Bytes len;
  put32(len, static_cast<std::uint32_t>(body.size()));
  appendMeta(out, 0x0000, {"UL", std::string(len.begin(), len.end())});
  out.insert(out.end(), body.begin(), body.end());
  return out;
}

template <typename T>
int compareOptional(const std::optional<T>& a, const std::optional<T>& b) {
  if (a.has_value() != b.has_value()) return a.has_value() ? -1 : 1;
  if (!a.has_value()) return 0;
  if (*a < *b) return -1;
  if (*b < *a) return 1;
  return 0;
}

int naturalCompare(const std::string& a, const std::string& b) {
  std::size_t i = 0, j = 0;
  const auto digit = [](char c) { return c >= '0' && c <= '9'; };
  while (i < a.size() && j < b.size()) {
    if (digit(a[i]) && digit(b[j])) {
      std::size_t ae = i, be = j;
      while (ae < a.size() && digit(a[ae])) ++ae;
      while (be < b.size() && digit(b[be])) ++be;
      while (i < ae && a[i] == '0') ++i;
      while (j < be && b[j] == '0') ++j;
      if (ae - i != be - j) return ae - i < be - j ? -1 : 1;
      const int c = a.compare(i, ae - i, b, j, be - j);
      if (c != 0) return c;
      i = ae;
      j = be;
    } else {
      if (a[i] != b[j])
        return static_cast<unsigned char>(a[i]) < static_cast<unsigned char>(b[j]) ? -1 : 1;
      ++i;
      ++j;
    }
  }
  if (i != a.size()) return 1;
  if (j != b.size()) return -1;
  return a.compare(b);
}

bool before(const Info& a, const Info& b) {
  int c = compareOptional(a.instance, b.instance);
  if (c) return c < 0;
  c = compareOptional(a.acquisition, b.acquisition);
  if (c) return c < 0;
  c = compareOptional(a.temporal, b.temporal);
  if (c) return c < 0;
  c = compareOptional(a.location, b.location);
  if (c) return c < 0;
  c = naturalCompare(a.sopInstance, b.sopInstance);
  if (c) return c < 0;
  c = naturalCompare(utf8(a.path.filename()), utf8(b.path.filename()));
  if (c) return c < 0;
  return utf8(a.path) < utf8(b.path);
}

std::string padded(std::string s, std::size_t width) {
  if (s.size() < width) s.insert(0, width - s.size(), '0');
  return s;
}

std::string seriesPart(const std::string& number) {
  const auto n = integer(number);
  if (!n) return "0000";
  if (*n < 0) return "-" + padded(std::to_string(-(*n)), 3);
  return padded(std::to_string(*n), 4);
}

bool writeOutput(const Info& info, const fs::path& target) {
  std::ifstream in(info.path, std::ios::binary);
  if (!in) return false;
  std::ofstream out(target, std::ios::binary | std::ios::trunc);
  if (!out) return false;
  if (!info.validMeta) {
    const Bytes head = repairedHeader(info);
    out.write(reinterpret_cast<const char*>(head.data()), static_cast<std::streamsize>(head.size()));
    in.seekg(static_cast<std::streamoff>(info.dataset));
  }
  std::vector<char> buffer(256 * 1024);
  while (in) {
    in.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
    const auto n = in.gcount();
    if (n > 0) out.write(buffer.data(), n);
    if (!out) return false;
  }
  if (in.bad() || !in.eof()) return false;
  out.flush();
  out.close();
  return !out.fail();
}

bool replaceFile(const fs::path& from, const fs::path& to) {
  std::error_code ec;
  fs::rename(from, to, ec);
  if (!ec) return true;
  return false;
}

fs::path uniqueDir(const fs::path& parent, const std::string& base) {
  for (int i = 1; i < 100000; ++i) {
    const fs::path p = parent / (i == 1 ? base : base + "-" + std::to_string(i));
    std::error_code ec;
    if (fs::create_directory(p, ec)) return p;
    if (ec && ec != std::errc::file_exists) return {};
  }
  return {};
}

struct Cleanup {
  fs::path path;
  ~Cleanup() {
    if (!path.empty()) {
      std::error_code ec;
      fs::remove_all(path, ec);
    }
  }
};

}  // namespace

std::string dicomExportFileName(const std::string& seriesNumber, std::size_t sequence,
                                std::size_t total) {
  const std::size_t width = std::max<std::size_t>(5, std::to_string(std::max(total, sequence)).size());
  return "IM-" + seriesPart(seriesNumber) + "-" + padded(std::to_string(sequence), width) + ".dcm";
}

DicomExportResult exportDicomSeriesOrdered(const std::vector<fs::path>& files,
                                           const fs::path& folder,
                                           const std::string& fallbackSeriesNumber) {
  DicomExportResult result;
  result.folder = folder;
  try {
    std::vector<Info> items;
    std::set<fs::path> seen;
    for (const fs::path& file : files) {
      if (file.empty()) continue;
      std::error_code ec;
      fs::path key = fs::weakly_canonical(file, ec);
      if (ec) key = fs::absolute(file).lexically_normal();
      // Многокадровый файл встречается в списке по разу на кадр.
      if (!seen.insert(key).second) continue;
      Info info = inspect(file);
      if (!info.recognized) {
        result.error = "не удалось прочитать DICOM: " + utf8(file);
        result.total = files.size();
        return result;
      }
      if (!info.validMeta && (info.sopClass.empty() || info.sopInstance.empty())) {
        result.error = "в DICOM отсутствует SOP Class или SOP Instance UID: " + utf8(file);
        result.total = files.size();
        return result;
      }
      items.push_back(std::move(info));
    }
    result.total = items.size();
    if (items.empty()) {
      result.error = "нет файлов для экспорта";
      return result;
    }
    std::stable_sort(items.begin(), items.end(), before);

    std::string series = fallbackSeriesNumber;
    for (const Info& item : items) {
      if (item.seriesNumber) {
        series = std::to_string(*item.seriesNumber);
        break;
      }
    }

    std::error_code ec;
    fs::create_directories(folder, ec);
    if (ec) {
      result.error = "не удалось создать папку: " + ec.message();
      return result;
    }

    const std::string prefix = "IM-" + seriesPart(series) + "-";
    std::vector<std::string> names;
    std::set<std::string> nameSet;
    for (std::size_t i = 0; i < items.size(); ++i) {
      names.push_back(dicomExportFileName(series, i + 1, items.size()));
      nameSet.insert(names.back());
    }

    // Если в папке уже есть другой экспорт с тем же номером серии, не смешиваем
    // и не перезаписываем чужие срезы: создаём отдельную подпапку.
    bool conflict = false;
    for (const auto& entry : fs::directory_iterator(folder)) {
      std::string name = utf8(entry.path().filename());
      std::string upper = name;
      for (char& c : upper) {
        if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
      }
      if (upper.rfind(prefix, 0) != 0 || upper.size() < 4 ||
          upper.compare(upper.size() - 4, 4, ".DCM") != 0) continue;
      if (!nameSet.count(name)) {
        conflict = true;
        break;
      }
      const Info existing = inspect(entry.path());
      const auto index = static_cast<std::size_t>(
          std::find(names.begin(), names.end(), name) - names.begin());
      const Info& wanted = items[index];
      const bool sameSeries = !existing.seriesUid.empty() && existing.seriesUid == wanted.seriesUid;
      if (!sameSeries && !(existing.sopInstance == wanted.sopInstance && !wanted.sopInstance.empty())) {
        conflict = true;
        break;
      }
      if (fs::is_directory(entry.path())) {
        conflict = true;
        break;
      }
    }
    if (conflict) {
      const fs::path sub = uniqueDir(folder, "IM-" + seriesPart(series));
      if (sub.empty()) {
        result.error = "не удалось создать отдельную папку для экспорта";
        return result;
      }
      result.folder = sub;
    }

    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    Cleanup staging{uniqueDir(result.folder, ".aegleum-export-" + std::to_string(stamp))};
    if (staging.path.empty()) {
      result.error = "не удалось создать временную папку для экспорта";
      return result;
    }

    // Сначала записываем всё во временную папку: экспорт в исходную папку
    // не должен затереть ещё не прочитанные исходные файлы.
    for (std::size_t i = 0; i < items.size(); ++i) {
      if (!writeOutput(items[i], staging.path / names[i])) {
        result.error = "не удалось записать файл: " + utf8(items[i].path);
        return result;
      }
    }

    // Сохраняем прежние файлы назначения, чтобы при ошибке вернуть их.
    const fs::path backup = staging.path / "backup";
    fs::create_directory(backup);
    std::vector<std::size_t> installed;
    std::vector<std::size_t> backed;
    bool failed = false;
    for (std::size_t i = 0; i < items.size(); ++i) {
      const fs::path target = result.folder / names[i];
      ec.clear();
      if (fs::exists(fs::symlink_status(target, ec))) {
        if (!replaceFile(target, backup / names[i])) {
          failed = true;
          result.error = "не удалось заменить файл: " + utf8(target);
          break;
        }
        backed.push_back(i);
      }
      if (!replaceFile(staging.path / names[i], target)) {
        failed = true;
        result.error = "не удалось записать файл: " + utf8(target);
        break;
      }
      installed.push_back(i);
    }
    if (failed) {
      for (const auto i : installed) {
        ec.clear();
        fs::remove(result.folder / names[i], ec);
      }
      bool restored = true;
      for (const auto i : backed) {
        if (!replaceFile(backup / names[i], result.folder / names[i])) restored = false;
      }
      if (!restored) {
        result.error += "; предыдущие файлы сохранены в " + utf8(backup);
        staging.path.clear();
      }
      return result;
    }

    for (std::size_t i = 0; i < items.size(); ++i) {
      result.files.push_back(result.folder / names[i]);
      if (!items[i].validMeta) ++result.repaired;
    }
    result.copied = items.size();
  } catch (const std::exception& e) {
    result.error = e.what();
  }
  return result;
}

fs::path loadDicomExportFolder(const fs::path& settingsFile) {
  try {
    std::ifstream in(settingsFile, std::ios::binary);
    if (!in) return {};
    std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    if (text.size() >= 3 && static_cast<unsigned char>(text[0]) == 0xEF &&
        static_cast<unsigned char>(text[1]) == 0xBB &&
        static_cast<unsigned char>(text[2]) == 0xBF) {
      text.erase(0, 3);
    }
    if (!text.empty() && text.back() == '\n') text.pop_back();
    if (!text.empty() && text.back() == '\r') text.pop_back();
    if (text.empty()) return {};
    const fs::path folder = fromUtf8(text);
    std::error_code ec;
    if (!fs::is_directory(folder, ec) || ec) return {};
    return folder;
  } catch (...) {
    return {};
  }
}

bool saveDicomExportFolder(const fs::path& settingsFile, const fs::path& folder) {
  try {
    if (folder.empty()) return false;
    std::error_code ec;
    if (!fs::is_directory(folder, ec) || ec) return false;
    fs::path absolute = fs::absolute(folder, ec);
    if (ec) absolute = folder;
    if (!settingsFile.parent_path().empty()) {
      fs::create_directories(settingsFile.parent_path(), ec);
      if (ec) return false;
    }
    fs::path temp = settingsFile;
    temp += ".tmp";
    {
      std::ofstream out(temp, std::ios::binary | std::ios::trunc);
      if (!out) return false;
      const std::string text = utf8(absolute) + "\n";
      out.write(text.data(), static_cast<std::streamsize>(text.size()));
      out.close();
      if (!out) {
        fs::remove(temp, ec);
        return false;
      }
    }
    fs::rename(temp, settingsFile, ec);
    if (ec) {
      ec.clear();
      fs::remove(settingsFile, ec);
      ec.clear();
      fs::rename(temp, settingsFile, ec);
    }
    return !ec;
  } catch (...) {
    return false;
  }
}

}  // namespace pet
