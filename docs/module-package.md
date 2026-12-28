# Единый формат пакета модуля Aegleum

Модуль — это папка (или ZIP с такой папкой), которую вьюер ставит в `modules/<id>/`
кнопкой «Установить модуль…» или `--install-module`. Вьюер **не** узнаёт
конкретный репозиторий по именам файлов: он читает только манифест `module.txt`.

## Содержимое пакета

```
my-module/
  module.txt          # обязателен
  host_adapter.py     # или другой entry из args
  README.txt          # необязательно
  origin.txt          # необязательно: путь к внешнему коду/.venv
  .venv/              # необязательно
```

## module.txt

```
[module]
id = my-module
name = My module
version = 1.1
command = python
args = host_adapter.py --host-mode
inputs = pet:dicom|nifti, t1:dicom|nifti?
outputs = overlay, scalar, report
requires = numpy, scipy, nibabel, ants, antspynet
source = origin.txt
param = thr|Threshold|number|10|0|100|1
```

- `inputs`: роль и форматы (`dicom`, `nifti`). `?` — необязательная роль.
- `outputs`: что хост умеет показать: `overlay` (карта), `mask`, `scalar`,
  `table`, `report`, `curve`.
- `command`/`args`: sidecar с NDJSON (`--host-mode`).

## События результата (NDJSON)

```
{"type":"result","kind":"overlay","path":"out/ai.nii.gz","label":"AI"}
{"type":"result","kind":"mask","path":"out/mask.nii.gz","label":"Brain"}
{"type":"result","kind":"scalar","label":"AI max","value":0.64,"unit":""}
{"type":"result","kind":"table","path":"out/clusters.csv","label":"Clusters"}
{"type":"result","kind":"report","path":"out/report.html","label":"Отчёт"}
{"type":"result","kind":"curve","path":"out/tac.csv","label":"TAC"}
```

Правка маски в этом билде ещё не готова: маска только показывается.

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
