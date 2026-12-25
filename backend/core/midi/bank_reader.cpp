// SPDX-License-Identifier: MIT
#include "core/midi/bank_reader.h"

#include "platform/compiler.h"
#include "platform/hot_path.h"
#include "platform/memory.h"

namespace soundsinth::midi::bank {

namespace {

inline uint32_t load_le32(const uint8_t* p) {
    uint32_t v;
    std::memcpy(&v, p, sizeof(v));
    return v;
}

// Входной буфер распаковщика. Сэмплы банка распаковывает только Core1,
// по одному.
uint8_t s_input[kBankInputBufferBytes];

// Байты зоны PCM: из флеша по указателю или с карты через источник.
class ZoneBytes {
public:
    explicit ZoneBytes(const Bank& b) : bank_(b) {}

    // Распаковщик bytes байт с offset; за конец зоны не выходит.
    BankUnpacker unpacker(const BankDecodeTable* table, uint32_t offset, uint32_t bytes) const {
        const uint32_t zone = bank_.header->pcm_bytes;
        if (offset > zone) offset = zone;
        if (bytes > zone - offset) bytes = zone - offset;
        if (bank_.pcm) return BankUnpacker(table, bank_.pcm + offset, bytes, s_input);
        return BankUnpacker(table, &bank_.pcm_source, offset, bytes, s_input);
    }

private:
    const Bank& bank_;
};

// Цепочка сэмпла; kPageChainEnd - не влез или отказ чтения.
struct Pages {
    uint16_t first            = memory::kPageChainEnd;
    uint16_t checkpoint_first = memory::kPageChainEnd; // kPageChainEnd - точек нет
    bool read_failed          = false;
};

// Цепочка страниц, растущая с хвоста.
class PageChain {
public:
    PageChain(const Bank& b, memory::PsramStore& psram) : bank_(b), psram_(psram) {}

    // Новая страница в хвосте: куда писать, nullptr - место кончилось.
    // Страницу никто не читает: запись мимо кэша.
    uint8_t* append() {
        if (bank_.serve) bank_.serve(bank_.serve_user);
        const uint16_t page = memory::psram_take_page(psram_);
        if (page == memory::kPageChainEnd) return nullptr;
        if (first_ == memory::kPageChainEnd) {
            first_ = page;
        } else {
            memory::psram_set_next(psram_, last_, page);
        }
        memory::psram_set_next(psram_, page, memory::kPageChainEnd);
        last_ = page;
        return platform::psram_write_alias(memory::psram_page_ptr(psram_, page), memory::kPsramPageBytes);
    }

    // Половина сэмпла не нужна.
    void drop() {
        if (first_ != memory::kPageChainEnd) memory::psram_free_chain(psram_, first_);
    }

    uint16_t first() const { return first_; }
    uint16_t last() const { return last_; }

private:
    const Bank& bank_;
    memory::PsramStore& psram_;
    uint16_t first_ = memory::kPageChainEnd;
    uint16_t last_  = memory::kPageChainEnd;
};

// Где в зоне PCM лежат части прогона.
struct RunLayout {
    uint32_t body_offset;
    uint32_t points_offset; // за точками - таблицы дельт, если прогон не вложенный
    uint32_t skip = 0;      // байт тела до начала прогона
};

// Метки страниц тела: таблицы дельт из зоны PCM, байт на страницу.
bool tag_pages(memory::PsramStore& psram, uint16_t page, uint32_t pages, BankUnpacker in) {
    uint8_t tables[64];
    while (pages != 0) {
        const uint32_t n = pages < sizeof(tables) ? pages : static_cast<uint32_t>(sizeof(tables));
        in.decode(tables, n);
        for (uint32_t i = 0; i < n; ++i) {
            memory::psram_set_page_tag(psram, page, tables[i] % codec::dpcm8::kDeltaTables);
            page = memory::psram_page_next(psram, page);
        }
        pages -= n;
    }
    return !in.failed();
}

// Тело с добивкой нулями и контрольные точки - в цепочку страниц.
// Не встраивается: иначе цикл распаковки встаёт копией в вызывающего.
SOUNDSINTH_NOINLINE Pages fill_pages(const Bank& b, const BankSample& s, const BankDecodeTable* table, memory::PsramStore& psram) {
    constexpr uint32_t kPage = memory::kPsramPageBytes;
    const ZoneBytes zone(b);
    RunLayout at{s.pcm_offset, s.pcm_offset + s.pcm_packed_bytes};
    BankNestedRun nested;
    Pages out;
    const bool is_nested = (s.flags & kSampleNestedBit) != 0;
    if (is_nested) {
        BankUnpacker in = zone.unpacker(nullptr, s.pcm_offset, sizeof(nested));
        in.decode(reinterpret_cast<uint8_t*>(&nested), sizeof(nested));
        out.read_failed = in.failed();
        if (out.read_failed) return out;
        at = RunLayout{nested.host_offset, s.pcm_offset + static_cast<uint32_t>(sizeof(nested)), nested.skip};
    }

    PageChain chain(b, psram);
    auto give_up = [&](bool read_failed) {
        chain.drop();
        Pages none;
        none.read_failed = read_failed;
        return none;
    };
    // bytes байт из in - в новые страницы, хвост последней - нули.
    // lead - сколько байт отбросить до них: они ложатся в первую страницу и
    // затираются.
    auto fill = [&](BankUnpacker& in, uint32_t bytes, uint32_t lead) {
        while (bytes != 0) {
            uint8_t* dst = chain.append();
            if (dst == nullptr) return false;
            while (lead != 0) {
                const uint32_t n = lead < kPage ? lead : kPage;
                in.decode(dst, n);
                lead -= n;
                if (b.serve) b.serve(b.serve_user);
            }
            const uint32_t n = bytes < kPage ? bytes : kPage;
            in.decode(dst, n);
            std::memset(dst + n, 0, kPage - n);
            bytes -= n;
        }
        return true;
    };

    // Несжатое тело листается смещением, сжатое - распаковкой.
    const uint32_t lead = table ? at.skip : 0u;
    const uint32_t from = table ? 0u : at.skip;
    if (from >= s.pcm_packed_bytes) return give_up(false);
    BankUnpacker body = zone.unpacker(table, at.body_offset + from, s.pcm_packed_bytes - from);
    if (!fill(body, s.length_samples, lead)) return give_up(false);
    // Отказ чтения: распакованное из нулей - не звук, сэмпл молчит.
    if (body.failed()) return give_up(true);
    out.first = chain.first();
    if (is_nested) {
        const uint32_t n = s.length_samples < kNestedHeadBytes ? s.length_samples : kNestedHeadBytes;
        std::memcpy(platform::psram_write_alias(memory::psram_page_ptr(psram, out.first), kNestedHeadBytes), nested.head, n);
    }

    if (s.checkpoint_count != 0) {
        const uint16_t body_last = chain.last();
        const uint32_t points    = s.checkpoint_count * static_cast<uint32_t>(sizeof(codec::dpcm8::Dpcm8Checkpoint));
        BankUnpacker in          = zone.unpacker(nullptr, at.points_offset, points);
        if (!fill(in, points, 0)) return give_up(false);
        if (in.failed()) return give_up(true);
        out.checkpoint_first = memory::psram_page_next(psram, body_last);

        const uint32_t body_pages = memory::psram_pages_for(s.length_samples);
        if (is_nested) {
            uint16_t page = out.first;
            for (uint32_t i = 0; i < body_pages; ++i) {
                memory::psram_set_page_tag(psram, page, nested.delta_table % codec::dpcm8::kDeltaTables);
                page = memory::psram_page_next(psram, page);
            }
        } else if (!tag_pages(psram, out.first, body_pages, zone.unpacker(nullptr, at.points_offset + points, body_pages))) {
            return give_up(true);
        }
    }
    return out;
}

} // namespace

// Дочитывание без ветвлений: слово кладётся над непрочитанными битами,
// указатель сдвигается на целые байты, что в него вошли, - в буфере
// становится 24..31 бит, хватает на два символа (до 9 бит каждый). Байты
// сверх счёта кладутся повторно на те же места, побитовое ИЛИ их не портит. Четыре
// байта собираются в слово и пишутся одной записью.
//
// Дочитывание сдвигает p не больше чем на 3 байта: перед четвёркой нужно 6
// байт до limit, перед одиночным - 3. По одному - только последние меньше
// четырёх байт куска: иначе распаковано кратно 4, и запись в dst идёт
// выровненными словами.
uint32_t SOUNDSINTH_HOT_PATH(bank_decode_block)(const BankDecodeTable& t, const uint8_t*& p_io, const uint8_t* limit, uint8_t* dst, uint32_t n, TansState& st) {
    static_assert(2u * kModelStateBits <= 24u, "two symbols per refill");
    const uint32_t* entry = t.entry;
    const uint8_t* p      = p_io;
    uint32_t x            = st.x;
    uint32_t bits         = st.bits;
    uint32_t cnt          = st.cnt;
    auto refill           = [&]() {
        bits |= load_le32(p) << cnt;
        p    += (31u - cnt) >> 3;
        cnt  |= 24u;
    };
    auto step = [&]() {
        const uint32_t e    = entry[x];
        const uint32_t nb   = (e >> kEntryBitsShift) & kEntryBitsMask;
        x                   = (e >> kEntryBaseShift) + (bits & ((1u << nb) - 1u));
        bits              >>= nb;
        cnt                -= nb;
        return e & kEntrySymbolMask;
    };
    uint32_t i = 0;
    for (; i + 4 <= n && limit - p >= 6; i += 4) {
        refill();
        const uint32_t s0 = step();
        const uint32_t s1 = step();
        refill();
        const uint32_t s2 = step();
        const uint32_t s3 = step();
        const uint32_t w  = s0 | (s1 << 8) | (s2 << 16) | (s3 << 24);
        std::memcpy(dst + i, &w, sizeof(w));
    }
    // Хвост - не больше трёх витков на кусок: без развёртки, -O3 вчетверо
    // раздувал его в SRAM.
#if defined(__GNUC__)
#pragma GCC unroll 1
#endif
    for (; i < n && n - i < 4 && limit - p >= 3; ++i) {
        refill();
        dst[i] = static_cast<uint8_t>(step());
    }
    st   = TansState{x, bits, cnt};
    p_io = p;
    return i;
}

bool bank_open(const uint8_t* blob, uint32_t bytes, Bank& out, const char** error_out, bool tables_only) {
    auto fail = [&](const char* why) {
        if (error_out) *error_out = why;
        out = Bank{};
        return false;
    };
    if (!blob || bytes < sizeof(BankHeader)) return fail("bank is shorter than its header");

    const BankHeader* h = reinterpret_cast<const BankHeader*>(blob);
    if (h->magic != kMagic) return fail("not a bank: signature mismatch");
    if (h->version != kVersion) return fail("wrong bank format version");
    if ((tables_only ? h->pcm_offset : h->total_bytes) > bytes) return fail("bank is truncated");
    if (h->pcm_offset < sizeof(BankHeader)) return fail("bank tables before the end of the header");
    if (static_cast<uint64_t>(h->pcm_offset) + h->pcm_bytes > h->total_bytes) {
        return fail("PCM runs past the bank boundary");
    }
    // Поля заголовка CRC не защищает: каждая таблица - внутри области
    // таблиц, между заголовком и PCM.
    auto table_fits = [h](uint32_t offset, uint64_t table_bytes) {
        return offset >= sizeof(BankHeader) && offset <= h->pcm_offset && table_bytes <= h->pcm_offset - offset;
    };
    if (!table_fits(h->presets_offset, static_cast<uint64_t>(kPresetSlots) * sizeof(BankPreset)) ||
        !table_fits(h->layers_offset, static_cast<uint64_t>(h->layer_count) * sizeof(BankLayer)) ||
        !table_fits(h->instruments_offset, static_cast<uint64_t>(h->instrument_count) * sizeof(BankInstrument)) ||
        !table_fits(h->envelopes_offset, static_cast<uint64_t>(h->envelope_count) * sizeof(BankEnvelope)) ||
        !table_fits(h->keymap_offset, static_cast<uint64_t>(h->keymap_count) * sizeof(BankKeymapRange)) ||
        !table_fits(h->samples_offset, static_cast<uint64_t>(h->sample_count) * sizeof(BankSample)) || !table_fits(h->model_offset, sizeof(BankModel))) {
        return fail("bank table outside the table area");
    }

    const uint32_t table_bytes = h->pcm_offset - static_cast<uint32_t>(sizeof(BankHeader));
    if (bank_crc(blob + sizeof(BankHeader), table_bytes) != h->table_crc32) return fail("table crc mismatch");
    // Сумма частот контекста - число состояний: на ней держится таблица
    // распаковки.
    const BankModel& model = *reinterpret_cast<const BankModel*>(blob + h->model_offset);
    if (!model_valid(model)) return fail("bank compression model is corrupt");
    const BankSample* samples = reinterpret_cast<const BankSample*>(blob + h->samples_offset);
    bool packed               = false;
    for (uint32_t i = 0; i < h->sample_count && !packed; ++i) {
        packed = (samples[i].flags & kSamplePackedBit) != 0;
    }

    out.base        = blob;
    out.header      = h;
    out.presets     = reinterpret_cast<const BankPreset*>(blob + h->presets_offset);
    out.layers      = reinterpret_cast<const BankLayer*>(blob + h->layers_offset);
    out.instruments = reinterpret_cast<const BankInstrument*>(blob + h->instruments_offset);
    out.envelopes   = reinterpret_cast<const BankEnvelope*>(blob + h->envelopes_offset);
    out.keymap      = reinterpret_cast<const BankKeymapRange*>(blob + h->keymap_offset);
    out.samples     = reinterpret_cast<const BankSample*>(blob + h->samples_offset);
    out.model       = &model;
    out.packed      = packed;
    out.pcm         = tables_only ? nullptr : blob + h->pcm_offset;
    if (error_out) *error_out = nullptr;
    return true;
}

uint16_t bank_make_resident(const Bank& b, const BankDecodeTable* table, uint16_t sample_index, memory::PsramStore& psram, uint16_t* checkpoint_first_page_out,
                            bool* read_failed_out) {
    if (checkpoint_first_page_out) *checkpoint_first_page_out = memory::kPageChainEnd;
    if (read_failed_out) *read_failed_out = false;
    if (!b.valid() || sample_index >= b.header->sample_count) return memory::kPageChainEnd;

    const BankSample& s = b.samples[sample_index];
    if (s.pcm_bytes == 0) return memory::kPageChainEnd;
    const BankDecodeTable* run_table = (s.flags & kSamplePackedBit) ? table : nullptr;
    if ((s.flags & kSamplePackedBit) && table == nullptr) return memory::kPageChainEnd;
    // Место - до распаковки: fill_pages берёт по странице на каждые
    // kPsramPageBytes прогона, и отказ на середине распаковывал бы зря, а
    // повтор после вытеснения - ещё раз.
    const uint32_t need_pages = memory::psram_pages_for(s.pcm_bytes);
    if (memory::psram_free_page_count(psram) < need_pages) return memory::kPageChainEnd;

    if (!b.pcm && !b.pcm_source.read) return memory::kPageChainEnd;
    const Pages pages = fill_pages(b, s, run_table, psram);
    if (checkpoint_first_page_out) *checkpoint_first_page_out = pages.checkpoint_first;
    if (read_failed_out) *read_failed_out = pages.read_failed;
    return pages.first;
}

} // namespace soundsinth::midi::bank
