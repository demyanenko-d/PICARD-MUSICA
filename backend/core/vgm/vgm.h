// SPDX-License-Identifier: MIT
#pragma once

// Плеер VGM: журнал записей в регистры чипов с паузами в отсчётах 44100 Гц -
// это же частота выхода, запись ложится ровно в свой отсчёт.
//
// Чипы - ядра платы, пара одинаковых - два экземпляра. OPL и OPL2 играет
// движок OPL3 в режиме совместимости: частота отсчётов та же (вход / 72 и
// вход / 288).
//
// ЦАП канала 6 YM2612 берёт отсчёты прямой записью в регистр 0x2A или из
// блоков данных журнала: по команде на отсчёт (0x8n, 0xE0) либо потоком с
// заданной частотой (0x90-0x95). Блоки не копируются.
//
// Чип отдаёт готовое стерео: каналы складываются в левую и правую сумму
// сразу за ядром по регистрам самого чипа (разряды выхода канала OPL3,
// стерео Game Gear, две стороны SAA1099), как на выводах микросхемы.
//
// Батч - до 64 отсчётов. Чипы считаются по очереди и делят одни буферы;
// каждый проходит команды батча заново и берёт свои. Очереди записей нет:
// серия любой длины в одном отсчёте проходит целиком.

#include <atomic>
#include <cstddef>
#include <cstdint>

#include "util/service.h"

#include "core/sample_rate.h"
#include "core/chips/sn_chip.h"
#include "core/vgm/vgm_format.h"

namespace soundsinth::vgm {

enum class Chip : uint8_t {
    Sn76489,
    Ay8910,
    Ym2203,
    Opl2,
    Opl3,
    Saa1099,
    Ym2612,
    Ym2413,
    Scc,
    Y8950,
    Ym2151,
    Ym2610,
    Ym2608,
    NesApu,
    Huc6280,
    Dmg,
    Okim6295,
    Okim6258,
    K054539,
    C140,
    X1010,
    Ga20,
    K053260,
    Vsu,
    WonderSwan,
    Rf5c68,
    Rf5c164,
    SegaPcm,
    C352,
    MultiPcm,
    Ymz280b,
    Pokey,
    Beeper,
    SteDma,
    PokeyHw, // POKEY ближе к чипу: SAP (поле 0xEC)
    NesCart, // звук картриджа NES: VRC6, MMC5, N163 (поле 0xF4)
    Sid      // один, два или три SID (поле 0xFC)
};

// Кусок образа памяти чипа из блока данных журнала: адрес в образе, длина,
// смещение данных в файле.
struct RomBlock {
    uint32_t start;
    uint32_t size;
    uint32_t file_offset;
    uint32_t total; // объявленная длина всего образа (у записей в память - 0)
    bool second;    // образ второго чипа пары
    uint8_t type;   // вид блока данных: чей это образ
};

// Блоки данных журнала, читаются на месте. Банки отсчётов потоков - блоки
// видов 0x00-0x3F (0 - ЦАП YM2612, 4 - OKIM6258 и другие), банк вида -
// его блоки подряд в порядке встречи; блоки сверх kPcm в банки не входят, в
// коллекции их до 150 на файл.
// Образы памяти сэмплов (ADPCM чипов Y8950, YM2610 и YM2608, PCM-чипов) -
// блоки видов 0x80-0xBF, и записи в память чипа (0xC0-0xFF: DMC NES и
// другие); блоки сверх kRom в образ не входят, в коллекции их до 81 на файл.
struct Blocks {
    static constexpr uint32_t kPcm = 160;
    static constexpr uint32_t kRom = 96;
    struct Pcm {
        uint32_t file_offset;
        uint32_t size_type; // длина - младшие 24 разряда, вид - старшие 8
        uint32_t size() const { return size_type & 0xffffffu; }
        uint8_t type() const { return static_cast<uint8_t>(size_type >> 24); }
    };
    // Место чтения банка: последний блок и его начало в банке.
    // Недавние куски образа одного чипа: попадание - любой из kWays, новый
    // найденный встаёт на место самого старого.
    struct RomCursor {
        static constexpr uint32_t kWays = 4;
        uint32_t at[kWays]              = {};
        uint32_t next                   = 0;
    };
    struct PcmCursor {
        uint32_t index = 0;
        uint32_t base  = 0;
    };
    const uint8_t* data = nullptr; // файл
    void* spare         = nullptr; // память под готовые таблицы чипов (spare_want)
    size_t spare_bytes  = 0;
    uint32_t pcm_count  = 0;
    Pcm pcm[kPcm]{};
    uint32_t rom_count = 0;
    RomBlock rom[kRom]{};
    void pcm_add(uint8_t type, uint32_t file_offset, uint32_t size);
    // Длина банка вида type.
    uint32_t pcm_bytes(uint8_t type) const;
    // Блок id банка вида type: начало в банке и длина. false - нет такого.
    bool pcm_block(uint8_t type, uint32_t id, uint32_t& from, uint32_t& size) const;
    void rom_add(const RomBlock& block);
    // Байт образа вида type по адресу addr; поздний кусок перекрывает
    // ранний, вне образа - ноль. last - последний найденный кусок: чтение
    // идёт подряд.
    uint8_t rom_byte(uint8_t type, bool second, uint32_t addr, uint32_t& last) const;
    // Длина образа вида type: объявленная в блоке, иначе наибольший конец
    // уже найденных кусков.
    uint32_t rom_extent(uint8_t type, bool second) const;
    // Кусок образа с адресом addr; nullptr - нет такого.
    const RomBlock* rom_find(uint8_t type, bool second, uint32_t addr, uint32_t& last) const;
    // То же с несколькими недавними кусками (RomCursor): голоса одного чипа
    // читают из разных кусков вперемешку. Виды от 0xC0 - как с одним.
    const RomBlock* rom_find(uint8_t type, bool second, uint32_t addr, RomCursor& cur) const;
    uint8_t rom_byte(uint8_t type, bool second, uint32_t addr, RomCursor& cur) const;
    // Отсчёт банка вида type; за концом банка - середина шкалы.
    uint8_t pcm_byte(uint8_t type, uint32_t pos, PcmCursor& cur) const;
};

inline constexpr uint32_t kMaxChips = 8;
// Отсчёт журнала идёт на выход один к одному.
inline constexpr uint32_t kRate = fmt::kLogRate;
static_assert(kRate == kSampleRateHz, "the player outputs log samples one to one");
inline constexpr uint8_t kAyAcb  = 0;
inline constexpr uint8_t kAyAbc  = 1;
inline constexpr uint8_t kAyMono = 2;

struct ChipSpec {
    Chip kind;
    bool second;    // второй чип пары
    uint8_t cmd;    // команда записи в первый порт чипа
    bool variant;   // вариант чипа по виду: разряд 31 частоты (список - parse_chips), YM2149 у AY, всегда у YM2203
    uint32_t clock; // вход чипа, Гц
    chips::SnVariant sn;
    uint8_t id = 0; // номер чипа в формате VGM
    // Громкость чипа в файле, 0x100 - единица: основная по виду чипа,
    // делённая на число одинаковых, поправка из дополнительного заголовка,
    // общая нормировка набора и усиление заголовка - как считает VGMPlay.
    // ssg_volume - часть SSG у YM2203.
    uint16_t volume     = 0x100;
    uint16_t ssg_volume = 0;
    // Раскладка каналов AY8910 по сторонам (config::AyStereo): 0 ACB, 1 ABC,
    // 2 моно. У файла VGM - моно, ZX Spectrum от MSX по заголовку не
    // отличить; модули ZX ставят раскладку настройки (set_ay_layout).
    uint8_t layout = kAyMono;
    // Признаки чипа из заголовка (байт или слово, смещение - по виду чипа); 0 - нет.
    uint32_t flags = 0;
    // Вторая команда чипа (банк регистров, ОЗУ, стерео Game Gear), без неё -
    // cmd; route - какой байт команды разрядом 7 выбирает чип пары.
    uint8_t alt   = 0;
    uint8_t route = 0;
    // Чип журнала эмулятора, заведённый заранее (разряд 31 частоты у бипера и
    // DMA STE): есть, даже если журнал ему пока не пишет; виден хосту, когда
    // зазвучал (Player::shown).
    bool standby = false;
};
// ChipSpec::route: разряд 7 не смотреть, разряд 7 первого или второго байта.
inline constexpr uint8_t kRouteNone = 0;
inline constexpr uint8_t kRouteA    = 1;
inline constexpr uint8_t kRouteB    = 2;

struct Info {
    uint32_t version       = 0; // 0x151 - версия 1.51
    uint32_t data_start    = 0;
    uint32_t loop_start    = 0; // 0 - петли нет
    uint32_t total_samples = 0;
    uint32_t loop_samples  = 0;
    uint32_t fade_samples  = 0; // затухание в конце из журнала проекта; 0 - нет
    uint32_t rate          = 0; // частота кадров записи, Гц (поле 0x24 с 1.01); 0 - не указана
    // Поправки числа повторов петли: множитель в 1/16 и вычитаемая база.
    uint8_t loop_modifier = 0x10;
    int8_t loop_base      = 0;
    uint32_t count        = 0;
    ChipSpec chips[kMaxChips];
    // Первый чип заголовка, которого плеер не играет; nullptr - играет все.
    const char* unsupported = nullptr;
};

const char* chip_name(Chip kind);
// Обозначение микросхемы с разновидностью: YM3812 у OPL2, YM2149 у AY с
// уровнями YM, YM3438, VRC7, YM2610B по признаку ym.
const char* part_name(const ChipSpec& chip);

// Образ ПЗУ ритм-сэмплов YM2608, 8192 байта, живёт дольше плееров; nullptr
// (так с запуска) - образа нет, ритм YM2608 молчит.
inline constexpr uint32_t kRhythmRomBytes = 0x2000;
void set_rhythm_rom(const uint8_t* rom);

// Заголовок файла. false - не VGM или обрезан.
bool parse(const uint8_t* data, uint32_t size, Info& out);

// Строка тега GD3 в out, не длиннее cap - 1: index 0 - трек, 2 - игра, 4 -
// система, 6 - автор (нечётные - то же по-японски). Символ вне ASCII - '?'.
// false - тега или строки нет.
bool gd3_text(const uint8_t* data, uint32_t size, uint32_t index, char* out, uint32_t cap);
// Строка тега GD3 как в файле: начало (UTF-16LE) и длина в символах без
// нуля. false - тега или строки нет.
bool gd3_field(const uint8_t* data, uint32_t size, uint32_t index, const uint8_t** text, uint32_t* units);

struct Unit; // чип плеера: общая часть, за ней ядро вида

// Подача журнала по ходу игры: more дописывает в out (не больше cap байт)
// команды очередного куска и пишет в samples его длину в отсчётах; 0 байт
// и 0 отсчётов - журнал кончился.
struct Feed {
    void* self                                                                  = nullptr;
    uint32_t (*more)(void* self, uint8_t* out, uint32_t cap, uint32_t* samples) = nullptr;
};

class Player {
public:
    // Память чипов и общих буферов для набора info.
    static size_t memory_need(const Info& info);
    // Память чипов, которую место арены не вмещает (ОЗУ сэмплов RF5C68 и
    // RF5C164 - по 64 КБ): у платы - PSRAM. Ноль - не нужна.
    static size_t ram_need(const Info& info);
    // Память ram_need() для следующего open(); без неё такие чипы молчат.
    void set_chip_ram(uint8_t* ram, size_t bytes) {
        ram_       = ram;
        ram_bytes_ = bytes;
    }
    // Память сверх memory_need(), с которой чипы считаются быстрее; дают
    // сколько есть, до open().
    static size_t spare_want(const Info& info);
    void set_spare(void* mem, size_t bytes) {
        blocks_.spare       = mem;
        blocks_.spare_bytes = bytes;
    }
    // data - файл целиком, живёт дольше плеера. mem - память чипов, не
    // меньше memory_need(). loops - сколько раз играть петлю, 0 - без конца.
    // false - не VGM, в файле нет играемых чипов или памяти мало. Чип
    // заголовка, которому журнал ни разу не пишет, не заводится, кроме
    // заведённых заранее; service -
    // обслуживание шины на время прохода по журналу.
    bool open(const uint8_t* data, uint32_t size, void* mem, size_t mem_bytes, uint32_t loops, util::ServiceFn service = nullptr, void* user = nullptr);
    // Журнал, который дописывается по ходу: buf - заголовок и начальные
    // записи (used байт, по ним заводятся чипы), cap - весь буфер. Перед
    // батчем feed дописывает куски, пока их не хватит на батч; прочитанное
    // сдвигается к началу данных. Тег GD3 - до начала данных.
    bool open_feed(uint8_t* buf, uint32_t used, uint32_t cap, const Feed& feed, void* mem, size_t mem_bytes);
    // Журнал, который ещё грузится: data - весь журнал длиной size, готовы
    // первые *ready байт (растёт, пишет загрузчик). Чипы - все из заголовка:
    // по неполному журналу не узнать, кому он не пишет. У границы готового
    // журнал ждёт: чипы доигрывают записанное, курсор стоит.
    bool open_loading(const uint8_t* data, uint32_t size, const std::atomic<uint32_t>* ready, void* mem, size_t mem_bytes, uint32_t loops);
    // Батчей, на которых журнал ждал загрузки.
    uint32_t starved() const { return starved_; }
    // Раскладка каналов AY8910 и SSG YM2203 для следующего open()
    // (ChipSpec::layout).
    void set_ay_layout(uint8_t layout) { ay_layout_ = layout; }
    // Прибавить n отсчётов к сумме шины (Q24.8). false - журнал кончился:
    // дальше чипы доигрывают то, что в них записано.
    bool render_add(int32_t* mix_l, int32_t* mix_r, uint32_t n);
    // Перемотка вперёд на n отсчётов: записи журнала доходят до чипов без
    // счёта звука. Время чипов стоит - огибающие и фазы за пропущенное не
    // идут, взятые ноты начинают звучать с места остановки.
    void skip(uint32_t n);

    const Info& info() const { return info_; }
    // Длина журнала, который дописывался по ходу игры; рендер её не читает.
    void set_total_samples(uint32_t samples) { info_.total_samples = samples; }
    const uint8_t* data() const { return data_; }
    bool tag(uint32_t index, char* out, uint32_t cap) const { return gd3_text(data_, size_, index, out, cap); }
    bool tag_field(uint32_t index, const uint8_t** text, uint32_t* units) const { return gd3_field(data_, size_, index, text, units); }
    // Длина с повторами петли в отсчётах; 0 - без конца.
    uint32_t total_frames() const;
    // Голосов слышно сейчас, сумма по чипам: канал FM с несущим громче
    // -48 дБ, канал PSG с уровнем не ноль, канал ADPCM, играющий сэмпл.
    uint32_t heard() const;
    // Чип i показывать хосту: не заведён заранее или уже зазвучал.
    bool shown(uint32_t i) const;
    // Журнал оборван на команде, длины которой плеер не знает.
    bool broken() const { return cursor_.broken; }
    // Кусков счёта с открытия: чип со своим run считается кусками между
    // записями, меняющими звук; минимум - кусок на батч из 64 отсчётов на
    // каждый такой чип.
    uint32_t fm_pieces() const { return fm_pieces_; }

private:
    // Место в журнале: смещение команды, остаток паузы, сыгранные петли,
    // место чтения в банке отсчётов ЦАП.
    struct Cursor {
        uint32_t pos   = 0;
        uint32_t wait  = 0;
        uint32_t loops = 0;
        uint32_t pcm   = 0;
        bool ended     = false;
        bool broken    = false;
    };
    bool setup(void* mem, size_t mem_bytes);
    void batch(int32_t* mix_l, int32_t* mix_r, uint32_t n, bool skip);
    void fill(uint32_t n);
    void scan(Cursor& c, uint32_t n, Unit& u, bool skip);
    void log_units() const;

    const uint8_t* data_ = nullptr;
    uint32_t size_       = 0;
    Info info_{};
    Cursor cursor_{};
    uint32_t loops_     = 0;
    uint32_t fm_pieces_ = 0;
    uint32_t unit_us_[kMaxChips]{};
    uint32_t frames_ = 0; // отрендерено с открытия, для строки раз в 5 с
    Blocks blocks_{};
    Blocks::PcmCursor pcm_cursor_{}; // отсчёты ЦАП YM2612 из банка (0x8n)
    Unit* units_[kMaxChips]{};
    uint8_t ay_layout_ = kAyMono;
    uint8_t* ram_      = nullptr;
    size_t ram_bytes_  = 0;
    // Подача: буфер, его размер и отсчётов впереди в уже поданном.
    Feed feed_{};
    uint8_t* feed_buf_ = nullptr;
    uint32_t feed_cap_ = 0;
    uint32_t ahead_    = 0;
    // Загрузка по ходу: сколько журнала готово, снимок на батч и число
    // батчей с ожиданием.
    const std::atomic<uint32_t>* ready_ = nullptr;
    uint32_t limit_                     = 0;
    uint32_t starved_                   = 0;
    bool stalled_                       = false;
};

} // namespace soundsinth::vgm
