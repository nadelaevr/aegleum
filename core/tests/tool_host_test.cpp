// Хост инструментов: манифест, NDJSON-протокол, запрос и реальный сайдкар.
// Сайдкаром служит сам тестовый бинарник с флагом --sidecar: проверяются
// pipes, фоновое чтение, прогресс, результат и завершение без Python.

#include "tool_host.hpp"

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <cmath>
#include <cstring>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

namespace {

int failures = 0;
#define CHECK(condition)                                                       \
  do {                                                                         \
    if (!(condition)) {                                                        \
      std::cerr << "check failed: " #condition " (line " << __LINE__ << ")\n";  \
      ++failures;                                                              \
    }                                                                          \
  } while (false)

int sidecarMain() {
  std::cout << "{\"type\":\"hello\",\"tool\":\"stub\",\"version\":\"1.0\"}\n"
            << "обычный вывод существующего CLI не должен теряться\n"
            << "{\"type\":\"progress\",\"value\":0.5,\"message\":\"шаг 1/2\"}\n"
            << "{\"type\":\"result\",\"kind\":\"overlay\",\"path\":\"out/ai.nii.gz\","
               "\"label\":\"AI map\"}\n"
            << "{\"type\":\"done\",\"code\":0}\n"
            << std::flush;
  return 0;
}

void testManifest() {
  const std::string text = std::string("# инструменты вьюера\n") +
      "// комментарий\n"
      "[tool]\n"
      "id = sample-module\n"
      "name = Sample module\n"
      "command = python\n"
      "workdir = C:\\tools\\sample-module\n"
      "requires = numpy, scipy, nibabel\n"
      "inputs = pet, t1\n"
      "args = host_adapter.py --host-mode \"-- atlas AAL\"\n"
      "\n"
      "[tool]\n"
      "id = dynpet\n"
      "command = python3\n"
      "args = run_pipeline.py --host-mode\n"
      "param = thr|Порог TBR|number|1.5|0|8|0.1\n"
      "param = method|Метод|choice|ai|ai,ja,sum\n"
      "param = smooth|Сглаживание|bool|1\n";
  pet::ToolDirectory directory;
  std::string error;
  CHECK(pet::loadToolDirectory(text, directory, error));
  CHECK(directory.tools.size() == 2);
  CHECK(directory.find("sample-module") != nullptr);
  CHECK(directory.find("missing") == nullptr);
  const pet::ToolManifest* tool = directory.find("sample-module");
  CHECK(tool->name == "Sample module");
  CHECK(tool->workdir == "C:\\tools\\sample-module");
  CHECK(tool->deps == "numpy, scipy, nibabel");  // requires → deps
  CHECK(tool->inputs.size() == 2);
  CHECK(tool->inputs[0].role == "pet" && tool->inputs[0].required);
  CHECK(tool->inputs[1].role == "t1" && tool->inputs[1].required);
  CHECK(tool->args.size() == 3);
  CHECK(tool->args[2] == "-- atlas AAL");
  CHECK(directory.find("dynpet")->name == "dynpet");  // name по умолчанию = id

  // modules/<id>/module.txt: секция [module], optional-роль, upsert по id.
  const std::string moduleText =
      "[module]\n"
      "id = sample-module\n"
      "name = Sample module (модуль)\n"
      "command = python\n"
      "args = host_adapter.py --host-mode\n"
      "inputs = pet, t1, ct?\n"
      "source = C:\\pv\\tools\\sample-module\n";
  pet::ToolDirectory modules;
  CHECK(pet::loadToolDirectory(moduleText, modules, error));
  CHECK(modules.tools.size() == 1);
  CHECK(modules.tools[0].inputs.size() == 3);
  CHECK(modules.tools[0].inputs[2].role == "ct" && !modules.tools[0].inputs[2].required);
  CHECK(modules.tools[0].source == "C:\\pv\\tools\\sample-module");
  CHECK(directory.upsert(modules.tools[0], error));
  CHECK(directory.find("sample-module")->name == "Sample module (модуль)");
  CHECK(directory.find("sample-module")->args[0] == "host_adapter.py");

  // Параметры инструмента: манифест описывает их, панель меняет, запрос несёт.
  // Параметры объявлены у dynpet (в манифесте выше).
  const pet::ToolManifest* asymmetry = directory.find("dynpet");
  CHECK(asymmetry->params.size() == 3);
  CHECK(asymmetry->params[0].id == "thr" && asymmetry->params[0].label == "Порог TBR");
  CHECK(std::fabs(asymmetry->params[0].value - 1.5) < 1e-9);
  CHECK(asymmetry->params[1].type == pet::ToolParamType::Choice);
  CHECK(asymmetry->params[1].selected == "ai" && asymmetry->params[1].options.size() == 3);
  CHECK(asymmetry->params[2].type == pet::ToolParamType::Bool);
  CHECK(asymmetry->params[2].value > 0.5);

  pet::ToolParam thr = asymmetry->params[0];
  thr.adjust(1);
  CHECK(std::fabs(thr.value - 1.6) < 1e-9);
  thr.adjust(-100);  // не выходит за минимум
  CHECK(std::fabs(thr.min) < 1e-9);
  pet::ToolParam method = asymmetry->params[1];
  method.adjust(1);
  CHECK(method.selected == "ja");
  method.adjust(2);  // по кругу: три варианта
  CHECK(method.selected == "ai");
  pet::ToolParam smooth = asymmetry->params[2];
  smooth.adjust(1);
  CHECK(smooth.value < 0.5);

  const std::string paramsJson = pet::toolParamsJson(asymmetry->params);
  CHECK(paramsJson == "{\"thr\":1.5,\"method\":\"ai\",\"smooth\":1}");

  pet::ToolParam broken;
  CHECK(!pet::parseToolParam("thr|Порог|number|не число", broken, error));
  CHECK(!pet::parseToolParam("thr|Порог|что-то", broken, error));
  CHECK(!pet::parseToolParam("thr|Порог|choice|ai", broken, error));

  pet::ToolDirectory bad;
  CHECK(!pet::loadToolDirectory("[tool]\nid = x\n", bad, error));  // нет command
  CHECK(!error.empty());
  CHECK(!pet::loadToolDirectory("[tool]\nid = x\ncommand = py\n"
                                "[tool]\nid = x\ncommand = py\n", bad, error));  // дубликат
  CHECK(!pet::loadToolDirectory("id = x\n", bad, error));  // ключ вне секции
  CHECK(!pet::loadToolDirectory("", bad, error));  // пусто
}

void testEvents() {
  pet::ToolEvent event;
  std::string error;
  CHECK(pet::parseToolEvent("{\"type\":\"hello\",\"tool\":\"dynpet\",\"version\":\"1.0.4\"}",
                            event, error));
  CHECK(event.type == pet::ToolEventType::Hello);
  CHECK(event.tool == "dynpet");
  CHECK(event.version == "1.0.4");

  CHECK(pet::parseToolEvent("  {\"type\":\"progress\", \"value\":0.42, "
                            "\"message\":\"SyN: \\u0448\\u0430\\u0433 3\"}  ", event, error));
  CHECK(event.type == pet::ToolEventType::Progress);
  CHECK(std::fabs(event.value - 0.42) < 1e-9);
  CHECK(event.message == "SyN: шаг 3");

  CHECK(pet::parseToolEvent("{\"type\":\"result\",\"kind\":\"scalar\",\"label\":\"AI max\","
                            "\"value\":3.1,\"unit\":\"SUVr\"}", event, error));
  CHECK(event.type == pet::ToolEventType::Result);
  CHECK(event.kind == "scalar");
  CHECK(event.unit == "SUVr");
  CHECK(std::fabs(event.value - 3.1) < 1e-9);

  // Подсказки отображения слоя overlay (palette / vmin / vmax).
  const std::string ovJson = R"JSON({"type":"result","kind":"overlay","path":"pet.nii.gz","label":"ПЭТ (обраб.)","palette":"Turbo","vmin":1.25,"vmax":9.5})JSON";
  CHECK(pet::parseToolEvent(ovJson, event, error));
  CHECK(event.type == pet::ToolEventType::Result);
  CHECK(event.palette == "turbo");
  CHECK(event.hasVmin && std::fabs(event.vmin - 1.25) < 1e-9);
  CHECK(event.hasVmax && std::fabs(event.vmax - 9.5) < 1e-9);

  const std::string ovPlain = R"JSON({"type":"result","kind":"overlay","path":"ai.nii.gz","label":"AI"})JSON";
  CHECK(pet::parseToolEvent(ovPlain, event, error));
  CHECK(!event.hasVmin && !event.hasVmax && event.palette.empty());

  CHECK(pet::parseToolEvent("антропоморфный лог пайплайна", event, error));
  CHECK(event.type == pet::ToolEventType::Log);
  CHECK(event.message == "антропоморфный лог пайплайна");

  CHECK(pet::parseToolEvent("{\"type\":\"unknown-event\"}", event, error));
  CHECK(event.type == pet::ToolEventType::Unknown);
  CHECK(!pet::parseToolEvent("{\"type\":\"progress\"", event, error));
  CHECK(pet::parseToolEvent("{\"type\":\"error\",\"code\":7,\"message\":\"нет MNI\"}",
                            event, error));
  CHECK(event.type == pet::ToolEventType::Error);
  CHECK(event.code == 7);
}

void testCommandAndRequest() {
  pet::ToolManifest tool;
  tool.id = "fmri";
  tool.command = "C:/Python311/python.exe";
  tool.args = {"run_web.py", "--host-mode"};
  const std::string line = pet::buildToolCommandLine(tool, {"--request", "{\"study\":\"D:/data\""});
  CHECK(line.find("C:/Python311/python.exe run_web.py --host-mode --request") != std::string::npos);
  CHECK(line.find("\"{\\\"study\\\":\\\"D:/data\\\"\"") != std::string::npos);

  pet::ToolRequest request;
  request.study = "D:\\TestPatient\\t1";
  request.root = "D:\\TestPatient";
  request.fusion = "D:\\TestPatient\\st1";
  request.seriesUid = "1.2.3";
  request.centreMm[2] = 42.5;
  request.radiusMm = 6.2;
  request.series.push_back({"pet", "D:\\TestPatient\\pet", "1.2.3.4", "PT", "FDG PET"});
  request.series.push_back({"t1", "D:\\TestPatient\\t1", "1.2.3.5", "MR", "T1 MPRAGE"});
  const std::string json = pet::toolRequestJson(request);
  CHECK(json.find("\"type\":\"request\"") != std::string::npos);
  CHECK(json.find("D:\\\\TestPatient\\\\t1") != std::string::npos);
  CHECK(json.find("\"centre_mm\":[0.000000,0.000000,42.500000]") != std::string::npos);
  CHECK(json.find("\"radius_mm\":6.200000") != std::string::npos);
  CHECK(json.find("\"root\":\"D:\\\\TestPatient\"") != std::string::npos);
  CHECK(json.find("\"series\":[") != std::string::npos);
  CHECK(json.find("\"role\":\"pet\"") != std::string::npos);
  CHECK(json.find("\"role\":\"t1\"") != std::string::npos);
  CHECK(json.find("FDG PET") != std::string::npos);
  pet::ToolEvent event;
  std::string error;
  // Запрос — плоский объект, но с массивом; разбор событий его не ест, это нормально.
  CHECK(!pet::parseToolEvent(json, event, error));
}

void testSidecar(const std::string& self) {
  pet::ToolManifest tool;
  tool.id = "stub";
  tool.command = self;
  tool.args = {"--sidecar"};
  pet::ToolHost host;
  std::string error;
  CHECK(host.start(tool, {}, error));
  pet::ToolJobSnapshot snapshot;
  std::vector<pet::ToolEvent> all;
  for (int i = 0; i < 200; ++i) {
    snapshot = host.poll();
    all.insert(all.end(), snapshot.events.begin(), snapshot.events.end());
    if (snapshot.state != "running") break;
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  CHECK(snapshot.state == "done");
  CHECK(snapshot.total == all.size());
  CHECK(all.size() == 5);
  int hello = 0, progress = 0, result = 0, log = 0, done = 0;
  for (const pet::ToolEvent& event : all) {
    if (event.type == pet::ToolEventType::Hello) ++hello;
    if (event.type == pet::ToolEventType::Progress) ++progress;
    if (event.type == pet::ToolEventType::Result && event.path == "out/ai.nii.gz") ++result;
    if (event.type == pet::ToolEventType::Log) ++log;
    if (event.type == pet::ToolEventType::Done) ++done;
  }
  CHECK(hello == 1);
  CHECK(progress == 1);
  CHECK(result == 1);
  CHECK(log == 1);
  CHECK(done == 1);
  CHECK(!host.running());
  CHECK(!host.cancel());  // уже завершился
  CHECK(host.poll().events.empty());  // повторный poll не дублирует события

  // Отмена: сайдкар без вывода, чтобы процесс точно ещё работал.
  pet::ToolManifest slow = tool;
  slow.args = {"--hang"};
  pet::ToolHost second;
  CHECK(second.start(slow, {}, error));
  CHECK(second.running());
  CHECK(second.cancel());
  CHECK(second.poll().state == "cancelled");
}

}  // namespace

void testFmriManifestFeatures() {
  const std::string text =
      "[module]\n"
      "id = fmri\n"
      "command = python\n"
      "autorun = false\n"
      "paradigm_options = auto:Авто, verbs_12x25:Брока, words_12x25:Вернике, rest:Покой, skip:Пропустить\n"
      "param = reg|Регистрация|choice|affine|rigid:Жёсткая, affine:Аффинная, syn:Нелинейная\n"
      "param = method|Метод|choice|ai|ai,ja,sum\n";
  pet::ToolDirectory dir;
  std::string error;
  CHECK(pet::loadToolDirectory(text, dir, error));
  const pet::ToolManifest* m = dir.find("fmri");
  CHECK(m != nullptr);
  if (!m) return;
  CHECK(!m->autorun);
  CHECK(m->paradigmOptions.size() == 5);
  if (m->paradigmOptions.size() == 5) {
    CHECK(m->paradigmOptions[1] == "verbs_12x25");
    CHECK(m->paradigmLabels.size() > 1 && m->paradigmLabels[1] == "Брока");
    CHECK(m->paradigmLabels.size() > 4 && m->paradigmLabels[4] == "Пропустить");
  }
  CHECK(m->params.size() == 2);
  if (m->params.size() == 2) {
    const pet::ToolParam& reg = m->params[0];
    CHECK(reg.options.size() == 3);
    if (reg.options.size() == 3) {
      CHECK(reg.options[0] == "rigid");
      CHECK(reg.optionLabel(0) == "Жёсткая");
      CHECK(reg.optionLabel(2) == "Нелинейная");
    }
    const pet::ToolParam& plain = m->params[1];
    CHECK(plain.options.size() == 3);
    if (plain.options.size() == 3) {
      CHECK(plain.options[1] == "ja");
      CHECK(plain.optionLabel(1) == "ja");  // без ':' подпись = значение
    }
  }
  // autorun по умолчанию включён
  pet::ToolDirectory d2;
  CHECK(pet::loadToolDirectory("[module]\nid = x\ncommand = python\n", d2, error));
  CHECK(d2.find("x") && d2.find("x")->autorun);

  pet::ToolRequest req;
  req.seriesAssignmentsJson = "[{\"uid\":\"1.2\",\"path\":\"/d\",\"paradigm\":\"verbs_12x25\"}]";
  const std::string json = pet::toolRequestJson(req);
  CHECK(json.find("\"series_assignments\":\"[{\\\"uid\\\"") != std::string::npos);
}

// Разбор командной строки по правилам CommandLineToArgvW (Windows).
std::vector<std::string> winArgv(const std::string& cmd) {
  std::vector<std::string> args;
  std::size_t i = 0;
  const std::size_t n = cmd.size();
  while (i < n) {
    while (i < n && (cmd[i] == ' ' || cmd[i] == '\t')) ++i;
    if (i >= n) break;
    std::string arg;
    bool inq = false;
    while (i < n) {
      const char c = cmd[i];
      if (c == '\\') {
        std::size_t j = i;
        while (j < n && cmd[j] == '\\') ++j;
        const std::size_t k = j - i;
        if (j < n && cmd[j] == '"') {
          arg.append(k / 2, '\\');
          if (k % 2) arg += '"';
          else inq = !inq;
          i = j + 1;
        } else {
          arg.append(k, '\\');
          i = j;
        }
        continue;
      }
      if (c == '"') { inq = !inq; ++i; continue; }
      if (!inq && (c == ' ' || c == '\t')) break;
      arg += c;
      ++i;
    }
    args.push_back(arg);
  }
  return args;
}

void testWindowsSeriesAssignmentsEscaping() {
  pet::ToolRequest req;
  req.study = "C:\\Temp\\example-study\\t1";
  req.seriesAssignmentsJson =
      "[{\"uid\":\"1.2.3\",\"path\":\"C:\\\\Temp\\\\example-study\\\\wernicke\",\"paradigm\":\"words_12x25\"}]";
  const std::string json = pet::toolRequestJson(req);
  pet::ToolManifest tool;
  tool.command = "python";
  tool.args = {"host_adapter.py", "--host-mode"};
  const std::string cmd = pet::buildToolCommandLine(tool, {"--request", json});
  const std::vector<std::string> args = winArgv(cmd);
  CHECK(args.size() == 5);
  if (args.size() != 5) return;
  CHECK(args[4] == json);  // Windows должен получить ровно тот JSON, который собрал вьюер

  const std::filesystem::path file = std::filesystem::temp_directory_path() / "aegleum_request_escape_test.json";
  {
    std::ofstream out(file, std::ios::binary);
    out << args[4];
  }
  const std::string py =
      "import json,sys\n"
      "req=json.load(open(sys.argv[1],encoding='utf-8'))\n"
      "a=json.loads(req['params']['series_assignments'])\n"
      "assert a[0]['path']=='C:\\\\Temp\\\\example-study\\\\wernicke', a\n"
      "assert req['study']=='C:\\\\Temp\\\\example-study\\\\t1', req['study']\n"
      "print('ok')\n";
  const std::filesystem::path script = std::filesystem::temp_directory_path() / "aegleum_request_escape_test.py";
  {
    std::ofstream out(script, std::ios::binary);
    out << py;
  }
  const std::string run = "python3 \"" + script.string() + "\" \"" + file.string() + "\"";
  CHECK(std::system(run.c_str()) == 0);
  std::error_code ec;
  std::filesystem::remove(file, ec);
  std::filesystem::remove(script, ec);
}

int main(int argc, char** argv) {
  for (int i = 1; i < argc; ++i) {
    if (std::strcmp(argv[i], "--sidecar") == 0) return sidecarMain();
    if (std::strcmp(argv[i], "--hang") == 0) {
      std::cout << "{\"type\":\"hello\",\"tool\":\"stub\"}" << std::endl;
      std::this_thread::sleep_for(std::chrono::seconds(30));
      return 0;
    }
  }
  testManifest();
  testEvents();
  testCommandAndRequest();
  testSidecar(argc > 0 ? argv[0] : "tool_host_test");
  testFmriManifestFeatures();
  testWindowsSeriesAssignmentsEscaping();
  if (failures) {
    std::cerr << failures << " checks failed\n";
    return 1;
  }
  std::cout << "tool_host_test: ok\n";
  return 0;
}
