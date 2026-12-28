#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "dicom_series.hpp"
#include "measurements.hpp"
#include "volume_grid.hpp"

namespace pet {

// Разбор DICOM TM ("HHMMSS", "HHMMSS.FFFFFF") в секунды от полуночи.
// ok = false, если строка пустая или не похожа на время.
double parseDicomTime(const std::string& text, bool& ok);

// Разбор DICOM DA ("YYYYMMDD") в дни от 1970-01-01; DT тоже понимается
// (берутся первые восемь цифр). ok = false, если даты нет.
long parseDicomDate(const std::string& text, bool& ok);

// Калибровка SUVbw по метаданным ПЭТ-серии.
//
//   SUVbw = C × W / D(t)
//
// где C — концентрация активности (Bq/мл, то есть значение вокселя после
// Rescale Slope/Intercept), W — масса тела в граммах, D(t) — введённая
// активность, приведённая по распаду к тому моменту, к которому приведены
// сами пиксели. Момент выбирается по DecayCorrection: START — SeriesTime,
// NONE — AcquisitionTime, ADMIN — время инъекции.
// Какой массой нормируется SUV: масса тела (SUVbw) или тощая масса
// (SUVlbm). Формулы разные, множитель отличается в 1.3–1.6 раза, поэтому
// выбранный вариант пишется в калибровку и на кадр.
enum class SuvNormalization { BodyWeight = 0, LeanBodyMass = 1 };

struct SuvCalibration {
  bool available = false;
  SuvNormalization normalization = SuvNormalization::BodyWeight;
  double normalizedMassKg = 0.0;  // масса, вошедшая в множитель; 0 — неизвестна
  bool sexAssumed = false;        // LBM посчитана без пола (среднее двух формул)
  std::string massNote;           // оговорка по массе (например, пол не указан)
  // SUV = значение вокселя × factor (значение — Bq/мл).
  double factor = 0.0;
  double decayFactor = 1.0;     // exp(-λΔt): во сколько раз доза меньше к скану
  double elapsedSeconds = 0.0;  // Δt от инъекции до опорного момента
  bool decayCorrected = false;  // доза приведена по распаду
  bool referenceAssumed = false;  // режим DecayCorrection не указан
  bool unitsAssumed = false;      // Units не указаны, приняты Bq/мл
  std::string reference;          // к чему приведены пиксели
  std::string note;               // почему SUV недоступен или оговорка
};

// Тощая масса тела по Janmahasatian (2005) — формула, по которой считают
// SUVlbm вендорные пакеты:
//
//   BMI = W / H²
//   LBM(м) = 9270 × W / (6680 + 216 × BMI)
//   LBM(ж) = 9270 × W / (8780 + 244 × BMI)
//
// Нужны вес, рост и пол. Если пол не указан, берётся среднее двух формул —
// это оговорка, а не норма: она попадает в note и на кадр.
struct LbmEstimate {
  bool available = false;
  double valueKg = 0.0;
  bool sexAssumed = false;
  std::string note;
};

LbmEstimate leanBodyMass(const PetInfo& info);

// "SUVbw" / "SUVlbm" — для подписей на кадре и в отчёте.
const char* suvNormalizationName(SuvNormalization normalization);

// Калибровка без аргумента — SUVbw, как раньше: старые вызовы не ломаются.
SuvCalibration calibrateSuv(const PetInfo& info);
SuvCalibration calibrateSuv(const PetInfo& info, SuvNormalization normalization);

// Перевод статистики в единицы SUV: масштабируются среднее, минимум, максимум
// и SD; площадь/объём не трогаем — они не про активность.
MeasurementStats toSuv(const MeasurementStats& stats, const SuvCalibration& calibration);

// SUVpeak: максимальное среднее по сфере объёмом peakMl (по умолчанию 1 см³,
// радиус ≈ 6.2 мм). Центры перебираются по вокселям внутри VOI; сфера
// старается не вылезать за его границы — иначе пик завышается на мелких очагах.
struct SuvPeak {
  bool valid = false;
  double peak = 0.0;
  std::size_t voxels = 0;     // вокселей в лучшей сфере
  double centreMm[3] = {0.0, 0.0, 0.0};
};

SuvPeak suvPeakSphere(const VolumeGrid& grid, const std::int16_t* voxels, std::size_t voxelCount,
                      const double centreMm[3], double radiusMm, double peakMl = 1.0);

}  // namespace pet
