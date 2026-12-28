#pragma once
// Правила автоустановки GPU-зависимостей модулей (CuPy).
// Чистая логика без Win32/POSIX: её вызывают установщик модулей и юнит-тесты.

#include <cctype>
#include <optional>
#include <string>
#include <string_view>

namespace pet::gpu_deps {

inline std::string toLowerAscii(std::string text) {
  for (char& c : text) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return text;
}

// Модуль хочет CuPy, если:
// - в requires / gpu_requires есть «cupy»,
// - в манифесте есть param id=gpu с подписью про CuPy.
inline bool moduleWantsCupy(std::string_view kindOrId, std::string_view requiresField,
                            std::string_view manifestText) {
  (void)kindOrId;

  const std::string req = toLowerAscii(std::string(requiresField));
  if (req.find("cupy") != std::string::npos) return true;

  const std::string text = toLowerAscii(std::string(manifestText));
  if (text.find("gpu_requires") != std::string::npos && text.find("cupy") != std::string::npos) {
    return true;
  }
  // param = gpu|GPU (CuPy)|bool|…
  if (text.find("param = gpu|") != std::string::npos && text.find("cupy") != std::string::npos) {
    return true;
  }
  return false;
}

// Достаёт мажорную версию CUDA из вывода nvidia-smi.
// Ищет «CUDA Version: 12.8» (заголовок) или «CUDA Version : 12.8» (nvidia-smi -q).
inline std::optional<int> parseCudaMajorFromNvidiaSmi(std::string_view text) {
  const std::string lower = toLowerAscii(std::string(text));
  const std::string key = "cuda version";
  std::size_t pos = 0;
  while ((pos = lower.find(key, pos)) != std::string::npos) {
    pos += key.size();
    while (pos < lower.size() &&
           (lower[pos] == ' ' || lower[pos] == '	' || lower[pos] == ':' || lower[pos] == '=')) {
      ++pos;
    }
    if (pos >= lower.size() || !std::isdigit(static_cast<unsigned char>(lower[pos]))) continue;
    int major = 0;
    while (pos < lower.size() && std::isdigit(static_cast<unsigned char>(lower[pos]))) {
      major = major * 10 + (lower[pos] - '0');
      ++pos;
    }
    if (major > 0) return major;
  }
  return std::nullopt;
}

// true, если nvidia-smi вообще что-то осмысленное вернул (есть NVIDIA-драйвер).
inline bool nvidiaSmiLooksPresent(std::string_view text, int exitCode) {
  if (exitCode != 0) return false;
  const std::string lower = toLowerAscii(std::string(text));
  if (lower.find("nvidia-smi") != std::string::npos) return true;
  if (lower.find("cuda version") != std::string::npos) return true;
  if (lower.find("driver version") != std::string::npos) return true;
  if (lower.find("geforce") != std::string::npos || lower.find("quadro") != std::string::npos ||
      lower.find("tesla") != std::string::npos || lower.find("rtx") != std::string::npos) {
    return true;
  }
  return false;
}

// Пустая строка = CuPy ставить не нужно (нет NVIDIA / CPU / AMD).
// Иначе имя колеса pip: cupy-cuda12x / cupy-cuda11x.
inline std::string chooseCupyPipPackage(bool hasNvidiaGpu, std::optional<int> cudaMajor) {
  if (!hasNvidiaGpu) return {};
  if (!cudaMajor.has_value()) {
    // Современный драйвер NVIDIA почти всегда тянет CUDA 12 runtime API.
    return "cupy-cuda12x";
  }
  const int major = *cudaMajor;
  if (major <= 0) return "cupy-cuda12x";
  if (major == 11) return "cupy-cuda11x";
  // 12, 13, … — ставим ветку 12x (актуальные колёса CuPy).
  if (major >= 12) return "cupy-cuda12x";
  // Старые CUDA 10 и ниже не поддерживаем тихо — лучше не ставить битое колесо.
  return {};
}

// Разбор вывода пробного «import cupy»: успех, если есть метка CUPY_OK.
inline bool cupyProbeSucceeded(std::string_view stdoutText, int exitCode) {
  if (exitCode != 0) return false;
  return std::string(stdoutText).find("CUPY_OK") != std::string::npos;
}

inline const char* cupyProbeCode() {
  // Одной строкой: многострочный аргумент -c ломает разбор командной строки Windows.
  return "import cupy as cp; n = cp.cuda.runtime.getDeviceCount(); "
         "cp.zeros(1, dtype=cp.float32).sum(); print('CUPY_OK', n)";
}

}  // namespace pet::gpu_deps
