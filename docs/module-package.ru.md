# Формат пакета модуля Aegleum

[English](module-package.md) · **Русский**

См. также [установка модулей](modules-install.ru.md) и [как писать модули](MODULES.ru.md).

Модуль — это папка (или ZIP с такой папкой), которую вьюер ставит кнопкой
«Установить модуль…» или командой `--install-module`, а также публичный
репозиторий GitHub с такой папкой. Вьюер **не** узнаёт модуль по именам
файлов: он ищет только манифест `module.txt`.

## Содержимое пакета

```
my-module/
  module.txt          # обязателен; можно положить в подпапку module/, aegleum-module/ или packaging/
  host_adapter.py     # скрипт из args (не нужен, если args начинается с флага, например -m my_package)
  requirements.txt    # необязательно: зависимости Python
  pyproject.toml      # необязательно: вместо requirements.txt (или setup.py)
  README.txt          # необязательно
  .venv/              # необязательно: готовое окружение
```

- В ZIP допустима одиночная папка-обёртка (`my-module-main/`, как в архивах
  GitHub): она снимается автоматически, в том числе несколько уровней
  подряд, пока внутри одна папка и нет файлов.
- Если `module.txt` лежит в `module/`, `aegleum-module/` или `packaging/`,
  а `requirements.txt` / `pyproject.toml` / `setup.py` — в корне пакета,
  корнем кода считается корень пакета.
- Вместо папки можно указать сам файл `module.txt`.
- Файлы `origin.txt` и установленный `module.txt` с путями создаёт сам
  установщик; класть `origin.txt` в пакет не нужно.

## Что делает установщик

| Источник | Куда попадает код | `workdir` |
|---|---|---|
| ZIP или GitHub | `<папка модулей>/<id>/src/` | `<папка модулей>/<id>/src` |
| папка | остаётся в исходной папке (не копируется) | исходная папка |

В обоих случаях в `<папка модулей>/<id>/` записываются `module.txt`,
`origin.txt` и `README.txt`. `id` берётся из `module.txt`; если модуль с
таким `id` уже установлен, он заменяется.

## module.txt

```
[module]
id = my-module
name = My module
version = 1.1
command = python
args = host_adapter.py --host-mode
inputs = pet:dicom|nifti, t1:dicom|nifti?
outputs = overlay, mask, scalar, table, report, curve
requires = numpy, scipy, nibabel
autorun = false
param = thr|Threshold|number|10|0|100|1
```

- `id` и `command` обязательны.
- `inputs`: роль и форматы (`dicom`, `nifti`). `?` — необязательная роль,
  `+` — можно выбрать несколько серий, `*` — несколько серий и
  необязательная роль.
- `outputs`: справочный список видов результатов: `overlay` (карта),
  `mask`, `scalar`, `table`, `report`, `curve`, а также `mrs_view`,
  `dynpet_view`, `fmri_view`.
- `autorun = false` — изменение параметра не перезапускает модуль
  автоматически.
- `command`/`args`: команда запуска; адаптер общается с вьюером по NDJSON.
- Полное описание ключей — в [инструкции по написанию модулей](MODULES.ru.md#3-манифест-moduletxt).

## События результата (NDJSON)

```
{"type":"result","kind":"overlay","path":"out/map.nii.gz","label":"Map"}
{"type":"result","kind":"mask","path":"out/mask.nii.gz","label":"Brain"}
{"type":"result","kind":"scalar","label":"Max","value":0.64,"unit":""}
{"type":"result","kind":"table","path":"out/table.csv","label":"Table"}
{"type":"result","kind":"report","path":"out/report.html","label":"Report"}
{"type":"result","kind":"curve","path":"out/curve.csv","label":"Curve"}
```

Каждое событие — плоский JSON-объект в одной строке. Маски во вкладке
результатов можно править кистью и ластиком.

## Возможности хоста (без модулей)

NIfTI открывается как обычная серия: просмотр, окно/уровень, скролл,
ориентация, линейка/ROI/VOI/пороговый VOI, наложение карт, фьюжн и
корегистрация с другим DICOM/NIfTI. Модули этим пользуются, но не обязаны
быть установлены, чтобы открыть `.nii`.

Публичный репозиторий не содержит китов модулей: `native/src/embedded_module_kits.hpp`
генерируется `scripts/embed_module_kits.py` и по умолчанию пуст. Локальная
персональная сборка (`--with-modules` / `-DAEGLEUM_BUNDLE_MODULES=ON`) может
вшить киты из каталога вне репозитория:

    python3 scripts/embed_module_kits.py --kits-dir /path/to/private-kits
