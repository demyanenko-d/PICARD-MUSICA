// SPDX-License-Identifier: MIT
#pragma once

// Потоковая перепаковка PCM файла в резидентные страницы PSRAM: Raw8 и
// Raw16 как есть, Dpcm8 с точкой каждые kCheckpointIntervalSamples отсчётов,
// точки цепочкой за данными (точка K - по смещению K*2 от
// checkpoint_first_page). Прореживание 2:1 - через 64 отсчёта на стеке: у
// Core1 4 КБ стека на весь загрузчик.

#include <cstdint>

#include "core/codec/dpcm8.h"
#include "core/model/instrument.h" // model::ResidentEncoding - один enum на весь путь (загрузчик -> каталог -> голос)
#include "core/memory/psram_store.h"
#include "core/memory/sample_cache_catalog.h"

namespace soundsinth::codec {

struct PackResult {
    uint16_t first_page       = memory::kPageChainEnd;
    uint32_t checkpoint_count = 0; // всегда 0, кроме Dpcm8
    uint32_t total_samples    = 0;
    bool ok                   = true;
    // kPageChainEnd - контрольных точек нет: Raw8/Raw16 или Dpcm8 без
    // единой точки (пустой сэмпл, синтетика в тестах). locate_block с
    // таким значением верен только для блока 0; к другим позициям
    // вызывающий идёт линейным проходом с выбросом.
    uint16_t checkpoint_first_page = memory::kPageChainEnd;
    const char* error              = nullptr; // причина, если ok == false
};

class SamplePacker {
public:
    SamplePacker(memory::PsramStore& psram, model::ResidentEncoding mode, bool decimate = false);

    // samples/count - очередной кусок распакованных моно-отсчётов в
    // исходной разрядности файла, без расширения *256:
    //  - Raw8 - значения в [-128,127] (8-битная шкала источника), за это
    //    отвечает загрузчик; здесь только защитное ограничение.
    //  - Dpcm8, Raw16 - полная 16-битная шкала.
    // count любой. Для одного сэмпла можно звать сколько угодно раз:
    // состояние кодировщика и позиция в странице продолжаются между
    // вызовами. false - кончились свободные страницы PSRAM, работа
    // прекращается (PackResult::ok тоже false).
    bool add_samples(const int16_t* samples, uint32_t count);

    // Развернуть петлю loop_start..loop_end (отсчёты после прореживания) по
    // правилу mode. Звать до первого add_samples. Если поток не дошёл до
    // loop_end, finish() отказывает: дескриптор уже описывает развёрнутый
    // сэмпл.
    void set_loop_unroll(model::LoopUnroll mode, uint32_t loop_start, uint32_t loop_end);

    // Звать один раз, и при отказе тоже: цепочку надо опубликовать или
    // освободить. Выталкивает непарный отсчёт прореживания и пришивает
    // цепочку контрольных точек (Dpcm8) за данными.
    PackResult finish();

private:
    // Кодирует count отсчётов без прореживания; на конце петли вставляет
    // обратный проход.
    bool pack(const int16_t* samples, uint32_t count);
    // Кодирует count отсчётов в текущую цепочку как есть.
    bool write(const int16_t* samples, uint32_t count);
    // Обратный проход петли (set_loop_unroll) видом mode; unroll_ снимает
    // вызывающий - дальше пишется обычным путём.
    bool write_unroll(model::LoopUnroll mode);
    // Отсчёты first..first+count-1 из уже записанной цепочки.
    void read_back(uint32_t first, uint32_t count, int16_t* out);
    // Следующая страница данных, если текущей нет или она заполнена.
    bool ensure_page();
    // Новая страница в конец цепочки first..current.
    bool link_new_page(uint16_t& first, uint16_t& current);
    // Точки куска - в цепочку точек.
    bool append_checkpoints(const dpcm8::Dpcm8Checkpoint* points, uint32_t count);

    memory::PsramStore& psram_;
    model::ResidentEncoding mode_;
    bool decimate_;
    bool has_pending_          = false;
    int16_t pending_           = 0;
    uint32_t checkpoint_count_ = 0;
    uint16_t cp_first_page_    = memory::kPageChainEnd;
    uint16_t cp_page_          = memory::kPageChainEnd;
    uint32_t cp_pos_           = 0;

    model::LoopUnroll unroll_ = model::LoopUnroll::None; // None - разворота нет или он записан
    uint32_t unroll_start_    = 0;
    uint32_t unroll_end_      = 0;

    dpcm8::Dpcm8State state_; // только в Dpcm8
    uint32_t total_samples_ = 0;

    uint16_t first_page_   = memory::kPageChainEnd;
    uint16_t current_page_ = memory::kPageChainEnd;
    uint32_t page_pos_     = 0;

    bool ok_           = true;
    const char* error_ = nullptr;
};

// Закрыть упаковку одного сэмпла загрузчика: finish() ровно один раз, затем
// опубликовать цепочку в каталоге или освободить её ровно один раз.
// data_ok - заливка прошла целиком (файл не обрезан, PSRAM хватило).
// false - сэмпл не опубликован и остаётся нерезидентным; если заливка
// прошла, reason_out (может быть nullptr) получает причину, иначе причину
// уже назвал вызывающий. Сэмплы банка .mid с общими цепочками сюда не
// ходят.
bool finish_and_publish(SamplePacker& packer, bool data_ok, memory::PsramStore& psram, memory::SampleCacheCatalog& catalog, uint16_t sample_index,
                        const char** reason_out);

} // namespace soundsinth::codec
