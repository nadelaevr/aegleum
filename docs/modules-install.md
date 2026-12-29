# Installing Aegleum modules

**English** · [Русский](modules-install.ru.md)

See also the [module package format](module-package.md) and [writing modules](MODULES.md).

Goal: install any external module that has a `module.txt`, without manually editing Python paths or source code.

## Requirements

- `aegleum` is a **single file**.
- The **base build (default)** ships without modules: the Modules panel is
  empty until the user installs a module. A module can be installed from a
  folder, a ZIP or a public GitHub repository if it contains `module.txt`.
  A module is recognized **only** by `module.txt`; it is never guessed from
  script names.
- A **build with embedded manifests** (`--with-modules` in
  `scripts/build-native-linux.sh` / `scripts/build-native-windows.sh`, or
  `-DAEGLEUM_BUNDLE_MODULES=ON` in CMake) uses a local kits directory if one
  is passed to `scripts/embed_module_kits.py --kits-dir`. The public
  repository has no such directory, so the embedded list is empty.
- The script named first in `args` (usually `host_adapter.py`) must be in
  the module folder. Exception: if `args` starts with a flag, for example
  `-m my_package`, no separate adapter file is needed.
- Installing from GitHub requires `curl` (included in Windows 10 and later,
  and usually present on Linux); `git` is not required.
- Python modules need a system Python 3 (on Linux, with `venv` support).
  The module environment (`.venv`, `venv`, `env`) is looked up next to the
  code and via the path in `origin.txt`. If there is none, the installer
  creates `.venv` and installs dependencies from `requirements.txt`
  (including nested `-r` includes), `pyproject.toml` / `setup.py` and the
  manifest's `requires` line.

The public module offered by default is **MR Spectroscopy**
(`nadelaevr/mrs-analysis`). It is installed from GitHub and is not bundled
into the program.

## Modules folder

Each module gets a subfolder `<modules folder>/<id>/`, where `id` comes from
`module.txt`.

The modules folder is chosen in this order:

1. the `PET_VIEWER_MODULES_DIR` environment variable;
2. the folder chosen by the user and saved in the settings:
   `%LOCALAPPDATA%\pet-viewer\modules-dir.txt` on Windows,
   `$XDG_CONFIG_HOME/pet-viewer/modules-dir.txt` (usually
   `~/.config/pet-viewer/modules-dir.txt`) on Linux;
3. a legacy `modules-dir.txt` next to the program (migrated to the settings);
4. by default, `modules` next to the program. On Linux, if the program
   folder is not writable (for example, the program is installed in
   `/usr/bin`), `~/.local/share/pet-viewer/modules` is used.

The folder can be changed with the folder button in the header of the
Modules panel or with `aegleum --set-modules-dir <folder>` (an empty string
restores the default). If you pick a parent folder that contains a `modules`
folder with modules, the nested `modules` folder is used.

## Installing from the UI

1. Open the viewer → **Modules** panel (key `I`) → **“Install module…”**.
2. Choose a source:
   - **GitHub** — `owner/repo`, a repository link
     (`https://github.com/owner/repo`, optionally with a branch page
     `/tree/<branch>`), or a direct ZIP link (`https://…/….zip`).
     `nadelaevr/mrs-analysis` is filled in by default;
   - **Folder** — a module folder with `module.txt` (for example
     `D:\modules\my-module`) or the `module.txt` file itself;
   - **ZIP** — a repository or package archive.

   The folder and ZIP icons in the header of the Modules panel open local
   installation from a folder or archive directly.
3. For GitHub, Aegleum downloads the archive with `curl`: first
   `archive/HEAD.zip` (default branch), then
   `archive/refs/heads/main.zip` and `archive/refs/heads/master.zip` (for a
   `/tree/<branch>` link, the archive of that branch). The archive is then
   installed exactly like a local ZIP.
4. What appears in `<modules folder>/<id>/`:
   - **from ZIP or GitHub:** the archive contents (without a single wrapper
     folder) are moved into a `src/` subfolder, and the module runs from
     there (`workdir` = `…/<id>/src`). Next to it are `module.txt`,
     `origin.txt` (path to `src`) and a short `README.txt`;
   - **from a folder:** the source folder is **not copied**. `<id>/`
     receives `module.txt`, `origin.txt` (path to the source folder) and
     `README.txt`, and `workdir` points to the source folder, so do not move
     or delete it while the module is installed. `.venv` is created in the
     source folder.

   In the installed `module.txt`, the installer replaces `command` with the
   path to the module environment's Python and writes `source` and
   `workdir`.
5. Select the installed module in the list on the left, check the input
   series (roles from `inputs` are assigned automatically from the series
   list when the role is recognized) and the parameters. The wheel over a
   field changes its value; a click moves to the next option or toggles it.
   Click **Run**.

Reinstalling the same `id` updates the module: `module.txt` is overwritten,
and for ZIP/GitHub installs the previous `src/` is replaced.

A module can be removed with the uninstall button in the header of the
Modules panel: the `<modules folder>/<id>/` folder is deleted. The source
folder the module was installed from is left untouched.

While MR Spectroscopy is not installed, the Modules panel shows an
**MR Spectroscopy · GitHub** button that installs `nadelaevr/mrs-analysis`
in one click.

## Python and dependencies

- An existing environment is looked up in the code folder: `.venv`, `venv`,
  `env` (`Scripts\python.exe` on Windows, `bin/python` or `bin/python3` on
  Linux), then via the path in `origin.txt`. No other files or extensions
  are used to find Python.
- If there is no environment, the system Python is chosen among the
  installed versions 3.8–3.14, respecting `python = …` from the manifest or
  `requires-python` from `pyproject.toml`; versions that more often have
  prebuilt wheels are preferred (3.12, 3.11, 3.13, …). On Windows the `py`
  launcher, `python` on `PATH`, and the usual install folders of Python,
  Miniconda and Anaconda are checked (the Microsoft Store stub is skipped);
  on Linux, `python3.x` on `PATH`, in `~/.local/bin`, `/usr/local/bin` and
  `/usr/bin`.
- `.venv` is created with `python -m venv`. Then `pip` is upgraded and
  installs `requirements.txt` (`pip install -r`), or otherwise the package
  from `pyproject.toml` / `setup.py` (`pip install -e .`); any remaining
  packages from `requires` are installed separately. If everything is
  already installed, `pip` is not called.
- If the environment was created with a too new Python (3.14+) or does not
  match `python = …`, and some packages are missing, `.venv` is recreated
  with a more compatible version.
- If `requires` / `gpu_requires` contains `cupy` and an NVIDIA GPU is
  present, `cupy-cuda12x` or `cupy-cuda11x` is installed as well; the result
  is written to `cupy-install.log`.
- `pip` errors do not cancel the installation: the module is installed, and
  the message lists the packages that could not be installed.
- If no system Python 3 is found, the module is still installed, but Aegleum
  reports that Python 3 must be installed and the module installation
  repeated.

## From the command line

    aegleum --install-module "D:\path\to\module"
    aegleum --install-module "D:\path\to\module.zip"
    aegleum --install-module "D:\path\to\module\module.txt"
    aegleum --set-modules-dir "D:\aegleum-modules"
    aegleum --list-modules

`--install-module` accepts a folder, a ZIP or `module.txt`; it does not
accept a GitHub link — GitHub installation is available only from the UI.
The result is printed to `stdout` and written to a file next to the program
(`install-module.txt`, `list-modules.txt`, `set-modules-dir.txt`). Exit
code: `0` on success, `2` on error.

## Module parameters

Parameters are described by the module itself in `module.txt` with
`param = ...` lines. The viewer shows them in the panel and passes them in
`--request`. Example:

    param = threshold|Threshold|number|0.5|0|1|0.05
    param = method|Method|choice|default|default,alt
    param = report|HTML report|bool|1

## When something is missing

The panel reports the reason (“no Python (.venv)…”, “module code not
found…”, “module.txt not found in the given source”). If the module code is
in place but `.venv` is missing, Aegleum tries to create the environment and
install dependencies automatically at launch. A run never silently replaces
the result with a stub.

The public repository contains no kits. To embed local kits for a personal
build:

    python3 scripts/embed_module_kits.py --kits-dir /path/to/private-kits
