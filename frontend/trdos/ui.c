/*
 * ui.c - экран плеера.
 *
 * Дека распаковывается из пререндера один раз, дальше рисуются только
 * поля, и только когда значение изменилось. Анимация (строка инфо, строка
 * чипов, VU, спектр) идёт от ui_update, его зовут на каждом круге главного
 * цикла; рисует он не чаще раза в кадр.
 */

/* Код файла - в странице интерфейса: снаружи его зовут переходники под
   именами без суффикса _b, здесь - реализации. */
#define ui_init ui_init_b
#define ui_update ui_update_b
#define ui_draw_path ui_draw_path_b
#define ui_draw_entry ui_draw_entry_b
#define ui_entry_attr ui_entry_attr_b
#define ui_scroll_list ui_scroll_list_b
#define ui_set_file ui_set_file_b
#define ui_set_repeat ui_set_repeat_b
#define ui_flash ui_flash_b
#define ui_alarm ui_alarm_b
#define ui_help ui_help_b
#define ui_volume ui_volume_b
#define ui_board ui_board_b
#define ui_scrollbar ui_scrollbar_b
#define ui_plate_counts ui_plate_counts_b
#define ui_plate_pos ui_plate_pos_b
#define ui_plate_read ui_plate_read_b
#define ui_scroll_at ui_scroll_at_b
#define ui_letter ui_letter_b
#define plat_track_meta plat_track_meta_b

#include <stddef.h>
#include <string.h>
#include "ui.h"
#include "m3u.h"
#include "mouse.h"
#include "../common/bus_client.h"
#include "obj/track_meta.h"

extern const u8 ui_deck[];      /* экран 6912 байт, PackBits */
extern const u8 ui_seg7[];      /* 0-9 : /, по 15 байт: строки 1..15 */
extern const u8 ui_font35[];    /* знаки 3x5 по 5 байт */
/* Коды шрифта 3x5 - номера знаков в шрифте: 0..9, двоеточие, косая, пробел, буквы. */
enum { F35_COLON = 10, F35_SLASH, F35_SPACE, F35_C, F35_D, F35_E, F35_F, F35_H, F35_I, F35_L, F35_P, F35_R, F35_S, F35_U };
extern const u8 ui_repeat[];    /* 4 значка 16x8, по 16 байт */
extern const u8 fw_font[];    /* по строкам: [строка 1..7 - 1][код] */

/* Текст 6x8 поверх с пикселя ui6_x строки знакомест ui6_row;
   адрес байта знакоместа col строки пикселей y. */
extern u8 ui6_x, ui6_row, ui6_max;
void ui_puts6(const char *s);
u8 *scr(u8 col, u8 y);
/* Строка браузера из ui6_buf - n символов, знакоместа 1..30. */
extern char ui6_buf[UI_PATH_CHARS];
extern u8 ui6_ext;              /* ui_line6 рисует и колонку 36..39 */
void ui_line6(u8 row, u8 n);
void ui_chips_shift(char c, u8 mask);
/* Строка списка: точки и цвет знакомест 1..30 со строки src в dst. */
void row_copy(u8 dst, u8 src);
/* ui_frame из прерывания, со страницей интерфейса. */
void ui_frame_isr(void);
void ui_frame(void);

/* Строка инфо - буфер 74 x 7 точек. */
void dots_init(void);
void dots_clear(void);
void dots_draw(u8 off);
void dots_hscroll(u8 column);
void dots_lift(void);
void dots_enter(u8 off);
void dots_put(u8 col, u8 bits);
void spec_tick(void);
void vu_tick(void);

#define ATTR(row, col) (*(u8 *)(0x5800u + (u16)(row) * 32u + (col)))

/* Атрибуты: бумага голубая панели, чернила чёрные. */
#define A_PANEL     0x28
#define A_CPU_HOT   0x2A        /* красные чернила, CPU >= 90% */
#define A_LAMP_OFF  0x10        /* бумага красная */
#define A_LAMP_ON   0x20        /* бумага зелёная */
#define A_PLAYING   0x30        /* чёрным по жёлтому */
#define A_CURSOR    0x07        /* белым по чёрному */
#define A_CURSOR_PLAYING 0x06   /* жёлтым по чёрному */
#define A_VERSION   A_CURSOR    /* номера версий под лампой */
#define A_DIR       0x29        /* каталог и образ TRD/SCL: синим по голубому */
#define A_DECK      0x38        /* кнопки: чёрные чернила по белой бумаге */
#define A_RED       0x3A        /* горящая кнопка - чернила цветом */
#define A_GREEN     0x3C
#define A_YELLOW    0x3E

/* Кнопки деки, строка 7: два знакоместа с col; горящая - цветные чернила. */
#define BTN_ROW     7
#define BTN_PREV    6
#define BTN_STOP    8
#define BTN_PLAY    10
#define BTN_FWD     12
#define BTN_REPEAT  15
#define FLASH_FRAMES 7          /* 0.14 с */

/* Поля деки. */
#define STATUS_X    2
/* Строка режимов: громкость, AUTO, повтор - левее часов. */
#define VOL_COL     9           /* громкость x = 73..89, AUTO x = 92..106 */
#define REPEAT_COL  15          /* значок до x = 133: правый край по R, как динамик по L */
#define CLOCK_COL   17          /* 11 знакомест: мм:сс/мм:сс */
#define CPU_COL     12
#define CPU_LABEL_ROW 1         /* подпись CPU: знакоместа 10..12, красная при >= 90% */
#define CPU_LABEL_COL 10
#define LAMP_ROW    7           /* лампа связи с платой */
#define LAMP_COL    1
#define VERSION_COL 28          /* версии плеера и платы: x = 224..255, y = 50..54 */
#define VERSION_Y   50
#define VERSION_BYTES 4
#define CH_COL      15
#define BAR_X       138         /* прогресс: x = 138..220, y = 19..20 */
#define BAR_W       83
/* VU (рамка x = 79..128, L от 102 влево, R от 105 вправо) и спектр (полосы
   x = 2 + 4i, y = 9..31) рисуются из прерывания кадра. */
#define CHIP_ROW    3           /* строка чипов: x = 72..221; место и ширина - и в ui6.s */
#define CHIP_COL    9
#define CHIP_COLS   19
#define CHIP_TEXT_MAX 25        /* символов на экране */
#define CHIP_STEP_FRAMES 5      /* сдвиг строки чипов на пиксель */
#define CHIP_HOLD_FRAMES 100    /* стоит, когда начало у левого края */
#define CHIP_GAP    5           /* пробелов между концом и началом */
#define TYPE_ROW    6

/* Номер плеера: пункт PLAYER строки сведений и надпись на деке. */
#define UI_VERSION  "0.7"

/* Маска точки x в байте. */
static const u8 s_dot[8] = {0x80, 0x40, 0x20, 0x10, 0x08, 0x04, 0x02, 0x01};

/* Браузер: текст с x = 8, атрибут столбцов 1..30 - рамка панели не
   перекрашивается. */
#define LIST_COL    1
#define LIST_COLS   30
#define PATH_ROW    9
#define LIST_ROW    10

/* Высокая память 0xB7C0..0xBAFF: метаданные трека и состояние анимации.
   Буфер и таблицы точек - 0xBB00..0xBB67. */
#define TAGS        6           /* 0x10..0x14; 0x17 и 0x18 - одно место */
#define TAG_SLOT_PROGRAM 5      /* место 0x17 (программа) и 0x18 (где модуль чипа) */
_Static_assert(TAG_SLOT_PROGRAM == TRACK_TEXT_TAGS && TAGS == TRACK_TEXT_TAGS + 1, "text tags, then the program slot");
#define TAG_LEN     80
#define CHIPS       8
typedef struct {
    u8   tag_len[TAGS];
    char tag[TAGS][TAG_LEN];
    char chip[CHIPS][12];       /* имя, ноль в конце; число - перед именем */
    u8   chip_cnt[CHIPS];
    u8   params[16];
    u8   params_len;
    u8   klass;
    u8   spec_h[16], spec_peak[16], spec_hold[16];
    u8   vu[2];
    char text[64];              /* строка инфо, собранная из чисел */
    char chips[64];             /* строка чипов */
    u8   ver[2];                /* версия формата BCD: младший байт, старший */
} HiRam;
extern HiRam ui_hi;            /* 0xB7C0, адрес задан в dots.s */
/* dots.s берёт поля спектра по смещениям, а хвост HiRam с 0xBAE0 - под
   максимумы с платы и переменные спектра. */
_Static_assert(offsetof(HiRam, spec_h) == 608 && offsetof(HiRam, spec_peak) == 624 && offsetof(HiRam, spec_hold) == 640 &&
                   offsetof(HiRam, vu) == 656,
               "dots.s spectrum and VU offsets");
_Static_assert(sizeof(HiRam) <= 0xBAE0 - 0xB7C0, "HiRam runs into the tail used by dots.s");
#define HI (&ui_hi)
/* Строки массивов HiRam - только через эти указатели: SDCC 4.5 собирает
   HI->tag[slot][i] с переменным i в запись по одному адресу. */
#define TAG(slot)  ((char *)HI->tag + (u16)(slot) * TAG_LEN)
#define CHIP(slot) ((char *)HI->chip + (u16)(slot) * 12u)

/* Строки 1..7 знакоместа row, столбцы col..col+n-1; keep - биты первого
   байта, которые остаются (рамка на x = 0). Строка 0 у шрифта пустая. */
static void clear6(u8 row, u8 col, u8 n, u8 keep)
{
    u8 line, k;
    arrow_off((u8)(row * 8u), 8);
    for (line = 1; line < 8; ++line) {
        u8 *p = scr(col, (u8)(row * 8u + line));
        *p &= keep;
        for (k = 1; k < n; ++k) p[k] = 0;
    }
}

static void text6(u8 x, u8 row, const char *s, u8 max)
{
    ui6_x = x;
    ui6_row = row;
    ui6_max = max;
    ui_puts6(s);
}

static void draw_volume(void);

/* Деку из ui_deck на экран. PackBits: n < 0x80 - n + 1 байт как есть,
   иначе следующий байт n - 0x7F раз; до конца атрибутов, 0x5B00. */
static void unpack_deck(void) __naked
{
    __asm
    ld   hl, #_ui_deck
    ld   de, #0x4000
00001$:
    ld   a, (hl)
    inc  hl
    cp   #0x80
    jr   nc, 00002$
    ld   c, a
    ld   b, #0
    inc  bc
    ldir
    jr   00004$
00002$:
    sub  #0x7F
    ld   b, a
    ld   a, (hl)
    inc  hl
00003$:
    ld   (de), a
    inc  de
    djnz 00003$
00004$:
    ld   a, d
    cp   #0x5B
    jr   c, 00001$
    ret
    __endasm;
}

/* Под строку FILE (имя и размер), её пока нет; без вызова SDCC код всё
   равно кладёт в образ, поэтому выключено. */
#ifdef UI_FILE_LINE
/* Число в строку без нулей впереди; возвращает конец. Цифры вычитанием:
   32-битное деление SDCC тянет из библиотеки 332 байта. */
static const u32 s_pow10[] = {1000000000ul, 100000000ul, 10000000ul, 1000000ul, 100000ul, 10000ul, 1000ul, 100ul, 10ul};

static char *put_u32(char *d, u32 v)
{
    const u32 *p;
    char c;
    bool_t lead = TRUE;
    for (p = s_pow10; p != s_pow10 + sizeof(s_pow10) / sizeof(s_pow10[0]); ++p) {
        for (c = '0'; v >= *p; ++c) v -= *p;
        if (c != '0' || !lead) { *d++ = c; lead = FALSE; }
    }
    *d++ = (char)('0' + (u8)v);
    return d;
}
#endif

/* BCD u32 младшими цифрами вперёд (метаданные) - в строку без нулей впереди. */
static char *put_bcd(char *d, const u8 *p)
{
    u8 i = 8;
    bool_t lead = TRUE;
    while (i--) {
        u8 dg = (u8)((p[i >> 1] >> ((i & 1) ? 4 : 0)) & 0x0F);
        if (dg || !lead || i == 0) { *d++ = (char)('0' + dg); lead = FALSE; }
    }
    return d;
}

static char *put_str(char *d, const char *s)
{
    while (*s) *d++ = *s++;
    return d;
}

/* -- Поля деки -- */

static void seg7(u8 col, u8 glyph)
{
    /* y = 1..7 - знакоместо 0, 8..15 - знакоместо 1: внутри знакоместа
       строка ниже - на 256 дальше, адрес считается дважды, а не 15 раз. */
    const u8 *g = ui_seg7 + (u16)glyph * 15u;
    u8 *p = scr(col, 1);
    u8 y;
    arrow_off(1, 15);
    for (y = 1; y < 16; ++y) {
        *p = *g++;
        p = y == 7 ? scr(col, 8) : p + 256;
    }
}

/* Две цифры числа 0..99 в g[0], g[1]: вычитанием - деление на 10 у SDCC
   стоит вызова библиотеки. */
static void digits2(u8 *g, u8 v)
{
    u8 t = 0;
    while (v >= 10) {
        v -= 10;
        ++t;
    }
    g[0] = t;
    g[1] = v;
}

/* Пара цифр 3x5 одним байтом в знакоместе col, y = 10..14 (низ строки 1). */
static void pair4(u8 col, u8 v)
{
    const u8 *hi, *lo;
    u8 r, d[2];
    u8 *p;
    arrow_off(10, 5);
    if (v > 99) v = 99;
    digits2(d, v);
    hi = ui_font35 + (u16)d[0] * 5u;
    lo = ui_font35 + (u16)d[1] * 5u;
    p = scr(col, 10);
    for (r = 0; r < 5; ++r, p += 256) *p = (u8)((hi[r] & 0xF0) | (lo[r] & 0x0F));
}

/* -- Плашка браузера: чёрная полоса y = 65..71 --
 *
 * Знаки 3x5 на y = 66..70, по два в байт, белым: бумага сквозь чернила,
 * байт - инверсия глифов. Слева каталоги и файлы, справа место курсора.
 * Пишутся только байты, где пара знаков сменилась: шаг курсора - обычно
 * один байт. Знакоместа половин - в ui6.s. */
#define PLATE_L_CHARS 24        /* и в ui6.s */
#define PLATE_R_CHARS 12

/* Знаки плашки, что на экране, вывод пар и число в цифры. */
extern u8 plate_want[PLATE_L_CHARS + PLATE_R_CHARS], plate_have[PLATE_L_CHARS + PLATE_R_CHARS];
void plate_put_left(void);
void plate_put_right(void);
u8 *plate_dec(u16 v, u8 *d);

static u8 *plate_word(u8 *d, u16 v, const u8 *word, u8 len)
{
    d = plate_dec(v, d);
    *d++ = F35_SPACE;
    memcpy(d, word, len);
    /* Одна штука - без S. */
    return d + len - (v == 1 ? 1 : 0);
}

void ui_plate_counts(u16 dirs, u16 files)
{
    static const u8 s_dirs[] = {F35_D, F35_I, F35_R, F35_S};
    static const u8 s_files[] = {F35_F, F35_I, F35_L, F35_E, F35_S};
    u8 *d = plate_want;
    if (dirs) d = plate_word(d, dirs, s_dirs, sizeof(s_dirs));
    if (dirs && files) { *d++ = F35_SPACE; *d++ = F35_SPACE; }
    if (files) d = plate_word(d, files, s_files, sizeof(s_files));
    memset(d, F35_SPACE, (u8)(plate_want + PLATE_L_CHARS - d));
    arrow_off(66, 5);
    plate_put_left();
}

/* k знаков n - в правую половину, вправо: пробелы впереди. */
static void plate_right(const u8 *n, u8 k)
{
    memset(plate_want + PLATE_L_CHARS, F35_SPACE, (u8)(PLATE_R_CHARS - k));
    memcpy(plate_want + PLATE_L_CHARS + PLATE_R_CHARS - k, n, k);
    arrow_off(66, 5);
    plate_put_right();
}

void ui_plate_pos(u16 pos, u16 total)
{
    u8 n[PLATE_R_CHARS], *d = n;
    if (pos) {
        d = plate_dec(pos, d);
        *d++ = F35_SLASH;
        d = plate_dec(total, d);
    }
    plate_right(n, (u8)(d - n));
}

void ui_plate_read(u16 count)
{
    u8 n[5];
    plate_right(n, (u8)(plate_dec(count, n) - n));
}

/* мм:сс/мм:сс; неизвестная длительность - 00:00. Рисуются только
   сменившиеся знаки: за секунду обычно один. */
static u8 s_clock_glyph[11] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};

static void draw_clock(u8 pm, u8 ps, u8 dm, u8 ds)
{
    u8 g[11], i;
    digits2(g, pm); g[2] = 10;
    digits2(g + 3, ps); g[5] = 11;
    digits2(g + 6, dm); g[8] = 10;
    digits2(g + 9, ds);
    for (i = 0; i < 11; ++i) {
        if (g[i] == s_clock_glyph[i]) continue;
        s_clock_glyph[i] = g[i];
        seg7((u8)(CLOCK_COL + i), g[i]);
    }
}

/* Прогресс: до solid - сплошь, до dotted - через пиксель. Полоса байтами,
   а не по пикселю: знакоместо - первые s точек сплошные, первые d -
   штриховка по нечётным x (0x55: знакоместо начинается с
   чётного x). Строки 19 и 20 - в одном знакоместе, вторая на 256 дальше.
   Края полосы (x 136..137 и 221..223) не трогаются. */
#define BAR_BYTES ((BAR_X + BAR_W - 1) / 8 - BAR_X / 8 + 1)
/* Биты края в первом и последнем байте полосы, которые остаются. */
#define BAR_KEEP_FIRST ((u8)~(0xFFu >> (BAR_X & 7)))
#define BAR_KEEP_LAST  ((u8)(0xFFu >> ((BAR_X + BAR_W - 1) % 8 + 1)))
static const u8 s_lead[9] = {0x00, 0x80, 0xC0, 0xE0, 0xF0, 0xF8, 0xFC, 0xFE, 0xFF};

static void draw_bar(u8 solid, u8 dotted)
{
    u8 *p = scr(BAR_X / 8, 19);
    u8 sb = (u8)(solid + (BAR_X & 7)), db = (u8)(dotted + (BAR_X & 7)), lo = 0, c;
    arrow_off(19, 2);
    for (c = 0; c < BAR_BYTES; ++c, lo += 8, ++p) {
        u8 s = sb > lo ? (u8)(sb - lo) : 0, d = db > lo ? (u8)(db - lo) : 0, keep, b;
        if (s > 8) s = 8;
        if (d > 8) d = 8;
        keep = c == 0 ? BAR_KEEP_FIRST : c == BAR_BYTES - 1 ? BAR_KEEP_LAST : 0;
        b = (u8)((s_lead[s] | (s_lead[d] & 0x55)) & (u8)~keep);
        p[0] = (u8)((p[0] & keep) | b);
        p[256] = (u8)((p[256] & keep) | b);
    }
}

/* a * span / b по битам span (span < 128): семь шагов удвоения с
   вычитанием. a не больше b, b меньше 0x8000 - остаток меньше b и его
   удвоение влезает в 16 бит. Остаток - в s_frac_rem. */
static u16 s_frac_rem;

static u8 frac7(u16 a, u16 b, u8 span)
{
    u8 bit, q = 0;
    u16 rem = 0;
    for (bit = 0x40; bit; bit >>= 1) {
        q <<= 1;
        rem <<= 1;
        if (rem >= b) { rem -= b; ++q; }
        if (span & bit) {
            rem += a;
            if (rem >= b) { rem -= b; ++q; }
        }
    }
    s_frac_rem = rem;
    return q;
}

/* a * BAR_W / b; a не больше b, при b = 0 ноль; от 0x8000 оба делятся на 2. */
static u8 bar_frac(u16 a, u16 b)
{
    if (!b) return 0;
    if (a > b) a = b;
    while (b & 0x8000u) { a >>= 1; b >>= 1; }
    return frac7(a, b, BAR_W);
}

static void btn(u8 col, u8 attr)
{
    ATTR(BTN_ROW, col) = attr;
    ATTR(BTN_ROW, col + 1) = attr;
}

/* Статус деки: первые четыре - BUS_STATE_*, ST_BLANK - погасшая PAUSE. */
enum { ST_LOAD, ST_PLAY, ST_END, ST_ERROR, ST_STOP, ST_PAUSE, ST_BLANK, ST_COUNT };
_Static_assert(ST_LOAD == BUS_STATE_LOADING && ST_PLAY == BUS_STATE_PLAYING && ST_END == BUS_STATE_ENDED && ST_ERROR == BUS_STATE_FAILED,
               "the first statuses are the bus states");
static const char *const s_status_text[ST_COUNT] = {"LOAD", "PLAY", "END", "ERROR", "STOP", "PAUSE", ""};
/* Кнопки STOP и PLAY: играть нечего - STOP красная; грузится и пауза - PLAY
   жёлтая, играет - зелёная. */
static const u8 s_status_btn[ST_COUNT][2] = {
    {A_DECK, A_YELLOW}, {A_DECK, A_GREEN}, {A_RED, A_DECK}, {A_RED, A_DECK},
    {A_RED, A_DECK},    {A_DECK, A_YELLOW}, {A_DECK, A_YELLOW},
};

static void draw_status(u8 st)
{
    clear6(0, 0, 4, 0x80);
    text6(STATUS_X, 0, s_status_text[st], 5);
    btn(BTN_STOP, s_status_btn[st][0]);
    btn(BTN_PLAY, s_status_btn[st][1]);
}

/* Строка типа: подпись слева, справа формат и размер файла. Размер -
   шесть знаков вплотную к правому краю, четыре под число и два под
   единицу (" 450KB", "1.25MB", "11.5MB"); формат - вправо до знака перед
   ним: с размером не скачет. Подписи байты 0..18, формату с размером
   19..27. */
#define FORMAT_COL  19
#define SIZE_X      186
#define FORMAT_END  (SIZE_X - 6)
static char s_size_text[7];
static char s_fmt[5];           /* метка формата: с платы или расширение файла */
static bool_t s_fmt_board;      /* s_fmt прислала плата (кадр 0x1B) */

static void draw_tail(void)
{
    u8 n = 0;
    while (s_fmt[n]) ++n;
    while (n && s_fmt[n - 1u] == ' ') --n;
    clear6(TYPE_ROW, FORMAT_COL, 28 - FORMAT_COL, 0);
    text6((u8)(FORMAT_END - n * 6u), TYPE_ROW, s_fmt, n);
    text6(SIZE_X, TYPE_ROW, s_size_text, 6);
}

/* Формат: до n (не больше 4) символов s или до нуля. */
static void set_format(const char *s, u8 n)
{
    u8 i;
    for (i = 0; i < n && s[i]; ++i) s_fmt[i] = s[i];
    s_fmt[i] = 0;
}

static void type_line(const char *s)
{
    clear6(TYPE_ROW, 0, FORMAT_COL, 0x80);
    text6(2, TYPE_ROW, s, (FORMAT_COL * 8 - 2) / 6);
}

/* -- Строка инфо: пункты по кругу, пустые пропускаются -- */

enum { IT_TITLE, IT_AUTHOR, IT_GAME, IT_SYSTEM, IT_DATE, IT_PROGRAM, IT_FORMAT, IT_CHIPS, IT_FILE, IT_COUNT,
       IT_BOARD = IT_COUNT, IT_PLAYER, IT_KEYS, IT_ALARM, IT_VOLUME, IT_AUTO };
_Static_assert(IT_TITLE == 0 && IT_PROGRAM == TAG_SLOT_PROGRAM, "tag items index the tag slots");

static const char *const s_labels[] = {
    "TITLE", "AUTHOR", "GAME", "SYSTEM", "DATE", "PROGRAM", "FORMAT", "CHIPS", "FILE",
    "BOARD TYPE", "PLAYER", "HOTKEY", "ERROR", "VOLUME", "AUTO VOLUME",
};

/* Клавиши по одной на пункт: [Спектрум] [USB], общая - одна. HELP
   первой в круге. */
static const char *const s_keys[] = {
    "HELP [H]",
    "PLAY, PAUSE ON PLAYING [ENTER] [FIRE]",
    "PARENT FOLDER [CS+0] [BACKSPACE]",
    "NEXT TRACK [SPACE] [FIRE2]",
    "PREVIOUS TRACK, AFTER 3 S RESTART [B]",
    "STOP [CS+SPACE] [ESC]",
    "FORWARD [F] [FIRE3]",
    "REPEAT MODE [M] [FIRE4]",
    "VOLUME [V], THEN UP/DOWN, AUTO VOLUME LEFT/RIGHT",
    "JUMP TO NAME [SS+LETTER]",
    "UP/DOWN [CS+7/CS+6] [Q/A] [UP/DOWN]",
    "PAGE UP/DOWN [CS+5/CS+8] [O/P] [LEFT/RIGHT]",
    "MOUSE: CLICK A ROW, CLICK AGAIN TO OPEN, WHEEL",
};
#define KEYS_N (sizeof(s_keys) / sizeof(s_keys[0]))

/* Круг до первого файла - PLAYER, BOARD, клавиши по одной; первым PLAYER:
   ui_init зовётся до опроса платы, и BOARD показал бы NO BOARD, пока она не
   опрошена. */
static u8 s_item = IT_KEYS;
static u8 s_key = KEYS_N - 1;   /* клавиша пункта IT_KEYS */
static const char *s_text;      /* текст пункта */
static u8 s_text_len;
static u8 s_ci, s_gk;           /* символ и столбец глифа следующего столбца точек */
static u8 s_in, s_out;          /* шагов подъёма: въезд и уход */
static volatile bool_t s_paused;    /* главный цикл готовит пункт */
static volatile bool_t s_need_next; /* пункт кончился, нужен следующий */
static u16 s_shifts;            /* сдвигов влево: хвост длинного пункта */
/* Справка по H: HELP_PENDING - строка ждёт ухода пункта, HELP_SHOWN - на
   экране. Прерванный пункт и клавиша круга - чтобы круг пошёл дальше с них. */
enum { HELP_OFF, HELP_PENDING, HELP_SHOWN };
static u8 s_help, s_help_key, s_help_next, s_resume, s_resume_key; /* с нуля: без начальных значений */
static u8 s_lift;               /* кадров на ряд подъёма: у справки 1 */
static u16 s_timer;
static u8 s_acc;                /* кадров с прошлого шага */

static const char *s_alarm;
u8 ui_vol = UI_VOL_MAX;
bool_t ui_vol_auto;
static bool_t s_vol_none;       /* плата громкость не умеет */
static const char *s_file;     /* играющий файл; 0 - ещё не запускали */
const char *ui_title;
static u8 s_seq;                /* bus_track_seq, по которому собраны метаданные */

/* Следующий столбец точек: биты 0..6 - строки шрифта 1..7. Пробел - 3
   столбца, символ - 5 и зазор. */
static u8 next_column(void)
{
    u8 c, w, r, bits = 0;
    const u8 *g;
    if (s_ci >= s_text_len) return 0;
    c = (u8)s_text[s_ci];
    w = c == ' ' ? 3 : 6;
    if (s_gk < 5 && c != ' ') {
        const u8 m = (u8)(0x80u >> s_gk);
        g = fw_font + 6 * 256 + c;
        for (r = 0; r < 7; ++r, g -= 256) {
            bits <<= 1;
            if (*g & m) bits |= 1;
        }
    }
    if (++s_gk >= w) { s_gk = 0; ++s_ci; }
    return bits;
}

static u16 text_cols(void)
{
    u8 i;
    u16 n = 0;
    for (i = 0; i < s_text_len; ++i) n += s_text[i] == ' ' ? 3u : 6u;
    return n;
}

/* Шаги громкости: доля амплитуды и децибелы. */
static const char *const s_vol_text[UI_VOL_MAX] = {
    "5%  -26 DB", "10%  -20 DB", "20%  -14 DB", "35%  -9 DB", "50%  -6 DB", "70%  -3 DB", "100%  0 DB",
};

/* Подписи параметров трека (тип 0x02): MIDI, трекер, MP3. */
static const char *const s_params_mid[] = {" TRK ", " PPQ ", " BPM", 0};
static const char *const s_params_trk[] = {" CH SPD ", " ", " BPM ", " POS", 0};
static const char *const s_params_mp3[] = {" KBPS ", " HZ", 0}; /* каналы - только MONO */

/* Строка 0x19: чипы с частотами и частота кадров, готовым текстом с платы. */
static char s_chip_line[64];
static u8 s_chip_line_len;

/* Метка формата и версия (если есть): "YM 5", "PT3 3.7", "VGM 1.71". */
static char *put_format(char *d)
{
    u8 i;
    if (s_fmt_board)
        for (i = 0; s_fmt[i]; ++i) *d++ = s_fmt[i];
    if (HI->ver[1] || HI->ver[0]) {
        *d++ = ' ';
        if (HI->ver[1] >> 4) *d++ = (char)('0' + (HI->ver[1] >> 4));
        *d++ = (char)('0' + (HI->ver[1] & 0x0F));
        if (HI->ver[0]) {
            *d++ = '.';
            *d++ = (char)('0' + (HI->ver[0] >> 4));
            if (HI->ver[0] & 0x0F) *d++ = (char)('0' + (HI->ver[0] & 0x0F));
        }
    }
    return d;
}

/* Текст пункта; FALSE - пункт пустой. */
static bool_t item_text(u8 it)
{
    char *d = HI->text;
    s_text = HI->text;
    switch (it) {
    case IT_BOARD:
        d = put_str(d, "\x0f ");
        d = put_str(d, bus_board_found ? bus_board_name : "NO BOARD");
        break;
    case IT_PLAYER:
        d = put_str(d, "\x0e UGLY PLAYER " UI_VERSION);
        break;
    case IT_KEYS:
        d = put_str(d, s_keys[s_key]);
        break;
    case IT_ALARM:
        d = put_str(d, s_alarm);
        break;
    case IT_VOLUME:
        d = put_str(d, s_vol_none ? "NOT SUPPORTED" : s_vol_text[ui_vol - 1u]);
        break;
    case IT_AUTO:
        d = put_str(d, ui_vol_auto ? "ON" : "OFF");
        break;
    case IT_FORMAT: {
        /* Метка и версия формата у всей музыки; у трекера, .mid и MP3 за
           ними числа BCD по 4 байта, за каждым подпись. */
        const char *const *f = HI->klass == TRACK_CLASS_MIDI ? s_params_mid : HI->klass == TRACK_CLASS_AUDIO ? s_params_mp3 : s_params_trk;
        const u8 *p = HI->params;
        d = put_format(d);
        if (d == HI->text) return FALSE;
        if (HI->klass == TRACK_CLASS_CHIP || HI->params_len < 12) break;
        d = put_str(d, "  ");
        for (; *f; ++f, p += 4) {
            d = put_bcd(d, p);
            d = put_str(d, *f);
        }
        /* Третье число MP3 - каналы: стерео не пишется, у одного - MONO. */
        if (HI->klass == TRACK_CLASS_AUDIO && p[0] == 1 && !p[1] && !p[2] && !p[3]) d = put_str(d, " MONO");
        break;
    }
    case IT_CHIPS:
        /* Чипы с частотами и частота кадров - строка 0x19 с платы. */
        s_text = s_chip_line;
        s_text_len = s_chip_line_len;
        return (bool_t)(s_text_len > 1);
    case IT_FILE:
        /* Имя без размера: трек на экране вместо браузера. */
        if (!s_file) return FALSE;
        d = put_str(d, s_file);
        break;
    default:
        if (it == IT_TITLE && ui_title) {
            d = put_str(d, ui_title);
            break;
        }
        /* Пустые и односимвольные теги - мимо круга. */
        s_text = TAG(it);
        s_text_len = HI->tag_len[it];
        while (s_text_len && s_text[s_text_len - 1] == ' ') --s_text_len;
        return (bool_t)(s_text_len > 1);
    }
    *d = 0;
    s_text_len = (u8)(d - HI->text);
    /* BOARD и PLAYER - заглавными. */
    if (it == IT_BOARD) {
        for (d = HI->text; *d; ++d) *d = (char)ASCII_UPPER(*d);
    }
    return TRUE;
}

/* Пункт поднимается снизу (ряд точек за LIFT_FRAMES кадров) и стоит:
   короткий 5 секунд, длинный 3. Хвост длинного въезжает справа (точка за 2
   кадра), потом 3 секунды. Уходит пункт вверх, так же по ряду. */
#define DOTS_COLS   74
#define LIFT_FRAMES 3
#define ITEM_HOLD_SHORT 250     /* кадров стоит короткий пункт: 5 с */
#define ITEM_HOLD_LONG  150     /* длинный и хвост длинного: 3 с */

static void start_item(u8 it)
{
    u16 cols;
    u8 col;
    s_paused = TRUE;
    s_item = it;
    item_text(it);
    s_ci = 0;
    s_gk = 0;
    /* Видимая часть - в буфер сразу: подъём рисует её рядами. */
    dots_clear();
    for (col = 0; col < DOTS_COLS; ++col) dots_put(col, next_column());
    cols = text_cols();
    s_in = 7;
    s_out = 7;
    s_shifts = cols > DOTS_COLS ? cols - DOTS_COLS : 0;
    s_timer = cols > DOTS_COLS ? ITEM_HOLD_LONG : ITEM_HOLD_SHORT;
    s_lift = s_help == HELP_SHOWN || it == IT_VOLUME || it == IT_AUTO ? 1 : LIFT_FRAMES;
    s_acc = s_lift - 1;         /* первый ряд - в следующем кадре */
    s_need_next = FALSE;
    s_paused = FALSE;
    /* У MP3 (класс 4) на месте игры - альбом; у чипа (класс 3) на месте
       программы - где модуль нашёлся в файле (тип 0x18), у .mid - стандарт,
       на месте системы - банк. */
    type_line(it == IT_GAME && HI->klass == TRACK_CLASS_AUDIO    ? "ALBUM"
              : it == IT_PROGRAM && HI->klass == TRACK_CLASS_CHIP ? "FOUND"
              : it == IT_PROGRAM && HI->klass == TRACK_CLASS_MIDI ? "STANDARD"
              : it == IT_SYSTEM && HI->klass == TRACK_CLASS_MIDI  ? "BANK"
                                                                  : s_labels[it]);
}

/* Следующий непустой пункт круга. */
static void next_item(void)
{
    u8 it = s_item, n;
    s_paused = TRUE;            /* item_text меняет текст, который читает кадр */
    if (s_help == HELP_PENDING) {
        s_help = HELP_SHOWN;
        s_key = s_help_key;
        start_item(IT_KEYS);
        return;
    }
    if (s_help == HELP_SHOWN) {
        s_help = HELP_OFF;
        it = s_resume;
        s_key = s_resume_key;
    }
    if (s_alarm) { start_item(IT_ALARM); return; }
    /* Играть нечего: трек доиграл, не принят или ещё не запускался. */
    if (!s_file || !bus_session_started || bus_state == BUS_STATE_ENDED || bus_state == BUS_STATE_FAILED) {
        if (it == IT_PLAYER) it = IT_BOARD;
        else if (it == IT_BOARD) { s_key = 0; it = IT_KEYS; }
        else if (it == IT_KEYS && s_key + 1u < KEYS_N) ++s_key;
        else it = IT_PLAYER;
        start_item(it);
        return;
    }
    if (it >= IT_COUNT) it = IT_COUNT - 1;
    for (n = 0; n < IT_COUNT; ++n) {
        it = (u8)((it + 1) % IT_COUNT);
        if (item_text(it)) break;
    }
    start_item(it);
}

/* Кадр строки инфо - из прерывания, сразу за обратным ходом луча: шаг
   (до 16 тысяч тактов) готов раньше, чем луч дойдёт до y = 35. Главный цикл
   пункт не рисует, а только готовит; пока готовит - s_paused. */
static void info_frame(void)
{
    if (s_paused || s_need_next) return;
    ++s_acc;
    if (s_in) {
        if (s_acc < s_lift) return;
        s_acc = 0;
        dots_enter((u8)(8 - s_in));
        --s_in;
        return;
    }
    if (s_timer) { --s_timer; s_acc = 0; return; }
    if (s_shifts) {
        if (s_acc < 2) return;
        s_acc = 0;
        dots_hscroll(next_column());
        if (--s_shifts == 0) s_timer = ITEM_HOLD_LONG; /* хвост дочитать */
        return;
    }
    if (s_out) {
        if (s_acc < s_lift) return;
        s_acc = 0;
        dots_lift();
        --s_out;
        return;
    }
    s_need_next = TRUE;         /* следующий пункт готовит главный цикл */
}

/* -- Метаданные трека (0x1B) -- */

static u8 s_line_type, s_line_next;
static bool_t s_chips_dirty;

u8 ui_chips;

static void meta_clear(void)
{
    u8 i;
    ui_chips = 0;
    for (i = 0; i < TAGS; ++i) HI->tag_len[i] = 0;
    for (i = 0; i < CHIPS; ++i) *CHIP(i) = 0;
    HI->params_len = 0;
    HI->klass = 0;
    HI->ver[0] = HI->ver[1] = 0;
    s_fmt_board = FALSE;
    s_chip_line_len = 0;
    s_line_type = 0;
    s_chips_dirty = TRUE;
}

/* Строка кадра 0x1B - блоками по META_BLOCK_BYTES; номер META_LAST_BLOCK -
   последний блок, его место за предыдущим. */
#define META_BLOCK_BYTES 16u
#define META_LAST_BLOCK  15

void plat_track_meta(const u8 *frame)
{
    u8 type = (u8)(frame[0] & 0x7F), blk = (u8)(frame[1] >> 4), len = (u8)((frame[1] & 0x0F) + 1);
    const u8 *data = frame + 2;
    u8 off, i, slot;

    /* Новый трек начался кадром 0x15 - прежние метаданные долой. */
    if (s_seq != bus_track_seq) { s_seq = bus_track_seq; meta_clear(); }

    /* Блоки строки идут по порядку, последний - номер 15: его место - за
       предыдущим. Повтор кадра ложится на то же место. */
    if (type != s_line_type) { s_line_type = type; s_line_next = 0; }
    if (blk != META_LAST_BLOCK) { off = (u8)(blk * META_BLOCK_BYTES); s_line_next = (u8)(blk + 1); }
    else off = (u8)(s_line_next * META_BLOCK_BYTES);

    if (type == TRACK_META_FORMAT) {
        set_format((const char *)data, 4);
        s_fmt_board = TRUE;
        draw_tail();
        HI->klass = data[4];
        HI->ver[0] = data[5];
        HI->ver[1] = data[6];
    } else if (type == TRACK_META_PARAMS) {
        for (i = 0; i < len; ++i) HI->params[i] = data[i];
        HI->params_len = len;
    } else if ((type >= TRACK_META_TAG_FIRST && type < TRACK_META_TAG_FIRST + TRACK_TEXT_TAGS) || type == TRACK_META_PROGRAM ||
               type == TRACK_META_FOUND) {
        /* 0x18 - где модуль чипа в файле: место программы, у чипа её нет. */
        slot = type >= TRACK_META_PROGRAM ? TAG_SLOT_PROGRAM : (u8)(type - TRACK_META_TAG_FIRST);
        {
            char *d = TAG(slot) + off;
            for (i = 0; i < len && off + i < TAG_LEN; ++i) *d++ = (char)data[i];
        }
        /* Блок за TAG_LEN не пишется - и длину не двигает. */
        if (off < TAG_LEN && (u8)(off + i) > HI->tag_len[slot]) HI->tag_len[slot] = (u8)(off + i);
        if (slot == TAG_SLOT_PROGRAM) s_chips_dirty = TRUE;
    } else if (type == TRACK_META_CHIP_LINE) {
        /* Чипы с частотами: блоки строки подряд, лишнее за 64 байтами - мимо. */
        for (i = 0; i < len && off + i < sizeof(s_chip_line); ++i) s_chip_line[off + i] = (char)data[i];
        if ((u8)(off + i) > s_chip_line_len) s_chip_line_len = (u8)(off + i);
    } else if (type >= TRACK_META_CHIP && type < TRACK_META_CHIP + CHIPS) {
        slot = (u8)(type - TRACK_META_CHIP);
        {
            char *d = CHIP(slot);
            for (i = 0; i < 11 && data[i]; ++i) *d++ = (char)data[i];
            *d = 0;
        }
        HI->chip_cnt[slot] = data[15];
        if (!slot) ui_chips = data[15];
        s_chips_dirty = TRUE;
    }
    /* Последний кадр - круг строки инфо заново, с названия. */
    if (frame[0] & 0x80) {
        if (!s_alarm) { s_item = IT_FILE; next_item(); }
    }
}

/* -- Строка чипов: чипы VGM, программа трекера, стандарт .mid. Не влезла -
   идёт влево по кольцу: текст, CHIP_GAP пробелов, снова текст. -- */

/* Сдвинуто символов и пикселей в символе. */
static u8 s_chip_ch, s_chip_px, s_chip_timer;
static volatile u8 s_chip_len;  /* 0 - строка собирается, прерывание её не трогает */

static void chips_build(void)
{
    char *d = HI->chips;
    u8 i;
    s_chip_len = 0;
    s_chips_dirty = FALSE;
    if (HI->klass == TRACK_CLASS_CHIP) {
        for (i = 0; i < CHIPS; ++i) {
            if (!*CHIP(i) || (u8)(d - HI->chips) > 48) continue;
            if (d != HI->chips) *d++ = ' ';
            if (HI->chip_cnt[i] > 1) { *d++ = (char)('0' + HI->chip_cnt[i]); *d++ = 'x'; }
            d = put_str(d, CHIP(i));
        }
    } else if (HI->klass == TRACK_CLASS_TRACKER || HI->klass == TRACK_CLASS_MIDI) {
        {
            const char *t = TAG(TAG_SLOT_PROGRAM);
            for (i = 0; i < HI->tag_len[TAG_SLOT_PROGRAM] && i < 52; ++i) *d++ = *t++;
        }
    }
    *d = 0;
    s_chip_ch = 0;
    s_chip_px = 0;
    s_chip_timer = 0;
    clear6(CHIP_ROW, CHIP_COL, CHIP_COLS, 0);
    text6(CHIP_COL * 8, CHIP_ROW, HI->chips, CHIP_TEXT_MAX);
    s_chip_len = (u8)(d - HI->chips);
}

/* Из прерывания: сдвиг кончается до прихода луча. */
static void chips_frame(void)
{
    u8 ring, next;
    if (s_chip_len <= CHIP_TEXT_MAX) return;
    if (++s_chip_timer < (s_chip_ch | s_chip_px ? CHIP_STEP_FRAMES : CHIP_HOLD_FRAMES)) return;
    s_chip_timer = 0;
    ring = (u8)(s_chip_len + CHIP_GAP);
    next = (u8)(s_chip_ch + CHIP_TEXT_MAX);
    if (next >= ring) next = (u8)(next - ring);
    ui_chips_shift(next < s_chip_len ? HI->chips[next] : (char)0x20, (u8)(0x80u >> s_chip_px));
    if (++s_chip_px < 6) return;
    s_chip_px = 0;
    if (++s_chip_ch == ring) s_chip_ch = 0;
}

/* -- VU и спектр рисуют vu_tick и spec_tick -- */

static void scope_frame(void)
{
    if (!bus_session_started) return;
    vu_tick();
    spec_tick();
}

/* Раз в кадр из прерывания (fw_irq_hook): строка чипов и строка инфо -
   до прихода луча, потом VU и спектр. Главный цикл в эти места экрана не
   пишет, кроме chips_build. Стрелка мыши под их рисование стёрта и обязана
   вернуться до луча: VU и спектр под ней - первыми, строка инфо стоит. */
void ui_frame(void)
{
    const u8 under = mouse_frame();
    if (under & ARROW_SCOPE) scope_frame();
    chips_frame();
    arrow_put();
    if (!(under & ARROW_INFO)) info_frame();
    if (!(under & ARROW_SCOPE)) scope_frame();
}

/* -- Состояние на экране: рисуем только изменившееся -- */

static u8 s_status;
static u8 s_flash_col, s_flash_end; /* горящая кнопка (0 - нет) и кадр гашения */
static u8 s_clock[4];
static u8 s_cpu = 0xFF, s_ch = 0xFF;
static u8 s_solid = 0xFF, s_dotted = 0xFF;
static bool_t s_lamp;

/* Версии плеера и платы "0.7|0.69" знаками 3x5 под третьей кнопкой,
   x = 224..255, y = 50..54; номер платы - из её имени, нет платы - только
   плеер. Черта - три точки через одну: сплошная читается единицей. */

static void put_dot(u8 row[][VERSION_BYTES], u8 x, u8 y)
{
    row[y][x >> 3] |= s_dot[x & 7u];
}

/* Номер платы в её имени ("PI-MUSICA V0.60"): знак после V, 0 - нет. */
static const char *s_board_ver;

static void draw_version(void)
{
    char t[12], *d = t;
    const char *p;
    u8 row[5][VERSION_BYTES], y, x, k, g, w = 0;
    const char *c;
    d = put_str(d, UI_VERSION);
    if (bus_board_found && s_board_ver) {
        *d++ = '|';
        for (p = s_board_ver; d < t + sizeof(t) - 1 && ((*p >= '0' && *p <= '9') || *p == '.'); ++p) *d++ = *p;
    }
    *d = 0;
    for (c = t; *c; ++c) w = (u8)(w + (*c == '.' ? 2u : 4u));
    memset(row, 0, sizeof(row));
    x = (u8)((VERSION_BYTES * 8u - (w - 1u)) / 2u + 1u);
    for (c = t; *c; ++c) {
        if (*c == '.') {
            put_dot(row, x, 4);
            x += 2;
            continue;
        }
        if (*c == '|') {
            ++x;
            put_dot(row, x, 0);
            put_dot(row, x, 2);
            put_dot(row, x, 4);
            x += 3;
            continue;
        }
        g = (u8)(*c - '0');
        for (y = 0; y < 5; ++y) {
            for (k = 0; k < 3; ++k) {
                if (ui_font35[g * 5u + y] & s_dot[k]) put_dot(row, (u8)(x + k), y);
            }
        }
        x += 4;
    }
    arrow_off(VERSION_Y, 5);
    for (y = 0; y < 5; ++y) memcpy(scr(VERSION_COL, (u8)(VERSION_Y + y)), row[y], VERSION_BYTES);
    memset(&ATTR(VERSION_Y / 8, VERSION_COL), A_VERSION, VERSION_BYTES);
}

void ui_init(void)
{
    u8 y;
    dots_init();
    mouse_init();
    unpack_deck();
    draw_version();
    draw_volume();
    memset(plate_have, 0xFF, sizeof(plate_have));   /* плашка не рисована */
    draw_status(ST_STOP);
    s_status = ST_STOP;
    draw_clock(0, 0, 0, 0);
    s_clock[0] = 0xFF;          /* минут 0xFF не бывает: первый кадр рисует часы */
    ui_set_repeat(0);
    for (y = 18; y <= 21; ++y) { *scr(12, y) |= 0x01; *scr(13, y) |= 0x80; } /* метка центра VU, x = 103..104 */
    /* Бордюр белый. */
    __asm__("ld a, #7\n out (#0xFE), a");
    meta_clear();
    next_item();
    fw_irq_hook = ui_frame_isr;
}

/* Дописать s в ui6_buf с позиции n, не больше чем до max; новая длина. */
static u8 buf_put(u8 n, const char *s, u8 max)
{
    char *d = ui6_buf + n;
    while (n < max && *s) { *d++ = *s++; ++n; }
    return n;
}

void ui_draw_path(const char *path, u8 len)
{
    u8 n;
    if (len <= UI_PATH_CHARS) {
        n = buf_put(0, path, UI_PATH_CHARS);
    } else {
        /* Длиннее строки - хвост, первые три знака - точки. */
        n = buf_put(0, path + len - UI_PATH_CHARS, UI_PATH_CHARS);
        ui6_buf[0] = ui6_buf[1] = ui6_buf[2] = '.';
    }
    arrow_off(PATH_ROW * 8u, 8);
    ui_line6(PATH_ROW, n);
}

/* Строка списка синяя: каталог, образ TRD/SCL, плейлист или файл с
   несколькими песнями - они открываются как каталог. По строке экрана: цвет курсора меняется без имени. */
static bool_t s_row_blue[UI_LIST_ROWS];

/* Имя - образ .TRD/.SCL, Enter открывает его как каталог. Код в _CODE
   (img.s), окно 0xC000 не трогает: звать отсюда можно. */
bool_t img_is_image(const char *name);

/* Имя до NAME_COLS знаков, длиннее - на знак короче и ~; с NAME_COLS -
   колонка расширения. Каталог - в скобках, длинный - с ~ перед ]. */
#define NAME_COLS 36
/* Колонка расширения - EXT_CHARS знаков с NAME_COLS до конца строки. */
#define EXT_COL   NAME_COLS
#define EXT_CHARS 4
/* Имя каталога в скобках: длиннее - DIR_NAME_MAX знаков и ~ перед ]. */
#define DIR_NAME_MAX (UI_PATH_CHARS - 3)
_Static_assert(EXT_COL + EXT_CHARS == UI_PATH_CHARS, "the extension column ends the row");

/* Куски строки - блочными копиями (LDIR), не по знаку. */
void ui_draw_entry(u8 i, const char *name, u8 is_dir, u8 mark)
{
    const char *dot = 0, *p;
    u8 n, len;

    for (p = name; *p; ++p) if (*p == '.') dot = p;
    if (is_dir == UI_ENTRY_DIR) {
        len = p - name > DIR_NAME_MAX + 1 ? DIR_NAME_MAX : (u8)(p - name);
        ui6_buf[0] = '[';
        memcpy(ui6_buf + 1, name, len);
        n = (u8)(len + 1);
        if (len == DIR_NAME_MAX) ui6_buf[n++] = '~';
        ui6_buf[n++] = ']';
        s_row_blue[i] = TRUE;
    } else {
        if (!dot || dot == name) dot = p;       /* без расширения */
        len = dot - name > NAME_COLS ? NAME_COLS - 1 : (u8)(dot - name);
        memcpy(ui6_buf, name, len);
        n = len;
        if (dot - name > NAME_COLS) ui6_buf[n++] = '~';
        s_row_blue[i] = (bool_t)(is_dir || img_is_image(name) || m3u_is(name));
        if (*dot) {
            /* Колонка: " mod", из четырёх знаков - без пробела. Между
               именем и ней ui_line6 пишет нули. */
            ++dot;
            len = (u8)(p - dot);
            if (len > EXT_CHARS) len = EXT_CHARS;
            memcpy(ui6_buf + EXT_COL, "    ", EXT_CHARS);
            {
                /* Заглавными: колонка ровнее. */
                char *e = ui6_buf + EXT_COL + (len < EXT_CHARS);
                u8 k;
                for (k = 0; k < len; ++k) e[k] = (char)ASCII_UPPER(dot[k]);
            }
            ui6_ext = 1;
        }
    }
    arrow_off((u8)((LIST_ROW + i) * 8u), 8);
    ui_line6((u8)(LIST_ROW + i), n);
    ui_entry_attr(i, mark);
}

/* Цвет по mark: нет, курсор, играет, курсор на играющем. Каталог и образ
   играть не могут: синие только без отметки. */
static const u8 s_mark_attr[4] = {A_PANEL, A_CURSOR, A_PLAYING, A_CURSOR_PLAYING};

void ui_entry_attr(u8 i, u8 mark)
{
    u8 attr = mark || !s_row_blue[i] ? s_mark_attr[mark] : A_DIR;
    memset(&ATTR(LIST_ROW + i, LIST_COL), attr, LIST_COLS);
}

/* -- Полоса прокрутки: знакоместо 31, y = 81..180; дорожка - точка x = 252,
   ползунок - x = 251 и 253. Сдвиг на строку окна - шагом остатка без деления,
   прыжок - делением; перерисовываются только строки, где ползунок был или стал. -- */
#define SB_Y     81             /* и в ui6.s */
#define SB_H     100
#define SB_MIN   4
#define SB_TRACK 0x08
#define SB_THUMB 0x14

static u16 s_sb_total, s_sb_range, s_sb_top, s_sb_rem;
static u8 s_sb_len, s_sb_span, s_sb_pos; /* ползунок: длина, ход, место 0..span */

/* Строки from..to-1 полосы - биты sb_bits. */
extern u8 sb_bits;
void sb_rows(u8 from, u8 to);

/* Строки from..to-1 полосы - биты bits. */
static void sb_fill(u8 from, u8 to, u8 bits)
{
    if (from >= to) return;
    arrow_off((u8)(SB_Y + from), (u8)(to - from));
    sb_bits = bits;
    sb_rows(from, to);
}

/* Место ползунка для окна top: top * span / range в 16 битах; ход меньше
   128 - семь шагов по его битам. Остаток деления (меньше range) - в
   s_sb_rem: от него идут шаги на строку. */
static u8 sb_pos_of(u16 top)
{
    const u8 pos = frac7(top, s_sb_range, s_sb_span);
    s_sb_rem = s_frac_rem;
    return pos;
}

void ui_scrollbar(u16 top, u16 total)
{
    const u8 old = s_sb_pos;
    bool_t whole = FALSE;
    u8 a, c, l;
    if (total != s_sb_total) {
        s_sb_total = total;
        if (total <= UI_LIST_ROWS) {
            if (s_sb_len) sb_fill(0, SB_H, 0);
            s_sb_len = 0;
            return;
        }
        s_sb_len = (u8)((u16)(SB_H - 2) * UI_LIST_ROWS / total);
        if (s_sb_len < SB_MIN) s_sb_len = SB_MIN;
        s_sb_span = (u8)(SB_H - 2 - s_sb_len);
        s_sb_range = total - UI_LIST_ROWS;
        whole = TRUE;
    }
    if (!s_sb_len) return;
    if (top > s_sb_range) top = s_sb_range;
    if (!whole && top == s_sb_top) return; /* окно на месте */
    if (!whole && top == s_sb_top + 1u) {
        /* Строка вниз или вверх - шаг остатка, без деления. */
        s_sb_rem += s_sb_span;
        while (s_sb_rem >= s_sb_range) { s_sb_rem -= s_sb_range; ++s_sb_pos; }
    } else if (!whole && top + 1u == s_sb_top) {
        while (s_sb_rem < s_sb_span) { s_sb_rem += s_sb_range; --s_sb_pos; }
        s_sb_rem -= s_sb_span;
    } else {
        s_sb_pos = sb_pos_of(top); /* новая длина или прыжок */
    }
    s_sb_top = top;
    l = s_sb_len;
    c = (u8)(1 + s_sb_pos);
    if (whole) {
        sb_fill(0, c, SB_TRACK);
        sb_fill(c, (u8)(c + l), SB_THUMB);
        sb_fill((u8)(c + l), SB_H, SB_TRACK);
        return;
    }
    /* Ползунок переехал со строки a на c: перекрасить только открывшуюся
       дорожку и новую часть ползунка. */
    a = (u8)(1 + old);
    if (c > a) {
        sb_fill(a, c < a + l ? c : (u8)(a + l), SB_TRACK);
        sb_fill(c > a + l ? c : (u8)(a + l), (u8)(c + l), SB_THUMB);
    } else if (c < a) {
        sb_fill(a > c + l ? a : (u8)(c + l), (u8)(a + l), SB_TRACK);
        sb_fill(c, a < c + l ? a : (u8)(c + l), SB_THUMB);
    }
}

/* Середина ползунка - под стрелку; место в строки - обратным делением. */
u16 ui_scroll_at(void)
{
    const u8 y = arr_y, half = (u8)(SB_Y + 1 + s_sb_len / 2u);
    u8 p;
    if (!s_sb_len || y <= half) return 0;
    p = (u8)(y - half);
    if (p >= s_sb_span) return s_sb_range;
    return (u16)(s_sb_range / s_sb_span * p + s_sb_range % s_sb_span * p / s_sb_span);
}

/* Кнопки деки со столбца BTN_PREV. */
static const u8 s_btn_click[] = {
    'b', 'b', FW_KEY_ESC, FW_KEY_ESC, UI_CLICK_PLAY, UI_CLICK_PLAY, FW_KEY_SPACE, FW_KEY_SPACE, 0, 'm', 'm',
};
_Static_assert(BTN_STOP == BTN_PREV + 2 && BTN_PLAY == BTN_PREV + 4 && BTN_FWD == BTN_PREV + 6 && BTN_REPEAT == BTN_PREV + 9,
               "s_btn_click follows the deck buttons");

/* Громкость: столбики x = 77 + 2i, слева от них динамик; AUTO - x = 92..106. */
#define VOL_X      (VOL_COL * 8 + 5)
#define VOL_AUTO_X (VOL_COL * 8 + 19)
#define VOL_END_X  (VOL_COL * 8 + 36)

u8 ui_hit(u8 x, u8 y)
{
    const u8 row = y >> 3, col = x >> 3;
    if (row >= LIST_ROW) {
        if (row >= LIST_ROW + UI_LIST_ROWS || !col) return 0;
        return col < LIST_COL + LIST_COLS ? (u8)(UI_CLICK_ROW + row - LIST_ROW) : UI_CLICK_BAR;
    }
    if (row == BTN_ROW) {
        return col >= BTN_PREV && col < BTN_PREV + sizeof(s_btn_click) ? s_btn_click[col - BTN_PREV] : 0;
    }
    if (row == 0) {
        if (col == REPEAT_COL || col == REPEAT_COL + 1) return 'm';
        if (x < VOL_COL * 8 || x >= VOL_END_X) return 0;
        if (x >= VOL_AUTO_X) return UI_CLICK_AUTO;
        return (u8)(UI_CLICK_VOL + (x < VOL_X ? 1 : (x - VOL_X) / 2 + 1));
    }
    /* Прогресс правее играющего места - шаг вперёд. */
    if (row == 2 && x < BAR_X + BAR_W && x > BAR_X + s_solid) return 'f';
    return 0;
}

/* Буква по месту в матрице (полуряд * 5 + разряд), 0 - не буква. */
static const char s_letter_at[40] = {
    0,   'z', 'x', 'c', 'v', 'a', 's', 'd', 'f', 'g', 'q', 'w', 'e', 'r', 't', 0,   0,   0,   0,   0,
    0,   0,   0,   0,   0,   'p', 'o', 'i', 'u', 'y', 0,   'l', 'k', 'j', 'h', 0,   0,   'm', 'n', 'b',
};
static u8 s_ss_prev[8];
static u8 s_ss_gen;             /* fw_kbd_gen последнего разбора */

char ui_letter(void)
{
    bool_t ss;
    u8 r, b, now, fresh;
    char c = 0;
    /* Опроса не было - матрица та же, свежих букв нет. */
    if (fw_kbd_gen == s_ss_gen) return 0;
    s_ss_gen = fw_kbd_gen;
    ss = (bool_t)FW_KBD_DOWN(FW_KBD_SS);
    for (r = 0; r < 8; ++r) {
        now = (u8)(~fw_kbd_matrix[r] & 0x1F);
        fresh = (u8)(now & ~s_ss_prev[r]);
        s_ss_prev[r] = now;
        if (!ss) continue;
        for (b = 0; b < 5; ++b, fresh >>= 1) {
            if ((fresh & 1) && s_letter_at[r * 5u + b]) c = s_letter_at[r * 5u + b];
        }
    }
    return c;
}

/* Стрелка мыши не задевает строку точек y..y+7. */
static bool_t arrow_clear(u8 y)
{
    return (bool_t)(arr_y >= (u8)(y + 8) || (u8)(arr_y + ARROW_H) <= y);
}

void ui_scroll_list(i8 n)
{
    const i8 dir = n < 0 ? -1 : 1;
    u8 dst = n < 0 ? LIST_ROW + UI_LIST_ROWS - 1 : LIST_ROW, src = (u8)(dst + n);
    u8 i = (u8)(UI_LIST_ROWS - (n < 0 ? -n : n)), yd, ys;
    /* Строки едут вверх - копировать сверху, вниз - снизу. Стрелки мыши нет
       только пока копируется то, что под ней. */
    do {
        yd = (u8)(dst * 8u);
        ys = (u8)(src * 8u);
        if (arrow_clear(yd) && arrow_clear(ys)) arrow_on();
        arrow_off(yd, 8);
        arrow_off(ys, 8);
        row_copy(dst, src);
        s_row_blue[dst - LIST_ROW] = s_row_blue[src - LIST_ROW];
        dst = (u8)(dst + dir);
        src = (u8)(src + dir);
    } while (--i);
}

/* Четыре знака числа v < 10000 вправо, ведущие - пробелы; точка - перед
   знаком с номером dot (0 - без точки), она занимает его место слева. */
static void size_digits(u16 v, u8 dot)
{
    char *d = s_size_text + 3;
    u8 i;
    for (i = 0; i < 4; ++i, --d) {
        if (dot && i == dot) { *d = '.'; continue; }
        *d = (char)('0' + v % 10u);
        v /= 10u;
        if (v == 0 && (!dot || i >= dot)) { while (d > s_size_text) *--d = ' '; break; }
    }
}

static void size_format(u32 size)
{
    const u32 kb = (size + 1023u) >> 10;
    if (kb < 1000u) {
        size_digits((u16)kb, 0);
        s_size_text[4] = 'K';
    } else {
        /* Целые МБ - kb >> 10, сотые - (kb & 1023) * 100 / 1024, то есть
           * 25 >> 8: без деления u32 (оно тянет библиотеку SDCC) и без
           недобора 1 МБ = "0.99MB". Ветка - по целым МБ. */
        const u16 mb = (u16)(kb >> 10);
        const u16 h = mb < 100u ? (u16)(mb * 100u + ((((u16)kb & 1023u) * 25u) >> 8)) : 0;
        if (mb < 10u) size_digits(h, 2);                     /* 1.25 */
        else if (mb < 100u) size_digits((u16)(h / 10u), 1);  /* 11.5 */
        else size_digits(mb > 9999u ? 9999u : mb, 0);
        s_size_text[4] = 'M';
    }
    s_size_text[5] = 'B';
    s_size_text[6] = 0;
}

void ui_set_file(const char *name, u32 size)
{
    const char *dot = 0, *p;

    for (p = name; *p; ++p) if (*p == '.') dot = p;
    /* Формат по расширению, пока плата не прислала метаданные. */
    set_format(dot ? dot + 1 : "", 3);
    s_file = name;
    ui_title = 0;
    size_format(size);
    draw_tail();
    s_alarm = 0;
    s_help = HELP_OFF;
    meta_clear();
    s_seq = bus_track_seq;
    s_item = IT_PROGRAM;        /* следующим - FILE: FORMAT и CHIPS после meta_clear пусты */
    next_item();
}

void ui_set_repeat(u8 mode)
{
    const u8 *p = ui_repeat + (u16)mode * 16u + 2;
    u8 y;
    arrow_off(1, 7);
    /* Строка 0 значка пустая, на y = 0 рамка. */
    for (y = 1; y < 8; ++y) {
        *scr(REPEAT_COL, y) = *p++;
        *scr(REPEAT_COL + 1, y) = *p++;
    }
}

void ui_flash(u8 what)
{
    if (s_flash_col) btn(s_flash_col, A_DECK);
    s_flash_col = what == UI_FLASH_REPEAT ? BTN_REPEAT : BTN_FWD;
    s_flash_end = (u8)((u8)fw_ticks + FLASH_FRAMES);
    btn(s_flash_col, what == UI_FLASH_FORWARD ? A_YELLOW : A_GREEN);
}

void ui_alarm(const char *text)
{
    s_alarm = text;
    start_item(IT_ALARM);
}

/* H: пункт уходит вверх сразу, без ожидания, за ним въезжает следующая
   строка справки; оба подъёма - кадр на ряд. Нажатия чаще ухода только
   листают номер строки. */
void ui_help(void)
{
    s_paused = TRUE;
    if (s_help == HELP_OFF) {
        s_resume = s_item;
        s_resume_key = s_key;
    }
    s_help = HELP_PENDING;
    /* С PLAY: HELP - в конце круга. */
    s_help_key = (u8)((s_help_next + 1u) % KEYS_N);
    s_help_next = s_help_key;
    s_in = 0;
    s_timer = 0;
    s_shifts = 0;
    s_lift = 1;
    s_paused = FALSE;
}

/* Значок громкости в строке режимов, на высоте
   заглавных (y = 2..6): динамик и UI_VOL_MAX мест - до громкости столбик,
   дальше точка внизу; за ними AUTO 3x5, если включено. */
static const u8 s_speaker[5] = {0x10, 0x70, 0x70, 0x70, 0x10}; /* x = 73..75 */
static const u8 s_auto_glyph[5][2] = {
    {0xEA, 0xEE}, {0xAA, 0x4A}, {0xEA, 0x4A}, {0xAA, 0x4A}, {0xAE, 0x4E},
};

static void draw_volume(void)
{
    u8 y, i, x, row[5];
    u8 *p;
    arrow_off(2, 5);
    for (y = 0; y < 5; ++y) {
        row[0] = s_speaker[y];
        row[1] = row[2] = row[3] = row[4] = 0;
        for (i = 0; i < UI_VOL_MAX; ++i) {
            if (i >= ui_vol && y != 4u) continue;
            x = (u8)(5u + i * 2u);
            row[x >> 3] |= s_dot[x & 7u];
        }
        /* AUTO - с x = 92: в байте столбиков четыре последние точки. */
        if (ui_vol_auto) {
            row[2] |= (u8)(s_auto_glyph[y][0] >> 4);
            row[3] = (u8)(s_auto_glyph[y][0] << 4 | s_auto_glyph[y][1] >> 4);
            row[4] = (u8)(s_auto_glyph[y][1] << 4);
        }
        p = scr(VOL_COL, (u8)(2u + y));
        for (i = 0; i < 5; ++i) p[i] = row[i];
    }
}

void ui_volume(u8 show)
{
    s_vol_none = (bool_t)(show == UI_SHOW_NONE);
    draw_volume();
    if (show) start_item(show == UI_SHOW_AUTO ? IT_AUTO : IT_VOLUME);
}

bool_t ui_board(void)
{
    const char *p = bus_board_name;
    u8 major = 0, minor = 0, vol;
    if (!bus_board_found) return FALSE;
    /* Последний байт имени - громкость платы; у старой платы там пробел. */
    vol = (u8)bus_board_name[15];
    if ((vol & BUS_TRANS_VOLUME) && (vol & UI_VOL_MAX)) {
        ui_vol = (u8)(vol & UI_VOL_MAX);
        ui_vol_auto = (bool_t)((vol & BUS_VOLUME_AUTO) != 0);
        bus_board_name[15] = 0;
        draw_volume();
    }
    while (*p && *p != 'V') ++p;
    if (!*p) return FALSE;
    s_board_ver = ++p;
    for (; *p >= '0' && *p <= '9'; ++p) major = (u8)(major * 10u + (u8)(*p - '0'));
    if (*p++ != '.') return FALSE;
    for (; *p >= '0' && *p <= '9'; ++p) minor = (u8)(minor * 10u + (u8)(*p - '0'));
    return (bool_t)(major || minor >= 60);
}

/* Лампа платы и номер версии - при смене "плата найдена". */
static void draw_lamp(void)
{
    if (bus_board_found == s_lamp) return;
    s_lamp = bus_board_found;
    ATTR(LAMP_ROW, LAMP_COL) = s_lamp ? A_LAMP_ON : A_LAMP_OFF;
    draw_version();
}

/* Штриховка полосы: последние счётчики загрузки и их доля. */
static u16 s_bar_ld = 0xFFFFu, s_bar_tt;
static u8 s_bar_dotted;

/* Часы и полоса: сплошная - доля позиции, штриховка - загружено сэмплов, у
   MP3 - заполнение буфера потока (плата шлёт его тем же кадром); без
   сэмплов и без буфера штриховка полная. */
static void draw_progress(void)
{
    u8 dm = bus_dur_valid ? bus_dur_min : 0, ds = bus_dur_valid ? bus_dur_sec : 0;
    u8 solid = s_solid, dotted;

    if (!bus_file_info_valid) return;
    /* Позиция, длительность и доля полосы (83 шага bar_frac) - только при
       смене часов, раз в секунду. */
    if (s_clock[0] != bus_pos_min || s_clock[1] != bus_pos_sec || s_clock[2] != dm || s_clock[3] != ds) {
        s_clock[0] = bus_pos_min; s_clock[1] = bus_pos_sec; s_clock[2] = dm; s_clock[3] = ds;
        draw_clock(bus_pos_min, bus_pos_sec, dm, ds);
        solid = bar_frac((u16)bus_pos_min * 60u + bus_pos_sec, (u16)dm * 60u + ds);
    }
    if (bus_samples == 0 && !(bus_psram_valid && bus_psram_total)) {
        dotted = BAR_W;
    } else {
        /* Деление - только при смене счётчика сэмплов. */
        u16 ld = bus_psram_valid ? bus_psram_loaded : 0u, tt = bus_psram_valid ? bus_psram_total : 0u;
        if (ld != s_bar_ld || tt != s_bar_tt) {
            s_bar_ld = ld;
            s_bar_tt = tt;
            s_bar_dotted = bar_frac(ld, tt);
        }
        dotted = s_bar_dotted;
    }
    if (solid != s_solid || dotted != s_dotted) {
        s_solid = solid;
        s_dotted = dotted;
        draw_bar(solid, dotted);
    }
}

/* Загрузка ядра платы (красная метка CPU от 90%) и число голосов. */
static void draw_load(void)
{
    if (!bus_load_valid) return;
    if (bus_cpu != s_cpu) {
        s_cpu = bus_cpu;
        pair4(CPU_COL, bus_cpu);
        memset(&ATTR(CPU_LABEL_ROW, CPU_LABEL_COL), bus_cpu >= 90 ? A_CPU_HOT : A_PANEL, 3);
    }
    if (bus_voices != s_ch) {
        s_ch = bus_voices;
        pair4(CH_COL, bus_voices);
    }
}

void ui_update(void)
{
    /* Не больше раза в кадр. */
    static u8 drawn_frame;
    u8 now = (u8)fw_ticks;
    u8 st;

    if (now == drawn_frame) return;
    drawn_frame = now;

    draw_lamp();
    if (s_need_next) next_item();
    if (s_chips_dirty) chips_build();

    if (s_flash_col && TICKS_REACHED8(now, s_flash_end)) {
        btn(s_flash_col, A_DECK);
        s_flash_col = 0;
    }

    /* Данные файла не приходят - PAUSE мигает: звук ждёт носитель. */
    st = !bus_session_started ? ST_STOP
       : bus_state == BUS_STATE_PLAYING && bus_starved ? ((now & 0x10u) ? ST_BLANK : ST_PAUSE)
       : bus_state == BUS_STATE_PLAYING && bus_paused ? ST_PAUSE : bus_state;
    if (st != s_status) {
        draw_status(st);
        s_status = st;
    }

    draw_progress();
    draw_load();
}
