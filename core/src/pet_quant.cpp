#include "pet_quant.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <vector>

namespace pet {
namespace {

constexpr double kPi = 3.14159265358979323846;

std::string trimmed(std::string text) {
  while (!text.empty() && (text.back() == '\0' || text.back() == ' ')) text.pop_back();
  while (!text.empty() && text.front() == ' ') text.erase(text.begin());
  return text;
}

std::string upperCase(std::string text) {
  for (char& c : text) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
  return text;
}

// Только цифры до дробной части: "093000.500000" → "093000".
std::string digitsBeforeFraction(const std::string& text) {
  std::string digits;
  for (char c : text) {
    if (c == '.') break;
    if (std::isdigit(static_cast<unsigned char>(c))) digits.push_back(c);
  }
  return digits;
}

// Дни от 1970-01-01 для даты YYYYMMDD (алгоритм Говарда Хиннанта).
long daysFromCivil(int year, unsigned month, unsigned day) {
  year -= month <= 2 ? 1 : 0;
  const int era = (year >= 0 ? year : year - 399) / 400;
  const unsigned yoe = static_cast<unsigned>(year - era * 400);
  const unsigned doy = (153u * (month + (month > 2 ? -3 : 9)) + 2u) / 5u + day - 1u;
  const unsigned doe = yoe * 365u + yoe / 4u - yoe / 100u + doy;
  return era * 146097L + static_cast<long>(doe) - 719468L;
}

// Индекс вокселя вдоль осей объёма для точки в мм. Оси ортонормированы,
// поэтому проекции не зависят друг от друга и это просто скалярные
// произведения, а не обратная матрица.
bool projectPoint(const VolumeGrid& grid, const double pointMm[3], double out[3]) {
  if (grid.spacingX <= 0.0 || grid.spacingY <= 0.0 || grid.spacingZ <= 0.0) return false;
  double delta[3];
  for (int i = 0; i < 3; ++i) delta[i] = pointMm[i] - grid.origin[i];
  const auto dot = [&](const double axis[3]) {
    return axis[0] * delta[0] + axis[1] * delta[1] + axis[2] * delta[2];
  };
  out[0] = dot(grid.rowDirection) / grid.spacingX;
  out[1] = dot(grid.columnDirection) / grid.spacingY;
  out[2] = dot(grid.normalDirection) / grid.spacingZ;
  return true;
}

}  // namespace

double parseDicomTime(const std::string& text, bool& ok) {
  ok = false;
  std::string digits = digitsBeforeFraction(trimmed(text));
  if (digits.size() >= 14) {
    // DT (YYYYMMDDHHMMSS): время идёт после даты.
    digits = digits.substr(8, 6);
  } else if (digits.size() > 6) {
    digits = digits.substr(0, 6);
  }
  if (digits.size() < 2) return 0.0;
  const auto numberAt = [&](std::size_t from, std::size_t count) {
    int value = 0;
    for (std::size_t i = from; i < from + count; ++i) {
      if (i >= digits.size()) return 0;
      value = value * 10 + (digits[i] - '0');
    }
    return value;
  };
  const int hours = numberAt(0, 2);
  const int minutes = digits.size() >= 4 ? numberAt(2, 2) : 0;
  const int seconds = digits.size() >= 6 ? numberAt(4, 2) : 0;
  if (hours > 23 || minutes > 59 || seconds > 60) return 0.0;
  ok = true;
  return static_cast<double>(hours) * 3600.0 + static_cast<double>(minutes) * 60.0 +
         static_cast<double>(seconds);
}

long parseDicomDate(const std::string& text, bool& ok) {
  ok = false;
  const std::string digits = digitsBeforeFraction(trimmed(text));
  if (digits.size() < 8) return 0;
  const int year = (digits[0] - '0') * 1000 + (digits[1] - '0') * 100 + (digits[2] - '0') * 10 +
                   (digits[3] - '0');
  const int month = (digits[4] - '0') * 10 + (digits[5] - '0');
  const int day = (digits[6] - '0') * 10 + (digits[7] - '0');
  if (year < 1900 || month < 1 || month > 12 || day < 1 || day > 31) return 0;
  ok = true;
  return daysFromCivil(year, static_cast<unsigned>(month), static_cast<unsigned>(day));
}

const char* suvNormalizationName(SuvNormalization normalization) {
  return normalization == SuvNormalization::LeanBodyMass ? "SUVlbm" : "SUVbw";
}

LbmEstimate leanBodyMass(const PetInfo& info) {
  LbmEstimate out;
  const double weight = info.weightKg;
  const double height = info.heightMeters;
  if (!(weight > 0.0)) {
    out.note = "нет веса пациента (0010,1030)";
    return out;
  }
  if (!(height > 0.0)) {
    out.note = "нет роста пациента (0010,1020): SUVlbm не считается";
    return out;
  }
  // Рост 0.5 м и ниже — это уже не человек, а испорченный тег.
  if (height < 0.5 || height > 2.8) {
    out.note = "рост " + std::to_string(height) + " м вне разумных пределов";
    return out;
  }
  const double bmi = weight / (height * height);
  const auto janmahasatian = [&](bool male) {
    return male ? 9270.0 * weight / (6680.0 + 216.0 * bmi)
                : 9270.0 * weight / (8780.0 + 244.0 * bmi);
  };
  const std::string sex = upperCase(trimmed(info.sex));
  double lbm = 0.0;
  if (sex == "M") {
    lbm = janmahasatian(true);
  } else if (sex == "F") {
    lbm = janmahasatian(false);
  } else {
    // Пол пустой или "O": единой формулы нет, берём среднее и говорим об этом.
    lbm = 0.5 * (janmahasatian(true) + janmahasatian(false));
    out.sexAssumed = true;
    out.note = sex.empty() ? "пол не указан (0010,0040): LBM — среднее двух формул"
                           : "пол \"" + trimmed(info.sex) + "\": LBM — среднее двух формул";
  }
  if (!(lbm > 0.0) || !std::isfinite(lbm)) {
    if (out.note.empty()) out.note = "LBM получилась неположительной";
    return out;
  }
  // Проверка на здравый смысл. LBM не может быть больше массы тела, а при
  // весе 30–250 кг выходить за 20–120 кг значит, что рост записан в
  // сантиметрах, перепутан с другим полем или формула ушла вразнос.
  if (lbm < 20.0 || lbm > 120.0 || lbm >= weight) {
    out.note = "LBM " + std::to_string(static_cast<int>(std::lround(lbm))) +
               " кг вне разумных пределов: проверьте рост и вес";
    return out;
  }
  out.valueKg = lbm;
  out.available = true;
  return out;
}

SuvCalibration calibrateSuv(const PetInfo& info) {
  return calibrateSuv(info, SuvNormalization::BodyWeight);
}

SuvCalibration calibrateSuv(const PetInfo& info, SuvNormalization normalization) {
  SuvCalibration out;
  out.normalization = normalization;
  const std::string units = upperCase(trimmed(info.units));
  if (!units.empty() && units != "BQML") {
    out.note = units == "CNTS" ? "ПЭТ в счётных единицах (CNTS): SUV не считается"
                               : "единицы " + trimmed(info.units) + ": SUV не считается";
    return out;
  }
  out.unitsAssumed = units.empty();
  if (!(info.weightKg > 0.0)) {
    out.note = "нет веса пациента (0010,1030)";
    return out;
  }
  // Масса в формуле SUV: вес тела или LBM. Проверяем её до дозы, потому что
  // без роста/пола причина отказа относится именно к массе.
  double massKg = info.weightKg;
  if (normalization == SuvNormalization::LeanBodyMass) {
    const LbmEstimate lbm = leanBodyMass(info);
    if (!lbm.available) {
      out.note = lbm.note;
      return out;
    }
    massKg = lbm.valueKg;
    out.massNote = lbm.note;
    out.sexAssumed = lbm.sexAssumed;
  }
  out.normalizedMassKg = massKg;
  if (!(info.totalDoseBq > 0.0)) {
    out.note = "нет введённой активности (0018,1074)";
    return out;
  }

  bool okInject = false;
  bool okSeries = false;
  bool okAcquisition = false;
  const double inject = parseDicomTime(info.injectionTime, okInject);
  const double series = parseDicomTime(info.seriesTime, okSeries);
  const double acquisition = parseDicomTime(info.acquisitionTime, okAcquisition);

  bool okSeriesDate = false;
  bool okAcquisitionDate = false;
  bool okInjectDate = false;
  const long seriesDay = parseDicomDate(info.seriesDate, okSeriesDate);
  const long acquisitionDay = parseDicomDate(info.acquisitionDate, okAcquisitionDate);
  const long injectDay = parseDicomDate(info.injectionTime, okInjectDate);

  const std::string correction = upperCase(trimmed(info.decayCorrection));
  out.reference = correction;

  // Момент, к которому приведены значения пикселей.
  double reference = 0.0;
  bool hasReference = false;
  long referenceDay = 0;
  bool hasReferenceDay = false;
  if (correction == "ADMIN" && okInject) {
    reference = inject;
    hasReference = true;
    referenceDay = injectDay;
    hasReferenceDay = okInjectDate;
  } else if (correction == "NONE" && okAcquisition) {
    reference = acquisition;
    hasReference = true;
    referenceDay = acquisitionDay;
    hasReferenceDay = okAcquisitionDate;
  } else if (okSeries) {
    reference = series;
    hasReference = true;
    referenceDay = seriesDay;
    hasReferenceDay = okSeriesDate;
    out.referenceAssumed = correction.empty();
  } else if (okAcquisition) {
    reference = acquisition;
    hasReference = true;
    referenceDay = acquisitionDay;
    hasReferenceDay = okAcquisitionDate;
    out.referenceAssumed = correction.empty();
  }

  if (okInject && hasReference && info.halfLifeS > 0.0) {
    double elapsed = reference - inject;
    if (hasReferenceDay && okInjectDate) {
      elapsed += 86400.0 * static_cast<double>(referenceDay - injectDay);
    }
    if (elapsed < 0.0) {
      if (elapsed > -600.0) {
        // Часы округлены до минуты: инъекция «на пять секунд позже» скана —
        // это ноль, а не полночь накануне.
        elapsed = 0.0;
      } else {
        // Без дат отрицательная разница значит, что инъекция была накануне.
        while (elapsed < 0.0) elapsed += 86400.0;
      }
    }
    // Больше шести часов между инъекцией и сканом не бывает: это признак
    // того, что время записано в другом часовом поясе или перепутано.
    if (elapsed <= 6.0 * 3600.0) {
      out.elapsedSeconds = elapsed;
      out.decayFactor = std::exp(-std::log(2.0) * elapsed / info.halfLifeS);
      out.decayCorrected = true;
    } else {
      out.note = "время инъекции и скана не согласуются (Δt " +
                 std::to_string(static_cast<int>(elapsed / 60.0)) + " мин)";
    }
  } else if (info.halfLifeS > 0.0) {
    out.note = "нет времени инъекции: доза без поправки на распад";
  }

  if (!(out.decayFactor > 0.0) || !std::isfinite(out.decayFactor)) out.decayFactor = 1.0;
  const double dose = info.totalDoseBq * out.decayFactor;
  out.factor = massKg * 1000.0 / dose;
  out.available = std::isfinite(out.factor) && out.factor > 0.0;
  if (!out.available && out.note.empty()) {
    out.note = normalization == SuvNormalization::LeanBodyMass ? "не удалось посчитать SUVlbm"
                                                              : "не удалось посчитать SUVbw";
  }
  return out;
}

MeasurementStats toSuv(const MeasurementStats& stats, const SuvCalibration& calibration) {
  MeasurementStats out = stats;
  if (!stats.valid || !calibration.available) return out;
  out.mean = stats.mean * calibration.factor;
  out.min = stats.min * calibration.factor;
  out.max = stats.max * calibration.factor;
  out.sd = stats.sd * calibration.factor;
  // Гистограмма обязана остаться в тех же единицах, что и подписи, иначе
  // ось графика врёт относительно SUV ср/макс.
  out.histogram.low = stats.histogram.low * calibration.factor;
  out.histogram.high = stats.histogram.high * calibration.factor;
  return out;
}

SuvPeak suvPeakSphere(const VolumeGrid& grid, const std::int16_t* voxels, std::size_t voxelCount,
                      const double centreMm[3], double radiusMm, double peakMl) {
  SuvPeak out;
  if (voxels == nullptr || peakMl <= 0.0 || radiusMm <= 0.0) return out;
  if (grid.width <= 0 || grid.height <= 0 || grid.depth <= 0) return out;
  if (voxelCount < grid.size()) return out;

  double centre[3];
  if (!projectPoint(grid, centreMm, centre)) return out;
  // projectPoint отдаёт индексы вокселей, а ниже всё считается в миллиметрах
  // (z * spacing). Без перевода центр VOI «уезжал» к началу координат при
  // шаге вокселя ≠ 1 мм, и SUVpeak считался по чужой, холодной ткани (≈0).
  centre[0] *= grid.spacingX;
  centre[1] *= grid.spacingY;
  centre[2] *= grid.spacingZ;

  const double peakRadius = std::cbrt(3.0 * peakMl * 1000.0 / (4.0 * kPi));
  // Сфера 1 см³ не должна вылезать за VOI: иначе на мелком очаге пик
  // считается по соседней «нормальной» ткани и завышается.
  const double candidateRadius = std::max(radiusMm - peakRadius, 0.0);

  const double maxSpacing = std::max({grid.spacingX, grid.spacingY, grid.spacingZ});
  int step = std::max(1, static_cast<int>(peakRadius / (2.0 * maxSpacing)));

  const auto axisCount = [&](double halfMm, double spacing, int s) {
    const long span = static_cast<long>(std::floor(halfMm / spacing / s)) * 2 + 1;
    return std::max(span, 1L);
  };
  // Ограничиваем перебор: VOI в 15 см с шагом 1 мм иначе даёт миллионы
  // кандидатов, а вьюер зовёт это на UI-потоке при постановке сферы.
  while (step < 64 &&
         axisCount(candidateRadius, grid.spacingX, step) *
                 axisCount(candidateRadius, grid.spacingY, step) *
                 axisCount(candidateRadius, grid.spacingZ, step) >
             1024) {
    ++step;
  }

  const double spacing[3] = {grid.spacingX, grid.spacingY, grid.spacingZ};
  const int limit[3] = {grid.width, grid.height, grid.depth};

  // Среднее по сфере с центром в вокселе (ix, iy, iz).
  const auto sphereMean = [&](int ix, int iy, int iz, std::size_t& count) {
    const double origin[3] = {static_cast<double>(ix) * spacing[0],
                              static_cast<double>(iy) * spacing[1],
                              static_cast<double>(iz) * spacing[2]};
    int from[3];
    int to[3];
    for (int axis = 0; axis < 3; ++axis) {
      from[axis] = static_cast<int>(std::floor((origin[axis] - peakRadius) / spacing[axis]));
      to[axis] = static_cast<int>(std::ceil((origin[axis] + peakRadius) / spacing[axis]));
      from[axis] = std::clamp(from[axis], 0, limit[axis] - 1);
      to[axis] = std::clamp(to[axis], 0, limit[axis] - 1);
    }
    double sum = 0.0;
    count = 0;
    for (int z = from[2]; z <= to[2]; ++z) {
      const double dz = static_cast<double>(z) * spacing[2] - origin[2];
      for (int y = from[1]; y <= to[1]; ++y) {
        const double dy = static_cast<double>(y) * spacing[1] - origin[1];
        for (int x = from[0]; x <= to[0]; ++x) {
          const double dx = static_cast<double>(x) * spacing[0] - origin[0];
          if (dx * dx + dy * dy + dz * dz > peakRadius * peakRadius) continue;
          sum += static_cast<double>(
              voxels[(static_cast<std::size_t>(z) * static_cast<std::size_t>(grid.height) +
                      static_cast<std::size_t>(y)) *
                         static_cast<std::size_t>(grid.width) +
                     static_cast<std::size_t>(x)]);
          ++count;
        }
      }
    }
    return count > 0 ? sum / static_cast<double>(count) : 0.0;
  };

  double best = 0.0;
  std::size_t bestCount = 0;
  int bestIndex[3] = {0, 0, 0};
  bool found = false;
  const double limitRadius = candidateRadius;

  int from[3] = {
      std::clamp(static_cast<int>(std::floor((centre[0] - limitRadius) / spacing[0])), 0,
                 grid.width - 1),
      std::clamp(static_cast<int>(std::floor((centre[1] - limitRadius) / spacing[1])), 0,
                 grid.height - 1),
      std::clamp(static_cast<int>(std::floor((centre[2] - limitRadius) / spacing[2])), 0,
                 grid.depth - 1),
  };
  int to[3] = {
      std::clamp(static_cast<int>(std::ceil((centre[0] + limitRadius) / spacing[0])), 0,
                 grid.width - 1),
      std::clamp(static_cast<int>(std::ceil((centre[1] + limitRadius) / spacing[1])), 0,
                 grid.height - 1),
      std::clamp(static_cast<int>(std::ceil((centre[2] + limitRadius) / spacing[2])), 0,
                 grid.depth - 1),
  };

  // Сначала находим воксель с максимумом в VOI и сужаем перебор центров
  // пика вокруг него. Полный перебор по большому VOI на UI-потоке «думал»
  // секунды перед появлением сферы.
  {
    double maxValue = -1e30;
    int maxIjk[3] = {from[0], from[1], from[2]};
    bool haveMax = false;
    const int coarse = std::max(step, 2);
    for (int z = from[2]; z <= to[2]; z += coarse) {
      const double dz = static_cast<double>(z) * spacing[2] - centre[2];
      for (int y = from[1]; y <= to[1]; y += coarse) {
        const double dy = static_cast<double>(y) * spacing[1] - centre[1];
        for (int x = from[0]; x <= to[0]; x += coarse) {
          const double dx = static_cast<double>(x) * spacing[0] - centre[0];
          if (dx * dx + dy * dy + dz * dz > radiusMm * radiusMm + 1e-9) continue;
          const double value = static_cast<double>(
              voxels[(static_cast<std::size_t>(z) * static_cast<std::size_t>(grid.height) +
                      static_cast<std::size_t>(y)) *
                         static_cast<std::size_t>(grid.width) +
                     static_cast<std::size_t>(x)]);
          if (!haveMax || value > maxValue) {
            haveMax = true;
            maxValue = value;
            maxIjk[0] = x; maxIjk[1] = y; maxIjk[2] = z;
          }
        }
      }
    }
    if (haveMax) {
      const double refineMm = std::max(peakRadius * 3.0, maxSpacing * 4.0);
      for (int axis = 0; axis < 3; ++axis) {
        const double origin = static_cast<double>(maxIjk[axis]) * spacing[axis];
        from[axis] = std::clamp(static_cast<int>(std::floor((origin - refineMm) / spacing[axis])),
                                from[axis], to[axis]);
        to[axis] = std::clamp(static_cast<int>(std::ceil((origin + refineMm) / spacing[axis])),
                              from[axis], to[axis]);
      }
    }
  }

  for (int z = from[2]; z <= to[2]; z += step) {
    const double dz = static_cast<double>(z) * spacing[2] - centre[2];
    for (int y = from[1]; y <= to[1]; y += step) {
      const double dy = static_cast<double>(y) * spacing[1] - centre[1];
      for (int x = from[0]; x <= to[0]; x += step) {
        const double dx = static_cast<double>(x) * spacing[0] - centre[0];
        if (dx * dx + dy * dy + dz * dz > limitRadius * limitRadius + 1e-9) continue;
        std::size_t count = 0;
        const double mean = sphereMean(x, y, z, count);
        if (!found || mean > best) {
          found = true;
          best = mean;
          bestCount = count;
          bestIndex[0] = x;
          bestIndex[1] = y;
          bestIndex[2] = z;
        }
      }
    }
  }

  // Если VOI меньше сферы 1 см³, кандидатов с уменьшенным радиусом нет:
  // берём воксель, ближайший к центру.
  if (!found) {
    int index[3];
    for (int axis = 0; axis < 3; ++axis) {
      index[axis] = std::clamp(static_cast<int>(std::lround(centre[axis])), 0, limit[axis] - 1);
    }
    std::size_t count = 0;
    best = sphereMean(index[0], index[1], index[2], count);
    bestCount = count;
    bestIndex[0] = index[0];
    bestIndex[1] = index[1];
    bestIndex[2] = index[2];
    found = count > 0;
  }

  out.valid = found;
  out.peak = best;
  out.voxels = bestCount;
  for (int axis = 0; axis < 3; ++axis) {
    out.centreMm[axis] = grid.origin[axis] + grid.rowDirection[axis] * spacing[0] * bestIndex[0] +
                         grid.columnDirection[axis] * spacing[1] * bestIndex[1] +
                         grid.normalDirection[axis] * spacing[2] * bestIndex[2];
  }
  return out;
}

}  // namespace pet
