// Приём DTI из PACS и упорядоченный экспорт DICOM Part 10.
#include "dicom_export.hpp"
#include "dicom_net.hpp"
#include "dicom_series.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <map>
#include <random>
#include <string>
#include <vector>

namespace {
namespace fs = std::filesystem;
using Bytes = std::vector<std::uint8_t>;
int failures = 0;
#define CHECK(c) do { if (!(c)) { std::cerr << "check failed: " #c " (line " << __LINE__ << ")\n"; ++failures; } } while (false)

const std::string kImplicit = "1.2.840.10008.1.2";
const std::string kExplicit = "1.2.840.10008.1.2.1";
const std::string kBig = "1.2.840.10008.1.2.2";
const std::string kMr = "1.2.840.10008.5.1.4.1.1.4";

void put(Bytes& b, std::uint32_t v, int n, bool little = true) {
  for (int i = 0; i < n; ++i) b.push_back(static_cast<std::uint8_t>(v >> (8 * (little ? i : n - 1 - i))));
}
std::uint32_t get(const Bytes& b, std::size_t p, int n) {
  std::uint32_t v = 0;
  for (int i = 0; i < n; ++i) v |= static_cast<std::uint32_t>(b.at(p + i)) << (8 * i);
  return v;
}
std::string binary(std::uint32_t v, int n = 4, bool little = true) {
  Bytes b;
  put(b, v, n, little);
  return std::string(b.begin(), b.end());
}

void add(Bytes& b, const std::string& syntax, std::uint16_t g, std::uint16_t e,
         const std::string& vr, std::string value, bool undefined = false) {
  const bool little = syntax != kBig;
  put(b, g, 2, little);
  put(b, e, 2, little);
  if (!undefined && value.size() % 2) {
    value.push_back(vr == "UI" || vr == "OB" || vr == "OW" || vr == "UN" ? '\0' : ' ');
  }
  const std::uint32_t len = undefined ? 0xFFFFFFFFu : static_cast<std::uint32_t>(value.size());
  if (syntax == kImplicit) {
    put(b, len, 4, little);
  } else {
    b.insert(b.end(), vr.begin(), vr.end());
    const bool lng = vr == "OB" || vr == "OW" || vr == "OF" || vr == "SQ" || vr == "UN" ||
                     vr == "UT" || vr == "OD" || vr == "OL" || vr == "OV" || vr == "UC" || vr == "UR";
    if (lng) {
      put(b, 0, 2, little);
      put(b, len, 4, little);
    } else {
      put(b, len, 2, little);
    }
  }
  b.insert(b.end(), value.begin(), value.end());
}

void item(Bytes& b, std::uint16_t e, const Bytes& value, bool little = true, bool undefined = false) {
  put(b, 0xFFFE, 2, little);
  put(b, e, 2, little);
  put(b, undefined ? 0xFFFFFFFFu : static_cast<std::uint32_t>(value.size()), 4, little);
  b.insert(b.end(), value.begin(), value.end());
}

std::string uid(int i) { return "1.2.826.0.1.77." + std::to_string(i); }

struct Options {
  bool instance = true;
  bool leadingSequence = false;
  bool omitSop = false;
  std::string series = "1.2.826.0.1.88";
  std::string seriesNumber = "6";
  int acquisition = -1;
  int temporal = -1;
  std::string location;
};

bool compressed(const std::string& s) {
  return s != kImplicit && s != kExplicit && s != kBig;
}

Bytes dataset(int i, const std::string& syntax = kExplicit, const Options& o = {}) {
  Bytes b;
  const bool little = syntax != kBig;
  const int slice = (i - 1) % 4;
  const int volume = (i - 1) / 4;
  auto a = [&](std::uint16_t g, std::uint16_t e, const std::string& vr, const std::string& v) {
    add(b, syntax, g, e, vr, v);
  };
  a(0x0008, 0x0008, "CS", "ORIGINAL\\PRIMARY");
  if (o.leadingSequence) {
    add(b, syntax, 0x0008, 0x0010, "SQ", "", true);
    Bytes nested;
    add(nested, syntax, 0x0008, 0x0018, "UI", "9.9.9");
    item(b, 0xE000, nested, little, true);
    item(b, 0xE00D, {}, little);
    item(b, 0xE0DD, {}, little);
  }
  a(0x0008, 0x0016, "UI", kMr);
  if (!o.omitSop) a(0x0008, 0x0018, "UI", uid(i));
  a(0x0008, 0x0060, "CS", "MR");
  a(0x0008, 0x103E, "LO", "DTI TEST");

  // Вложенная последовательность неопределённой длины с чужим InstanceNumber.
  add(b, syntax, 0x0008, 0x1111, "SQ", "", true);
  Bytes nested;
  add(nested, syntax, 0x0020, 0x0013, "IS", "9999");
  item(b, 0xE000, nested, little, true);
  item(b, 0xE00D, {}, little);
  item(b, 0xE0DD, {}, little);

  a(0x0010, 0x0010, "PN", "TEST^DTI");
  a(0x0010, 0x0020, "LO", "DTI1");
  a(0x0018, 0x0050, "DS", "2");
  {
    double gradient[3] = {volume == 0 ? 0.0 : 1.0, 0.0, 0.0};
    std::string fd;
    for (double d : gradient) {
      std::uint64_t bits;
      std::memcpy(&bits, &d, 8);
      for (int k = 0; k < 8; ++k) fd.push_back(static_cast<char>(bits >> (8 * (little ? k : 7 - k))));
    }
    a(0x0018, 0x9087, "FD", fd.substr(0, 8));
    a(0x0018, 0x9089, "FD", fd.substr(0, 8));
  }
  a(0x0019, 0x0010, "LO", "SIEMENS MR HEADER");
  a(0x0019, 0x100C, "IS", volume == 0 ? "0" : "1000");
  a(0x0019, 0x100E, "FD", std::string(8, static_cast<char>(volume)));
  a(0x0020, 0x000D, "UI", "1.2.826.0.1.99");
  a(0x0020, 0x000E, "UI", o.series);
  if (!o.seriesNumber.empty()) a(0x0020, 0x0011, "IS", o.seriesNumber);
  a(0x0020, 0x0012, "IS", std::to_string(o.acquisition >= 0 ? o.acquisition : volume + 1));
  if (o.instance) a(0x0020, 0x0013, "IS", std::to_string(i));
  a(0x0020, 0x0032, "DS", "0\\0\\" + std::to_string(slice * 2));
  a(0x0020, 0x0037, "DS", "1\\0\\0\\0\\1\\0");
  a(0x0020, 0x0100, "UL", binary(static_cast<std::uint32_t>(o.temporal >= 0 ? o.temporal : volume + 1), 4, little));
  a(0x0020, 0x1041, "DS", o.location.empty() ? std::to_string(slice * 2) : o.location);
  a(0x0028, 0x0002, "US", binary(1, 2, little));
  a(0x0028, 0x0004, "CS", "MONOCHROME2");
  a(0x0028, 0x0010, "US", binary(2, 2, little));
  a(0x0028, 0x0011, "US", binary(2, 2, little));
  a(0x0028, 0x0030, "DS", "1\\1");
  a(0x0028, 0x0100, "US", binary(16, 2, little));
  a(0x0028, 0x0101, "US", binary(16, 2, little));
  a(0x0028, 0x0102, "US", binary(15, 2, little));
  a(0x0028, 0x0103, "US", binary(0, 2, little));
  a(0x0029, 0x0010, "LO", "SIEMENS CSA HEADER");
  a(0x0029, 0x1010, "OB", std::string("CSA\0\1\2\3\4", 8));
  a(0x0043, 0x0010, "LO", "GEMS_PARM_01");
  a(0x0043, 0x1039, "IS", std::to_string(volume == 0 ? 0 : 1000000000LL));
  a(0x2005, 0x0010, "LO", "Philips MR Imaging DD 001");
  a(0x2005, 0x1003, "UN", std::string("\0\1\2\3", 4));

  std::string pixels;
  for (int k = 0; k < 4; ++k) pixels += binary(static_cast<std::uint32_t>(i + k), 2, little);
  if (compressed(syntax)) {
    add(b, syntax, 0x7FE0, 0x0010, "OB", "", true);
    item(b, 0xE000, {}, little);
    item(b, 0xE000, Bytes(pixels.begin(), pixels.end()), little);
    item(b, 0xE0DD, {}, little);
  } else {
    a(0x7FE0, 0x0010, "OW", pixels);
  }
  return b;
}

Bytes wrap(const Bytes& data, int i, const std::string& syntax, bool legacy = false) {
  Bytes meta;
  if (!legacy) add(meta, kExplicit, 2, 1, "OB", std::string("\0\1", 2));
  add(meta, kExplicit, 2, 2, "UI", kMr);
  add(meta, kExplicit, 2, 3, "UI", uid(i));
  add(meta, kExplicit, 2, 0x10, "UI", syntax);
  add(meta, kExplicit, 2, 0x12, "UI", "1.2.826.0.1.3680043.10.1077");
  add(meta, kExplicit, 2, 0x16, "AE", "TEST_PACS");
  Bytes out(128, 0);
  out.insert(out.end(), {'D', 'I', 'C', 'M'});
  add(out, kExplicit, 2, 0, "UL", binary(static_cast<std::uint32_t>(meta.size())));
  out.insert(out.end(), meta.begin(), meta.end());
  out.insert(out.end(), data.begin(), data.end());
  return out;
}

void write(const fs::path& p, const Bytes& b) {
  fs::create_directories(p.parent_path());
  std::ofstream out(p, std::ios::binary);
  out.write(reinterpret_cast<const char*>(b.data()), static_cast<std::streamsize>(b.size()));
}
Bytes read(const fs::path& p) {
  std::ifstream in(p, std::ios::binary);
  return Bytes(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

struct Parsed {
  std::map<int, std::string> values;
  std::map<int, std::string> vrs;
  Bytes data;
};

Parsed parse(const fs::path& p) {
  Parsed r;
  const Bytes b = read(p);
  CHECK(b.size() >= 144);
  if (b.size() < 144) return r;
  CHECK(std::all_of(b.begin(), b.begin() + 128, [](std::uint8_t c) { return c == 0; }));
  CHECK(std::memcmp(b.data() + 128, "DICM", 4) == 0);
  std::size_t pos = 132;
  int previous = -1;
  while (pos + 8 <= b.size() && get(b, pos, 2) == 2) {
    const int e = static_cast<int>(get(b, pos + 2, 2));
    CHECK(e > previous);
    previous = e;
    const std::string vr(b.begin() + static_cast<std::ptrdiff_t>(pos + 4),
                         b.begin() + static_cast<std::ptrdiff_t>(pos + 6));
    std::size_t h = 8;
    std::size_t len = get(b, pos + 6, 2);
    if (vr == "OB" || vr == "OW" || vr == "UN") {
      h = 12;
      CHECK(get(b, pos + 6, 2) == 0);
      len = get(b, pos + 8, 4);
    }
    CHECK(len % 2 == 0);
    if (pos + h + len > b.size()) { CHECK(false); return r; }
    std::string v(b.begin() + static_cast<std::ptrdiff_t>(pos + h),
                  b.begin() + static_cast<std::ptrdiff_t>(pos + h + len));
    if (vr == "UI" && !v.empty()) {
      CHECK(v.back() != ' ');
      if (v.back() == '\0') v.pop_back();
    }
    r.values[e] = v;
    r.vrs[e] = vr;
    pos += h + len;
  }
  CHECK(r.vrs[0] == "UL");
  CHECK(r.values[0].size() == 4);
  if (r.values[0].size() == 4) {
    Bytes len(r.values[0].begin(), r.values[0].end());
    CHECK(get(len, 0, 4) == pos - 144);
  }
  CHECK(r.vrs[1] == "OB");
  CHECK(r.values[1] == std::string("\0\1", 2));
  for (int e : {2, 3, 0x10, 0x12}) {
    CHECK(r.vrs[e] == "UI");
    CHECK(!r.values[e].empty());
  }
  r.data.assign(b.begin() + static_cast<std::ptrdiff_t>(pos), b.end());
  return r;
}

std::string name(int i, int series = 6) {
  std::string a = std::to_string(series), b = std::to_string(i);
  return "IM-" + std::string(4 - a.size(), '0') + a + "-" + std::string(5 - b.size(), '0') + b + ".dcm";
}

void testSyntax(const fs::path& base, const std::string& syntax, int index, int count) {
  const fs::path dir = base / ("syntax-" + std::to_string(index));
  const fs::path incoming = dir / "received";
  pet::PacsScpOptions options;
  options.folder = incoming;
  pet::PacsScp scp;
  std::string error;
  const bool started = scp.start(options, error);
  CHECK(started);
  if (!started) return;
  pet::PacsNode node{"PETVIEWER_SCP", "127.0.0.1", scp.port()};
  pet::PacsClient client;

  std::vector<int> order;
  for (int i = 1; i <= count; ++i) order.push_back(i);
  std::mt19937 rng(1234 + index);
  std::shuffle(order.begin(), order.end(), rng);
  std::map<int, Bytes> sent;
  for (int i : order) {
    Options o;
    o.leadingSequence = i % 3 == 0;
    sent[i] = dataset(i, syntax, o);
    // Командный UID одинаковый: имя файла должно браться из набора данных.
    const bool ok = client.storeDataset(node, kMr, "1.2.3", sent[i], syntax, error, 1);
    if (!ok) std::cerr << syntax << ": " << error << "\n";
    CHECK(ok);
  }
  scp.stop();

  std::size_t stored = 0;
  for (const auto& e : fs::directory_iterator(incoming)) {
    (void)e;
    ++stored;
  }
  CHECK(stored == static_cast<std::size_t>(count));
  for (int i = 1; i <= count; ++i) {
    const fs::path p = incoming / (uid(i) + ".dcm");
    CHECK(fs::exists(p));
    if (!fs::exists(p)) continue;
    const Parsed parsed = parse(p);
    CHECK(parsed.values.count(2) && parsed.values.at(2) == kMr);
    CHECK(parsed.values.count(3) && parsed.values.at(3) == uid(i));
    CHECK(parsed.values.count(0x10) && parsed.values.at(0x10) == syntax);
    CHECK(parsed.data == sent[i]);
  }

  std::vector<fs::path> files;
  if (!compressed(syntax)) {
    std::vector<pet::SeriesRecord> records;
    CHECK(pet::listDicomSeries(incoming.string(), records, error));
    CHECK(records.size() == 1);
    if (!records.empty()) {
      CHECK(records[0].files.size() == static_cast<std::size_t>(count));
      for (const auto& f : records[0].files) files.emplace_back(std::u8string(f.begin(), f.end()));
    }
    pet::DicomSeries series;
    CHECK(pet::scanDicom(incoming.string(), series, error));
    CHECK(series.slices.size() == static_cast<std::size_t>(count));
  } else {
    for (const auto& e : fs::directory_iterator(incoming)) files.push_back(e.path());
  }
  std::sort(files.begin(), files.end());
  const auto exported = pet::exportDicomSeriesOrdered(files, dir / "export");
  if (!exported.error.empty()) std::cerr << exported.error << "\n";
  CHECK(exported.error.empty());
  CHECK(exported.copied == static_cast<std::size_t>(count));
  CHECK(exported.repaired == 0);
  for (int i = 1; i <= count && i <= static_cast<int>(exported.files.size()); ++i) {
    const fs::path& out = exported.files[static_cast<std::size_t>(i - 1)];
    CHECK(out.filename() == name(i));
    CHECK(read(out) == read(incoming / (uid(i) + ".dcm")));
    CHECK(parse(out).data == sent[i]);
  }
}

void testLegacyAndFallbacks(const fs::path& base) {
  const fs::path dir = base / "legacy";
  std::vector<fs::path> files;
  std::map<int, Bytes> expected;
  const std::vector<std::string> syntaxes = {kExplicit, kImplicit, kBig};
  int i = 0;
  for (const auto& syntax : syntaxes) {
    for (int kind = 0; kind < 3; ++kind) {
      ++i;
      const Bytes data = dataset(i, syntax);
      expected[i] = data;
      const fs::path p = dir / "in" / (std::to_string(100 - i) + ".dcm");
      if (kind == 0) write(p, wrap(data, i, syntax, true));
      else if (kind == 1) write(p, data);
      else {
        Bytes b = wrap(data, i, syntax, true);
        b.erase(b.begin(), b.begin() + 132);  // метагруппа без преамбулы
        write(p, b);
      }
      files.push_back(p);
    }
  }
  files.push_back(files.front());  // повтор того же многокадрового файла
  std::reverse(files.begin(), files.end());
  const auto out = pet::exportDicomSeriesOrdered(files, dir / "out");
  if (!out.error.empty()) std::cerr << out.error << "\n";
  CHECK(out.copied == 9);
  CHECK(out.repaired == 9);
  for (std::size_t k = 0; k < out.files.size(); ++k) {
    const int n = static_cast<int>(k) + 1;
    const Parsed p = parse(out.files[k]);
    CHECK(p.data == expected[n]);
    CHECK(p.values.count(0x10) && p.values.at(0x10) == syntaxes[k / 3]);
    if (k % 3 != 1) CHECK(p.values.count(0x16) && p.values.at(0x16) == "TEST_PACS ");
  }

  // Повторный экспорт той же серии в ту же папку и экспорт поверх исходных файлов.
  const auto again = pet::exportDicomSeriesOrdered(out.files, dir / "out");
  CHECK(again.error.empty() && again.folder == dir / "out" && again.copied == 9);
  for (std::size_t k = 0; k < again.files.size(); ++k)
    CHECK(parse(again.files[k]).data == expected[static_cast<int>(k) + 1]);

  // Другая серия с тем же SeriesNumber не должна затирать предыдущий экспорт.
  Options other;
  other.series = "1.2.826.0.1.123";
  write(dir / "other.dcm", wrap(dataset(50, kExplicit, other), 50, kExplicit));
  const auto separate = pet::exportDicomSeriesOrdered({dir / "other.dcm"}, dir / "out");
  CHECK(separate.error.empty());
  CHECK(separate.folder != dir / "out");
  CHECK(parse(dir / "out" / name(1)).data == expected[1]);

  // Без InstanceNumber: AcquisitionNumber, TemporalPositionIdentifier, SliceLocation, UID.
  struct F { int id, acq, temp; const char* loc; };
  const std::vector<F> fallback = {
      {10, 2, 1, "-5"}, {2, 1, 2, "1"}, {100, 1, 1, "3.5"},
      {3, 1, 1, "-2"}, {11, 1, 1, "3.5"}, {1, 2, 1, "-5"}};
  std::vector<fs::path> fb;
  for (const auto& f : fallback) {
    Options o;
    o.instance = false;
    o.acquisition = f.acq;
    o.temporal = f.temp;
    o.location = f.loc;
    const fs::path p = dir / "fallback" / (uid(f.id) + ".dcm");
    write(p, wrap(dataset(f.id, kImplicit, o), f.id, kImplicit));
    fb.push_back(p);
  }
  const auto sorted = pet::exportDicomSeriesOrdered(fb, dir / "fallback-out");
  const std::vector<int> want = {3, 11, 100, 2, 1, 10};
  CHECK(sorted.files.size() == want.size());
  for (std::size_t k = 0; k < sorted.files.size() && k < want.size(); ++k)
    CHECK(parse(sorted.files[k]).values[3] == uid(want[k]));

  CHECK(pet::dicomExportFileName("6", 1, 99999) == "IM-0006-00001.dcm");
  CHECK(pet::dicomExportFileName("6", 1, 100000) == "IM-0006-000001.dcm");
  CHECK(pet::dicomExportFileName("12345", 100000, 100000) == "IM-12345-100000.dcm");
  CHECK(pet::dicomExportFileName("", 2, 2) == "IM-0000-00002.dcm");

  // Ошибка чтения не должна оставлять частичный экспорт.
  auto missing = files;
  missing.push_back(dir / "missing.dcm");
  const auto failed = pet::exportDicomSeriesOrdered(missing, dir / "failed");
  CHECK(!failed.error.empty());
  CHECK(failed.copied == 0);
  CHECK(!fs::exists(dir / "failed"));

  // Повреждённая длина метагруппы исправляется.
  Bytes bad = wrap(dataset(1), 1, kExplicit);
  bad[140] = static_cast<std::uint8_t>(bad[140] + 2);
  write(dir / "bad.dcm", bad);
  const auto fixed = pet::exportDicomSeriesOrdered({dir / "bad.dcm"}, dir / "fixed");
  CHECK(fixed.copied == 1 && fixed.repaired == 1);
  if (!fixed.files.empty()) CHECK(parse(fixed.files[0]).data == dataset(1));
}

void testCommandFallback(const fs::path& base) {
  pet::PacsScpOptions options;
  options.folder = base / "command";
  pet::PacsScp scp;
  std::string error;
  CHECK(scp.start(options, error));
  pet::PacsNode node{"PETVIEWER_SCP", "127.0.0.1", scp.port()};
  pet::PacsClient client;
  for (const auto& syntax : {kExplicit, kImplicit, std::string("1.2.840.10008.1.2.5")}) {
    for (int i = 1; i <= 2; ++i) {
      Options o;
      o.omitSop = true;
      const std::string command = "1.2.55." + std::to_string(i) + "." +
                                  (syntax == kExplicit ? "1" : syntax == kImplicit ? "2" : "3");
      CHECK(client.storeDataset(node, kMr, command, dataset(i, syntax, o), syntax, error, 1));
      CHECK(fs::exists(options.folder / (command + ".dcm")));
    }
  }
  Options none;
  none.omitSop = true;
  CHECK(client.storeDataset(node, kMr, "", dataset(1, kExplicit, none), kExplicit, error, 2));
  CHECK(client.storeDataset(node, kMr, "", dataset(2, kExplicit, none), kExplicit, error, 2));
  CHECK(fs::exists(options.folder / "unknown-1.dcm"));
  CHECK(fs::exists(options.folder / "unknown-2.dcm"));
  scp.stop();

  // Отправка сохранённого сжатого файла обратно в PACS.
  CHECK(scp.start(options, error));
  node.port = scp.port();
  const fs::path compressedFile = base / "resend.dcm";
  write(compressedFile, wrap(dataset(7, "1.2.840.10008.1.2.4.90"), 7, "1.2.840.10008.1.2.4.90"));
  CHECK(client.store(node, compressedFile, error));
  scp.stop();
}

void testSettings(const fs::path& base) {
  const fs::path settings = base / "settings" / "dicom-export-dir.txt";
  CHECK(pet::loadDicomExportFolder(settings).empty());
  const fs::path first = base / fs::path(u8"экспорт DICOM");
  const fs::path second = base / "second";
  fs::create_directories(first);
  fs::create_directories(second);
  CHECK(pet::saveDicomExportFolder(settings, first));
  CHECK(pet::loadDicomExportFolder(settings) == fs::absolute(first));
  CHECK(!pet::saveDicomExportFolder(settings, {}));
  CHECK(!pet::saveDicomExportFolder(settings, base / "absent"));
  CHECK(pet::loadDicomExportFolder(settings) == fs::absolute(first));
  CHECK(pet::saveDicomExportFolder(settings, second));
  CHECK(pet::loadDicomExportFolder(settings) == fs::absolute(second));
  fs::remove(second);
  CHECK(pet::loadDicomExportFolder(settings).empty());
}
}  // namespace

int main() {
  const char* keep = std::getenv("AEGLEUM_DICOM_TEST_DIR");
  const fs::path base = keep && *keep ? fs::path(keep)
                                      : fs::temp_directory_path() / "aegleum-dicom-export-test";
  std::error_code ec;
  fs::remove_all(base, ec);
  fs::create_directories(base);
  const std::vector<std::string> syntaxes = {
      kExplicit, kImplicit, "1.2.840.10008.1.2.4.50", "1.2.840.10008.1.2.4.70",
      "1.2.840.10008.1.2.4.90", "1.2.840.10008.1.2.5"};
  for (std::size_t i = 0; i < syntaxes.size(); ++i)
    testSyntax(base, syntaxes[i], static_cast<int>(i), i < 2 ? 124 : 4);
  testLegacyAndFallbacks(base);
  testCommandFallback(base);
  testSettings(base);
  if (!keep || !*keep) fs::remove_all(base, ec);
  if (failures) {
    std::cerr << failures << " check(s) failed\n";
    return 1;
  }
  std::cout << "dicom export tests passed\n";
  return 0;
}
