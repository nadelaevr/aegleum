#pragma once
// Минимальный самодостаточный генератор PDF 1.4 из одной или нескольких
// RGB24-страниц (например, отрендеренный через GDI отчёт с полной поддержкой
// кириллицы и таблиц). Используется как надёжный запасной вариант экспорта
// отчёта в PDF, когда у модуля нет собственного PDF или недоступен Edge.

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace pet {

struct PdfRgbPage {
  int width = 0;
  int height = 0;
  std::vector<std::uint8_t> rgb;  // width * height * 3, сверху вниз
};

// Собирает валидный PDF 1.4 в памяти (страницы масштабируются под лист A4:
// 595 x 842 pt с сохранением пропорций).
inline bool buildRgbPagesPdf(const std::vector<PdfRgbPage>& pages,
                             std::vector<std::uint8_t>& out,
                             std::string& error) {
  out.clear();
  if (pages.empty()) {
    error = "нет страниц для PDF";
    return false;
  }
  for (const PdfRgbPage& p : pages) {
    if (p.width <= 0 || p.height <= 0 ||
        p.rgb.size() != static_cast<std::size_t>(p.width) * static_cast<std::size_t>(p.height) * 3) {
      error = "некорректные размеры RGB-страницы PDF";
      return false;
    }
  }

  const auto appendStr = [&](const std::string& s) {
    out.insert(out.end(), s.begin(), s.end());
  };

  appendStr("%PDF-1.4\n%\xE2\xE3\xCF\xD3\n");

  const std::size_t n = pages.size();
  const std::size_t totalObjs = 2 + 3 * n;
  std::vector<std::size_t> offsets(totalObjs + 1, 0);

  const auto beginObj = [&](std::size_t id) {
    offsets[id] = out.size();
    appendStr(std::to_string(id) + " 0 obj\n");
  };

  beginObj(1);
  appendStr("<< /Type /Catalog /Pages 2 0 R >>\nendobj\n");

  beginObj(2);
  std::string kids = "[";
  for (std::size_t i = 0; i < n; ++i) {
    if (i > 0) kids += " ";
    kids += std::to_string(3 + 3 * i) + " 0 R";
  }
  kids += "]";
  appendStr("<< /Type /Pages /Kids " + kids + " /Count " + std::to_string(n) + " >>\nendobj\n");

  constexpr double kA4W = 595.28;
  constexpr double kA4H = 841.89;

  for (std::size_t i = 0; i < n; ++i) {
    const PdfRgbPage& p = pages[i];
    const std::size_t pageId = 3 + 3 * i;
    const std::size_t contentId = 4 + 3 * i;
    const std::size_t imgId = 5 + 3 * i;

    const double scale = std::min(kA4W / static_cast<double>(p.width),
                                  kA4H / static_cast<double>(p.height));
    const double drawW = static_cast<double>(p.width) * scale;
    const double drawH = static_cast<double>(p.height) * scale;
    const double offX = (kA4W - drawW) * 0.5;
    const double offY = kA4H - drawH;

    beginObj(pageId);
    char pageBuf[256];
    std::snprintf(pageBuf, sizeof(pageBuf),
                  "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 %.2f %.2f] "
                  "/Resources << /XObject << /Im0 %zu 0 R >> >> /Contents %zu 0 R >>\nendobj\n",
                  kA4W, kA4H, imgId, contentId);
    appendStr(pageBuf);

    char cmdBuf[160];
    std::snprintf(cmdBuf, sizeof(cmdBuf), "q %.2f 0 0 %.2f %.2f %.2f cm /Im0 Do Q\n",
                  drawW, drawH, offX, offY);
    const std::string cmd(cmdBuf);

    beginObj(contentId);
    appendStr("<< /Length " + std::to_string(cmd.size()) + " >>\nstream\n");
    appendStr(cmd);
    appendStr("endstream\nendobj\n");

    beginObj(imgId);
    char imgHdr[256];
    std::snprintf(imgHdr, sizeof(imgHdr),
                  "<< /Type /XObject /Subtype /Image /Width %d /Height %d "
                  "/ColorSpace /DeviceRGB /BitsPerComponent 8 /Length %zu >>\nstream\n",
                  p.width, p.height, p.rgb.size());
    appendStr(imgHdr);
    out.insert(out.end(), p.rgb.begin(), p.rgb.end());
    appendStr("\nendstream\nendobj\n");
  }

  const std::size_t xrefPos = out.size();
  appendStr("xref\n0 " + std::to_string(totalObjs + 1) + "\n");
  appendStr("0000000000 65535 f \n");
  for (std::size_t id = 1; id <= totalObjs; ++id) {
    char line[32];
    std::snprintf(line, sizeof(line), "%010zu 00000 n \n", offsets[id]);
    appendStr(line);
  }
  appendStr("trailer\n<< /Size " + std::to_string(totalObjs + 1) + " /Root 1 0 R >>\nstartxref\n" +
            std::to_string(xrefPos) + "\n%%EOF\n");
  return true;
}

}  // namespace pet
