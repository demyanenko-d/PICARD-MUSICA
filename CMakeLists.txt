# Прошивка RP2350B. Корневой проект: на него завязан плагин Pico для
# VS Code.
#
# Хостовая сборка (движок, тесты, плеер) - отдельный CMake-проект в
# backend/ports/pc/: CMake держит один тулчейн на один проход configure, а
# ARM-кросскомпилятор Pico SDK и MSVC в одной конфигурации несовместимы.
#
# platform_rp2350 реализует интерфейсы backend/platform/: os.h поверх
# FreeRTOS-Kernel и memory.h. Плюс вывод I2S на PIO и DMA, драйвер
# PSRAM на QMI и шина Z80. Раскладка по ядрам: Core0 - FreeRTOS и
# синтезатор, Core1 - шина Z80 и загрузка трека без ОС.

cmake_minimum_required(VERSION 3.13)

set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# == DO NOT EDIT THE FOLLOWING LINES for the Raspberry Pi Pico VS Code Extension to work ==
if(WIN32)
    set(USERHOME $ENV{USERPROFILE})
else()
    set(USERHOME $ENV{HOME})
endif()
set(sdkVersion 2.3.0)
set(toolchainVersion 15_2_Rel1)
set(picotoolVersion 2.3.0)
set(picoVscode ${USERHOME}/.pico-sdk/cmake/pico-vscode.cmake)
if (EXISTS ${picoVscode})
    include(${picoVscode})
endif()
# ====================================================================================
set(PICO_BOARD weact_studio_rp2350b_core CACHE STRING "Board type")

# Pull in Raspberry Pi Pico SDK (must be before project)
include(pico_sdk_import.cmake)

# Имя проекта совпадает с таргетом: плагин Pico для VS Code строит путь к
# .elf из имени проекта.
project(soundsinth_firmware C CXX ASM)

# Пула будильников нет: он единственный путь, которым ожидание уходит в
# spin_lock_blocking с запретом прерываний, а на Core1 в это время идёт шина.
# sleep_ms тогда крутит busy_wait - его зовёт только старт Core0 на выдержку
# питания и частоты. Обработчик пула и его записи уходят из образа.
# Определение общее на сборку: pico_time попадает и в библиотеку платформы, и
# в саму прошивку, а два разных её перевода компоновщик не сводит.
add_compile_definitions(PICO_TIME_DEFAULT_ALARM_POOL_DISABLED=1)

# Плавающей точки в журнале нет, а _ftoa и _etoa (кадры 92 и 124 Б) лежат на
# худшем пути каждой задачи: configASSERT идёт через snprintf. Общее на
# сборку: pico_printf и в платформе, и в прошивке.
add_compile_definitions(PICO_PRINTF_SUPPORT_FLOAT=0 PICO_PRINTF_SUPPORT_EXPONENTIAL=0)

# Замер сборки кадра I2S: 1 - вместо музыки знакопеременный узор, одинаковый
# в обоих каналах. На выходе смотрят соотношение каналов: совпадают - кадр
# собран из одного отсчёта, противофаза - правое слово от следующего.
# Только для замера, в обычной сборке 0.
set(SOUNDSINTH_I2S_PHASE_TEST 0 CACHE STRING "Узор для замера фазы каналов I2S: 1 включён")
add_compile_definitions(SOUNDSINTH_RP2350_I2S_PHASE_TEST=${SOUNDSINTH_I2S_PHASE_TEST})


# Слой ОС для TinyUSB. Умолчание сборки SDK - OPT_OS_PICO, а там очередь
# событий хоста заперта critical_section_t, то есть
# save_and_disable_interrupts(): PRIMASK гасит все прерывания ядра, включая
# шинные. Они подняты выше порога BASEPRI планировщика намеренно, и PRIMASK
# этот замысел обходит. OPT_OS_NONE запирает очередь только запретом
# прерывания USB. Переменную читает hw/bsp/rp2040/family.cmake, поэтому
# ставится до pico_sdk_init().
set(TINYUSB_OPT_OS OPT_OS_NONE)

# Своя копия TinyUSB master, правленая (секция без PRIMASK, счётчики журнала):
# в 0.18.0 из SDK массовые обмены хоста идут 64 байта за кадр, здесь - через
# epx. Путь читает SDK, поэтому он ставится до pico_sdk_init().
set(PICO_TINYUSB_PATH ${CMAKE_CURRENT_LIST_DIR}/backend/lib/tinyusb)

# Initialise the Raspberry Pi Pico SDK
pico_sdk_init()

# FreeRTOS-Kernel V11.2.0, порт CM33 без TrustZone. Качается в build/_deps,
# а не в общий с ПК .deps/: FetchContent держит там сборку под генератор
# Visual Studio, здесь Ninja.
include(FetchContent)

add_library(freertos_config INTERFACE)
target_include_directories(freertos_config INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/backend/ports/rp2350/rtos)

# Файла кучи у ядра нет: всё размещено статически
# (configSUPPORT_DYNAMIC_ALLOCATION 0). unset, а не пропуск строки: значение
# могло остаться в кэше от прежней сборки, и heap_4.c тогда остановил бы
# сборку своим #error.
unset(FREERTOS_HEAP CACHE)
set(FREERTOS_PORT "GCC_ARM_CM33_NTZ_NONSECURE" CACHE STRING "" FORCE)

FetchContent_Declare(
    freertos_kernel
    GIT_REPOSITORY https://github.com/FreeRTOS/FreeRTOS-Kernel.git
    GIT_TAG V11.2.0
    GIT_SHALLOW TRUE
)
FetchContent_MakeAvailable(freertos_kernel)

# Функция и объект - каждый в своей секции: --gc-sections тогда снимает
# невызываемые функции и внестрочные копии встроенных методов, а не только
# целые объекты. Действует на всё, что заведено ниже.
add_compile_options(-ffunction-sections -fdata-sections)

# Ядру нужен таргет platform. fatfs - прошивке: банк с карты читается через
# FatFs тем же арбитром и кэшем секторов, что у DivMMC и Z-Controller.
add_subdirectory(backend/platform)
add_subdirectory(backend/lib/fatfs)
# Разборщик дескрипторов HID (LUFA): нужен слою устройств для клавиатуры,
# мыши и геймпадов. Кучи не трогает.
add_subdirectory(backend/lib/hidparser)
# FM-чипы Yamaha: плеер VGM и живой TurboSound FM.
add_subdirectory(backend/lib/ymfm)
# Декодер MP3: файлы .mp3 плеера.
add_subdirectory(backend/lib/minimp3)
add_subdirectory(backend/util)
add_subdirectory(backend/core)
add_subdirectory(backend/devices)
add_subdirectory(backend/net)
add_subdirectory(backend/player)
add_subdirectory(backend/machine)
add_subdirectory(backend/setup)

# Горячий путь синтезатора, читающий PSRAM, - в SRAM: код идёт из флеша, а
# Flash-XIP и PSRAM-QMI делят одну шину. Только для прошивки, ПК-сборка
# ключа не получает. Ключ - у platform: его берёт каждая библиотека backend.
target_compile_definitions(platform INTERFACE SOUNDSINTH_RP2350_HOT_PATH=1)
# Ради platform/mono_time.h: часы на плате встроены и читают регистр таймера.
target_link_libraries(soundsinth_devices PUBLIC pico_platform hardware_timer)
target_link_libraries(soundsinth_media PUBLIC pico_platform hardware_timer)
# pico/platform.h нужен ради __not_in_flash_func: движок сам по себе
# платформонезависим и про таргеты pico-sdk не знает.
# hardware_timer (time_us_32()) - platform/clock.h, замеры занятости ядра в
# движке и задаче рендера.
target_link_libraries(soundsinth_core_common PUBLIC pico_platform hardware_timer)

# platform_rp2350 - реализация HAL (platform/os.h, platform/memory.h) +
# PSRAM/I2S-драйверы + Z80-шина.
add_library(platform_rp2350 STATIC
    backend/platform/os_freertos.cpp
    backend/ports/rp2350/log_rings.cpp
    backend/ports/rp2350/hal/memory_pool.cpp
    backend/ports/rp2350/psram/psram_driver.cpp
    backend/ports/rp2350/audio/i2s_sink.cpp
    backend/ports/rp2350/hostlink/bus.cpp
    backend/ports/rp2350/hostlink/bus_setup.cpp
    backend/ports/rp2350/hostlink/divmmc.cpp
    backend/ports/rp2350/hostlink/fe_watch.cpp
    backend/ports/rp2350/hostlink/hostlink.cpp
    backend/ports/rp2350/hal/z80_ports.cpp
    backend/ports/rp2350/hal/host_link.cpp
    backend/ports/rp2350/hal/live_clock.cpp
    backend/ports/rp2350/hal/bus_worker.cpp
)
target_link_libraries(platform_rp2350
    PUBLIC platform soundsinth_core soundsinth_player soundsinth_host soundsinth_setup freertos_kernel freertos_config
    PRIVATE fatfs hardware_pio hardware_dma hardware_irq hardware_clocks hardware_xip_cache hardware_uart hardware_spi hardware_pwm pico_multicore pico_sync
)
# Реализации контрактов platform/ и devices/hal лежат здесь, а зовут их ядро
# и библиотека устройств: цикл между статическими библиотеками. Объявлен
# явно - компоновщик разбирает архивы слева направо по разу, и без этого
# определения не находятся.
foreach(t ${SOUNDSINTH_CORE_TARGETS})
    target_link_libraries(${t} PRIVATE platform_rp2350)
endforeach()
target_link_libraries(soundsinth_devices PRIVATE platform_rp2350)
target_link_libraries(soundsinth_media PRIVATE platform_rp2350)
target_link_libraries(soundsinth_player PRIVATE platform_rp2350)
target_link_libraries(soundsinth_machine PRIVATE platform_rp2350)
target_link_libraries(soundsinth_setup PRIVATE platform_rp2350)
target_link_libraries(soundsinth_net PRIVATE platform_rp2350)

# gpio_put/gpio_get через регистры SIO, без сопроцессора GPIO: один и тот же
# код на обоих ядрах. PUBLIC - для всей прошивки.
target_compile_definitions(platform_rp2350 PUBLIC PICO_USE_GPIO_COPROCESSOR=0)

# PICO_USE_SW_SPIN_LOCKS не переопределять: pico_sync собрана с умолчанием,
# а инлайновые critical_section_enter_blocking/exit с другим значением
# читают сохранённый адрес спинлока как регистр SIO - HardFault.

# Включения по имени файла из корня rp2350 и hostlink/, без пути до
# внутренностей.
target_include_directories(platform_rp2350 PRIVATE
    ${CMAKE_CURRENT_LIST_DIR}/backend/ports/rp2350
    ${CMAKE_CURRENT_LIST_DIR}/backend/ports/rp2350/hostlink
    ${CMAKE_CURRENT_LIST_DIR}/backend/ports/rp2350/hostlink/rom_images
)

# -Wformat из -Wall ловит спецификатор без аргумента в snprintf.
target_compile_options(platform_rp2350 PRIVATE -Wall -Wextra)
# Внешняя функция без объявления в заголовке - забытое закрытое имя. Только C++:
# исходники SDK, собираемые в эту цель, ему не следуют.
target_compile_options(platform_rp2350 PRIVATE $<$<COMPILE_LANGUAGE:CXX>:-Wmissing-declarations>)
# С -fexceptions каждый .cpp платы ссылается на __aeabi_unwind_cpp_pr0 и
# тянет раскрутчик libgcc, а его скрипт компоновки SDK кладёт в SRAM.
soundsinth_no_exceptions(platform_rp2350)
target_compile_options(soundsinth_util PRIVATE -Wall -Wextra)
foreach(t ${SOUNDSINTH_CORE_TARGETS})
    target_compile_options(${t} PRIVATE -Wall -Wextra)
endforeach()
target_compile_options(soundsinth_devices PRIVATE -Wall -Wextra)
target_compile_options(soundsinth_media PRIVATE -Wall -Wextra)
target_compile_options(soundsinth_bdi PRIVATE -Wall -Wextra)
target_compile_options(soundsinth_net PRIVATE -Wall -Wextra)
target_compile_options(soundsinth_player PRIVATE -Wall -Wextra)
# Плеер без предупреждений: -Werror.
target_compile_options(soundsinth_player PRIVATE -Werror)
target_compile_options(soundsinth_machine PRIVATE -Wall -Wextra -Werror)
target_compile_options(soundsinth_setup PRIVATE -Wall -Wextra -Werror)
# Загрузка трека идёт на Core1 со стеком 4 КБ, MSPLIM там нет: кадр больше
# 1400 байт - предупреждение сборки, а не порча стека на плате. Самые большие
# кадры загрузчиков - около 1.3 КБ (IT).
foreach(t ${SOUNDSINTH_CORE_TARGETS})
    target_compile_options(${t} PRIVATE -Wframe-larger-than=1400)
endforeach()
target_compile_options(soundsinth_util PRIVATE -Wframe-larger-than=1400)
# Порог 750 - чуть выше наибольшего кадра вне ядра (728 Б, config_boot на
# стеке Core0 до планировщика, 4 КБ): ловит рост. Опустится максимум -
# опустить порог.
target_compile_options(soundsinth_devices PRIVATE -Wframe-larger-than=750)
target_compile_options(soundsinth_media PRIVATE -Wframe-larger-than=750)
target_compile_options(soundsinth_bdi PRIVATE -Wframe-larger-than=750)
target_compile_options(soundsinth_net PRIVATE -Wframe-larger-than=750)
target_compile_options(soundsinth_player PRIVATE -Wframe-larger-than=750)
target_compile_options(soundsinth_machine PRIVATE -Wframe-larger-than=750)
target_compile_options(soundsinth_setup PRIVATE -Wframe-larger-than=750)
target_compile_options(platform_rp2350 PRIVATE -Wframe-larger-than=750)

# PIO-программы шины и I2S: заголовки .pio.h включает только platform_rp2350.
# Циклы порта (IORQ) и памяти (MREQ) взаимно исключены - отдельные программы
# ports.pio и memory.pio.
pico_generate_pio_header(platform_rp2350
    ${CMAKE_CURRENT_LIST_DIR}/backend/ports/rp2350/hostlink/ports.pio
)
pico_generate_pio_header(platform_rp2350
    ${CMAKE_CURRENT_LIST_DIR}/backend/ports/rp2350/hostlink/memory.pio
)
pico_generate_pio_header(platform_rp2350
    ${CMAKE_CURRENT_LIST_DIR}/backend/ports/rp2350/audio/i2s_pio.pio
)
pico_generate_pio_header(platform_rp2350
    ${CMAKE_CURRENT_LIST_DIR}/backend/ports/rp2350/hostlink/trap_join.pio
)
pico_generate_pio_header(platform_rp2350
    ${CMAKE_CURRENT_LIST_DIR}/backend/ports/rp2350/hostlink/trdos.pio
)
pico_generate_pio_header(platform_rp2350
    ${CMAKE_CURRENT_LIST_DIR}/backend/ports/rp2350/hostlink/reset_watch.pio
)
pico_generate_pio_header(platform_rp2350
    ${CMAKE_CURRENT_LIST_DIR}/backend/ports/rp2350/hostlink/pentagon.pio
)

add_executable(soundsinth_firmware
    backend/ports/rp2350/main.cpp
    # Реализация контракта devices/hal: в исполняемом файле, а не в статической
    # библиотеке порта - иначе объект не доживает до разбора библиотеки устройств.
    backend/ports/rp2350/hal/spi.cpp
    backend/ports/rp2350/hal/media.cpp
    backend/ports/rp2350/hal/audio_out.cpp
    backend/ports/rp2350/hal/flash_cache.cpp
    backend/ports/rp2350/hal/host_signals.cpp
    backend/ports/rp2350/hal/config_flash.cpp
    backend/ports/rp2350/hal/boot_mode.cpp
    backend/ports/rp2350/hal/board_info.cpp
    backend/ports/rp2350/hal/cxx_runtime.cpp
    backend/ports/rp2350/log.cpp
    backend/ports/rp2350/remote.cpp
    backend/ports/rp2350/wifi/esp_link.cpp
    backend/ports/rp2350/wifi/esp_tools.cpp
)
target_include_directories(soundsinth_firmware PRIVATE
    # Включения по имени файла из корня rp2350 и hostlink/, без пути до
    # внутренностей.
    ${CMAKE_CURRENT_LIST_DIR}/backend/ports/rp2350
    ${CMAKE_CURRENT_LIST_DIR}/backend/ports/rp2350/hostlink
    # Образы ПЗУ - в подкаталоге; путь добавлен, чтобы включение писалось по
    # имени файла.
    ${CMAKE_CURRENT_LIST_DIR}/backend/ports/rp2350/hostlink/rom_images
)

# Core1 без ОС: цикл шины, загрузка и разбор формата на одном стеке вместе с
# кадрами прерываний шины. 2 КБ по умолчанию переполняются на первой
# загрузке трека и портят соседнюю память (буфер debug_log). PICO_STACK_SIZE
# задаёт оба стека: Core0 до планировщика (SCRATCH_Y) и Core1 (SCRATCH_X);
# 0x1000 - предел: SCRATCH_X/Y по 4 КБ.
target_compile_definitions(soundsinth_firmware PRIVATE PICO_STACK_SIZE=0x1000)

# Задержка запуска кварца x64 (около 64 мс вместо 1). У платы WeAct множитель
# не задан, и с 1 кварц выставляет STABLE до того, как раскачался: PLL на
# нём теряет захват (залипший LOCK_N), и Core0 падает на выборке команд в
# runtime_init_clocks. Замер тёплыми перезапусками сторожем: с 1 - 17 отказов
# из 230 и 11 из 50 со сбросом самого кварца, с 64 - 0 из 60 и 0 из 40.
target_compile_definitions(soundsinth_firmware PRIVATE PICO_XOSC_STARTUP_DELAY_MULTIPLIER=64)

# printf только на Core0 до запуска Core1, дальше печать через debug_log:
# замок stdout не нужен, а его код pico_sync лёг бы в SRAM.
target_compile_definitions(soundsinth_firmware PRIVATE PICO_STDOUT_MUTEX=0)

# Кучи нет, malloc не слинкован: иначе секция .heap держит 2 КБ за .bss
# впустую.
target_compile_definitions(soundsinth_firmware PRIVATE PICO_HEAP_SIZE=0)
# malloc не слинкован - мьютекс вокруг него не нужен (8 Б .mutex_array).
target_compile_definitions(soundsinth_firmware PRIVATE PICO_USE_MALLOC_MUTEX=0)

pico_set_program_name(soundsinth_firmware "SoundSinth")
pico_set_program_version(soundsinth_firmware "${SOUNDSINTH_VERSION}")

# copy_to_ram выключен: образ со статикой в SRAM не помещается; горячие пути -
# __not_in_flash_func.

# Лог - физический UART (GPIO32/33), пины задаёт main.cpp: умолчания платы
# могут не совпадать. USB CDC выключен.
pico_enable_stdio_uart(soundsinth_firmware 1)
pico_enable_stdio_usb(soundsinth_firmware 0)

target_link_libraries(soundsinth_firmware
    pico_stdlib
    pico_multicore
    hardware_dma
    # hardware_pio - ради заголовка: hw_config.h держит номера блоков типом
    # PIO.
    hardware_pio
    hardware_spi   # hal/spi.cpp: реализация devices/hal/spi.h
    pico_rand      # usb/bt_host.cpp: коды и ключи сопряжения
    hardware_flash # hal/config_flash.cpp: два блока настроек
    # Архив zxart.ee: транспорт - wifi/esp_link.cpp.
    soundsinth_net
    platform_rp2350
    # USB-хост на встроенном контроллере. Каналов DMA не занимает: байты
    # между буфером и памятью USB возит сам контроллер.
    tinyusb_host
)

# Исходники хоста - в исполняемом файле, а не в platform_rp2350: TinyUSB
# раздаёт свои .c через INTERFACE-цель, и собираться они должны там же, где
# лежит tusb_config.h.
target_sources(soundsinth_firmware PRIVATE
    backend/ports/rp2350/usb/bt_host.cpp
    backend/ports/rp2350/usb/usb_hid.cpp
    backend/ports/rp2350/usb/usb_host.cpp
    backend/ports/rp2350/usb/usb_msc.cpp
    backend/ports/rp2350/usb/usb_pad.cpp
    backend/ports/rp2350/usb/xbox_host.cpp
)
target_include_directories(soundsinth_firmware PRIVATE backend/ports/rp2350/usb)

# Свои единицы цели прошивки - с теми же предупреждениями и сторожем кадра,
# что у библиотек. Через свойства файлов, а не цели: в цели ещё десятки
# единиц SDK и TinyUSB, сторож кадра на них не мерен.
set_source_files_properties(
    backend/ports/rp2350/main.cpp
    backend/ports/rp2350/log.cpp
    backend/ports/rp2350/remote.cpp
    backend/ports/rp2350/hal/spi.cpp
    backend/ports/rp2350/hal/media.cpp
    backend/ports/rp2350/hal/audio_out.cpp
    backend/ports/rp2350/hal/flash_cache.cpp
    backend/ports/rp2350/hal/host_signals.cpp
    backend/ports/rp2350/hal/config_flash.cpp
    backend/ports/rp2350/hal/boot_mode.cpp
    backend/ports/rp2350/hal/board_info.cpp
    backend/ports/rp2350/hal/cxx_runtime.cpp
    backend/ports/rp2350/usb/bt_host.cpp
    backend/ports/rp2350/usb/usb_hid.cpp
    backend/ports/rp2350/usb/usb_host.cpp
    backend/ports/rp2350/usb/usb_msc.cpp
    backend/ports/rp2350/usb/usb_pad.cpp
    backend/ports/rp2350/usb/xbox_host.cpp
    backend/ports/rp2350/wifi/esp_link.cpp
    backend/ports/rp2350/wifi/esp_tools.cpp
    PROPERTIES COMPILE_OPTIONS "-Wall;-Wextra;-Wframe-larger-than=750")
# Холодные единицы порта - по размеру: задача Wi-Fi, загрузка, запись
# настроек, перезапуск в загрузчик. Кода в SRAM у них нет. APPEND - чтобы не
# затереть список выше.
set_property(SOURCE backend/ports/rp2350/wifi/esp_link.cpp backend/ports/rp2350/wifi/esp_tools.cpp backend/ports/rp2350/main.cpp
                    backend/ports/rp2350/hal/boot_mode.cpp backend/ports/rp2350/hal/config_flash.cpp APPEND PROPERTY COMPILE_OPTIONS "$<$<CXX_COMPILER_ID:GNU>:-Os>")

# Имена векторов pico-sdk (isr_*) - на обработчики порта FreeRTOS (CMSIS-имена).
target_link_options(soundsinth_firmware PRIVATE
    -Wl,--defsym=isr_svcall=SVC_Handler
    -Wl,--defsym=isr_pendsv=PendSV_Handler
    -Wl,--defsym=isr_systick=SysTick_Handler
)

# Куча newlib в образе не нужна: любой вызов _sbrk (malloc, new) падает на
# компоновке неразрешённым __wrap__sbrk, а не раздаёт SRAM за .bss на плате.
target_link_options(soundsinth_firmware PRIVATE -Wl,--wrap=_sbrk)

# Верх SRAM - память шины по постоянным адресам: таблицы, ПЗУ и ОЗУ DivMMC,
# в банках 8-15 ОЗУ DivMMC - код BDI.
pico_add_linker_script_override_path(soundsinth_firmware ${CMAKE_CURRENT_LIST_DIR}/backend/ports/rp2350/ld
    FILES memory_ram.incl section_extra_post_data.incl section_extra_post_text.incl default_text_excludes.incl default_rodata_excludes.incl)

pico_add_extra_outputs(soundsinth_firmware)
