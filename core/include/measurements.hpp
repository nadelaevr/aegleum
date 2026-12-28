#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

#include "volume_grid.hpp"

namespace pet {

// Измерения вьюера: линейка, ROI по плоскости и VOI по объёму. Значения
// считаются по исходным вокселям (до окна/уровня и карт цвета), чтобы цифры
// не зависели от того, как картинка настроена на экране.
// Распределение значений внутри ROI/VOI: клиницисту нужна не только средняя
// цифра, но и форма распределения — по ней видно гетерогенность очага и
// наличие «хвоста» высоких значений. Корзины равномерные от low до high.
struct ValueHistogram {
  int bins = 0;
  double low = 0.0;
  double high = 0.0;
  std::vector<std::uint32_t> counts;
  bool valid() const { return bins > 0 && counts.size() == static_cast<std::size_t>(bins); }
  // Индекс самой населённой корзины; -1, если гистограммы нет.
  int peakBin() const;
  // Доля корзин с ненулевым счётом: 1.0 — значения заполняют весь диапазон,
  // малое значение — узкий пик.
  double occupiedFraction() const;
};

struct MeasurementStats {
  std::size_t count = 0;
  double mean = 0.0;
  double min = 0.0;
  double max = 0.0;
  double sd = 0.0;
  // Площадь области в мм² для ROI, объём в мм³ для VOI.
  double extent = 0.0;
  // Распределение тех же значений, по которым посчитаны mean/min/max/sd.
  // Заполняется в тех же единицах, что и статистика: после toSuv она тоже
  // масштабируется.
  ValueHistogram histogram;
  bool valid = false;
};

// Длина отрезка в мм по разнице экранных/пиксельных координат и шагу пикселя.
double distanceMm(double dx, double dy, double spacingX, double spacingY);

// Статистика по готовому набору значений. Нужна, когда пиксели не лежат в
// плоскости среза, а сэмплируются из другого объёма: ROI по ПЭТ во фьюжне.
MeasurementStats collectValues(const std::vector<double>& values, double unitExtent);

// Статистика по эллипсу с центром (cx, cy) и полуосями (rx, ry) в пикселях
// изображения. Пиксель считается внутри по его центру (x + 0.5, y + 0.5).
MeasurementStats roiEllipse(const std::int16_t* pixels, std::size_t count, int width, int height,
                            double cx, double cy, double rx, double ry, double spacingX,
                            double spacingY);

// Статистика по прямоугольнику [x0,x1) × [y0,y1) в пикселях.
MeasurementStats roiRectangle(const std::int16_t* pixels, std::size_t count, int width, int height,
                              double x0, double y0, double x1, double y1, double spacingX,
                              double spacingY);

// 2D ROI на срезе базовой серии (достаточно её геометрии — воксели основы
// могут быть ещё не загружены в память), значения сэмплируются в объёме ПЭТ
// по координатам пациента (LPS).
MeasurementStats roiEllipseOnSlice(const VolumeGrid& baseGeometry, int sliceIndex,
                                   const VolumeGrid& petVolume,
                                   double cx, double cy, double rx, double ry);

MeasurementStats roiRectangleOnSlice(const VolumeGrid& baseGeometry, int sliceIndex,
                                     const VolumeGrid& petVolume,
                                     double left, double top, double right, double bottom);

// VOI: сфера в миллиметрах в координатах пациента (LPS). Воксели могут лежать
// во внешнем буфере — вьюер держит объём отдельно от геометрии.
MeasurementStats voiSphere(const VolumeGrid& grid, const std::int16_t* voxels,
                           std::size_t voxelCount, const double centreMm[3], double radiusMm);

// VOI: параллелепипед с центром centreMm и размерами sizeMm по осям LPS.
MeasurementStats voiBox(const VolumeGrid& grid, const std::int16_t* voxels,
                        std::size_t voxelCount, const double centreMm[3], const double sizeMm[3]);

}  // namespace pet
