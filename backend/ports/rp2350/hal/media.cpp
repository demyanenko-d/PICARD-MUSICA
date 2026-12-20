// SPDX-License-Identifier: MIT
// Носители под арбитром: карта на SPI1 и флешка на USB. Прослойка, а не
// прямые вызовы протоколов: выбор носителя делает арбитр, а какой драйвер
// за ним стоит - знают только эти строки.
//
// Оба обслуживаются циклом Core1 и только им: у карты обмен по SPI
// блокирующий, у флешки виток стека крутится там же.

#include "devices/hal/media.h"

#include <atomic>
#include <cinttypes>

#include "pico/time.h"

#include "platform/hot_path.h"
#include "platform/log.h"

#include "devices/sd/card_protocol.h"

#include "usb/usb_msc.h"

namespace {

// Снимок живёт в SRAM и читается с горячего пути; пишут его события, и
// все они идут из цикла Core1. Поля публикуются раньше поколения, а
// поколение - с release: читатель на другом ядре, увидев новое поколение,
// увидит и поля.
devices::hal::MediaState s_state[2];
std::atomic<uint32_t> s_generation{0};

uint32_t state_index(devices::hal::Medium m) {
    return m == devices::hal::Medium::Usb ? 1u : 0u;
}

} // namespace

bool devices::hal::media_init() {
    // Поднимается только карта: флешку поднимает подключение, и ждать её
    // при старте незачем - машина к этому времени уже читает.
    //
    // Три попытки с паузой 100 мс: часть карт к первой не готова (питание,
    // тёплый сброс платы посреди обмена, карта v2 не вышла из покоя за 1 с).
    // Без карты - около 0.3 с, карта v2, не вставшая ни разу, - около 3.2 с.
    // Не ответила - её ищет sd_card_detect_step из цикла Core1.
    constexpr uint32_t kTries   = 3;
    constexpr uint32_t kPauseMs = 100;
    bool ok                     = devices::sd::sd_card_init();
    uint32_t tries              = 1;
    // Каждая попытка - в журнал: само рукопожатие не печатает, его зовёт и
    // переинициализация. Третья - опознание как у esxDOS: по номеру удачной
    // видно, помог повтор или способ.
    for (; !ok && tries < kTries; ++tries) {
        devices::sd::sd_card_log_handshake();
        sleep_ms(kPauseMs);
        ok = devices::sd::sd_card_init(tries == kTries - 1u);
    }
    devices::sd::sd_card_log_handshake();
    if (tries > 1) debug_logf("sd: boot handshake %s on try %" PRIu32 "\n", ok ? "passed" : "failed", tries);
    media_state_publish(Medium::Card);
    return ok;
}

SOUNDSINTH_HOT_PATH_ATTR("media_state")
const devices::hal::MediaState& devices::hal::media_state(Medium m) {
    return s_state[state_index(m)];
}

SOUNDSINTH_HOT_PATH_ATTR("media_state_generation")
uint32_t devices::hal::media_state_generation() {
    return s_generation.load(std::memory_order_acquire);
}

void devices::hal::media_state_publish(Medium m) {
    // Опрос драйвера; у флешки номера нет.
    MediaState now;
    if (m == Medium::Usb) {
        now.present = rp2350::usb::msc_present();
        now.pending = rp2350::usb::msc_pending();
        now.sectors = rp2350::usb::msc_sector_count();
    } else {
        const devices::sd::SdInfo& card = devices::sd::sd_card_info();
        now.present                     = card.present;
        now.pending                     = devices::sd::sd_card_pending();
        now.sectors                     = card.sector_count;
        now.serial                      = card.serial;
    }
    MediaState& st = s_state[state_index(m)];
    if (st.present == now.present && st.pending == now.pending && st.sectors == now.sectors && st.serial == now.serial) return;
    st.present = now.present;
    st.pending = now.pending;
    st.sectors = now.sectors;
    st.serial  = now.serial;
    s_generation.fetch_add(1, std::memory_order_release);
}

SOUNDSINTH_HOT_PATH_ATTR("media_read")
bool devices::hal::media_read(Medium m, uint32_t lba, uint8_t* dst) {
    return m == Medium::Usb ? rp2350::usb::msc_read_run(lba, 1, dst) : devices::sd::sd_card_read_sector(lba, dst);
}

SOUNDSINTH_HOT_PATH_ATTR("media_read_run")
bool devices::hal::media_read_run(Medium m, uint32_t lba, uint32_t count, uint8_t* dst) {
    if (count == 0) return false;
    if (m == Medium::Usb) return rp2350::usb::msc_read_run(lba, count, dst);
    if (count == 1) return devices::sd::sd_card_read_sector(lba, dst);
    // Пачка не собралась - перечитать по одному: сбой одного сектора не
    // должен выглядеть как сбой всей области, а CMD18 бросает её целиком.
    if (devices::sd::sd_card_read_run(lba, count, dst)) return true;
    for (uint32_t i = 0; i < count; ++i) {
        if (!devices::sd::sd_card_read_sector(lba + i, dst + i * kSectorBytes)) return false;
    }
    return true;
}

uint32_t devices::hal::media_run_sectors(Medium /*m*/) {
    // 16 секторов = 8 КБ, блок кэша. Флешка: T(n) = 469 + 426*n мкс, 455 мкс на
    // сектор против 485 при восьми и 895 одиночным. Карта: из 1060 мкс на
    // сектор передача - 164, остальное - команда, ожидание готовности, разрыв
    // выбора.
    return 16u;
}

bool devices::hal::media_write(Medium m, uint32_t lba, const uint8_t* src) {
    return m == Medium::Usb ? rp2350::usb::msc_write(lba, src) : devices::sd::sd_card_write_sector(lba, src);
}

bool devices::hal::media_busy(Medium m) {
    return m == Medium::Usb && rp2350::usb::msc_busy();
}

void devices::hal::media_log_health() {
    devices::sd::sd_card_log_health();
    // Флешка: печатается, только когда диск подключали, иначе строка идёт
    // нулями каждый период.
    const uint8_t attached = rp2350::usb::msc_drive_count();
    if (attached == 0) return;
    const rp2350::usb::MscStats m = rp2350::usb::msc_stats();
    debug_logf("usb: disk - attached %u, taken %u, sectors read %" PRIu32 " in %" PRIu32 " commands, written %" PRIu32 "\n", attached,
               rp2350::usb::msc_drive_taken(), m.read_sectors, m.read_cmds, m.writes);
    // Время - на команду, а не на сектор: так видна цена круга
    // CBW-данные-CSW. Только когда обмен был.
    if (m.read_cmds != 0 || m.writes != 0) {
        debug_logf("usb: disk command: read mean %" PRIu32 " us, max %" PRIu32 " us; write mean %" PRIu32 " us, max %" PRIu32 " us\n",
                   m.read_cmds ? static_cast<uint32_t>(m.read_total_us / m.read_cmds) : 0u, m.read_max_us,
                   m.writes ? static_cast<uint32_t>(m.write_total_us / m.writes) : 0u, m.write_max_us);
    }
    // Причины отказов - своей строкой и только когда они есть: в одну строку
    // буфера debug_logf всё это не умещается.
    if (m.failed != 0) {
        debug_logf("usb: disk failures %" PRIu32 " (not started %" PRIu32 ", status %" PRIu32 ", timeout %" PRIu32 ", reentry %" PRIu32 "), late %" PRIu32 "\n",
                   m.failed, m.not_started, m.csw_bad, m.timeouts, m.reentry, m.late);
    }
    if (m.recovered != 0 || m.recovery_failed != 0) {
        debug_logf("usb: disk reset recoveries %" PRIu32 ", failed %" PRIu32 "\n", m.recovered, m.recovery_failed);
    }
}
