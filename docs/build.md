# Сборка

Сборок три, независимых: прошивка, хостовая (ПК) и сторона Z80; мост ESP32-C3
собирается отдельно. Готовые команды находятся в `scripts/`, там же их
перечень.

## Раскладка репозитория

```
backend/
  platform/      контракты платформы: задачи, журнал, часы, память, USB-хост
  util/          CRC, распаковка, CP866
  core/          синтезатор: голоса и микшер, секвенсер, трекеры, MIDI,
                 ядра чипов, VGM, chiptune, процессоры Z80/6502/68000, MP3
  devices/       устройства ZX: SD, DivMMC, Z-Controller, Beta Disk, GS, USB HID
  net/           Bluetooth (клавиатуры, мыши, геймпады), архив ZX-Art,
                 виртуальный том FAT32, протокол моста ESP32
  player/        плеер платы: трек, звуковая цепочка, банки, живой MIDI, настройки
  machine/       машина на шине: протокол, сеанс, живые устройства, меню образов
  setup/         Setup Utility
  ports/
    rp2350/        прошивка: шина Z80 на PIO и DMA, I2S, PSRAM, FreeRTOS, USB, Wi-Fi
    pc/            хостовая сборка: плеер, тесты, инструменты банков
  lib/           сторонние: FatFs, TinyUSB (master после 0.21.0), ymfm, minimp3,
                 разборщик HID из LUFA
frontend/        сторона Z80
  common/          клиент шины
  plugin/          плагин Wild Commander
  trdos/           Ugly Player
  config_rom/      ПЗУ Setup Utility, 8 КБ
  nav_rom/         ПЗУ меню образов дисков, 8 КБ
  z80_fw/          библиотека: SD, FAT, экран, клавиатура, прерывания
esp32bridge/     прошивка моста ESP32-C3: Wi-Fi и BLE по USB. В работе,
                 плата мост пока не использует
scripts/         сборка, конвертация банков, запись на плату
SF2/             лицензии SoundFont
release/         готовые прошивки, программы и банки
SD/              содержимое SD-карты: Wild Commander с плагином, test_music/
docs/            документация
```

`core`, `devices`, `net`, `player`, `machine` и `setup` от платформы не
зависят и собираются и для платы, и для ПК; аппаратура доступна только через
`platform/` и `*/hal/`. Сборка для ПК идёт без pico-sdk, поэтому лишнее
обращение к нему сразу приведёт к ошибке.

## Зависимости

| Что | Для чего | Проверено на |
|---|---|---|
| Pico SDK 2.3.0 | прошивка RP2350B | ARM GCC 15_2_Rel1 |
| CMake не ниже 3.13, Ninja | прошивка | CMake 3.31.5 |
| CMake 4.x | хостовая сборка (генератор Visual Studio 2026 есть только в нём) | CMake 4.3.4 |
| MSVC | хостовая сборка | Visual Studio 2026 |
| SDCC не ниже 4.5.0 | сторона Z80 | 4.5.0 #15242 |
| Node.js | упаковщики и скрипты | 22.x |
| picotool | образ банка, запись через BOOTSEL | 2.3.0 |
| OpenOCD | запись по SWD, щуп CMSIS-DAP | 0.12.0+dev |
| ESP-IDF | только мост ESP32-C3 | 6.1.1 |

picotool, OpenOCD и CMake 4.3.4 скрипты ищут там, куда их ставит
расширение Raspberry Pi Pico для VS Code: `%USERPROFILE%\.pico-sdk\picotool`,
`%USERPROFILE%\.pico-sdk\openocd`, `%USERPROFILE%\.pico-sdk\cmake\v4.3.4\bin`.

Библиотеки из `backend/lib/` уже в репозитории. FreeRTOS-Kernel, SDL2 и
libxmp CMake скачает сам при первой конфигурации: хостовая сборка кладёт
их в `.deps32/` в корне (переживает удаление `build/`), прошивка -
FreeRTOS-Kernel в `build/rp2350/_deps/` (после удаления `build/` снова
нужна сеть).

## Полная сборка

Порядок с нуля:

1. хостовая сборка с тестами ([Сборка по частям](#сборка-по-частям)) - из
   неё нужны `sf2bake.exe` и `config_example.exe`;
2. один раз - конвертация банков
   ([ниже](#перед-первой-сборкой-исходники-банков));
3. `scripts\build.bat`.

`build.bat` собирает прошивку и обе программы Z80 и раскладывает результат:

```
release/
  README.txt PLAYER.txt SETTINGS.txt  описание для пользователя
  ugly.$c  ugly.sna  UMPLAYER.WMF   программы для Спектрума
  example/   три set_config_*.txt        примеры настроек под три машины
  picard/    soundsinth.uf2, bank.uf2    прошивка платы и банк
  banks/     три .ssb и лицензии к ним   банки инструментов
SD/WC/UMPLAYER.WMF                       тот же плагин на карте
build/sd.img                             образ SD-карты из SD/
```

Банки `.ssb` сборка не создаёт: она только делает `bank.uf2` из
GeneralUser и добавляет лицензии. Примеры настроек пишет
`config_example.exe` - без хостовой сборки `build.bat` на этом шаге
остановится.

### Перед первой сборкой: исходники банков

Скачайте `.sf2` в `SF2/` с точными именами `GeneralUser-GS.sf2`,
`SGM-V2.01.sf2` и `Timbres of Heaven (XGM) 4.00(G).sf2` и один раз
запустите `node scripts/tools/bake_banks.js`. Откуда брать - в
[docs/banks.md](banks.md).

Без этого сборка пройдёт, но без банков, и `.mid` играть не будет. Сборка
предупредит строкой `no banks\GeneralUser-GS.ssb`.

## Сборка по частям

**Прошивка** - корневой проект, ARM-кросскомпилятор:

```
cmake -S . -B build/rp2350 -G Ninja
cmake --build build/rp2350 -j 8
```

Результат - `build/rp2350/soundsinth_firmware.uf2` и `.elf`.

**Хостовая сборка** - отдельный проект: тот же движок под ПК, плеер
`pc_player`, тесты и инструменты `sf2bake` и `config_example` (последние
только с `-DSOUNDSINTH_BUILD_TESTS=ON`):

```
cmake -S backend/ports/pc -B build/pc -A Win32 -DSOUNDSINTH_BUILD_TESTS=ON
cmake --build build/pc --config Release -j 8
build/pc/tests/Release/soundsinth_tests.exe
```

`-A Win32` обязателен: в 32-битной сборке указатель 4 байта, как на плате,
и память считается одинаково. 64-битной сборки нет. С прошивкой в одну
конфигурацию CMake её не объединить: ARM-компилятор и MSVC в одном
проходе несовместимы.

**Сторона Z80** - SDCC и командные файлы, без CMake:

```
scripts\build_plugin.bat      ->  release\UMPLAYER.WMF и SD\WC\UMPLAYER.WMF
scripts\build_trdos.bat       ->  release\ugly.$c, release\ugly.sna
scripts\build_config_rom.bat  ->  ПЗУ Setup Utility
scripts\build_nav_rom.bat     ->  ПЗУ меню образов дисков
scripts\build_z80fw.bat       ->  тесты библиотеки для эмулятора
```

`build_plugin.bat` пишет копию плагина в `SD\WC\` - каталог должен
существовать.

**Мост ESP32-C3** - нужен только для самого моста:

```
scripts\build_esp32.bat                  ->  build\esp32bridge
scripts\build_esp32.bat -p COM5 flash    собрать и записать
```

**Внимание:** ПЗУ Setup Utility и меню образов дисков входят в прошивку
заголовками `rom_image_config.h` и `rom_image_nav.h` в
`backend/ports/rp2350/hostlink/rom_images/`. Они хранятся в репозитории, и
`build.bat` их не пересобирает. После правки `frontend/config_rom/` или
`frontend/nav_rom/` сначала запустите нужный скрипт, потом собирайте
прошивку - иначе в ней останется прежний образ.

## Запись на плату

```
scripts\flash.cmd                собрать и записать прошивку по SWD
scripts\flash.cmd bootsel        то же через кнопку BOOTSEL
scripts\flash_bank.cmd           записать банк отдельной областью
scripts\flash_bank.cmd <файл>    записать другой банк .ssb
```

`flash.cmd` собирает прошивку в `build/rp2350`, затем пишет `.elf` по SWD
через OpenOCD или, с `bootsel`, `.uf2` через picotool (плата в режиме
BOOTSEL).

`flash_bank.cmd` пишет банк по SWD, по умолчанию
`release\banks\GeneralUser-GS.ssb`, это занимает минуты. Банк лежит во
флеш-памяти выше 2 МБ, запись прошивки его не затрагивает - после каждой
сборки перезаписывать не нужно.

## Проверка

Тесты запускайте из корня репозитория: они читают модули из
`SD/test_music/` и образ карты `build/sd.img` (`scripts\build_sd.bat`).

```
build/pc/tests/Release/soundsinth_tests.exe
```

После правок движка сравните рендер побайтно с рендером до правки
(`pc_player` так же рендерит `.mid`, `.vgm` и `.vgz`):

```
build/pc/app/Release/pc_player.exe --play-file SD/test_music/it/trch-mus__v32.it --render-wav out.wav
```

Сравнивать `.bin`/`.elf` для этого нельзя: порядок объектных модулей при
компоновке меняется и без смысловых правок.

Линтер clang-tidy по коду платы - `node scripts/tools/lint.js`, нужна
собранная прошивка в `build/rp2350` ([scripts/README.md](../scripts/README.md)).
