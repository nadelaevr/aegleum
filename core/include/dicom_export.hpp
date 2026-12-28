#pragma once

#include <cstddef>
#include <filesystem>
#include <string>
#include <vector>

namespace pet {

struct DicomExportResult {
  std::size_t total = 0;
  std::size_t copied = 0;
  std::size_t repaired = 0;
  std::filesystem::path folder;
  std::vector<std::filesystem::path> files;
  std::string error;
};

// Экспорт серии в порядке InstanceNumber с именами IM-<серия>-<номер>.dcm.
// Набор данных (включая частные теги DTI) копируется без изменений; исправляется
// только отсутствующий или неполный заголовок Part 10.
DicomExportResult exportDicomSeriesOrdered(const std::vector<std::filesystem::path>& files,
                                           const std::filesystem::path& folder,
                                           const std::string& fallbackSeriesNumber = {});

std::string dicomExportFileName(const std::string& seriesNumber, std::size_t sequence,
                                std::size_t total);

// Последняя папка экспорта DICOM (UTF-8), хранится в настройках пользователя.
std::filesystem::path loadDicomExportFolder(const std::filesystem::path& settingsFile);
bool saveDicomExportFolder(const std::filesystem::path& settingsFile,
                           const std::filesystem::path& folder);

}  // namespace pet
