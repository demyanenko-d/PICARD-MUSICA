// SPDX-License-Identifier: MIT
#pragma once

// SAVE LOG TO USB и TO CARD: история журнала текстом в PICARDnn.TXT в
// корне носителя. Тест карты CARD INFO: шаги в журнал строками "cardtest:";
// следующий шаг - когда журнал выдан, иначе малое кольцо строк их теряет.

#include <cstdint>

#include "devices/hal/media.h"
#include "devices/storage/fatfs.h"
#include "devices/storage/volumes.h"

#include "devices/sd/card_protocol.h"

#include "setup/ui/tool_screen.h"
#include "setup/tools/tool.h"

namespace setup::tools {

// Итог сохранения для экрана.
struct LogSaved {
    bool done; // сохранение было
    bool ok;
    char name[20];   // N:/PICARDnn.TXT, N - том: 0 карта, 1 флешка
    const char* why; // причина отказа, заглавными

    // Имя на экран: без тома и косой черты.
    const char* shown_name() const { return name + devices::storage::kVolumePrefixBytes + 1u; }
};

// Сохранить историю журнала на том drive: флешка или карта. fs - для
// тома, если его ещё никто не держит; f - файл.
LogSaved tool_log_save(uint8_t drive, FATFS& fs, FIL& f);

void tool_render_log_save(ui::ToolScreen& scr, const LogSaved& s, uint8_t drive);

// Тест карты: шаги по одному за вызов step.
inline constexpr uint32_t kCardTestBuf = 2u * devices::hal::kSectorBytes;
class CardTest {
public:
    void start();
    // Шаг, если журнал выдан. card_fs - том карты (разметка), buf -
    // kCardTestBuf байт. true - перерисовать. Журнал прогон сам не
    // сохраняет: это save() по нажатию.
    bool step(FATFS& card_fs, uint8_t* buf);
    // Журнал на флешку. usb_fs - свой FATFS флешки: с общим журнал уходит на карту.
    void save(FATFS& usb_fs, FIL& f);
    bool running() const { return step_ < kSteps; }
    // Стоп посреди прогона; частоту карты возвращает вызывающий.
    void stop() {
        step_    = kSteps;
        stopped_ = true;
    }
    // Ход и итог в строках 0 и 1, сохранение - в последней строке над чертой.
    void render(ui::ToolScreen& scr) const;

private:
    static constexpr uint32_t kClocks     = 3;
    static constexpr uint32_t kLbas       = 5;             // одиночных чтений на частоту
    static constexpr uint32_t kClockSteps = 1 + kLbas + 1; // частота, CMD17, CMD18
    // Шаги: рукопожатие, регистры, по kClockSteps на частоту, итог, разметка,
    // дампы.
    static constexpr uint32_t kStepInit    = 0;
    static constexpr uint32_t kStepRegs    = 1;
    static constexpr uint32_t kStepClocks  = 2;
    static constexpr uint32_t kStepSummary = kStepClocks + kClocks * kClockSteps;
    static constexpr uint32_t kStepLayout  = kStepSummary + 1;
    static constexpr uint32_t kStepDump    = kStepSummary + 2;
    static constexpr uint32_t kSteps       = kStepDump + 1;
    static constexpr uint32_t kDumpMax     = 10; // секторов разметки в журнал

    void clock_step(uint32_t k, uint8_t* buf);
    void layout_step(FATFS& fs, uint8_t* buf);
    static bool layout_read(void* user, uint32_t lba, uint8_t* dst);
    void dump_add(uint32_t lba);

    uint32_t step_                    = kSteps;
    bool stopped_                     = false;
    bool init_ok_                     = false;
    bool regs_ok_                     = false;
    uint8_t reads_ok_[kClocks]        = {};
    LogSaved saved_                   = {};
    devices::sd::SdHealthMark health_ = {}; // счётчики карты на начале теста
    uint8_t fat_bits_                 = 0;  // 0 - FAT не найдена
    uint32_t part_lba_                = 0;
    uint32_t dump_[kDumpMax]          = {}; // секторы в дамп по одному за шаг
    uint8_t dumps_                    = 0;
    uint8_t dumped_                   = 0;
};

// Экран SAVE LOG TO USB или TO CARD: Enter - сохранить.
class LogSaveTool final : public Tool {
public:
    LogSaveTool(ToolBufs& b, uint8_t drive) : b_(b), drive_(drive) {}
    void open(ui::ToolScreen& scr) override;
    void key(ui::ToolScreen& scr, uint8_t k) override;

private:
    ToolBufs& b_;
    const uint8_t drive_;
    LogSaved saved_{};
};

static_assert(sizeof(ToolBufs::run) >= kCardTestBuf, "the card test reads into the speed test buffer");

} // namespace setup::tools