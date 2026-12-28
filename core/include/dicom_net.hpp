#pragma once

// Минимальный сетевой слой DICOM (DIMSE) для обмена с PACS.
//
// Читать код репозитория можно только через gh_*; этот модуль написан с нуля
// по открытой спецификации DICOM PS3.7/PS3.8: A-ASSOCIATE, C-ECHO, C-FIND,
// C-MOVE, C-STORE, A-RELEASE. Никаких внешних DICOM-библиотек: TCP-сокеты и
// явный Implicit/Explicit VR Little Endian.

#include <atomic>
#include <chrono>  // libc++: <thread> тянет this_thread.h, которому нужен chrono
#include <cstdint>
#include <filesystem>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace pet {

struct PacsNode {
  std::string aeTitle;
  std::string host = "127.0.0.1";
  std::uint16_t port = 11112;
};

// Карта «AE-заголовок -> узел»: её используют и SCU, и SCP, чтобы разрешить
// MoveDestination при пересылке исследования между PACS.
struct PacsDirectory {
  std::vector<PacsNode> nodes;
  const PacsNode* find(const std::string& aeTitle) const;
  bool add(const PacsNode& node, std::string& error);
};

struct PacsStudy {
  std::string patientName;
  std::string patientId;
  std::string studyDate;
  std::string studyDescription;
  std::string studyInstanceUid;
  std::string modalities;
  std::string patientBirthDate;
  std::string accessionNumber;
  std::string studyTime;
  int seriesCount = 0;
  // Откуда пришла строка (AE узла). Нужно для поиска по всем серверам.
  std::string sourceServer;
};

struct PacsSeries {
  std::string studyInstanceUid;
  std::string seriesInstanceUid;
  std::string modality;
  std::string seriesDescription;
  std::string seriesNumber;
  int imageCount = 0;
};

struct PacsQuery {
  std::string patientName;   // пустая строка = любой (универсальный матч)
  std::string patientId;
  std::string studyDate;
  std::string studyInstanceUid;
};

struct PacsProgress {
  std::function<void(std::size_t done, std::size_t total)> onFile;
};

// Клиент (SCU): по одному соединению на операцию, без скрытого глобального
// состояния — так пересылка и запросы не мешают друг другу из UI-потока.
class PacsClient {
 public:
  explicit PacsClient(std::string localAe = "PETVIEWER") : localAe_(std::move(localAe)) {}

  bool echo(const PacsNode& node, std::string& error) const;
  bool findStudies(const PacsNode& node, const PacsQuery& query,
                   std::vector<PacsStudy>& studies, std::string& error) const;
  bool findSeries(const PacsNode& node, const std::string& studyUid,
                  std::vector<PacsSeries>& series, std::string& error) const;

  // Отправка одного файла DICOM (Part 10): метагруппа отбрасывается, набор
  // данных уходит как есть в C-STORE-RQ.
  bool store(const PacsNode& node, const std::filesystem::path& file, std::string& error) const;
  // uidPlacement: 0 — Affected SOP Instance UID (0000,1000) и прежний
  // (0000,0003), чтобы старый loopback не разъехался; 1 — только (0000,1000),
  // как пишет совместимый PACS; 2 — UID только в наборе данных (0008,0018).
  bool storeDataset(const PacsNode& node, const std::string& sopClassUid,
                    const std::string& sopInstanceUid, const std::vector<std::uint8_t>& dataset,
                    const std::string& transferSyntax, std::string& error,
                    int uidPlacement = 0) const;

  // Прямая пересылка: C-MOVE-RQ на исходный PACS с MoveDestination = AE
  // получателя. Исходный PACS сам открывает соединение к получателю.
  bool forwardStudy(const PacsNode& source, const std::string& destinationAe,
                    const std::string& studyUid, std::string& error) const;
  // C-MOVE на уровне серии (Study Root, Level = SERIES).
  bool forwardSeries(const PacsNode& source, const std::string& destinationAe,
                     const std::string& studyUid, const std::string& seriesUid,
                     std::string& error) const;

  // Запасной путь, когда исходный PACS не знает AE получателя: забираем
  // исследование к себе (C-MOVE на локальный SCP), затем отправляем файлы
  // получателю по C-STORE.
  bool forwardViaLocal(const PacsNode& source, const PacsNode& destination,
                       const std::string& studyUid, const PacsDirectory& directory,
                       PacsProgress progress, std::string& error,
                       std::uint16_t localPort = 0) const;

 private:
  std::string localAe_;
};

struct PacsScpOptions {
  std::string aeTitle = "PETVIEWER_SCP";
  std::string host = "127.0.0.1";
  std::uint16_t port = 0;   // 0 — свободный порт, узнать через port()
  std::filesystem::path folder;
  PacsDirectory directory;
};

// Storage SCP: принимает C-ECHO/C-FIND/C-STORE, а на C-MOVE сам становится
// SCU и пересылает найденные файлы указанному AE. Этого достаточно, чтобы
// вьюер работал как полноценный узел PACS и пересылал исследования дальше.
class PacsScp {
 public:
  ~PacsScp();
  bool start(const PacsScpOptions& options, std::string& error);
  void stop();
  bool running() const { return running_.load(); }
  std::uint16_t port() const { return port_.load(); }
  const PacsScpOptions& options() const { return options_; }
  std::vector<std::filesystem::path> received() const;
  void noteReceived(const std::filesystem::path& file);
  // Идёт ли сейчас приём по сети: 1 — обслуживается ассоциация. Нужно, чтобы
  // после ответа C-MOVE не ждать фиксированные 5 с тишины, когда PACS уже
  // закрыл соединение.
  int activeAssociations() const { return active_.load(); }
  std::uint64_t receivedSerial() const { return receivedSerial_.load(); }

 private:
  void serve();
  PacsScpOptions options_;
  std::thread thread_;
  std::atomic<bool> running_{false};
  std::atomic<std::uint16_t> port_{0};
  std::atomic<int> active_{0};
  std::atomic<std::uint64_t> receivedSerial_{0};
  std::intptr_t listenSocket_ = -1;
  mutable std::mutex mutex_;
  std::vector<std::filesystem::path> received_;
};

// Список узлов в текстовом виде: "AE|host|port" на строку, '#' — комментарий.
bool loadPacsDirectory(const std::string& text, PacsDirectory& directory, std::string& error);
std::string savePacsDirectory(const PacsDirectory& directory);

}  // namespace pet
