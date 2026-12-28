# Как писать модули для Aegleum

Модуль — это внешняя программа анализа (обычно на Python), которую Aegleum
запускает отдельным процессом, передаёт ей выбранные серии и параметры, а
результаты (карты, маски, таблицы, отчёты) показывает в своём окне.

См. также: [установка модулей](modules-install.md) и
[формат пакета модуля](module-package.md). Описание ниже соответствует
Aegleum 1.2.8.

## Содержание

1. [Как работают модули](#1-как-работают-модули)
2. [Структура папки модуля](#2-структура-папки-модуля)
3. [Манифест module.txt](#3-манифест-moduletxt)
4. [Протокол обмена](#4-протокол-обмена)
5. [Минимальный рабочий пример](#5-минимальный-рабочий-пример)
6. [Отладка и советы](#6-отладка-и-советы)

## 1. Как работают модули

- Модуль — обычный CLI-процесс. Aegleum запускает команду из манифеста
  (`command` + `args`) в папке модуля и добавляет `--request <JSON>`.
- Запрос передаётся **строкой JSON прямо в аргументе** `--request`, а не путём
  к файлу. Адаптеры встроенных модулей дополнительно принимают путь к
  JSON-файлу — это удобно при ручной отладке.
- Модуль отвечает построчным JSON в `stdout` (JSONL / NDJSON, UTF-8): одна
  строка — одно событие (`progress`, `result`, `done`, `error`, …). Строки,
  которые не начинаются с `{`, считаются журналом (`log`).
- Установка: панель «Модули» (клавиша `I`) → **«Установить модуль…»** →
  выбрать папку модуля (или репозитория с `module.txt`) либо ZIP-архив
  (подойдёт и ZIP, скачанный с GitHub: одиночная папка-обёртка вида
  `my-module-main/` снимается автоматически). Отдельной установки по URL нет.
- Модуль ставится в `modules/<id>/` (папку модулей можно сменить кнопкой
  выбора папки в панели «Модули»).
- Для Python-модуля установщик ищет готовое окружение (`.venv`, `venv`, …)
  рядом с кодом, а если его нет — создаёт `.venv` системным Python 3 и ставит
  зависимости из `requirements.txt` (также учитываются `pyproject.toml` /
  `setup.py`). Если в манифесте `command = python`, при запуске он
  подменяется на Python из `.venv` модуля. Ошибки `pip` не отменяют
  установку, но показываются в статусе.

## 2. Структура папки модуля

```
my-module/
  module.txt          # обязателен: манифест
  host_adapter.py     # точка входа (или любой скрипт/бинарник, указанный в args)
  requirements.txt    # необязательно: зависимости Python
  README.txt          # необязательно
  .venv/              # необязательно: готовое окружение
```

## 3. Манифест module.txt

Текстовый формат `ключ = значение`, UTF-8. Блок начинается с `[module]`
(или `[tool]`). Строки, начинающиеся с `#` или `//`, — комментарии.
Неизвестные ключи игнорируются.

```
[module]
id = threshold-overlay
name = Пороговая маска
version = 1.0.0
command = python
args = host_adapter.py --host-mode
inputs = ct:dicom|nifti
outputs = overlay, mask, table, report
requires = numpy, pydicom
autorun = false
param = threshold|Порог|number|300|-1000|3000|10
```

| Ключ | Значение |
|---|---|
| `id` | Идентификатор латиницей, уникальный; имя папки `modules/<id>/`. |
| `name` | Название в панели. Если пусто, используется `id`. |
| `version` | Версия модуля (необязательно). |
| `command` | Исполняемый файл: `python`, `python3`, `py` или путь к бинарнику. |
| `args` | Аргументы через пробел; аргумент с пробелами — в кавычках. Обычно `host_adapter.py --host-mode`. Ключа `entry` нет. |
| `workdir` | Рабочая папка процесса. Установщик записывает сюда папку установленного модуля. |
| `requires` (или `deps`) | Справка о зависимостях для панели. Реальная установка идёт по `requirements.txt`. |
| `source` | Необязательная ссылка на исходный репозиторий; если задана, передаётся модулю как `--source <путь>`. |
| `python` | Необязательное требование к версии Python для `.venv`, например `python = >=3.10,<3.13`. |
| `inputs` | Входные роли (см. ниже). Можно указывать несколько строк `inputs`. |
| `outputs` | Виды результатов через запятую (справочно для панели). |
| `autorun` | По умолчанию `true`: смена параметра перезапускает модуль. `false` / `0` / `no` / `off` — запуск только кнопкой «Запустить». |
| `param` | Параметр панели (см. ниже). Строк `param` может быть много. |
| `paradigm_options` | Только для модулей с таблицей «серия → парадигма» (фМРТ): `value:label,value:label,…`. |
| `paradigm_catalog` | Имя JSON-каталога парадигм рядом с модулем (фМРТ). |

Ключа `description` нет: такой ключ просто игнорируется.

### inputs

Список через запятую: `роль[:форматы][флаги]`.

- Форматы: `dicom`, `nifti`, можно оба через `|`: `t1:dicom|nifti`.
- `?` после роли или форматов — необязательный вход: `t1:dicom|nifti?`.
- `+` — можно выбрать несколько серий: `bold:dicom|nifti+`.
- Роль — произвольное имя (`pet`, `t1`, `ct`, `pdff`, `bold`, …); она
  возвращается в запросе в поле `series[].role`.

Примеры: `inputs = pet:dicom|nifti, t1:dicom|nifti?`,
`inputs = t1:dicom|nifti, bold:dicom|nifti+`.

### param

Поля разделяются `|`:

| Тип | Формат | В `params` запроса |
|---|---|---|
| число | `id\|Подпись\|number\|значение\|мин\|макс\|шаг` | число |
| логический | `id\|Подпись\|bool\|1` | `1` или `0` |
| выбор | `id\|Подпись\|choice\|значение_по_умолчанию\|a,b:Подпись B,c` | строка выбранного значения |

- `number` можно писать и как `float` или `int`; `bool` — как `check` /
  `checkbox`; `choice` — как `list`. Отдельного строкового типа нет.
- В `choice` вариант можно записать как `value:label`: в интерфейсе видна
  подпись `label`, а в запрос уходит `value`.
- Логическое значение по умолчанию истинно только для `1` или `true`.

### outputs

Известные виды: `overlay` (карта), `mask`, `scalar`, `table`, `report`,
`curve`, а также специализированные нативные панели `dynpet_view`,
`mrs_view`, `fmri_view`. Что именно будет показано, определяют события
`result`, которые прислал модуль.

## 4. Протокол обмена

### Запрос

Aegleum вызывает:

```
<command> <args> --request <JSON> [--source <путь>]
```

Пример запроса (переносы добавлены для чтения):

```json
{
  "type": "request",
  "lang": "ru",
  "study": "/data/study/ct",
  "root": "/data/study",
  "fusion": "",
  "series_uid": "1.2.826.0.1.3680043.8.498.10",
  "output": "/opt/aegleum/tool-results",
  "centre_mm": [0.0, 0.0, 12.5],
  "radius_mm": 0.0,
  "threshold": 0.0,
  "params": {"threshold": 300, "palette": "hot"},
  "series": [
    {"role": "ct", "folder": "/data/study/ct", "uid": "1.2.826.0.1.3680043.8.498.10",
     "modality": "CT", "description": "CT abdomen"}
  ],
  "study_series": [
    {"series_uid": "1.2.826.0.1.3680043.8.498.10", "study_uid": "1.2.826.0.1.3680043.8.498.1",
     "series_number": "3", "description": "CT abdomen", "modality": "CT",
     "folder": "/data/study/ct", "first_path": "/data/study/ct/IM-0003-00001.dcm",
     "slice_count": 120}
  ]
}
```

| Поле | Смысл |
|---|---|
| `lang` | Язык интерфейса вьюера: `"en"` или `"ru"`. Модуль может показывать свои сообщения на этом языке. |
| `study` | Папка открытой серии (поле совместимости). |
| `root` | Папка, которую открыл пользователь (корень списка серий). |
| `fusion` | Папка серии «поверх», может быть пустой. |
| `series_uid` | SeriesInstanceUID активной серии. |
| `output` | Папка для результатов: `tool-results` рядом с программой. Создавайте в ней свою подпапку. |
| `centre_mm`, `radius_mm`, `threshold` | 3D-курсор / центр VOI и порог, если заданы. |
| `params` | Значения параметров из манифеста по их `id`. |
| `params.series_assignments` | Только для модулей с `paradigm_options`: **строка** с JSON-списком `[{"uid": …, "path": …, "paradigm": …}]`. |
| `series` | Выбранные входы: элементы с полями `role`, `folder`, `uid`, `modality`, `description`. Для роли с `+` может быть несколько элементов одной роли. |
| `study_series` | Все серии текущего исследования (может отсутствовать). |

Полей `inputs` и `output_dir` Aegleum не пишет; адаптер фМРТ дополнительно
понимает `inputs` и `output_dir` только для совместимости со старыми
запросами. Ориентируйтесь на `series` и `output`.

Пути на Windows в JSON экранированы (`C:\\data\\ct`).

### События в stdout

По одному JSON-объекту на строку. Сбрасывайте буфер (`flush=True`).

```json
{"type":"hello","tool":"threshold-overlay","version":"1.0.0"}
{"type":"progress","value":0.25,"message":"Чтение серии"}
{"type":"log","message":"порог 300"}
{"type":"result","kind":"overlay","path":"/opt/aegleum/tool-results/threshold-overlay/mask.nii","label":"Порог 300","palette":"hot","vmin":0,"vmax":1}
{"type":"result","kind":"mask","path":".../mask.nii","label":"Маска"}
{"type":"result","kind":"scalar","label":"Объём","value":12.4,"unit":"мл"}
{"type":"result","kind":"table","path":".../table.csv","label":"Сводка"}
{"type":"result","kind":"curve","path":".../curve.csv","label":"Кривая"}
{"type":"result","kind":"report","path":".../report.html","label":"Отчёт"}
{"type":"done","code":0}
```

| Событие | Поля | Что делает Aegleum |
|---|---|---|
| `hello` | `tool`, `version` | Показывает «запущен». |
| `progress` | `value` от 0 до 1, `message` | Полоса прогресса и строка статуса. |
| `log` | `message` | Пишет в журнал результатов. |
| `result` | `kind`, `path`, `label`, … | См. ниже. |
| `done` | `code` | `code` ≠ 0 помечает запуск как неудачный. |
| `error` | `message`, `code` | Запуск считается неудачным, `message` показывается как причина. |

Виды `result`:

- `overlay` (или `map`) — NIfTI-карта `.nii` / `.nii.gz`. Необязательные
  `palette` (`hot`, `turbo`, `viridis`, `plasma`, `coolwarm`), `vmin`, `vmax`.
- `mask` — NIfTI-маска.
- `scalar` — число: `label`, `value`, `unit`.
- `table` — CSV-файл; первые строки показываются в журнале.
- `curve` — CSV из двух колонок `x,y` (строки с `#` пропускаются).
- `report` — HTML-отчёт. Обычно открывается во внешнем браузере; если модуль
  прислал `mrs_view`, `dynpet_view` или `fmri_view`, отчёт остаётся во вкладке.
- `dynpet_view`, `mrs_view`, `fmri_view` — JSON для специализированных
  нативных панелей соответствующих модулей. Для нового модуля обычно
  достаточно `overlay`, `mask`, `table`, `curve` и `report`.

Путь `path` может быть абсолютным или относительным к `workdir` модуля.

Итог запуска определяется кодом выхода процесса, а также событиями `error`
и `done` с ненулевым `code`. Завершайте работу с кодом `0` при успехе и
ненулевым при ошибке, а причину сообщайте событием `error`.

### Координаты и подложка

- DICOM хранит координаты пациента в системе LPS.
- NIfTI хранит аффинное преобразование в системе RAS. Aegleum читает
  `sform` (или `qform`) и сам переводит его в LPS, поэтому карту нужно
  сохранять со стандартным аффином NIfTI, без ручной смены знаков.
- Проще всего строить карту на сетке входной серии: тот же размер, то же
  положение и ориентация. Тогда наложение совпадает с анатомией без
  дополнительной регистрации. Если результат посчитан в другом
  пространстве, перенесите его на сетку подложки до отправки.
- Подложка выбирается по сериям, переданным модулю. Для специализированных
  панелей исходная анатомия указывается в их JSON (например,
  `anatomy_series_uid` в `fmri_view.json`); при сохранении результата
  Aegleum кладёт её копию в бандл как `files/base_anatomy.nii.gz`.

## 5. Минимальный рабочий пример

Модуль читает КТ-серию (DICOM-папку или NIfTI), строит маску вокселей не
ниже порога и возвращает маску как оверлей, CSV-таблицу и HTML-отчёт.

`module.txt`:

```
[module]
id = threshold-overlay
name = Пороговая маска
version = 1.0.0
command = python
args = host_adapter.py --host-mode
inputs = ct:dicom|nifti
outputs = overlay, mask, table, report
requires = numpy, pydicom
autorun = false
param = threshold|Порог|number|300|-1000|3000|10
param = palette|Палитра|choice|hot|hot:Hot,turbo:Turbo,viridis:Viridis
```

`requirements.txt`:

```
numpy
pydicom
```

`host_adapter.py`:

```python
#!/usr/bin/env python3
"""Минимальный модуль Aegleum: пороговая маска КТ + таблица + HTML-отчёт."""
import argparse
import html
import json
import sys
from pathlib import Path

import numpy as np


def emit(event):
    sys.stdout.write(json.dumps(event, ensure_ascii=False) + "\n")
    sys.stdout.flush()


def load_request(raw):
    # Aegleum передаёт JSON строкой; путь к файлу удобен для ручной отладки.
    text = raw.strip()
    if not text.startswith("{"):
        text = Path(text).read_text(encoding="utf-8-sig")
    return json.loads(text)


def find_input(request):
    for item in request.get("series") or []:
        if item.get("role") == "ct" and item.get("folder"):
            return Path(item["folder"])
    return Path(request.get("study") or ".")


def read_volume(path):
    """Возвращает (data[z, y, x] в единицах серии, affine NIfTI в RAS)."""
    if path.is_file() and (path.name.endswith(".nii") or path.name.endswith(".nii.gz")):
        return read_nifti(path)
    import pydicom

    slices = []
    for f in sorted(p for p in path.iterdir() if p.is_file()):
        try:
            ds = pydicom.dcmread(str(f))
        except Exception:
            continue
        if "PixelData" in ds and hasattr(ds, "ImagePositionPatient"):
            slices.append(ds)
    if not slices:
        raise RuntimeError("в папке нет DICOM-срезов с пикселями")
    orient = [float(v) for v in slices[0].ImageOrientationPatient]
    row, col = np.array(orient[:3]), np.array(orient[3:])
    normal = np.cross(row, col)
    slices.sort(key=lambda ds: float(np.dot([float(v) for v in ds.ImagePositionPatient], normal)))

    data = np.stack([
        ds.pixel_array.astype(np.float32) * float(getattr(ds, "RescaleSlope", 1) or 1)
        + float(getattr(ds, "RescaleIntercept", 0) or 0)
        for ds in slices
    ])
    dy, dx = [float(v) for v in slices[0].PixelSpacing]
    if len(slices) > 1:
        p0 = np.array([float(v) for v in slices[0].ImagePositionPatient])
        p1 = np.array([float(v) for v in slices[-1].ImagePositionPatient])
        dz = float(np.linalg.norm(p1 - p0)) / (len(slices) - 1)
    else:
        dz = float(getattr(slices[0], "SliceThickness", 1) or 1)
    origin = np.array([float(v) for v in slices[0].ImagePositionPatient])
    # Индексы NIfTI: i вдоль столбцов (направление row), j вдоль строк (направление col), k по срезам.
    lps = np.eye(4)
    lps[:3, 0] = row * dx
    lps[:3, 1] = col * dy
    lps[:3, 2] = normal * dz
    lps[:3, 3] = origin
    affine = np.diag([-1.0, -1.0, 1.0, 1.0]) @ lps  # LPS -> RAS
    return data, affine


def read_nifti(path):
    import gzip
    import struct

    raw = path.read_bytes()
    if raw[:2] == b"\x1f\x8b":
        raw = gzip.decompress(raw)
    endian = "<" if struct.unpack("<i", raw[:4])[0] == 348 else ">"
    dims = struct.unpack(endian + "8h", raw[40:56])
    nx, ny, nz = dims[1], dims[2], max(dims[3], 1)
    datatype = struct.unpack(endian + "h", raw[70:72])[0]
    dtype = {2: np.uint8, 4: np.int16, 8: np.int32, 16: np.float32, 64: np.float64, 512: np.uint16}[datatype]
    offset = int(struct.unpack(endian + "f", raw[108:112])[0])
    arr = np.frombuffer(raw, dtype=endian + np.dtype(dtype).str[1:], count=nx * ny * nz, offset=offset)
    data = arr.reshape((nz, ny, nx)).astype(np.float32)
    slope = struct.unpack(endian + "f", raw[112:116])[0] or 1.0
    inter = struct.unpack(endian + "f", raw[116:120])[0]
    data = data * slope + inter
    sform_code = struct.unpack(endian + "h", raw[254:256])[0]
    if sform_code > 0:
        affine = np.array(struct.unpack(endian + "12f", raw[280:328]), dtype=float).reshape(3, 4)
        affine = np.vstack([affine, [0, 0, 0, 1]])
    else:
        pixdim = struct.unpack(endian + "8f", raw[76:108])
        affine = np.diag([pixdim[1] or 1, pixdim[2] or 1, pixdim[3] or 1, 1.0])
    return data, affine


def write_nifti(path, data_zyx, affine):
    """Несжатый NIfTI-1 float32 с sform (аффин в RAS)."""
    import struct

    nz, ny, nx = data_zyx.shape
    hdr = bytearray(348)
    struct.pack_into("<i", hdr, 0, 348)
    struct.pack_into("<8h", hdr, 40, 3, nx, ny, nz, 1, 1, 1, 1)
    struct.pack_into("<h", hdr, 70, 16)   # float32
    struct.pack_into("<h", hdr, 72, 32)
    pix = np.linalg.norm(affine[:3, :3], axis=0)
    struct.pack_into("<8f", hdr, 76, 1.0, float(pix[0]), float(pix[1]), float(pix[2]), 1, 1, 1, 1)
    struct.pack_into("<f", hdr, 108, 352.0)
    struct.pack_into("<f", hdr, 112, 1.0)
    struct.pack_into("<h", hdr, 254, 1)   # sform_code
    struct.pack_into("<12f", hdr, 280, *[float(v) for v in affine[:3, :].reshape(-1)])
    hdr[344:348] = b"n+1\0"
    xyz = np.transpose(data_zyx, (2, 1, 0)).astype("<f4")  # порядок NIfTI: i меняется быстрее всего
    Path(path).write_bytes(bytes(hdr) + b"\0\0\0\0" + xyz.tobytes(order="F"))


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--request", required=True)
    parser.add_argument("--host-mode", action="store_true")
    parser.add_argument("--source")
    args = parser.parse_args()
    try:
        request = load_request(args.request)
        params = request.get("params") or {}
        threshold = float(params.get("threshold", 300))
        palette = str(params.get("palette", "hot"))

        emit({"type": "hello", "tool": "threshold-overlay", "version": "1.0.0"})
        emit({"type": "progress", "value": 0.1, "message": "Чтение серии"})
        data, affine = read_volume(find_input(request))

        emit({"type": "progress", "value": 0.5, "message": "Порог %.4g" % threshold})
        mask = (data >= threshold).astype(np.float32)
        voxel_ml = abs(float(np.linalg.det(affine[:3, :3]))) / 1000.0
        count = int(mask.sum())
        volume_ml = count * voxel_ml

        out = Path(request.get("output") or "tool-results") / "threshold-overlay"
        out.mkdir(parents=True, exist_ok=True)
        mask_path = out / "mask.nii"
        write_nifti(mask_path, mask, affine)
        table_path = out / "summary.csv"
        table_path.write_text(
            "Порог,Вокселей,Объём_мл\n%.6g,%d,%.3f\n" % (threshold, count, volume_ml),
            encoding="utf-8")
        report_path = out / "report.html"
        report_path.write_text(
            "<!doctype html><meta charset='utf-8'><title>Пороговая маска</title>"
            "<h1>Пороговая маска</h1><p>Порог: %s</p><p>Вокселей: %d</p><p>Объём: %.2f мл</p>"
            % (html.escape("%.6g" % threshold), count, volume_ml),
            encoding="utf-8")

        emit({"type": "result", "kind": "overlay", "path": str(mask_path),
              "label": "Порог %.4g" % threshold, "palette": palette, "vmin": 0, "vmax": 1})
        emit({"type": "result", "kind": "table", "path": str(table_path), "label": "Сводка"})
        emit({"type": "result", "kind": "scalar", "label": "Объём", "value": round(volume_ml, 3), "unit": "мл"})
        emit({"type": "result", "kind": "report", "path": str(report_path), "label": "Отчёт"})
        emit({"type": "progress", "value": 1.0, "message": "Готово"})
        emit({"type": "done", "code": 0})
        return 0
    except Exception as exc:  # причина попадёт в строку статуса
        emit({"type": "error", "code": 1, "message": str(exc)})
        return 1


if __name__ == "__main__":
    sys.exit(main())
```

Как попробовать:

1. Сохраните три файла в одну папку `threshold-overlay/`.
2. В Aegleum откройте КТ-исследование, откройте панель «Модули» (`I`) →
   «Установить модуль…» → выберите эту папку.
3. Выберите модуль, назначьте серию на вход `ct`, задайте порог и нажмите
   «Запустить».

## 6. Отладка и советы

- Запуск из консоли без интерфейса (запрос можно положить в файл):

  ```bash
  cd threshold-overlay
  python host_adapter.py --host-mode --request request.json
  ```

  Пример `request.json`:

  ```json
  {"type":"request","study":"/data/study/ct","output":"/tmp/tool-results",
   "params":{"threshold":300,"palette":"hot"},
   "series":[{"role":"ct","folder":"/data/study/ct","uid":"","modality":"CT","description":""}]}
  ```

- Каждая строка `stdout` должна быть либо одним JSON-объектом, либо строкой
  журнала. Не печатайте в `stdout` прогресс-бары библиотек; перенаправьте их
  в `stderr`.
- Всегда делайте `flush` после события, иначе прогресс появится только в конце.
- Ошибку описывайте событием `{"type":"error","message":"…"}` и завершайте
  процесс с ненулевым кодом: Aegleum покажет это сообщение вместо безликого
  «задание упало».
- Пути с кириллицей: открывайте файлы в Python как UTF-8. На Windows
  библиотеки, которые открывают файлы через узкую ANSI-строку (например,
  запись NIfTI в SimpleITK), не работают с не-ASCII путями — пишите
  результаты в ASCII-папку, например `%LOCALAPPDATA%`.
- Зависимости перечисляйте в `requirements.txt` с версиями, если важна
  совместимость. Тяжёлые пакеты (PyTorch, TensorFlow) ставятся долго.
- Результаты складывайте в подпапку `output`, чтобы модули не перезаписывали
  файлы друг друга, и возвращайте абсолютные пути.
- Не храните в модуле адреса серверов, личные пути и данные пациентов.


## Установка модуля из публичного репозитория GitHub

Кнопка «Установить модуль…» предлагает три источника: **GitHub**, **папка** и **ZIP**.
Иконки папки и ZIP в шапке панели «Модули» по-прежнему открывают локальную установку.

Для GitHub укажите публичный репозиторий в одном из видов:

- `https://github.com/owner/repo`
- `owner/repo`
- прямую ссылку на ZIP (`https://…/archive/….zip`)

Aegleum скачивает архив через `curl` (git не нужен): сначала `archive/HEAD.zip` (ветка по умолчанию), затем `main.zip` и `master.zip`. Архив распаковывается тем же `extractZip`, одиночная папка `repo-main/` снимается, после чего создаётся `.venv` и ставятся зависимости, как при установке из ZIP.

Пока модуль MR Spectroscopy не установлен, в панели «Модули» есть кнопка **MR Spectroscopy**: она ставит `nadelaevr/mrs-analysis` с GitHub в один клик. В диалоге установки с GitHub этот репозиторий подставлен по умолчанию. В базовую сборку модуль не вшивается.
