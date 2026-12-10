# hostlink - связь платы с хостом ZX Spectrum

Модуль отвечает хосту по шине Z80, принимает от него файл частями и
отдаёт телеметрию. Ядро связи (bus, hostlink) PSRAM не трогает:
потребитель получает байты и решает сам; записи в порты AY, SAA и ЦАП
bus_wr_isr отводит в machine/live. Эмуляция GS живёт в machine/gs и зовёт
загрузчик трека, divmmc - эмулятор SD.

## Файлы

```
hostlink/
  hostlink.*        фасад: колбэки, запуск, обслуживание, печать здоровья связи
  bus.*             логика шины Z80: пины, приём и выдача байта, эмуляция ПЗУ
  bus_setup.*       монтаж: раздача автоматов PIO, загрузка программ, DMA, IRQ
  ports.pio         автоматы цикла ввода-вывода (IORQ) и rom_serve
  memory.pio        автоматы цикла памяти (MREQ) и трапы
  trap_join.pio     склейщики трапов DivMMC
  reset_watch.pio   слежение за сбросом машины по тишине на M1
  trdos.pio         триггер TR-DOS (DOS_N) и навигатор образов
  pentagon.pio      своё ПЗУ Пентагона, вход в DOS и вывод DOS_N
  divmmc.*          DivMMC: своё ПЗУ и ОЗУ в окне 0x0000-0x3FFF

  rom_images/
    rom_image_divmmc.h  прошивка DivMMC, сгенерированный массив
    rom_image_config.h  ПЗУ конфигуратора, сгенерированный массив
    rom_image_nav.h     ПЗУ навигатора, сгенерированный массив
```

Пути включений прописаны в CMakeLists, подкаталог в `#include` писать не
нужно.

## Использование

```cpp
#include "hostlink.h"

machine::protocol::HostProtocol g_protocol;

void on_session(void* user, uint32_t sector, uint32_t length, uint8_t flags, uint8_t load_order) { /* ... */ }
void on_reset(void* user) { /* ... */ }

// На том ядре, которое дальше будет обслуживать шину:
rp2350::hostlink::Callbacks cb{&my_state, &on_session, &on_reset};
rp2350::hostlink::init(g_protocol, cb);
rp2350::hostlink::release_host_reset(); // когда шина поднята

for (;;) {
    rp2350::hostlink::service();          // разобрать команду хоста, напечатать здоровье связи
    // ... своя работа ...
}
```

Ожидая данные, крутить `service_and_wait`, чтобы связь не замерла; окно - в буфере
приёма протокола до следующего запроса:

```cpp
g_protocol.request_file_chunk(offset, 4096);
uint16_t len = 0;
while (!g_protocol.take_received(len)) rp2350::hostlink::service_and_wait();   // service() + wfi
const uint8_t* window = g_protocol.data_buffer();          // len байт, 0 - запрос сдан
```

Телеметрия и сессия - сеттерами самого `HostProtocol` (`set_position`,
`set_psram_stats`, `set_engine_load`, `mark_session_ready`, `end_session`);
`rp2350::hostlink::set_file_info` - общая точка для загрузки и эмуляции GS.

## Перенос в другой проект

Скопировать этот каталог (divmmc нужен bus.cpp и тянет эмулятор SD из
`backend/devices/sd`, `util/crc32` и `platform/config_flash`) плюс:

- `backend/ports/rp2350/hw_config.h` - карта ресурсов PIO, DMA, IRQ
- `backend/machine/protocol/host_protocol.{h,cpp}` и `host_frame.h`
- `backend/machine/live` (ay_port, live_tap, dac_live, saa_live) и
  `backend/machine/nav/nav_page.h` - их зовёт bus.cpp
- `backend/devices/bdi` и `backend/machine/core1_diag.h` - их зовёт
  hostlink.cpp
- `backend/ports/rp2350/firmware_config.h` - порты протокола и ключи `SOUNDSINTH_*`
- `backend/platform/log.h` - или свою функцию `debug_log(const char*)`

Зависимости: pico-sdk (`hardware_pio`, `hardware_dma`, `hardware_irq`,
`hardware_clocks`, `pico_time`) и `debug_log()`.

Заголовки PIO-программ генерирует CMake:

```cmake
pico_generate_pio_header(my_target ${CMAKE_CURRENT_LIST_DIR}/hostlink/ports.pio)
pico_generate_pio_header(my_target ${CMAKE_CURRENT_LIST_DIR}/hostlink/memory.pio)
pico_generate_pio_header(my_target ${CMAKE_CURRENT_LIST_DIR}/hostlink/trap_join.pio)
pico_generate_pio_header(my_target ${CMAKE_CURRENT_LIST_DIR}/hostlink/reset_watch.pio)
pico_generate_pio_header(my_target ${CMAKE_CURRENT_LIST_DIR}/hostlink/trdos.pio)
pico_generate_pio_header(my_target ${CMAKE_CURRENT_LIST_DIR}/hostlink/pentagon.pio)
```

## Ограничения

**Всё живёт на одном ядре** - и обработчик прерывания, и протокол, и
фасад. Протокол не потокобезопасен, второе ядро к нему не обращается.
Исключение - `log_task` на Core0: только счётчики и печать.
`init()` вызывается с того ядра, которое будет обслуживать шину:
`irq_set_exclusive_handler` регистрирует обработчик на вызывающем ядре.

**У Z80 нет аппаратного /WAIT**, на цикл `IN` нужно ответить за ~825 нс.
Ответ выдаёт PIO из заранее подготовленного слова, обработчик прерывания
только готовит слово для следующего чтения. Маскировать прерывания на
этом пути нельзя: `mutex_t` и `critical_section_t` из pico-sdk гасят их на
всё время удержания, и несколько десятков тактов - это пропущенный цикл.

**Функции на пути шины обязаны быть в SRAM** (`__not_in_flash_func`).
Флеш и PSRAM делят один QMI, промах XIP-кэша ждёт освобождения
контроллера - до 6760 нс в обработчике против обычных 300.

**Подстановка DivMMC меняется со следующего цикла памяти.** Трап (цепочка
DMA, без ядра) меняет вариант посреди выборки команды по своему адресу.
Смена варианта таблицы и блокировки ПЗУ машины (ROM_BLK) в том же цикле
гасит ПЗУ, пока Z80 читает из неё код (вход по 0x0038 и другим точкам),
или включает её навстречу нашему байту (выход по 1FF8-1FFF). Поэтому
`apply_mapping` сначала ждёт, пока поднимутся MREQ или RD
(`wait_memory_read_end`). Без ожидания esxDOS грузится с мусором на экране
и встаёт. В окне 3D00-3DFF вход немедленный: ПЗУ гасится в том же цикле.

**Скорость обработчиков шины - часть их поведения.** Задержка, которую
даёт вызов на этом пути, может держать правильный порядок сигналов.
Убирать "лишний" вызов или переносить функцию из флеша в SRAM - то же, что
менять логику: проверять загрузкой esxDOS на железе.

**Телеметрия - это предложение, а не отправка.** Модуль держит готовый
кадр, хост забирает его, когда сам придёт. Сеттеры можно звать часто:
лишний вызов перезапишет ещё не забранное.

## Проверка

В штатной работе `service()` печатает переполнения WR FIFO при
изменении и раз в 10 с - число байтов команд и данных, ответы портов
команд и данных и serve_late.
