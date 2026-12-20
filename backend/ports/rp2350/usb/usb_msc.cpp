// SPDX-License-Identifier: MIT
#include "usb/usb_msc.h"

#include <cinttypes>

#include "tusb.h"

#include "platform/compiler.h"
#include "platform/log.h"
#include "platform/mono_time.h"
#include "platform/usb_host.h"

#include "devices/hal/media.h"

#include "usb/usb_host.h"
#include "usb/usb_internal.h"

namespace rp2350::usb {
namespace {

// Дисков держим один: второй флешке на плате делать нечего, а каждая
// занимает адрес и буфер.
uint8_t s_addr     = 0;
uint8_t s_lun      = 0;
uint32_t s_sectors = 0;
uint8_t s_drives   = 0;

// Обмен ждёт этих двух: колбэк зовётся из витка стека, то есть из того же
// потока, поэтому ни атомиков, ни барьеров тут не нужно.
bool s_busy = false;
bool s_ok   = false;
// Ошибка фазы в CSW: стек ставит её и сам, когда стадия не ушла, и до Reset
// Recovery отвергает все команды.
bool s_phase_error = false;
// Обмен брошен по сроку, а колбэка не было: стек ещё может дописать в
// буфер, отданный ему. Новых обменов нет, пока колбэк не придёт или
// устройство не отключат.
bool s_abandoned = false;

// Дольше этого устройство не отвечает, только если его выдернули: у
// флешки сектор идёт около миллисекунды.
constexpr uint32_t kTimeoutUs = 2u * 1000u * 1000u;

MscStats s_stats{};

bool on_complete(uint8_t, const tuh_msc_complete_data_t* cb_data) {
    if (s_abandoned) { // опоздавший колбэк брошенного обмена: буфер свободен
        s_abandoned = false;
        ++s_stats.late;
        return true;
    }
    s_ok          = cb_data != nullptr && cb_data->csw != nullptr && cb_data->csw->status == 0u;
    s_phase_error = cb_data != nullptr && cb_data->csw != nullptr && cb_data->csw->status == MSC_CSW_STATUS_PHASE_ERROR;
    s_busy        = false;
    return true;
}

// Ждать обмен, не бросая шину: её обслуживает поставленная функция, а
// стек крутится здесь же - без витка колбэк не придёт никогда.
bool wait_done() {
    const uint32_t start = platform::mono_us();
    while (s_busy) {
        tuh_task();
        host_yield_to_bus();
        if (platform::mono_us() - start > kTimeoutUs) {
            s_busy      = false;
            s_abandoned = true;
            ++s_stats.timeouts;
            debug_log("usb: disk did not answer, transfer abandoned\n");
            return false;
        }
    }
    // Ненулевой статус CSW: устройство ответило, но отказом.
    if (!s_ok) ++s_stats.csw_bad;
    return s_ok;
}

void on_reset(uint8_t, bool success, uintptr_t) {
    s_ok   = success;
    s_busy = false;
}

// BOT Reset Recovery, с ожиданием, как у обмена. Срок вышел - колбэк ещё
// придёт и сам снимет s_busy; обменов до него нет (s_busy).
bool reset_recovery() {
    s_busy = true;
    s_ok   = false;
    if (!tuh_msc_reset(s_addr, on_reset, 0)) {
        s_busy = false;
        ++s_stats.recovery_failed;
        return false;
    }
    const uint32_t start = platform::mono_us();
    while (s_busy && platform::mono_us() - start <= kTimeoutUs) {
        tuh_task();
        host_yield_to_bus();
    }
    const bool ok = !s_busy && s_ok;
    ++(ok ? s_stats.recovered : s_stats.recovery_failed);
    if (!ok) g_msc_restart_wanted = true;
    debug_logf("usb: disk reset recovery %s\n", ok ? "done" : "failed");
    return ok;
}

// Не встраивается: тело около 270 байт флеша, а входов два.
SOUNDSINTH_NOINLINE bool transfer(uint32_t lba, uint32_t count, void* buf, bool write) {
    if (s_addr == 0 || buf == nullptr || count == 0) return false;
    // Отказ обмена: один счёт на все причины.
    const auto fail = [] {
        ++s_stats.failed;
        return false;
    };
    if (s_abandoned) return fail(); // буфер прошлого обмена ещё может быть у стека
    if (s_busy) {
        ++s_stats.reentry;
        return fail(); // обмен уже идёт: вложенный вызов из ожидания обмена
    }
    // Стек не принял команду или устройство ответило ошибкой фазы - Reset
    // Recovery и повтор, один раз: иначе после сорванной стадии (обмен с
    // другим устройством занял шину) диск мёртв до переподключения.
    uint32_t started_us = 0;
    for (uint32_t attempt = 0;; ++attempt) {
        s_busy        = true;
        s_ok          = false;
        s_phase_error = false;
        started_us    = platform::mono_us();
        const bool started =
            write ? tuh_msc_write10(s_addr, s_lun, buf, lba, count, on_complete, 0) : tuh_msc_read10(s_addr, s_lun, buf, lba, count, on_complete, 0);
        if (!started) {
            s_busy = false;
            if (attempt == 0 && reset_recovery()) continue;
            ++s_stats.not_started;
            return fail();
        }
        if (wait_done()) break;
        if (attempt == 0 && s_phase_error && reset_recovery()) continue;
        return fail();
    }
    // Считается весь круг, а не одни данные: именно круг и решает,
    // стоит ли просить пачку секторов одной командой.
    const uint32_t spent = platform::mono_us() - started_us;
    // Команда дольше срока чтения карты SD (100 мс): хост, ждущий токена
    // по этому сроку, бросит ожидание. Строка на каждую - чтобы сличить с
    // тем, что видел хост.
    constexpr uint32_t kSlowCommandUs = 100000;
    if (spent > kSlowCommandUs) {
        debug_logf("usb: disk %s slow - sector %" PRIu32 ", count %" PRIu32 ", %" PRIu32 " us\n", write ? "write" : "read", lba, count, spent);
    }
    if (write) {
        ++s_stats.writes;
        s_stats.write_total_us += spent;
        if (spent > s_stats.write_max_us) s_stats.write_max_us = spent;
    } else {
        ++s_stats.read_cmds;
        s_stats.read_sectors  += count;
        s_stats.read_total_us += spent;
        if (spent > s_stats.read_max_us) s_stats.read_max_us = spent;
    }
    return true;
}

} // namespace

MscStats msc_stats() {
    return s_stats;
}

namespace {
// Своего витка у MSC нет: всё делает tuh_task. Задача модуля - смена признака
// "флешка встаёт": он зависит от времени, событием его не поймать.
void msc_tick(uint32_t) {
    static bool s_pending = false;
    if (msc_pending() != s_pending) {
        s_pending = !s_pending;
        devices::hal::media_state_publish(devices::hal::Medium::Usb);
    }
}

uint8_t msc_roles(uint8_t addr) {
    return tuh_msc_mounted(addr) ? platform::kUsbRoleDisk : 0;
}

// Флешку ждут, только если её берёт включённый эмулятор, и не в
// конфигураторе: ему носитель не нужен.
bool msc_expected_missing() {
    return medium_expected() && msc_drive_count() == 0;
}

// С флешки уже читали - машина с неё грузится: без носителя она встанет,
// это хуже, чем остаться без клавиатуры.
bool msc_in_use() {
    return s_stats.read_cmds != 0;
}
} // namespace

const UsbModule kMscModule = {"disk", nullptr, msc_tick, msc_roles, msc_expected_missing, msc_in_use, nullptr};

bool msc_present() {
    return s_addr != 0 && tuh_msc_mounted(s_addr);
}

bool msc_pending() {
    return !msc_present() && host_settling();
}

uint32_t msc_sector_count() {
    return s_sectors;
}

uint8_t msc_drive_taken() {
    return s_addr != 0 ? 1u : 0u;
}

uint8_t msc_drive_count() {
    return s_drives;
}

bool msc_read_run(uint32_t lba, uint32_t count, uint8_t* dst) {
    return transfer(lba, count, dst, false);
}

// Обмен идёт (вложенный вызов из его ожидания получил бы отказ) или брошенный
// ещё держит буфер.
bool msc_busy() {
    return s_busy || s_abandoned;
}

bool g_msc_restart_wanted = false;

bool msc_write(uint32_t lba, const uint8_t* src) {
    return transfer(lba, 1, const_cast<uint8_t*>(src), true);
}

// --- Обратные вызовы TinyUSB ---
//
// Зовутся из tuh_task, то есть из цикла Core1.

} // namespace rp2350::usb

// Обратные вызовы - в глобальной области: TinyUSB объявляет их там, а
// определение внутри пространства стало бы другой функцией.
using namespace rp2350::usb;

extern "C" {

void tuh_msc_mount_cb(uint8_t dev_addr) {
    ++s_drives;
    if (s_addr != 0) {
        debug_logf("usb: second disk %u not taken, %u is in use\n", dev_addr, s_addr);
        return;
    }
    s_addr               = dev_addr;
    s_lun                = 0;
    const uint32_t block = tuh_msc_get_block_size(dev_addr, s_lun);
    s_sectors            = tuh_msc_get_block_count(dev_addr, s_lun);
    if (block != kMscSectorBytes) {
        // Сектор не 512 байт: файловая система платы такого не читает.
        debug_logf("usb: disk %u with a %" PRIu32 " byte sector - not taken\n", dev_addr, block);
        s_addr    = 0;
        s_sectors = 0;
        return;
    }
    // Без чтений: подключение диска приходит посреди перечисления следующего
    // устройства, 16 чтений заняли бы виток на 29 мс.
    devices::hal::media_state_publish(devices::hal::Medium::Usb);
    debug_logf("usb: disk %u, sectors %" PRIu32 " of %" PRIu32 " bytes\n", dev_addr, s_sectors, block);
}

void tuh_msc_umount_cb(uint8_t dev_addr) {
    if (s_drives > 0) --s_drives;
    if (dev_addr != s_addr) return;
    s_addr      = 0;
    s_sectors   = 0;
    s_busy      = false;
    s_abandoned = false;
    devices::hal::media_state_publish(devices::hal::Medium::Usb);
    debug_logf("usb: disk %u detached\n", dev_addr);
}

} // extern "C"
