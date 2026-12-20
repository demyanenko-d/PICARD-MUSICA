// SPDX-License-Identifier: MIT
#pragma once

// Четыре канала эффектов General Sound отдельным источником шины.
//
// Движок трекера и эффекты - разные источники. У карты эффект занимает один
// из четырёх каналов и глушит то, что там играло; здесь канал модуля глушит
// мост по active_mask(), если настройка не велит играть эффекты поверх.
// Учёт каналов как у карты: занятость, приоритеты, SeekFirst/SeekLast
// решает автомат, и по протоколу поведение неотличимо. Явное глушение (#3A)
// исполняется.
//
// Панорама жёсткая, как у карты: каналы 0 и 1 налево, 2 и 3 направо.
// Интерполяции нет - у карты её тоже нет.
//
// Запуск приходит из разбора команд на Core1, а звук считает рендер на
// Core0. Разбор поэтому только оставляет заявку, принимает её рендер:
// иначе поля голоса менялись бы под читающим.

#include <atomic>
#include <cstdint>

#include "core/audio/sound_source.h"

#include "devices/gs/gs_device.h"

namespace machine::gs {

class FxPlayer {
public:
    // Заполняется здесь, а не конструктором: иначе объект ушёл бы из .bss.
    // Вызов идемпотентен.
    soundsinth::audio::SoundSource* as_sound_source() {
        iface_.self       = this;
        iface_.render_add = &FxPlayer::render_add_thunk;
        return &iface_;
    }

    // Откуда брать байты сэмплов: смещения в FxStart считаются от base
    // (nullptr - области нет, запусков нет). ready - сколько байт области
    // уже лежит по base: длину сэмпла автомат знает с #D2, а байты переносит
    // основной поток позже. Запуск ждёт, пока сэмпл не ляжет целиком.
    // nullptr - байты уже на месте. Рендер видит base по барьеру заявки
    // запуска (pending_mask_).
    void attach(const uint8_t* base, const std::atomic<uint32_t>* ready = nullptr) {
        base_  = base;
        ready_ = ready;
    }

    // Заявки с шины.
    void request_start(const devices::gs::FxStart& cmd);
    void request_stop(uint8_t mask);
    // Смена ноты и громкости канала на лету, #A0-#A3 и #A8-#AB.
    void request_note(uint8_t channel, uint8_t note);
    void request_volume(uint8_t channel, uint8_t volume);

    // Какие каналы звучат. По этой маске мост глушит каналы модуля.
    uint8_t active_mask() const { return active_.load(std::memory_order_acquire); }
    // Звучит или ждёт запуска: рендеру без трека есть что играть.
    bool wants_render() const { return active_mask() != 0 || pending_mask_.load(std::memory_order_acquire) != 0; }

    // Номер доигравшего сам запуска по каналу (FxStart::seq). Читает
    // автомат: канал свободен, когда номер равен последнему выданному.
    const std::atomic<uint16_t>* ended_seqs() const { return ended_; }

    // Громкость эффектов, #00..#40. Команд, которые её ставят, две (#2B и
    // #3D), но на звук идёт одна величина - та, что записана последней.
    void set_fx_volume(uint8_t v) { fx_vol_.store(v, std::memory_order_relaxed); }

    // Всё замолчало и забыто. Только при остановленном рендере (тесты).
    void reset();

    // Диагностика.
    uint32_t started() const { return started_; }
    // Сколько раз запуск ждал байтов сэмпла.
    uint32_t waited() const { return waited_; }

private:
    struct Voice {
        const uint8_t* data = nullptr;
        uint32_t end        = 0; // конец проигрывания: петля или длина
        uint32_t loop_begin = 0;
        uint32_t pos        = 0; // целая часть позиции в сэмпле
        uint32_t frac       = 0; // дробная, Q32
        uint32_t step_int   = 0;
        uint32_t step_frac  = 0;
        uint16_t seq        = 0; // номер запуска - для отчёта о конце
        uint8_t volume      = 0;
        uint8_t finetune    = 0; // нужен, чтобы пересчитать шаг при смене ноты
        bool loop           = false;
        bool signed_pcm     = false;
        bool active         = false;
    };

    static void render_add_thunk(void* self, int32_t* mix_l, int32_t* mix_r, uint32_t n_frames);
    void render_add(int32_t* mix_l, int32_t* mix_r, uint32_t n_frames);
    void apply_requests();
    void apply_changes();
    // Голос c дошёл до конца: снят, номер его запуска - в ended_.
    void end_voice(uint8_t c) {
        ch_[c].active = false;
        ended_[c].store(ch_[c].seq, std::memory_order_relaxed);
    }

    soundsinth::audio::SoundSource iface_{};
    const uint8_t* base_                                   = nullptr;
    const std::atomic<uint32_t>* ready_                    = nullptr;
    std::atomic<uint16_t> ended_[devices::gs::kFxChannels] = {};

    Voice ch_[devices::gs::kFxChannels] = {};
    // Пишет рендер, читает Core1: по этой маске мост решает, какой канал
    // модуля глушить.
    std::atomic<uint8_t> active_{0};
    // Ноль: ненулевой инициализатор кладёт объект в .data. Громкость ставит мост
    // на каждом опросе.
    std::atomic<uint8_t> fx_vol_{0};
    uint32_t started_ = 0;
    uint32_t waited_  = 0;

    // Заявки: по слоту на канал. Маску меняют оба ядра: заявка - fetch_or,
    // приём - exchange(0). Чтение-изменение-запись теряло бы бит, а потерянный
    // стоп оставляет канал модуля немым навсегда.
    devices::gs::FxStart pending_[devices::gs::kFxChannels] = {};
    std::atomic<uint8_t> pending_mask_{0};
    // Счётчик записи слота: нечётный - разбор на Core1 пишет слот прямо
    // сейчас. Рендер на Core0, застав нечётный или изменившийся счётчик,
    // оставляет заявку до следующего буфера, а не играет порванную.
    std::atomic<uint32_t> pending_seq_[devices::gs::kFxChannels] = {};
    std::atomic<uint8_t> stop_mask_{0};
    // Стопов канала с начала: заявка помнит число на постановке и с другим
    // числом не играет. Иначе стоп после заявки в том же блоке или
    // заявка, ждущая байтов, переживали бы стоп и сброс карты (#F3) и
    // играли бы байты следующего сэмпла. Пишет только Core1.
    std::atomic<uint8_t> stop_gen_[devices::gs::kFxChannels] = {};
    uint8_t pending_gen_[devices::gs::kFxChannels]           = {};
    // Смена на лету: значение по каналу плюс бит "есть что применить".
    uint8_t pending_note_[devices::gs::kFxChannels] = {};
    uint8_t pending_vol_[devices::gs::kFxChannels]  = {};
    std::atomic<uint8_t> note_mask_{0};
    std::atomic<uint8_t> vol_mask_{0};
};

// Один на прошивку: его заводит звуковая цепочка, а кормит мост GS.
FxPlayer& fx_player();

} // namespace machine::gs
