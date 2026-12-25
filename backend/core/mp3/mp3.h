// SPDX-License-Identifier: MIT
#pragma once

// Поток MP3: MPEG-1, 2 и 2.5 Layer III, декодер minimp3.
//
// Файл целиком в памяти не держится. Кольцо в PSRAM пополняет основной
// поток Core1 кусками с шины, рендер на Core0 переносит байты из кольца в
// окно и декодирует его по кадру. У каждого счётчика кольца один писатель:
// fed_ пишет Core1, taken_ - Core0.
//
// Буферы декодера - в арене трека, на стек рендера они не ложатся:
// состояние, рабочий буфер кадра, кадр PCM и окно входа.
//
// Выход 44100 Гц. Файл другой частоты пересчитывается линейной
// интерполяцией, у 44100 отсчёты идут как есть. Моно - в оба канала.

#include <atomic>
#include <cstdint>

#include "minimp3.h"

#include "core/sample_rate.h"

namespace soundsinth::mp3 {

inline constexpr uint32_t kRate = kSampleRateHz;
// Шаг интерполяции по отсчётам файла, Q16.
inline constexpr uint32_t kQ16Shift = 16;
inline constexpr uint32_t kOne      = 1u << kQ16Shift;
// Кольцо: около 25 с при 320 кбит/с. Степень двойки.
inline constexpr uint32_t kRingBytes = 1u << 20;
static_assert((kRingBytes & (kRingBytes - 1u)) == 0, "the ring size is a power of two");
// Окно входа декодера: кадр до 2304 байт (свободный битрейт) и заголовок
// следующего за ним.
inline constexpr uint32_t kWindowBytes = 4096;

// Заголовок кадра Layer III.
struct Header {
    uint32_t hz      = 0;
    uint32_t kbps    = 0;
    uint32_t bytes   = 0; // длина кадра с заполнением
    uint16_t samples = 0; // отсчётов на канал в кадре
    uint8_t channels = 0;
    bool mpeg1       = false;
    bool crc         = false;
};

// Заголовок Layer III с известным битрейтом. false - не он.
bool parse_header(const uint8_t* h, Header& out);

// Первые байты файла: тег ID3v2 или заголовок кадра Layer III.
bool sniff(const uint8_t* head, uint32_t bytes);

// Длина тега ID3v2 в начале файла по 10 байтам заголовка; 0 - тега нет.
uint32_t id3_bytes(const uint8_t* head);
// Флаги заголовка тега ID3v2 (байт 5).
inline constexpr uint8_t kId3Unsync    = 0x80u;
inline constexpr uint8_t kId3ExtHeader = 0x40u;
inline constexpr uint8_t kId3Footer    = 0x10u;
// Число syncsafe ID3v2: четыре байта по 7 разрядов.
inline uint32_t syncsafe(const uint8_t* p) {
    return static_cast<uint32_t>(p[0] & 0x7fu) << 21 | static_cast<uint32_t>(p[1] & 0x7fu) << 14 | static_cast<uint32_t>(p[2] & 0x7fu) << 7 | (p[3] & 0x7fu);
}

// Длина в кадрах выхода по первому кадру файла: число кадров из заголовка
// Xing, Info или VBRI, без него - по битрейту и длине звука в байтах.
uint32_t frames_from_header(const uint8_t* frame, uint32_t bytes, const Header& h, uint32_t audio_bytes);

class Stream {
public:
    // Память под буферы декодера - в арене, выравнивание 8.
    static uint32_t work_bytes();
    // ring - kRingBytes в PSRAM, work - work_bytes(). Звук - байты файла
    // [start, end).
    void open(uint8_t* ring, void* work, uint32_t start, uint32_t end);

    // --- Core1: пополнение ---
    // Смещение в файле, с которого читать дальше, и сколько байт можно
    // положить подряд, не больше max. 0 - кольцо полно или файл кончился.
    uint32_t feed_room(uint32_t max, uint32_t& file_offset, uint8_t*& dst) const;
    void feed_commit(uint32_t n);
    bool feed_done() const { return fed_.load(std::memory_order_relaxed) == end_ - start_; }
    // Байт в кольце, ещё не взятых декодером.
    uint32_t buffered() const;
    const uint8_t* ring() const { return ring_; }

    // --- Core0: звук ---
    // Прибавить n кадров к сумме шины (Q24.8). false - файл доигран.
    bool render_add(int32_t* mix_l, int32_t* mix_r, uint32_t n);
    // Вперёд на n кадров по заголовкам, без декодирования; сколько пройдено.
    // Дальше того, что уже в кольце, не уходит.
    uint32_t skip(uint32_t n);
    uint32_t channels() const { return channels_; }
    // Кадров выхода, отыгранных тишиной: кольцо не успело.
    uint32_t starved() const { return starved_; }
    uint32_t frames_decoded() const { return decoded_; }

private:
    enum class Got : uint8_t { Frame, Starved, Ended };
    void fill_window();
    bool last_bytes() const;
    bool window_ready();
    void consume(int frame_bytes);
    Got decode();
    Got advance();
    uint32_t copy_run(int32_t* mix_l, int32_t* mix_r, uint32_t n);

    uint8_t* ring_  = nullptr;
    uint32_t start_ = 0;
    uint32_t end_   = 0;
    std::atomic<uint32_t> fed_{0};   // байт положено в кольцо, пишет Core1
    std::atomic<uint32_t> taken_{0}; // байт взято в окно, пишет Core0

    mp3dec_t* dec_             = nullptr;
    mp3dec_scratch_t* scratch_ = nullptr;
    int16_t* pcm_              = nullptr; // кадр: до 1152 отсчётов на канал
    uint8_t* window_           = nullptr;
    uint32_t win_len_          = 0;
    uint32_t pcm_len_          = 0; // отсчётов на канал в кадре
    uint32_t pcm_at_           = 0; // следующий отсчёт кадра
    uint32_t channels_         = 2;
    uint32_t step_             = kOne; // шаг по отсчётам файла на кадр выхода, Q16
    uint32_t frac_             = 0;
    int32_t a_[2]{}; // соседние отсчёты файла под интерполяцию
    int32_t b_[2]{};
    bool ended_       = false;
    bool tail_        = false; // нулевой отсчёт за концом файла уже отдан
    uint32_t starved_ = 0;
    uint32_t decoded_ = 0;
};

} // namespace soundsinth::mp3
