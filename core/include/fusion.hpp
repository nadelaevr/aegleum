#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "colour_map.hpp"
#include "volume_grid.hpp"

namespace pet {

// Наложение ПЭТ на КТ. Клиническая задача: анатомия берётся с КТ, а
// накопление изотопа — с ПЭТ, и очаг надо увидеть на привычной картинке.
// Оба объёма живут в координатах пациента, поэтому совмещение делается
// пересчётом точки, без ручной подгонки.
struct FusionParams {
  double opacity = 0.55;         // доля наложения поверх КТ
  double lowPercentile = 20.0;   // нижняя граница окна ПЭТ
  double highPercentile = 99.5;  // верхняя граница окна ПЭТ
  ColourMap map = ColourMap::HotIron;
  // Показывать только значения выше этого процента от максимума: фон ПЭТ
  // часто шумит, и без порога всё поле выглядит «горячим».
  double thresholdPercentile = 40.0;
  // Жёсткая корегистрация движущегося объёма (фьюжн) относительно анатомии:
  // сдвиг в мм LPS и поворот в градусах вокруг осей LPS. Нули — как раньше,
  // только DICOM-геометрия.
  //
  // Смысл params при выборке: точка fixed (мм) → applyFusionRigid → точка
  // sampling в пространстве moving. Для синхронизации двух окон с нативной
  // геометрией: mm_moving = apply(mm_fixed), mm_fixed = inverse(mm_moving).
  double translateX = 0.0;
  double translateY = 0.0;
  double translateZ = 0.0;
  double rotateXDeg = 0.0;
  double rotateYDeg = 0.0;
  double rotateZDeg = 0.0;
  bool hasRigid() const {
    return translateX != 0.0 || translateY != 0.0 || translateZ != 0.0 ||
           rotateXDeg != 0.0 || rotateYDeg != 0.0 || rotateZDeg != 0.0;
  }
};

// Поворот вокруг centerMm, затем сдвиг. Точка — мм LPS.
void applyFusionRigid(const FusionParams& params, const double centerMm[3], double pointMm[3]);

// Обратное к applyFusionRigid: mm_fixed ← mm_moving (тот же centerMm).
void applyInverseFusionRigid(const FusionParams& params, const double centerMm[3],
                             double pointMm[3]);

// Обратный вызов прогресса корегистрации: процент 0..100 и стадия (для
// строки прогресса в окне). Вызывается из того же потока, что и расчёт.
using CoregProgress = std::function<void(int percent, const std::string& stage)>;

// Режим выбора метрики корегистрации.
enum class CoregMetric {
  Auto = 0,  // NCC только при совпадении модальности И контраста/последовательности, иначе NMI
  Ncc = 1,   // принудительно NCC
  Nmi = 2,   // принудительно NMI+∇
};

// Итоговый отчёт качества корегистрации (для компактного статуса и проверки).
struct CoregReport {
  double scoreBefore = 0.0;
  double scoreAfter = 0.0;
  double overlapBefore = 0.0;  // 0..1 доля точек fixed, попавших в moving до совмещения
  double overlapAfter = 0.0;   // 0..1 доля точек fixed, попавших в moving после совмещения
  int validSamplesAfter = 0;
  bool usedNcc = false;
  int evaluations = 0;
};

// Умный выбор метрики: true = NCC (та же модальность И тот же контраст/последовательность),
// false = NMI+∇ (разные модальности, T1 vs T1+C, FLAIR vs T1, T2 vs T1, DWI vs T1 и т.п.).
bool shouldUseNccForSeries(const std::string& modalityA, const std::string& descriptionA,
                           const std::string& modalityB, const std::string& descriptionB);

// Многомасштабная жёсткая корегистрация 6DOF (сдвиг мм + повороты °).
// Метрика: NMI (разные модальности/контрасты) или NCC (useNcc=true, один контраст).
// Пирамида сглаженных разрешений (coarse→medium→fine) + глобальный поиск (COM,
// Z-профиль, multi-seed, Dice маски тела/лёгких, отсечение padding).
bool estimateRigidCoregistration(const VolumeGrid& fixed, const VolumeGrid& moving,
                                 FusionParams& params, std::string& error,
                                 bool useNcc = false, const CoregProgress& progress = {},
                                 CoregReport* report = nullptr);

// Оценка пригодности ПЭТ-серии для фьюжна и SUV: предпочитает AC/MAC/Q.Clear/TOF/BQML,
// штрафует NAC/non-AC/MIP/Scout, при прочих равных выбирает больше срезов.
int scorePetSeriesForFusion(const std::string& description, int sliceCount);

// Расчёт индекса среза при ручной синхронизации (кнопка Y) между сериями разных
// исследований / FrameOfReferenceUID: смещает целевое окно от его якорной LPS-координаты
// ровно на activeDeltaLpsMm с учётом знака оси и толщины среза целевого объёма.
int computeManualSyncSliceIndex(const VolumeGrid& targetGrid, int fixedAxis, int lpsAxis,
                                double targetAnchorLpsMm, double activeDeltaLpsMm, int maxIndex);

struct FusionWindow {
  double low = 0.0;
  double high = 1.0;
  double threshold = 0.0;
};

// Окно ПЭТ по процентилям: считается по подвыборке вокселей (каждый шаг),
// чтобы не сортировать весь объём.
FusionWindow computeFusionWindow(const VolumeGrid& pet, const FusionParams& params,
                                 int stride = 7);

// То же окно, но с кэшем: шкала на кадре и сам фьюжн должны показывать одни
// и те же числа, а пересчёт с сортировкой на каждый кадр слишком дорог.
FusionWindow fusionWindowFor(const VolumeGrid& pet, const FusionParams& params);

// Обратное к окну: какой процентиль (0..100) подвыборки ПЭТ соответствует
// значению value. Нужно для ровной регулировки окна фьюжна: шаг задаётся в
// единицах шкалы, а не в процентилях, которые у верхнего края распределения
// дают скачки яркости. Подвыборка (шаг stride) кэшируется.
double fusionPercentileOfValue(const VolumeGrid& pet, double value, int stride = 7);

// Объём, пересчитанный в сетку целевой серии (Float32 без ошибок квантования int16).
// Листание тогда читает срез напрямую, без трилинейной выборки на каждый пиксель.
struct ResampledVolume {
  int width = 0;
  int height = 0;
  int depth = 0;
  std::vector<float> values;
  std::vector<std::uint8_t> covered;  // 1 — точка попала в исходный объём
  bool empty() const {
    return width <= 0 || height <= 0 || depth <= 0 ||
           values.size() < static_cast<std::size_t>(width) * static_cast<std::size_t>(height) *
                               static_cast<std::size_t>(depth);
  }
};

// Пересчёт source в геометрию target (воксели target не нужны). Вне source
// covered = 0. При antiAlias=true применяется сепарабельный Гауссов предфильтр
// по осям, где σ = sqrt((‖row‖² − 1)/12) >= 0.15 (с учётом padding/NaN).
bool resampleOnto(const VolumeGrid& source, const VolumeGrid& target, ResampledVolume& out,
                  bool antiAlias = true);

// Ресемпл source в геометрию target с учётом жёсткого преобразования params
// и опционального anti-aliasing предфильтра.
bool resampleOntoRigid(const VolumeGrid& source, const VolumeGrid& target,
                       const FusionParams& params, ResampledVolume& out,
                       bool antiAlias = true);

// Синтетический прогон для --coregtest (шар со сдвигом).
bool selfTestRigidCoregistration(std::string& report);

// Цвет карты вычитания (t74): «знак» — как раньше (Δ>0 тёплое, Δ<0 холодное),
// остальные — по модулю |Δ| выбранной палитрой.
enum class SubtractColour {
  Signed = 0,
  Gray = 1,
  HotIron = 2,
  Rainbow = 3,
};

// Режим вычисления разности при вычитании.
enum class SubtractMode {
  Raw = 0,         // сырая разность A − B' (ПЭТ ΔSUV, КТ ΔHU)
  RobustNorm = 1,  // робастная нормализация B' → A по медиане/IQR строго внутри маски тела
  Windowed = 2,    // оконное вычитание W(A) − W(B') по текущим окнам серий A и B
};

// Параметры вычитания: для ПЭТ обычно сырой ΔSUV (Raw), для МРТ —
// робастное выравнивание интенсивностей внутри маски тела (RobustNorm) или
// оконное вычитание W(A) − W(B') (Windowed).
struct SubtractParams {
  bool signedDiff = true;     // знаковая карта (иначе |A−B| ч/б)
  bool normalize = false;     // legacy: при mode==Raw эквивалентно RobustNorm
  SubtractMode mode = SubtractMode::Raw;  // режим расчёта разности
  bool flipSign = false;      // показать moving−fixed (новое−старое при fixed=old)
  double displayScale = 0.0;  // 0 = авто по 95-му процентилю |diff| по всему объёму
  double displayScaleFactor = 1.0;  // множитель масштаба: >1 — менее чувствительно
  double noiseThreshold = 0.20;  // доля |diff|/scale: ниже — только подложка
  const std::uint8_t* underlayGray = nullptr;  // optional w*h grayscale anatomy
  double underlayBright = 0.38;  // яркость подложки 0..1
  SubtractColour colour = SubtractColour::Signed;  // палитра карты вычитания
  // Подложка для плоскости MPR, если underlayGray не задан: серый срез
  // строится из fixed по окну (width/level), как в стеке.
  double underlayWidth = 0.0;
  double underlayLevel = 0.0;
  // Окна серий A (fixed) и B (moving) для режима Windowed и «форточки».
  double fixedWindowWidth = 0.0;
  double fixedWindowLevel = 0.0;
  double movingWindowWidth = 0.0;
  double movingWindowLevel = 0.0;
  // Усреднение знаковой разности по slab (1, 3 или 5 срезов вдоль нормали плоскости).
  int slabCount = 1;
  // Серая шахматная штриховка (8 px) вместо чёрного вне зоны перекрытия.
  bool checkerOutOfOverlap = true;
  // «Форточка» (reveal window): внутри прямоугольника показывается совмещённая серия B'.
  bool revealEnabled = false;
  double revealNormX = 0.5;     // центр X в нормализованных координатах среза 0..1
  double revealNormY = 0.5;     // центр Y в нормализованных координатах среза 0..1
  double revealSizeFrac = 0.36; // ширина/высота «форточки» как доля размера среза
  // Центр поворота rigid-матрицы (совпадает с центром fixed при корегистрации,
  // чтобы вычитание ПЭТ по анатомическому transform вращалось вокруг той же точки).
  bool hasPivot = false;
  double pivotCenter[3] = {0.0, 0.0, 0.0};
};

// Вычитание fixed − moving на срезе fixed. RGB.
// signedDiff: синий/голубой = уменьшение (отрицательное), красный/жёлтый =
// появление/рост, ноль — тёмный нейтральный.
bool makeSubtractionSlice(const VolumeGrid& fixed, const VolumeGrid& moving,
                          int sliceIndex, const FusionParams& params,
                          std::vector<std::uint8_t>& rgb, std::string& error,
                          const ResampledVolume* alignedMoving = nullptr,
                          const SubtractParams& subtract = {});

// Срез наложения в RGBA (4 байта на пиксель), размер — как у среза КТ.
// Пиксели вне ПЭТ и ниже порога получают alpha = 0, остальные — цвет по
// выбранной карте с alpha по значению. Пустые rgba — нечего накладывать.
// aligned, если задан и совпадает по размеру с ct, заменяет трилинейную
// выборку прямым чтением уже совмещённого объёма.
bool makeFusionOverlay(const VolumeGrid& ct, const VolumeGrid& pet, int ctSlice,
                       const FusionParams& params, std::vector<std::uint8_t>& rgba,
                       std::string& error, const ResampledVolume* aligned = nullptr);

// Плоскость реформата в осях объёма КТ (0 — столбцы, 1 — строки, 2 — срезы).
// Та же раскладка, что у compute-шейдера MPR: так фьюжн и реформат смотрят
// на один и тот же воксель, а не на два разных среза.
struct FusionPlane {
  int fixedAxis = 2;
  int uAxis = 0;
  int vAxis = 1;
  bool uFlip = false;
  bool vFlip = false;
  int sliceIndex = 0;
};

// Готовый кадр фьюжна в произвольной плоскости: серый КТ-срез из уже
// загруженного объёма плюс ПЭТ, пересчитанный в координаты пациента.
// Нужно, чтобы «Аксиал/Корон/Сагит» работали и при включённом ПЭТ.
bool makeFusionPlane(const std::int16_t* ctVoxels, std::size_t ctVoxelCount,
                     const VolumeGrid& ct, const VolumeGrid& pet, const FusionPlane& plane,
                     const FusionParams& params, double windowWidth, double windowLevel,
                     std::vector<std::uint8_t>& rgb, std::string& error,
                     const ResampledVolume* aligned = nullptr);

// Та же карта вычитания, но в произвольной плоскости объёма fixed (MPR:
// AX/COR/SAG). Параметры те же, что у makeFusionPlane.
bool makeSubtractionPlane(const VolumeGrid& fixed, const VolumeGrid& moving,
                          const FusionPlane& plane, const FusionParams& params,
                          std::vector<std::uint8_t>& rgb, std::string& error,
                          const ResampledVolume* alignedMoving = nullptr,
                          const SubtractParams& subtract = {});

// Готовый кадр: серый срез КТ с наложением, 3 байта на пиксель. Нужен
// вьюерам, которые умеют только RGB.
void blendFusion(const std::vector<std::uint8_t>& gray, const std::vector<std::uint8_t>& rgba,
                 std::vector<std::uint8_t>& rgb);

}  // namespace pet
