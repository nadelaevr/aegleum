// ZIP для drag&drop: stored и deflate, каталоги пропускаются, «..» отвергается.

#include "zip_extract.hpp"

#include <cstdio>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace {

const unsigned char kZip[] = {
  0x50, 0x4b, 0x03, 0x04, 0x14, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x21, 0x00, 0x86, 0xa6,
  0x10, 0x36, 0x05, 0x00, 0x00, 0x00, 0x05, 0x00, 0x00, 0x00, 0x05, 0x00, 0x00, 0x00, 0x61, 0x2e,
  0x74, 0x78, 0x74, 0x68, 0x65, 0x6c, 0x6c, 0x6f, 0x50, 0x4b, 0x03, 0x04, 0x14, 0x00, 0x00, 0x00,
  0x08, 0x00, 0x28, 0x01, 0x8d, 0x5d, 0x58, 0xdd, 0x5e, 0x9f, 0x22, 0x01, 0x00, 0x00, 0x00, 0x08,
  0x00, 0x00, 0x09, 0x00, 0x00, 0x00, 0x73, 0x75, 0x62, 0x2f, 0x62, 0x2e, 0x62, 0x69, 0x6e, 0x63,
  0x60, 0x64, 0x62, 0x66, 0x61, 0x65, 0x63, 0xe7, 0xe0, 0xe4, 0xe2, 0xe6, 0xe1, 0xe5, 0xe3, 0x17,
  0x10, 0x14, 0x12, 0x16, 0x11, 0x15, 0x13, 0x97, 0x90, 0x94, 0x92, 0x96, 0x91, 0x95, 0x93, 0x57,
  0x50, 0x54, 0x52, 0x56, 0x51, 0x55, 0x53, 0xd7, 0xd0, 0xd4, 0xd2, 0xd6, 0xd1, 0xd5, 0xd3, 0x37,
  0x30, 0x34, 0x32, 0x36, 0x31, 0x35, 0x33, 0xb7, 0xb0, 0xb4, 0xb2, 0xb6, 0xb1, 0xb5, 0xb3, 0x77,
  0x70, 0x74, 0x72, 0x76, 0x71, 0x75, 0x73, 0xf7, 0xf0, 0xf4, 0xf2, 0xf6, 0xf1, 0xf5, 0xf3, 0x0f,
  0x08, 0x0c, 0x0a, 0x0e, 0x09, 0x0d, 0x0b, 0x8f, 0x88, 0x8c, 0x8a, 0x8e, 0x89, 0x8d, 0x8b, 0x4f,
  0x48, 0x4c, 0x4a, 0x4e, 0x49, 0x4d, 0x4b, 0xcf, 0xc8, 0xcc, 0xca, 0xce, 0xc9, 0xcd, 0xcb, 0x2f,
  0x28, 0x2c, 0x2a, 0x2e, 0x29, 0x2d, 0x2b, 0xaf, 0xa8, 0xac, 0xaa, 0xae, 0xa9, 0xad, 0xab, 0x6f,
  0x68, 0x6c, 0x6a, 0x6e, 0x69, 0x6d, 0x6b, 0xef, 0xe8, 0xec, 0xea, 0xee, 0xe9, 0xed, 0xeb, 0x9f,
  0x30, 0x71, 0xd2, 0xe4, 0x29, 0x53, 0xa7, 0x4d, 0x9f, 0x31, 0x73, 0xd6, 0xec, 0x39, 0x73, 0xe7,
  0xcd, 0x5f, 0xb0, 0x70, 0xd1, 0xe2, 0x25, 0x4b, 0x97, 0x2d, 0x5f, 0xb1, 0x72, 0xd5, 0xea, 0x35,
  0x6b, 0xd7, 0xad, 0xdf, 0xb0, 0x71, 0xd3, 0xe6, 0x2d, 0x5b, 0xb7, 0x6d, 0xdf, 0xb1, 0x73, 0xd7,
  0xee, 0x3d, 0x7b, 0xf7, 0xed, 0x3f, 0x70, 0xf0, 0xd0, 0xe1, 0x23, 0x47, 0x8f, 0x1d, 0x3f, 0x71,
  0xf2, 0xd4, 0xe9, 0x33, 0x67, 0xcf, 0x9d, 0xbf, 0x70, 0xf1, 0xd2, 0xe5, 0x2b, 0x57, 0xaf, 0x5d,
  0xbf, 0x71, 0xf3, 0xd6, 0xed, 0x3b, 0x77, 0xef, 0xdd, 0x7f, 0xf0, 0xf0, 0xd1, 0xe3, 0x27, 0x4f,
  0x9f, 0x3d, 0x7f, 0xf1, 0xf2, 0xd5, 0xeb, 0x37, 0x6f, 0xdf, 0xbd, 0xff, 0xf0, 0xf1, 0xd3, 0xe7,
  0x2f, 0x5f, 0xbf, 0x7d, 0xff, 0xf1, 0xf3, 0xd7, 0xef, 0x3f, 0x7f, 0xff, 0xfd, 0x67, 0x18, 0xf5,
  0xff, 0xa8, 0xff, 0x47, 0xfd, 0x3f, 0xea, 0xff, 0x51, 0xff, 0x8f, 0xfa, 0x7f, 0x04, 0xfa, 0x1f,
  0x00, 0x50, 0x4b, 0x03, 0x04, 0x14, 0x00, 0x00, 0x00, 0x00, 0x00, 0x28, 0x01, 0x8d, 0x5d, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00, 0x64,
  0x69, 0x72, 0x2f, 0x50, 0x4b, 0x01, 0x02, 0x14, 0x03, 0x14, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x21, 0x00, 0x86, 0xa6, 0x10, 0x36, 0x05, 0x00, 0x00, 0x00, 0x05, 0x00, 0x00, 0x00, 0x05,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x80, 0x01, 0x00, 0x00, 0x00,
  0x00, 0x61, 0x2e, 0x74, 0x78, 0x74, 0x50, 0x4b, 0x01, 0x02, 0x14, 0x03, 0x14, 0x00, 0x00, 0x00,
  0x08, 0x00, 0x28, 0x01, 0x8d, 0x5d, 0x58, 0xdd, 0x5e, 0x9f, 0x22, 0x01, 0x00, 0x00, 0x00, 0x08,
  0x00, 0x00, 0x09, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x80, 0x01,
  0x28, 0x00, 0x00, 0x00, 0x73, 0x75, 0x62, 0x2f, 0x62, 0x2e, 0x62, 0x69, 0x6e, 0x50, 0x4b, 0x01,
  0x02, 0x14, 0x03, 0x14, 0x00, 0x00, 0x00, 0x00, 0x00, 0x28, 0x01, 0x8d, 0x5d, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x10, 0x00, 0xfd, 0x41, 0x71, 0x01, 0x00, 0x00, 0x64, 0x69, 0x72, 0x2f, 0x50,
  0x4b, 0x05, 0x06, 0x00, 0x00, 0x00, 0x00, 0x03, 0x00, 0x03, 0x00, 0x9c, 0x00, 0x00, 0x00, 0x93,
  0x01, 0x00, 0x00, 0x00, 0x00,
};

int failures = 0;
void expect(bool condition, const char* what) {
  if (condition) return;
  std::cerr << "FAILED: " << what << "\n";
  ++failures;
}

}  // namespace

std::string utf8Of(const fs::path& p) {
  const auto u = p.u8string();
  return std::string(u.begin(), u.end());
}

int main() {
  const fs::path folder = fs::temp_directory_path() / "pet_zip_test";
  std::error_code code;
  fs::remove_all(folder, code);
  fs::create_directories(folder, code);
  std::string error;
  const int count = pet::extractZip(kZip, sizeof(kZip), folder.string(), error);
  expect(count == 2, "two files extracted");
  if (count != 2) std::cerr << "error: " << error << "\n";
  std::ifstream a(folder / "a.txt", std::ios::binary);
  std::string text((std::istreambuf_iterator<char>(a)), std::istreambuf_iterator<char>());
  expect(text == "hello", "stored entry content");
  std::ifstream b(folder / "sub" / "b.bin", std::ios::binary);
  std::string bytes((std::istreambuf_iterator<char>(b)), std::istreambuf_iterator<char>());
  expect(bytes.size() == 2048, "deflated entry size");
  bool pattern = bytes.size() == 2048;
  for (std::size_t i = 0; i < bytes.size() && pattern; ++i) {
    pattern = static_cast<unsigned char>(bytes[i]) == (i % 256);
  }
  expect(pattern, "deflated entry content");

  // Архив с «..» не должен ничего писать за пределы папки.
  const unsigned char escape[] = {0x50, 0x4b, 0x03, 0x04, 0x14, 0x00, 0x00, 0x00,
                                  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
                                  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
                                  0x06, 0x00, 0x00, 0x00, 0x2e, 0x2e, 0x2f, 0x78,
                                  0x01, 0x00, 0x00, 0x00, 0x7a};
  error.clear();
  const int escaped = pet::extractZip(escape, sizeof(escape), folder.string(), error);
  expect(escaped < 0, "path traversal rejected");
  // Потоковая распаковка: DICOM пишется, посторонние файлы пропускаются.
  {
    std::vector<std::uint8_t> dicom(300, 0);
    dicom[128] = 'D';
    dicom[129] = 'I';
    dicom[130] = 'C';
    dicom[131] = 'M';
    const std::string report = "just a report";
    const auto buildZip = [&]() {
      std::vector<std::uint8_t> out;
      const auto put16 = [&](std::uint16_t value) {
        out.push_back(static_cast<std::uint8_t>(value & 0xFF));
        out.push_back(static_cast<std::uint8_t>(value >> 8));
      };
      const auto put32 = [&](std::uint32_t value) {
        for (int i = 0; i < 4; ++i) out.push_back(static_cast<std::uint8_t>(value >> (8 * i)));
      };
      struct Item {
        std::string name;
        const std::vector<std::uint8_t>* bytes;
      };
      const std::vector<Item> items = {{"study/one.dcm", &dicom}, {"info.txt", nullptr}};
      std::vector<std::uint32_t> offsets;
      for (std::size_t i = 0; i < items.size(); ++i) {
        const std::vector<std::uint8_t> text(report.begin(), report.end());
        const std::vector<std::uint8_t>& payload =
            items[i].bytes != nullptr ? *items[i].bytes : text;
        offsets.push_back(static_cast<std::uint32_t>(out.size()));
        put32(0x04034b50u);
        put16(20);
        put16(0);
        put16(0);  // stored
        put16(0);
        put16(0);
        put32(0);  // crc не проверяем
        put32(static_cast<std::uint32_t>(payload.size()));
        put32(static_cast<std::uint32_t>(payload.size()));
        put16(static_cast<std::uint16_t>(items[i].name.size()));
        put16(0);
        out.insert(out.end(), items[i].name.begin(), items[i].name.end());
        out.insert(out.end(), payload.begin(), payload.end());
      }
      const std::uint32_t directoryOffset = static_cast<std::uint32_t>(out.size());
      for (std::size_t i = 0; i < items.size(); ++i) {
        const std::vector<std::uint8_t> text(report.begin(), report.end());
        const std::vector<std::uint8_t>& payload =
            items[i].bytes != nullptr ? *items[i].bytes : text;
        put32(0x02014b50u);
        put16(20);
        put16(20);
        put16(0);
        put16(0);
        put16(0);
        put16(0);
        put32(0);
        put32(static_cast<std::uint32_t>(payload.size()));
        put32(static_cast<std::uint32_t>(payload.size()));
        put16(static_cast<std::uint16_t>(items[i].name.size()));
        put16(0);
        put16(0);
        put16(0);
        put16(0);
        put32(0);
        put32(offsets[i]);
        out.insert(out.end(), items[i].name.begin(), items[i].name.end());
      }
      const std::uint32_t directorySize = static_cast<std::uint32_t>(out.size()) - directoryOffset;
      put32(0x06054b50u);
      put16(0);
      put16(0);
      put16(static_cast<std::uint16_t>(items.size()));
      put16(static_cast<std::uint16_t>(items.size()));
      put32(directorySize);
      put32(directoryOffset);
      put16(0);
      return out;
    };
    const fs::path archive = fs::temp_directory_path() / "pet_zip_stream_test.zip";
    const std::vector<std::uint8_t> bytes = buildZip();
    std::ofstream(archive, std::ios::binary)
        .write(reinterpret_cast<const char*>(bytes.data()),
               static_cast<std::streamsize>(bytes.size()));
    const fs::path target = fs::temp_directory_path() / "pet_zip_stream_test";
    fs::remove_all(target, code);
    pet::ZipStreamSummary summary;
    std::string streamError;
    int reported = 0;
    const int streamed = pet::extractZipStreaming(
        archive.string(), target.string(), streamError, {}, &summary);
    reported = streamed;
    expect(streamed == 1, "streaming writes only dicom");
    expect(summary.written == 1 && summary.skipped >= 0, "streaming summary");
    expect(fs::exists(target / "study" / "one.dcm"), "streaming keeps relative path");
    expect(!fs::exists(target / "info.txt"), "streaming skips non-dicom");
    if (reported < 0) std::cerr << "stream error: " << streamError << "\n";
    fs::remove(archive, code);
    fs::remove_all(target, code);
  }


  // t96u: имена внутри zip в CP866/CP1251 (без флага UTF-8) и кириллическое имя
  // самого архива. На Windows fs::u8path бросал исключение в рабочем потоке
  // потоковой распаковки, и просмотрщик падал (0xC0000005).
  {
    const auto put16v = [](std::vector<std::uint8_t>& out, std::uint16_t v) {
      out.push_back(static_cast<std::uint8_t>(v & 0xFF));
      out.push_back(static_cast<std::uint8_t>(v >> 8));
    };
    const auto put32v = [](std::vector<std::uint8_t>& out, std::uint32_t v) {
      for (int i = 0; i < 4; ++i) out.push_back(static_cast<std::uint8_t>(v >> (8 * i)));
    };
    std::vector<std::uint8_t> dicom(200, 0);
    dicom[128] = 'D'; dicom[129] = 'I'; dicom[130] = 'C'; dicom[131] = 'M';
    const auto build = [&](const std::string& name, std::uint16_t flags) {
      std::vector<std::uint8_t> out;
      put32v(out, 0x04034b50u); put16v(out, 20); put16v(out, flags); put16v(out, 0);
      put16v(out, 0); put16v(out, 0); put32v(out, 0);
      put32v(out, static_cast<std::uint32_t>(dicom.size()));
      put32v(out, static_cast<std::uint32_t>(dicom.size()));
      put16v(out, static_cast<std::uint16_t>(name.size())); put16v(out, 0);
      out.insert(out.end(), name.begin(), name.end());
      out.insert(out.end(), dicom.begin(), dicom.end());
      const std::uint32_t cd = static_cast<std::uint32_t>(out.size());
      put32v(out, 0x02014b50u); put16v(out, 20); put16v(out, 20); put16v(out, flags); put16v(out, 0);
      put16v(out, 0); put16v(out, 0); put32v(out, 0);
      put32v(out, static_cast<std::uint32_t>(dicom.size()));
      put32v(out, static_cast<std::uint32_t>(dicom.size()));
      put16v(out, static_cast<std::uint16_t>(name.size())); put16v(out, 0); put16v(out, 0);
      put16v(out, 0); put16v(out, 0); put32v(out, 0); put32v(out, 0);
      out.insert(out.end(), name.begin(), name.end());
      const std::uint32_t cdSize = static_cast<std::uint32_t>(out.size()) - cd;
      put32v(out, 0x06054b50u); put16v(out, 0); put16v(out, 0); put16v(out, 1); put16v(out, 1);
      put32v(out, cdSize); put32v(out, cd); put16v(out, 0);
      return out;
    };
    // "Иванова/one.dcm" в CP866 и CP1251; "МРТ/two.dcm" в UTF-8 с флагом.
    const std::string cp866 = std::string("\x88\xA2\xA0\xAD\xAE\xA2\xA0/one.dcm", 15);
    const std::string cp1251 = std::string("\xC8\xE2\xE0\xED\xEE\xE2\xE0/one.dcm", 15);
    const std::string utf8 = "\xD0\x9C\xD0\xA0\xD0\xA2/two.dcm";
    const std::string wantDir = "\xD0\x98\xD0\xB2\xD0\xB0\xD0\xBD\xD0\xBE\xD0\xB2\xD0\xB0";
    struct Case { std::string name; std::uint16_t flags; std::string dir; std::string file; const char* label; };
    const std::vector<Case> cases = {
        {cp866, 0, wantDir, "one.dcm", "cp866"},
        {cp1251, 0, wantDir, "one.dcm", "cp1251"},
        {utf8, 0x0800, "\xD0\x9C\xD0\xA0\xD0\xA2", "two.dcm", "utf8"},
    };
    for (const Case& c : cases) {
      const std::vector<std::uint8_t> bytes = build(c.name, c.flags);
      // Имя архива на кириллице (UTF-8 путь, как его передаёт narrow() из DragQueryFileW).
      const fs::path archive = fs::temp_directory_path() /
          fs::u8path(std::string("\xD0\x98\xD0\xB2\xD0\xB0\xD0\xBD\xD0\xBE\xD0\xB2\xD0\xB0 \xD0\xA2.\xD0\x92. ") + c.label + ".zip");
      std::ofstream(archive, std::ios::binary)
          .write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
      const fs::path target = fs::temp_directory_path() / (std::string("pet_zip_cyr_") + c.label);
      fs::remove_all(target, code);
      std::string err;
      pet::ZipStreamSummary summary;
      int streamed = -99;
      try {
        streamed = pet::extractZipStreaming(utf8Of(archive), utf8Of(target), err, {}, &summary);
      } catch (const std::exception& e) {
        std::cerr << "exception in streaming (" << c.label << "): " << e.what() << "\n";
      }
      expect(streamed == 1, (std::string("cyrillic streaming ") + c.label).c_str());
      expect(fs::exists(target / fs::u8path(c.dir) / c.file),
             (std::string("cyrillic entry name decoded ") + c.label).c_str());
      if (streamed != 1) std::cerr << "stream error: " << err << "\n";
      const fs::path full = fs::temp_directory_path() / (std::string("pet_zip_cyr_full_") + c.label);
      fs::remove_all(full, code);
      std::string err2;
      int extracted = -99;
      try {
        extracted = pet::extractZip(utf8Of(archive), utf8Of(full), err2);
      } catch (const std::exception& e) {
        std::cerr << "exception in extractZip (" << c.label << "): " << e.what() << "\n";
      }
      expect(extracted == 1, (std::string("cyrillic extractZip ") + c.label).c_str());
      expect(fs::exists(full / fs::u8path(c.dir) / c.file),
             (std::string("cyrillic extractZip name decoded ") + c.label).c_str());
      fs::remove(archive, code);
      fs::remove_all(target, code);
      fs::remove_all(full, code);
    }
  }

  fs::remove_all(folder, code);
  if (failures == 0) std::cout << "zip ok\n";
  return failures == 0 ? 0 : 1;
}
