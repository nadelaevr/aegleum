#pragma once
// Хост внешних инструментов (внешние Python-модули).
//
// Решение по интеграции: вьюер остаётся нативным одним exe без веб-движка
// (docs/architecture.md), а Python-инструменты работают безголовыми сайдкарами.
// Вьюер запускает их процессом и читает события построчно из stdout: NDJSON,
// UTF-8, одна строка — одно событие. Веб-интерфейсы инструментов в exe не
// встраиваются; их UI заменяет нативная панель инструментов.
//
// Модули: рядом с exe лежит папка modules/<id>/module.txt — те же поля, что в
// packaging/tools.txt, плюс inputs (роли серий). Панель сканирует её при
// открытии; tools.txt остаётся для совместимости.
//
// Никаких внешних библиотек: минимальный разбор плоских JSON-объектов,
// свой текстовый формат манифеста (как packaging/pacs-nodes.txt) и pipes.

#include <cstddef>
#include <memory>
#include <string>
#include <vector>

namespace pet {

// Параметр инструмента, который вьюер показывает в панели и меняет налету.
// Манифест описывает его строкой param, UI рисует поле, а значение уходит
// сайдкару в запросе: один и тот же инструмент пересчитывает карту под новый
// порог без перезапуска вьюера.
enum class ToolParamType { Number, Bool, Choice };

struct ToolParam {
  std::string id;     // латиницей: thr, smooth, method
  std::string label;  // подпись в панели
  ToolParamType type = ToolParamType::Number;
  double value = 0.0;  // number/bool (0 или 1)
  double min = 0.0;
  double max = 1.0;
  double step = 0.1;
  std::vector<std::string> options;  // choice: значения (то, что уходит в request.json)
  std::vector<std::string> optionLabels;  // choice: подписи для UI (формат value:label)
  std::string selected;              // choice: выбранное значение

  // Сдвиг на steps шагов: число — на step в пределах min..max, логическое —
  // переключается, вариант — по кругу. Это то, что делают клик и колесо.
  void adjust(int steps);
  std::string display() const;  // "1.50", "вкл", "оба"
  // Подпись варианта choice с индексом index (label, если задан через value:label).
  std::string optionLabel(std::size_t index) const;
  double numeric() const;       // value для JSON (bool/choice → 0/1 или индекс)
};

// Входная серия модуля: роль (pet/t1/…) и обязательность.
struct ToolInputRole {
  std::string role;   // pet, t1, t2, pdff, ct, dynamic4d
  bool required = true;
  bool multi = false; // '+' (обяз.) или '*' / '+?' (необяз.): выбор нескольких серий
  // Пусто = любой формат. Иначе dicom / nifti.
  std::vector<std::string> formats;
};

struct ToolManifest {
  std::string id;        // латиницей, уникален: my-module, mr-spectroscopy
  std::string name;      // подпись в панели
  std::string version;   // semver модуля, опционально
  std::string command;   // python / python3 / petsidecar.exe
  std::string workdir;   // папка инструмента; пустая = папка exe
  std::string deps;      // справка о зависимостях для панели
  std::string source;    // опционально: путь к исходному репозиторию модуля
  std::vector<std::string> args;  // например host_adapter.py --host-mode
  std::vector<ToolParam> params;
  std::vector<ToolInputRole> inputs;
  // overlay, mask, scalar, table, report, curve
  std::vector<std::string> outputs;
  // autorun = false: изменение параметра не перезапускает модуль автоматически.
  bool autorun = true;
  // paradigm_options = value:label,... — таблица «серия → парадигма» (фМРТ).
  std::vector<std::string> paradigmOptions;
  std::vector<std::string> paradigmLabels;
  std::string paradigmCatalog;
};

// Подпись парадигмы по значению.
std::string paradigmLabel(const ToolManifest& tool, const std::string& value);

struct ToolDirectory {
  std::vector<ToolManifest> tools;
  const ToolManifest* find(const std::string& id) const;
  bool add(const ToolManifest& tool, std::string& error);
  // Добавить или заменить по id (модуль из modules/ перекрывает tools.txt).
  bool upsert(const ToolManifest& tool, std::string& error);
};

// Формат:
//   [tool]   или   [module]
//   id = my-module
//   name = My module
//   command = python
//   workdir = C:\tools\my-module
//   requires = numpy, scipy, nibabel
//   source = C:\pv\tools\my-module
//   args = host_adapter.py --host-mode
//   inputs = pet, t1
//   inputs = pet, t1, ct?          # ? = необязательная роль
//   param = thr|Порог TBR|number|1.5|0|8|0.1
//   param = mode|Карта|choice|ai|ai,ja
//   param = smooth|Сглаживание|bool|1
// '#' и '//' — комментарии; аргументы в кавычках могут содержать пробелы.
bool loadToolDirectory(const std::string& text, ToolDirectory& directory, std::string& error);

// Разбор одной строки inputs = …; false — строка битая.
bool parseToolInputs(const std::string& text, std::vector<ToolInputRole>& inputs,
                     std::string& error);

enum class ToolEventType { Unknown, Hello, Progress, Result, Log, Done, Error };

struct ToolEvent {
  ToolEventType type = ToolEventType::Unknown;
  std::string tool;      // hello: id инструмента
  std::string version;   // hello
  std::string message;   // log/error/progress
  std::string kind;      // result: overlay/mask/scalar/table/report/curve
  std::string path;      // result.overlay: файл карты
  std::string label;     // result: подпись
  std::string unit;      // result.scalar
  double value = 0.0;    // progress [0..1], result.scalar, done.code
  int code = 0;          // done / error
  // Необязательные подсказки отображения для result.overlay / result.map:
  std::string palette;   // "hot", "turbo", "viridis", "plasma", "coolwarm"
  double vmin = 0.0;
  double vmax = 0.0;
  bool hasVmin = false;
  bool hasVmax = false;
};

// Разобрать одну строку stdout. Не-JSON строка становится log-событием:
// уже существующие CLI пишут в stdout человеку, и их вывод не должен теряться.
bool parseToolEvent(const std::string& line, ToolEvent& event, std::string& error);

// Командная строка, которую увидит CreateProcessW / execvp.
std::string buildToolCommandLine(const ToolManifest& tool,
                                 const std::vector<std::string>& extraArgs);

#ifdef __linux__
// Команды установщика: без shell, stdout и stderr вместе, timeoutMs=0 без лимита.
bool runModuleCommand(const std::vector<std::string>& argv, const std::string& workdir,
                      unsigned timeoutMs, int& exitCode, std::string& output, std::string& error);
#endif

// Серия, привязанная к роли входа модуля.
struct ToolSeriesRef {
  std::string role;
  std::string folder;
  std::string uid;
  std::string modality;
  std::string description;
};

// Контекст исследования, который вьюер передаёт сайдкару как --request <json>.
struct ToolStudySeriesEntry {
  std::string seriesUid;
  std::string studyUid;
  std::string seriesNumber;
  std::string description;
  std::string modality;
  std::string folder;
  std::string firstPath;
  int sliceCount = 0;
};

struct ToolRequest {
  std::string study;        // папка открытой серии (совместимость)
  std::string root;         // корень списка серий: папка, которую открыл пользователь
  std::string fusion;       // папка серии «поверх», может быть пустой
  std::string seriesUid;
  std::string output;       // куда положить результаты
  double centreMm[3] = {0.0, 0.0, 0.0};  // 3D-курсор / центр VOI
  double radiusMm = 0.0;
  double threshold = 0.0;
  std::vector<ToolParam> params;  // значения из панели
  std::vector<ToolSeriesRef> series;  // роли → выбранные серии
  std::vector<ToolStudySeriesEntry> studySeries;  // доп. список всех серий исследования
  // JSON-строка [{"uid":...,"path":...,"paradigm":...}, ...] — пишется в params.series_assignments.
  std::string seriesAssignmentsJson;
};

std::string toolRequestJson(const ToolRequest& request);

// {"thr":1.5,"mode":"ai","smooth":1} — без внешнего JSON-писателя.
std::string toolParamsJson(const std::vector<ToolParam>& params);

// Разбор строки param из манифеста; false — строка битая.
bool parseToolParam(const std::string& text, ToolParam& param, std::string& error);

struct ToolJobSnapshot {
  std::string state;  // idle / running / done / failed / cancelled
  int code = 0;
  std::vector<ToolEvent> events;  // новые с прошлого poll()
  std::size_t total = 0;          // всего событий
};

class ToolHost {
 public:
  ToolHost();
  ~ToolHost();
  ToolHost(const ToolHost&) = delete;
  ToolHost& operator=(const ToolHost&) = delete;

  // Запуск в фоне: stdout читается отдельным потоком, UI не блокируется.
  bool start(const ToolManifest& tool, const std::vector<std::string>& extraArgs,
             std::string& error);
  ToolJobSnapshot poll();
  bool running() const;
  bool cancel();  // На Linux останавливает всю группу процессов, включая пайплайн.

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace pet
