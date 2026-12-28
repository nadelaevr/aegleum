#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace pet {

// Распаковка zip-архива в папку назначения. Понимает stored (0) и deflate (8),
// пропускает каталоги, отвергает абсолютные пути и «..» — архив с улицы не
// должен писать файлы мимо выбранной папки. Возвращает число файлов, при
// ошибке — -1 и текст в error.
using ZipProgress = std::function<void(int done, int total)>;
int extractZip(const std::uint8_t* data, std::size_t size, const std::string& targetFolder,
               std::string& error, ZipProgress progress = {});
int extractZip(const std::string& archivePath, const std::string& targetFolder,
               std::string& error, ZipProgress progress = {});

}  // namespace pet

namespace pet {

// Прогресс потоковой распаковки: байты сжатых данных (архив читается по
// частям, целиком в память не грузится) и число обработанных файлов.
struct ZipStreamProgress {
  std::function<void(std::uint64_t doneBytes, std::uint64_t totalBytes,
                     int doneFiles, int totalFiles)> onProgress;
};

struct ZipStreamSummary {
  int written = 0;   // файлов DICOM записано
  int skipped = 0;   // файлов пропущено (не DICOM)
  int failed = 0;    // файлов не удалось распаковать
};

// Потоковая распаковка только DICOM: центральный каталог читается с диска,
// каждый файл распаковывается по одному в несколько потоков, в память целиком
// архив не попадает, посторонние файлы (jpg, pdf, отчёты) не трогаем.
// Возвращает число записанных DICOM-файлов, при ошибке — -1.
int extractZipStreaming(const std::string& archivePath, const std::string& targetFolder,
                        std::string& error, ZipStreamProgress progress = {},
                        ZipStreamSummary* summary = nullptr,
                        const std::atomic<bool>* cancel = nullptr, int threads = 0);

}  // namespace pet
