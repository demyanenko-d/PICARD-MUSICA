# Носители: карта (драйвер SPI-протокола), флешка через контракт порта,
# арбитр носителя, тома FatFs, разбор разделов и FAT.
# Эмуляции машины не знает: годится и устройству без шины.
add_library(soundsinth_media STATIC
    sd/card_protocol.cpp
    storage/storage.cpp
    storage/diskio.cpp
    storage/partition.cpp
    storage/volumes.cpp
    storage/fat_check.cpp
)
target_include_directories(soundsinth_media PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/..)
target_link_libraries(soundsinth_media PUBLIC platform soundsinth_util)
# FatFs - ради переходника diskio: файловую систему на носителе читает он.
target_link_libraries(soundsinth_media PRIVATE fatfs)
# Цикл объявлен явно: ff.c зовёт disk_* из diskio.cpp, а статические
# библиотеки компоновщик просматривает по одному разу слева направо -
# без этого переходник в сборку не попадает вовсе.
target_link_libraries(fatfs PRIVATE soundsinth_media)
target_compile_features(soundsinth_media PUBLIC cxx_std_17)
soundsinth_no_exceptions(soundsinth_media)

# Эмуляторы устройств ZX поверх носителей: карта для машины (SPI),
# Z-Controller, DivMMC, Beta Disk, General Sound, USB HID на портах.
# Платформонезависимо, как и ядро синтезатора: зависит от platform, util,
# носителей и своего контракта devices/hal, который реализует порт.
add_library(soundsinth_devices STATIC
    sd/spi_emu.cpp
    zcontroller/zcontroller.cpp
    divmmc_card/divmmc_card.cpp
    bdi/bdi.cpp
    gs/gs_device.cpp
    gs/gs_blob.cpp
    gs/gs_fx.cpp
    gs/gs_firmware.cpp
    hid/keyboard.cpp
    hid/mouse.cpp
    hid/joystick.cpp
    hid/usb_map.cpp
    hid/pad_profile.cpp
    hid/report_map.cpp
    hid/pad_layouts.cpp
    hid/pad_file.cpp
    hid/logitech_fn.cpp
    hid/fkey_map.cpp
    hid/host_keys.cpp
)

# Корень включений - родительский каталог: пути вида
# "devices/sd/card_protocol.h" разрешаются от backend/.
target_include_directories(soundsinth_devices PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/..)
target_link_libraries(soundsinth_devices PUBLIC platform soundsinth_util soundsinth_media)
# FatFs - тома образов BDI.
target_link_libraries(soundsinth_devices PRIVATE fatfs)
# Разборщик дескрипторов HID: им слой hid узнаёт, где у устройства оси,
# шляпка и кнопки. PUBLIC - заголовок разборщика включают тесты разбора.
target_link_libraries(soundsinth_devices PUBLIC hidparser)
target_compile_features(soundsinth_devices PUBLIC cxx_std_17)

soundsinth_no_exceptions(soundsinth_devices)

# Код Beta Disk: компоновщик переносит библиотеку целиком в банки 8-15 ОЗУ
# DivMMC. Зависимость с soundsinth_devices взаимная.
add_library(soundsinth_bdi STATIC
    bdi/vg93.cpp
    bdi/disk.cpp
)
target_link_libraries(soundsinth_bdi PUBLIC soundsinth_devices)
target_link_libraries(soundsinth_devices PUBLIC soundsinth_bdi)
soundsinth_no_exceptions(soundsinth_bdi)

# Диск: сборка дорожек и образ на носителе - вне горячего пути.
set_source_files_properties(bdi/disk.cpp PROPERTIES COMPILE_OPTIONS "$<$<CXX_COMPILER_ID:GNU>:-Os>")

# HID и тома: разбор описаний и профилей, раскладки, монтирование и проверка
# FAT - вне горячего пути. keyboard.cpp - нет: страницу клавиатуры читает
# автомат шины во время перезаписи; diskio.cpp - путь секторов.
set_source_files_properties(hid/pad_profile.cpp hid/usb_map.cpp hid/report_map.cpp hid/pad_layouts.cpp hid/pad_file.cpp hid/joystick.cpp hid/mouse.cpp
                            hid/logitech_fn.cpp hid/fkey_map.cpp hid/host_keys.cpp storage/fat_check.cpp storage/partition.cpp storage/volumes.cpp PROPERTIES COMPILE_OPTIONS "$<$<CXX_COMPILER_ID:GNU>:-Os>")
