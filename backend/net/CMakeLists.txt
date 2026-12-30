# Архив zxart.ee каталогами на виртуальном томе FAT32 и протокол моста
# ESP32-C3 и хост Bluetooth. Платформонезависимо; транспорт реализует порт. Разметку FAT берёт
# из devices.
add_library(soundsinth_net STATIC
    bridge/frame.cpp
    bridge/mux.cpp
    bt/hci.cpp
    bt/crypto.cpp
    bt/host.cpp
    bt/classic.cpp
    bt/le.cpp
    vdisk/vdisk.cpp
    vdisk/fat_names.cpp
    zxart/json_stream.cpp
    zxart/zxart.cpp
)

target_include_directories(soundsinth_net PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/..)
target_link_libraries(soundsinth_net PUBLIC platform soundsinth_util soundsinth_devices)
target_compile_features(soundsinth_net PUBLIC cxx_std_17)

soundsinth_no_exceptions(soundsinth_net)
