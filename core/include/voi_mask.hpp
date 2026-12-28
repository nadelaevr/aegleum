#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace pet {

// Прямоугольная ограничивающая рамка в индексах вокселей (границы включены).
struct VoiBox {
  int x0 = 0, y0 = 0, z0 = 0;
  int x1 = 0, y1 = 0, z1 = 0;
};

enum class VoiConnectivity { Six = 6, Eighteen = 18, TwentySix = 26 };
enum class VoiComponent { Largest, Seed };

// Маска порогового VOI в сетке того объёма, по которому считали порог (КТ
// или ПЭТ). Значения — до SUV-калибровки; в вьюере статистика переводится
// отдельно через toSuv().
struct VoiMaskResult {
  int width = 0, height = 0, depth = 0;
  double spacing[3] = {1.0, 1.0, 1.0};   // мм на воксель
  // Маска хранится только по рамке box (dx*dy*dz), а не по всему объёму:
  // иначе на каждом движении мыши выделялись сотни мегабайт и КТ 512x512x400
  // заметно тормозила. Индексы — локальные, порядок x, y, z.
  VoiBox box;
  std::vector<std::uint8_t> mask;          // 1 — выбранный воксель, dx*dy*dz
  double threshold = 0.0;
  std::size_t voxels = 0;
  double volumeMm3 = 0.0;
  double mean = 0.0, max = 0.0, min = 0.0, sd = 0.0;
  // Индексы вокселя с максимумом в сетке объёма (не локальные в box).
  int maxX = 0, maxY = 0, maxZ = 0;
  bool hasMax = false;
  bool valid = false;
};

// Порог применяется в 3D, а не к текущему срезу. Внутри рамки отбираются
// воксели со значением >= threshold, затем остаётся крупнейшая связная
// компонента или компонента, содержащая seed. Связность 6/18/26.
VoiMaskResult thresholdVoi(const std::int16_t* values, std::size_t count,
                           int width, int height, int depth, const double spacing[3],
                           const VoiBox& box, double threshold,
                           VoiConnectivity connectivity = VoiConnectivity::Six,
                           VoiComponent component = VoiComponent::Largest,
                           const int seed[3] = nullptr);

// Граница проекции маски на плоскость: axis=2 — аксиальная (x,y),
// axis=1 — корональная (x,z), axis=0 — сагиттальная (y,z). Контур нужен,
// чтобы один и тот же VOI был виден во всех плоскостях MPR.
struct ContourPlane {
  int axis = 2;
  int width = 0, height = 0;
  std::vector<std::uint8_t> pixels;   // 1 — граница проекции
};
ContourPlane voiContour(const VoiMaskResult& mask, int axis);

// Граница сечения 3D-маски конкретным срезом: в отличие от проекции, контур
// меняется при листании и не «приклеен» к каждому кадру. mask — подрешётка
// box (dx*dy*dz), slice — индекс по нормали в индексах той же сетки, что box.
// Отрезки заданы в дробных индексах сетки (u,v), где u/v — две оси плоскости.
struct ContourSegment {
  double u0 = 0.0, v0 = 0.0, u1 = 0.0, v1 = 0.0;
};
std::vector<ContourSegment> voiContourSlice(const std::uint8_t* mask, const VoiBox& box,
                                            int axis, int slice);


}  // namespace pet
