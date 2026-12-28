#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace pet {

// Объём для 3D-проекции: воксели подряд, x — самый быстрый индекс.
struct VolumeGeometry {
  int width = 0;
  int height = 0;
  int depth = 0;
  double spacingX = 1.0;   // мм на воксель по x
  double spacingY = 1.0;
  double spacingZ = 1.0;
};

struct MipParams {
  double yawDegrees = 0.0;    // поворот вокруг вертикальной оси
  double pitchDegrees = 0.0;  // наклон
  double zoom = 1.0;          // 1 — объём целиком в кадре, больше — ближе
  int width = 256;            // размер картинки
  int height = 256;
  double windowWidth = 400.0;
  double windowLevel = 40.0;
  double opacity = 1.0;       // запас на будущее: доля прозрачности (MIP не использует)
  int threads = 0;            // 0 — по числу ядер; 1 — принудительно один поток
  // Ориентация среза в координатах пациента (DICOM LPS): направление строки,
  // направление столбца и нормаль к срезам. По ним камера ставится
  // анатомически, а не по осям массива: иначе сагиттальная серия открывается
  // «лёжа на боку». Единичная матрица — оси массива совпадают с пациентом.
  double rowDirection[3] = {1.0, 0.0, 0.0};
  double columnDirection[3] = {0.0, 1.0, 0.0};
  double normalDirection[3] = {0.0, 0.0, 1.0};
};

// Объёмный рендер (VR): луч идёт сквозь объём и накапливает цвет с
// прозрачностью, а яркость считается по градиенту плотности. Это то, что
// называют «3D с освещением»: кости и сосуды выглядят объёмно, а не как
// плоская тень, как в MIP.
struct VrParams {
  double yawDegrees = 0.0;
  double pitchDegrees = 0.0;
  double zoom = 1.0;
  int width = 256;
  int height = 256;
  double windowWidth = 400.0;
  double windowLevel = 40.0;
  double stepMm = 2.0;        // шаг луча: мельче — лучше и намного дольше
  double opacity = 0.85;      // максимальная непрозрачность вокселя
  double gamma = 1.4;         // контраст непрозрачности
  double ambient = 0.18;      // доля рассеянного света
  double diffuse = 0.72;
  double specular = 0.35;
  double lightYawDegrees = -35.0;   // положение источника света
  double lightPitchDegrees = 30.0;
  bool hotIron = false;       // раскраска результата: серая или hot iron
  int threads = 0;
  double rowDirection[3] = {1.0, 0.0, 0.0};
  double columnDirection[3] = {0.0, 1.0, 0.0};
  double normalDirection[3] = {0.0, 0.0, 1.0};
};

// Проекция максимальной интенсивности (MIP): для каждого пикселя картинки
// вдоль луча берётся самый яркий воксель. Это первый шаг к 3D: он не требует
// ни нормалей, ни освещения, но уже показывает объём и хорошо работает на
// PET/CT.
bool renderMip(const std::int16_t* voxels, const VolumeGeometry& geometry, const MipParams& params,
               std::vector<std::uint8_t>& out, std::string& error);

// RGB (3 байта на пиксель). Освещение делает картинку читаемой, но стоит
// шести дополнительных выборок на шаг, поэтому VR на процессоре заметно
// тяжелее MIP — для плавного вращения он считается на видеокарте.
bool renderVr(const std::int16_t* voxels, const VolumeGeometry& geometry, const VrParams& params,
              std::vector<std::uint8_t>& rgb, std::string& error);

}  // namespace pet
