// Юнит-тесты выбора пакета cupy-cuda* и разбора nvidia-smi.
#include "module_gpu_deps.hpp"

#include <iostream>
#include <string>

namespace {

int failures = 0;
#define CHECK(condition)                                                         do {                                                                             if (!(condition)) {                                                              std::cerr << "check failed: " #condition " (line " << __LINE__ << ")\n";       ++failures;                                                                  }                                                                            } while (false)

}  // namespace

int main() {
  using namespace pet::gpu_deps;

  CHECK(!moduleWantsCupy("sample-module", "", ""));
  CHECK(moduleWantsCupy("test-gpu-module", "numpy, cupy", ""));
  CHECK(!moduleWantsCupy("dynpet", "antspyx", ""));
  CHECK(!moduleWantsCupy("sample-module", "torch", ""));
  CHECK(moduleWantsCupy("packaged", "numpy, cupy", ""));
  CHECK(moduleWantsCupy("other", "", "gpu_requires = cupy\n"));
  CHECK(moduleWantsCupy("other", "", "param = gpu|GPU (CuPy)|bool|0\n"));
  CHECK(!moduleWantsCupy("other", "numpy", "param = thr|Порог|number|1\n"));

  const char* smi12 =
      "| NVIDIA-SMI 560.35.03    Driver Version: 560.35.03    CUDA Version: 12.6     |\n"
      "|   0  NVIDIA GeForce GTX 1660 SUPER     On  |   00000000:01:00.0  On |\n";
  CHECK(nvidiaSmiLooksPresent(smi12, 0));
  CHECK(parseCudaMajorFromNvidiaSmi(smi12) == 12);
  CHECK(chooseCupyPipPackage(true, parseCudaMajorFromNvidiaSmi(smi12)) == "cupy-cuda12x");

  const char* smi11 =
      "NVIDIA-SMI 470.82.01    Driver Version: 470.82.01    CUDA Version: 11.4\n";
  CHECK(parseCudaMajorFromNvidiaSmi(smi11) == 11);
  CHECK(chooseCupyPipPackage(true, parseCudaMajorFromNvidiaSmi(smi11)) == "cupy-cuda11x");

  const char* smiQ =
      "CUDA Version                         : 12.8\n"
      "Product Name                         : NVIDIA GeForce RTX 3060\n";
  CHECK(parseCudaMajorFromNvidiaSmi(smiQ) == 12);

  // Драйвер есть, версию CUDA не распарсили → считаем CUDA 12.
  CHECK(chooseCupyPipPackage(true, std::nullopt) == "cupy-cuda12x");

  // Нет NVIDIA (CPU / AMD Radeon) — пакет не выбираем.
  CHECK(chooseCupyPipPackage(false, std::nullopt).empty());
  CHECK(chooseCupyPipPackage(false, 12).empty());
  CHECK(!nvidiaSmiLooksPresent("command not found", 127));
  CHECK(!nvidiaSmiLooksPresent("", 1));

  // Слишком старая CUDA — не ставим битое колесо.
  CHECK(chooseCupyPipPackage(true, 10).empty());

  CHECK(cupyProbeSucceeded("CUPY_OK 1\n", 0));
  CHECK(!cupyProbeSucceeded("ModuleNotFoundError: No module named 'cupy'\n", 1));
  CHECK(!cupyProbeSucceeded("CUPY_OK 1\n", 1));
  CHECK(std::string(cupyProbeCode()).find("import cupy") != std::string::npos);

  if (failures) {
    std::cerr << failures << " checks failed\n";
    return 1;
  }
  std::cout << "module_gpu_deps_test: ok\n";
  return 0;
}
