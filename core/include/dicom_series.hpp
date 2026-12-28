#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace pet {

// Метаданные одного файла серии: сам файл читается лениво, при листании.
struct DicomSlice {
  std::string path;
  double position = 0.0;    // проекция ImagePositionPatient на нормаль, мм
  int instanceNumber = 0;
  double sliceLocation = 0.0;
  int frame = 0;            // номер кадра, если в файле лежит стек (NumberOfFrames > 1)
  double imagePosition[3] = {0.0, 0.0, 0.0};  // ImagePositionPatient этого среза, мм LPS
  bool hasImagePosition = false;
};

// Метаданные ПЭТ, по которым считается SUVbw. SUV — это не свойство
// вокселя, а отношение концентрации активности к введённой дозе с поправкой
// на распад, поэтому без веса, дозы и времени его не посчитать.
struct PetInfo {
  double weightKg = 0.0;        // (0010,1030) PatientWeight
  // Рост нужен для SUVlbm: формула LBM идёт через индекс массы тела.
  // (0010,1020) PatientSize по стандарту в метрах, но встречаются см —
  // загрузчик приводит к метрам.
  double heightMeters = 0.0;
  std::string sex;              // (0010,0040) PatientSex: M / F / O
  double totalDoseBq = 0.0;     // (0018,1074) RadionuclideTotalDose
  double halfLifeS = 0.0;       // (0018,1075) RadionuclideHalfLife
  std::string injectionTime;    // (0018,1072) StartTime или (0018,1073) DateTime
  std::string seriesTime;       // (0008,0031)
  std::string seriesDate;       // (0008,0021)
  std::string acquisitionTime;  // (0008,0032)
  std::string acquisitionDate;  // (0008,0022)
  std::string units;            // (0054,1001): BQML / CNTS / ...
  std::string decayCorrection;  // (0054,1102): START / ADMIN / NONE
  bool present() const { return weightKg > 0.0 || totalDoseBq > 0.0 || !units.empty(); }
};

struct DicomSeries {
  std::string description;
  std::string seriesInstanceUid;
  std::string seriesNumber;
  std::string modality;
  // Карточка пациента на экране. Раньше эти теги читались только в списке
  // серий, поэтому на кадре не было ни ФИО, ни ID.
  std::string patientName;
  std::string patientId;
  std::string patientBirthDate;
  std::string studyDate;
  std::string studyInstanceUid;
  std::string studyDescription;
  std::string transferSyntax;
  int bitsAllocated = 16;
  int bitsStored = 16;
  int pixelRepresentation = 0;
  // Цветная серия (SamplesPerPixel = 3): такие срезы показываются как RGB,
  // MPR и окно/уровень к ним не применяются.
  bool color = false;
  int width = 0;
  int height = 0;
  double rescaleSlope = 1.0;
  double rescaleIntercept = 0.0;
  double windowCenter = 40.0;
  double windowWidth = 400.0;   // 0 — в файле нет тега
  double pixelSpacing = 1.0;          // шаг по строкам (между строками), мм
  double columnSpacing = 1.0;         // шаг по столбцам (между столбцами), мм
  double sliceThickness = 0.0;
  // Ориентация среза в координатах пациента (DICOM LPS): направление строки,
  // направление столбца и нормаль к срезу. По ним MPR понимает, какая ось
  // объёма соответствует L-R, A-P и H-F, и не путает аксиальную плоскость
  // с корональной на серии, снятой в сагиттальной ориентации.
  double rowDirection[3] = {1.0, 0.0, 0.0};
  double columnDirection[3] = {0.0, 1.0, 0.0};
  double normalDirection[3] = {0.0, 0.0, 1.0};
  bool hasOrientation = false;
  double sliceSpacing = 0.0;   // шаг между срезами, мм
  // ImagePositionPatient первого среза в порядке следования — центр его
  // первого пикселя, мм LPS. Без неё объём не поставить в координаты
  // пациента, а значит и не совместить ПЭТ с КТ.
  double origin[3] = {0.0, 0.0, 0.0};
  bool hasOrigin = false;
  int frameCount = 1;       // кадров в одном файле (multi-frame), 1 для обычной серии
  int skippedFiles = 0;
  std::string skippedReason;
  std::vector<DicomSlice> slices;
  PetInfo pet;   // ПЭТ-метаданные для SUV
};

struct DicomPixels {
  int width = 0;
  int height = 0;
  // Цветной срез (RGB): три байта на пиксель, окно/уровень к нему не применяется.
  bool color = false;
  std::vector<std::uint8_t> rgb;
  std::vector<std::int16_t> hu;   // значения после RescaleSlope/Intercept (для серых)
  // Сырые значения первых пикселей: по ним видно, где теряются данные, когда
  // срез выглядит однородным.
  std::int32_t rawSample[8] = {0, 0, 0, 0, 0, 0, 0, 0};
  int rawSampleCount = 0;
  double usedSlope = 1.0;
  double usedIntercept = 0.0;
};

// path — файл DICOM или папка с серией. Из папки берутся все файлы с тем же
// SeriesInstanceUID, что у первого прочитанного. Возвращает false, только если
// не удалось прочитать ни одного файла; error тогда содержит причину.
// Прогресс сканирования (обработано файлов, всего файлов). Вьюер по нему
// прокачивает сообщения Windows, чтобы окно не получало "не отвечает".
// Одна серия в исследовании: строка диалога выбора серий. sliceCount — число
// срезов с учётом многосрезовых файлов; firstPath нужен, чтобы открыть серию,
// даже если DICOMDIR ссылается на файлы с нестандартными именами.
struct SeriesRecord {
  std::string uid;
  std::string description;
  std::string modality;
  std::string seriesNumber;
  std::string studyUid;
  std::string studyDescription;
  std::string patientName;
  std::string studyDate;
  int sliceCount = 0;
  std::string firstPath;
  // Срез из середины серии по положению: миниатюра в списке, а не крайний кадр.
  std::string previewPath;
  // Файлы именно этой серии: открытие по ним не пересканирует всю папку
  // (на большом исследовании это и вешало интерфейс при клике по серии).
  std::vector<std::string> files;
  bool fromDicomDir = false;
};

using ScanProgress = std::function<void(std::size_t, std::size_t)>;

// path — файл DICOM, папка с сериями или DICOMDIR. Если в папке есть DICOMDIR,
// берём список серий и пути файлов из него; иначе сканируем папку и группируем
// по SeriesInstanceUID. Записи идут в порядке появления серий.
bool listDicomSeries(const std::string& path, std::vector<SeriesRecord>& records,
                     std::string& error, ScanProgress progress = {});

// preferredSeriesUid — какая серия из папки/DICOMDIR нужна; пустая строка
// сохраняет прежнее поведение (самая большая серия).
// files — точный список файлов серии (из SeriesRecord): если задан, папка не
// сканируется повторно.
bool scanDicom(const std::string& path, DicomSeries& series, std::string& error,
               ScanProgress progress = {}, const std::string& preferredSeriesUid = {},
               const std::vector<std::string>* files = nullptr);

// Декодирование одного среза. Поддерживается несжатый пиксель (Implicit VR LE,
// Explicit VR LE/BE) и сжатые синтаксисы: RLE, JPEG Lossless, JPEG-LS,
// JPEG 2000, JPEG Baseline/Extended; цветные срезы приходят уже в RGB.
// frame — номер кадра для многосрезовых файлов, для обычных срезов 0.
bool loadDicomSlice(const std::string& path, const DicomSeries& series, DicomPixels& pixels,
                    std::string& error, int frame = 0);

// Дамп первых элементов файла: нужен, когда серия не открывается и надо
// увидеть её структуру (энхансед-серия, functional groups, сжатие).
std::string dumpDicomElements(const std::string& path, std::size_t limit = 80);


// Разделяет серию, где на одной позиции лежит несколько срезов (типичный
// чередующийся DWI). Возвращает K серий по порядку появления на позиции.
bool splitInterleavedSeries(const DicomSeries& input, std::vector<DicomSeries>& parts,
                            std::string& error);

// Обновляет series.origin по первому срезу (slices.front().imagePosition) и
// series.sliceSpacing по медиане соседних разностей slice.position.
// Обязательно вызывать после потоковой вставки срезов (PACS C-STORE) или сортировки.
void syncSeriesOriginFromSlices(DicomSeries& series);

// Физический центр среза sliceIndex в координатах пациента (мм LPS).
// Использует imagePosition самого среза, когда она есть (устойчиво к пропускам и
// неравномерному шагу).
bool sliceCenterMm(const DicomSeries& series, int sliceIndex, double outMm[3]);

// Индекс среза серии, чья физическая плоскость ближе всего к точке pointMm (мм LPS).
int closestSliceIndexByPositionMm(const DicomSeries& series, const double pointMm[3]);

}  // namespace pet