// SPDX-License-Identifier: MIT
// Расширения XG, GS и GM2 в .mid: файл с ними играет те же строки, что файл,
// где то же самое сказано обычными сообщениями.
#include "testing.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <memory>
#include <vector>

#include "core/audio/sound_source.h"
#include "core/io/memory_byte_source.h"
#include "core/memory/track_memory.h"
#include "core/midi/bank_reader.h"
#include "core/midi/midi.h"
#include "core/midi/midi_convert.h"
#include "core/model/song.h"
#include "core/sequencer/tracker_engine.h"

using namespace soundsinth;

namespace {

constexpr const char* kBankPath = "release/banks/GeneralUser-GS.ssb";
using Bytes                     = std::vector<uint8_t>;

// Сообщения на тике 0, затем нота key канала ch на четверть.
Bytes smf(const std::vector<Bytes>& setup, uint8_t ch, uint8_t key) {
    Bytes track;
    for (const Bytes& m : setup) {
        track.push_back(0);
        if (m[0] == 0xf0) {
            track.push_back(0xf0);
            track.push_back(static_cast<uint8_t>(m.size()));
            track.insert(track.end(), m.begin() + 1, m.end());
            track.push_back(0xf7);
        } else {
            track.insert(track.end(), m.begin(), m.end());
        }
    }
    const uint8_t on = static_cast<uint8_t>(0x90 | ch), off = static_cast<uint8_t>(0x80 | ch);
    const Bytes note = {0, on, key, 100, 96, off, key, 0, 0, 0xff, 0x2f, 0};
    track.insert(track.end(), note.begin(), note.end());
    Bytes f = {'M',
               'T',
               'h',
               'd',
               0,
               0,
               0,
               6,
               0,
               0,
               0,
               1,
               0,
               96,
               'M',
               'T',
               'r',
               'k',
               0,
               0,
               static_cast<uint8_t>(track.size() >> 8),
               static_cast<uint8_t>(track.size())};
    f.insert(f.end(), track.begin(), track.end());
    return f;
}

struct Player {
    Bytes blob;
    midi::bank::Bank bnk;
    memory::TrackMemory mem;

    // Сэмплы банка и все ячейки строк - одним списком.
    std::vector<uint32_t> play(const Bytes& file) {
        std::vector<uint32_t> out;
        memory::track_memory_reset_for_new_track(mem);
        io::MemoryByteSource src(file.data(), static_cast<uint32_t>(file.size()));
        model::Song song;
        const char* err = nullptr;
        CHECK(midi::load(src.as_byte_source(), static_cast<uint32_t>(file.size()), mem, bnk, song, &err, true));
        for (uint32_t i = 0; i < song.sample_count; ++i) {
            out.push_back(song.samples[i].file_offset);
        }
        midi::replay_rewind();
        while (const model::PatternCell* cells = midi::replay_next_row()) {
            for (uint32_t c = 0; c < SOUNDSINTH_MAX_CHANNELS; ++c) {
                const model::ChannelSends& s = song.channel_sends[c];
                out.push_back(static_cast<uint32_t>(s.reverb) << 16 | static_cast<uint32_t>(s.chorus) << 8 | s.delay);
            }
            for (uint32_t c = 0; c < SOUNDSINTH_MAX_CHANNELS; ++c) {
                const model::PatternCell& x = cells[c];
                out.push_back(static_cast<uint32_t>(x.note) << 16 | x.instrument);
                out.push_back(static_cast<uint32_t>(x.volume.type) << 24 | static_cast<uint32_t>(x.volume.param) << 16 |
                              static_cast<uint32_t>(x.effect.type) << 8 | x.effect.param);
            }
        }
        CHECK(!out.empty());
        return out;
    }
    // Огибающая питча песни (у первого слоя, где она есть): значения точек.
    std::vector<int> pitch_points(const std::vector<Bytes>& setup, uint8_t key) {
        const Bytes file = smf(setup, 0, key);
        memory::track_memory_reset_for_new_track(mem);
        io::MemoryByteSource src(file.data(), static_cast<uint32_t>(file.size()));
        model::Song song;
        const char* err = nullptr;
        CHECK(midi::load(src.as_byte_source(), static_cast<uint32_t>(file.size()), mem, bnk, song, &err, true));
        std::vector<int> out;
        const model::Envelope* env = nullptr;
        for (uint32_t i = 0; i < song.instrument_count && !env; ++i)
            env = song.instruments[i].pitch_envelope;
        for (uint8_t i = 0; env && i < env->point_count; ++i)
            out.push_back(env->points[i].value);
        return out;
    }
    // Энергия первых 0.2 с ноты, дБ.
    double level(const std::vector<Bytes>& setup, uint8_t key) {
        const Bytes file = smf(setup, 0, key);
        memory::track_memory_reset_for_new_track(mem);
        io::MemoryByteSource src(file.data(), static_cast<uint32_t>(file.size()));
        auto song       = std::make_unique<model::Song>();
        const char* err = nullptr;
        CHECK(midi::load(src.as_byte_source(), static_cast<uint32_t>(file.size()), mem, bnk, *song, &err));
        auto e = std::make_unique<engine::TrackerEngine>(*song, mem);
        std::vector<int32_t> l(8820, 0), r(8820, 0);
        audio::SoundSource* s = e->as_sound_source();
        for (uint32_t i = 0; i < l.size(); i += 210)
            s->render_add(s->self, l.data() + i, r.data() + i, 210);
        double sum = 1.0;
        for (size_t i = 0; i < l.size(); ++i)
            sum += static_cast<double>(l[i]) * l[i] + static_cast<double>(r[i]) * r[i];
        return 10.0 * std::log10(sum);
    }
    // Энергия последних 0.1 с секунды после короткой ноты, дБ.
    double echo_level(const std::vector<Bytes>& setup, uint8_t key) {
        Bytes file = smf(setup, 0, key);
        // Темп 240: четверть - 0.25 с.
        const Bytes tempo = {0, 0xff, 0x51, 3, 0x03, 0xd0, 0x90};
        file.insert(file.begin() + 22, tempo.begin(), tempo.end());
        file[21] = static_cast<uint8_t>(file[21] + tempo.size());
        memory::track_memory_reset_for_new_track(mem);
        io::MemoryByteSource src(file.data(), static_cast<uint32_t>(file.size()));
        auto song       = std::make_unique<model::Song>();
        const char* err = nullptr;
        CHECK(midi::load(src.as_byte_source(), static_cast<uint32_t>(file.size()), mem, bnk, *song, &err));
        auto e                = std::make_unique<engine::TrackerEngine>(*song, mem);
        audio::SoundSource* s = e->as_sound_source();
        double sum            = 1.0;
        for (uint32_t at = 0; at < 44100; at += 210) {
            int32_t l[210] = {}, r[210] = {};
            s->render_add(s->self, l, r, 210);
            for (uint32_t i = 0; at >= 39690 && i < 210; ++i)
                sum += static_cast<double>(l[i]) * l[i] + static_cast<double>(r[i]) * r[i];
        }
        return 10.0 * std::log10(sum);
    }
    bool same(const std::vector<Bytes>& a, uint8_t ch_a, uint8_t key_a, const std::vector<Bytes>& b, uint8_t ch_b, uint8_t key_b) {
        return play(smf(a, ch_a, key_a)) == play(smf(b, ch_b, key_b));
    }
};

const Bytes kXgOn = {0xf0, 0x43, 0x10, 0x4c, 0, 0, 0x7e, 0};
const Bytes kGsOn = {0xf0, 0x41, 0x10, 0x42, 0x12, 0x40, 0, 0x7f, 0, 0x41};

Bytes xg_part(uint8_t part, uint8_t addr, uint8_t value) {
    return {0xf0, 0x43, 0x10, 0x4c, 0x08, part, addr, value};
}
Bytes gs_part(uint8_t block, uint8_t addr, uint8_t value) {
    return {0xf0, 0x41, 0x10, 0x42, 0x12, 0x40, static_cast<uint8_t>(0x10 | block), addr, value, 0};
}

void test_banks(Player& p) {
    std::printf("midi ext: banks of XG and GM2\n");
    // Ударные банком на обычном канале.
    CHECK(p.same({kXgOn, {0xb0, 0, 127}, {0xc0, 0}}, 0, 38, {}, 9, 38));
    CHECK(p.same({kXgOn, {0xb0, 0, 127}, {0xc0, 25}}, 0, 38, {{0xc9, 25}}, 9, 38));
    CHECK(p.same({{0xb0, 0, 120}, {0xc0, 0}}, 0, 38, {}, 9, 38));
    // Без сброса банк 127 - ударные при номере набора; после сброса GS - нет.
    CHECK(p.same({{0xb0, 0, 127}, {0xc0, 25}}, 0, 38, {{0xc9, 25}}, 9, 38));
    CHECK(p.same({{0xb0, 0, 127}, {0xc0, 5}}, 0, 38, {{0xc0, 5}}, 0, 38));
    CHECK(p.same({kXgOn, kGsOn, {0xb0, 0, 127}, {0xc0, 0}}, 0, 38, {}, 0, 38));
    // Эффекты: лай собаки и набор по клавишам.
    CHECK(p.same({kXgOn, {0xb0, 0, 64}, {0xc0, 48}}, 0, 60, {{0xb0, 0, 1}, {0xc0, 123}}, 0, 60));
    // Птицы: в банке пекаря свой пресет, программу 50 (струнные) не играют.
    CHECK(!p.same({kXgOn, {0xb0, 0, 64}, {0xc0, 50}}, 0, 60, {{0xc0, 50}}, 0, 60));
    CHECK(p.same({kXgOn, {0xb0, 0, 126}, {0xc0, 0}}, 0, 60, {{0xc9, 56}}, 9, 60));
    // Клавиша набора эффектов - эффект банка 64, у второго набора - с 64-го.
    CHECK(p.same({kXgOn, {0xb0, 0, 126}, {0xc0, 0}}, 0, 84, {{0xb0, 0, 1}, {0xc0, 123}}, 0, 60));
    CHECK(p.same({kXgOn, {0xb0, 0, 126}, {0xc0, 1}}, 0, 54, {{0xb0, 0, 3}, {0xc0, 125}}, 0, 60));
    // Банк 64: без сброса - эффекты, у GS - основная программа.
    CHECK(p.same({{0xb0, 0, 64}, {0xc0, 48}}, 0, 60, {{0xb0, 0, 1}, {0xc0, 123}}, 0, 60));
    CHECK(p.same({kGsOn, {0xb0, 0, 64}, {0xc0, 50}}, 0, 60, {{0xc0, 50}}, 0, 60));
    // Банк ждёт программы.
    CHECK(p.same({{0xc0, 5}, {0xb0, 0, 8}}, 0, 60, {{0xc0, 5}}, 0, 60));
    CHECK(!p.same({{0xb0, 0, 8}, {0xc0, 5}}, 0, 60, {{0xc0, 5}}, 0, 60));
}

void test_parts(Player& p) {
    std::printf("midi ext: part parameters by SysEx\n");
    CHECK(p.same({kXgOn, xg_part(2, 0x0b, 64), xg_part(2, 0x0e, 20)}, 2, 60, {{0xb2, 7, 64}, {0xb2, 10, 20}}, 2, 60));
    CHECK(p.same({kXgOn, xg_part(2, 0x12, 50), xg_part(2, 0x13, 90)}, 2, 60, {{0xb2, 93, 50}, {0xb2, 91, 90}}, 2, 60));
    CHECK(p.same({kXgOn, xg_part(2, 0x01, 8), xg_part(2, 0x03, 5)}, 2, 60, {{0xb2, 0, 8}, {0xc2, 5}}, 2, 60));
    // Блок 3 у GS - канал 2, блок 0 - десятый.
    CHECK(p.same({gs_part(3, 0x19, 64), gs_part(3, 0x1c, 20)}, 2, 60, {{0xb2, 7, 64}, {0xb2, 10, 20}}, 2, 60));
    CHECK(p.same({gs_part(0, 0x19, 64)}, 9, 38, {{0xb9, 7, 64}}, 9, 38));
    // Случайная панорама не берётся.
    CHECK(p.same({kXgOn, xg_part(2, 0x0e, 0)}, 2, 60, {}, 2, 60));
    // Общая громкость XG - как у GS.
    CHECK(p.same({{0xf0, 0x43, 0x10, 0x4c, 0, 0, 4, 70}}, 0, 60, {{0xf0, 0x41, 0x10, 0x42, 0x12, 0x40, 0, 4, 70, 0}}, 0, 60));
}

// Дорожки формата 1: сообщения каждой - на своих тиках (дельта, сообщение).
Bytes smf_tracks(const std::vector<Bytes>& tracks) {
    Bytes f = {'M', 'T', 'h', 'd', 0, 0, 0, 6, 0, 1, 0, static_cast<uint8_t>(tracks.size()), 0, 96};
    for (const Bytes& t : tracks) {
        const uint32_t n = static_cast<uint32_t>(t.size()) + 4u;
        f.insert(f.end(), {'M', 'T', 'r', 'k', 0, 0, static_cast<uint8_t>(n >> 8), static_cast<uint8_t>(n)});
        f.insert(f.end(), t.begin(), t.end());
        f.insert(f.end(), {0, 0xff, 0x2f, 0});
    }
    return f;
}

// Сброс и ударность каналов - по времени файла, а не на весь трек.
void test_timed_sysex(Player& p) {
    std::printf("midi ext: resets and drum parts in time\n");
    const Bytes notes = {0, 0xc2, 27, 0, 0x92, 60, 100, 96, 0x82, 60, 0, 96, 0x92, 38, 100, 96, 0x82, 38, 0};
    const Bytes plain = smf_tracks({notes, {}});
    // Канал 2 объявлен ударным между нотами: первая нота - прежняя.
    const Bytes drums = smf_tracks({notes, {0x81, 0x40, 0xf0, 10, 0x41, 0x10, 0x42, 0x12, 0x40, 0x13, 0x15, 2, 0x18, 0xf7}});
    // Ноты по порядку: клавиша и инструмент.
    auto notes_of = [&](const Bytes& f) {
        std::vector<uint32_t> v;
        p.play(f);
        midi::replay_rewind();
        while (const model::PatternCell* cells = midi::replay_next_row()) {
            for (uint32_t c = 0; c < SOUNDSINTH_MAX_CHANNELS; ++c)
                if (cells[c].instrument != 0) v.push_back(static_cast<uint32_t>(cells[c].note) << 16 | cells[c].instrument);
        }
        return v;
    };
    const std::vector<uint32_t> a = p.play(plain), b = p.play(drums),
                                c = p.play(smf_tracks({{0, 0xf0, 10, 0x41, 0x10, 0x42, 0x12, 0x40, 0x13, 0x15, 2, 0x18, 0xf7}, notes}));
    CHECK(a != b);
    CHECK(b != c);
    CHECK_EQ(a[0], b[0]); // сэмпл первой ноты
    CHECK(a[0] != c[0]);
    // Сброс в конце ударность прежних нот не меняет.
    const Bytes rhythm = {0, 0xf0, 10, 0x41, 0x10, 0x42, 0x12, 0x40, 0x13, 0x15, 2, 0x18, 0xf7};
    const Bytes end    = {0x83, 0x60, 0xf0, 10, 0x41, 0x10, 0x42, 0x12, 0x40, 0, 0x7f, 0, 0x41, 0xf7};
    CHECK(notes_of(smf_tracks({rhythm, notes, end})) == notes_of(smf_tracks({rhythm, notes, {}})));
    CHECK(p.play(smf_tracks({rhythm, notes, end})) != p.play(plain));
    // Сброс до первой ноты программ, выбранных после него, не стирает.
    const Bytes late = {0x60, 0xc2, 27, 0, 0x92, 60, 100, 96, 0x82, 60, 0};
    CHECK(p.play(smf_tracks({late, {48, 0xf0, 10, 0x41, 0x10, 0x42, 0x12, 0x40, 0, 0x7f, 0, 0x41, 0xf7}})) == p.play(smf_tracks({late, {}})));
    // Сброс в последней дорожке на тике 0 программы первых не стирает.
    CHECK(p.play(smf_tracks({notes, {0, 0xf0, 10, 0x41, 0x10, 0x42, 0x12, 0x40, 0, 0x7f, 0, 0x41, 0xf7}})) == p.play(plain));
}

// Партия XG дампом, банк с программой у GS, сообщение без последнего байта.
void test_part_dump(Player& p) {
    std::printf("midi ext: XG part dump and GS tone number\n");
    // Адреса 08 02 00..0E: банк 0, программа 33, громкость 64, панорама 20.
    const Bytes dump = {0xf0, 0x43, 0, 0x4c, 0, 15, 0x08, 2, 0, 2, 0, 0, 33, 2, 1, 0, 0, 0x40, 8, 0, 64, 0x40, 0x40, 20, 0};
    CHECK(p.same({kXgOn, dump}, 2, 40, {{0xb2, 0, 0}, {0xc2, 33}, {0xb2, 7, 64}, {0xb2, 10, 20}}, 2, 40));
    Bytes kit = dump;
    kit[16]   = 1; // Part Mode - ударные
    kit[12]   = 0;
    CHECK(p.same({kXgOn, kit}, 2, 38, {kXgOn, {0xb9, 7, 64}, {0xb9, 10, 20}}, 9, 38));
    CHECK(p.same({{0xf0, 0x41, 0x10, 0x42, 0x12, 0x40, 0x13, 0, 8, 5, 0}}, 2, 60, {{0xb2, 0, 8}, {0xc2, 5}}, 2, 60));
    CHECK(p.same({{0xf0, 0x43, 0x10, 0x4c, 0x08, 2, 7}}, 2, 60, {}, 2, 60));
}

// Сдвиг партии, заданный до того, как канал стал ударным, набор не сдвигает.
void test_shift_and_drums(Player& p) {
    CHECK(p.same({kXgOn, xg_part(2, 0x08, 76), {0xb2, 0, 127}, {0xc2, 0}}, 2, 38, {}, 9, 38));
    CHECK(p.same({kXgOn, xg_part(2, 0x08, 76), xg_part(2, 7, 1)}, 2, 38, {}, 9, 38));
    CHECK(p.same({kXgOn, xg_part(2, 7, 1), xg_part(2, 0x08, 76), xg_part(2, 7, 0)}, 2, 60, {}, 2, 72));
}

void test_tuning(Player& p) {
    std::printf("midi ext: coarse and fine tuning\n");
    const std::vector<Bytes> up = {{0xb0, 101, 0}, {0xb0, 100, 2}, {0xb0, 6, 76}};
    CHECK(p.same(up, 0, 60, {}, 0, 72));
    CHECK(p.same({kXgOn, xg_part(0, 0x08, 52)}, 0, 60, {}, 0, 48));
    CHECK(p.same({gs_part(1, 0x16, 76)}, 0, 60, {}, 0, 72));
    // За краем клавиатуры - ближайшая октава; ударные не сдвигаются.
    CHECK(p.same(up, 0, 120, {}, 0, 120));
    CHECK(p.same({{0xb9, 101, 0}, {0xb9, 100, 2}, {0xb9, 6, 76}}, 9, 38, {}, 9, 38));
    // Полполутона вверх - то же, что бенд на четверть размаха.
    CHECK(p.same({{0xb0, 101, 0}, {0xb0, 100, 1}, {0xb0, 6, 96}}, 0, 60, {{0xe0, 0, 80}}, 0, 60));
}

// Съезд тона из банка: лазер падает на 1300 центов (52 шага по 25) к высоте
// ноты, у рояля огибающей питча нет.
void test_pitch_envelope(Player& p) {
    std::printf("midi ext: pitch envelope\n");
    const std::vector<int> laser = p.pitch_points({kGsOn, {0xb0, 0, 2}, {0xc0, 127}}, 60);
    CHECK(!laser.empty() && *std::max_element(laser.begin(), laser.end()) == 180 && laser.back() == 128);
    CHECK(p.pitch_points({{0xc0, 0}}, 60).empty());
}

void test_filter(Player& p) {
    std::printf("midi ext: channel filter\n");
    const std::vector<Bytes> dark = {{0xb0, 74, 40}, {0xb0, 71, 100}};
    CHECK(!p.same(dark, 0, 60, {}, 0, 60));
    CHECK(p.same({{0xb0, 99, 1}, {0xb0, 98, 32}, {0xb0, 6, 40}, {0xb0, 98, 33}, {0xb0, 6, 100}}, 0, 60, dark, 0, 60));
    CHECK(p.same({kXgOn, xg_part(0, 0x18, 40), xg_part(0, 0x19, 100)}, 0, 60, dark, 0, 60));
    CHECK(p.same({gs_part(1, 0x32, 40), gs_part(1, 0x33, 100)}, 0, 60, dark, 0, 60));
    // Центр, сброс и резонанс ниже центра - без фильтра; выбор RPN снимает NRPN.
    CHECK(p.same({{0xb0, 74, 64}, {0xb0, 71, 20}}, 0, 60, {}, 0, 60));
    CHECK(p.same({{0xb0, 99, 1}, {0xb0, 98, 32}, {0xb0, 101, 0}, {0xb0, 100, 0}, {0xb0, 6, 2}}, 0, 60, {}, 0, 60));
}

// Стандарт и расширения для хоста: только то, что ушло в звук.
void test_host_info(Player& p) {
    std::printf("midi ext: standard and extensions for the host\n");
    using model::MidiStandard;
    const auto is = [&](const std::vector<Bytes>& setup, MidiStandard standard, uint8_t used) {
        const Bytes file = smf(setup, 0, 60);
        memory::track_memory_reset_for_new_track(p.mem);
        io::MemoryByteSource src(file.data(), static_cast<uint32_t>(file.size()));
        model::Song song;
        const char* err = nullptr;
        CHECK(midi::load(src.as_byte_source(), static_cast<uint32_t>(file.size()), p.mem, p.bnk, song, &err, true));
        CHECK(song.midi_bank == p.bnk.header->name && !song.midi_bank_external);
        return song.midi_standard == standard && song.midi_used == used;
    };
    const Bytes gm = {0xf0, 0x7e, 0x7f, 9, 1}, gm2 = {0xf0, 0x7e, 0x7f, 9, 3};
    CHECK(is({}, MidiStandard::Plain, 0));
    CHECK(is({gm}, MidiStandard::Gm, 0));
    CHECK(is({gm2}, MidiStandard::Gm2, 0));
    CHECK(is({kGsOn, gm}, MidiStandard::Gs, 0));
    CHECK(is({gm, kXgOn}, MidiStandard::Xg, 0));
    CHECK(is({{0xb0, 91, 40}, {0xb0, 93, 40}}, MidiStandard::Plain, model::kMidiReverb | model::kMidiChorus));
    CHECK(is({{0xb0, 74, 40}}, MidiStandard::Plain, model::kMidiFilter));
    // Посыл и фильтр канала, на котором нот нет, не звучат.
    CHECK(is({{0xb1, 91, 40}, {0xb1, 74, 40}}, MidiStandard::Plain, 0));
    // Вариация 8 программы 4 в банке есть, вариации 77 программы 0 нет.
    CHECK(is({{0xb0, 0, 8}, {0xc0, 4}}, MidiStandard::Plain, model::kMidiBanks));
    CHECK(is({{0xb0, 0, 77}, {0xc0, 0}}, MidiStandard::Plain, 0));
    CHECK(is({kXgOn, {0xb0, 0, 64}, {0xc0, 50}}, MidiStandard::Xg, model::kMidiSfx));
}

Bytes xg_effect(uint8_t high, uint8_t mid, uint8_t addr, const Bytes& data) {
    Bytes m = {0xf0, 0x43, 0x10, 0x4c, high, mid, addr};
    m.insert(m.end(), data.begin(), data.end());
    return m;
}
Bytes gs_delay(uint8_t addr, uint8_t value) {
    return {0xf0, 0x41, 0x10, 0x42, 0x12, 0x40, 0x01, addr, value, 0};
}

// Variation и Insertion XG и задержка GS: посылы канала и параметры эха.
void test_effect_blocks(Player& p) {
    std::printf("midi ext: XG effect blocks and the GS delay\n");
    const auto variation = [](const Bytes& data, uint8_t addr = 0x40) { return xg_effect(2, 1, addr, data); };
    const Bytes system = variation({1}, 0x5a), send = {0xb0, 94, 40};
    // Зал в Variation - та же реверберация: посыл через возврат, вместе с CC91.
    CHECK(p.same({kXgOn, variation({1, 0}), system, send}, 0, 60, {kXgOn, {0xb0, 91, 40}}, 0, 60));
    CHECK(p.same({kXgOn, variation({1, 0}), system, variation({32}, 0x56), {0xb0, 91, 10}, send}, 0, 60, {kXgOn, {0xb0, 91, 30}}, 0, 60));
    CHECK(p.same({kXgOn, variation({0x41, 0}), system, send}, 0, 60, {kXgOn, {0xb0, 93, 40}}, 0, 60));
    // Без подключения на посылы, без типа и у искажения CC94 не звучит.
    CHECK(p.same({kXgOn, variation({1, 0}), send}, 0, 60, {kXgOn}, 0, 60));
    CHECK(p.same({kXgOn, variation({0, 0}), system, send}, 0, 60, {kXgOn}, 0, 60));
    CHECK(p.same({kXgOn, variation({0x49, 0}), system, send}, 0, 60, {kXgOn}, 0, 60));
    CHECK(p.same({send}, 0, 60, {}, 0, 60));
    // В разрыв партии: по Dry/Wet, другой партии не касается; сброс снимает.
    CHECK(p.same({kXgOn, variation({1, 0}), variation({0, 30}, 0x54), variation({0}, 0x5b)}, 0, 60, {kXgOn, {0xb0, 91, 60}}, 0, 60));
    CHECK(p.same({kXgOn, xg_effect(3, 0, 0, {1, 0}), xg_effect(3, 0, 0x0b, {30, 0})}, 0, 60, {kXgOn, {0xb0, 91, 60}}, 0, 60));
    CHECK(p.same({kXgOn, xg_effect(3, 3, 0, {1, 0}), xg_effect(3, 3, 0x0c, {1})}, 0, 60, {kXgOn}, 0, 60));
    CHECK(p.same({kXgOn, xg_effect(3, 0, 0, {1, 0}), xg_effect(3, 0, 0x0c, {0}), kXgOn}, 0, 60, {kXgOn}, 0, 60));
    // CC94 и параметром партии.
    CHECK(p.same({kXgOn, system, send}, 0, 60, {kXgOn, system, xg_part(0, 0x14, 40)}, 0, 60));
    CHECK(p.same({kGsOn, send}, 0, 60, {kGsOn, gs_part(1, 0x2c, 40)}, 0, 60));

    const auto delay = [&](const std::vector<Bytes>& setup) {
        const Bytes file = smf(setup, 0, 60);
        memory::track_memory_reset_for_new_track(p.mem);
        io::MemoryByteSource src(file.data(), static_cast<uint32_t>(file.size()));
        model::Song song;
        const char* err = nullptr;
        CHECK(midi::load(src.as_byte_source(), static_cast<uint32_t>(file.size()), p.mem, p.bnk, song, &err, true));
        CHECK((song.delay_line != nullptr) == ((song.midi_used & model::kMidiDelay) != 0));
        return song.delay_line != nullptr ? song.delay : model::DelayConfig{};
    };
    const model::DelayConfig off;
    CHECK(delay({kXgOn, send}) == off);
    CHECK(delay({kXgOn, system}) == off);
    CHECK(delay({kGsOn}) == off);
    // Умолчание Variation - Delay L,C,R: 333.3, 166.7 и 500 мс.
    model::DelayConfig c = delay({kXgOn, system, send});
    CHECK(c.left == 14698 && c.right == 7351 && c.center == 22050 && c.loop == 22050);
    CHECK(c.left_q14 == 16384 && c.center_q14 == 16384 * 100 / 127 && c.feedback_q15 == 5120 && c.damp_q12 == 4096);
    // Параметры двумя байтами; короткие адреса у задержек Insertion не действуют.
    const Bytes params = {7, 104, 7, 104};
    c                  = delay({kXgOn, xg_effect(3, 1, 0, {6, 0}), xg_effect(3, 1, 0x30, params), xg_effect(3, 1, 0x02, {5}), xg_effect(3, 1, 0x0c, {0})});
    CHECK(c.left == 4410 && c.right == 4410 && c.left_q14 == 16384 && c.center_q14 == 0);
    // Возврат - в уровнях, посыл в реверберацию - долей.
    c = delay({kXgOn, system, variation({32, 64, 127}, 0x56), send});
    CHECK(c.left_q14 == 8192 && c.reverb_q14 == 16384);
    // Cross Delay: слева - первый повтор, справа - второй, петля - полный круг.
    c = delay({kXgOn, variation({8, 0}), system, send});
    CHECK(c.left == 7717 && c.right == 15214 && c.loop == c.right && c.right_q14 == 12032);
    // GS: умолчание 340 мс, отрезки времени, макрос Pan Delay 1.
    c = delay({kGsOn, send});
    CHECK(c.center == 14994 && c.loop == 14994 && c.center_q14 == 13824 && c.left_q14 == 0 && c.feedback_q15 == 8192);
    CHECK(delay({kGsOn, gs_delay(0x52, 0x73), send}).center == 44100);
    CHECK(delay({kGsOn, gs_delay(0x52, 0x50), send}).center == 4410);
    c = delay({kGsOn, gs_delay(0x50, 4), send});
    CHECK(c.left * 2 == c.right && c.right == c.center && c.center_q14 == 0 && c.left_q14 > c.right_q14);
    // Дошло ли эхо до звука: нота короче 0.2 с молчит, повтор через 0.33 с - нет.
    CHECK(p.echo_level({kXgOn, system, {0xb0, 94, 127}}, 60) > p.echo_level({kXgOn}, 60) + 20.0);
}

// Нота на канале трекера, где играл прикрытый фильтр с бендом, с первой строки
// звучит со своим: чужой фильтр и бенд снимает одна команда.
void test_foreign_filter(Player& p) {
    Bytes track = {0, 0xb0, 74, 21, 0, 0xb0, 71, 117, 0, 0xe0, 0, 96, 0, 0xc0, 80};
    // Аккорд на все каналы трекера, снятие, четыре такта тишины, нота канала 1.
    for (uint8_t k = 0; k < SOUNDSINTH_MAX_CHANNELS; ++k)
        track.insert(track.end(), {0, 0x90, static_cast<uint8_t>(36 + k), 100});
    for (uint8_t k = 0; k < SOUNDSINTH_MAX_CHANNELS; ++k)
        track.insert(track.end(), {static_cast<uint8_t>(k == 0 ? 96 : 0), 0x80, static_cast<uint8_t>(36 + k), 0});
    track.insert(track.end(), {0x8c, 0, 0x91, 72, 100, 96, 0x81, 72, 0, 0, 0xff, 0x2f, 0});
    Bytes file = {'M', 'T', 'h', 'd', 0, 0, 0, 6, 0, 0, 0, 1, 0, 96, 'M', 'T', 'r', 'k', 0, 0};
    file.push_back(static_cast<uint8_t>(track.size() >> 8));
    file.push_back(static_cast<uint8_t>(track.size()));
    file.insert(file.end(), track.begin(), track.end());

    memory::track_memory_reset_for_new_track(p.mem);
    io::MemoryByteSource src(file.data(), static_cast<uint32_t>(file.size()));
    model::Song song;
    const char* err = nullptr;
    CHECK(midi::load(src.as_byte_source(), static_cast<uint32_t>(file.size()), p.mem, p.bnk, song, &err, true));
    midi::replay_rewind();
    uint32_t row = 0, found = 0;
    while (const model::PatternCell* cells = midi::replay_next_row()) {
        for (uint32_t c = 0; row > 8 && c < SOUNDSINTH_MAX_CHANNELS; ++c) {
            if (cells[c].note != 72) continue;
            ++found;
            CHECK(cells[c].effect.type == model::Effect::SetChannelFilterNoBend);
            CHECK(cells[c].effect.param == midi::kChannelFilterOff);
        }
        ++row;
    }
    CHECK(found > 0);
}

// Тихая нота слышна: слабый удар линеен, а прикрытый фильтр канала оставляет
// основной тон.
void test_quiet_notes(Player& p) {
    std::printf("midi ext: quiet notes\n");
    CHECK_EQ(midi::cell_volume(12, 127, 127), 2);
    CHECK_EQ(midi::cell_volume(24, 127, 127), 5);
    CHECK_EQ(midi::cell_volume(47, 127, 127), midi::cell_volume(48, 127, 127));
    CHECK_EQ(midi::cell_volume(100, 127, 127), 40);
    CHECK_EQ(midi::cell_volume(12, 0, 127), 0);
    const double open = p.level({{0xc0, 26}}, 67), dark = p.level({{0xc0, 26}, {0xb0, 74, 0}}, 67);
    std::printf("  jazz guitar: open %.1f dB, CC74 0 %.1f dB\n", open, dark);
    CHECK(open - dark < 18.0);
    // Резонанс у прикрытого фильтра не выделяет октаву ноты.
    const double plain = p.level({{0xc0, 25}}, 81), ring = p.level({{0xc0, 25}, {0xb0, 74, 21}, {0xb0, 71, 117}}, 81);
    std::printf("  steel guitar: open %.1f dB, CC74 21 with CC71 117 %.1f dB\n", plain, ring);
    CHECK(ring < plain);
}

} // namespace

void run_midi_ext_tests() {
    std::ifstream in(kBankPath, std::ios::binary);
    if (!in) {
        std::printf("  SKIP: bank not found\n");
        return;
    }
    static Player p;
    p.blob.assign((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    CHECK(midi::bank::bank_open(p.blob.data(), static_cast<uint32_t>(p.blob.size()), p.bnk, nullptr));
    memory::track_memory_create(p.mem);
    test_banks(p);
    test_parts(p);
    test_timed_sysex(p);
    test_part_dump(p);
    test_shift_and_drums(p);
    test_tuning(p);
    test_pitch_envelope(p);
    test_filter(p);
    test_quiet_notes(p);
    test_foreign_filter(p);
    test_host_info(p);
    test_effect_blocks(p);
    memory::track_memory_destroy(p.mem);
}
