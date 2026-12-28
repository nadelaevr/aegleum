// Утилита для работы с PACS из командной строки:
//
//   pacs-cli --nodes nodes.txt echo PACSA
//   pacs-cli --nodes nodes.txt find PACSA [--patient NAME] [--id ID]
//                                      [--date YYYYMMDD] [--study UID]
//   pacs-cli --nodes nodes.txt series PACSA <StudyInstanceUID>
//   pacs-cli --nodes nodes.txt send PACSB <file.dcm|folder>
//   pacs-cli --nodes nodes.txt forward PACSA PACSB <StudyInstanceUID> [--via-local]
//   pacs-cli --nodes nodes.txt serve PACSA 11112 <folder>
//
// nodes.txt: по строке "AE|host|port", строки с '#' — комментарии.

#include "dicom_net.hpp"

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace {

int usage() {
  std::cerr << "usage: pacs-cli --nodes <file> <echo|find|series|send|forward|serve> ...\n";
  return 2;
}

std::string readNodes(const std::string& path, pet::PacsDirectory& directory) {
  std::ifstream stream(path);
  if (!stream) return "cannot open " + path;
  std::ostringstream text;
  text << stream.rdbuf();
  std::string error;
  if (!pet::loadPacsDirectory(text.str(), directory, error)) return error;
  return {};
}

void printStudies(const std::vector<pet::PacsStudy>& studies) {
  for (const pet::PacsStudy& study : studies) {
    std::cout << study.studyInstanceUid << " | " << study.studyDate << " | "
              << study.patientName << " | " << study.patientId << " | "
              << study.modalities << " | " << study.seriesCount << " series | "
              << study.studyDescription << "\n";
  }
  std::cout << "studies: " << studies.size() << "\n";
}

void printSeries(const std::vector<pet::PacsSeries>& series) {
  for (const pet::PacsSeries& entry : series) {
    std::cout << entry.seriesInstanceUid << " | " << entry.modality << " | #"
              << entry.seriesNumber << " | " << entry.imageCount << " images | "
              << entry.seriesDescription << "\n";
  }
  std::cout << "series: " << series.size() << "\n";
}

std::vector<std::filesystem::path> dicomFiles(const std::filesystem::path& path) {
  std::vector<std::filesystem::path> files;
  std::error_code code;
  if (std::filesystem::is_regular_file(path, code)) {
    files.push_back(path);
  } else if (std::filesystem::is_directory(path, code)) {
    for (const auto& entry : std::filesystem::recursive_directory_iterator(
             path, std::filesystem::directory_options::skip_permission_denied, code)) {
      if (entry.is_regular_file(code)) files.push_back(entry.path());
    }
  }
  return files;
}

}  // namespace

int main(int argc, char** argv) {
  std::vector<std::string> args(argv + 1, argv + argc);
  if (args.size() < 3 || args[0] != "--nodes") return usage();
  pet::PacsDirectory directory;
  const std::string nodesError = readNodes(args[1], directory);
  if (!nodesError.empty()) {
    std::cerr << "nodes: " << nodesError << "\n";
    return 1;
  }
  const std::string command = args[2];
  const char* localAeEnv = std::getenv("PET_LOCAL_AE");
  pet::PacsClient client(localAeEnv && *localAeEnv ? localAeEnv : "PETVIEWER");
  std::string error;

  if (command == "echo") {
    if (args.size() < 4) return usage();
    const pet::PacsNode* node = directory.find(args[3]);
    if (!node) {
      std::cerr << "unknown AE " << args[3] << "\n";
      return 1;
    }
    if (!client.echo(*node, error)) {
      std::cerr << "echo failed: " << error << "\n";
      return 1;
    }
    std::cout << "echo " << node->aeTitle << ": ok\n";
    return 0;
  }
  if (command == "find") {
    if (args.size() < 4) return usage();
    const pet::PacsNode* node = directory.find(args[3]);
    if (!node) {
      std::cerr << "unknown AE " << args[3] << "\n";
      return 1;
    }
    pet::PacsQuery query;
    for (std::size_t i = 4; i + 1 < args.size(); i += 2) {
      if (args[i] == "--patient") query.patientName = args[i + 1];
      if (args[i] == "--id") query.patientId = args[i + 1];
      if (args[i] == "--date") query.studyDate = args[i + 1];
      if (args[i] == "--study") query.studyInstanceUid = args[i + 1];
    }
    std::vector<pet::PacsStudy> studies;
    if (!client.findStudies(*node, query, studies, error)) {
      std::cerr << "find failed: " << error << "\n";
      return 1;
    }
    printStudies(studies);
    return 0;
  }
  if (command == "series") {
    if (args.size() < 5) return usage();
    const pet::PacsNode* node = directory.find(args[3]);
    if (!node) {
      std::cerr << "unknown AE " << args[3] << "\n";
      return 1;
    }
    std::vector<pet::PacsSeries> series;
    if (!client.findSeries(*node, args[4], series, error)) {
      std::cerr << "series failed: " << error << "\n";
      return 1;
    }
    printSeries(series);
    return 0;
  }
  if (command == "send") {
    if (args.size() < 5) return usage();
    const pet::PacsNode* node = directory.find(args[3]);
    if (!node) {
      std::cerr << "unknown AE " << args[3] << "\n";
      return 1;
    }
    const std::vector<std::filesystem::path> files = dicomFiles(args[4]);
    if (files.empty()) {
      std::cerr << "no DICOM files at " << args[4] << "\n";
      return 1;
    }
    std::size_t sent = 0;
    for (const std::filesystem::path& file : files) {
      if (!client.store(*node, file, error)) {
        std::cerr << "store failed for " << file.string() << ": " << error << "\n";
        return 1;
      }
      ++sent;
      std::cout << "sent " << sent << "/" << files.size() << ": " << file.filename().string() << "\n";
    }
    std::cout << "stored " << sent << " file(s) to " << node->aeTitle << "\n";
    return 0;
  }
  if (command == "forward") {
    if (args.size() < 6) return usage();
    const pet::PacsNode* source = directory.find(args[3]);
    const pet::PacsNode* destination = directory.find(args[4]);
    if (!source || !destination) {
      std::cerr << "unknown source or destination AE\n";
      return 1;
    }
    const bool viaLocal = args.size() > 6 && args[6] == "--via-local";
    bool ok = false;
    if (viaLocal) {
      pet::PacsProgress progress;
      progress.onFile = [](std::size_t done, std::size_t total) {
        std::cout << "stored " << done << "/" << total << "\n";
      };
      ok = client.forwardViaLocal(*source, *destination, args[5], directory, progress, error);
    } else {
      ok = client.forwardStudy(*source, destination->aeTitle, args[5], error);
    }
    if (!ok) {
      std::cerr << "forward failed: " << error << "\n";
      return 1;
    }
    std::cout << "forwarded study " << args[5] << " to " << destination->aeTitle << "\n";
    return 0;
  }
  if (command == "serve") {
    if (args.size() < 6) return usage();
    pet::PacsScpOptions options;
    options.aeTitle = args[3];
    options.port = static_cast<std::uint16_t>(std::strtoul(args[4].c_str(), nullptr, 10));
    options.folder = args[5];
    options.directory = directory;
    pet::PacsScp scp;
    if (!scp.start(options, error)) {
      std::cerr << "serve failed: " << error << "\n";
      return 1;
    }
    std::cout << "listening " << options.aeTitle << " on port " << scp.port()
              << ", folder " << options.folder << std::endl;
    while (true) std::this_thread::sleep_for(std::chrono::seconds(1));
  }
  return usage();
}
