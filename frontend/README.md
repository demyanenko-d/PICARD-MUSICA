# frontend - сторона ZX Spectrum

Код, выполняющийся на Z80: выбор файла, отдача его байтов по шине на
плату, экран.

## Каталоги

| Каталог | Что это |
|---|---|
| `common/` | клиент шины, общий для обоих приложений |
| `config_rom/` | ПЗУ Setup Utility платы: выводит экран, который рисует плата, и шлёт ей клавиши |
| `nav_rom/` | ПЗУ меню образов дисков (NMI при `DISKSYS=TRDOS`) |
| `plugin/` | плагин WildCommander |
| `trdos/` | Ugly Player, свой навигатор и работа с SD через `z80_fw` |
| `z80_fw/` | библиотека на ассемблере: SD, FAT, каталоги, экран, клавиатура, прерывания |

## Сборка

Скрипты лежат в `scripts/`, исходники - здесь.

| Скрипт | Результат |
|---|---|
| `scripts\build_plugin.bat` | `release\UMPLAYER.WMF` |
| `scripts\build_trdos.bat` | `release\ugly.$c`, `release\ugly.sna` |
| `scripts\build_z80fw.bat` | `z80_fw\obj\*.bin` - тесты для эмулятора |
| `scripts\build_config_rom.bat` | образ ПЗУ Setup Utility заголовком в прошивке |
| `scripts\build_nav_rom.bat` | образ ПЗУ меню образов дисков заголовком в прошивке |

`scripts\build.bat` вызывает плагин и Ugly Player вместе с прошивкой. Образы
ПЗУ собираются отдельно, до сборки прошивки.
Промежуточные файлы - в `obj\` рядом с исходниками.

## Зависимости

- SDCC не ниже 4.5.0 - `sdcc`, `sdasz80`, `sdar`, `makebin`.
- Node.js - упаковщики из `scripts/tools/`: `ihx2wmf.js`, `cutbin.js`,
  `mkhobeta.js`, `mksna.js`, `mkromimage.js`, `mkfontlow.js`.

