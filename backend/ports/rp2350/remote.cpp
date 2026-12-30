// SPDX-License-Identifier: MIT
#include "remote.h"

#include <cstdlib>
#include <cstring>
#include <new>

#include "ff.h"
#include "hardware/uart.h"

#include "platform/bluetooth.h"
#include "platform/compiler.h"
#include "platform/hot_path.h"
#include "platform/log.h"
#include "platform/log_rings.h"
#include "platform/mono_time.h"
#include "util/crc32.h"

#include "devices/hal/host_signals.h"
#include "devices/hal/z80_dos.h"
#include "devices/hid/keyboard.h"
#include "devices/hid/mouse.h"
#include "devices/storage/volumes.h"
#include "machine/nav/nav_page.h"

namespace rp2350 {
namespace {

constexpr uint32_t kLineMax       = 128;
constexpr uint32_t kKeyMs         = 100; // нажатие key без срока
constexpr uint32_t kTypeMs        = 80;  // знак type: столько нажат, столько отпущен
constexpr uint32_t kRowIdle       = 0xffffffffu;
constexpr uint8_t kNoKey          = 0xff;
constexpr uint32_t kNavVars       = 0x800; // N0: s_count, s_first, s_top, s_cur ПЗУ навигатора по 2 байта
constexpr uint32_t kNavGapUs      = 6000;
constexpr uint32_t kBlockGapUs    = 30000;    // fb: пауза внутри блока - обрыв
constexpr uint32_t kBlockFirstUs  = 300000;   // fb: первый байт блока после готовности
constexpr uint8_t kBlockGo        = 0x06;     // fb: готов к блоку - байт мимо журнала
constexpr uint32_t kQuietUs       = 20000;    // после обрыва: столько тишины - снова строки
constexpr uint32_t kBaudSwitchUs  = 500000;   // fbaud: ответ не ушёл за столько - переход всё равно
constexpr uint32_t kBaudSilenceUs = 10000000; // fbaud: столько без строк - назад на kLogUartBaud
constexpr uint32_t kBaudMin       = 9600;
constexpr uint32_t kBaudMax       = 4000000;

struct State {
    char line[kLineMax];
    uint32_t len;
    uint8_t rows[devices::hid::kKeyboardRows]; // нажатые клавиши, единица - нажата
    uint32_t release_at;                       // срок отпускания rows
    char text[kLineMax];                       // очередь type
    uint32_t text_len, text_pos;
    bool text_down;
    uint32_t line_at; // срок следующей строки вывода nav и fls
    uint32_t nav_row; // строка списка навигатора к выводу, kRowIdle - нет
};

static_assert(sizeof(State) <= kRemoteBytes, "the remote state fits its block");

// Файлы - только в конфигураторе: том, временный файл, сверка.
struct Files {
    FATFS fs[devices::storage::kVolumeCount]; // свой на том: общий увёл бы пути флешки на карту
    FIL fil;
    DIR dir;
    FILINFO info;
    bool open;    // fput открыл временный файл
    bool listing; // fls выводит каталог
    uint8_t vol;
    char path[96]; // настоящее имя; временное - с "~" в конце
    uint32_t size, got, crc, seq;
    uint32_t baud;      // скорость порта сейчас
    uint32_t baud_want; // fbaud ждёт ухода ответа; 0 - нет
    uint32_t baud_at;   // fbaud: срок перехода; иначе - последняя строка
    uint8_t block[kRemoteBlockBytes];
};
static_assert(sizeof(State) + sizeof(Files) <= kRemoteFilesBytes, "the remote file state fits its block");

State* s_st = nullptr;
Files* s_fs = nullptr; // только в конфигураторе
bool s_busy = false;   // клавиши нажаты, идёт набор или снимок

// Клавиши строк A8..A15, разряд 0 - первая.
constexpr const char* kKeys[devices::hid::kKeyboardRows][devices::hid::kKeyboardKeysPerRow] = {
    {"CS", "Z", "X", "C", "V"}, {"A", "S", "D", "F", "G"}, {"Q", "W", "E", "R", "T"},     {"1", "2", "3", "4", "5"},
    {"0", "9", "8", "7", "6"},  {"P", "O", "I", "U", "Y"}, {"ENTER", "L", "K", "J", "H"}, {"SPACE", "SS", "M", "N", "B"},
};

// Номер клавиши: строка * 8 + разряд; kNoKey - нет такой. Буквы - без учёта
// регистра.
uint8_t key_code(const char* name, uint32_t n) {
    for (uint8_t r = 0; r < devices::hid::kKeyboardRows; ++r) {
        for (uint8_t k = 0; k < devices::hid::kKeyboardKeysPerRow; ++k) {
            const char* t = kKeys[r][k];
            uint32_t i    = 0;
            while (i < n && t[i] != 0 && (name[i] >= 'a' && name[i] <= 'z' ? name[i] - ('a' - 'A') : name[i]) == t[i]) {
                ++i;
            }
            if (i == n && t[i] == 0) return static_cast<uint8_t>(r * 8u + k);
        }
    }
    return kNoKey;
}

void press(uint8_t code) {
    s_st->rows[code >> 3] = static_cast<uint8_t>(s_st->rows[code >> 3] | (1u << (code & 7u)));
}

void publish_keys() {
    devices::hid::keyboard_set_remote_rows(s_st->rows);
}

void release_all() {
    std::memset(s_st->rows, 0, sizeof(s_st->rows));
    publish_keys();
}

// key ИМЕНА [мс]: ИМЕНА через +.
void cmd_key(const char* arg) {
    const char* p = arg;
    std::memset(s_st->rows, 0, sizeof(s_st->rows));
    while (*p != 0 && *p != ' ') {
        const char* e = p;
        while (*e != 0 && *e != ' ' && *e != '+') {
            ++e;
        }
        const uint8_t code = key_code(p, static_cast<uint32_t>(e - p));
        if (code == kNoKey) {
            debug_logf("remote: unknown key %.*s\n", static_cast<int>(e - p), p);
            std::memset(s_st->rows, 0, sizeof(s_st->rows));
            return;
        }
        press(code);
        p = *e == '+' ? e + 1 : e;
    }
    uint32_t ms = 0;
    while (*p == ' ') {
        ++p;
    }
    while (*p >= '0' && *p <= '9') {
        ms = ms * 10u + static_cast<uint32_t>(*p++ - '0');
    }
    publish_keys();
    s_st->release_at = platform::mono_us() + (ms != 0 ? ms : kKeyMs) * 1000u;
    s_busy           = true;
}

// Знак type - клавиши: буква и цифра, заглавная - с CS, пробел - SPACE.
bool type_char(char c) {
    std::memset(s_st->rows, 0, sizeof(s_st->rows));
    if (c == ' ') {
        press(key_code("SPACE", 5));
        return true;
    }
    const bool upper   = c >= 'A' && c <= 'Z';
    const uint8_t code = key_code(&c, 1);
    if (code == kNoKey) return false;
    if (upper) press(key_code("CS", 2));
    press(code);
    return true;
}

// nav: заголовок, переменные ПЗУ и строки окна списка (по строке за виток).
void cmd_nav() {
    const uint8_t* const pg = devices::hal::z80_nav_page();
    if (pg == nullptr) {
        debug_log("remote: nav - no navigator memory\n");
        return;
    }
    namespace np = machine::nav::page;
    auto u16     = [pg](uint32_t at) { return static_cast<unsigned>(pg[at] | pg[at + 1] << 8); };
    char title[np::kTitleBytes + 1];
    std::memcpy(title, pg + np::kTitle, np::kTitleBytes);
    title[np::kTitleBytes] = 0;
    debug_logf("remote: nav level %u count %u first %u | rom count %u first %u top %u cur %u | %s\n", pg[np::kLevel], u16(np::kCount), u16(np::kFirst),
               u16(kNavVars), u16(kNavVars + 2), u16(kNavVars + 4), u16(kNavVars + 6), title);
    s_st->nav_row = 0;
    s_st->line_at = platform::mono_us();
    s_busy        = true;
}

// Путь тома: "0:/путь" или "1:/путь"; vol - "sd" или "usb".
bool vol_of(const char* w, uint32_t n, uint8_t& vol) {
    if (n == 2 && std::strncmp(w, "sd", 2) == 0) {
        vol = devices::storage::kVolumeCard;
    } else if (n == 3 && std::strncmp(w, "usb", 3) == 0) {
        vol = devices::storage::kVolumeUsb;
    } else {
        return false;
    }
    return devices::storage::volume_attach(vol, &s_fs->fs[vol]);
}

void full_path(char* out, uint32_t cap, uint8_t vol, const char* path, const char* tail) {
    std::strncpy(out, devices::storage::volume_prefix(vol), cap);
    std::strncat(out, path, cap - std::strlen(out) - 1u);
    std::strncat(out, tail, cap - std::strlen(out) - 1u);
}

// Слово командной строки: начало и длина; p - за словом и пробелами.
uint32_t word(const char*& p, const char*& w) {
    while (*p == ' ') {
        ++p;
    }
    w = p;
    while (*p != 0 && *p != ' ') {
        ++p;
    }
    const auto n = static_cast<uint32_t>(p - w);
    while (*p == ' ') {
        ++p;
    }
    return n;
}

uint32_t number(const char* p, uint32_t base) {
    uint32_t v = 0;
    for (;; ++p) {
        const char c = *p;
        const int d  = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : 99;
        if (d >= static_cast<int>(base)) return v;
        v = v * base + static_cast<uint32_t>(d);
    }
}

// fput том путь размер: временный файл "путь~".
void cmd_fput(const char* p) {
    const char *w, *path;
    const uint32_t n = word(p, w);
    const uint32_t m = word(p, path);
    if (s_fs->open) f_close(&s_fs->fil);
    s_fs->open = false;
    if (!vol_of(w, n, s_fs->vol) || m == 0 || m >= sizeof(s_fs->path)) {
        debug_log("remote: fput fail volume or path\n");
        return;
    }
    std::memcpy(s_fs->path, path, m);
    s_fs->path[m] = 0;
    s_fs->size    = number(p, 10);
    s_fs->got = s_fs->seq = 0;
    s_fs->crc             = util::kCrc32Init;
    char full[4 + sizeof(s_fs->path)];
    full_path(full, sizeof(full), s_fs->vol, s_fs->path, "~");
    const FRESULT r = f_open(&s_fs->fil, full, FA_CREATE_ALWAYS | FA_WRITE);
    s_fs->open      = r == FR_OK;
    debug_logf("remote: fput %s %d\n", s_fs->open ? "ok" : "fail", static_cast<int>(r));
}

// Принятое до kQuietUs тишины - прочь: хвост оборванного блока не должен
// стать строками команд.
void drain_quiet() {
    uint32_t last = platform::mono_us();
    while (platform::mono_us() - last < kQuietUs) {
        if (uart_is_readable(uart0)) {
            (void)uart_getc(uart0);
            last = platform::mono_us();
        }
    }
}

// n байт блока из порта. Плотным циклом: FIFO приёма - 32 байта, на 921600
// бод это 0.35 мс, а виток USB бывает длиннее. Поэтому ПК шлёт блок только
// после kBlockGo: он уходит прямо в порт, когда цикл уже ждёт. Пауза
// kBlockGapUs (до первого байта - kBlockFirstUs) - обрыв.
uint32_t receive_block(uint32_t n) {
    uint32_t got = 0, last = platform::mono_us();
    uart_putc_raw(uart0, static_cast<char>(kBlockGo));
    while (got < n) {
        if (uart_is_readable(uart0)) {
            s_fs->block[got++] = static_cast<uint8_t>(uart_getc(uart0));
            last               = platform::mono_us();
        } else if (platform::mono_us() - last > (got == 0 ? kBlockFirstUs : kBlockGapUs)) {
            break;
        }
    }
    return got;
}

// fb номер длина crc: за строкой - блок. Принимается всегда, иначе его
// байты пошли бы командами; повтор прошлого номера - снова ok.
void cmd_fb(const char* p) {
    const char *w, *l, *c;
    word(p, w);
    word(p, l);
    word(p, c);
    const uint32_t seq = number(w, 10), n = number(l, 10);
    if (n == 0 || n > kRemoteBlockBytes) {
        drain_quiet();
        debug_logf("remote: fb %u bad length\n", static_cast<unsigned>(seq));
        return;
    }
    if (receive_block(n) != n) {
        drain_quiet();
        debug_logf("remote: fb %u bad short\n", static_cast<unsigned>(seq));
        return;
    }
    if (!s_fs->open) {
        debug_log("remote: fb fail not open\n");
        return;
    }
    if (seq + 1u == s_fs->seq) {
        debug_logf("remote: fb %u ok\n", static_cast<unsigned>(seq));
        return;
    }
    if (seq != s_fs->seq || (util::crc32(s_fs->block, n) ^ 0xffffffffu) != number(c, 16)) {
        debug_logf("remote: fb %u bad\n", static_cast<unsigned>(seq));
        return;
    }
    UINT put = 0;
    if (f_write(&s_fs->fil, s_fs->block, n, &put) != FR_OK || put != n) {
        debug_logf("remote: fb %u fail write\n", static_cast<unsigned>(seq));
        return;
    }
    s_fs->crc  = util::crc32_update(s_fs->crc, s_fs->block, n);
    s_fs->got += n;
    ++s_fs->seq;
    debug_logf("remote: fb %u ok\n", static_cast<unsigned>(seq));
}

// fbaud бод: ответ - на прежней скорости, переход - в step(), когда он ушёл.
void cmd_fbaud(const char* p) {
    const uint32_t baud = number(p, 10);
    if (baud < kBaudMin || baud > kBaudMax) {
        debug_log("remote: fbaud fail rate\n");
        return;
    }
    debug_logf("remote: fbaud %u\n", static_cast<unsigned>(baud));
    s_fs->baud_want = baud;
    s_fs->baud_at   = platform::mono_us() + kBaudSwitchUs;
    s_busy          = true;
}

void baud_set(uint32_t baud, uint32_t now) {
    uart_set_baudrate(uart0, baud);
    s_fs->baud    = baud;
    s_fs->baud_at = now;
}

// fend crc: длина и CRC всего файла сходятся - временный файл на место.
void cmd_fend(const char* p) {
    const char* w;
    word(p, w);
    if (!s_fs->open) {
        debug_log("remote: fend fail not open\n");
        return;
    }
    s_fs->open      = false;
    const bool same = f_close(&s_fs->fil) == FR_OK && s_fs->got == s_fs->size && (s_fs->crc ^ 0xffffffffu) == number(w, 16);
    char tmp[4 + sizeof(s_fs->path)], full[4 + sizeof(s_fs->path)];
    full_path(tmp, sizeof(tmp), s_fs->vol, s_fs->path, "~");
    full_path(full, sizeof(full), s_fs->vol, s_fs->path, "");
    if (!same) {
        f_unlink(tmp);
        debug_logf("remote: fend fail size %u of %u or crc\n", static_cast<unsigned>(s_fs->got), static_cast<unsigned>(s_fs->size));
        return;
    }
    f_unlink(full);
    const FRESULT r = f_rename(tmp, full);
    debug_logf("remote: fend %s %d\n", r == FR_OK ? "ok" : "fail", static_cast<int>(r));
}

// fdel том путь.
void cmd_fdel(const char* p) {
    const char *w, *path;
    const uint32_t n = word(p, w);
    word(p, path);
    uint8_t vol = 0;
    char full[4 + sizeof(s_fs->path)];
    if (!vol_of(w, n, vol)) {
        debug_log("remote: fdel fail volume\n");
        return;
    }
    full_path(full, sizeof(full), vol, path, "");
    debug_logf("remote: fdel %d\n", static_cast<int>(f_unlink(full)));
}

// fls том каталог: имена и размеры, по строке за виток.
void cmd_fls(const char* p) {
    const char *w, *path;
    const uint32_t n = word(p, w);
    word(p, path);
    char full[4 + sizeof(s_fs->path)];
    if (s_fs->listing) f_closedir(&s_fs->dir);
    s_fs->listing = false;
    if (!vol_of(w, n, s_fs->vol)) {
        debug_log("remote: fls fail volume\n");
        return;
    }
    full_path(full, sizeof(full), s_fs->vol, *path != 0 ? path : "/", "");
    s_fs->listing = f_opendir(&s_fs->dir, full) == FR_OK;
    if (!s_fs->listing) debug_log("remote: fls fail open\n");
    s_st->line_at = platform::mono_us();
    s_busy        = s_fs->listing;
}

// mouse DX DY WHEEL - прямо в счётчики Kempston, мимо отчётов HID.
void cmd_mouse(char* arg) {
    int8_t v[3]{};
    for (int8_t& x : v) {
        x = static_cast<int8_t>(std::strtol(arg, &arg, 10));
    }
    devices::hid::mouse_move(v[0], v[1]);
    devices::hid::mouse_wheel(v[2]);
    debug_logf("remote: mouse, port 0x%02X\n", devices::hid::mouse_page()[devices::hid::kMouseHiButtons]);
}

SOUNDSINTH_NOINLINE void run_line() {
    char* l      = s_st->line;
    l[s_st->len] = 0;
    char* arg    = l;
    while (*arg != 0 && *arg != ' ') {
        ++arg;
    }
    const uint32_t n = static_cast<uint32_t>(arg - l);
    while (*arg == ' ') {
        ++arg;
    }
    auto is = [&](const char* w) { return std::strlen(w) == n && std::strncmp(l, w, n) == 0; };
    if (n == 0) return;
    if (is("ping")) {
        debug_log("remote: pong\n");
    } else if (is("key")) {
        cmd_key(arg);
    } else if (is("type")) {
        const uint32_t len = static_cast<uint32_t>(std::strlen(arg));
        std::memcpy(s_st->text, arg, len);
        s_st->text_len   = len;
        s_st->text_pos   = 0;
        s_st->text_down  = false;
        s_st->release_at = platform::mono_us();
        s_busy           = true;
    } else if (is("mouse")) {
        cmd_mouse(arg);
    } else if (is("nmi")) {
        devices::hal::host_nmi_request();
        debug_log("remote: nmi\n");
    } else if (is("reset")) {
        devices::hal::host_reset_request();
        debug_log("remote: reset\n");
    } else if (is("bt")) {
        // off - перед прошивкой: адаптер сброшен и молчит до перезапуска.
        if (std::strcmp(arg, "off") == 0) {
            debug_log(platform::bt_shut_down() ? "remote: bt off\n" : "remote: bt closing, ask again\n");
        } else {
            debug_log(platform::bt_search() ? "remote: bt search\n" : "remote: bt no adapter or busy\n");
        }
    } else if (is("nav")) {
        cmd_nav();
    } else if (is("config")) {
        devices::hal::host_configurator_request();
        debug_log("remote: config\n");
    } else if (is("reboot")) {
        devices::hal::host_hard_reset_request();
        debug_log("remote: reboot\n");
    } else if (s_fs != nullptr && is("fput")) {
        cmd_fput(arg);
    } else if (s_fs != nullptr && is("fb")) {
        cmd_fb(arg);
    } else if (s_fs != nullptr && is("fbaud")) {
        cmd_fbaud(arg);
    } else if (s_fs != nullptr && is("fend")) {
        cmd_fend(arg);
    } else if (s_fs != nullptr && is("fdel")) {
        cmd_fdel(arg);
    } else if (s_fs != nullptr && is("fls")) {
        cmd_fls(arg);
    } else {
        debug_logf("remote: unknown command %s\n", l);
    }
}

void receive() {
    while (uart_is_readable(uart0)) {
        const char c = static_cast<char>(uart_getc(uart0));
        if (c == '\r' || c == '\n') {
            const bool any = s_st->len != 0;
            run_line();
            // От конца команды: запись на флешку бывает дольше kBaudSilenceUs.
            if (any && s_fs != nullptr && s_fs->baud_want == 0) s_fs->baud_at = platform::mono_us();
            s_st->len = 0;
        } else if (s_st->len + 1u < kLineMax) {
            s_st->line[s_st->len++] = c;
        }
    }
}

// Срок клавиш, следующий знак набора, строка снимка.
SOUNDSINTH_NOINLINE void step(uint32_t now) {
    bool busy = false;
    if (s_st->text_pos < s_st->text_len || s_st->text_down) {
        busy = true;
        if (static_cast<int32_t>(now - s_st->release_at) >= 0) {
            if (s_st->text_down) {
                release_all();
                s_st->text_down = false;
            } else if (type_char(s_st->text[s_st->text_pos++])) {
                publish_keys();
                s_st->text_down = true;
            }
            s_st->release_at = now + kTypeMs * 1000u;
        }
    } else {
        for (const uint8_t r : s_st->rows) {
            busy = busy || r != 0;
        }
        if (busy && static_cast<int32_t>(now - s_st->release_at) >= 0) {
            release_all();
            busy = false;
        }
    }
    if (s_st->nav_row != kRowIdle) {
        busy = true;
        if (static_cast<int32_t>(now - s_st->line_at) >= 0) {
            namespace np             = machine::nav::page;
            const uint8_t* const row = devices::hal::z80_nav_page() + np::kRows + s_st->nav_row * np::kRowBytes;
            if (row[1] != 0) {
                debug_logf("remote: nav row %2u %02x %.*s\n", static_cast<unsigned>(s_st->nav_row), row[0], static_cast<int>(np::kRowText), row + 1);
            }
            s_st->line_at = now + kNavGapUs;
            if (++s_st->nav_row >= np::kRowCount || row[1] == 0) {
                s_st->nav_row = kRowIdle;
                debug_log("remote: nav end\n");
            }
        }
    }
    if (s_fs != nullptr && s_fs->baud_want != 0) {
        busy = true;
        // Ответ ушёл: кольцо журнала пусто и передатчик стоит.
        const bool sent = !platform::log_pending() && (uart_get_hw(uart0)->fr & UART_UARTFR_BUSY_BITS) == 0;
        if (sent || static_cast<int32_t>(now - s_fs->baud_at) >= 0) {
            baud_set(s_fs->baud_want, now);
            s_fs->baud_want = 0;
        }
    }
    if (s_fs != nullptr && s_fs->listing) {
        busy = true;
        if (static_cast<int32_t>(now - s_st->line_at) >= 0) {
            if (f_readdir(&s_fs->dir, &s_fs->info) != FR_OK || s_fs->info.fname[0] == 0) {
                f_closedir(&s_fs->dir);
                s_fs->listing = false;
                debug_log("remote: fls end\n");
            } else {
                debug_logf("remote: fls %s %lu %s\n", (s_fs->info.fattrib & AM_DIR) != 0 ? "d" : "f", static_cast<unsigned long>(s_fs->info.fsize),
                           s_fs->info.fname);
            }
            s_st->line_at = now + kNavGapUs;
        }
    }
    s_busy = busy;
}

} // namespace

void remote_init(uint8_t* mem, bool files) {
    debug_logf("boot: remote commands on UART0 RX: %s%s\n", mem != nullptr ? "ready" : "NO MEMORY", files ? ", files" : "");
    if (mem == nullptr) return;
    s_st          = new (mem) State{};
    s_st->nav_row = kRowIdle;
    if (files) {
        s_fs       = new (mem + sizeof(State)) Files{};
        s_fs->baud = kLogUartBaud;
    }
}

namespace {

// Медленный путь: строка с порта, набор, снимок, скорость журнала.
SOUNDSINTH_NOINLINE void serve() {
    if (uart_is_readable(uart0)) receive();
    if (s_busy) step(platform::mono_us());
    // Захват на ПК пропал на чужой скорости - журнал назад на свою.
    if (s_fs != nullptr && s_fs->baud != kLogUartBaud && s_fs->baud_want == 0) {
        const uint32_t now = platform::mono_us();
        if (now - s_fs->baud_at > kBaudSilenceUs) {
            baud_set(kLogUartBaud, now);
            debug_logf("remote: fbaud back %u, no lines\n", static_cast<unsigned>(kLogUartBaud));
        }
    }
}
} // namespace

// Виток Core1 зовёт без условия: проверка - в SRAM, остальное - во флеше.
void SOUNDSINTH_HOT_PATH(remote_poll)() {
    if (s_st == nullptr || !(uart_is_readable(uart0) || s_busy || s_fs != nullptr)) return;
    serve();
}

} // namespace rp2350
