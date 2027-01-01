<p align="center">
  <img src="assets/aegleum-logo.png" alt="Aegleum" width="420">
</p>

<p align="center"><a href="#русский">Русский</a> · <a href="#english">English</a></p>

<table>
  <tr>
    <td align="center" width="50%">
      <img src="docs/screenshots/01-multiphase-abdomen.png" alt="Four-phase synchronized abdominal CT in a 2x2 layout" width="100%">
      <br><sub>4-phase synchronized abdominal CT (2×2)</sub>
    </td>
    <td align="center" width="50%">
      <img src="docs/screenshots/02-3d-mpr-chest.png" alt="3D MPR of chest CT in the lung window" width="100%">
      <br><sub>3D MPR — chest CT, lung window</sub>
    </td>
  </tr>
  <tr>
    <td align="center" width="50%">
      <img src="docs/screenshots/03-3d-cinematic-abdomen.png" alt="3D Cinematic Rendering of arterial-phase abdominal CT" width="100%">
      <br><sub>3D Cinematic Rendering — arterial-phase abdominal CT</sub>
    </td>
    <td align="center" width="50%">
      <img src="docs/screenshots/04-3d-lungs-airways.png" alt="3D Volume Rendering — Lungs / Airways preset" width="100%">
      <br><sub>3D Volume Rendering — Lungs / Airways</sub>
    </td>
  </tr>
</table>

## Русский

**Aegleum** — нативный кроссплатформенный просмотрщик DICOM, ПЭТ/КТ и ПЭТ/МРТ для Windows и Linux. Работает в отдельном окне, без браузера, .NET и Java.

> Только для исследовательских и учебных целей. Не является медицинским изделием и не предназначено для клинической диагностики.

Лицензия: [GNU GPL v3.0](LICENSE). Сторонние компоненты перечислены в [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).

### Возможности

- MPR (аксиальная, корональная, сагиттальная плоскости) и косые срезы
- Фьюжн ПЭТ/КТ и ПЭТ/МРТ с расчётом SUVbw и SUVlbm
- 3D MIP, 3D VR и GPU 3D Cinematic Rendering, 3D-ножницы
- Straightened CPR
- Кросс-модальная корегистрация
- PACS: DICOMWeb, C-FIND, C-MOVE
- Подключаемые модули анализа (Python)

### Установка

Скачайте базовую сборку (без предустановленных модулей) со страницы [Releases](https://github.com/nadelaevr/aegleum/releases):

- Windows: `aegleum-<версия>-windows-x64.exe`
- Linux: `aegleum-<версия>-linux-x64.tar.gz` (внутри `install.sh` для установки в меню)

Внешние модули ставятся прямо из интерфейса кнопкой «Установить модуль…» (папка, ZIP или публичный репозиторий GitHub). MR Spectroscopy (`nadelaevr/mrs-analysis`) предлагается по умолчанию и ставится одной кнопкой с GitHub, без увеличения размера программы. Python-окружение `.venv` и зависимости настраиваются автоматически. Язык интерфейса переключается кнопкой EN/RU на панели.

### Сборка из исходников

По умолчанию собирается базовая версия без встроенных модулей:

```bash
# Linux (нужны libgtk-3-dev и libepoxy-dev)
./scripts/build-native-linux.sh

# Windows (кросс-сборка через Zig)
./scripts/build-native-windows.sh
```

Сборка с локально вшитыми манифестами (киты хранятся вне репозитория): добавьте `--with-modules` (или `-DAEGLEUM_BUNDLE_MODULES=ON` в CMake).

### Документация

- **[Как писать модули](docs/MODULES.ru.md)** — манифест `module.txt`, протокол `--request` / JSONL, минимальный рабочий пример ([English](docs/MODULES.md))
- [Установка модулей](docs/modules-install.ru.md) ([English](docs/modules-install.md))
- [Формат пакета модуля](docs/module-package.ru.md) ([English](docs/module-package.md))

---

## English

**Aegleum** is a native cross-platform DICOM, PET/CT and PET/MRI viewer for Windows and Linux. It runs in its own window, with no browser, .NET or Java required.

> For research and educational use only. Not a certified medical device. Not intended for clinical diagnosis or treatment decisions.

License: [GNU GPL v3.0](LICENSE). Third-party components are listed in [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).

### Features

- MPR (axial, coronal, sagittal) and oblique slices
- PET/CT and PET/MRI fusion with SUVbw and SUVlbm
- 3D MIP, 3D VR, and GPU 3D Cinematic Rendering, 3D scissors
- Straightened CPR
- Cross-modality co-registration
- PACS: DICOMWeb, C-FIND, C-MOVE
- Pluggable analysis modules (Python)

### Installation

Download the base build (no preinstalled modules) from [Releases](https://github.com/nadelaevr/aegleum/releases):

- Windows: `aegleum-<version>-windows-x64.exe`
- Linux: `aegleum-<version>-linux-x64.tar.gz` (includes `install.sh` for menu integration)

External modules are installed directly from the UI with “Install module…” (folder, ZIP, or a public GitHub repository). MR Spectroscopy (`nadelaevr/mrs-analysis`) is offered by default and installs in one click from GitHub, without increasing the program size. The Python `.venv` and dependencies are set up automatically. The interface language is switched with the EN/RU button on the toolbar.

### Building from source

By default the base version without bundled modules is built:

```bash
# Linux (requires libgtk-3-dev and libepoxy-dev)
./scripts/build-native-linux.sh

# Windows (cross-compiled with Zig)
./scripts/build-native-windows.sh
```

To build with locally embedded manifests (kits kept outside this repository), add `--with-modules` (or `-DAEGLEUM_BUNDLE_MODULES=ON` in CMake).

### Documentation

- **[Writing modules](docs/MODULES.md)** — `module.txt` manifest, `--request` / JSONL protocol, minimal working example ([Русский](docs/MODULES.ru.md))
- [Installing modules](docs/modules-install.md) ([Русский](docs/modules-install.ru.md))
- [Module package format](docs/module-package.md) ([Русский](docs/module-package.ru.md))
