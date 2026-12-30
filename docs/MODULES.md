# Writing modules for Aegleum

**English** · [Русский](MODULES.ru.md)

A module is an external analysis program (usually written in Python) that
Aegleum starts as a separate process. Aegleum passes it the selected series
and parameters, and shows its results (maps, masks, tables, reports) in its
own window.

See also: [installing modules](modules-install.md) and the
[module package format](module-package.md). This description matches
Aegleum 1.3.3.

## Contents

1. [How modules work](#1-how-modules-work)
2. [Module folder layout](#2-module-folder-layout)
3. [The module.txt manifest](#3-the-moduletxt-manifest)
4. [Communication protocol](#4-communication-protocol)
5. [Minimal working example](#5-minimal-working-example)
6. [Debugging and tips](#6-debugging-and-tips)

## 1. How modules work

- A module is an ordinary CLI process. Aegleum runs the command from the
  manifest (`command` + `args`) in the module's working directory
  (`workdir`) and appends `--request <JSON>`. If the manifest defines
  `source`, it also appends `--source <value>`.
- The request is passed as a **JSON string directly in the `--request`
  argument**, not as a path to a file. For manual debugging it is convenient
  if the adapter also accepts a path to a JSON file (the example below does).
- The module replies with line-delimited JSON on `stdout` (JSONL / NDJSON,
  UTF-8): one line is one event (`progress`, `result`, `done`, `error`, …).
  Lines that do not start with `{` are treated as log output (`log`). The
  module's `stderr` is routed to the same pipe as `stdout`, so `stderr`
  messages end up in the log as well.
- The child Python process gets `PYTHONUTF8=1` and `PYTHONIOENCODING=utf-8`
  (plus `PYTHONUNBUFFERED=1` on Linux), so UTF-8 output works on Windows too.
- Installation: **Modules** panel (key `I`) → **“Install module…”** →
  source **GitHub**, **Folder** or **ZIP**. The folder or ZIP must contain
  `module.txt`; a single wrapper folder such as `my-module-main/` (as in
  GitHub ZIPs) is stripped automatically. See the
  [installation guide](modules-install.md) for details.
- Each module gets a folder `<modules folder>/<id>/`. By default the modules
  folder is `modules` next to the program; it can be changed with the folder
  button in the header of the Modules panel.
- For a Python module the installer looks for an existing environment
  (`.venv`, `venv`, `env`) next to the code. If there is none, it creates
  `.venv` with the system Python 3 and installs dependencies from
  `requirements.txt`, `pyproject.toml` / `setup.py` and the manifest's
  `requires` line. During installation, `command` in the installed
  `module.txt` is replaced with the path to the module's Python; if it is
  still `python` / `python3` / `py`, it is replaced with the module's `.venv`
  Python at launch. `pip` errors do not cancel the installation, but they are
  reported in the installation message. If `.venv` is missing at launch,
  Aegleum tries to create it automatically.

## 2. Module folder layout

```
my-module/
  module.txt          # required: the manifest (may be in a module/, aegleum-module/ or packaging/ subfolder)
  host_adapter.py     # entry point (or any script/binary named in args)
  requirements.txt    # optional: Python dependencies
  pyproject.toml      # optional: instead of requirements.txt
  README.txt          # optional
  .venv/              # optional: an existing environment
```

## 3. The module.txt manifest

A text format of `key = value` lines, UTF-8. A block starts with `[module]`
(or `[tool]`). Lines starting with `#` or `//` are comments (a comment must
be on its own line). Keys are case-insensitive. Unknown keys are ignored. A
line without `=` or a key outside a block is a parse error, and the module
is not installed. If the file contains several blocks, the first one is used.

`id` and `command` are required.

```
[module]
id = threshold-overlay
name = Threshold mask
version = 1.0.0
command = python
args = host_adapter.py --host-mode
inputs = ct:dicom|nifti
outputs = overlay, mask, table, report
requires = numpy, pydicom
autorun = false
param = threshold|Threshold|number|300|-1000|3000|10
```

| Key | Meaning |
|---|---|
| `id` | Required. Identifier, unique among modules; the name of the `<modules folder>/<id>/` folder. Must not be empty, start with `.`, or contain `..`, `/`, `\` or `:`. |
| `name` | Name shown in the panel. If empty, `id` is used. |
| `version` | Module version (optional). |
| `command` | Required. Executable: `python`, `python3`, `py`, or a path to an interpreter/binary. |
| `args` | Space-separated arguments; an argument containing spaces goes in quotes (`"` or `'`). Usually `host_adapter.py --host-mode`. The first argument is the adapter script, which must be in the module folder (it may be a relative path such as `pkg/host_adapter.py`); if it starts with `-` (for example `-m my_package`), no separate adapter file is needed. There is no `entry` key. |
| `workdir` | Working directory of the process. The installer writes the module's code folder here. If empty, `<modules folder>/<id>/` is used. |
| `requires` (or `deps`) | Comma-separated Python dependencies. Used during installation: missing packages are installed with `pip` if they are still missing after `requirements.txt` / `pyproject.toml`. |
| `gpu_requires` | If it contains `cupy` (or `cupy` is listed in `requires`), the installer installs `cupy-cuda12x` / `cupy-cuda11x` when an NVIDIA GPU is present. The installer does not read a `requirements_gpu.txt` file. |
| `source` | Optional. If set, it is passed to the module as `--source <value>`. The installer writes `.` here (the code is in `workdir`) or `origin.txt`. |
| `python` | Optional Python version requirement for `.venv`, for example `python = >=3.10,<3.13`. If absent, `requires-python` from `pyproject.toml` is used. |
| `inputs` (or `input`) | Input roles (see below). Several `inputs` lines are allowed. |
| `outputs` (or `output`) | Comma-separated result kinds (informational; does not affect display). |
| `autorun` | `true` by default: if the module has already been run and is not currently running, changing a parameter reruns it after 350 ms. `false` / `0` / `no` / `off` means it is rerun only with the **Run** button. |
| `param` | A panel parameter (see below). Any number of `param` lines is allowed. |
| `paradigm_options` | Only for modules with a “series → paradigm” table (fMRI): `value:label,value:label,…`. |
| `paradigm_catalog` | Name of a JSON paradigm catalog next to the module (fMRI). |

There is no `description` key: such a key is simply ignored.

### inputs

A comma-separated list of `role[:formats][flags]`.

- Formats: `dicom`, `nifti`, or both separated by `|`: `t1:dicom|nifti`.
  Formats are parsed, but the panel does not currently filter series by them.
- `?` after the role or formats marks an optional input: `t1:dicom|nifti?`.
- `+` allows selecting several series: `bold:dicom|nifti+`.
- `*` means several series and an optional input at the same time.
- Instead of formats, `optional` / `opt` / `?` or `required` / `req` may
  follow the `:`.
- The role is lower-cased and returned in the request in `series[].role`.
  Automatic series assignment recognizes the roles `pet`, `ct`, `t1`, `t2`,
  `dynamic4d` (and `pdff`); for any other role the user picks a series from
  the whole list.

Examples: `inputs = pet:dicom|nifti, t1:dicom|nifti?`,
`inputs = t1:dicom|nifti, bold:dicom|nifti+`.

A run does not start while a required role has no series selected
(“a series is required for role …”).

### param

Fields are separated by `|`:

| Type | Format | In the request `params` |
|---|---|---|
| number | `id\|Label\|number\|value\|min\|max\|step` | number |
| boolean | `id\|Label\|bool\|1` | `1` or `0` |
| choice | `id\|Label\|choice\|default_value\|a,b:Label B,c` | string of the selected value |

- At least three fields are required: `id`, label, type. An empty label is
  replaced with `id`.
- `number` may also be written as `float` or `int`; `bool` as `check` /
  `checkbox`; `choice` as `list`. There is no separate string type. An
  unknown type is a manifest parse error.
- For `number`, the value, min, max and step are optional (defaults 0, 0, 1
  and 0.1). If max is omitted, it is at least the value.
- In `choice`, an option may be written as `value:label`: the UI shows
  `label`, and `value` is sent in the request. If the default is not in the
  list, the first option is used.
- A boolean default is true only for `1` or `true`.
- Clicking a parameter changes it by one step / toggles it / selects the
  next option; the wheel and right-click move in both directions.

### outputs

Known kinds: `overlay` (map), `mask`, `scalar`, `table`, `report`, `curve`,
and the specialized native panels `dynpet_view`, `mrs_view`, `fmri_view`.
What is actually shown is determined by the `result` events sent by the
module.

## 4. Communication protocol

### Request

Aegleum calls:

```
<command> <args> --request <JSON> [--source <value>]
```

Example request (line breaks added for readability):

```json
{
  "type": "request",
  "lang": "en",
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

| Field | Meaning |
|---|---|
| `lang` | UI language of the viewer: `"en"` or `"ru"`. The module may show its messages in this language. |
| `study` | Folder of the open series (compatibility field). |
| `root` | Folder opened by the user (root of the series list). |
| `fusion` | Folder of the overlay (“top”) series; may be empty. |
| `series_uid` | SeriesInstanceUID of the active series. |
| `output` | Results folder: `tool-results` next to the program (not next to the modules folder). Create your own subfolder inside it. |
| `centre_mm`, `radius_mm`, `threshold` | 3D cursor / center of the threshold VOI and its threshold, if a VOI is defined (otherwise 0). |
| `params` | Values of the manifest parameters, keyed by their `id`. |
| `params.series_assignments` | Only for modules with `paradigm_options`: a **string** containing a JSON list of `{"uid": …, "path": …, "description": …, "paradigm": …}`. |
| `series` | Selected inputs: items with `role`, `folder`, `uid`, `modality`, `description`. A role with `+` may produce several items with the same role. `folder` is always a directory: for a DICOM series, the folder with the slices; for a NIfTI series, the folder that contains the `.nii` / `.nii.gz` file. For compatibility, an empty `pet` / `dynamic4d` role receives `study`, and an empty `t1` / `t2` / `ct` / `pdff` role receives `fusion`. |
| `study_series` | Series of the current study from the series list (may be absent). |

Aegleum does not write `inputs` or `output_dir` fields. Rely on `series` and `output`.

Windows paths are escaped in JSON (`C:\\data\\ct`).

### Events on stdout

One JSON object per line. The object must be **flat**: only strings,
numbers, `true`/`false`/`null`, no nested objects or arrays. A line that
starts with `{` but cannot be parsed is silently dropped. Flush the output
(`flush=True`).

```json
{"type":"hello","tool":"threshold-overlay","version":"1.0.0"}
{"type":"progress","value":0.25,"message":"Reading series"}
{"type":"log","message":"threshold 300"}
{"type":"result","kind":"overlay","path":"/opt/aegleum/tool-results/threshold-overlay/mask.nii","label":"Threshold 300","palette":"hot","vmin":0,"vmax":1}
{"type":"result","kind":"mask","path":".../mask.nii","label":"Mask"}
{"type":"result","kind":"scalar","label":"Volume","value":12.4,"unit":"ml"}
{"type":"result","kind":"table","path":".../table.csv","label":"Summary"}
{"type":"result","kind":"curve","path":".../curve.csv","label":"Curve"}
{"type":"result","kind":"report","path":".../report.html","label":"Report"}
{"type":"done","code":0}
```

| Event | Fields | What Aegleum does |
|---|---|---|
| `hello` | `tool`, `version` | Shows “started”. |
| `progress` | `value` from 0 to 1, `message` | Progress bar and status line. |
| `log` | `message` | Adds to the results log. |
| `result` | `kind`, `path`, `label`, … | See below. |
| `done` | `code` | A non-zero `code` marks the run as failed. |
| `error` | `message`, `code` | The run is treated as failed; `message` is shown as the reason. |

Result kinds:

- `overlay` (or `map`) — a NIfTI map `.nii` / `.nii.gz`, shown as an overlay
  layer. Optional `palette` (`hot` by default, `turbo`, `viridis`, `plasma`,
  `coolwarm`), `vmin` (lower threshold of the layer), `vmax` (upper cutoff).
- `mask` — a NIfTI mask. In the results tab a mask can be edited with the
  brush and eraser and post-processed.
- `scalar` — a number: `label`, `value`, `unit`.
- `table` — a CSV file (the `,` or `;` delimiter is detected from the first
  line); the table is shown in the results tab, and its first rows in the log.
- `curve` — a CSV with two columns `x,y` (or `x;y`; lines starting with `#`
  are skipped), drawn as a plot in the panel.
- `report` — a report, usually HTML (PDF is accepted too). It is normally
  opened in an external application; if the module also sent `mrs_view`,
  `dynpet_view` or `fmri_view`, the report stays in the results tab.
- `dynpet_view`, `mrs_view`, `fmri_view` — JSON for the specialized native
  panels (dynamic PET kinetics, MR spectroscopy, fMRI). For a new module,
  `overlay`, `mask`, `table`, `curve` and `report` are usually enough.

`path` may be absolute or relative: a relative path is first looked up
against the module's `workdir`, then against the program folder.

Results are shown in the results tab only after a successful run. The
outcome is determined by the process exit code and by `error` events and
`done` events with a non-zero `code`. Exit with code `0` on success and a
non-zero code on failure, and report the reason with an `error` event. On
failure Aegleum shows “job failed (code N)” together with the `error`
message or the last log line (for example, the exception line of a
traceback).

Cancellation: the **Cancel** button forcibly terminates the module process
(`TerminateProcess` on Windows, `SIGKILL` to the whole process group on
Linux).

A finished result can be saved from the results tab into a self-contained
folder `<id>-<YYYYMMDD-HHMMSS>/` with a `pet-viewer-result.json` file and
copies of the artifacts in `files/`, and later reopened with the “Open saved
module result…” button in the header of the Modules panel.

### Coordinates and background

- DICOM stores patient coordinates in the LPS system.
- NIfTI stores the affine transform in the RAS system. Aegleum reads `sform`
  (or `qform`) and converts it to LPS itself, so save the map with a
  standard NIfTI affine, without flipping signs manually.
- The simplest approach is to compute the map on the grid of the input
  series: same size, position and orientation. The overlay then matches the
  anatomy without extra registration. If the result was computed in another
  space, resample it onto the background grid before sending it.
- The background is chosen from the series passed to the module. For the
  specialized panels, the source anatomy is named in their JSON (for
  example, `anatomy_series_uid`); when a result is saved, Aegleum stores a
  copy of it in the result folder as `files/base_anatomy.nii.gz`.

## 5. Minimal working example

The module reads a CT series (a DICOM folder or NIfTI), builds a mask of
voxels at or above a threshold, and returns the mask as an overlay, a CSV
table and an HTML report.

`module.txt`:

```
[module]
id = threshold-overlay
name = Threshold mask
version = 1.0.0
command = python
args = host_adapter.py --host-mode
inputs = ct:dicom|nifti
outputs = overlay, mask, table, report
requires = numpy, pydicom
autorun = false
param = threshold|Threshold|number|300|-1000|3000|10
param = palette|Palette|choice|hot|hot:Hot,turbo:Turbo,viridis:Viridis
```

`requirements.txt`:

```
numpy
pydicom
```

`host_adapter.py`:

```python
#!/usr/bin/env python3
"""Minimal Aegleum module: CT threshold mask + table + HTML report."""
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
    # Aegleum passes JSON as a string; a file path is convenient for manual debugging.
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
    """Returns (data[z, y, x] in series units, NIfTI affine in RAS)."""
    if path.is_file() and (path.name.endswith(".nii") or path.name.endswith(".nii.gz")):
        return read_nifti(path)
    # series[].folder is always a directory; a NIfTI series is a .nii/.nii.gz file inside it.
    niftis = sorted(p for p in path.iterdir()
                    if p.is_file() and p.name.lower().endswith((".nii", ".nii.gz")))
    if niftis:
        return read_nifti(niftis[0])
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
        raise RuntimeError("no DICOM slices with pixel data in the folder")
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
    # NIfTI indices: i along columns (row direction), j along rows (column direction), k along slices.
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
    """Uncompressed NIfTI-1 float32 with sform (affine in RAS)."""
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
    xyz = np.transpose(data_zyx, (2, 1, 0)).astype("<f4")  # NIfTI order: i varies fastest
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
        emit({"type": "progress", "value": 0.1, "message": "Reading series"})
        data, affine = read_volume(find_input(request))

        emit({"type": "progress", "value": 0.5, "message": "Threshold %.4g" % threshold})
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
            "Threshold,Voxels,Volume_ml\n%.6g,%d,%.3f\n" % (threshold, count, volume_ml),
            encoding="utf-8")
        report_path = out / "report.html"
        report_path.write_text(
            "<!doctype html><meta charset='utf-8'><title>Threshold mask</title>"
            "<h1>Threshold mask</h1><p>Threshold: %s</p><p>Voxels: %d</p><p>Volume: %.2f ml</p>"
            % (html.escape("%.6g" % threshold), count, volume_ml),
            encoding="utf-8")

        emit({"type": "result", "kind": "overlay", "path": str(mask_path),
              "label": "Threshold %.4g" % threshold, "palette": palette, "vmin": 0, "vmax": 1})
        emit({"type": "result", "kind": "table", "path": str(table_path), "label": "Summary"})
        emit({"type": "result", "kind": "scalar", "label": "Volume", "value": round(volume_ml, 3), "unit": "ml"})
        emit({"type": "result", "kind": "report", "path": str(report_path), "label": "Report"})
        emit({"type": "progress", "value": 1.0, "message": "Done"})
        emit({"type": "done", "code": 0})
        return 0
    except Exception as exc:  # the reason will appear in the status line
        emit({"type": "error", "code": 1, "message": str(exc)})
        return 1


if __name__ == "__main__":
    sys.exit(main())
```

To try it:

1. Save the three files in one folder, `threshold-overlay/`.
2. In Aegleum, open a CT study, open the Modules panel (`I`) →
   “Install module…” → **Folder** → select this folder.
3. Select the module, assign a series to the `ct` input, set the threshold
   and click **Run**.

## 6. Debugging and tips

- Run from a console without the UI (the request may be stored in a file):

  ```bash
  cd threshold-overlay
  python host_adapter.py --host-mode --request request.json
  ```

  Example `request.json`:

  ```json
  {"type":"request","lang":"en","study":"/data/study/ct","output":"/tmp/tool-results",
   "params":{"threshold":300,"palette":"hot"},
   "series":[{"role":"ct","folder":"/data/study/ct","uid":"","modality":"CT","description":""}]}
  ```

- Every `stdout` line must be either one flat JSON object or a log line. Do
  not print library progress bars: `stderr` is read as log output too, so
  progress bars are best disabled.
- Always flush after an event, otherwise progress appears only at the end.
- Describe an error with an `{"type":"error","message":"…"}` event and exit
  with a non-zero code: Aegleum will show this message instead of a generic
  “job failed”.
- Non-ASCII paths: open files in Python as UTF-8. On Windows, libraries that
  open files through a narrow ANSI string (for example, NIfTI writing in
  SimpleITK) fail on non-ASCII paths — write results to an ASCII folder such
  as `%LOCALAPPDATA%`.
- Pin versions in `requirements.txt` if compatibility matters. Heavy packages
  (PyTorch, TensorFlow) take a long time to install.
- Put results in a subfolder of `output` named after the module `id`, so
  that modules do not overwrite each other's files, and return absolute
  paths.
- Do not store server addresses, personal paths or patient data in a module.
