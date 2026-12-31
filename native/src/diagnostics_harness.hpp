// diagnostics_harness.hpp — extracted from native/src/main.cpp (Sprint Phase 2 modular refactor).
// Headless diagnostics: --selftest, --gputest, --pacsshot, --shot, protocol export, crash filter.
//
// Included verbatim, in the original order, from native/src/main.cpp. It relies on the
// declarations that precede the #include there (same translation unit), so it is not a
// standalone header. Keep the include position unchanged.
#pragma once

// Папка рядом с exe: туда пишутся отчёт и BMP, чтобы пользователю не нужно
// было искать файлы по всей системе.
std::wstring exeFolder() {
  wchar_t path[32768] = {0};
  const DWORD length = GetModuleFileNameW(nullptr, path, 32768);
  std::wstring full(path, length);
  const std::size_t slash = full.find_last_of(L"\\/");
  return slash == std::wstring::npos ? std::wstring(L".") : full.substr(0, slash);
}

// Диагностика без окна и без Direct3D: разобрать серию, декодировать срез,
// записать текстовый отчёт и BMP. По BMP сразу видно, врёт читатель или вывод.
int runSelfTest(const std::wstring& path) {
  const std::wstring folder = exeFolder();
  std::string report = "Aegleum native selftest\n";
  report += "input: " + (path.empty() ? std::string("<none>") : narrow(path)) + "\n";

  pet::DicomSeries series;
  std::string error;
  const bool scanned = !path.empty() && pet::scanDicom(narrow(path), series, error);
  report += scanned ? "scan: ok\n" : "scan: failed - " + (path.empty() ? "no path" : error) + "\n";

  // Дамп тегов первого файла: без него не понять, почему серия не открылась
  // (энхансед-серия, functional groups, сжатие, чужой синтаксис).
  if (!path.empty()) {
    std::filesystem::path probe = nativePath(path);
    std::error_code probeCode;
    if (std::filesystem::is_directory(probe, probeCode)) {
      for (const auto& entry : std::filesystem::recursive_directory_iterator(
               probe, std::filesystem::directory_options::skip_permission_denied, probeCode)) {
        if (entry.is_regular_file(probeCode)) {
          probe = entry.path();
          break;
        }
      }
      if (std::filesystem::is_directory(probe, probeCode)) probe.clear();
    }
    if (!probe.empty()) {
      report += "\n--- first elements of " + narrow(widePath(probe)) + " ---\n";
      report += pet::dumpDicomElements(narrow(widePath(probe)), 120);
    }
  }

  std::wstring summary = scanned ? L"Серия найдена." : L"Серия не найдена.";
  if (scanned) {
    const int index = series.slices.empty() ? 0 : static_cast<int>(series.slices.size() / 2);
    pet::DicomPixels pixels;
    std::string sliceError;
    const bool decoded =
        !series.slices.empty() &&
        pet::loadDicomSlice(series.slices[static_cast<std::size_t>(index)].path, series, pixels,
                            sliceError, series.slices[static_cast<std::size_t>(index)].frame);
    const pet::SliceStats stats =
        decoded ? pet::computeSliceStats(pixels.hu.data(), pixels.width, pixels.height)
                : pet::SliceStats{};
    report += pet::describeSeries(series, index, stats);
    {
      std::string raw = "raw samples:";
      for (int i = 0; i < pixels.rawSampleCount; ++i) raw += " " + std::to_string(pixels.rawSample[i]);
      report += raw + "\n";
      report += "used slope: " + std::to_string(pixels.usedSlope) + ", intercept: " +
                std::to_string(pixels.usedIntercept) + "\n";
      std::string huSample = "hu samples:";
      for (std::size_t i = 0; i < 8 && i < pixels.hu.size(); ++i)
        huSample += " " + std::to_string(pixels.hu[i]);
      report += huSample + "\n";
    }

    if (!decoded) {
      report += "decode: failed - " + sliceError + "\n";
      summary += L"\nДекодирование среза не удалось.";
    } else {
      const pet::AutoWindow window = pet::computeAutoWindow(pixels.hu.data(), pixels.hu.size());
      report += "auto window: " + std::to_string(window.low) + ".." + std::to_string(window.high) +
                "\n";
      std::vector<std::uint8_t> bmp;
      std::string bmpError;
      bool bmpWritten = false;
      if (pet::encodeSliceBmp(bmp, pixels.hu.data(), pixels.width, pixels.height, window.low,
                              window.high)) {
        // Путь открываем через std::filesystem: кириллица в пути на Windows
        // иначе теряется.
        std::ofstream stream(nativePath(folder + L"/selftest.bmp"), std::ios::binary);
        if (stream) {
          stream.write(reinterpret_cast<const char*>(bmp.data()),
                       static_cast<std::streamsize>(bmp.size()));
          bmpWritten = static_cast<bool>(stream);
        } else {
          bmpError = "cannot create selftest.bmp";
        }
      } else {
        bmpError = "no pixels for bmp";
      }
      // Замер листания: сколько стоит прочитать и раскодировать срез с диска.
      // Это то, что человек чувствует колесом, а не только fps отрисовки.
      {
        const int samples = std::min<int>(16, static_cast<int>(series.slices.size()));
        if (samples > 0) {
          LARGE_INTEGER frequency{};
          LARGE_INTEGER start{};
          LARGE_INTEGER finish{};
          QueryPerformanceFrequency(&frequency);
          QueryPerformanceCounter(&start);
          std::size_t decodedBytes = 0;
          int loaded = 0;
          for (int i = 0; i < samples; ++i) {
            pet::DicomPixels timing;
            std::string timingError;
            const pet::DicomSlice& slice = series.slices[static_cast<std::size_t>(i)];
            if (pet::loadDicomSlice(slice.path, series, timing, timingError, slice.frame)) {
              decodedBytes += timing.hu.size() * sizeof(std::int16_t);
              ++loaded;
            }
          }
          QueryPerformanceCounter(&finish);
          const double seconds = static_cast<double>(finish.QuadPart - start.QuadPart) /
                                 static_cast<double>(frequency.QuadPart);
          if (loaded > 0 && seconds > 0.0) {
            char line[160];
            std::snprintf(line, sizeof(line), "decode: %.2f ms per slice, %.1f MB/s (%d slices)\n",
                          seconds * 1000.0 / loaded,
                          static_cast<double>(decodedBytes) / (1024.0 * 1024.0) / seconds, loaded);
            report += line;
          }
        }
      }

      if (bmpWritten) {
        report += "bmp: selftest.bmp\n";
        summary += L"\nСрез записан в selftest.bmp.";
      } else {
        report += "bmp: failed - " + bmpError + "\n";
      }
      summary += L"\nПиксели: " + std::to_wstring(stats.min) + L".." + std::to_wstring(stats.max) +
                 L", медиана " + std::to_wstring(stats.p50) + L".";
    }
  }

  const std::wstring reportPath = folder + L"/selftest.txt";
  {
    std::ofstream stream(nativePath(reportPath), std::ios::binary);
    stream << report;
  }
  summary += L"\n\nОтчёт: selftest.txt рядом с программой.";
#ifdef _WIN32
  MessageBoxW(nullptr, summary.c_str(), L"Aegleum: самодиагностика", MB_ICONINFORMATION);
#else
  std::fputs(report.c_str(), stdout);
#endif
  return scanned ? 0 : 2;
}

// --- Проверка видеокарты ---------------------------------------------------
// Прогоняет настоящие GPU-пути (MPR, MIP, VR, фьюжн) на живой машине и пишет
// отчёт: ASCII-превью картинки, статистика пикселей и время кадра. Окно
// создаётся, но на экран не выводится, поэтому тест можно запускать удалённо.

struct FloatImage {
  int width = 0;
  int height = 0;
  std::vector<float> values;
};

// Чтение текстуры R32_FLOAT в память: так проверяется именно то, что посчитала
// видеокарта, а не то, что успело попасть на экран.
#ifndef _WIN32
bool readFloatTexture(GLuint texture, FloatImage& image) {
  return glrender::read(texture, image.width, image.height, GL_RED, GL_FLOAT,
                        image.values, g_state.error);
}

bool readFloat4Texture(GLuint texture, FloatImage& image) {
  std::vector<float> rgba;
  if (!glrender::read(texture, image.width, image.height, GL_RGBA, GL_FLOAT,
                      rgba, g_state.error)) return false;
  image.values.resize(rgba.size() / 4);
  for (std::size_t i = 0; i < image.values.size(); ++i)
    image.values[i] = std::max({rgba[i*4], rgba[i*4+1], rgba[i*4+2]});
  return true;
}
#else
bool readFloatTexture(ID3D11Texture2D* texture, FloatImage& image) {
  if (!texture || !g_state.device || !g_state.context) return false;
  D3D11_TEXTURE2D_DESC desc{};
  texture->GetDesc(&desc);
  D3D11_TEXTURE2D_DESC staging = desc;
  staging.Usage = D3D11_USAGE_STAGING;
  staging.BindFlags = 0;
  staging.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
  staging.MiscFlags = 0;
  ID3D11Texture2D* copy = nullptr;
  if (FAILED(g_state.device->CreateTexture2D(&staging, nullptr, &copy))) return false;
  g_state.context->CopyResource(copy, texture);
  D3D11_MAPPED_SUBRESOURCE mapped{};
  if (FAILED(g_state.context->Map(copy, 0, D3D11_MAP_READ, 0, &mapped))) {
    copy->Release();
    return false;
  }
  image.width = static_cast<int>(desc.Width);
  image.height = static_cast<int>(desc.Height);
  image.values.assign(static_cast<std::size_t>(image.width) * image.height, 0.0f);
  for (int y = 0; y < image.height; ++y) {
    const auto* row = reinterpret_cast<const float*>(
        static_cast<const std::uint8_t*>(mapped.pData) + static_cast<std::size_t>(y) * mapped.RowPitch);
    std::copy(row, row + image.width, image.values.begin() + static_cast<std::size_t>(y) * image.width);
  }
  g_state.context->Unmap(copy, 0);
  copy->Release();
  return true;
}

// RGBA32F — в такой формат пишет трассировка луча (MIP и VR).
bool readFloat4Texture(ID3D11Texture2D* texture, FloatImage& image) {
  if (!texture || !g_state.device || !g_state.context) return false;
  D3D11_TEXTURE2D_DESC desc{};
  texture->GetDesc(&desc);
  D3D11_TEXTURE2D_DESC staging = desc;
  staging.Usage = D3D11_USAGE_STAGING;
  staging.BindFlags = 0;
  staging.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
  staging.MiscFlags = 0;
  ID3D11Texture2D* copy = nullptr;
  if (FAILED(g_state.device->CreateTexture2D(&staging, nullptr, &copy))) return false;
  g_state.context->CopyResource(copy, texture);
  D3D11_MAPPED_SUBRESOURCE mapped{};
  if (FAILED(g_state.context->Map(copy, 0, D3D11_MAP_READ, 0, &mapped))) {
    copy->Release();
    return false;
  }
  image.width = static_cast<int>(desc.Width);
  image.height = static_cast<int>(desc.Height);
  image.values.assign(static_cast<std::size_t>(image.width) * image.height, 0.0f);
  for (int y = 0; y < image.height; ++y) {
    const auto* row = reinterpret_cast<const float*>(
        static_cast<const std::uint8_t*>(mapped.pData) + static_cast<std::size_t>(y) * mapped.RowPitch);
    for (int x = 0; x < image.width; ++x) {
      const float* pixel = row + static_cast<std::size_t>(x) * 4;
      image.values[static_cast<std::size_t>(y) * image.width + x] =
          std::max(pixel[0], std::max(pixel[1], pixel[2]));
    }
  }
  g_state.context->Unmap(copy, 0);
  copy->Release();
  return true;
}

#endif
struct ByteImage {
  int width = 0;
  int height = 0;
  std::vector<std::uint8_t> pixels;   // RGBA
};

bool renderFrameToImage(HWND window, int width, int height, ByteImage& image);

bool saveProtocol(const std::wstring& folder, std::wstring& savedPath, std::string& error) {
  SYSTEMTIME now{};
  GetLocalTime(&now);
  wchar_t stamp[64];
  swprintf(stamp, 64, L"%04d%02d%02d-%02d%02d%02d", now.wYear, now.wMonth, now.wDay,
           now.wHour, now.wMinute, now.wSecond);
  const std::wstring base = folder + L"/protocol-" + stamp;
  CreateDirectoryW(folder.c_str(), nullptr);

  // Текст: серия, окно/уровень, режим SUV и все измерения активного кадра.
  std::wstring text;
  text += L"Aegleum — протокол измерений\r\n";
  swprintf(stamp, 64, L"%04d-%02d-%02d %02d:%02d:%02d", now.wYear, now.wMonth, now.wDay,
           now.wHour, now.wMinute, now.wSecond);
  text += std::wstring(L"Время: ") + stamp + L"\r\n";
  text += L"Серия: " + widen(g_state.series.description) + L"\r\n";
  if (g_state.fusionLoaded) {
    const pet::SuvCalibration& shown = displaySuv();
    text += L"ПЭТ: " + widen(pet::suvNormalizationName(shown.normalization));
    if (shown.available) {
      const double mass = shown.normalizedMassKg > 0.0 ? shown.normalizedMassKg
                                                       : g_state.fusionSeries.pet.weightKg;
      text += L" (масса " + std::to_wstring(static_cast<int>(std::lround(mass))) + L" кг";
      if (shown.normalization == pet::SuvNormalization::LeanBodyMass) text += L" LBM";
      text += L", доза " +
              std::to_wstring(
                  static_cast<int>(std::lround(g_state.fusionSeries.pet.totalDoseBq / 1e6))) +
              L" МБк";
      if (shown.decayCorrected) {
        text += L", Δt " +
                std::to_wstring(static_cast<int>(std::lround(shown.elapsedSeconds / 60.0))) +
                L" мин";
      }
      text += L")";
    } else if (!shown.note.empty()) {
      text += L" — " + widen(shown.note);
    }
    text += L"\r\n";
  }
  swprintf(stamp, 64, L"Окно: W %d / L %d, срез %d из %d\r\n",
           static_cast<int>(g_state.windowWidth), static_cast<int>(g_state.windowLevel),
           g_state.sliceIndex + 1, g_state.sliceCount);
  text += stamp;
  text += L"\r\n";
  if (g_annotations.empty()) {
    text += L"Измерений нет.\r\n";
  } else {
    text += L"Измерения:\r\n";
    int index = 1;
    for (const Annotation& a : g_annotations) {
      text += std::to_wstring(index++) + L". " +
              std::wstring(toolName(static_cast<MeasureTool>(a.tool)));
      if (a.rect && a.tool != kToolRuler) text += L" (прямоугольник)";
      text += L" — " + a.text + L"\r\n";
    }
  }

  // Гистограмма: из чего сложилось среднее. Диапазон печатаем теми же
  // единицами, что и подпись измерения (для ПЭТ — SUV).
  for (const Annotation& a : g_annotations) {
    if (!a.histogram.valid()) continue;
    const pet::ValueHistogram& hist = a.histogram;
    const bool petUnits = a.histogramTitle.find(L"ПЭТ") != std::wstring::npos;
    const int digits = petUnits ? 2 : 0;
    const double step = hist.bins > 0 ? (hist.high - hist.low) / hist.bins : 0.0;
    std::uint64_t total = 0;
    for (std::uint32_t count : hist.counts) total += count;
    // ASCII-маркер нужен и автопроверке: MSVC без /utf-8 компилирует
    // кириллический литерал в ANSI, а файл протокола всегда UTF-8.
    text += L"\r\nГистограмма (HISTOGRAM: " + a.histogramTitle + L"): " +
            std::to_wstring(hist.bins) + L" корзины, от " + fmtNumber(hist.low, digits) +
            L" до " + fmtNumber(hist.high, digits) + L", n " + std::to_wstring(total) + L"\r\n";
    for (int i = 0; i < hist.bins; ++i) {
      const double binLow = hist.low + step * i;
      const double binHigh = hist.low + step * (i + 1);
      text += L"  " + fmtNumber(binLow, digits) + L"–" + fmtNumber(binHigh, digits) + L": " +
              std::to_wstring(hist.counts[static_cast<std::size_t>(i)]) + L"\r\n";
    }
  }

  // Инструменты и карта результата: протокол должен фиксировать, с какими
  // параметрами считали и что именно легло наложением. ASCII-маркеры нужны
  // автопроверке: MSVC компилирует кириллицу в ANSI, а файл всегда UTF-8.
  text += L"\r\nИнструменты (TOOL):\r\n";
  const pet::ToolManifest* tool = tools_detail::selectedTool();
  if (tool != nullptr) {
    text += L"  " + widen(tool->id) + L".";
    for (const pet::ToolParam& param : tool->params) {
      text += L" " + widen(param.id) + L"=" + widen(param.display()) + L";";
    }
    text += L"\r\n";
  }
  const std::vector<std::wstring> toolLines = toolsResults();
  if (toolLines.empty()) {
    text += L"  результатов нет\r\n";
  } else {
    for (const std::wstring& line : toolLines) text += L"  " + line + L"\r\n";
  }
  if (g_mapOverlay.loaded) {
    wchar_t mapLine[512];
    swprintf(mapLine, 512,
             L"Карта (MAP): %ls, файл %ls, порог %.2f, верх %.2f, вокселей %zu, %.2f см3, "
             L"показана %ls\r\n",
             widen(g_mapOverlay.label).c_str(), widen(g_mapOverlay.path).c_str(),
             g_mapOverlay.threshold,
             g_mapOverlay.upper > 0.0 ? g_mapOverlay.upper
                                      : static_cast<double>(g_mapOverlay.volume.maxValue),
             g_mapOverlay.above, g_mapOverlay.aboveCm3,
             g_mapOverlay.visible ? L"да" : L"нет");
    text += mapLine;
  }

  const std::wstring textPath = base + L".txt";
  std::FILE* file = _wfopen(textPath.c_str(), L"wb");
  if (file == nullptr) {
    error = "не удалось создать файл протокола";
    return false;
  }
  // UTF-8 с BOM: так файл открывается в Блокноте и в Excel без кракозябр.
  std::fputs("\xEF\xBB\xBF", file);
  const std::string utf8 = narrow(text);
  std::fwrite(utf8.data(), 1, utf8.size(), file);
  std::fclose(file);
  savedPath = textPath;

  // Снимок кадра рядом: протокол без картинки нечем проверить.
  RECT client{};
  GetClientRect(g_state.window, &client);
  ByteImage image;
  if (renderFrameToImage(g_state.window, static_cast<int>(client.right - client.left),
                         static_cast<int>(client.bottom - client.top), image)) {
    std::wstring pngPath = base + L".png";
    const std::string png = narrow(pngPath);
    if (pet::writePngRgba(png, image.width, image.height, image.pixels.data())) {
      savedPath += L"\r\n" + pngPath;
    }
  }
  return true;
}

#ifndef _WIN32
bool readRgbaTexture(GLuint texture, ByteImage& image) {
  return glrender::read(texture, image.width, image.height, GL_RGBA, GL_UNSIGNED_BYTE,
                        image.pixels, g_state.error);
}
#else
bool readRgbaTexture(ID3D11Texture2D* texture, ByteImage& image) {
  if (!texture || !g_state.device || !g_state.context) return false;
  D3D11_TEXTURE2D_DESC desc{};
  texture->GetDesc(&desc);
  D3D11_TEXTURE2D_DESC staging = desc;
  staging.Usage = D3D11_USAGE_STAGING;
  staging.BindFlags = 0;
  staging.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
  staging.MiscFlags = 0;
  ID3D11Texture2D* copy = nullptr;
  if (FAILED(g_state.device->CreateTexture2D(&staging, nullptr, &copy))) return false;
  g_state.context->CopyResource(copy, texture);
  D3D11_MAPPED_SUBRESOURCE mapped{};
  if (FAILED(g_state.context->Map(copy, 0, D3D11_MAP_READ, 0, &mapped))) {
    copy->Release();
    return false;
  }
  image.width = static_cast<int>(desc.Width);
  image.height = static_cast<int>(desc.Height);
  image.pixels.assign(static_cast<std::size_t>(image.width) * image.height * 4, 0);
  for (int y = 0; y < image.height; ++y) {
    const auto* row = static_cast<const std::uint8_t*>(mapped.pData) +
                      static_cast<std::size_t>(y) * mapped.RowPitch;
    std::copy(row, row + static_cast<std::size_t>(image.width) * 4,
              image.pixels.begin() + static_cast<std::size_t>(y) * image.width * 4);
  }
  g_state.context->Unmap(copy, 0);
  copy->Release();
  return true;
}

#endif
// Перцентили по картинке: ими задаётся диапазон для ASCII-превью, чтобы
// пара выбросов не делала изображение белым или чёрным.
void imageRange(const FloatImage& image, float& low, float& high) {
  std::vector<float> sorted = image.values;
  if (sorted.empty()) {
    low = 0.0f;
    high = 1.0f;
    return;
  }
  std::sort(sorted.begin(), sorted.end());
  low = sorted[sorted.size() * 2 / 100];
  high = sorted[sorted.size() * 98 / 100];
  if (!(high > low)) high = low + 1.0f;
}

void byteRange(const ByteImage& image, float& low, float& high) {
  std::vector<float> sorted;
  sorted.reserve(image.pixels.size() / 4);
  for (std::size_t i = 0; i + 3 < image.pixels.size(); i += 4) {
    sorted.push_back(0.299f * image.pixels[i] + 0.587f * image.pixels[i + 1] +
                     0.114f * image.pixels[i + 2]);
  }
  if (sorted.empty()) {
    low = 0.0f;
    high = 1.0f;
    return;
  }
  std::sort(sorted.begin(), sorted.end());
  low = sorted[sorted.size() * 2 / 100];
  high = sorted[sorted.size() * 98 / 100];
  if (!(high > low)) high = low + 1.0f;
}

// ASCII-превью: по нему видно форму среза, не пересылая файлы. 56 колонок
// хватает, чтобы узнать голову и плоскости реконструкции.
std::string asciiPreview(const FloatImage& image, float low, float high, int columns = 56) {
  if (image.width <= 0 || image.height <= 0) return "<нет картинки>\n";
  const char* ramp = " .:-=+*#%@";
  const int rampSize = 10;
  const int rows = std::max(1, static_cast<int>(std::lround(
      static_cast<double>(columns) * image.height / image.width * 0.5)));
  std::string out;
  out.reserve(static_cast<std::size_t>(rows) * (columns + 1));
  for (int row = 0; row < rows; ++row) {
    const int y0 = row * image.height / rows;
    const int y1 = std::max(y0 + 1, (row + 1) * image.height / rows);
    for (int column = 0; column < columns; ++column) {
      const int x0 = column * image.width / columns;
      const int x1 = std::max(x0 + 1, (column + 1) * image.width / columns);
      double sum = 0.0;
      int count = 0;
      for (int y = y0; y < y1; ++y) {
        for (int x = x0; x < x1; ++x) {
          sum += image.values[static_cast<std::size_t>(y) * image.width + x];
          ++count;
        }
      }
      const double value = count > 0 ? sum / count : 0.0;
      double normalised = (value - low) / (high - low);
      normalised = std::clamp(normalised, 0.0, 1.0);
      out.push_back(ramp[std::min(rampSize - 1, static_cast<int>(normalised * rampSize))]);
    }
    out.push_back('\n');
  }
  return out;
}

std::string asciiPreview(const ByteImage& image, float low, float high, int columns = 56) {
  FloatImage grey;
  grey.width = image.width;
  grey.height = image.height;
  grey.values.resize(static_cast<std::size_t>(image.width) * image.height);
  for (std::size_t i = 0, p = 0; p + 3 < image.pixels.size(); i += 1, p += 4) {
    grey.values[i] = 0.299f * image.pixels[p] + 0.587f * image.pixels[p + 1] +
                     0.114f * image.pixels[p + 2];
  }
  return asciiPreview(grey, low, high, columns);
}

struct FloatStats {
  double minimum = 0.0;
  double maximum = 0.0;
  double mean = 0.0;
  double deviation = 0.0;
};

FloatStats floatStats(const FloatImage& image) {
  FloatStats stats;
  if (image.values.empty()) return stats;
  stats.minimum = image.values.front();
  stats.maximum = image.values.front();
  double sum = 0.0;
  for (float value : image.values) {
    stats.minimum = std::min(stats.minimum, static_cast<double>(value));
    stats.maximum = std::max(stats.maximum, static_cast<double>(value));
    sum += value;
  }
  stats.mean = sum / image.values.size();
  double squares = 0.0;
  for (float value : image.values) {
    const double delta = value - stats.mean;
    squares += delta * delta;
  }
  stats.deviation = std::sqrt(squares / image.values.size());
  return stats;
}

// BMP 24 бита: его открывает любой просмотрщик Windows, в отличие от PPM.
bool writeBmp(const std::wstring& path, int width, int height,
              const std::vector<std::uint8_t>& rgba) {
  if (width <= 0 || height <= 0) return false;
  const int rowSize = (width * 3 + 3) & ~3;
  const std::uint32_t dataSize = static_cast<std::uint32_t>(rowSize) * height;
  std::vector<std::uint8_t> file(54 + dataSize, 0);
  file[0] = 'B';
  file[1] = 'M';
  const std::uint32_t totalSize = 54 + dataSize;
  std::memcpy(&file[2], &totalSize, 4);
  const std::uint32_t offset = 54;
  std::memcpy(&file[10], &offset, 4);
  const std::uint32_t headerSize = 40;
  std::memcpy(&file[14], &headerSize, 4);
  std::memcpy(&file[18], &width, 4);
  std::memcpy(&file[22], &height, 4);
  const std::uint16_t planes = 1;
  std::memcpy(&file[26], &planes, 2);
  const std::uint16_t bits = 24;
  std::memcpy(&file[28], &bits, 2);
  std::memcpy(&file[34], &dataSize, 4);
  for (int y = 0; y < height; ++y) {
    const int sourceRow = height - 1 - y;
    for (int x = 0; x < width; ++x) {
      const std::size_t source = (static_cast<std::size_t>(sourceRow) * width + x) * 4;
      const std::size_t target = 54 + static_cast<std::size_t>(y) * rowSize + x * 3;
      file[target] = rgba[source + 2];
      file[target + 1] = rgba[source + 1];
      file[target + 2] = rgba[source];
    }
  }
  std::ofstream stream(nativePath(path), std::ios::binary);
  if (!stream) return false;
  stream.write(reinterpret_cast<const char*>(file.data()), static_cast<std::streamsize>(file.size()));
  return static_cast<bool>(stream);
}

// Время кадра вместе с ожиданием видеокарты: считаем не отправку команд, а
// готовый кадр, иначе замер врёт в разы.
#ifdef _WIN32
double timeDispatch(ID3D11Query* query, const std::function<void()>& draw, int runs) {
  if (runs < 1) runs = 1;
  LARGE_INTEGER frequency{};
  LARGE_INTEGER start{};
  LARGE_INTEGER finish{};
  QueryPerformanceFrequency(&frequency);
  QueryPerformanceCounter(&start);
  for (int i = 0; i < runs; ++i) {
    draw();
    g_state.context->End(query);
  }
  while (g_state.context->GetData(query, nullptr, 0, 0) == S_FALSE) {
  }
  QueryPerformanceCounter(&finish);
  const double seconds = static_cast<double>(finish.QuadPart - start.QuadPart) /
                         static_cast<double>(frequency.QuadPart);
  return seconds * 1000.0 / runs;
}
#else
double timeDispatch(std::nullptr_t, const std::function<void()>& draw, int runs) {
  glFinish();
  const auto start = g_get_monotonic_time();
  for (int i = 0; i < runs; ++i) draw();
  glFinish();
  return (g_get_monotonic_time() - start) / (1000.0 * runs);
}
#endif

// Снимок кадра в BMP: открывает серию, ставит режим и сохраняет то, что
// оказалось в back buffer, вместе с панелью. Нужен для проверки интерфейса на
// машине, где нет утилит для скриншотов.
// Рисует кадр (срез и панель) в отдельную текстуру и читает её обратно.
// Через back buffer снимать нельзя: после Present его содержимое теряется,
// и на снимке пропадает панель.
bool renderFrameToImage(HWND window, int width, int height, ByteImage& image) {
#ifdef _WIN32
  if (!g_state.device || !g_state.context || width <= 0 || height <= 0) return false;
  D3D11_TEXTURE2D_DESC desc{};
  desc.Width = static_cast<UINT>(width);
  desc.Height = static_cast<UINT>(height);
  desc.MipLevels = 1;
  desc.ArraySize = 1;
  desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
  desc.SampleDesc.Count = 1;
  desc.Usage = D3D11_USAGE_DEFAULT;
  desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
  ID3D11Texture2D* target = nullptr;
  if (FAILED(g_state.device->CreateTexture2D(&desc, nullptr, &target))) return false;
  ID3D11RenderTargetView* view = nullptr;
  if (FAILED(g_state.device->CreateRenderTargetView(target, nullptr, &view))) {
    target->Release();
    return false;
  }
  ID3D11RenderTargetView* saved = g_state.renderTarget;
  g_state.renderTarget = view;
  g_state.context->OMSetRenderTargets(1, &view, nullptr);
  const float clear[4] = {0.0f, 0.0f, 0.0f, 1.0f};
  g_state.context->ClearRenderTargetView(view, clear);
#else
  if (!linuxMakeCurrent(window)) return false;
  glrender::Target saved;
  if (!saved.begin(width, height, g_state.error)) return false;
  std::swap(g_state.renderTarget, saved);
  glClearColor(0, 0, 0, 1);
  glClear(GL_COLOR_BUFFER_BIT);
#endif
  RECT client{};
  GetClientRect(window, &client);
  const int clientWidth = static_cast<int>(client.right - client.left);
  const int clientHeight = static_cast<int>(client.bottom - client.top);
  for (int i = 0; i < g_layout; ++i) {
    loadPane(i);
    renderOne(window, paneRect(i, clientWidth, clientHeight), i);
    storePane(i);
  }
  restorePaneView(g_activePane);
  activatePaneSeries(g_activePane);
  drawPanel(window);
  drawOverlay(window);
#ifdef _WIN32
  g_state.renderTarget = saved;
  g_state.context->OMSetRenderTargets(1, &saved, nullptr);
  view->Release();
  const bool read = readRgbaTexture(target, image);
  target->Release();
  return read;
#else
  std::swap(g_state.renderTarget, saved);
  const bool read = readRgbaTexture(saved.texture, image);
  saved.release();
  glBindFramebuffer(GL_FRAMEBUFFER, g_state.renderTarget.fbo);
  if (!read) return false;
  // Only render targets are bottom-up. Raw slice/compute textures are top-down.
  const auto stride = image.width * 4;
  for (int y = 0; y < image.height / 2; ++y) {
    auto row = image.pixels.begin() + y * stride;
    std::swap_ranges(row, row + stride, image.pixels.begin() + (image.height - 1 - y) * stride);
  }
  return true;
#endif
}

bool captureWindowToBmp(HWND window, const std::wstring& outputPath);
std::vector<std::wstring> g_shotAppendPaths;  // --shot ... --append <папка|файл>

int runShot(const std::wstring& seriesPath, const std::wstring& outputPath, int viewMode,
            const std::wstring& petPath, const std::wstring& mapPath,
            const std::wstring& toolName, const std::wstring& curvePath,
            bool showTools, bool liveWindow, const std::wstring& petPath2 = L"") {
  g_state.quiet = true;
  WNDCLASSEXW windowClass{};
  windowClass.cbSize = sizeof(windowClass);
  windowClass.style = CS_HREDRAW | CS_VREDRAW;
  windowClass.lpfnWndProc = windowProc;
  windowClass.hInstance = GetModuleHandleW(nullptr);
  windowClass.hCursor = LoadCursorW(nullptr, IDC_ARROW);
  windowClass.lpszClassName = liveWindow ? L"PetViewerLiveShotWindow" : L"PetViewerShotWindow";
  if (!RegisterClassExW(&windowClass)) return 1;

  RECT desired{0, 0, 1280, 800};
  AdjustWindowRect(&desired, WS_OVERLAPPEDWINDOW, FALSE);
  HWND window = CreateWindowExW(0, windowClass.lpszClassName, L"Aegleum",
                                WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT,
                                desired.right - desired.left, desired.bottom - desired.top,
                                nullptr, nullptr, windowClass.hInstance, nullptr);
  if (!window) return 1;
  g_state.window = window;
  if (!createDevice(window)) return 1;
  if (liveWindow) {
    ShowWindow(window, SW_SHOWMAXIMIZED);
    UpdateWindow(window);
  }

  bool opened = false;
  if (!seriesPath.empty()) {
    opened = openLocalStudyPath(seriesPath, true);
  }
  if (!opened) return 1;
  // Quiet open skips refreshSeriesList — without it --append/coreg see an empty
  // panel and treat the fuse PT as "moving". Fill the panel from the opened path.
  refreshSeriesList(seriesPath, true);
  for (const std::wstring& extra : g_shotAppendPaths) appendSeriesFromRoot(extra);
  g_state.sliceIndex = g_state.sliceCount > 0 ? g_state.sliceCount / 2 : 0;
  for (int i = 0; i < kMaxPanes; ++i) {
    g_panes[i].sliceIndex = g_state.sliceIndex;
    g_paneDirty[i] = true;
  }
  g_state.sliceDirty = true;

  if (!petPath.empty()) {
    std::string fusionError;
    if (loadFusionSeries(petPath, fusionError)) {
      g_state.fusionVisible = true;
      if (seriesPanelIndex(g_state.fusionSeries.seriesInstanceUid) < 0) {
        pet::SeriesRecord rec;
        rec.uid = g_state.fusionSeries.seriesInstanceUid;
        rec.modality = pathLooksLikeNiftiW(petPath) ? "NIfTI" : g_state.fusionSeries.modality;
        rec.description = g_state.fusionSeries.description.empty()
                              ? narrow(widePath(nativePath(petPath).filename()))
                              : g_state.fusionSeries.description;
        rec.firstPath = narrow(petPath);
        rec.previewPath = rec.firstPath;
        rec.files = {rec.firstPath};
        rec.sliceCount = static_cast<int>(g_state.fusionSeries.slices.size());
        g_seriesPanel.records.push_back(std::move(rec));
        g_seriesPanel.thumbs.emplace_back();
      }
      g_seriesPanel.fusion = seriesPanelIndex(g_state.fusionSeries.seriesInstanceUid);
    }
  }

  if (!mapPath.empty()) {
    std::string mapError;
    mapLoad(narrow(mapPath), narrow(widePath(nativePath(mapPath).filename())), mapError);
  }

  bool toolsWanted = showTools;
  if (!curvePath.empty()) {
    std::string text;
    g_toolsCurve.clear();
    g_toolsCurveLabel = L"TAC";
    if (tools_detail::readTextFile(curvePath, text)) {
      std::size_t pos = 0;
      while (pos < text.size() && g_toolsCurve.size() < 2048) {
        const std::size_t nl = text.find('\n', pos);
        std::string row = text.substr(pos, (nl == std::string::npos ? text.size() : nl) - pos);
        if (!row.empty() && row[0] != '#') {
          for (char& c : row) if (c == ';') c = ',';
          const std::size_t comma = row.find(',');
          if (comma != std::string::npos) {
            try {
              g_toolsCurve.emplace_back(std::stod(row.substr(0, comma)),
                                        std::stod(row.substr(comma + 1)));
            } catch (...) {}
          }
        }
        if (nl == std::string::npos) break;
        pos = nl + 1;
      }
    }
    toolsWanted = true;
  }
  if (toolsWanted && !g_toolsPanel.visible) toggleToolsPanel();

  // Нужен хотя бы один кадр: finishAnnotation считает paneScale/screenToImage.
  render(window);

  if (!toolName.empty()) {
    Annotation a;
    a.pane = 0;
    a.sliceMode = 0;
    a.sliceIndex = g_state.sliceIndex;
    // x/y в Annotation — экранные координаты относительно панели (см. drawOne),
    // не пиксели среза: иначе линейка/ROI уезжают за кадр.
    RECT client{};
    GetClientRect(window, &client);
    const RECT area = paneRect(0, client.right - client.left, client.bottom - client.top);
    const double pw = std::max(1.0, static_cast<double>(area.right - area.left));
    const double ph = std::max(1.0, static_cast<double>(area.bottom - area.top));
    if (toolName == L"ruler" || toolName == L"L") {
      a.tool = kToolRuler;
      a.x0 = pw * 0.30; a.y0 = ph * 0.45;
      a.x1 = pw * 0.70; a.y1 = ph * 0.55;
    } else if (toolName == L"roi" || toolName == L"E" || toolName == L"ellipse") {
      a.tool = kToolRoi;
      a.x0 = pw * 0.35; a.y0 = ph * 0.35;
      a.x1 = pw * 0.65; a.y1 = ph * 0.65;
    } else if (toolName == L"voi" || toolName == L"S") {
      a.tool = kToolVoi;
      a.hasVolume = true;
      a.x0 = pw * 0.38; a.y0 = ph * 0.38;
      a.x1 = pw * 0.62; a.y1 = ph * 0.62;
    } else if (toolName == L"threshold" || toolName == L"V") {
      setMeasurementTool(kToolThresholdVoi);
      a.tool = kToolThresholdVoi;
      a.hasVolume = true;
      a.x0 = pw * 0.30; a.y0 = ph * 0.30;
      a.x1 = pw * 0.70; a.y1 = ph * 0.70;
    }
    if (a.tool != kToolNone) {
      finishAnnotation(a);
      g_annotations.push_back(a);
      g_selectedAnnotation = static_cast<int>(g_annotations.size()) - 1;
      g_annotations.back().selected = true;
    }
  }

  // T-14 shot: sane W/L for synthetic / NIfTI volumes before MPR/3D.
  if (g_state.windowWidth > 10000.0f || g_state.windowWidth < 1.0f) {
    if (g_state.series.modality == "CT") {
      g_state.windowWidth = 400.0f;
      g_state.windowLevel = 40.0f;
    } else if (g_state.series.modality == "PT") {
      g_state.windowWidth = 600.0f;
      g_state.windowLevel = 300.0f;
    } else {
      applyAutoWindow();
    }
  }
  if (!petPath.empty() && g_state.map == pet::ColourMap::Gray) {
    g_state.map = pet::ColourMap::HotIron;
  }
  if (viewMode >= 1 && viewMode <= 3 && g_state.map == pet::ColourMap::Gray) {
    const std::string mod = g_state.series.modality;
    std::string desc = g_state.series.description;
    for (char& c : desc) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (mod == "PT" || desc.find("pet") != std::string::npos ||
        narrow(seriesPath).find("pet") != std::string::npos) {
      g_state.map = pet::ColourMap::HotIron;
    }
  }

  if (viewMode >= 1 && viewMode <= 5) {
    performAction(viewMode == 1   ? kActionAxial
                  : viewMode == 2 ? kActionCoronal
                  : viewMode == 3 ? kActionSagittal
                  : viewMode == 4 ? kActionMip
                                  : kActionVr);
  } else if (viewMode == 12 || viewMode == 13) {
    // 12: 3D PET inverted MIP; 13: 3D VR (bones/skin by modality)
    openVol3dWorkspace();
    if (viewMode == 12) {
      g_vol3d.mode = 2;
      vol3dApplyPetInvertWindow(0);
      g_vol3d.status = L"shot: PET inverted MIP";
    } else {
      g_vol3d.mode = 1;
      if (g_state.series.modality == "CT") {
        g_vol3d.vrPreset = 0;
        g_state.windowLevel = 300.0f;
        g_state.windowWidth = 1500.0f;
      } else {
        g_vol3d.vrPreset = 2;
        applyVolumeWindow();
      }
      g_vol3d.status = L"shot: 3D VR";
    }
    vol3dSyncProjectionState();
    // t78u: if --tool ruler/roi passed with --view 12/13, render 3D first then create 3D measurement.
    if (!toolName.empty()) {
      g_annotations.clear();
      render(window);
      RECT client{};
      GetClientRect(window, &client);
      const RECT area = paneRect(0, client.right - client.left, client.bottom - client.top);
      const double pw = std::max(1.0, static_cast<double>(area.right - area.left));
      const double ph = std::max(1.0, static_cast<double>(area.bottom - area.top));
      Annotation a;
      a.pane = 0;
      a.tool = (toolName == L"roi" || toolName == L"E") ? kToolRoi : kToolRuler;
      a.x0 = pw * 0.42; a.y0 = ph * 0.35;
      a.x1 = pw * 0.58; a.y1 = ph * 0.55;
      finishAnnotation(a);
      g_annotations.push_back(a);
      g_selectedAnnotation = static_cast<int>(g_annotations.size()) - 1;
      g_annotations.back().selected = true;
    }
  } else if (viewMode == 14) {
    // Separate «3D MPR · PET fusion» window (mpr_window.hpp) with colour overlay.
    if (!petPath.empty()) {
      g_state.fusionVisible = true;
      if (g_state.map == pet::ColourMap::Gray) g_state.map = pet::ColourMap::HotIron;
    }
    setFusionVisible(g_state.fusionLoaded);
    g_state.map = pet::ColourMap::HotIron;
    mpr3d::open(window);
    for (int i = 0; i < 20; ++i) {
      MSG msg{};
      while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
      }
      Sleep(16);
    }
    std::vector<std::uint8_t> planes;
    int pw = 0, ph = 0;
    std::string info;
    if (mpr3d::exportPlanesRgb(planes, pw, ph, info)) {
      std::vector<std::uint8_t> rgba(static_cast<std::size_t>(pw) * static_cast<std::size_t>(ph) * 4);
      for (int i = 0; i < pw * ph; ++i) {
        rgba[static_cast<std::size_t>(i) * 4 + 0] = planes[static_cast<std::size_t>(i) * 3 + 0];
        rgba[static_cast<std::size_t>(i) * 4 + 1] = planes[static_cast<std::size_t>(i) * 3 + 1];
        rgba[static_cast<std::size_t>(i) * 4 + 2] = planes[static_cast<std::size_t>(i) * 3 + 2];
        rgba[static_cast<std::size_t>(i) * 4 + 3] = 255;
      }
      writeBmp(outputPath, pw, ph, rgba);
      std::ofstream meta(nativePath(outputPath + L".txt"), std::ios::binary);
      meta << "view=14 mpr3d_fusion\n" << info << "\n"
           << "fusionVisible=" << (g_state.fusionVisible ? 1 : 0) << "\n"
           << "map=" << static_cast<int>(g_state.map) << "\n";
      DestroyWindow(window);
      return 0;
    }
    std::ofstream(nativePath(outputPath + L".txt"), std::ios::binary)
        << "view=14 FAILED " << info << "\n";
  } else if (viewMode == 6) {
    g_layout = 4;
    g_layoutRows = 2;
    g_layoutCols = 2;
    // Сначала GPU-объём из memoryVolume (NIfTI), иначе MPR-панели чёрные.
    if (!ensureVolume()) {
      std::ofstream(nativePath(outputPath + L".txt"), std::ios::binary)
          << "ensureVolume failed: " << g_state.error << "\n";
    }
    g_state.viewMode = 1;
    g_panes[0].viewMode = 1;
    g_panes[1].viewMode = 2;
    g_panes[2].viewMode = 3;
    g_panes[3].viewMode = 0;
    for (int i = 0; i < 4; ++i) {
      // g_layout = 4 не проходит через setLayout, но панели всё равно должны
      // показывать уже открытую серию, а не пустое окно (layer 2).
      g_panes[i].layer = -1;
      g_panes[i].sliceIndex = g_state.sliceCount / 2;
      if (g_panes[i].viewMode >= 1 && g_panes[i].viewMode <= 3) {
        const int savedMode = g_state.viewMode;
        g_state.viewMode = g_panes[i].viewMode;
        g_panes[i].mprIndex = densestMprIndex();
        g_state.viewMode = savedMode;
      } else {
        g_panes[i].mprIndex = g_state.sliceCount / 2;
      }
      g_paneDirty[i] = true;
    }
    g_allPanesDirty = true;
    g_state.sliceDirty = true;
  } else if (viewMode == 7 || viewMode == 8 || viewMode == 9) {
    // 7: панель открыта (скрин setup).
    // 8: workflow «Сравнение (2 окна)» → 1×2 linked T1+PET.
    // 9: workflow «Вычитание (А−Б)» → 1×3 Новое|Старое|Разница.
    if (!g_seriesPanel.root.empty()) refreshSeriesList(widen(g_seriesPanel.root));
    g_coreg.uiMode = (viewMode == 9) ? 1 : 0;
    g_coreg.withPetFusion = true;
    // t69u: snapshot View BEFORE module actions.
    ensureWorkspaceInit();
    const std::wstring viewFpBefore = liveViewIsolationFingerprint();
    const int viewLayoutBefore = g_layout;
    const int viewActiveBefore = g_activePane;
    openCoregPanel();

    {
      ++g_frameEpoch;
      g_state.sliceDirty = true;
      g_allPanesDirty = true;
      render(window);
      const std::wstring panelPath =
          widePath(nativePath(outputPath).replace_extension()) + L"-panel.bmp";
      RECT client{};
      GetClientRect(window, &client);
      ByteImage image;
      if (renderFrameToImage(window, static_cast<int>(client.right - client.left),
                             static_cast<int>(client.bottom - client.top), image)) {
        writeBmp(panelPath, image.width, image.height, image.pixels);
      }
      std::ofstream(nativePath(panelPath + L".txt"), std::ios::binary)
          << "coreg_phase=panel\n"
          << "uiMode=" << g_coreg.uiMode << "\n"
          << "fixed=" << g_coreg.fixedRecord << " moving=" << g_coreg.movingRecord << "\n"
          << "withPet=" << (g_coreg.withPetFusion ? 1 : 0) << "\n";
    }

    if (viewMode == 7) {
      // Только панель + t69u round-trip изоляции без Compare.
      {
        switchWorkspaceTab(0);
        const std::wstring viewFpAfter = liveViewIsolationFingerprint();
        const bool isoOk = (viewFpBefore == viewFpAfter);
        std::ofstream(nativePath(
                          widePath(nativePath(outputPath).replace_extension()) +
                          L"-view-isolation.txt"),
                      std::ios::binary)
            << "view_isolation=" << (isoOk ? "ok" : "FAILED") << "\n"
            << "mode=panel_roundtrip" << "\n"
            << "layout_before=" << viewLayoutBefore << " layout_after=" << g_layout << "\n"
            << "active_before=" << viewActiveBefore << " active_after=" << g_activePane << "\n"
            << "tabs=" << g_tabs.size() << " activeTab=" << g_activeTab << "\n"
            << "sidebar=" << (g_seriesPanel.visible ? 1 : 0) << "\n"
            << "fp_before_len=" << viewFpBefore.size() << " fp_after_len=" << viewFpAfter.size()
            << "\n";
        // mutate module live then verify view snapshot still intact when we return again
        switchWorkspaceTab(findWorkspaceTab(L"coreg"));
        g_coreg.visible = true;
        setLayout(1, 3);
        g_state.fusionSubtract = true;
        g_seriesPanel.visible = false;
        switchWorkspaceTab(0);
        const std::wstring viewFpAfter2 = liveViewIsolationFingerprint();
        const bool isoOk2 = (viewFpBefore == viewFpAfter2);
        std::ofstream(nativePath(
                          widePath(nativePath(outputPath).replace_extension()) +
                          L"-view-isolation2.txt"),
                      std::ios::binary)
            << "view_isolation=" << (isoOk2 ? "ok" : "FAILED") << "\n"
            << "mode=after_module_mutate" << "\n"
            << "layout_after=" << g_layout << " sidebar=" << (g_seriesPanel.visible ? 1 : 0) << "\n"
            << "fusionSubtract=" << (g_state.fusionSubtract ? 1 : 0) << "\n";
        switchWorkspaceTab(findWorkspaceTab(L"coreg"));
        g_coreg.visible = true;
      }
    } else if (viewMode == 8) {
      runCompareWorkflow();
      {
        const ULONGLONG deadline = GetTickCount64() + 180000;
        while (g_coregJob.running.load() && GetTickCount64() < deadline) {
          MSG msg{};
          while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
          }
          Sleep(30);
        }
        MSG msg{};
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
          TranslateMessage(&msg);
          DispatchMessageW(&msg);
        }
      }
      if (!petPath.empty()) {
        activatePaneSeries(0);
        std::string fe;
        if (loadFusionSeries(petPath, fe)) {
          g_state.fusionVisible = true;
          g_panes[0].layer = -1;
          g_panes[0].ignoreFusionMap = false;
          if (g_state.map == pet::ColourMap::Gray) g_state.map = pet::ColourMap::HotIron;
        }
      }
      if (!petPath2.empty()) {
        activatePaneSeries(1);
        std::string fe2;
        if (loadFusionSeries(petPath2, fe2)) {
          g_state.fusionVisible = true;
          g_panes[1].layer = -1;
          g_panes[1].ignoreFusionMap = false;
          if (g_state.map == pet::ColourMap::Gray) g_state.map = pet::ColourMap::HotIron;
        }
        activatePaneSeries(0);
      }
      g_activePane = 0;
      restorePaneView(0);
      activatePaneSeries(0);
      syncSlicesFromActive();
      g_coreg.compact = true;
      ++g_frameEpoch;
      g_state.sliceDirty = true;
      g_allPanesDirty = true;
      render(window);
      const std::wstring afterPath =
          widePath(nativePath(outputPath).replace_extension()) + L"-linked.bmp";
      RECT client{};
      GetClientRect(window, &client);
      ByteImage image;
      if (renderFrameToImage(window, static_cast<int>(client.right - client.left),
                             static_cast<int>(client.bottom - client.top), image)) {
        writeBmp(afterPath, image.width, image.height, image.pixels);
      }
      {
        double mm0[3] = {0, 0, 0}, mm1[3] = {0, 0, 0}, n0[3] = {0, 0, 0}, n1[3] = {0, 0, 0};
        panePlaneSample(0, mm0, n0);
        panePlaneSample(1, mm1, n1);
        std::ofstream(nativePath(afterPath + L".txt"), std::ios::binary)
            << "coreg_phase=linked\n"
            << "link_active=" << (g_coreg.linkActive ? 1 : 0) << "\n"
            << "compact=" << (g_coreg.compact ? 1 : 0) << "\n"
            << "status=" << narrow(g_coreg.status) << "\n"
            << "tx=" << g_coreg.linkParams.translateX
            << " ty=" << g_coreg.linkParams.translateY
            << " tz=" << g_coreg.linkParams.translateZ << "\n"
            << "slice0=" << g_panes[0].sliceIndex << " slice1=" << g_panes[1].sliceIndex << "\n"
            << "mm0_z=" << mm0[2] << " mm1_z=" << mm1[2] << " dz=" << (mm1[2] - mm0[2]) << "\n";
      }
      // t69u: return to View and verify snapshot unchanged.
      {
        switchWorkspaceTab(0);
        const std::wstring viewFpAfter = liveViewIsolationFingerprint();
        const bool isoOk = (viewFpBefore == viewFpAfter);
        std::ofstream(nativePath(
                          widePath(nativePath(outputPath).replace_extension()) +
                          L"-view-isolation.txt"),
                      std::ios::binary)
            << "view_isolation=" << (isoOk ? "ok" : "FAILED") << "\n"
            << "layout_before=" << viewLayoutBefore << " layout_after=" << g_layout << "\n"
            << "active_before=" << viewActiveBefore << " active_after=" << g_activePane << "\n"
            << "tabs=" << g_tabs.size() << " activeTab=" << g_activeTab << "\n"
            << "sidebar=" << (g_seriesPanel.visible ? 1 : 0) << "\n"
            << "fp_before_len=" << viewFpBefore.size() << " fp_after_len=" << viewFpAfter.size()
            << "\n";
        switchWorkspaceTab(findWorkspaceTab(L"coreg"));
        g_coreg.visible = true;
      }
    } else if (viewMode == 9) {
      runSubtractWorkflow();
      {
        const ULONGLONG deadline = GetTickCount64() + 180000;
        while (g_coregJob.running.load() && GetTickCount64() < deadline) {
          MSG msg{};
          while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
          }
          Sleep(30);
        }
        MSG msg{};
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
          TranslateMessage(&msg);
          DispatchMessageW(&msg);
        }
      }
      g_coreg.compact = true;
      ++g_frameEpoch;
      g_state.sliceDirty = true;
      g_allPanesDirty = true;
      render(window);
      const std::wstring subPath =
          widePath(nativePath(outputPath).replace_extension()) + L"-subtract3.bmp";
      RECT client{};
      GetClientRect(window, &client);
      ByteImage image;
      if (renderFrameToImage(window, static_cast<int>(client.right - client.left),
                             static_cast<int>(client.bottom - client.top), image)) {
        writeBmp(subPath, image.width, image.height, image.pixels);
      }
      std::ofstream(nativePath(subPath + L".txt"), std::ios::binary)
          << "coreg_phase=subtract3\n"
          << "layout=" << g_layout << " cols=" << g_layoutCols << "\n"
          << "subtractPane=" << g_coreg.subtractDisplayPane << "\n"
          << "threshold=" << g_coreg.subtractThreshold << "\n"
          << "petsReady=" << (g_coreg.subtractPetsReady ? 1 : 0) << "\n"
          << "link_active=" << (g_coreg.linkActive ? 1 : 0) << "\n"
          << "slice0=" << g_panes[0].sliceIndex << " slice1=" << g_panes[1].sliceIndex
          << " slice2=" << g_panes[2].sliceIndex << "\n";
      // t69u: View isolation after subtract.
      {
        switchWorkspaceTab(0);
        const std::wstring viewFpAfter = liveViewIsolationFingerprint();
        const bool isoOk = (viewFpBefore == viewFpAfter);
        std::ofstream(nativePath(
                          widePath(nativePath(outputPath).replace_extension()) +
                          L"-view-isolation.txt"),
                      std::ios::binary)
            << "view_isolation=" << (isoOk ? "ok" : "FAILED") << "\n"
            << "layout_before=" << viewLayoutBefore << " layout_after=" << g_layout << "\n"
            << "active_before=" << viewActiveBefore << " active_after=" << g_activePane << "\n"
            << "tabs=" << g_tabs.size() << " activeTab=" << g_activeTab << "\n"
            << "sidebar=" << (g_seriesPanel.visible ? 1 : 0) << "\n"
            << "fp_before_len=" << viewFpBefore.size() << " fp_after_len=" << viewFpAfter.size()
            << "\n";
        switchWorkspaceTab(findWorkspaceTab(L"coreg"));
        g_coreg.visible = true;
      }
    }
  }

  render(window);

  bool written = false;
  if (liveWindow) {
    for (int i = 0; i < 10; ++i) {
      MSG msg{};
      while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
      }
      render(window);
      InvalidateRect(window, nullptr, FALSE);
      UpdateWindow(window);
      Sleep(40);
    }
    written = captureWindowToBmp(window, outputPath);
  } else {
    RECT client{};
    GetClientRect(window, &client);
    ByteImage image;
    const bool ok = renderFrameToImage(window, static_cast<int>(client.right - client.left),
                                       static_cast<int>(client.bottom - client.top), image);
    if (!ok) return 1;
    written = writeBmp(outputPath, image.width, image.height, image.pixels);
  }

  {
    std::ostringstream report;
    report << "shot path=" << narrow(outputPath) << "\n";
    report << "series_records=" << g_seriesPanel.records.size() << "\n";
    report << "series=" << narrow(seriesPath) << "\n";
    report << "slice=" << (g_state.sliceIndex + 1) << "/" << g_state.sliceCount << "\n";
    report << "memoryVolume=" << (g_state.memoryVolume ? 1 : 0) << "\n";
    report << "fusion=" << (g_state.fusionLoaded && g_state.fusionVisible ? 1 : 0) << "\n";
    report << "map=" << (g_mapOverlay.loaded && g_mapOverlay.visible ? 1 : 0) << "\n";
    report << "curve_points=" << g_toolsCurve.size() << "\n";
    report << "tools_visible=" << (g_toolsPanel.visible ? 1 : 0) << "\n";
    report << "annotations=" << g_annotations.size() << "\n";
    report << "viewMode=" << g_state.viewMode << " layout=" << g_layout << "\n";
    report << "zoomed=" << (IsZoomed(window) ? 1 : 0) << "\n";
    report << "tool=" << narrow(toolName) << "\n";
    report << "volume=" << g_state.volumeWidth << "x" << g_state.volumeHeight << "x"
           << g_state.volumeDepth << "\n";
    report << "mprDisplayFromSlice=" << (g_state.mprDisplayFromSlice ? 1 : 0) << "\n";
    report << "traceDisplay=" << (g_state.traceDisplay ? 1 : 0)
           << " traceErr=" << g_state.traceError << "\n";
    report << "vol3d=" << (g_vol3d.visible ? 1 : 0) << " mode=" << g_vol3d.mode
           << " preset=" << g_vol3d.vrPreset << " status=" << narrow(g_vol3d.status) << "\n";
    for (int pi = 0; pi < g_layout && pi < kMaxPanes; ++pi) {
      const int savedMode = g_state.viewMode;
      const int savedMpr = g_state.mprIndex;
      g_state.viewMode = g_panes[pi].viewMode;
      g_state.mprIndex = g_panes[pi].mprIndex;
      PlaneData pd = currentPlane();
      int pmax = 0;
      for (std::int16_t v : pd.pixels) pmax = std::max(pmax, static_cast<int>(v));
      report << "pane" << pi << "_mode=" << g_panes[pi].viewMode
             << " mpr=" << g_panes[pi].mprIndex
             << " plane=" << pd.width << "x" << pd.height
             << " valid=" << (pd.valid ? 1 : 0)
             << " max=" << pmax
             << " npix=" << pd.pixels.size() << "\n";
      g_state.viewMode = savedMode;
      g_state.mprIndex = savedMpr;
    }
    report << "coreg_visible=" << (g_coreg.visible ? 1 : 0) << "\n";
    report << "coreg_neighbor=" << (g_coreg.neighborReady ? 1 : 0) << "\n";
    report << "coreg_status=" << narrow(g_coreg.status) << "\n";
    report << "coreg_fixed=" << g_coreg.fixedRecord
           << " moving=" << g_coreg.movingRecord << "\n";
    report << "fusion_rot=" << g_state.fusionParams.rotateXDeg << " "
           << g_state.fusionParams.rotateYDeg << " "
           << g_state.fusionParams.rotateZDeg << "\n";
    report << "fusion_tx=" << g_state.fusionParams.translateX
           << " ty=" << g_state.fusionParams.translateY
           << " tz=" << g_state.fusionParams.translateZ << "\n";
    report << "coreg_coords=LPS_mm (applyFusionRigid adds translate to sampling point)\n";
    report << "coreg_expected_note=for +8 vx shift along NIfTI i (RAS +X, 2mm) after "
              "canonical LPS pack (flip i): content moves -16 mm LPS X; "
              "sampling translate should be ~ (-16, 0, 0)\n";
    std::ofstream(nativePath(outputPath + L".txt"), std::ios::binary) << report.str();
  }
  releaseAll();
  DestroyWindow(window);
  return written ? 0 : 1;
}

// --pacsshot <файл.bmp>: снимок окна ПАКС без интерактивного сеанса.
// PrintWindow рисует окно и его контролы в память, поэтому работает и на
// заблокированном рабочем столе.
// Снимок окна через PrintWindow: работает и без интерактивного сеанса.
bool captureWindowToBmp(HWND window, const std::wstring& outputPath) {
  RECT rect{};
  GetClientRect(window, &rect);
  const int width = rect.right - rect.left;
  const int height = rect.bottom - rect.top;
  if (width <= 0 || height <= 0) return false;
  HDC screen = GetDC(window);
  HDC memory = CreateCompatibleDC(screen);
  BITMAPINFO info{};
  info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
  info.bmiHeader.biWidth = width;
  info.bmiHeader.biHeight = -height;
  info.bmiHeader.biPlanes = 1;
  info.bmiHeader.biBitCount = 32;
  info.bmiHeader.biCompression = BI_RGB;
  void* bits = nullptr;
  HBITMAP bitmap = CreateDIBSection(memory, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
  std::vector<std::uint8_t> rgba;
  bool captured = false;
  if (bitmap && bits) {
    HGDIOBJ old = SelectObject(memory, bitmap);
    if (PrintWindow(window, memory, PW_RENDERFULLCONTENT)) {
      const std::uint8_t* source = static_cast<const std::uint8_t*>(bits);
      rgba.resize(static_cast<std::size_t>(width) * height * 4);
      for (std::size_t i = 0; i < rgba.size(); i += 4) {
        rgba[i + 0] = source[i + 2];
        rgba[i + 1] = source[i + 1];
        rgba[i + 2] = source[i + 0];
        rgba[i + 3] = 255;
      }
      captured = true;
    }
    SelectObject(memory, old);
  }
  if (bitmap) DeleteObject(bitmap);
  DeleteDC(memory);
  ReleaseDC(window, screen);
  return captured && writeBmp(outputPath, width, height, rgba);
}

int runPacsShot(const std::wstring& outputPath) {
  g_state.quiet = true;
  pacs_dialog::open(nullptr);
  HWND dialog = pacs_dialog::g.window;
  if (!dialog) return 1;
  for (int i = 0; i < 60; ++i) {
    MSG message{};
    while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
      TranslateMessage(&message);
      DispatchMessageW(&message);
    }
    Sleep(20);
  }
  SetForegroundWindow(dialog);
  SetFocus(pacs_dialog::g.patient);
  SendMessageW(pacs_dialog::g.patient, WM_SETTEXT, 0,
               reinterpret_cast<LPARAM>(L"ИВАНОВ"));
  for (int i = 0; i < 10; ++i) {
    MSG message{};
    while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
      TranslateMessage(&message);
      DispatchMessageW(&message);
    }
    Sleep(20);
  }
  RECT rect{};
  GetClientRect(dialog, &rect);
  const int width = rect.right - rect.left;
  const int height = rect.bottom - rect.top;
  if (width <= 0 || height <= 0) return 1;
  HDC screen = GetDC(dialog);
  HDC memory = CreateCompatibleDC(screen);
  BITMAPINFO info{};
  info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
  info.bmiHeader.biWidth = width;
  info.bmiHeader.biHeight = -height;   // top-down
  info.bmiHeader.biPlanes = 1;
  info.bmiHeader.biBitCount = 32;
  info.bmiHeader.biCompression = BI_RGB;
  void* bits = nullptr;
  HBITMAP bitmap = CreateDIBSection(memory, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
  std::vector<std::uint8_t> rgba;
  bool captured = false;
  if (bitmap && bits) {
    HGDIOBJ old = SelectObject(memory, bitmap);
    if (PrintWindow(dialog, memory, PW_RENDERFULLCONTENT)) {
      const std::uint8_t* source = static_cast<const std::uint8_t*>(bits);
      rgba.resize(static_cast<std::size_t>(width) * height * 4);
      for (std::size_t i = 0; i < rgba.size(); i += 4) {
        rgba[i + 0] = source[i + 2];
        rgba[i + 1] = source[i + 1];
        rgba[i + 2] = source[i + 0];
        rgba[i + 3] = 255;
      }
      captured = true;
    }
    SelectObject(memory, old);
  }
  if (bitmap) DeleteObject(bitmap);
  DeleteDC(memory);
  ReleaseDC(dialog, screen);
  const bool written = captured && writeBmp(outputPath, width, height, rgba);
  DestroyWindow(dialog);
  return written ? 0 : 1;
}

// Читает саму текстуру кэша: renderFrameToImage рисует кадр заново и поэтому
// не заметил бы, что CopyResource в кэш ничего не положил.
bool frameCacheHasImage() {
#ifndef _WIN32
  ByteImage image;
  if (!readRgbaTexture(g_state.frameTexture, image)) return false;
  int bright = 0;
  for (int y = 0; y < image.height; y += 8)
    for (int x = 0; x < image.width; x += 8) {
      const auto* p = image.pixels.data() + (y * image.width + x) * 4;
      if (p[0] > 90 && p[1] > 90 && p[2] > 90) ++bright;
    }
  return bright > 100;
#else
  if (!g_state.frameTexture || !g_state.device || !g_state.context) return false;
  D3D11_TEXTURE2D_DESC desc{};
  g_state.frameTexture->GetDesc(&desc);
  D3D11_TEXTURE2D_DESC staging = desc;
  staging.Usage = D3D11_USAGE_STAGING;
  staging.BindFlags = 0;
  staging.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
  ID3D11Texture2D* copy = nullptr;
  if (FAILED(g_state.device->CreateTexture2D(&staging, nullptr, &copy))) return false;
  g_state.context->CopyResource(copy, g_state.frameTexture);
  D3D11_MAPPED_SUBRESOURCE mapped{};
  const bool ok = SUCCEEDED(g_state.context->Map(copy, 0, D3D11_MAP_READ, 0, &mapped));
  std::size_t bright = 0;
  if (ok && mapped.pData) {
    const std::uint8_t* rows = static_cast<const std::uint8_t*>(mapped.pData);
    for (UINT y = 0; y < desc.Height; y += 8) {
      const std::uint8_t* row = rows + static_cast<std::size_t>(y) * mapped.RowPitch;
      for (UINT x = 0; x < desc.Width; x += 8) {
        const std::uint8_t* pixel = row + static_cast<std::size_t>(x) * 4;
        // Фон очистки (26,41,71) и пустая текстура (0,0,0) не считаются кадром.
        if (pixel[0] > 90 && pixel[1] > 90 && pixel[2] > 90) ++bright;
      }
    }
    g_state.context->Unmap(copy, 0);
  }
  copy->Release();
  return ok && bright > 100;
#endif
}


// Тестовая карта для --gputest: маленький NIfTI-1 float32, выровненный по
// сетке КТ, чтобы слой наложения гарантированно попадал на срез.
bool writeTestNifti(const std::string& path, const pet::VolumeGrid& ct, int side) {
  const std::size_t voxels = static_cast<std::size_t>(side) * side * side;
  std::vector<std::uint8_t> bytes(352 + voxels * 4, 0);
  const auto put16 = [&](std::size_t at, std::uint16_t value) {
    bytes[at] = static_cast<std::uint8_t>(value & 0xFF);
    bytes[at + 1] = static_cast<std::uint8_t>((value >> 8) & 0xFF);
  };
  const auto put32 = [&](std::size_t at, std::uint32_t value) {
    for (int i = 0; i < 4; ++i) {
      bytes[at + static_cast<std::size_t>(i)] =
          static_cast<std::uint8_t>((value >> (8 * i)) & 0xFF);
    }
  };
  const auto putf = [&](std::size_t at, float value) {
    std::uint32_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    put32(at, bits);
  };
  put32(0, 348);
  put16(40, 3);
  put16(42, static_cast<std::uint16_t>(side));
  put16(44, static_cast<std::uint16_t>(side));
  put16(46, static_cast<std::uint16_t>(side));
  put16(48, 1);
  put16(70, 16);
  put16(72, 32);
  putf(76, 1.0f);
  // sform: оси берём из геометрии КТ, чтобы карта совпала с анатомией.
  const double stepX = static_cast<double>(ct.width) / std::max(1, side);
  const double stepY = static_cast<double>(ct.height) / std::max(1, side);
  const double stepZ = static_cast<double>(ct.depth) / std::max(1, side);
  // Оси карты — оси КТ, масштабированные так, чтобы side вокселей покрывали
  // весь объём: тогда слой попадает на срез при любом разрешении.
  const double axisStep[3] = {ct.spacingX * stepX, ct.spacingY * stepY, ct.spacingZ * stepZ};
  putf(80, static_cast<float>(axisStep[0]));
  putf(84, static_cast<float>(axisStep[1]));
  putf(88, static_cast<float>(axisStep[2]));
  putf(108, 352.0f);
  put16(254, 1);
  const double* directions[3] = {ct.rowDirection, ct.columnDirection, ct.normalDirection};
  for (int row = 0; row < 3; ++row) {  // srow_x / srow_y / srow_z
    const std::size_t base = 280 + static_cast<std::size_t>(row) * 16;
    for (int column = 0; column < 4; ++column) {
      double value = 0.0;
      if (column < 3) value = directions[column][row] * axisStep[column];
      else value = ct.origin[row];
      // Файл NIfTI хранит RAS, а загрузка карты переводит RAS в LPS.
      // Геометрия КТ уже в LPS, поэтому в sform пишем её зеркало по X и Y.
      if (row < 2) value = -value;
      putf(base + static_cast<std::size_t>(column) * 4, static_cast<float>(value));
    }
  }
  for (int k = 0; k < side; ++k) {
    for (int j = 0; j < side; ++j) {
      for (int i = 0; i < side; ++i) {
        const std::size_t at = (static_cast<std::size_t>(k) * side + j) * side + i;
        const float value = static_cast<float>(i + j + k) / static_cast<float>(3 * side);
        putf(352 + at * 4, value);
      }
    }
  }
  std::FILE* file = std::fopen(path.c_str(), "wb");
  if (file == nullptr) return false;
  const std::size_t written = std::fwrite(bytes.data(), 1, bytes.size(), file);
  std::fclose(file);
  return written == bytes.size();
}




namespace {
std::wstring saveFileDialog(HWND owner, const wchar_t* title, const wchar_t* filter,
                            const wchar_t* defaultExtension, const wchar_t* defaultName) {
  wchar_t file[MAX_PATH] = {0};
  if (defaultName != nullptr) std::wcsncpy(file, defaultName, MAX_PATH - 1);
  OPENFILENAMEW dialog{};
  dialog.lStructSize = sizeof(dialog);
  dialog.hwndOwner = owner;
  dialog.lpstrFile = file;
  dialog.nMaxFile = MAX_PATH;
  dialog.lpstrFilter = filter;
  dialog.lpstrTitle = title;
  dialog.lpstrDefExt = defaultExtension;
  dialog.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
  if (!GetSaveFileNameW(&dialog)) return {};
  return std::wstring(file);
}

void exportFramePng() {
  RECT client{};
  GetClientRect(g_state.window, &client);
  const int width = client.right - client.left;
  const int height = client.bottom - client.top;
  if (width <= 0 || height <= 0) return;
  ByteImage image;
  if (!renderFrameToImage(g_state.window, width, height, image)) {
    showWarning(g_state.window, "не удалось снять кадр", L"Aegleum: экспорт");
    return;
  }
  const std::wstring path = saveFileDialog(g_state.window, L"Экспорт кадра в PNG",
                                           L"PNG (*.png)\0*.png\0", L"png", L"frame.png");
  if (path.empty()) return;
  if (!pet::writePngRgba(narrow(path), image.width, image.height, image.pixels.data())) {
    showWarning(g_state.window, "не удалось записать PNG", L"Aegleum: экспорт");
    return;
  }
  MessageBoxW(g_state.window, (L"Кадр сохранён:\n" + path).c_str(), L"Aegleum",
              MB_OK | MB_ICONINFORMATION);
}

void exportSeriesDicom() {
  const pet::SeriesRecord* record = nullptr;
  if (g_seriesPanel.selected >= 0 &&
      g_seriesPanel.selected < static_cast<int>(g_seriesPanel.records.size())) {
    record = &g_seriesPanel.records[static_cast<std::size_t>(g_seriesPanel.selected)];
  }
  if (record == nullptr || record->files.empty()) {
    for (const pet::SeriesRecord& candidate : g_seriesPanel.records) {
      if (candidate.uid == g_state.series.seriesInstanceUid && !candidate.files.empty()) {
        record = &candidate;
        break;
      }
    }
  }
  if (record == nullptr || record->files.empty()) {
    showWarning(g_state.window, "нет файлов открытой серии для экспорта",
                L"Aegleum: экспорт");
    return;
  }
  const std::filesystem::path settings =
      module_install::userSettingsDir() / "dicom-export-dir.txt";
  const std::filesystem::path previous = pet::loadDicomExportFolder(settings);
  const std::wstring folder = pickFolderDialog(
      g_state.window, L"Куда скопировать серию DICOM",
      previous.empty() ? std::wstring() : widePath(previous));
  if (folder.empty()) return;
  const std::filesystem::path destination = nativePath(folder);
  std::error_code existsCode;
  const bool existed = std::filesystem::is_directory(destination, existsCode);
  if (existed) pet::saveDicomExportFolder(settings, destination);
  std::error_code code;
  std::filesystem::create_directories(destination, code);
  if (!existed) pet::saveDicomExportFolder(settings, destination);

  std::vector<std::filesystem::path> files;
  files.reserve(record->files.size());
  for (const std::string& file : record->files) {
    if (!file.empty()) files.push_back(std::filesystem::u8path(file));
  }
  const pet::DicomExportResult exported =
      pet::exportDicomSeriesOrdered(files, destination, record->seriesNumber);
  std::wstring message = L"Скопировано файлов: " + std::to_wstring(exported.copied) + L" из " +
                         std::to_wstring(exported.total) + L"\n" + widePath(exported.folder);
  if (!exported.error.empty()) message += L"\n\nОшибка: " + widen(exported.error);
  MessageBoxW(g_state.window, message.c_str(), L"Aegleum: экспорт",
              exported.error.empty() ? MB_OK | MB_ICONINFORMATION : MB_OK | MB_ICONWARNING);
}
}  // namespace




int runGpuTest(const std::wstring& seriesPath, const std::wstring& petPath) {
  g_state.quiet = true;
  const std::wstring folder = exeFolder();
  std::string report = "Aegleum GPU selftest\n";
  report += "series: " + (seriesPath.empty() ? std::string("<none>") : narrow(seriesPath)) + "\n";
  report += "pet: " + (petPath.empty() ? std::string("<none>") : narrow(petPath)) + "\n";

  WNDCLASSEXW windowClass{};
  windowClass.cbSize = sizeof(windowClass);
  windowClass.style = CS_HREDRAW | CS_VREDRAW;
  windowClass.lpfnWndProc = windowProc;
  windowClass.hInstance = GetModuleHandleW(nullptr);
  windowClass.hCursor = LoadCursorW(nullptr, IDC_ARROW);
  windowClass.lpszClassName = L"PetViewerGpuTestWindow";
  if (!RegisterClassExW(&windowClass)) {
    report += "window class: failed\n";
    std::ofstream(nativePath(folder + L"/gputest.txt"), std::ios::binary) << report;
    return 1;
  }
  RECT desired{0, 0, 640, 640};
  AdjustWindowRect(&desired, WS_OVERLAPPEDWINDOW, FALSE);
  HWND window = CreateWindowExW(0, windowClass.lpszClassName, L"Aegleum: проверка",
                                WS_OVERLAPPEDWINDOW, 0, 0, desired.right - desired.left,
                                desired.bottom - desired.top, nullptr, nullptr,
                                windowClass.hInstance, nullptr);
  if (!window) {
    report += "window: failed\n";
    std::ofstream(nativePath(folder + L"/gputest.txt"), std::ios::binary) << report;
    return 1;
  }
    g_state.window = window;
#ifndef _WIN32
  // GTK reports a real client size and screen origin only after the window is
  // mapped. The Windows self-test keeps its window hidden.
  ShowWindow(window, SW_SHOW);
#endif

  if (!createDevice(window)) {
    report += "device: failed - " + g_state.error + "\n";
    std::ofstream(nativePath(folder + L"/gputest.txt"), std::ios::binary) << report;
    return 1;
  }
  report += "device: ok\n";

  // Имя адаптера в отчёте: иначе не понять, GPU это или WARP.
  {
#ifdef _WIN32
    IDXGIDevice* dxgiDevice = nullptr;
    IDXGIAdapter* adapter = nullptr;
    DXGI_ADAPTER_DESC description{};
    if (SUCCEEDED(g_state.device->QueryInterface(__uuidof(IDXGIDevice),
                                                 reinterpret_cast<void**>(&dxgiDevice))) &&
        dxgiDevice) {
      if (SUCCEEDED(dxgiDevice->GetAdapter(&adapter)) && adapter) {
        adapter->GetDesc(&description);
        char name[512] = {0};
        WideCharToMultiByte(CP_UTF8, 0, description.Description, -1, name, sizeof(name), nullptr,
                            nullptr);
        char line[640];
        std::snprintf(line, sizeof(line), "adapter: %s, video memory: %.0f MB\n", name,
                      static_cast<double>(description.DedicatedVideoMemory) / (1024.0 * 1024.0));
        report += line;
        adapter->Release();
      }
      dxgiDevice->Release();
    }
#else
    report += std::string("adapter: ") + reinterpret_cast<const char*>(glGetString(GL_RENDERER)) + "\n";
#endif
    report += g_state.mprShader ? "mpr shader: ok\n" : "mpr shader: missing - " + g_state.mprError + "\n";
    report += g_state.traceShader ? "trace shader: ok\n"
                                  : "trace shader: missing - " + g_state.traceError + "\n";
  }

  if (seriesPath.empty() || !openSeries(seriesPath, true)) {
    report += "series: failed - " + g_state.error + "\n";
    std::ofstream(nativePath(folder + L"/gputest.txt"), std::ios::binary) << report;
    return 2;
  }
  report += "series: " + g_state.series.description + ", " + std::to_string(g_state.sliceCount) +
            " slices, spacing " + std::to_string(g_state.series.sliceSpacing) + " mm, thickness " +
            std::to_string(g_state.series.sliceThickness) + "\n";

#ifdef _WIN32
  D3D11_QUERY_DESC queryDesc{};
  queryDesc.Query = D3D11_QUERY_EVENT;
  ID3D11Query* query = nullptr;
  g_state.device->CreateQuery(&queryDesc, &query);
#else
  constexpr auto query = nullptr;
#endif

  const int middle = g_state.sliceCount > 0 ? g_state.sliceCount / 2 : 0;

  // Одна проверка: настроить состояние, отрисовать кадр и снять результат с
  // текстуры, в которую считала видеокарта.
  struct CaseResult {
    bool ok = false;
    std::string text;
  };

  auto runCase = [&](const std::string& name, const auto& prepare,
                     const auto& texture, const auto& preview) -> CaseResult {
    CaseResult result;
    prepare();
    g_state.sliceDirty = true;
    render(window);
    auto texturePointer = texture();
    if (!texturePointer) {
      result.text = name + ": нет текстуры (путь не отработал)\n";
      return result;
    }
    result.ok = preview(texturePointer);
    return result;
  };

  auto previewFloat = [&](const std::string& name, const FloatImage& image) {
    float low = 0.0f;
    float high = 1.0f;
    imageRange(image, low, high);
    const FloatStats stats = floatStats(image);
    char line[320];
    std::snprintf(line, sizeof(line), "%s: %dx%d, min %.0f max %.0f mean %.1f sd %.1f\n",
                  name.c_str(), image.width, image.height, stats.minimum, stats.maximum,
                  stats.mean, stats.deviation);
    std::string text(line);
    text += asciiPreview(image, low, high);
    return text;
  };

  auto previewBytes = [&](const std::string& name, const ByteImage& image) {
    float low = 0.0f;
    float high = 1.0f;
    byteRange(image, low, high);
    FloatImage grey;
    grey.width = image.width;
    grey.height = image.height;
    grey.values.resize(static_cast<std::size_t>(image.width) * image.height);
    for (std::size_t i = 0, p = 0; p + 3 < image.pixels.size(); ++i, p += 4) {
      grey.values[i] = 0.299f * image.pixels[p] + 0.587f * image.pixels[p + 1] +
                       0.114f * image.pixels[p + 2];
    }
    const FloatStats stats = floatStats(grey);
    char line[320];
    std::snprintf(line, sizeof(line), "%s: %dx%d, min %.0f max %.0f mean %.1f sd %.1f\n",
                  name.c_str(), image.width, image.height, stats.minimum, stats.maximum,
                  stats.mean, stats.deviation);
    std::string text(line);
    text += asciiPreview(image, low, high);
    return text;
  };

  // 1. Срез из стека.
  {
    CaseResult result = runCase(
        "slice",
        [&] {
          g_state.viewMode = 0;
          g_state.mipMode = false;
          g_state.fusionVisible = false;
          g_state.sliceIndex = middle;
        },
        [&] { return g_state.sliceTexture; },
        [&](auto texture) {
          FloatImage image;
          if (!readFloatTexture(texture, image)) return false;
          report += previewFloat("slice", image);
          return true;
        });
    if (!result.ok) report += result.text;
    report += "slice render: " + std::to_string(timeDispatch(query, [&] {
      g_state.sliceDirty = true;
      render(window);
    }, 12)) + " ms per frame\n";
  }

  // 2. MPR: аксиальная, корональная, сагиттальная.
  const char* mprNames[3] = {"mpr-axial", "mpr-coronal", "mpr-sagittal"};
  for (int mode = 1; mode <= 3; ++mode) {
    CaseResult result = runCase(
        mprNames[mode - 1],
        [&] {
          g_state.viewMode = mode;
          g_state.mipMode = false;
          g_state.fusionVisible = false;
          g_state.mprIndex = 0;
          g_state.sliceDirty = true;
          render(window);   // первый кадр выставляет лимит по срезам
          g_state.mprIndex = std::max(0, mprSliceCount() / 2);
        },
        [&] { return g_state.mprTexture; },
        [&](auto texture) {
          FloatImage image;
          if (!readFloatTexture(texture, image)) return false;
          report += previewFloat(mprNames[mode - 1], image);
          return true;
        });
    if (!result.ok) report += result.text;
    const double milliseconds = timeDispatch(query, [&] { dispatchMpr(); }, 20);
    report += std::string(mprNames[mode - 1]) + " gpu: " + std::to_string(milliseconds) +
              " ms per plane\n";
  }

  // 3. MIP и VR на видеокарте.
  const char* traceNames[2] = {"mip", "vr"};
  for (int traceMode = 0; traceMode <= 1; ++traceMode) {
    g_state.viewMode = traceMode == 0 ? 4 : 5;
    g_state.mipMode = true;
    g_state.mipYaw = 25.0;
    g_state.mipPitch = 15.0;
    g_state.sliceDirty = true;
    render(window);
    const bool gpu = g_state.traceDisplay;
    auto texture = gpu ? g_state.traceTexture : g_state.sliceTexture;
    report += std::string(traceNames[traceMode]) + " path: " + (gpu ? "GPU" : "CPU") + "\n";
    if (texture) {
      FloatImage image;
      const bool read = gpu ? readFloat4Texture(texture, image) : readFloatTexture(texture, image);
      if (read) report += previewFloat(traceNames[traceMode], image);
      if (read) {
        ByteImage bytes;
        bytes.width = image.width;
        bytes.height = image.height;
        bytes.pixels.assign(static_cast<std::size_t>(image.width) * image.height * 4, 0);
        float low = 0.0f;
        float high = 1.0f;
        imageRange(image, low, high);
        for (std::size_t i = 0; i < image.values.size(); ++i) {
          const double normalised =
              std::clamp((image.values[i] - low) / (high - low), 0.0f, 1.0f);
          const auto level = static_cast<std::uint8_t>(normalised * 255.0);
          bytes.pixels[i * 4] = level;
          bytes.pixels[i * 4 + 1] = level;
          bytes.pixels[i * 4 + 2] = level;
          bytes.pixels[i * 4 + 3] = 255;
        }
        writeBmp(folder + L"/gputest-" + widen(traceNames[traceMode]) + L".bmp", bytes.width,
                 bytes.height, bytes.pixels);
      }
    }
    if (gpu) {
      const double milliseconds = timeDispatch(
          query, [&] { std::string ignore; dispatchTrace(traceMode, ignore); }, 8);
      report += std::string(traceNames[traceMode]) + " gpu: " + std::to_string(milliseconds) +
                " ms per frame\n";
    }
  }

  // 4. Фьюжн PET/CT.
  if (!petPath.empty()) {
    std::string fusionError;
    if (loadFusionSeries(petPath, fusionError)) {
      g_state.viewMode = 0;
      g_state.mipMode = false;
      g_state.fusionVisible = true;
      g_state.sliceIndex = middle;
      g_state.sliceDirty = true;
      render(window);
      ByteImage image;
      if (readRgbaTexture(g_state.colourTexture, image)) {
        report += previewBytes("fusion", image);
        writeBmp(folder + L"/gputest-fusion.bmp", image.width, image.height, image.pixels);
      }
      report += std::string("fusion display: ") + (g_state.fusionDisplay ? "ok" : "empty") + "\n";
      // Шкала окна ПЭТ: средняя кнопка на шкале двигает окно фьюжна. Раньше
      // ReleaseCapture из обработчика WM_MBUTTONUP ронял приложение под Wine.
      {
        RECT band{0, 0, 0, 0};
        int scalePane = -1;
        for (const FusionScale& scale : g_fusionScales) {
          if (scale.pane >= 0 && scale.rect.right > scale.rect.left) {
            band = scale.rect;
            scalePane = scale.pane;
            break;
          }
        }
        const double lowBefore = g_state.fusionParams.lowPercentile;
        double lowAfter = lowBefore;
        bool dragged = false;
        if (scalePane >= 0 && band.right > band.left) {
          const int sx = (band.left + band.right) / 2;
          const int sy = (band.top + band.bottom) / 2;
          SendMessageW(window, WM_MBUTTONDOWN, MK_MBUTTON, MAKELPARAM(sx, sy));
          dragged = g_fusionScaleDrag.active;
          for (int k = 1; k <= 10; ++k) {
            SendMessageW(window, WM_MOUSEMOVE, MK_MBUTTON, MAKELPARAM(sx, sy - k * 4));
            render(window);
          }
          // Отпускание кнопки: WM_MOUSEMOVE без MK_MBUTTON (именно так заканчивается
          // протяжка, если WM_MBUTTONUP не дошёл), затем то же, что главный цикл
          // делает после DispatchMessage.
          SendMessageW(window, WM_MOUSEMOVE, 0, MAKELPARAM(sx, sy - 40));
          flushPendingCaptureRelease(window);
          render(window);
          lowAfter = g_state.fusionParams.lowPercentile;
          dragged = dragged && GetCapture() != window;
        }
        report += std::string("fusion scale drag: ") +
                  (dragged && lowAfter > lowBefore ? "ok" : "FAILED") + " (low " +
                  std::to_string(lowBefore) + " -> " + std::to_string(lowAfter) + ")\n";
      }
      // SUVbw: калибровка по метаданным ПЭТ и измерение VOI в SUV.
      if (g_state.suv.available) {
        char line[512];
        std::snprintf(line, sizeof(line),
                      "suv calibration: ok (factor %.8f, decay %.6f, dt %.1f min, units %s)\n",
                      g_state.suv.factor, g_state.suv.decayFactor,
                      g_state.suv.elapsedSeconds / 60.0,
                      g_state.suv.unitsAssumed ? "assumed Bq/ml"
                                               : g_state.fusionSeries.pet.units.c_str());
        report += line;
      } else {
        // Фикстура CI — КТ без ПЭТ-метаданных: это не поломка, а отсутствие
        // данных, поэтому skipped, а не FAILED.
        report += "suv calibration: skipped - " + g_state.suv.note + "\n";
      }
      // SUVlbm: множитель должен отличаться от SUVbw ровно на LBM/вес, иначе
      // в формулу попал не тот вес. LBM сверяем с независимым пересчётом.
      {
        const pet::PetInfo& petInfo = g_state.fusionSeries.pet;
        if (g_state.suv.available && g_state.suvLbm.available) {
          const double ratio = g_state.suvLbm.factor / g_state.suv.factor;
          const double expected = g_state.suvLbm.normalizedMassKg / petInfo.weightKg;
          const pet::LbmEstimate lbm = pet::leanBodyMass(petInfo);
          const bool sane = lbm.available && std::fabs(ratio - expected) < 1e-9 &&
                            std::fabs(g_state.suvLbm.normalizedMassKg - lbm.valueKg) < 1e-9 &&
                            ratio > 0.4 && ratio < 1.0;
          char line[512];
          std::snprintf(line, sizeof(line),
                        "suv lbm: %s (lbm %.2f kg, weight %.1f kg, ratio %.4f, sex %s)\n",
                        sane ? "ok" : "FAILED", lbm.valueKg, petInfo.weightKg, ratio,
                        petInfo.sex.empty() ? "<none>" : petInfo.sex.c_str());
          report += line;
        } else {
          report += std::string("suv lbm: skipped - ") +
                    (g_state.suvLbm.available ? "no SUVbw" : g_state.suvLbm.note) + "\n";
        }
      }
      {
        const pet::VolumeGrid& grid = g_state.fusionVolume;
        double centre[3] = {0.0, 0.0, 0.0};
        pet::volumePointMm(grid, grid.width / 2, grid.height / 2, grid.depth / 2, centre);
        const pet::MeasurementStats stats =
            pet::voiSphere(grid, grid.voxels.data(), grid.voxels.size(), centre, 20.0);
        const pet::SuvPeak peak =
            pet::suvPeakSphere(grid, grid.voxels.data(), grid.voxels.size(), centre, 20.0);
        if (stats.valid && peak.valid && g_state.suv.available) {
          const pet::MeasurementStats suv = pet::toSuv(stats, g_state.suv);
          const double peakSuv = peak.peak * g_state.suv.factor;
          const bool sane = suv.max > 0.0 && peakSuv > 0.0 && peakSuv <= suv.max + 1e-6 &&
                            suv.mean <= peakSuv + 1e-6;
          char line[512];
          std::snprintf(line, sizeof(line), "suv voi: %s (mean %.2f, max %.2f, peak %.2f)\n",
                        sane ? "ok" : "FAILED", suv.mean, suv.max, peakSuv);
          report += line;
        } else if (g_state.suv.available) {
          report += "suv voi: FAILED - no data\n";
        } else {
          report += "suv voi: skipped - no calibration\n";
        }
      }
      // ROI на фьюжне обязан показать SUV, а не HU: проверяем подпись.
      {
        RECT client{};
        GetClientRect(window, &client);
        g_tool = kToolRoi;
        g_annotations.clear();
        g_state.viewMode = 0;
        g_state.mipMode = false;
        g_state.fusionVisible = true;
        g_state.sliceIndex = middle;
        g_state.sliceDirty = true;
        render(window);
        const RECT area = paneRect(0, client.right - client.left, client.bottom - client.top);
        const int centreX = (area.left + area.right) / 2;
        const int centreY = (area.top + area.bottom) / 2;
        SendMessageW(window, WM_LBUTTONDOWN, MK_LBUTTON,
                     MAKELPARAM(centreX - 50, centreY - 50));
        SendMessageW(window, WM_MOUSEMOVE, 0, MAKELPARAM(centreX + 50, centreY + 50));
        SendMessageW(window, WM_LBUTTONUP, 0, MAKELPARAM(centreX + 50, centreY + 50));
        const bool suvLabel = !g_annotations.empty() &&
                              g_annotations.back().text.find(L"SUV") != std::wstring::npos;
        // Вторая проверка: U переключает на SUVlbm, и подпись меняется вместе
        // с множителем — иначе на кадре остался бы SUVbw с чужими числами.
        // Протяжка одна и та же, поэтому числа обязаны отличаться ровно в
        // LBM/вес раз: это ловит подмену массы, а не только смену текста.
        std::string lbmSwitch = "skipped";
        if (g_state.suvLbm.available && suvLabel) {
          const auto dragRoi = [&]() {
            g_annotations.clear();
            g_tool = kToolRoi;   // инструменты одноразовые: ставим перед каждой протяжкой
            SendMessageW(window, WM_LBUTTONDOWN, MK_LBUTTON,
                         MAKELPARAM(centreX - 50, centreY - 50));
            SendMessageW(window, WM_MOUSEMOVE, 0, MAKELPARAM(centreX + 50, centreY + 50));
            SendMessageW(window, WM_LBUTTONUP, 0, MAKELPARAM(centreX + 50, centreY + 50));
            g_tool = kToolNone;
            return g_annotations.empty() ? std::wstring() : g_annotations.back().text;
          };
          const std::wstring bwText = dragRoi();
          SendMessageW(window, WM_KEYDOWN, 'U', 0);
          const bool lbmMode = g_state.suvMode == kSuvLbm &&
                               displaySuv().normalization == pet::SuvNormalization::LeanBodyMass;
          const std::wstring lbmText = dragRoi();
          const double ratio = g_state.suvLbm.factor / g_state.suv.factor;
          const bool hasLbm = lbmText.find(L"SUVlbm") != std::wstring::npos;
          const bool differs = hasLbm && !bwText.empty() && lbmText != bwText;
          // Без привязки к конкретному пациенту: LBM/вес физиологически
          // лежит в 0.4…1.0, и множитель обязан попасть в этот коридор.
          const bool ratioSane = ratio > 0.4 && ratio < 1.0;
          lbmSwitch = (lbmMode && hasLbm && differs && ratioSane) ? "ok" : "FAILED";
          // Возвращаем SUVbw и перерисовываем подпись: следующие проверки
          // должны видеть тот же режим, что и пользователь после старта.
          SendMessageW(window, WM_KEYDOWN, 'U', 0);
          SendMessageW(window, WM_KEYDOWN, 'U', 0);
          dragRoi();
        }
        const char* state = !g_state.suv.available ? "skipped" : (suvLabel ? "ok" : "FAILED");
        report += std::string("suv lbm switch: ") + lbmSwitch + "\n";
        // Прямоугольный ROI и коробчатый VOI: та же протяжка, другая форма.
        // Считаем через finishAnnotation напрямую — модификатор Shift в
        // синтетическом тесте не воспроизводится, а математика проверяема.
        {
          RECT client{};
          GetClientRect(window, &client);
          const RECT area = paneRect(0, client.right - client.left, client.bottom - client.top);
          const int cx = (area.left + area.right) / 2;
          const int cy = (area.top + area.bottom) / 2;
          const int left = cx - 40 - area.left;
          const int top = cy - 30 - area.top;
          const int right = cx + 40 - area.left;
          const int bottom = cy + 30 - area.top;

          g_state.viewMode = 0;
          g_state.mipMode = false;
          g_state.sliceIndex = middle;
          g_state.sliceDirty = true;
          render(window);

          Annotation ellipse{};
          ellipse.pane = 0;
          ellipse.tool = kToolRoi;
          ellipse.x0 = left;
          ellipse.y0 = top;
          ellipse.x1 = right;
          ellipse.y1 = bottom;
          finishAnnotation(ellipse);

          Annotation rect = ellipse;
          rect.rect = true;
          finishAnnotation(rect);
          const bool rectOk = !rect.text.empty() && rect.text.find(L"мм²") != std::wstring::npos &&
                              rect.text != ellipse.text;
          report += std::string("tool roi rect: ") + (rectOk ? "ok" : "FAILED") + " (" +
                    narrow(rect.text) + ")\n";

          // Гистограмма обязана покрывать те же значения, что и статистика:
          // сумма корзин равна числу измеренных пикселей.
          std::uint64_t histTotal = 0;
          for (std::uint32_t count : rect.histogram.counts) histTotal += count;
          const bool histOk = rect.histogram.valid() && histTotal > 0 &&
                              rect.histogram.low <= rect.histogram.high &&
                              rect.histogram.peakBin() >= 0;
          report += std::string("histogram roi: ") + (histOk ? "ok" : "FAILED") + " (bins " +
                    std::to_string(rect.histogram.bins) + ", n " +
                    std::to_string(histTotal) + ")\n";

          // Панель рисуется только по H: проверяем переключатель и то, что
          // панель действительно нарисовала столбики. Пиксели с окна не
          // читаем: на раннере сеанс скрытый, и GDI-чтение там не работает.
          g_annotations.clear();
          g_annotations.push_back(rect);
          // Активная панель и раскладка фиксированы: проверка ищет измерение
          // на панели 0, а предыдущие тесты могли оставить другую активной.
          const int savedLayout = g_layout;
          const int savedActivePane = g_activePane;
          setLayout(1, 1);
          g_activePane = 0;
          g_state.histogramVisible = false;
          g_state.histogramBarsDrawn = -1;
          drawHistogramPanel(g_state.overlayDc, 1024, 768);
          const bool hiddenOk = g_state.histogramBarsDrawn == 0;
          g_state.histogramVisible = true;
          const Annotation* picked = histogramAnnotation();
          drawHistogramPanel(g_state.overlayDc, 1024, 768);
          const int bars = g_state.histogramBarsDrawn;
          const bool panelOk = hiddenOk && picked != nullptr && bars > 0;
          report += std::string("histogram panel: ") + (panelOk ? "ok" : "FAILED") +
                    " (bars " + std::to_string(bars) + ")\n";
          g_state.histogramVisible = false;
          g_layout = savedLayout; g_allPanesDirty = true;
          g_activePane = savedActivePane;

          Annotation box = ellipse;
          box.tool = kToolVoi;
          box.rect = true;
          finishAnnotation(box);
          const bool boxOk = !box.text.empty() && box.text.find(L"см³") != std::wstring::npos;
          report += std::string("tool voi box: ") + (boxOk ? "ok" : "FAILED") + " (" +
                    narrow(box.text) + ")\n";

          // Пороговый VOI: прямоугольная рамка, порог в 3D и контуры на всех
          // трёх плоскостях. Проверяем не только текст, но и состояние маски.
          Annotation threshold = ellipse;
          threshold.tool = kToolThresholdVoi;
          finishAnnotation(threshold);
          const bool thresholdOk = !threshold.text.empty() &&
                                   threshold.text.find(L"порог") != std::wstring::npos &&
                                   g_threshold.valid && g_threshold.voxels > 0;
          report += std::string("tool threshold voi: ") + (thresholdOk ? "ok" : "FAILED") +
                    " (" + narrow(threshold.text) + ")\n";
          bool contoursOk = g_threshold.valid;
          for (int axis = 0; axis < 3; ++axis) {
            const pet::ContourPlane& contour = g_threshold.contours[axis];
            if (contour.width <= 0 || contour.height <= 0 || contour.pixels.empty()) {
              contoursOk = false;
            }
          }
          report += std::string("threshold contours: ") + (contoursOk ? "ok" : "FAILED") +
                    " (voxels " + std::to_string(g_threshold.voxels) + ")\n";
          std::uint64_t thresholdHistTotal = 0;
          for (std::uint32_t count : threshold.histogram.counts) thresholdHistTotal += count;
          const bool thresholdHistOk = threshold.histogram.valid() &&
                                       thresholdHistTotal == g_threshold.voxels;
          report += std::string("threshold histogram: ") +
                    (thresholdHistOk ? "ok" : "FAILED") + " (n " +
                    std::to_string(thresholdHistTotal) + ")\n";

          // Повторные [/] обязаны менять порог и не обнулять геометрию сетки:
          // раньше copyGridGeometry с source == target стирала её на первом же
          // вызове, и «дальше уже ничего не меняется».
          {
            const int before = g_threshold.percent;
            const std::size_t voxelsBefore = g_threshold.voxels;
            adjustThreshold(-5);
            const int once = g_threshold.percent;
            const bool gridOnce = g_threshold.grid.width > 0;
            adjustThreshold(-5);
            const bool repeated = once != before && g_threshold.percent != once &&
                                  gridOnce && g_threshold.grid.width > 0 &&
                                  g_threshold.valid;
            report += std::string("threshold adjust repeated: ") +
                      (repeated ? "ok" : "FAILED") + " (" + std::to_string(before) +
                      " -> " + std::to_string(once) + " -> " +
                      std::to_string(g_threshold.percent) + ", voxels " +
                      std::to_string(voxelsBefore) + " -> " +
                      std::to_string(g_threshold.voxels) + ")\n";
            adjustThreshold(5);
            adjustThreshold(5);
          }

          // Контур теперь сечение, а не проекция: на срезах внутри и вне куба
          // число отрезков обязано различаться.
          {
            const pet::VoiBox& cube = g_threshold.box;
            const int axis = 2;
            int drawn = -1, empty = -1, outside = -1;
            if (!g_threshold.mask.empty() &&
                g_threshold.mask.size() == thresholdMaskSize(cube)) {
              drawn = 0;
              empty = 0;
              outside = 0;
              const int z0 = std::min(cube.z0, cube.z1);
              const int z1 = std::max(cube.z0, cube.z1);
              for (int slice = z0; slice <= z1; ++slice) {
                const std::size_t count =
                    pet::voiContourSlice(g_threshold.mask.data(), cube, axis, slice).size();
                if (count > 0) ++drawn;
                else ++empty;
              }
              // За пределами рамки контура быть не должно: проекция рисовала
              // бы его везде, сечение привязано к конкретному срезу.
              for (int slice = z1 + 1; slice <= z1 + 3; ++slice) {
                outside += static_cast<int>(
                    pet::voiContourSlice(g_threshold.mask.data(), cube, axis, slice).size());
              }
            }
            // На синтетической фикстуре очаг занимает все срезы рамки, поэтому
            // требовать «пустые» срезы нельзя; обязательно только отсутствие
            // контура вне неё.
            const bool perSlice = drawn > 0 && outside == 0;
            report += std::string("threshold contour per slice: ") +
                      (perSlice ? "ok" : "FAILED") + " (drawn " +
                      std::to_string(drawn) + ", empty " + std::to_string(empty) +
                      ", outside " + std::to_string(outside) + ")\n";
          }

          // Один клик инструментом ставит куб ~1.7 см³ и снимает инструмент:
          // следующий клик должен листать срезы, а не тянуть новый VOI.
          {
            g_annotations.clear();
            g_threshold = ThresholdState{};
            setLayout(1, 1);
            g_activePane = 0;
            g_state.viewMode = 0;
            g_state.mipMode = false;
            g_state.sliceIndex = middle;
            g_state.sliceDirty = true;
            render(window);
            const RECT pane = paneRect(0, client.right - client.left,
                                       client.bottom - client.top);
            const int cx = (pane.left + pane.right) / 2;
            const int cy = (pane.top + pane.bottom) / 2;
            g_tool = kToolThresholdVoi;
            SendMessageW(window, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(cx, cy));
            SendMessageW(window, WM_LBUTTONUP, 0, MAKELPARAM(cx, cy));
            const bool placed = g_threshold.valid && g_tool == kToolNone &&
                                !g_annotations.empty() &&
                                g_annotations.back().tool == kToolThresholdVoi &&
                                g_annotations.back().hasVolume &&
                                g_annotations.back().rect;
            const double volume = g_threshold.valid ? g_threshold.volumeCm3 : 0.0;
            const bool sizeOk = volume > 0.2 && volume < 6.0;
            report += std::string("threshold click cube: ") +
                      (placed && sizeOk ? "ok" : "FAILED") + " (V " +
                      std::to_string(volume).substr(0, 5) + " cm3, tool " +
                      std::to_string(static_cast<int>(g_tool)) + ")\n";

            // Ручка угла: тянем её и проверяем, что рамка и порог пересчитаны.
            const PlaneView handleView = planeViewOf(0, client.right - client.left,
                                                    client.bottom - client.top);
            ThresholdFrame handleFrame;
            const bool hasHandles = buildThresholdFrame(handleView, handleFrame) &&
                                    !handleFrame.handles.empty();
            bool resized = false;
            std::string handleInfo = "no handles";
            if (hasHandles) {
              const pet::VoiBox before = g_threshold.box;
              POINT target{};
              bool foundCorner = false;
              for (const ThresholdHandlePoint& point : handleFrame.handles) {
                if (!(point.uHigh && point.vHigh)) continue;
                if (!thresholdPointScreen(handleView, point, target)) continue;
                foundCorner = true;
                break;
              }
              if (!foundCorner) thresholdPointScreen(handleView, handleFrame.handles.back(), target);
              const bool started = startThresholdHandle(0, target.x, target.y);
              if (started) {
                const std::string flags = std::string("u") + std::to_string(g_handle.uAxis) +
                                          (g_handle.uLow ? "L" : "") + (g_handle.uHigh ? "H" : "") +
                                          " v" + std::to_string(g_handle.vAxis) +
                                          (g_handle.vLow ? "L" : "") + (g_handle.vHigh ? "H" : "");
                // Тянем внутрь рамки: направление «к центру» не зависит от того,
                // как оси куба развёрнуты относительно экрана.
                POINT centre{0, 0};
                int count = 0;
                for (const ThresholdHandlePoint& point : handleFrame.hull) {
                  POINT screen{};
                  if (!thresholdPointScreen(handleView, point, screen)) continue;
                  centre.x += screen.x;
                  centre.y += screen.y;
                  ++count;
                }
                if (count > 0) {
                  centre.x /= count;
                  centre.y /= count;
                }
                const int stepX = target.x < centre.x ? 24 : -24;
                const int stepY = target.y < centre.y ? 24 : -24;
                dragThresholdHandle(target.x + stepX, target.y + stepY);
                finishThresholdHandle();
                const pet::VoiBox after = g_threshold.box;
                const auto span = [](const pet::VoiBox& box, int axis) {
                  return axis == 0 ? box.x1 - box.x0
                         : axis == 1 ? box.y1 - box.y0 : box.z1 - box.z0;
                };
                // Сравниваем именно те оси, которые тянет ручка: сетка ПЭТ
                // может быть переставлена относительно КТ (x/y/z не совпадают).
                const int beforeU = span(before, g_handle.uAxis);
                const int beforeV = span(before, g_handle.vAxis);
                const int afterU = span(after, g_handle.uAxis);
                const int afterV = span(after, g_handle.vAxis);
                resized = g_threshold.valid && afterU != beforeU && afterV != beforeV &&
                          g_threshold.mask.size() == thresholdMaskSize(after);
                handleInfo = std::to_string(beforeU) + "x" + std::to_string(beforeV) +
                             " -> " + std::to_string(afterU) + "x" + std::to_string(afterV) +
                             " " + flags;
              }
            }
            report += std::string("threshold handle resize: ") +
                      (resized ? "ok" : "FAILED") + " (" + handleInfo + ")\n";

            // Регрессия: VOI поставлен по ПЭТ-слою фьюжна, а ручку тянут с
            // панели без фьюжна (ПЭТ-сагиттал рядом с аксиальным фьюжном).
            // Раньше воксели брались только из активной панели
            // (g_state.fusionVolume), он оказывался пуст — пересчёт падал, и
            // VOI помечался недействительным: куб просто исчезал.
            if (!g_state.volumeVoxels.empty()) {
              PaneFusion savedStateFusion;
              savedStateFusion.loaded = g_state.fusionLoaded;
              savedStateFusion.visible = g_state.fusionVisible;
              savedStateFusion.subtract = g_state.fusionSubtract;
              savedStateFusion.series = g_state.fusionSeries;
              savedStateFusion.volume = g_state.fusionVolume;
              savedStateFusion.params = g_state.fusionParams;
              savedStateFusion.suv = g_state.suv;
              savedStateFusion.suvLbm = g_state.suvLbm;
              savedStateFusion.suvMode = g_state.suvMode;
              savedStateFusion.suvPeak = g_state.suvPeak;
              const PaneFusion savedSlotFusion = g_paneFusion[0];
              const int savedSlice = g_state.sliceIndex;
              const int savedMode = g_state.viewMode;
              if (g_state.fusionVolume.voxels.empty()) {
                g_state.fusionSeries = g_state.series;
                g_state.fusionVolume = ctGeometry();
                g_state.fusionVolume.voxels = g_state.volumeVoxels;
                g_state.fusionLoaded = true;
                g_state.fusionVisible = true;
              }
              g_state.viewMode = 0;
              g_state.mipMode = false;
              g_state.sliceIndex = middle;
              g_annotations.clear();
              g_threshold = ThresholdState{};
              g_thresholdBank.clear();
              g_thresholdActive = -1;
              setLayout(1, 1);
              g_activePane = 0;
              g_state.sliceDirty = true;
              render(window);
              const RECT pane = paneRect(0, client.right - client.left,
                                         client.bottom - client.top);
              g_tool = kToolThresholdVoi;
              placeThresholdCube(0, (pane.left + pane.right) / 2,
                                 (pane.top + pane.bottom) / 2);
              const bool fusedVoi = g_threshold.valid && g_threshold.usePet &&
                                    thresholdSourceVoxels(g_threshold).data != nullptr;
              // Уходим на панель без фьюжна: фьюжн паркуется в слот 0, а
              // g_state остаётся без него (эффект activatePane на соседнее окно).
              if (fusedVoi) swapPaneFusion(0);
              const bool sourceAfterPark = fusedVoi &&
                  thresholdSourceVoxels(g_threshold).data != nullptr;
              const int percentBefore = g_threshold.percent;
              if (fusedVoi) adjustThreshold(-5);
              const bool adjustOk = sourceAfterPark && g_threshold.valid &&
                                    g_threshold.percent != percentBefore &&
                                    g_threshold.voxels > 0;
              bool dragOk = false;
              if (sourceAfterPark) {
                const PlaneView hv = planeViewOf(0, client.right - client.left,
                                                 client.bottom - client.top);
                ThresholdFrame hf;
                if (buildThresholdFrame(hv, hf) && !hf.handles.empty()) {
                  POINT hp{};
                  if (thresholdPointScreen(hv, hf.handles.back(), hp)) {
                    POINT centre{0, 0};
                    int count = 0;
                    for (const ThresholdHandlePoint& point : hf.hull) {
                      POINT screen{};
                      if (!thresholdPointScreen(hv, point, screen)) continue;
                      centre.x += screen.x;
                      centre.y += screen.y;
                      ++count;
                    }
                    if (count > 0) {
                      centre.x /= count;
                      centre.y /= count;
                    }
                    const int stepX = hp.x < centre.x ? 20 : -20;
                    const int stepY = hp.y < centre.y ? 20 : -20;
                    if (startThresholdHandle(0, hp.x, hp.y)) {
                      dragThresholdHandle(hp.x + stepX, hp.y + stepY);
                      finishThresholdHandle();
                    }
                    dragOk = g_threshold.valid && g_threshold.voxels > 0 &&
                             g_threshold.mask.size() == thresholdMaskSize(g_threshold.box);
                  }
                }
              }
              report += std::string("threshold voi other pane: ") +
                        (fusedVoi && sourceAfterPark && adjustOk && dragOk ? "ok" : "FAILED") +
                        " (usePet " + std::to_string(g_threshold.usePet ? 1 : 0) +
                        ", source " + std::to_string(sourceAfterPark ? 1 : 0) +
                        ", adjust " + std::to_string(adjustOk ? 1 : 0) +
                        ", drag " + std::to_string(dragOk ? 1 : 0) + ")\n";
              // Вернуть сцену и слот 0 как было.
              g_state.fusionLoaded = savedStateFusion.loaded;
              g_state.fusionVisible = savedStateFusion.visible;
              g_state.fusionSubtract = savedStateFusion.subtract;
              g_state.fusionSeries = savedStateFusion.series;
              g_state.fusionVolume = savedStateFusion.volume;
              g_state.fusionParams = savedStateFusion.params;
              g_state.suv = savedStateFusion.suv;
              g_state.suvLbm = savedStateFusion.suvLbm;
              g_state.suvMode = savedStateFusion.suvMode;
              g_state.suvPeak = savedStateFusion.suvPeak;
              g_paneFusion[0] = savedSlotFusion;
              g_state.viewMode = savedMode;
              g_state.sliceIndex = savedSlice;
              g_annotations.clear();
              g_threshold = ThresholdState{};
              g_thresholdBank.clear();
              g_thresholdActive = -1;
              g_state.sliceDirty = true;
              render(window);
            }

            // Пороговый VOI в двух окнах в разных плоскостях: клиницист должен
            // видеть куб и в аксиальном фьюжне, и в сагиттальном ПЭТ, иначе
            // непонятно, куда он поставлен. Проверяем именно пиксели заливки
            // в каждом окне, а не факт вызова отрисовки.
            {
              const int savedActivePane = g_activePane;
              const int savedMode0 = g_panes[0].viewMode;
              const int savedMode1 = g_panes[1].viewMode;
              const int savedLayer0 = g_panes[0].layer;
              const int savedLayer1 = g_panes[1].layer;
              const int savedMpr0 = g_panes[0].mprIndex;
              const int savedMpr1 = g_panes[1].mprIndex;
              const int savedStateMode = g_state.viewMode;
              const int savedMprIndex = g_state.mprIndex;
              const bool savedPending = g_state.mprCenterPending;
              g_annotations.clear();
              g_threshold = ThresholdState{};
              setLayout(1, 2);
              g_activePane = 0;
              g_panes[0].viewMode = 1;
              g_panes[1].viewMode = 3;
              for (int i = 0; i < 2; ++i) {
                g_panes[i].layer = -1;
                g_panes[i].mprIndex = 0;
              }
              g_state.viewMode = 1;
              g_state.mprIndex = 0;
              g_state.mprCenterPending = true;
              g_state.sliceDirty = true;
              g_allPanesDirty = true;
              render(window);
              const int width = client.right - client.left;
              const int height = client.bottom - client.top;
              const RECT first = paneRect(0, width, height);
              const int cx = (first.left + first.right) / 2;
              const int cy = (first.top + first.bottom) / 2;
              g_tool = kToolThresholdVoi;
              SendMessageW(window, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(cx, cy));
              SendMessageW(window, WM_LBUTTONUP, 0, MAKELPARAM(cx, cy));
              // Центр куба ставится по срезу, а сагиттальная панель показывает
              // другой срез: подводим её к центру куба, как это делает клик по
              // перекрестию.
              double centreVoxel[3] = {0, 0, 0};
              if (g_threshold.valid) {
                const pet::VolumeGrid& grid = g_threshold.grid;
                const double mid[3] = {
                    0.5 * (g_threshold.box.x0 + g_threshold.box.x1),
                    0.5 * (g_threshold.box.y0 + g_threshold.box.y1),
                    0.5 * (g_threshold.box.z0 + g_threshold.box.z1)};
                double mm[3] = {0, 0, 0};
                gridPointMm(grid, mid, mm);
                syncPanesToCursorMm(mm);
                (void)centreVoxel;
              }
              for (int pass = 0; pass < 2; ++pass) {
                g_allPanesDirty = true;
                g_state.sliceDirty = true;
                render(window);
              }
              const int fillLeft = g_thresholdFillWrites[0];
              const int fillRight = g_thresholdFillWrites[1];
              // Проверяем не буфер GDI, а готовый кадр: в него попадают и
              // изображение, и слой измерений — ровно то, что видит врач.
              ByteImage shotImage;
              int frameLeft = 0;
              int frameRight = 0;
              if (renderFrameToImage(window, width, height, shotImage) &&
                  shotImage.width > 0 && shotImage.height > 0) {
                std::vector<std::uint8_t> rgba = shotImage.pixels;
                writeBmp(L"threshold-two-panes.bmp", shotImage.width, shotImage.height, rgba);
                for (int y = 0; y < shotImage.height; ++y) {
                  for (int x = 0; x < shotImage.width; ++x) {
                    const std::size_t at =
                        (static_cast<std::size_t>(y) * shotImage.width + x) * 4;
                    if (shotImage.pixels[at] < 200 || shotImage.pixels[at + 1] < 120 ||
                        shotImage.pixels[at + 1] > 210 || shotImage.pixels[at + 2] > 130) {
                      continue;
                    }
                    if (x < shotImage.width / 2) ++frameLeft; else ++frameRight;
                  }
                }
              }
              const bool both = g_threshold.valid && frameLeft > 20 && frameRight > 5;
              const PlaneView view1 = planeViewOf(1, width, height);
              ThresholdFrame frame1;
              const bool frameOk = buildThresholdFrame(view1, frame1);
              report += std::string("threshold two panes: ") + (both ? "ok" : "FAILED") +
                        " (fill axial " + std::to_string(fillLeft) + ", sagittal " +
                        std::to_string(fillRight) + ", кадр " + std::to_string(frameLeft) +
                        "/" + std::to_string(frameRight) + ", hull " +
                        std::to_string(frameOk ? frame1.hull.size() : 0) + ", idx " +
                        std::to_string(view1.index) + ")\n";
              // Возвращаем состояние, каким оно было до проверки: следующие
              // тесты наследуют режимы панелей.
              setLayout(1, 1);
              g_activePane = savedActivePane;
              g_panes[0].viewMode = savedMode0;
              g_panes[1].viewMode = savedMode1;
              g_panes[0].layer = savedLayer0;
              g_panes[1].layer = savedLayer1;
              g_panes[0].mprIndex = savedMpr0;
              g_panes[1].mprIndex = savedMpr1;
              g_state.viewMode = savedStateMode;
              g_state.mprIndex = savedMprIndex;
              g_state.mprCenterPending = savedPending;
              g_allPanesDirty = true;
            }


            // Выбор режима просмотра снимает активный инструмент и обязан
            // пометить кадр грязным (иначе остаётся кэш прежнего режима).
            const auto pressButton = [&](int action) {
              for (int i = 0; i < kActionCount; ++i) {
                if (g_panelButtons[i].action != action) continue;
                const RECT rect = g_panelButtons[i].rect;
                const int bx = (rect.left + rect.right) / 2;
                const int by = (rect.top + rect.bottom) / 2;
                SendMessageW(window, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(bx, by));
                SendMessageW(window, WM_LBUTTONUP, 0, MAKELPARAM(bx, by));
                return;
              }
            };
            g_tool = kToolThresholdVoi;
            pressButton(kActionStack);
            const bool toolCleared = g_tool == kToolNone && g_state.sliceDirty;
            report += std::string("view switch clears tool: ") +
                      (toolCleared ? "ok" : "FAILED") + "\n";
            pressButton(kActionMip);
            pressButton(kActionAxial);
            const bool redrawn = g_state.viewMode == 1 && g_state.sliceDirty &&
                                 !g_state.mipMode;
            report += std::string("mip to axial redraw: ") +
                      (redrawn ? "ok" : "FAILED") + "\n";
            g_state.viewMode = 0;
            g_state.mipMode = false;
            g_state.sliceDirty = true;
            render(window);
            g_annotations.clear();
            g_threshold = ThresholdState{};
          }

          // VOI обязан быть виден во всех плоскостях: сечение считается для
          // стека и трёх MPR-плоскостей по одним и тем же мм пациента.
          int planes = 0;
          const pet::VolumeGrid ct = ctGeometry();
          double centre[3] = {0, 0, 0};
          gridCoords(ct, box.centreMm, centre);
          for (int vm = 0; vm <= 3; ++vm) {
            PlaneView view;
            view.pane = 0;
            view.area = area;
            view.viewMode = vm;
            const int fixedAxis = vm == 0 ? 2 : mprAxes(vm).fixedAxis;
            view.index = static_cast<int>(centre[fixedAxis]);
            view.scale = paneScaleOf(0, area, vm);
            double px = 0, py = 0, rx = 0, ry = 0;
            bool rectangle = false;
            if (voiCrossSection(box, view, px, py, rx, ry, rectangle) && rx > 0 && ry > 0 &&
                rectangle) {
              ++planes;
            }
          }
          report += std::string("voi visible in planes: ") +
                    (planes == 4 ? "ok" : "FAILED") + " (" + std::to_string(planes) + "/4)\n";

          // Модификатор: если система видит нажатый Shift, протяжка обязана
          // дать прямоугольник. Если не видит — это skipped, а не FAILED.
          keybd_event(VK_SHIFT, 0, 0, 0);
          const bool shiftSeen = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
          if (shiftSeen) {
            g_tool = kToolRoi;
            SendMessageW(window, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(cx - 20, cy - 20));
            g_toolDragging = false;
            const bool draftRect = g_draft.rect;
            SendMessageW(window, WM_LBUTTONUP, 0, MAKELPARAM(cx - 20, cy - 20));
            report += std::string("shift rectangle: ") + (draftRect ? "ok" : "FAILED") + "\n";
            g_tool = kToolNone;
          } else {
            report += "shift rectangle: skipped - нет состояния клавиатуры\n";
          }
          keybd_event(VK_SHIFT, 0, KEYEVENTF_KEYUP, 0);
          g_annotations.clear();
          g_state.sliceDirty = true;
          render(window);
        }
        // Протокол и снимок: файлы должны получиться и быть читаемыми.
        // Карту готовим заранее: протокол обязан зафиксировать слой наложения,
        // а не только измерения.
        {
          CreateDirectoryW(folder.c_str(), nullptr);
          const pet::VolumeGrid protocolGrid = ctGeometry();
          const std::string protocolMapPath = narrow(folder) + "/gputest-map.nii";
          std::string protocolMapError;
          const bool mapWritten = writeTestNifti(protocolMapPath, protocolGrid, 16);
          const bool mapReady = mapWritten && mapLoad(protocolMapPath, "gputest", protocolMapError);
          report += std::string("protocol map prep: ") + (mapReady ? "ok" : "FAILED") +
                    (mapReady ? "" : " - " + protocolMapError) + " (ct " +
                    std::to_string(protocolGrid.width) + "x" +
                    std::to_string(protocolGrid.height) + "x" +
                    std::to_string(protocolGrid.depth) + ")\n";
        }
        {
          wchar_t module[MAX_PATH];
          GetModuleFileNameW(nullptr, module, MAX_PATH);
          std::wstring folder(module);
          const std::size_t slash = folder.find_last_of(L"\\/");
          if (slash != std::wstring::npos) folder.resize(slash);
          folder += L"/gputest-protocol";
          g_tool = kToolRuler;
          RECT client{};
          GetClientRect(window, &client);
          const RECT area = paneRect(0, client.right - client.left, client.bottom - client.top);
          const int cx = (area.left + area.right) / 2;
          const int cy = (area.top + area.bottom) / 2;
          SendMessageW(window, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(cx - 30, cy - 20));
          SendMessageW(window, WM_MOUSEMOVE, 0, MAKELPARAM(cx + 30, cy + 20));
          SendMessageW(window, WM_LBUTTONUP, 0, MAKELPARAM(cx + 30, cy + 20));
          g_tool = kToolNone;
          // Рядом с линейкой кладём ROI: протокол обязан сохранить не только
          // средние цифры, но и распределение значений.
          {
            Annotation roi{};
            roi.pane = 0;
            roi.tool = kToolRoi;
            roi.x0 = cx - 25 - area.left;
            roi.y0 = cy - 15 - area.top;
            roi.x1 = cx + 25 - area.left;
            roi.y1 = cy + 15 - area.top;
            finishAnnotation(roi);
            g_annotations.push_back(roi);
          }
          std::wstring saved;
          std::string protocolError;
          const bool savedOk = saveProtocol(folder, saved, protocolError);
          // Файлы проверяем своим же разбором: текст непустой, PNG сходится
          // по контрольным суммам и размерам.
          bool textOk = false;
          bool pngOk = false;
          if (savedOk) {
            const std::size_t split = saved.find(L"\r\n");
            const std::wstring textPath = split == std::wstring::npos ? saved : saved.substr(0, split);
            std::FILE* file = _wfopen(textPath.c_str(), L"rb");
            if (file != nullptr) {
              std::fseek(file, 0, SEEK_END);
              const long size = std::ftell(file);
              std::fseek(file, 0, SEEK_SET);
              std::string body(static_cast<std::size_t>(std::max(size, 0L)), '\0');
              const std::size_t read = std::fread(body.data(), 1, body.size(), file);
              body.resize(read);
              std::fclose(file);
              // Ищем маркер гистограммы и хотя бы одну строку корзины: размер
              // файла сам по себе не доказывает, что распределение записано.
              const std::size_t histAt = body.find("HISTOGRAM:");
              const std::size_t binAt = histAt == std::string::npos
                                            ? std::string::npos
                                            : body.find(": ", histAt);
              const bool toolAt = body.find("(TOOL)") != std::string::npos;
              const bool mapAt = body.find("(MAP)") != std::string::npos;
              textOk = size > 40 && histAt != std::string::npos &&
                       binAt != std::string::npos && binAt > histAt && toolAt && mapAt;
            }
            if (split != std::wstring::npos) {
              int pngWidth = 0;
              int pngHeight = 0;
              std::vector<std::uint8_t> pixels;
              std::string pngError;
              pngOk = pet::readPngRgba(narrow(saved.substr(split + 2)), pngWidth, pngHeight,
                                       pixels, pngError) &&
                      pngWidth > 100 && pngHeight > 100 && !pixels.empty();
            }
          }
          report += std::string("protocol export: ") +
                    (!savedOk ? "FAILED - " + protocolError : (textOk ? "ok" : "FAILED - пусто")) +
                    "\n";
          report += std::string("png export: ") + (pngOk ? "ok" : "FAILED") + "\n";
          mapClear();  // слой карты перекрыл бы пиксели следующих проверок
          g_tool = kToolNone;
          g_annotations.clear();
          g_state.sliceDirty = true;
          render(window);
        }
        report += std::string("suv roi label: ") + state + " (" +
                  (g_annotations.empty() ? std::string("<none>")
                                         : narrow(g_annotations.back().text)) + ")\n";
        g_tool = kToolNone;
        g_annotations.clear();
        g_state.sliceDirty = true;
        render(window);
      }
    } else {
      report += "fusion: failed - " + fusionError + "\n";
    }
  }

  // --- Управление 3D и фьюжн в реформате ----------------------------------
  // Проверяем не только состояние, но и кадры: слой, окно и карта обязаны
  // менять пиксели, а не только подпись на панели.
  {
    auto grabTrace = [&](FloatImage& image) {
      std::string ignore;
      if (!dispatchTrace(g_state.viewMode == 5 ? 1 : 0, ignore)) return false;
      return readFloat4Texture(g_state.traceTexture, image);
    };
    auto floatDifference = [](const FloatImage& a, const FloatImage& b) {
      if (a.values.empty() || a.values.size() != b.values.size()) return 0.0;
      double sum = 0.0;
      for (std::size_t i = 0; i < a.values.size(); ++i) {
        sum += std::fabs(static_cast<double>(a.values[i]) - b.values[i]);
      }
      return sum / static_cast<double>(a.values.size());
    };
    // Плоскости MPR могут быть разного размера: сравниваем общую область.
    auto byteDifference = [](const ByteImage& a, const ByteImage& b) {
      if (a.pixels.empty() || b.pixels.empty() || a.width <= 0 || b.width <= 0) return 0.0;
      const int width = std::min(a.width, b.width);
      const int height = std::min(a.height, b.height);
      double sum = 0.0;
      int count = 0;
      for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
          const std::size_t ia = (static_cast<std::size_t>(y) * a.width + x) * 4;
          const std::size_t ib = (static_cast<std::size_t>(y) * b.width + x) * 4;
          for (int c = 0; c < 3; ++c) {
            sum += std::fabs(static_cast<double>(a.pixels[ia + c]) - b.pixels[ib + c]);
          }
          ++count;
        }
      }
      return count > 0 ? sum / (static_cast<double>(count) * 3.0) : 0.0;
    };
    auto colouredFraction = [](const ByteImage& a) {
      if (a.pixels.empty()) return 0.0;
      int coloured = 0;
      const int count = a.width * a.height;
      for (int i = 0; i < count; ++i) {
        const std::size_t index = static_cast<std::size_t>(i) * 4;
        const int r = a.pixels[index], g = a.pixels[index + 1], b = a.pixels[index + 2];
        if (std::abs(r - g) > 20 || std::abs(g - b) > 20) ++coloured;
      }
      return static_cast<double>(coloured) / std::max(count, 1);
    };
    auto line = [&](const char* name, bool ok, double difference) {
      char buffer[256];
      std::snprintf(buffer, sizeof(buffer), "%s: %s (diff %.4f)\n", name,
                    ok ? "ok" : "FAILED", difference);
      report += buffer;
    };

    // MIP: толщина слоя меняет проекцию.
    g_state.viewMode = 4;
    g_state.mipMode = true;
    g_state.fusionVisible = false;
    g_state.map = pet::ColourMap::Gray;
    g_state.mipYaw = 25.0;
    g_state.mipPitch = 15.0;
    g_state.mipZoom = 1.0;
    g_state.mipSlabOffsetMm = 0.0;
    g_state.mipSlabMm = 1.0;
    FloatImage thin, thick;
    const bool thinOk = grabTrace(thin);
    g_state.mipSlabMm = 400.0;
    const bool thickOk = grabTrace(thick);
    const double slabDiff = floatDifference(thin, thick);
    line("mip slab", thinOk && thickOk && slabDiff > 0.002, slabDiff);

    // Сдвиг слоя: тонкий слой в другом месте объёма даёт другой кадр.
    g_state.mipSlabMm = 4.0;
    FloatImage nearSlab, farSlab;
    g_state.mipSlabOffsetMm = -60.0;
    const bool nearOk = grabTrace(nearSlab);
    g_state.mipSlabOffsetMm = 60.0;
    const bool farOk = grabTrace(farSlab);
    const double offsetDiff = floatDifference(nearSlab, farSlab);
    // На фикстуре все срезы одинаковые, поэтому сдвиг слоя не обязан менять
    // пиксели: проверяем, что он доезжает до констант шейдера. Попиксельную
    // разницу на объёме с градиентом проверяет trace_shader_test на WARP.
    pet_shader::TraceVolume traceVolume;
    traceVolume.width = g_state.volumeWidth;
    traceVolume.height = g_state.volumeHeight;
    traceVolume.depth = g_state.volumeDepth;
    traceVolume.spacingX = g_state.series.columnSpacing > 0.0 ? g_state.series.columnSpacing : 1.0;
    traceVolume.spacingY = g_state.series.pixelSpacing > 0.0 ? g_state.series.pixelSpacing : 1.0;
    traceVolume.spacingZ = sliceSpacingMm();
    for (int i = 0; i < 3; ++i) {
      traceVolume.rowDirection[i] = g_state.series.rowDirection[i];
      traceVolume.columnDirection[i] = g_state.series.columnDirection[i];
      traceVolume.normalDirection[i] = g_state.series.normalDirection[i];
    }
    pet_shader::TraceView slabView;
    slabView.width = 64;
    slabView.height = 64;
    slabView.mode = 0;
    slabView.slabMm = 4.0;
    slabView.slabOffsetMm = 60.0;
    pet_shader::TraceParams slabParams{};
    const bool offsetInShader =
        pet_shader::buildTraceParams(traceVolume, slabView, slabParams) &&
        std::fabs(slabParams.extra[1] - 4.0f) < 0.01f &&
        std::fabs(slabParams.extra[2] - 60.0f) < 0.01f;
    line("mip slab offset", nearOk && farOk && offsetInShader, offsetDiff);
    g_state.mipSlabMm = 12.0;
    g_state.mipSlabOffsetMm = 0.0;

    // VR: окно и карта обязаны менять объёмную картинку.
    g_state.viewMode = 5;
    g_state.windowWidth = 100.0f;
    g_state.windowLevel = 0.0f;
    FloatImage narrow, wide, greyVr, rainbowVr;
    const bool narrowOk = grabTrace(narrow);
    g_state.windowWidth = 10000.0f;
    const bool wideOk = grabTrace(wide);
    const double windowDiff = floatDifference(narrow, wide);
    line("vr window", narrowOk && wideOk && windowDiff > 0.002, windowDiff);
    g_state.windowWidth = 1000.0f;
    // VR красит объём пресетом передаточной функции, а не картой Gray/Rainbow:
    // extra.x у режима VR — номер пресета. Смена пресета обязана менять кадр.
    const int savedPreset = g_vol3d.vrPreset;
    g_vol3d.vrPreset = 0;
    const bool greyOk = grabTrace(greyVr);
    g_vol3d.vrPreset = 2;
    const bool rainbowOk = grabTrace(rainbowVr);
    g_vol3d.vrPreset = savedPreset;
    const double mapDiff = floatDifference(greyVr, rainbowVr);
    line("vr colour map", greyOk && rainbowOk && mapDiff > 0.002, mapDiff);

    // Колесо с модификаторами: MIP листает слой, Shift — толщина,
    // Ctrl — зум; VR — окно/прозрачность.
    g_state.viewMode = 4;
    g_state.mipSlabMm = 12.0;
    g_state.mipSlabOffsetMm = 0.0;
    g_state.mipZoom = 1.0;
    SendMessageW(window, WM_MOUSEWHEEL, MAKEWPARAM(MK_LBUTTON, 120), MAKELPARAM(200, 200));
    const bool slabScrolled = g_state.mipSlabOffsetMm != 0.0;
    SendMessageW(window, WM_MOUSEWHEEL, MAKEWPARAM(MK_SHIFT, 120), MAKELPARAM(200, 200));
    const bool slabGrew = g_state.mipSlabMm > 12.0;
    SendMessageW(window, WM_MOUSEWHEEL, MAKEWPARAM(MK_CONTROL, 120), MAKELPARAM(200, 200));
    const bool mipZoomed = g_state.mipZoom > 1.0;
    g_state.viewMode = 5;
    g_state.windowWidth = 1000.0f;
    g_state.vrOpacity = 0.8;
    SendMessageW(window, WM_MOUSEWHEEL, MAKEWPARAM(MK_CONTROL, 120), MAKELPARAM(200, 200));
    const bool vrWindowGrew = g_state.windowWidth > 1000.0f;
    SendMessageW(window, WM_MOUSEWHEEL, MAKEWPARAM(MK_SHIFT, 120), MAKELPARAM(200, 200));
    const bool opacityGrew = g_state.vrOpacity > 0.8;
    report += std::string("wheel mip scroll/thickness/zoom: ") +
              (slabGrew && slabScrolled && mipZoomed ? "ok" : "FAILED") + "\n";
    report += std::string("wheel vr window/opacity: ") +
              (vrWindowGrew && opacityGrew ? "ok" : "FAILED") + "\n";

    // Фьюжн в плоскостях MPR и смена карты ПЭТ-слоя.
    if (g_state.fusionLoaded) {
      g_state.mipMode = false;
      g_state.traceDisplay = false;
      g_state.fusionVisible = true;
      g_state.map = pet::ColourMap::HotIron;
      g_state.sliceIndex = middle;

      g_state.viewMode = 0;
      g_state.sliceDirty = true;
      render(window);
      ByteImage stackFused;
      const bool stackOk = readRgbaTexture(g_state.colourTexture, stackFused);

      g_state.viewMode = 2;   // корональная
      g_state.mprIndex = mprSliceCount() / 2;
      g_state.sliceDirty = true;
      render(window);
      ByteImage coronal;
      const bool coronalOk = readRgbaTexture(g_state.colourTexture, coronal);
      const MprAxes axes = mprAxes(2);
      const bool planeSize = coronal.width == axisSize(axes.u.axis) &&
                             coronal.height == axisSize(axes.v.axis);
      const double reformDiff = byteDifference(stackFused, coronal);
      line("fusion mpr coronal", stackOk && coronalOk && g_state.fusionDisplay && planeSize &&
                                     reformDiff > 0.5, reformDiff);
      {
        char buffer[256];
        std::snprintf(buffer, sizeof(buffer),
                      "  planes: stack %dx%d, coronal %dx%d (want %dx%d), colour %.3f\n",
                      stackFused.width, stackFused.height, coronal.width, coronal.height,
                      axisSize(axes.u.axis), axisSize(axes.v.axis), colouredFraction(coronal));
        report += buffer;
      }

      g_state.map = pet::ColourMap::Rainbow;
      g_state.sliceDirty = true;
      render(window);
      ByteImage rainbowPlane;
      const bool rainbowPlaneOk = readRgbaTexture(g_state.colourTexture, rainbowPlane);
      const double fusionMapDiff = byteDifference(coronal, rainbowPlane);
      line("fusion colour map", rainbowPlaneOk && fusionMapDiff > 0.5, fusionMapDiff);
      {
        char buffer[256];
        std::snprintf(buffer, sizeof(buffer),
                      "  pet colours: hot iron %.3f, rainbow %.3f, read %d, error %s\n",
                      colouredFraction(coronal), colouredFraction(rainbowPlane),
                      rainbowPlaneOk ? 1 : 0, g_state.error.c_str());
        report += buffer;
      }

      g_state.viewMode = 3;   // сагиттальная
      g_state.map = pet::ColourMap::HotIron;
      g_state.mprIndex = mprSliceCount() / 2;
      g_state.sliceDirty = true;
      render(window);
      ByteImage sagittal;
      const bool sagittalOk = readRgbaTexture(g_state.colourTexture, sagittal);
      const MprAxes sagAxes = mprAxes(3);
      const bool sagSize = sagittal.width == axisSize(sagAxes.u.axis) &&
                           sagittal.height == axisSize(sagAxes.v.axis);
      line("fusion mpr sagittal", sagittalOk && g_state.fusionDisplay && sagSize,
           byteDifference(coronal, sagittal));

      // Отдельное окно 3D MPR должно подхватить включённый фьюжн ПЭТ.
      g_state.fusionVisible = true;
      g_state.map = pet::ColourMap::HotIron;
      const bool opened3d = mpr3d::open(window);
      line("fusion 3d mpr", opened3d && mpr3d::g.window != nullptr && mpr3d::g.fusion, mpr3d::g.fusion ? 1.0 : 0.0);

      g_state.viewMode = 0;
      g_state.fusionVisible = false;
      g_state.map = pet::ColourMap::Gray;
    }
    g_state.mipMode = false;
    g_state.viewMode = 0;
    g_state.sliceDirty = true;
  }

  // --- Проверка мыши ------------------------------------------------------
  // Окно скрыто, но сообщения доставляются напрямую, поэтому логику
  // перетаскивания можно проверить без живого пользователя.
  {
    g_state.viewMode = 0;
    g_state.mipMode = false;
    g_state.fusionVisible = false;
    g_state.sliceIndex = std::min(4, std::max(0, g_state.sliceCount - 1));
    g_state.windowWidth = 400.0f;
    g_state.windowLevel = 40.0f;
    const float beforeWidth = g_state.windowWidth;
    const float beforeLevel = g_state.windowLevel;
    // Окно/уровень — средняя кнопка; правая в кадре меняет масштаб.
    SendMessageW(window, WM_MBUTTONDOWN, MK_MBUTTON, MAKELPARAM(100, 100));
    SendMessageW(window, WM_MOUSEMOVE, MK_MBUTTON, MAKELPARAM(320, 180));
    SendMessageW(window, WM_MBUTTONUP, 0, MAKELPARAM(320, 180));
    const bool widthGrew = g_state.windowWidth > beforeWidth * 1.5f;
    const bool levelMoved = std::fabs(g_state.windowLevel - beforeLevel) > 1.0f;
    char line[256];
    std::snprintf(line, sizeof(line),
                  "mouse window/level: %s (width %.0f -> %.0f, level %.0f -> %.0f)\n",
                  widthGrew && levelMoved ? "ok" : "FAILED", beforeWidth, g_state.windowWidth,
                  beforeLevel, g_state.windowLevel);
    report += line;

    const int beforeSlice = g_state.sliceIndex;
    SendMessageW(window, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(100, 100));
    SendMessageW(window, WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(100, 220));
    SendMessageW(window, WM_LBUTTONUP, 0, MAKELPARAM(100, 220));
    const bool sliceMoved = g_state.sliceIndex != beforeSlice;
    std::snprintf(line, sizeof(line), "mouse slice drag: %s (%d -> %d)\n",
                  sliceMoved ? "ok" : "FAILED", beforeSlice, g_state.sliceIndex);
    report += line;

    // В 3D левая кнопка должна крутить камеру, а не листать срезы.
    g_state.viewMode = 4;
    g_state.mipMode = true;
    g_state.mipYaw = 10.0;
    g_state.mipPitch = 0.0;
    SendMessageW(window, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(200, 200));
    SendMessageW(window, WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(320, 160));
    SendMessageW(window, WM_LBUTTONUP, 0, MAKELPARAM(320, 160));
    const bool yawMoved = g_state.mipYaw > 40.0;
    const bool pitchMoved = g_state.mipPitch > 5.0;
    std::snprintf(line, sizeof(line), "mouse orbit: %s (yaw %.0f, pitch %.0f)\n",
                  yawMoved && pitchMoved ? "ok" : "FAILED", g_state.mipYaw, g_state.mipPitch);
    report += line;
    g_state.mipMode = false;
    g_state.viewMode = 0;
    g_state.orbitDragging = false;
  }

  // --- Проверка кнопок панели --------------------------------------------
  // Координаты кнопок считаются в buildPanel, поэтому сначала рисуем кадр.
  // «ПЭТ» и «Открыть…» пропускаем: они открывают системный диалог, а тест
  // должен завершаться сам.
  {
    g_state.viewMode = 0;
    g_state.mipMode = false;
    g_state.fusionVisible = false;
    g_state.map = pet::ColourMap::Gray;
    g_state.sliceDirty = true;
    render(window);

    const bool surface = g_state.panelTexture && g_state.panelBits &&
                         !g_state.panelSignature.empty();
    report += std::string("panel surface: ") + (surface ? "ok" : "FAILED") + "\n";

    struct Expect {
      int action;
      const char* name;
    };
    const Expect expectations[] = {
        {kActionAxial, "axial"},   {kActionCoronal, "coronal"}, {kActionSagittal, "sagittal"},
        {kActionMip, "mip"},       {kActionVr, "vr"},           {kActionStack, "stack"},
        {kActionMap, "map"},       {kActionAutoWindow, "window"},
    };

    auto clickButton = [&](int action) {
      for (int i = 0; i < kActionCount; ++i) {
        if (g_panelButtons[i].action != action) continue;
        const RECT rect = g_panelButtons[i].rect;
        const int x = (rect.left + rect.right) / 2;
        const int y = (rect.top + rect.bottom) / 2;
        SendMessageW(window, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(x, y));
        SendMessageW(window, WM_LBUTTONUP, 0, MAKELPARAM(x, y));
        return true;
      }
      return false;
    };

    for (const Expect& expectation : expectations) {
      const bool clicked = clickButton(expectation.action);
      bool ok = false;
      switch (expectation.action) {
        case kActionAxial:
          ok = g_state.viewMode == 1;
          break;
        case kActionCoronal:
          ok = g_state.viewMode == 2;
          break;
        case kActionSagittal:
          ok = g_state.viewMode == 3;
          break;
        case kActionMip:
          ok = mpr3d::g.window != nullptr;
          break;
        case kActionVr:
          ok = g_state.viewMode == 5 && g_state.mipMode;
          break;
        case kActionStack:
          ok = g_state.viewMode == 0 && !g_state.mipMode;
          break;
        case kActionMap:
          ok = g_state.map != pet::ColourMap::Gray;
          break;
        case kActionAutoWindow:
          ok = g_state.windowAuto;
          break;
        default:
          break;
      }
      std::string line = std::string("panel button ") + expectation.name + ": ";
      line += (clicked && ok) ? "ok" : "FAILED";
      if (!clicked) line += " (no rect)";
      line += "\n";
      report += line;
      // Возврат в исходный режим, чтобы следующий клик проверялся с чистого листа.
      g_state.viewMode = 0;
      g_state.mipMode = false;
      g_state.map = pet::ColourMap::Gray;
      g_state.sliceDirty = true;
      render(window);
    }

    // Кнопка VR открывает вкладку «3D» и прячет список серий. Дальше проверки
    // идут во вкладке «Просмотр», как у пользователя после закрытия 3D.
    if (findWorkspaceTab(L"3d") >= 0) closeVol3dWorkspace();
    if (g_activeTab != 0) switchWorkspaceTab(0);
    g_vol3d.visible = false;
    if (mpr3d::g.window) DestroyWindow(mpr3d::g.window);
    g_seriesPanel.visible = true;
    setLayout(1, 1);
    g_activePane = 0;
    g_state.viewMode = 0;
    g_state.mipMode = false;
    g_state.sliceDirty = true;
    render(window);

    // --- Многооконность и измерения ---------------------------------------
    {
      setLayout(1, 1);
      g_activePane = 0;
      g_tool = kToolNone;
      g_annotations.clear();
      g_state.sliceDirty = true;
      render(window);

      clickButton(kActionLayout);   // всплывающая сетка
      int rows = 0, cols = 0;
      const RECT gridCell = g_layoutPopup.cells[4];
      layoutPopupHit((gridCell.left + gridCell.right) / 2,
                     (gridCell.top + gridCell.bottom) / 2, rows, cols);
      setLayout(2, 2);
      g_layoutPopup.visible = false;
      const bool fourPanes = g_layout == 4;
      render(window);
      const bool overlayReady = g_state.overlayTexture && g_state.frameTexture;
      report += std::string("layout four panes: ") + (fourPanes ? "ok" : "FAILED") + "\n";
      report += std::string("layout frame cache: ") + (overlayReady ? "ok" : "FAILED") + "\n";

      // Покойный кадр берётся из кэша: он обязан хранить изображение, а не чёрное поле.
      setLayout(1, 1);
      g_activePane = 0;
      g_state.viewMode = 0;
      g_state.mipMode = false;
      g_state.sliceDirty = true;
      render(window);   // грязный кадр + заполнение кэша
      render(window);   // кадр из кэша
      report += std::string("frame cache keeps image: ") +
                (frameCacheHasImage() ? "ok" : "FAILED") + "\n";
      setLayout(2, 2);   // та же раскладка для проверки выбора панели
      render(window);

      // Клик в правую верхнюю четверть выбирает панель 1.
      RECT client{};
      GetClientRect(window, &client);
      const RECT second = paneRect(1, client.right - client.left, client.bottom - client.top);
      const int clickX = (second.left + second.right) / 2;
      const int clickY = (second.top + second.bottom) / 2;
      SendMessageW(window, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(clickX, clickY));
      SendMessageW(window, WM_LBUTTONUP, 0, MAKELPARAM(clickX, clickY));
      const bool paneSelected = g_activePane == 1;
      clickButton(kActionMip);
      render(window);
      // MIP открывает отдельное окно 3D MPR и не переводит панель в viewMode 4.
      const bool independent = paneSelected && mpr3d::g.window != nullptr &&
                               g_panes[0].viewMode == 0 && g_panes[1].viewMode == 0;
      report += std::string("layout pane selection: ") + (paneSelected ? "ok" : "FAILED") + "\n";
      report += std::string("layout pane modes: ") + (independent ? "ok" : "FAILED") + "\n";
      if (mpr3d::g.window) DestroyWindow(mpr3d::g.window);

      // Ввод идёт в панель под курсором. Панель 0 — MIP, панель 1 — стек:
      // клик по панели 1 с последующей протяжкой должен листать её срезы,
      // а не крутить камеру и не переводить панель 1 в MIP.
      {
        setLayout(1, 2);
        // Новое окно раскладки пустое, пока в него не положили серию.
        // Для проверки ввода обе панели показывают уже открытую серию.
        g_panes[0].layer = -1;
        g_panes[1].layer = -1;
        g_activePane = 0;
        g_panes[0].viewMode = 4;
        g_panes[0].mipMode = true;
        g_panes[1].viewMode = 0;
        g_panes[1].mipMode = false;
        g_panes[1].sliceIndex = 5;
        g_state.viewMode = 4;
        g_state.mipMode = true;
        g_state.sliceDirty = true;
        render(window);
        GetClientRect(window, &client);
        const RECT stackPane = paneRect(1, client.right - client.left, client.bottom - client.top);
        const int sx = (stackPane.left + stackPane.right) / 2;
        const int sy = (stackPane.top + stackPane.bottom) / 2;
        SendMessageW(window, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(sx, sy));
        SendMessageW(window, WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(sx, sy + 36));
        SendMessageW(window, WM_LBUTTONUP, 0, MAKELPARAM(sx, sy + 36));
        render(window);
        const bool stackKept = g_panes[1].viewMode == 0 && !g_panes[1].mipMode;
        const bool mipKept = g_panes[0].viewMode == 4 && g_panes[0].mipMode;
        const bool scrolled = g_panes[1].sliceIndex != 5;
        report += std::string("pane click keeps mode: ") + (stackKept ? "ok" : "FAILED") + "\n";
        report += std::string("pane click keeps neighbour: ") + (mipKept ? "ok" : "FAILED") + "\n";
        report += std::string("pane click scrolls stack: ") + (scrolled ? "ok" : "FAILED") +
                  " (" + std::to_string(g_panes[1].sliceIndex) + ")\n";

        // Колесо над неактивной панелью листает именно её срез.
        setLayout(1, 2);
        g_panes[0].layer = -1;
        g_panes[1].layer = -1;
        g_activePane = 0;
        g_panes[0].viewMode = 0;
        g_panes[0].mipMode = false;
        g_panes[0].sliceIndex = 5;
        g_panes[1].viewMode = 0;
        g_panes[1].mipMode = false;
        g_panes[1].sliceIndex = 5;
        g_state.viewMode = 0;
        g_state.mipMode = false;
        g_state.sliceIndex = 5;
        g_state.sliceDirty = true;
        render(window);
        GetClientRect(window, &client);
        const RECT wheelPane = paneRect(1, client.right - client.left, client.bottom - client.top);
        POINT wheelPoint{(wheelPane.left + wheelPane.right) / 2,
                         (wheelPane.top + wheelPane.bottom) / 2};
        ClientToScreen(window, &wheelPoint);
        const int wheelSync = g_syncMode;
        g_syncMode = 0;
        SendMessageW(window, WM_MOUSEWHEEL, MAKEWPARAM(0, WHEEL_DELTA),
                     MAKELPARAM(wheelPoint.x, wheelPoint.y));
        g_syncMode = wheelSync;
        render(window);
        const bool wheelHovered = g_panes[1].sliceIndex != 5 && g_panes[0].sliceIndex == 5;
        report += std::string("pane wheel targets hovered: ") +
                  (wheelHovered ? "ok" : "FAILED") + " (" +
                  std::to_string(g_panes[0].sliceIndex) + " / " +
                  std::to_string(g_panes[1].sliceIndex) + ")\n";
      }

      // Пиксельная проверка: в двух панелях должны быть разные картинки,
      // а не одна и та же текстура, растянутая на всё окно.
      setLayout(1, 2);
      g_panes[0].layer = -1;
      g_panes[1].layer = -1;
      g_activePane = 0;
      // Панели задаём явно: проверка не должна зависеть от того, что осталось
      // от предыдущих тестов, иначе сравниваются две одинаковые картинки.
      g_panes[0].viewMode = 0;
      g_panes[0].mipMode = false;
      g_panes[1].viewMode = 4;
      g_panes[1].mipMode = true;
      // render() сохраняет глобальное состояние в активную панель, поэтому
      // сбрасывать надо именно его: иначе обе панели останутся в MIP.
      g_state.viewMode = 0;
      g_state.mipMode = false;
      g_state.fusionVisible = false;
      g_state.traceDisplay = false;
      g_state.displayMip = false;
      g_state.fusionDisplay = false;
      g_state.sliceIsColour = false;
      g_state.sliceDirty = true;
      render(window);
      ByteImage panes;
      GetClientRect(window, &client);
      const int frameWidth = static_cast<int>(client.right - client.left);
      const int frameHeight = static_cast<int>(client.bottom - client.top);
      double paneDiff = 0.0;
      if (renderFrameToImage(window, frameWidth, frameHeight, panes) && panes.width > 4) {
        const int half = panes.width / 2;
        double sum = 0.0;
        int count = 0;
        for (int y = kPanelHeight + 20; y < panes.height - 20; y += 4) {
          for (int x = 20; x < half - 20; x += 4) {
            const std::size_t a = (static_cast<std::size_t>(y) * panes.width + x) * 4;
            const std::size_t b = (static_cast<std::size_t>(y) * panes.width + half + x) * 4;
            if (b + 2 >= panes.pixels.size()) continue;
            for (int c = 0; c < 3; ++c) {
              sum += std::fabs(static_cast<double>(panes.pixels[a + c]) -
                               static_cast<double>(panes.pixels[b + c]));
            }
            ++count;
          }
        }
        paneDiff = count > 0 ? sum / (static_cast<double>(count) * 3.0) : 0.0;
      }
      auto panePixel = [&](int x, int y) {
        const std::size_t index =
            (static_cast<std::size_t>(y) * static_cast<std::size_t>(panes.width) + x) * 4;
        if (index + 2 >= panes.pixels.size()) return std::string("<out>");
        return std::to_string(panes.pixels[index]) + "," +
               std::to_string(panes.pixels[index + 1]) + "," +
               std::to_string(panes.pixels[index + 2]);
      };
      if (!panes.pixels.empty()) {
        writeBmp(folder + L"/gputest-panes.bmp", panes.width, panes.height, panes.pixels);
        report += "pane frame samples: " + panePixel(40, 100) + " / " +
                  panePixel(3 * panes.width / 4, 100) + " / " +
                  panePixel(40, panes.height - 60) + " / " +
                  panePixel(3 * panes.width / 4, panes.height - 60) + "\n";
      }
      report += std::string("layout pane images: ") +
                (paneDiff > 1.0 ? "ok" : "FAILED") + " (diff " +
                std::to_string(paneDiff) + ", size " + std::to_string(panes.width) + "x" +
                std::to_string(panes.height) + ", left " +
                panePixel(panes.width / 4, panes.height / 2) + ", right " +
                panePixel(3 * panes.width / 4, panes.height / 2) + ")\n";

      // Инструменты: у каждой аннотации должна появиться подпись с числом.
      struct ToolCheck {
        int action;
        const char* name;
        const wchar_t* marker;
      };
      const ToolCheck tools[] = {{kActionRuler, "ruler", L"мм"},
                                 {kActionRoi, "roi", L"ср"},
                                 {kActionVoi, "voi", L"см³"}};
      setLayout(1, 1);
      g_activePane = 0;
      // Возвращаем именно глобальное состояние: render сначала сохраняет его
      // в активную панель, поэтому сброс одного g_panes[0] ничего не даёт.
      g_state.viewMode = 0;
      g_state.mipMode = false;
      g_state.fusionVisible = false;
      g_state.traceDisplay = false;
      g_state.displayMip = false;
      g_state.fusionDisplay = false;
      g_state.sliceIsColour = false;
      g_tool = kToolNone;
      g_state.sliceDirty = true;
      render(window);
      GetClientRect(window, &client);
      const RECT area = paneRect(0, client.right - client.left, client.bottom - client.top);
      for (const ToolCheck& check : tools) {
        const MeasureTool tool = check.name == std::string("ruler") ? kToolRuler
                                : check.name == std::string("roi") ? kToolRoi : kToolVoi;
        setMeasurementTool(tool);
        SendMessageW(window, WM_LBUTTONDOWN, MK_LBUTTON,
                     MAKELPARAM(area.left + 60, area.top + 60));
        SendMessageW(window, WM_MOUSEMOVE, 0, MAKELPARAM(area.left + 160, area.top + 120));
        SendMessageW(window, WM_LBUTTONUP, 0, MAKELPARAM(area.left + 160, area.top + 120));
        const bool hasLabel = !g_annotations.empty() &&
                              g_annotations.back().text.find(check.marker) != std::wstring::npos;
        report += std::string("tool ") + check.name + ": " +
                  (hasLabel ? "ok" : "FAILED") + " (" +
                  (g_annotations.empty() ? std::string("<none>")
                                         : narrow(g_annotations.back().text)) + ")\n";
        setMeasurementTool(tool);   // выключить инструмент
      }
      report += std::string("overlay surface: ") +
                (g_state.overlayTexture ? "ok" : "FAILED") + "\n";
      g_annotations.clear();
      setLayout(1, 1);
      g_activePane = 0;
      g_state.sliceDirty = true;
      render(window);
    }


    // --- Панель серий (в духе RadiAnt) ------------------------------------
    {
      setLayout(1, 1);
      g_activePane = 0;
      g_state.viewMode = 0;
      g_state.mipMode = false;
      g_state.sliceDirty = true;
      const bool listed = refreshSeriesList(seriesPath);
      for (std::size_t i = 0; i < g_seriesPanel.records.size() + 1; ++i) tickSeriesThumbs();
      render(window);
      const std::size_t count = g_seriesPanel.records.size();
      int drawnRows = 0;
      std::size_t thumbs = 0;
      for (std::size_t i = 0; i < g_seriesPanel.rows.size(); ++i) {
        const RECT row = g_seriesPanel.rows[i];
        if (row.right > row.left && row.bottom > row.top) ++drawnRows;
        if (i < g_seriesPanel.thumbs.size() && !g_seriesPanel.thumbs[i].empty()) ++thumbs;
      }
      const std::string countText = std::to_string(count);
      report += std::string("series panel list: ") +
                (listed && count > 0 && g_seriesPanel.visible ? "ok" : "FAILED") + " (" +
                countText + ", root " + g_seriesPanel.root + ")\n";
      report += std::string("series panel rows: ") +
                (drawnRows > 0 && drawnRows <= static_cast<int>(count) ? "ok" : "FAILED") +
                " (" + std::to_string(drawnRows) + ")\n";
      report += std::string("series panel thumb: ") +
                (thumbs > 0 ? "ok" : "FAILED") + " (" + std::to_string(thumbs) + ")\n";

      // Клик по строке открывает нужную серию, а не «самую большую» в папке.
      if (drawnRows > 0 && !g_seriesPanel.records.empty()) {
        const int index = g_seriesPanel.scroll;
        const std::string wanted = g_seriesPanel.records[static_cast<std::size_t>(index)].uid;
        const RECT row = g_seriesPanel.rows[static_cast<std::size_t>(index)];
        POINT point{(row.left + row.right) / 2, (row.top + row.bottom) / 2};
        SendMessageW(window, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(point.x, point.y));
        SendMessageW(window, WM_LBUTTONUP, 0, MAKELPARAM(point.x, point.y));
        render(window);
        const bool opened = wanted.empty() ||
                            (g_state.series.seriesInstanceUid == wanted &&
                             g_seriesPanel.selected == index);
        report += std::string("series panel click opens: ") + (opened ? "ok" : "FAILED") +
                  " (" + g_state.series.seriesInstanceUid + ", want " + wanted + ")\n";
      } else {
        report += "series panel click opens: FAILED (no rows)\n";
      }

      // ПКМ по строке подключает серию поверх (фьюжн).
      if (drawnRows > 0 && g_seriesPanel.scroll < static_cast<int>(count)) {
        const int index = g_seriesPanel.scroll;
        const std::string wanted = g_seriesPanel.records[static_cast<std::size_t>(index)].uid;
        const RECT row = g_seriesPanel.rows[static_cast<std::size_t>(index)];
        POINT point{(row.left + row.right) / 2, (row.top + row.bottom) / 2};
        SendMessageW(window, WM_RBUTTONDOWN, MK_RBUTTON, MAKELPARAM(point.x, point.y));
        render(window);
        const bool fused = g_state.fusionLoaded && g_seriesPanel.fusion == index &&
                           (wanted.empty() || g_state.fusionSeries.seriesInstanceUid == wanted);
        report += std::string("series panel right click fuses: ") +
                  (fused ? "ok" : "FAILED") + " (" +
                  g_state.fusionSeries.seriesInstanceUid + ")\n";
      } else {
        report += "series panel right click fuses: FAILED (no rows)\n";
      }

      // Перетаскивание строки на кадр тоже подключает серию поверх.
      if (drawnRows > 0 && g_seriesPanel.scroll < static_cast<int>(count)) {
        const int index = g_seriesPanel.scroll;
        const RECT row = g_seriesPanel.rows[static_cast<std::size_t>(index)];
        POINT start{(row.left + row.right) / 2, (row.top + row.bottom) / 2};
        RECT area{};
        GetClientRect(window, &area);
        POINT drop{(area.right - area.left) * 3 / 4, (area.bottom - area.top) / 2};
        g_state.fusionLoaded = false;
        g_seriesPanel.fusion = -1;
        SendMessageW(window, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(start.x, start.y));
        SendMessageW(window, WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(drop.x, drop.y));
        SendMessageW(window, WM_LBUTTONUP, 0, MAKELPARAM(drop.x, drop.y));
        render(window);
        // Перетаскивание на кадр теперь ЗАМЕНЯЕТ серию (фьюжн — только ПКМ).
        const bool opened = g_state.series.seriesInstanceUid ==
                            g_seriesPanel.records[static_cast<std::size_t>(index)].uid;
        report += std::string("series panel drag opens: ") + (opened ? "ok" : "FAILED") +
                  " (index " + std::to_string(index) + ")\n";
      } else {
        report += "series panel drag fuses: FAILED (no rows)\n";
      }

      const bool before = g_seriesPanel.visible;
      // S теперь включает сферический VOI; список серий переключает кнопка панели.
      performAction(kActionSeries);
      render(window);
      const bool toggled = g_seriesPanel.visible != before;
      performAction(kActionSeries);
      render(window);
      report += std::string("series panel toggle: ") + (toggled ? "ok" : "FAILED") +
                " (back " + (g_seriesPanel.visible == before ? "ok" : "FAILED") + ")\n";
    }

    // --- Интерактивность: колесо, раскладка, VOI, ПАКС --------------------
    {
      RECT uiClient{};
      GetClientRect(window, &uiClient);
      const int uiWidth = uiClient.right - uiClient.left;
      const int uiHeight = uiClient.bottom - uiClient.top;
      setLayout(1, 1);
      g_activePane = 0;
      g_tool = kToolNone;
      g_annotations.clear();
      g_threshold = ThresholdState{};
      g_state.viewMode = 1;          // аксиальный реформат
      g_state.mipMode = false;
      g_state.mprIndex = mprSliceCount() / 2;
      g_state.sliceDirty = true;
      render(window);
      const int beforeWheel = g_state.mprIndex;
      const RECT area = paneRect(0, uiWidth, uiHeight);
      POINT wheelPoint{(area.left + area.right) / 2, (area.top + area.bottom) / 2};
      ClientToScreen(window, &wheelPoint);
      SendMessageW(window, WM_MOUSEWHEEL, MAKEWPARAM(0, WHEEL_DELTA),
                   MAKELPARAM(wheelPoint.x, wheelPoint.y));
      const bool wheelOk = g_state.mprIndex != beforeWheel && g_state.sliceDirty;
      report += std::string("wheel in MPR redraws: ") + (wheelOk ? "ok" : "FAILED") +
                " (" + std::to_string(beforeWheel) + " -> " +
                std::to_string(g_state.mprIndex) + ")\n";

      // «Стек» при активном VOI не должен возвращать T1 в исходный вид.
      g_state.viewMode = 1;
      g_tool = kToolVoi;
      performAction(kActionStack);
      const bool stackKeepsView = g_state.viewMode == 1 && g_tool == kToolNone;
      report += std::string("stack keeps reformat with tool: ") +
                (stackKeepsView ? "ok" : "FAILED") + "\n";

      // Всплывающая сетка раскладок.
      performAction(kActionLayout);
      const bool popupOpen = g_layoutPopup.visible;
      int rows = 0, cols = 0;
      const RECT cell = g_layoutPopup.cells[4];   // 2x2
      const bool popupHit = layoutPopupHit((cell.left + cell.right) / 2,
                                          (cell.top + cell.bottom) / 2, rows, cols);
      if (popupHit && rows > 0) { setLayout(rows, cols); g_layoutPopup.visible = false; }
      const bool gridOk = popupOpen && popupHit && rows == 2 && cols == 2 &&
                          g_layout == 4 &&
                          paneRect(1, uiWidth, uiHeight).left > paneRect(0, uiWidth, uiHeight).left &&
                          paneRect(2, uiWidth, uiHeight).top > paneRect(0, uiWidth, uiHeight).top;
      report += std::string("layout popup 2x2: ") + (gridOk ? "ok" : "FAILED") +
                " (" + std::to_string(rows) + "x" + std::to_string(cols) + ")\n";

      // Боковая панель серий отнимает место у кадров, а не перекрывает их.
      const bool panelWasVisible = g_seriesPanel.visible;
      if (!panelWasVisible) toggleSeriesPanel();
      const int shiftedLeft = paneRect(0, uiWidth, uiHeight).left;
      const bool shiftOk = shiftedLeft == kSeriesPanelWidth;
      if (!panelWasVisible) toggleSeriesPanel();
      report += std::string("series panel shifts panes: ") + (shiftOk ? "ok" : "FAILED") +
                " (left " + std::to_string(shiftedLeft) + ")\n";

      // Только изменённая панель пересчитывается: 4 окна не должны считать 4 MPR.
      // Панель серий перед этим кладёт свою серию в окно 0: без сброса
      // активация другого окна меняет фьюжн и общую подпись кадра.
      if (!panelWasVisible) { /* панель закрыта */ }
      clearPaneSeries();
      setLayout(2, 2);
      for (int i = 0; i < g_layout; ++i) g_panes[i].layer = -1;
      const int syncSaved = g_syncMode;
      g_syncMode = 0;   // считаем именно одну изменённую панель
      for (int i = 0; i < g_layout; ++i) {
        g_panes[i].viewMode = 1;
        g_panes[i].mipMode = false;
        g_panes[i].mprIndex = 10;
      }
      activatePane(2);
      restorePaneView(2);
      g_state.viewMode = 1;
      g_state.mipMode = false;
      g_state.mprIndex = 10;
      g_state.sliceDirty = true;
      g_allPanesDirty = true;
      render(window);                     // полный кадр
      g_renderOneCount = 0;
      RECT perClient{};
      GetClientRect(window, &perClient);
      const int perWidth = perClient.right - perClient.left;
      const int perHeight = perClient.bottom - perClient.top;
      const RECT target = paneRect(2, perWidth, perHeight);
      POINT targetWheel{(target.left + target.right) / 2, (target.top + target.bottom) / 2};
      ClientToScreen(window, &targetWheel);
      SendMessageW(window, WM_MOUSEWHEEL, MAKEWPARAM(0, WHEEL_DELTA),
                   MAKELPARAM(targetWheel.x, targetWheel.y));
      render(window);
      const bool perPaneOk = g_renderOneCount == 1;
      report += std::string("per-pane redraw: ") + (perPaneOk ? "ok" : "FAILED") +
                " (renderOne " + std::to_string(g_renderOneCount) + ")\n";
      g_syncMode = syncSaved;

      // Pan/zoom: масштаб и сдвиг согласованы с переводом координат.
      setLayout(1, 1);
      g_activePane = 0;
      g_state.viewMode = 0;
      g_state.mipMode = false;
      g_state.panX = g_state.panY = 0.0f;
      g_state.imageZoom = 1.0f;
      g_state.sliceDirty = true;
      render(window);
      const RECT pane = paneRect(0, uiWidth, uiHeight);
      const PaneScale plain = paneScaleFor(pane);
      applyPanZoom(0.05f, -0.03f, 1.5f);
      const PaneScale transformed = paneScaleFor(pane);
      double ipx = 0, ipy = 0;
      screenToImage(0, 200.0, 200.0, transformed, ipx, ipy);
      double backX = 0, backY = 0;
      planePixelToScreen(pane, transformed, ipx, ipy, backX, backY);
      const bool zoomPanOk = transformed.scaleX > plain.scaleX &&
                             std::abs(backX - 200.0) < 0.01 && std::abs(backY - 200.0) < 0.01;
      report += std::string("pan zoom roundtrip: ") + (zoomPanOk ? "ok" : "FAILED") +
                " (" + std::to_string(backX) + "," + std::to_string(backY) + ")\n";
      g_state.imageZoom = 1.0f;
      g_state.panX = g_state.panY = 0.0f;

      // Сферический VOI: центр контура обязан совпадать с центром протяжки.
      g_annotations.clear();
      g_state.sliceDirty = true;
      render(window);
      const int x0 = 60, y0 = 60, x1 = 160, y1 = 120;
      performAction(kActionVoi);
      SendMessageW(window, WM_LBUTTONDOWN, MK_LBUTTON,
                   MAKELPARAM(pane.left + x0, pane.top + y0));
      SendMessageW(window, WM_MOUSEMOVE, 0, MAKELPARAM(pane.left + x1, pane.top + y1));
      SendMessageW(window, WM_LBUTTONUP, 0, MAKELPARAM(pane.left + x1, pane.top + y1));
      performAction(kActionVoi);
      double centreDiff = 1e9;
      if (!g_annotations.empty() && g_annotations.back().hasVolume) {
        const PlaneView view = planeViewOf(0, uiWidth, uiHeight);
        double px = 0, py = 0, rx = 0, ry = 0;
        bool rectangle = false;
        if (voiCrossSection(g_annotations.back(), view, px, py, rx, ry, rectangle)) {
          double sx = 0, sy = 0;
          planePixelToScreen(view.area, view.scale, px, py, sx, sy);
          centreDiff = std::hypot(sx - (x0 + x1) * 0.5, sy - (y0 + y1) * 0.5);
        }
      }
      report += std::string("spherical VOI centre: ") +
                (centreDiff < 1.5 ? "ok" : "FAILED") +
                " (diff " + std::to_string(centreDiff) + " px)\n";

      // 3D-курсор: синхронизирует индексы срезов всех плоскостей.
      g_annotations.clear();
      setLayout(2, 2);
      g_activePane = 0;
      for (int i = 0; i < g_layout; ++i) {
        g_panes[i].layer = -1;
        g_panes[i].viewMode = i == 0 ? 0 : (i % 3) + 1;
        g_panes[i].mipMode = false;
        g_panes[i].sliceIndex = 5;
        g_panes[i].mprIndex = 5;
      }
      g_state.sliceDirty = true;
      g_allPanesDirty = true;
      render(window);
      g_tool = kToolCursor3d;
      placeCursor3d(0, (paneRect(0, uiWidth, uiHeight).left + paneRect(0, uiWidth, uiHeight).right) / 2,
                    (paneRect(0, uiWidth, uiHeight).top + paneRect(0, uiWidth, uiHeight).bottom) / 2);
      const bool cursorOk = g_cursor3d.visible && g_panes[1].mprIndex != 5;
      report += std::string("3d cursor sync: ") + (cursorOk ? "ok" : "FAILED") +
                " (mpr " + std::to_string(g_panes[1].mprIndex) + ")\n";
      g_tool = kToolNone;
      g_cursor3d.visible = false;

      // Пороговый VOI: перемещение куба без изменения размера.
      setLayout(1, 1);
      g_activePane = 0;
      g_state.viewMode = 0;
      g_state.mipMode = false;
      g_state.fusionVisible = true;
      g_state.sliceDirty = true;
      storePane(0);
      render(window);
      const RECT one = paneRect(0, uiWidth, uiHeight);
      const int cx = (one.left + one.right) / 2;
      const int cy = (one.top + one.bottom) / 2;
      g_tool = kToolThresholdVoi;
      placeThresholdCube(0, cx, cy);
      const bool placed = g_threshold.valid;
      double centreBefore[3] = {0, 0, 0}, sizeBefore[3] = {0, 0, 0};
      for (int i = 0; i < 3; ++i) {
        centreBefore[i] = g_threshold.centreMm[i];
        sizeBefore[i] = g_threshold.sizeMm[i];
      }
      const bool moveStarted = placed && startThresholdHandle(0, cx, cy) && g_handle.move;
      if (g_handle.active) {
        dragThresholdHandle(cx + 30, cy + 20);
        finishThresholdHandle();
      }
      double shift = 0, sizeDelta = 0;
      for (int i = 0; i < 3; ++i) {
        shift += std::abs(g_threshold.centreMm[i] - centreBefore[i]);
        sizeDelta += std::abs(g_threshold.sizeMm[i] - sizeBefore[i]);
      }
      const bool moveOk = moveStarted && shift > 0.5 && sizeDelta < 0.01;
      report += std::string("threshold cube move: ") + (moveOk ? "ok" : "FAILED") +
                " (shift " + std::to_string(shift) + " mm, size delta " +
                std::to_string(sizeDelta) + ")\n";

      // Два пересекающихся пороговых VOI: клик по центру первого должен
      // двигать первый, а не «самый новый» второй (баг с сагиттала).
      clearThresholdBank();
      g_annotations.erase(std::remove_if(g_annotations.begin(), g_annotations.end(),
          [](const Annotation& a) { return a.tool == kToolThresholdVoi; }),
          g_annotations.end());
      g_tool = kToolThresholdVoi;
      placeThresholdCube(0, cx - 40, cy);
      const int idFront = g_threshold.id;
      double frontCentre[3] = {g_threshold.centreMm[0], g_threshold.centreMm[1],
                               g_threshold.centreMm[2]};
      g_tool = kToolThresholdVoi;
      placeThresholdCube(0, cx + 20, cy);
      const int idBack = g_threshold.id;
      // Клик примерно в центр первого куба.
      RECT clientHit{};
      GetClientRect(window, &clientHit);
      const PlaneView hitView = planeViewOf(0, clientHit.right - clientHit.left,
                                            clientHit.bottom - clientHit.top);
      double hitPx = 0, hitPy = 0;
      bool pickedFront = false;
      if (g_thresholdBank.size() >= 2) {
        g_thresholdActive = 0;
        ThresholdFrame frontFrame;
        if (buildThresholdFrame(hitView, frontFrame) && !frontFrame.hull.empty()) {
          for (const auto& hp : frontFrame.hull) {
            hitPx += hp.px;
            hitPy += hp.py;
          }
          hitPx /= static_cast<double>(frontFrame.hull.size());
          hitPy /= static_cast<double>(frontFrame.hull.size());
          double sx = 0, sy = 0;
          if (planePixelToScreen(hitView.area, hitView.scale, hitPx, hitPy, sx, sy)) {
            const int hx = static_cast<int>(hitView.area.left + sx);
            const int hy = static_cast<int>(hitView.area.top + sy);
            pickedFront = startThresholdHandle(0, hx, hy) && g_handle.move &&
                          g_handle.thresholdId == idFront;
            if (g_handle.active) {
              dragThresholdHandle(hx + 25, hy);
              finishThresholdHandle();
            }
          }
        }
      }
      activateThresholdId(idFront);
      double frontShift = 0;
      for (int i = 0; i < 3; ++i) frontShift += std::abs(g_threshold.centreMm[i] - frontCentre[i]);
      const bool multiHitOk = pickedFront && frontShift > 0.5;
      report += std::string("threshold multi hit-move: ") + (multiHitOk ? "ok" : "FAILED") +
                " (pickedFront " + std::to_string(pickedFront ? 1 : 0) +
                " id " + std::to_string(idFront) + "/" + std::to_string(idBack) +
                " shift " + std::to_string(frontShift) + ")\n";

      // Зона порога видна на кадре: оранжевые пиксели заливки в оверлее.
      g_state.sliceDirty = true;
      render(window);
      std::size_t orange = 0;
      if (g_state.overlayBits) {
        const auto* bits = static_cast<const std::uint8_t*>(g_state.overlayBits);
        const std::size_t total = static_cast<std::size_t>(uiWidth) * uiHeight;
        for (std::size_t i = 0; i < total; ++i) {
          if (bits[i * 4] == 72 && bits[i * 4 + 1] == 168 && bits[i * 4 + 2] == 255) ++orange;
        }
      }
      report += std::string("threshold mask fill: ") + (orange > 0 ? "ok" : "FAILED") +
                " (pixels " + std::to_string(orange) + ")\n";
      const std::wstring sigBefore = g_state.overlaySignature;
      step(1);
      render(window);
      const bool overlayTracksSlice = g_state.overlaySignature != sigBefore;
      report += std::string("overlay tracks slice: ") +
                (overlayTracksSlice ? "ok" : "FAILED") + "\n";

      // Порог по SUV: режим переключается, подпись меняется.
      const int modeBefore = g_threshold.mode;
      const bool suvAvailable = g_state.suv.available || g_state.suvLbm.available;
      cycleThresholdMode();
      const bool suvModeOk = !suvAvailable ? g_threshold.mode == 0
                                           : g_threshold.mode != modeBefore;
      report += std::string("threshold suv mode: ") + (suvModeOk ? "ok" : "FAILED") +
                " (mode " + std::to_string(modeBefore) + " -> " +
                std::to_string(g_threshold.mode) +
                (suvAvailable ? "" : ", калибровки SUV нет") + ")\n";
      {
        ThresholdFrame frame;
        const bool cs = buildThresholdFrame(planeViewOf(0, uiWidth, uiHeight), frame);
        double drx = 0, dry = 0;
        if (cs) {
          double minX = 1e30, maxX = -1e30, minY = 1e30, maxY = -1e30;
          for (const ThresholdHandlePoint& point : frame.hull) {
            minX = std::min(minX, point.px); maxX = std::max(maxX, point.px);
            minY = std::min(minY, point.py); maxY = std::max(maxY, point.py);
          }
          drx = (maxX - minX) * 0.5;
          dry = (maxY - minY) * 0.5;
        }
        std::size_t maskCount = 0;
        for (std::uint8_t v : g_threshold.mask) maskCount += v ? 1 : 0;
        report += "threshold section: " + std::string(cs ? "ok" : "FAILED") + " (rx " +
                  std::to_string(drx) + ", ry " + std::to_string(dry) + ", index " +
                  std::to_string(g_panes[0].sliceIndex) + ", mask " +
                  std::to_string(maskCount) + ", usePet " +
                  std::to_string(g_threshold.usePet ? 1 : 0) + ")\n";
      }

      // Рамка в мм и размер совпадают: маска не может выйти за куб.
      double boxDelta = 0.0;
      for (int i = 0; i < 3; ++i) {
        const double extent = g_threshold.hiAxis[i] - g_threshold.loAxis[i];
        boxDelta = std::max(boxDelta, std::abs(extent - g_threshold.sizeMm[i]));
      }
      report += std::string("threshold box in mm: ") + (boxDelta < 0.01 ? "ok" : "FAILED") +
                " (delta " + std::to_string(boxDelta) + " mm)\n";

      // 2D-измерение принадлежит своему срезу.
      g_tool = kToolNone;
      g_annotations.clear();
      g_state.sliceIndex = 40;
      g_state.viewMode = 0;
      g_state.sliceDirty = true;
      g_panes[0].sliceIndex = g_state.sliceIndex;
      g_panes[0].viewMode = 0;
      Annotation ruler;
      ruler.pane = 0;
      ruler.tool = kToolRuler;
      ruler.x0 = 100; ruler.y0 = 100; ruler.x1 = 160; ruler.y1 = 140;
      finishAnnotation(ruler);
      g_annotations.push_back(ruler);
      const PlaneView here = planeViewOf(0, uiWidth, uiHeight);
      PlaneView elsewhere = here;
      elsewhere.index = here.index + 3;
      const bool sliceBound = annotationVisibleOnPlane(ruler, here) &&
                              !annotationVisibleOnPlane(ruler, elsewhere);
      report += std::string("2d measurement on own slice: ") +
                (sliceBound ? "ok" : "FAILED") + "\n";

      // Клик выделяет измерение, Delete убирает только его.
      const bool selectedOk = beginAnnotationEdit(0, one.left + ruler.x0, one.top + ruler.y0) &&
                              g_selectedAnnotation == 0;
      endAnnotationEdit();
      const std::size_t countBefore = g_annotations.size();
      deleteSelectedAnnotation();
      const bool deleteOk = selectedOk && g_annotations.size() + 1 == countBefore;
      report += std::string("measurement select delete: ") + (deleteOk ? "ok" : "FAILED") +
                "\n";

      // Pan/zoom — только в своём окне, пока синхронизация выключена.
      setLayout(1, 2);
      g_panes[0].layer = -1;
      g_panes[1].layer = -1;
      g_activePane = 0;
      g_syncMode = 0;
      applyPanZoom(0.2f, 0.1f, 1.5f);
      const bool panIsolated = std::abs(g_panes[0].panX - 0.2f) < 1e-4 &&
                               std::abs(g_panes[1].panX) < 1e-6;
      report += std::string("pan per pane: ") + (panIsolated ? "ok" : "FAILED") + "\n";

      // Синхронизация по плоскости: обе аксиальные панели получают один pan/zoom.
      g_syncMode = 1;
      g_panes[0].viewMode = 0;
      g_panes[1].viewMode = 0;
      g_activePane = 0;
      applyPanZoom(-0.1f, 0.0f, 1.25f);
      const bool panSynced = std::abs(g_panes[1].panX + 0.1f) < 1e-4 &&
                             std::abs(g_panes[1].zoom - 1.25f) < 1e-4;
      report += std::string("pan sync by plane: ") + (panSynced ? "ok" : "FAILED") + "\n";
      g_syncMode = 1;
      applyPanZoom(0.0f, 0.0f, 1.0f);
      setLayout(1, 1);
      g_activePane = 0;
      g_panes[0] = Pane{};
      g_annotations.clear();

      // Панель ПАКС: узлы загружаются, геометрия кнопок на месте.
      if (!g_pacsPanel.visible) togglePacsPanel();
      pacsPanelGeometry(uiWidth, uiHeight);
      const bool pacsOk = g_pacsPanel.visible && !g_pacsPanel.nodes.empty() &&
                          g_pacsPanel.sendRect.right > g_pacsPanel.sendRect.left &&
                          g_pacsPanel.echoRect.right > g_pacsPanel.echoRect.left;
      report += std::string("pacs panel: ") + (pacsOk ? "ok" : "FAILED") +
                " (nodes " + std::to_string(g_pacsPanel.nodes.size()) + ")\n";
      togglePacsPanel();

      // Панель инструментов: манифест, геометрия кнопок, запрос исследования.
      if (!g_toolsPanel.visible) toggleToolsPanel();
      const bool injectedTestTool = g_toolsPanel.tools.empty();
      if (injectedTestTool) {
        pet::ToolManifest testTool{};
        testTool.id = "selftest-tool";
        testTool.name = "Selftest Tool";
        testTool.command = "stub";
        pet::ToolParam p{};
        p.id = "thr";
        p.label = "Threshold";
        p.type = pet::ToolParamType::Number;
        p.value = 0.5;
        p.min = 0.0;
        p.max = 2.0;
        p.step = 0.25;
        testTool.params.push_back(std::move(p));
        g_toolsPanel.tools.push_back(std::move(testTool));
        g_toolsPanel.selected = 0;
      }
      toolsPanelGeometry(uiWidth, uiHeight);
      const bool toolsOk = g_toolsPanel.visible && !g_toolsPanel.tools.empty() &&
                           g_toolsPanel.runRect.right > g_toolsPanel.runRect.left &&
                           g_toolsPanel.cancelRect.right > g_toolsPanel.cancelRect.left;
      report += std::string("tools panel: ") + (toolsOk ? "ok" : "FAILED") +
                " (tools " + std::to_string(g_toolsPanel.tools.size()) + ")\n";
      // Статус и кнопки должны оставаться внутри панели: иначе GDI рисует
      // поверх цветового ключа оверлея и текст светится за краем.
      const bool layoutOk = g_toolsPanel.progressRect.bottom < g_toolsPanel.bounds.bottom &&
                            g_toolsPanel.bounds.bottom - g_toolsPanel.progressRect.bottom >= 30 &&
                            g_toolsPanel.rows[g_toolsPanel.visibleRows - 1].bottom <=
                                g_toolsPanel.runRect.top &&
                            g_toolsPanel.bounds.top >= 0;
      report += std::string("tools panel layout: ") + (layoutOk ? "ok" : "FAILED") +
                " (bottom " + std::to_string(g_toolsPanel.bounds.bottom) + ")\n";
      const pet::ToolRequest request = toolsCurrentRequest();
      const std::string requestJson = pet::toolRequestJson(request);
      report += std::string("tool request: ") +
                (requestJson.find("\"study\"") != std::string::npos &&
                         requestJson.find("\"centre_mm\"") != std::string::npos
                     ? "ok"
                     : "FAILED") + "\n";
      // Сайдкар-заглушка: реальный процесс, pipe, NDJSON, прогресс, результат.
      pet::ToolManifest stub{"stub", "stub", "cmd", "", "", {}};
      wchar_t selfPath[32768] = {0};
      GetModuleFileNameW(nullptr, selfPath, 32768);
      stub.command = narrow(selfPath);
      stub.args = {"--tool-sidecar-stub"};
      pet::ToolHost stubHost;
      std::string stubError;
      std::vector<pet::ToolEvent> stubEvents;
      bool stubStarted = stubHost.start(stub, {}, stubError);
      for (int i = 0; i < 100 && stubStarted; ++i) {
        const pet::ToolJobSnapshot snap = stubHost.poll();
        stubEvents.insert(stubEvents.end(), snap.events.begin(), snap.events.end());
        if (snap.state != "running") break;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
      }
      report += std::string("tool sidecar: ") +
                (stubStarted && stubEvents.size() >= 3 &&
                         stubHost.poll().state == "done"
                     ? "ok"
                     : "FAILED") +
                " (events " + std::to_string(stubEvents.size()) +
                (stubError.empty() ? "" : ", " + stubError) + ")\n";

      // Параметры инструмента: строки в панели, изменение значения и то, что
      // оно реально уходит в запрос, а не просто рисуется.
      const int paramCount = g_toolsPanel.visibleParams;
      const bool paramRowsOk = paramCount > 0 &&
                               g_toolsPanel.paramRows[0].bottom > g_toolsPanel.paramRows[0].top &&
                               g_toolsPanel.paramRows[paramCount - 1].bottom <=
                                   g_toolsPanel.runRect.top;
      report += std::string("tool params rows: ") + (paramRowsOk ? "ok" : "FAILED") +
                " (params " + std::to_string(paramCount) + ")\n";
      if (const pet::ToolManifest* selected = tools_detail::selectedTool()) {
        g_toolsLastRunId = selected->id;  // как будто инструмент уже запускали
        const std::string requestBefore = pet::toolRequestJson(toolsCurrentRequest());
        const bool adjusted = toolsAdjustParam(0, 1);
        const std::string requestAfter = pet::toolRequestJson(toolsCurrentRequest());
        const bool liveOk = adjusted && requestBefore != requestAfter && g_toolsRerunPending &&
                            requestAfter.find("\"params\"") != std::string::npos;
        report += std::string("tool param live rerun: ") + (liveOk ? "ok" : "FAILED") + "\n";
        g_toolsRerunPending = false;
        toolsAdjustParam(0, -1);  // возвращаем значение
        g_toolsRerunPending = false;
      }
      if (injectedTestTool) {
        g_toolsPanel.tools.clear();
        g_toolsPanel.selected = -1;
      }

      // Карта результата: настоящий .nii, порог налету и отрисовка на срезе.
      // Предыдущие проверки оставляют срез 40 и открытую панель инструментов;
      // на фикстуре всего 8 срезов, поэтому карту смотрим на среднем срезе стека.
      if (g_toolsPanel.visible) toggleToolsPanel();
      setLayout(1, 1);
      g_activePane = 0;
      g_state.viewMode = 0;
      g_state.mipMode = false;
      g_state.sliceIndex = std::max(0, g_state.sliceCount / 2);
      g_panes[0].sliceIndex = g_state.sliceIndex;
      g_panes[0].viewMode = 0;
      g_panes[0].layer = -1;
      const pet::VolumeGrid mapGrid = ctGeometry();
      const std::string mapPath = narrow(folder) + "/gputest-map.nii";
      const bool mapWritten = writeTestNifti(mapPath, mapGrid, 16);
      std::string mapError;
      const bool mapLoaded = mapWritten && mapLoad(mapPath, "gputest", mapError);
      const std::size_t mapAboveLow = g_mapOverlay.above;
      mapAdjustThreshold(6, false);
      const std::size_t mapAboveHigh = g_mapOverlay.above;
      g_mapOverlay.visible = true;
      g_state.sliceDirty = true;
      render(window);
      report += std::string("map overlay load: ") +
                (mapLoaded && g_mapOverlay.volume.valid() ? "ok" : "FAILED - " + mapError) + "\n";
      report += std::string("map threshold live: ") +
                (mapLoaded && mapAboveHigh < mapAboveLow ? "ok" : "FAILED") + " (voxels " +
                std::to_string(mapAboveLow) + " -> " + std::to_string(mapAboveHigh) + ")\n";
      // Диагностика: сколько вокселей карты лежит в выбранном сечении. Если
      // это число большое, а points мало — виновата проекция, а не карта.
      std::size_t sliceVoxels = 0;
      {
        const pet::VolumeGrid ct = ctGeometry();
        const int ctAxis = 2;
        double ctVoxel[3] = {ct.width * 0.5, ct.height * 0.5, ct.depth * 0.5};
        ctVoxel[ctAxis] = static_cast<double>(
            std::clamp(g_state.sliceIndex, 0, std::max(0, ct.depth - 1)));
        double centre[3] = {0.0, 0.0, 0.0};
        gridPointMm(ct, ctVoxel, centre);
        const pet::NiftiSlice slice = pet::niftiSliceForAxis(g_mapOverlay.volume, ctAxis, centre);
        if (slice.valid && slice.slice >= 0 && slice.slice < g_mapOverlay.volume.dim[slice.fixedAxis]) {
          for (int v = 0; v < g_mapOverlay.volume.dim[slice.vAxis]; ++v) {
            for (int u = 0; u < g_mapOverlay.volume.dim[slice.uAxis]; ++u) {
              int index[3] = {0, 0, 0};
              index[slice.fixedAxis] = slice.slice;
              index[slice.uAxis] = u;
              index[slice.vAxis] = v;
              const std::size_t at = (static_cast<std::size_t>(index[2]) *
                                          static_cast<std::size_t>(g_mapOverlay.volume.dim[1]) +
                                      static_cast<std::size_t>(index[1])) *
                                         static_cast<std::size_t>(g_mapOverlay.volume.dim[0]) +
                                     static_cast<std::size_t>(index[0]);
              if (at < g_mapOverlay.volume.values.size() &&
                  g_mapOverlay.volume.values[at] >= g_mapOverlay.threshold) {
                ++sliceVoxels;
              }
            }
          }
        }
      }
      report += std::string("map drawn on pane: ") +
                (g_mapOverlay.drawnLastFrame > 0 ? "ok" : "FAILED") + " (points " +
                std::to_string(g_mapOverlay.drawnLastFrame) + ", slice voxels " +
                std::to_string(sliceVoxels) + ")\n";
      // Верхняя отсечка: сдвигаем и проверяем, что окно сузилось.
      const std::size_t mapAboveUpper = g_mapOverlay.above;
      mapAdjustThreshold(-3, true);
      report += std::string("map upper bound: ") +
                (g_mapOverlay.above != mapAboveUpper && g_mapOverlay.upper > 0.0 ? "ok" : "FAILED") +
                "\n";
      // Возвращаем порог, чтобы протокол ниже писал осмысленную карту.
      g_mapOverlay.threshold = static_cast<double>(g_mapOverlay.volume.minValue) +
                               0.2 * (static_cast<double>(g_mapOverlay.volume.maxValue) -
                                      g_mapOverlay.volume.minValue);
      g_mapOverlay.upper = 0.0;
      mapRecount();
      toolsAddResult(L"result: overlay gputest (см3)");
      toggleToolsPanel();
      g_annotations.clear();
      g_threshold = ThresholdState{};
      setLayout(1, 1);
      g_activePane = 0;
      g_state.viewMode = 0;
      g_state.sliceDirty = true;
    }

    // Итоговый кадр с панелью — его удобно смотреть глазами.
    g_state.viewMode = 0;
    g_state.mipMode = false;
    g_state.sliceDirty = true;
    render(window);
    ByteImage frame;
    RECT client{};
    GetClientRect(window, &client);
    {
      if (renderFrameToImage(window, static_cast<int>(client.right - client.left),
                             static_cast<int>(client.bottom - client.top), frame)) {
        writeBmp(folder + L"/gputest-ui.bmp", frame.width, frame.height, frame.pixels);
        // Замена серии внутри исследования не должна схлопывать сетку.
        {
          setLayout(1, 2);
          g_panes[0].layer = -1;
          g_panes[1].layer = -1;
          g_activePane = 0;
          const int before = g_layout;
          if (!g_seriesPanel.records.empty()) applySeriesSelection(0, false);
          report += std::string("series replace keeps layout: ") +
                    (g_layout == before && g_layout == 2 ? "ok" : "FAILED") + " (" +
                    std::to_string(before) + " -> " + std::to_string(g_layout) + ")\n";
          setLayout(1, 1);
        }

        // Перенос серии в конкретное окно: только целевая панель получает
        // свою серию, раскладка и соседнее окно остаются прежними.
        {
          setLayout(1, 2);
          g_activePane = 0;
          clearPaneSeries();
          const std::string mainUid = g_state.series.seriesInstanceUid;
          refreshSeriesList(seriesPath.empty() ? widen(g_seriesPanel.root)
                                               : widePath(nativePath(seriesPath)
                                                     .parent_path()), true);
          int other = -1;
          for (std::size_t i = 0; i < g_seriesPanel.records.size(); ++i) {
            if (g_seriesPanel.records[i].uid != mainUid) { other = static_cast<int>(i); break; }
          }
          if (other >= 0) applySeriesToPane(other, 1);
          const std::string droppedUid = g_paneSeries[1].loaded ? g_paneSeries[1].uid : std::string();
          const bool ok = other >= 0 && g_paneSeries[1].loaded && !g_paneSeries[0].loaded &&
                          g_layout == 2 && g_panes[1].layer == 0 &&
                          droppedUid != mainUid;
          report += std::string("series drops into one pane: ") + (ok ? "ok" : "FAILED") +
                    " (series " + std::to_string(g_seriesPanel.records.size()) +
                    ", layout " + std::to_string(g_layout) + ", pane0 " +
                    (g_paneSeries[0].loaded ? "own" : "shared") + ", pane1 " +
                    (g_paneSeries[1].loaded ? "own" : "shared") + ")\n";
          // После кадра состояние активной панели должно быть её серией.
          g_state.sliceDirty = true;
          render(window);
          const bool activeOk = g_activeSeriesPane == 1 &&
                                g_state.series.seriesInstanceUid == droppedUid;
          report += std::string("pane series follows active pane: ") +
                    (activeOk ? "ok" : "FAILED") + "\n";
          clearPaneSeries();
          setLayout(1, 1);
          g_activePane = 0;
        }

        // Клики в панели ПАКС: кнопка «+ Узел» должна открывать форму.
        {
          togglePacsPanel();
          const int uiWidth = static_cast<int>(client.right - client.left);
          const int uiHeight = static_cast<int>(client.bottom - client.top);
          pacsPanelGeometry(uiWidth, uiHeight);
          RECT add = g_pacsPanel.addRect;
          const int bx = (add.left + add.right) / 2;
          const int by = (add.top + add.bottom) / 2;
          SendMessageW(window, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(bx, by));
          SendMessageW(window, WM_LBUTTONUP, 0, MAKELPARAM(bx, by));
          const bool opened = g_pacsPanel.editing;
          report += std::string("pacs add button: ") + (opened ? "ok" : "FAILED") + " (" +
                    std::to_string(add.left) + "," + std::to_string(add.top) + ")\n";
          g_pacsPanel.editing = false;
          togglePacsPanel();
        }

        // Меню измерений: выбор ROI из выпадающего списка.
        {
          openUiMenu(2);
          bool picked = false;
          if (g_uiMenu.items.size() > 1) {
            const RECT item = g_uiMenu.items[1].rect;
            const int mx = (item.left + item.right) / 2;
            const int my = (item.top + item.bottom) / 2;
            SendMessageW(window, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(mx, my));
            SendMessageW(window, WM_LBUTTONUP, 0, MAKELPARAM(mx, my));
            picked = g_tool == kToolRoi;
          }
          report += std::string("measure menu: ") + (picked ? "ok" : "FAILED") + "\n";
          g_tool = kToolNone;
        }

        // Карточка пациента: теги должны доехать до серии.
        report += std::string("patient card: ") +
                  (g_state.series.patientName.empty() && g_state.series.patientId.empty()
                       ? "empty" : "ok") +
                  " (" + g_state.series.patientName + ", id " +
                  g_state.series.patientId + ")\n";

        report += "ui frame: gputest-ui.bmp\n";
        auto sample = [&](int x, int y) {
          const std::size_t index =
              (static_cast<std::size_t>(y) * static_cast<std::size_t>(frame.width) +
               static_cast<std::size_t>(x)) * 4;
          if (index + 3 >= frame.pixels.size()) return std::string("<out>");
          return std::to_string(frame.pixels[index]) + "," +
                 std::to_string(frame.pixels[index + 1]) + "," +
                 std::to_string(frame.pixels[index + 2]);
        };
        report += "ui pixel toolbar-left: " + sample(50, 20) + "\n";
        report += "ui pixel toolbar-mid: " + sample(frame.width / 2, 20) + "\n";
        report += "ui pixel canvas: " + sample(50, 300) + "\n";
      }
    }
    // Что лежит в самой панели (DIB): если там пусто, виноват GDI-рисунок.
    if (g_state.panelBits) {
      const auto* dib = static_cast<const std::uint8_t*>(g_state.panelBits);
      const std::size_t index =
          (static_cast<std::size_t>(20) * static_cast<std::size_t>(g_state.panelWidth) + 50) * 4;
      report += "panel dib pixel: " + std::to_string(dib[index + 2]) + "," +
                std::to_string(dib[index + 1]) + "," + std::to_string(dib[index]) + "\n";
    } else {
      report += "panel dib: none\n";
    }
  }

#ifdef _WIN32
  if (query) query->Release();
#else
  releaseAll();
#endif
  std::ofstream(nativePath(folder + L"/gputest.txt"), std::ios::binary) << report;
  ReleaseDC(window, GetDC(window));
  DestroyWindow(window);
  return 0;
}

#ifdef _WIN32
LONG WINAPI crashFilter(EXCEPTION_POINTERS* info) {
  const DWORD code = info && info->ExceptionRecord ? info->ExceptionRecord->ExceptionCode : 0;
  const void* address = info && info->ExceptionRecord
                            ? info->ExceptionRecord->ExceptionAddress : nullptr;
  char line[320] = {0};
  std::snprintf(line, sizeof(line),
                "Aegleum crashed\r\nexception: 0x%08lX\r\naddress: %p\r\n",
                static_cast<unsigned long>(code), address);
  std::ofstream out(nativePath(exeFolder() + L"/pet-viewer-crash.txt"),
                    std::ios::binary);
  if (!out) return EXCEPTION_EXECUTE_HANDLER;
  out << line;
  // Обратный стек: адреса считаем от базы модуля, поэтому они не зависят от
  // ASLR и сопоставляются с картой линковки этой сборки.
  void* frames[24] = {};
  const USHORT depth = CaptureStackBackTrace(0, 24, frames, nullptr);
  const auto base = reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr));
  char frame[96] = {0};
  for (USHORT i = 0; i < depth; ++i) {
    const auto at = reinterpret_cast<std::uintptr_t>(frames[i]);
    std::snprintf(frame, sizeof(frame), "  #%u +0x%llX\r\n", static_cast<unsigned>(i),
                  static_cast<unsigned long long>(at >= base ? at - base : at));
    out << frame;
  }
  out << "\r\nlast steps (newest first):\r\n";
  for (int step = 0; step < kBreadcrumbCount; ++step) {
    const int at = static_cast<int>(g_breadcrumbAt) - 1 - step;
    if (at < 0) break;
    const char* text = g_breadcrumbs[static_cast<unsigned>(at) % kBreadcrumbCount];
    if (!text) continue;
    out << "  - " << text << "\r\n";
  }
  return EXCEPTION_EXECUTE_HANDLER;
}
#endif

// Сайдкар-заглушка для --gputest: exe запускает сам себя как «инструмент»,
// чтобы проверить pipes, NDJSON и прогресс без установленного Python.
int runToolSidecarStub() {
  const char* lines[] = {
      "{\"type\":\"hello\",\"tool\":\"stub\",\"version\":\"1.0\"}\n",
      "{\"type\":\"progress\",\"value\":0.5,\"message\":\"шаг 1/2\"}\n",
      "{\"type\":\"result\",\"kind\":\"overlay\",\"path\":\"out/ai.nii.gz\","
      "\"label\":\"AI\"}\n",
      "{\"type\":\"done\",\"code\":0}\n",
  };
  for (const char* line : lines) std::fputs(line, stdout);
  std::fflush(stdout);
  return 0;
}
