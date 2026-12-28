// Дамп среза в сырые int16: нужен, чтобы сравнить наш декодер с эталонным
// построчно и найти место расхождения.
//
//   slice_dump <папка или файл> <номер среза> <выходной .bin>
#include <cstdio>
#include <cstdlib>
#include <string>

#include "dicom_series.hpp"

int main(int argc, char** argv) {
  if (argc < 4) {
    std::fprintf(stderr, "usage: %s <dicom folder> <slice index> <out.bin>\n", argv[0]);
    return 2;
  }
  pet::DicomSeries series;
  std::string error;
  if (!pet::scanDicom(argv[1], series, error)) {
    std::fprintf(stderr, "scan: %s\n", error.c_str());
    return 1;
  }
  const int index = std::atoi(argv[2]);
  if (index < 0 || index >= static_cast<int>(series.slices.size())) {
    std::fprintf(stderr, "slice %d out of range\n", index);
    return 1;
  }
  pet::DicomPixels pixels;
  const pet::DicomSlice& slice = series.slices[static_cast<std::size_t>(index)];
  if (!pet::loadDicomSlice(slice.path, series, pixels, error, slice.frame)) {
    std::fprintf(stderr, "decode: %s\n", error.c_str());
    return 1;
  }
  std::FILE* stream = std::fopen(argv[3], "wb");
  if (!stream) return 1;
  std::fwrite(pixels.hu.data(), sizeof(std::int16_t), pixels.hu.size(), stream);
  std::fclose(stream);
  std::printf("%dx%d -> %s\n", pixels.width, pixels.height, argv[3]);
  return 0;
}
