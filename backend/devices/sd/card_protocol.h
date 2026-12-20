// SPDX-License-Identifier: MIT
#pragma once

// Карта SD/SDHC на SPI1 - нижний слой носителя.
//
// Единица обмена - сектор 512 байт. Линии Card Detect на плате нет:
// "карта на месте" - это успешная инициализация.
//
// Интерфейс синхронный, посекторный; единица арбитража - сектор.
//
// Не из ISR: обмен блокирующий. При старте зовёт Core0 (storage_init,
// самопроверка сектора 0, bank_sd_open) до запуска Core1, дальше только
// цикл Core1 (sd_spi_task, чтение PCM банка). Два ядра одновременно сюда не
// заходят, поэтому блокировок нет.

#include <cstdint>

#include "util/service.h"

#include "devices/hal/media.h"
#include "devices/sd/sd_protocol.h"

// --- Настраиваемое под плату и провода ---
//
// Эти числа зависят от монтажа, а не от протокола: длинные провода к
// карте требуют частоты пониже, медленная карта - большего срока до
// повторной попытки. Переопределяются через -D, как у pico-sdk.

// Частота SPI при инициализации. Спецификация разрешает 100..400 кГц.
#ifndef SOUNDSINTH_SD_BAUD_INIT
#define SOUNDSINTH_SD_BAUD_INIT 400000u
#endif

// Рабочая частота после инициализации. 25 МГц - предел обычной карты.
#ifndef SOUNDSINTH_SD_BAUD_WORK
#define SOUNDSINTH_SD_BAUD_WORK 25000000u
#endif

// Чтение дольше этого считается медленным и попадает в счётчики.
#ifndef SOUNDSINTH_SD_SLOW_READ_US
#define SOUNDSINTH_SD_SLOW_READ_US 100000u
#endif

// Срок до повторной попытки поднять карту и его потолок: срок удваивается
// после каждой неудачи, иначе следующее же чтение начинало бы новую.
#ifndef SOUNDSINTH_SD_REINIT_MS
#define SOUNDSINTH_SD_REINIT_MS 1000u
#endif
#ifndef SOUNDSINTH_SD_REINIT_MAX_MS
#define SOUNDSINTH_SD_REINIT_MAX_MS 32000u
#endif

namespace devices::sd {

// Тип карты определяется при инициализации: у SDSC адрес в командах
// чтения и записи - байты, у SDHC/SDXC - номер сектора. Перепутав,
// читаешь не то место.
enum class SdKind : uint8_t { None = 0, Sdsc = 1, Sdhc = 2 };

struct SdInfo {
    bool present          = false;
    SdKind kind           = SdKind::None;
    uint32_t sector_count = 0; // из CSD; 0, если разобрать не удалось
    // Свёртка CID: им отличается другая карта той же ёмкости. CID не
    // прочитался - номер остаётся прежним, ложной смены нет.
    uint32_t serial = 0;
    // CID как есть, для экрана сведений; cid_valid - прочитан.
    bool cid_valid              = false;
    uint8_t cid[kRegisterBytes] = {};
};

// Полная инициализация: SPI на 400 кГц, CMD0/CMD8/ACMD41/CMD58, чтение
// CSD, переход на рабочую частоту. Блокирующая: исправная карта - 12 мс
// (SDHC 32 ГБ), потолок около 4 с (два прохода ACMD41 по 1.5 с и CMD1
// 1 с). После сбоя карту переинициализируют сами чтение и запись.
// plain - опознание как у esxDOS: без CMD58 в покое, ACMD41 с одним HCS,
// опрос через 1 мс.
bool sd_card_init(bool plain = false);

// Карты на старте не было: проба CMD0 раз в 1..32 с, при ответе -
// sd_card_init. Из цикла Core1, вне обмена с картой.
void sd_card_detect_step();

// Сведения о карте с последнего удачного опознания; карты не было - present == false.
const SdInfo& sd_card_info();

// Карты нет, но она отвечает на CMD0 и не вышла из покоя: встаёт.
bool sd_card_pending();

// Рабочая частота карты, Гц: ставится сразу и держится при
// переинициализации. Выше 25 МГц - перевод в High Speed (CMD6); карта его
// не приняла - 25 МГц. Возврат - фактическая частота, Гц; 0 - карты нет
// или драйвер занят, частота встанет при следующем рукопожатии.
uint32_t sd_card_set_speed(uint32_t hz);

// Сбоев обмена с начала работы: ответ R1, токен, CRC (и снятые повтором),
// переинициализации. Тест частоты сравнивает до и после.
uint32_t sd_card_faults();

// Строка об итоге последнего рукопожатия: опознание носителя или шаг, на
// котором карта замолчала, с числами этого шага. Само рукопожатие не
// печатает: оно идёт и при переинициализации, то есть с Core1 под
// загрузчиком, где буфер строки со snprintf стоит 640 байт стека. Звать с
// Core0 после storage_init и из задачи логгера; sd_card_log_health зовёт
// сам, когда была переинициализация.
void sd_card_log_handshake();

// Чтение и запись одного сектора (512 байт). false - карта не ответила
// или ответила ошибкой, содержимое dst не определено.
bool sd_card_read_sector(uint32_t lba, uint8_t* dst);
bool sd_card_write_sector(uint32_t lba, const uint8_t* src);

// Пачка подряд идущих секторов одной командой (CMD18). Экономится не
// передача, а обвязка на каждом секторе: команда, ожидание готовности,
// разрыв выбора. Отказ - как у одиночного, но пачка бросается целиком;
// вызывающий вправе перечитать по одному.
bool sd_card_read_run(uint32_t lba, uint32_t count, uint8_t* dst);

// Пробное чтение для теста карты: CMD9 и CMD10 (регистр 16 байт), CMD17
// и CMD18 (count блоков по 512, не больше kProbeBlocks) мимо повторов,
// счётчиков и переинициализации - как ответила карта, так и записано. dst -
// данные. false - карты нет или драйвер занят.
inline constexpr uint32_t kProbeBlocks = 2;
struct SdProbeBlock {
    uint8_t token;   // первый не 0xFF после команды; 0xFF - не дождались
    uint16_t waited; // байт до него
    uint16_t crc_card;
    uint16_t crc_calc;
};
struct SdProbe {
    uint8_t r1;
    uint8_t count; // блоков, до которых дошло
    SdProbeBlock block[kProbeBlocks];
};
bool sd_card_probe(uint8_t cmd, uint32_t lba, uint32_t count, uint8_t* dst, SdProbe& out);

// Строка "sd: media: ..." в лог: сбои чтения сектора по причинам с начала
// работы, в скобках прирост за период, печатается и с нулями. Хост после
// сбоя видит только таймаут. Звать из задачи логгера по расписанию.
void sd_card_log_health();
// То же с приростами от отметки from (тест карты - от своего начала).
struct SdHealthMark {
    uint32_t reinit;
    uint32_t r1;
    uint32_t token;
    uint32_t crc_retry;
};
SdHealthMark sd_card_health_mark();
void sd_card_log_health_since(const SdHealthMark& from);

// Обслуживание шины из ожиданий карты (ACMD41 до 4 с, токен 200 мс, запись
// 500 мс), не чаще раза в миллисекунду. Вложенные чтение и запись сектора
// из него возвращают false: команда ушла бы посреди чужой при опущенном CS.
// До запуска Core1 не ставится.
void sd_card_set_wait_service(util::ServiceFn fn, void* user);

// Период обслуживания хоста из циклов ожидания карты; с ним сверяется тест.
// Миллисекунда: при 200 мкс заказ сектора ждёт цикл дольше, а потерь кадров
// нет и при 1 мс.
inline constexpr uint32_t kCardServicePeriodUs = 1000;

// Секторов по регистру CSD (16 байт). Ноль - версия CSD неизвестна или поля
// несогласованы; размер по нему определять нельзя.
//
// В заголовке потому, что проверяется таблицей: эмулятор платы всегда SDHC,
// и ветка v1 на нём не исполняется, а ошибка в ней - чтение не того места
// на настоящей карте SDSC.
inline uint32_t sectors_from_csd(const uint8_t* csd) {
    const uint8_t structure = static_cast<uint8_t>(csd[0] >> 6);
    if (structure == 1) {
        // CSD v2 (SDHC/SDXC): ёмкость задана прямо, в единицах по 512 КБ.
        const uint32_t c_size = (static_cast<uint32_t>(csd[7] & 0x3f) << 16) | (static_cast<uint32_t>(csd[8]) << 8) | static_cast<uint32_t>(csd[9]);
        return (c_size + 1u) * 1024u;
    }
    if (structure == 0) {
        // CSD v1 (SDSC): ёмкость собирается из трёх полей.
        const uint8_t read_bl_len = static_cast<uint8_t>(csd[5] & 0x0f);
        const uint32_t c_size     = (static_cast<uint32_t>(csd[6] & 0x03) << 10) | (static_cast<uint32_t>(csd[7]) << 2) | static_cast<uint32_t>(csd[8] >> 6);
        const uint8_t c_size_mult = static_cast<uint8_t>(((csd[9] & 0x03) << 1) | (csd[10] >> 7));
        if (read_bl_len < 9 || read_bl_len > 11) return 0;
        const uint32_t blocks = (c_size + 1u) << (c_size_mult + 2u);
        return blocks << (read_bl_len - 9u);
    }
    return 0; // неизвестная версия CSD, размер не определить
}

} // namespace devices::sd
