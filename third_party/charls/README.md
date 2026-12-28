# CharLS (vendored)

[CharLS](https://github.com/team-charls/charls) — JPEG-LS codec, BSD-3-Clause.
Взят как есть из тега v2.4.x, без изменений в коде. Используется только для
JPEG-LS (DICOM transfer syntax 1.2.840.10008.1.2.4.80/.81), см. LICENSE.md.

Почему вендорим, а не тянем через CMake FetchContent: сборка под Windows
делается кросс-компилятором Zig без сети, а CI собирает MSVC без интернета.
