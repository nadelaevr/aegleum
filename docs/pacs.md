# Модуль PACS (DIMSE)

Собственный сетевой слой DICOM без внешних библиотек: TCP + A-ASSOCIATE,
C-ECHO, C-FIND, C-MOVE, C-STORE, A-RELEASE. Поддерживаются Implicit VR LE и
Explicit VR LE, Study Root Query/Retrieve FIND/MOVE и основные Storage SOP
Classes (CT, MR, PET, Secondary Capture, Enhanced CT). Командные наборы
кодируются Implicit VR LE, наборы данных — по согласованному transfer syntax.

## Узлы

Файл `nodes.txt` (например, `packaging/pacs-nodes.txt`):

```
# AE|host|port
LOCAL|127.0.0.1|11112
REMOTE|192.0.2.10|4242
```

AE-заголовок — до 16 символов. Та же карта используется SCP, чтобы разрешить
`MoveDestination` при пересылке.

## Утилита

```
pacs-cli --nodes nodes.txt echo LOCAL
pacs-cli --nodes nodes.txt find REMOTE --id P1 --date 20261212
pacs-cli --nodes nodes.txt series REMOTE 1.2.3.9
pacs-cli --nodes nodes.txt send LOCAL D:\study\ct
pacs-cli --nodes nodes.txt forward REMOTE LOCAL 1.2.3.9
pacs-cli --nodes nodes.txt forward REMOTE LOCAL 1.2.3.9 --via-local
pacs-cli --nodes nodes.txt serve LOCAL 11112 C:\pacs\incoming
```

- `forward` — прямая пересылка: исходный PACS по C-MOVE сам открывает
  соединение к получателю (AE должен быть известен исходному PACS).
- `--via-local` — запасной путь для PACS, который не знает получателя:
  поднимается локальный Storage SCP, исследование забирается на него, затем
  каждый файл отправляется получателю по C-STORE.
- `serve` — вьюер как узел PACS: принимает C-ECHO/C-FIND/C-STORE, а на
  C-MOVE сам становится SCU и пересылает найденные файлы указанному AE.

## Проверка

`ctest -R dicom_net_test` поднимает два SCP на loopback и проверяет:
ассоциацию и C-ECHO, C-FIND по исследованиям и сериям с фильтрами, C-STORE,
прямую пересылку исследования между PACS, ошибку «неизвестный получатель»
(`0xA801`) и пересылку через локальный SCP с прогрессом.

## Ограничения первой версии

- Нет TLS, нет проверки вызывающего AE, нет role selection (SCP/SCU role
  negotiation) и C-GET.
- Сжатые transfer syntaxes в C-STORE не перекодируются: файл отправляется
  в том синтаксисе, который согласует получатель; при несовпадении — явная
  ошибка «transfer syntax mismatch».
- C-MOVE в SCP пересылает файлы по одному соединению на файл; для больших
  исследований стоит добавить переиспользование ассоциации.
