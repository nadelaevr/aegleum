#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "dicom_series.hpp"

namespace pet {

// Объём в координатах пациента (DICOM LPS, мм): воксели плюс геометрия, по
// которой их можно пересчитать в миллиметры и обратно. Одна и та же структура
// годится и для КТ, и для ПЭТ — поэтому по ней работает и MPR, и фьюжн.
struct VolumeGrid {
  int width = 0;   // столбцы
  int height = 0;  // строки
  int depth = 0;   // срезы
  std::vector<std::int16_t> voxels;  // x — самый быстрый индекс

  double spacingX = 1.0;  // мм между столбцами
  double spacingY = 1.0;  // мм между строками
  double spacingZ = 1.0;  // мм между срезами

  // Позиция вокселя (0,0,0) в мм LPS — это ImagePositionPatient первого
  // среза, центр его первого пикселя.
  double origin[3] = {0.0, 0.0, 0.0};
  double rowDirection[3] = {1.0, 0.0, 0.0};
  double columnDirection[3] = {0.0, 1.0, 0.0};
  double normalDirection[3] = {0.0, 0.0, 1.0};

  std::size_t pixelCount() const {
    return static_cast<std::size_t>(width) * static_cast<std::size_t>(height);
  }
  std::size_t size() const { return pixelCount() * static_cast<std::size_t>(depth); }
  bool empty() const { return width <= 0 || height <= 0 || depth <= 0 || voxels.size() < size(); }

  std::int16_t at(int x, int y, int z) const {
    return voxels[(static_cast<std::size_t>(z) * static_cast<std::size_t>(height) +
                   static_cast<std::size_t>(y)) *
                      static_cast<std::size_t>(width) +
                  static_cast<std::size_t>(x)];
  }
};

// Заполняет только геометрию, без чтения вокселей. Нужно тем, у кого объём
// уже лежит в своём буфере с такой же раскладкой: вьюеры держат его в
// int16-массиве, и копировать сотни мегабайт ради одной геометрии незачем.
void fillVolumeGeometry(const DicomSeries& series, int width, int height, int depth,
                        VolumeGrid& grid);

// Собирает объём из всех срезов серии. Цветные серии не годятся: у них нет HU,
// и MPR/фьюжн по ним не строятся.
bool buildVolumeGrid(const DicomSeries& series, VolumeGrid& grid, std::string& error);

// Точка центра пикселя (column, row) среза slice в мм LPS.
void volumePointMm(const VolumeGrid& grid, int column, int row, int slice, double out[3]);

// Трилинейная выборка по точке в мм. За границами объёма возвращает false.
bool sampleVolumeMm(const VolumeGrid& grid, const double pointMm[3], double& value);

// Воксельный индекс для точки в мм; за границами возвращает false.
bool volumeIndex(const VolumeGrid& grid, const double pointMm[3], double out[3]);

}  // namespace pet
