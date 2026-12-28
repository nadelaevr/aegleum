#pragma once
// Чтение карт NIfTI-1 (.nii и .nii.gz) — формат результата Python-инструментов
// (внешние модули анализа). Нужен, чтобы карта из сайдкара
// ложилась слоем наложения, а её порог менялся в вьюере без пересчёта
// инструмента: сайдкар считает один раз, клиент двигает окно сколько угодно.
//
// Своя реализация, без внешних библиотек: заголовок 348 байт, оси из sform
// (или qform), значения приводятся к float. 3D и 4D (кадры времени):
// values хранит все кадры подряд, frames — число кадров.

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "dicom_series.hpp"

namespace pet {

struct NiftiVolume {
  int dim[3] = {0, 0, 0};
  int frames = 1;                       // 1 для 3D; >1 для 4D (время)
  float spacing[3] = {1.0f, 1.0f, 1.0f};  // мм на воксель
  float timeSpacing = 1.0f;             // шаг по кадрам (pixdim[4]), ед. как в файле
  float origin[3] = {0.0f, 0.0f, 0.0f};
  float direction[3][3] = {{1.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 1.0f}};
  // Кадры подряд: frame * voxelCount + z*y*x
  std::vector<float> values;
  float minValue = 0.0f;
  float maxValue = 0.0f;
  int activeFrame = 0;                  // текущий кадр для sample*

  std::size_t voxelCount() const {
    return static_cast<std::size_t>(dim[0]) * static_cast<std::size_t>(dim[1]) *
           static_cast<std::size_t>(dim[2]);
  }
  std::size_t frameCount() const { return static_cast<std::size_t>(std::max(1, frames)); }
  bool valid() const {
    return dim[0] > 0 && dim[1] > 0 && dim[2] > 0 && frames > 0 &&
           values.size() == voxelCount() * frameCount();
  }
  // Объём вокселя в мм³ — по модулю определителя, чтобы карта в LPS/RAS
  // давала одинаковый объём.
  double voxelMm3() const;
  // Ближайший воксель к точке в мм. false — точка вне объёма.
  bool sampleMm(const double mm[3], double& value) const;
  // Ближайший воксель по индексам (дробным), false — вне объёма.
  bool sampleIndex(const double index[3], double& value) const;
  // Скопировать один кадр (float) в out; false если кадр вне диапазона.
  bool extractFrame(int frame, std::vector<float>& out) const;
};

// Расширение .nii / .nii.gz (регистр не важен).
bool isNiftiPath(const std::string& path);

// data указывает на файл целиком: функция сама распакует gzip и разберёт
// заголовок. Так тест и вьюер читают кодом одним путём.
bool parseNifti(const std::uint8_t* data, std::size_t size, NiftiVolume& volume,
                std::string& error);

// Чтение файла с диска. Путь в UTF-8: на Windows fopen его не понимает,
// поэтому файл открывается через _wfopen.
bool loadNiftiFile(const std::string& path, NiftiVolume& volume, std::string& error);

// Сохранение объёма в несжатый NIfTI-1 (.nii, float32, sform_code=1).
bool saveNiftiFile(const std::string& path, const NiftiVolume& volume, std::string& error);

// Перевод аффина NIfTI из RAS в LPS без перестановки вокселей: нужно, когда
// базовая серия уже упакована через niftiToViewerVolume (с flip i/j), а карта
// сэмплируется в мм пациента.
void niftiAffineRasToLps(NiftiVolume& volume);

// Сечение карты по нормали мировой оси (0=X, 1=Y, 2=Z): номер вокселя вдоль
// ближайшей оси карты и два индекса в этой плоскости. Нужно отрисовке, чтобы
// не перебирать весь объём на каждый кадр.
struct NiftiSlice {
  int fixedAxis = 2;   // ось карты, идущая вдоль нормали
  int slice = 0;       // индекс вдоль неё
  int uAxis = 0;       // две оси плоскости
  int vAxis = 1;
  bool valid = false;
};
NiftiSlice niftiSliceForAxis(const NiftiVolume& volume, int worldAxis, const double mm[3]);

// NIfTI как основной объём вьюера (не только overlay): int16-воксели +
// геометрия в полях DicomSeries, чтобы окно/уровень, скролл и MPR работали
// тем же путём, что и для DICOM.
struct NiftiViewerVolume {
  DicomSeries series;
  std::vector<std::int16_t> voxels;  // width*height*depth, x fastest
  double valueScale = 1.0;           // исходное ≈ stored / valueScale + valueOffset
  double valueOffset = 0.0;
};

// Готовит серию и воксели для показа. pathUtf8 — только для подписи/UID.
bool niftiToViewerVolume(const NiftiVolume& src, const std::string& pathUtf8,
                         NiftiViewerVolume& out, std::string& error, int frame = 0);

}  // namespace pet
