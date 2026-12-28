// Проверки SUVbw: разбор времени, поправка на распад, единицы и SUVpeak.
// Считаем на синтетическом объёме с известным горячим шаром: так видно, что
// пик не превышает максимум и не занижается на плато.

#include "pet_quant.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>

namespace {

int failures = 0;

void check(bool condition, const std::string& what) {
  if (condition) {
    std::printf("ok %s\n", what.c_str());
  } else {
    ++failures;
    std::printf("FAIL %s\n", what.c_str());
  }
}

bool nearly(double a, double b, double tolerance) {
  return std::fabs(a - b) <= tolerance * std::max(1.0, std::fabs(b));
}

}  // namespace

int main() {
  bool ok = false;
  check(nearly(pet::parseDicomTime("093000", ok), 9.0 * 3600.0 + 30.0 * 60.0, 1e-12) && ok,
        "TM HHMMSS");
  check(nearly(pet::parseDicomTime("0930", ok), 9.0 * 3600.0 + 30.0 * 60.0, 1e-12) && ok,
        "TM HHMM");
  check(nearly(pet::parseDicomTime("093000.500000", ok), 9.0 * 3600.0 + 30.0 * 60.0, 1e-12) && ok,
        "TM с долями секунды");
  check(nearly(pet::parseDicomTime("20261210093000", ok), 9.0 * 3600.0 + 30.0 * 60.0, 1e-12) && ok,
        "DT дата+время");
  check(!pet::parseDicomTime("", ok) && !ok, "пустое время не читается");
  check(!pet::parseDicomTime("996000", ok) && !ok, "невозможное время отвергается");

  check(pet::parseDicomDate("20261210", ok) && ok, "DA читается");
  check(!pet::parseDicomDate("2026", ok) && !ok, "короткая дата отвергается");

  pet::PetInfo info;
  info.weightKg = 80.0;
  info.totalDoseBq = 370.0e6;
  info.halfLifeS = 6586.2;   // F-18
  info.injectionTime = "091500";
  info.seriesTime = "100500";
  info.units = "BQML";
  info.decayCorrection = "START";

  const double decay = std::exp(-std::log(2.0) * 3000.0 / 6586.2);
  pet::SuvCalibration suv = pet::calibrateSuv(info);
  check(suv.available, "SUV доступен при весе, дозе и времени");
  check(nearly(suv.decayFactor, decay, 1e-9), "поправка на распад за 50 минут");
  check(nearly(suv.factor, 80.0 * 1000.0 / (370.0e6 * decay), 1e-9), "множитель SUVbw");
  // 3700 Бк/мл при 370 МБк и 80 кг — это SUV 0.8 без поправки на распад.
  check(nearly(3700.0 * suv.factor, 0.8 / decay, 1e-9), "SUV для 3700 Бк/мл");

  pet::PetInfo noDose = info;
  noDose.totalDoseBq = 0.0;
  check(!pet::calibrateSuv(noDose).available, "без дозы SUV не считается");
  check(pet::calibrateSuv(noDose).note.find("активности") != std::string::npos,
        "причина без дозы названа");

  pet::PetInfo noWeight = info;
  noWeight.weightKg = 0.0;
  check(!pet::calibrateSuv(noWeight).available, "без веса SUV не считается");

  pet::PetInfo counts = info;
  counts.units = "CNTS";
  check(!pet::calibrateSuv(counts).available, "CNTS: SUV не считается");

  pet::PetInfo emptyUnits = info;
  emptyUnits.units.clear();
  const pet::SuvCalibration assumed = pet::calibrateSuv(emptyUnits);
  check(assumed.available && assumed.unitsAssumed, "пустые Units приняты как Bq/мл");

  // Инъекция вечером, скан после полуночи: 40 минут, а не 23 часа.
  pet::PetInfo midnight = info;
  midnight.injectionTime = "234000";
  midnight.seriesTime = "002000";
  const pet::SuvCalibration night = pet::calibrateSuv(midnight);
  check(night.available && std::fabs(night.elapsedSeconds - 2400.0) < 1.0,
        "переход через полночь");

  // Округление часов до минуты: инъекция «на 5 секунд позже» скана — это
  // ноль, а не полночь накануне.
  pet::PetInfo skewed = info;
  skewed.injectionTime = "100505";
  skewed.seriesTime = "100500";
  const pet::SuvCalibration near = pet::calibrateSuv(skewed);
  check(near.available && std::fabs(near.elapsedSeconds) < 1e-9 && near.decayCorrected,
        "округлённые часы дают Δt 0");

  // NONE: пиксели не приведены к началу серии — опора на AcquisitionTime.
  pet::PetInfo none = info;
  none.decayCorrection = "NONE";
  none.acquisitionTime = "100000";
  const pet::SuvCalibration raw = pet::calibrateSuv(none);
  check(raw.available && std::fabs(raw.elapsedSeconds - 2700.0) < 1.0,
        "NONE берёт AcquisitionTime");

  // ADMIN: пиксели приведены к моменту инъекции, распад не применяется.
  pet::PetInfo admin = info;
  admin.decayCorrection = "ADMIN";
  const pet::SuvCalibration initial = pet::calibrateSuv(admin);
  check(initial.available && std::fabs(initial.decayFactor - 1.0) < 1e-12,
        "ADMIN без поправки на распад");

  // Без времени инъекции SUV считается, но без поправки и с оговоркой.
  pet::PetInfo noTime = info;
  noTime.injectionTime.clear();
  const pet::SuvCalibration approximate = pet::calibrateSuv(noTime);
  check(approximate.available && std::fabs(approximate.decayFactor - 1.0) < 1e-12 &&
            !approximate.note.empty(),
        "без времени инъекции — без поправки, с оговоркой");

  // --- SUVpeak на синтетическом объёме: горячий шар r = 10 мм. ---
  pet::VolumeGrid grid;
  grid.width = 41;
  grid.height = 41;
  grid.depth = 41;
  grid.spacingX = 1.0;
  grid.spacingY = 1.0;
  grid.spacingZ = 1.0;
  grid.rowDirection[0] = 1.0;
  grid.rowDirection[1] = 0.0;
  grid.rowDirection[2] = 0.0;
  grid.columnDirection[0] = 0.0;
  grid.columnDirection[1] = 1.0;
  grid.columnDirection[2] = 0.0;
  grid.normalDirection[0] = 0.0;
  grid.normalDirection[1] = 0.0;
  grid.normalDirection[2] = 1.0;
  grid.voxels.assign(static_cast<std::size_t>(grid.width) * grid.height * grid.depth, 0);
  for (int z = 0; z < grid.depth; ++z) {
    for (int y = 0; y < grid.height; ++y) {
      for (int x = 0; x < grid.width; ++x) {
        const double dx = x - 20.0;
        const double dy = y - 20.0;
        const double dz = z - 20.0;
        if (dx * dx + dy * dy + dz * dz <= 100.0) {
          const std::size_t index = (static_cast<std::size_t>(z) * grid.height + y) * grid.width + x;
          grid.voxels[index] = 1000;
        }
      }
    }
  }

  const double centre[3] = {20.0, 20.0, 20.0};
  const pet::MeasurementStats stats =
      pet::voiSphere(grid, grid.voxels.data(), grid.voxels.size(), centre, 15.0);
  check(stats.valid && nearly(stats.max, 1000.0, 1e-12), "VOI видит горячий шар");

  const pet::SuvPeak peak =
      pet::suvPeakSphere(grid, grid.voxels.data(), grid.voxels.size(), centre, 15.0);
  check(peak.valid, "SUVpeak посчитан");
  check(peak.peak <= stats.max + 1e-9, "SUVpeak не больше максимума");
  check(peak.peak >= stats.mean - 1e-9, "SUVpeak не меньше среднего");
  // Шар диаметром 20 мм целиком горячий: сфера 1 см³ на плато даёт ровно 1000.
  check(nearly(peak.peak, 1000.0, 1e-12), "SUVpeak на плато равен 1000");

  // t90u: projectPoint отдаёт индексы вокселей, а suvPeakSphere считал их
  // миллиметрами: при шаге вокселя ≠ 1 мм пик брался из холодной ткани.
  // Тот же фантом, но с шагом 4×4×5 мм (типичный ПЭТ): центр в мм.
  {
    pet::VolumeGrid aniso = grid;
    aniso.spacingX = 4.0;
    aniso.spacingY = 4.0;
    aniso.spacingZ = 5.0;
    const double centreMm[3] = {20.0 * 4.0, 20.0 * 4.0, 20.0 * 5.0};
    const pet::SuvPeak anisoPeak =
        pet::suvPeakSphere(aniso, aniso.voxels.data(), aniso.voxels.size(), centreMm, 40.0);
    check(anisoPeak.valid && anisoPeak.peak > 500.0,
          "SUVpeak при шаге вокселя не 1 мм считается по очагу, а не по холодной ткани");
  }

  // В окружении холодной ткани пик должен быть ниже максимума шара.
  const pet::SuvPeak edgePeak =
      pet::suvPeakSphere(grid, grid.voxels.data(), grid.voxels.size(), centre, 12.0);
  check(edgePeak.valid && edgePeak.peak <= 1000.0, "SUVpeak у края не завышается");

  // --- SUVlbm: тощая масса по Janmahasatian ---
  {
    pet::PetInfo lbmInfo = info;
    lbmInfo.heightMeters = 1.75;
    lbmInfo.sex = "M";
    const pet::LbmEstimate male = pet::leanBodyMass(lbmInfo);
    // BMI = 80 / 1.75² = 26.122; LBM = 9270×80 / (6680 + 216×26.122) ≈ 60.2 кг.
    const double bmi = 80.0 / (1.75 * 1.75);
    const double expectedMale = 9270.0 * 80.0 / (6680.0 + 216.0 * bmi);
    check(male.available && nearly(male.valueKg, expectedMale, 1e-9), "LBM мужская формула");
    check(nearly(male.valueKg, 60.18, 0.01), "LBM мужчины 80 кг / 1.75 м ≈ 60.2 кг");
    check(!male.sexAssumed && male.note.empty(), "пол указан — без оговорок");

    lbmInfo.sex = "F";
    const pet::LbmEstimate female = pet::leanBodyMass(lbmInfo);
    const double expectedFemale = 9270.0 * 80.0 / (8780.0 + 244.0 * bmi);
    check(female.available && nearly(female.valueKg, expectedFemale, 1e-9), "LBM женская формула");
    // Женская формула даёт меньшую LBM при том же весе и росте.
    check(female.valueKg < male.valueKg, "женская LBM меньше мужской");

    lbmInfo.sex = "";
    const pet::LbmEstimate unknown = pet::leanBodyMass(lbmInfo);
    check(unknown.available && unknown.sexAssumed, "без пола LBM считается с оговоркой");
    check(nearly(unknown.valueKg, 0.5 * (male.valueKg + female.valueKg), 1e-9),
          "без пола — среднее двух формул");
    check(!unknown.note.empty(), "без пола есть пояснение");

    lbmInfo.sex = "M";
    lbmInfo.heightMeters = 0.0;
    check(!pet::leanBodyMass(lbmInfo).available, "без роста LBM не считается");
    lbmInfo.heightMeters = 17.5;   // рост в сантиметрах, не приведённый к метрам
    check(!pet::leanBodyMass(lbmInfo).available, "рост 17.5 м отвергается");

    // 30 кг при 2.2 м: формула выдаёт LBM больше массы тела — это брак тегов.
    pet::PetInfo tall = info;
    tall.heightMeters = 2.2;
    tall.weightKg = 30.0;
    const pet::LbmEstimate crazy = pet::leanBodyMass(tall);
    check(!crazy.available && crazy.note.find("предел") != std::string::npos,
          "LBM больше массы тела отвергается");
  }

  // Множители двух нормировок отличаются ровно во столько раз, во сколько
  // вес тела отличается от LBM.
  {
    pet::PetInfo lbmInfo = info;
    lbmInfo.heightMeters = 1.75;
    lbmInfo.sex = "M";
    const pet::SuvCalibration bw = pet::calibrateSuv(lbmInfo);
    const pet::SuvCalibration lbmC = pet::calibrateSuv(lbmInfo, pet::SuvNormalization::LeanBodyMass);
    const pet::LbmEstimate lbm = pet::leanBodyMass(lbmInfo);
    check(bw.available && lbmC.available, "SUVbw и SUVlbm доступны");
    check(lbmC.normalization == pet::SuvNormalization::LeanBodyMass, "нормировка записана");
    // Множитель SUV = масса / доза, поэтому у SUVlbm он меньше: LBM < вес.
    check(nearly(lbmC.factor / bw.factor, lbm.valueKg / 80.0, 1e-9),
          "SUVlbm = SUVbw × LBM / вес");
    check(lbmC.factor < bw.factor, "SUVlbm ниже SUVbw при LBM меньше веса");
    check(nearly(lbmC.normalizedMassKg, lbm.valueKg, 1e-12), "масса в калибровке — LBM");
    check(nearly(bw.normalizedMassKg, 80.0, 1e-12), "масса в SUVbw — вес тела");
    check(std::string(pet::suvNormalizationName(pet::SuvNormalization::LeanBodyMass)) == "SUVlbm",
          "имя нормировки SUVlbm");
    check(std::string(pet::suvNormalizationName(pet::SuvNormalization::BodyWeight)) == "SUVbw",
          "имя нормировки SUVbw");

    // Старый вызов без аргумента остаётся SUVbw.
    const pet::SuvCalibration legacy = pet::calibrateSuv(lbmInfo);
    check(nearly(legacy.factor, bw.factor, 1e-12), "calibrateSuv без аргумента = SUVbw");

    // Без роста SUVbw работает, SUVlbm — нет, и причина об этом.
    pet::PetInfo noHeight = info;
    noHeight.sex = "M";
    check(pet::calibrateSuv(noHeight).available, "SUVbw без роста доступен");
    const pet::SuvCalibration noLbm =
        pet::calibrateSuv(noHeight, pet::SuvNormalization::LeanBodyMass);
    check(!noLbm.available && noLbm.note.find("роста") != std::string::npos,
          "SUVlbm без роста отказывает с причиной");
  }

  const pet::MeasurementStats suvStats = pet::toSuv(stats, suv);
  check(nearly(suvStats.max, stats.max * suv.factor, 1e-9), "toSuv масштабирует максимум");
  check(nearly(suvStats.extent, stats.extent, 1e-12), "toSuv не трогает объём");
  // Ось гистограммы живёт в тех же единицах, что подписи: вместе с максимумом
  // обязан масштабироваться и верхний край, иначе график врёт про SUVмакс.
  check(nearly(suvStats.histogram.high, stats.histogram.high * suv.factor, 1e-9),
        "toSuv масштабирует верх гистограммы");
  check(nearly(suvStats.histogram.low, stats.histogram.low * suv.factor, 1e-9),
        "toSuv масштабирует низ гистограммы");
  check(suvStats.histogram.counts == stats.histogram.counts,
        "toSuv не меняет счёт корзин");

  // ПЭТ/МРТ-фьюжн без загруженного 3D-объёма основы (AutoBind MR 512×512×837 + PET):
  // базовая сетка держит только геометрию (mrGeom.voxels пуст), но сферический VOI,
  // 2D-эллипс ROI и прямоугольник ROI должны переводить пиксель среза МРТ в мм LPS,
  // сэмплировать ПЭТ-объём и отдавать SUVbw / SUVlbm.
  {
    pet::VolumeGrid mrGeom;
    mrGeom.width = 512;
    mrGeom.height = 512;
    mrGeom.depth = 837;
    mrGeom.spacingX = 0.9;
    mrGeom.spacingY = 0.9;
    mrGeom.spacingZ = 2.0;
    mrGeom.origin[0] = -230.0;
    mrGeom.origin[1] = -230.0;
    mrGeom.origin[2] = -800.0;
    // mrGeom.voxels намеренно пуст — как на 2D-стеке до открытия MPR/3D.
    check(mrGeom.voxels.empty(), "MR-основа без загруженных 3D-вокселей");

    pet::VolumeGrid petVol;
    petVol.width = 64;
    petVol.height = 64;
    petVol.depth = 48;
    petVol.spacingX = 3.0;
    petVol.spacingY = 3.0;
    petVol.spacingZ = 4.0;
    petVol.origin[0] = -96.0;
    petVol.origin[1] = -96.0;
    petVol.origin[2] = 180.0;
    petVol.voxels.assign(petVol.size(), 100);

    // Очаг в точке (0, 0, 280) мм LPS — попадает в срез MR z = 540 (origin -800 + 540*2 = +280).
    const int mrSlice = 540;
    const double lesionMm[3] = {0.0, 0.0, 280.0};
    for (int z = 0; z < petVol.depth; ++z) {
      for (int y = 0; y < petVol.height; ++y) {
        for (int x = 0; x < petVol.width; ++x) {
          double p[3];
          pet::volumePointMm(petVol, x, y, z, p);
          const double d2 = (p[0] - lesionMm[0]) * (p[0] - lesionMm[0]) +
                            (p[1] - lesionMm[1]) * (p[1] - lesionMm[1]) +
                            (p[2] - lesionMm[2]) * (p[2] - lesionMm[2]);
          if (d2 <= 18.0 * 18.0) {
            petVol.voxels[(static_cast<std::size_t>(z) * petVol.height + y) * petVol.width + x] =
                2000;
          }
        }
      }
    }

    pet::PetInfo petMrInfo = info;
    petMrInfo.weightKg = 70.0;
    petMrInfo.heightMeters = 1.68;
    petMrInfo.sex = "F";
    const pet::SuvCalibration bw = pet::calibrateSuv(petMrInfo, pet::SuvNormalization::BodyWeight);
    const pet::SuvCalibration lbm =
        pet::calibrateSuv(petMrInfo, pet::SuvNormalization::LeanBodyMass);
    check(bw.available && lbm.available, "SUVbw и SUVlbm для ПЭТ/МРТ доступны");

    // 1. Сферический VOI: центр задаётся пикселем на 2D-срезе МРТ (255.56, 255.56, 540) -> (0,0,280) мм.
    double centreMm[3] = {0, 0, 0};
    pet::volumePointMm(mrGeom, 256, 256, mrSlice, centreMm);
    const pet::MeasurementStats sphereRaw =
        pet::voiSphere(petVol, petVol.voxels.data(), petVol.voxels.size(), centreMm, 16.0);
    check(sphereRaw.valid && nearly(sphereRaw.max, 2000.0, 1e-6),
          "сферический VOI на ПЭТ/МРТ видит очаг по геометрии MR-среза");
    check(sphereRaw.extent > 10000.0, "сферический VOI даёт физический объём в мм³");
    const pet::MeasurementStats sphereBw = pet::toSuv(sphereRaw, bw);
    const pet::MeasurementStats sphereLbm = pet::toSuv(sphereRaw, lbm);
    check(nearly(sphereBw.max, 2000.0 * bw.factor, 1e-6), "сферический VOI SUVbw max");
    check(nearly(sphereLbm.max, 2000.0 * lbm.factor, 1e-6) && sphereLbm.max < sphereBw.max,
          "сферический VOI SUVlbm max < SUVbw max");
    const pet::SuvPeak peak =
        pet::suvPeakSphere(petVol, petVol.voxels.data(), petVol.voxels.size(), centreMm, 16.0);
    check(peak.valid && peak.peak > 1500.0, "сферический VOI SUVpeak на ПЭТ/МРТ");

    // 2. 2D-эллипс ROI на срезе MR -> сэмплирование ПЭТ -> SUVbw / SUVlbm.
    const pet::MeasurementStats ellRaw =
        pet::roiEllipseOnSlice(mrGeom, mrSlice, petVol, 256.0, 256.0, 10.0, 10.0);
    check(ellRaw.valid && ellRaw.max > 1900.0 && ellRaw.mean > 1800.0,
          "2D-эллипс ROI на ПЭТ/МРТ измеряет ПЭТ-слой, а не MR");
    check(ellRaw.extent > 200.0 && ellRaw.extent < 320.0,
          "2D-эллипс ROI считает физическую площадь в мм²");
    const pet::MeasurementStats ellBw = pet::toSuv(ellRaw, bw);
    const pet::MeasurementStats ellLbm = pet::toSuv(ellRaw, lbm);
    check(nearly(ellBw.max, ellRaw.max * bw.factor, 1e-6), "2D-эллипс ROI SUVbw");
    check(nearly(ellLbm.max, ellRaw.max * lbm.factor, 1e-6) && ellLbm.mean < ellBw.mean,
          "2D-эллипс ROI SUVlbm");

    // 3. 2D-прямоугольник ROI на срезе MR -> сэмплирование ПЭТ -> SUVbw / SUVlbm.
    const pet::MeasurementStats rectRaw =
        pet::roiRectangleOnSlice(mrGeom, mrSlice, petVol, 248.0, 248.0, 264.0, 264.0);
    check(rectRaw.valid && rectRaw.max > 1900.0, "2D-прямоугольник ROI на ПЭТ/МРТ измеряет ПЭТ");
    const pet::MeasurementStats rectLbm = pet::toSuv(rectRaw, lbm);
    check(nearly(rectLbm.mean, rectRaw.mean * lbm.factor, 1e-6), "2D-прямоугольник ROI SUVlbm");
  }

  if (failures == 0) {
    std::printf("pet_quant_test: ok\n");
    return 0;
  }
  std::printf("pet_quant_test: %d failed\n", failures);
  return 1;
}
