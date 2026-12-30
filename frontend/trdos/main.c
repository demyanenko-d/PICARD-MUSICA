/*
 * main.c - навигатор по карте и плеер.
 *
 * Верхний уровень - устройства карты: Z-Controller и две карты DivMMC. Вход
 * в устройство поднимает его карту и том; трек, открытый на другом, играет
 * дальше - файл читается со своего устройства.
 *
 * Экран поделён надвое: сверху дека плеера, снизу список файлов. Обе
 * половины живут одновременно, следующий трек выбирается не прерывая
 * текущий.
 *
 * Звук делает плата, сюда приходят только запросы на данные. Главный цикл
 * обслуживает две очереди событий: нажатия и запросы платы.
 */

#include <string.h>
#include "fw.h"
#include "ui.h"
#include "m3u.h"
#include "songs.h"
#include "../common/bus_client.h"

/* -- Навигатор -- */

/* Верхний уровень навигатора. */
#define DEV_NONE 0xFF
static const char *const s_dev_name[FW_DEV_COUNT] = { "ZC", "DIVMMC1", "DIVMMC2" };
static u8 s_dev = DEV_NONE;     /* чей том смонтирован */
static bool_t s_in_dev;         /* показан каталог устройства, а не их список */
/* 1 - в корне устройства: первая строка - ".." к списку устройств, у
   корня FAT своей нет. Записи таблицы каталога сдвинуты на неё. */
static u8 s_fake_updir;

static u16 s_count;             /* сколько записей в текущем каталоге */
static u16 s_cursor;            /* какая выбрана */
static u16 s_top;               /* какая первая на экране */
static u8  s_depth;             /* насколько глубоко ушли от корня */

/* Кластеры каталогов на пути от корня: по ним возвращаемся назад.
   Восьми уровней хватает: глубже на музыкальной карте не забираются. */
#define MAX_DEPTH 8
static u32 s_path[MAX_DEPTH];

/* Тот же путь строкой "/имя/имя/" для показа; s_path_end[d] - её длина на
   глубине d. От имени каталога - до NAME_KEEP - 1 знаков: в строку
   влезает 40, длинные всё равно не показать целиком, а прошивка отдаёт до
   260 байт. */
#define NAME_KEEP 16
#define s_path_str ((char *)0x5E10) /* MAX_DEPTH * NAME_KEEP + 2 байт, область TR-DOS (crt0.s) */
static u8 s_path_end[MAX_DEPTH];

/* Первая показываемая запись: "." - ссылка каталога на самого себя,
   смотреть в ней нечего. Прошивка её отдаёт намеренно, решать нам. */
static u16 s_first_shown;
/* Первая запись, которую считает плашка: ".." - не каталог, а выход вверх. */
static u16 s_first_counted;

static char s_playing[32];      /* имя того, что играет */
/* Файл с несколькими песнями: имя открытого каталогом и играющего, с
   номером песни. В области TR-DOS (crt0.s), за s_path_str. */
#define SONG_FILE_LEN 32
#define s_song_file ((char *)0x5EA0)
#define s_play_file ((char *)0x5EC0)
static u16  s_play_idx;         /* какая запись играет - для автоперехода */
static bool_t s_play_active;    /* есть чему доигрывать */
static u8   s_play_attr;        /* его атрибуты: метка пары */
static bool_t s_pair_lit;       /* X2 пары горит: X1 играет на двух чипах */

/* Где лежит играющее: кластер каталога и признак, что оно есть. Нужно для
   подсветки, и живёт дольше s_play_active - тот про автопереход и гаснет
   при смене каталога, а подсветка обязана вернуться, когда вернулись. */
static u32 s_play_dir;
static u8 s_play_dev;
static bool_t s_play_marked;
static bool_t s_here;           /* играющее - в показанном каталоге */

static u16  s_quiet_from;       /* кадр последнего события платы на загрузке */

/* Режим повтора, клавиша M: каталог один раз и стоп (при запуске), всё по
   кругу, один трек, шафл. */
#define REP_ONCE    0
#define REP_ALL     1
#define REP_ONE     2
#define REP_SHUFFLE 3
static u8 s_repeat;

/* Шафл: порядок случайный, без повторов до конца круга.
   Регистр сдвига с полным периодом обходит 1..2^n-1 по разу; номер записи -
   значение минус один, лишние пропускаются. s_taps[w] - отводы регистра
   ширины w + 2, от 2 до 14 разрядов; полный круг самого широкого -
   SHUFFLE_MAX_STEPS шагов. */
#define SHUFFLE_MAX_STEPS 0x4000u
static u16 s_lfsr, s_lfsr_taps;
static const u16 s_taps[] = { 0x3, 0x5, 0x9, 0x12, 0x21, 0x41, 0x8E, 0x108, 0x204, 0x402, 0x829, 0x100D, 0x2015 };

/* Сколько кадров полного молчания платы на загрузке терпим, пока она не
   сказала BUS_STATE_FAILED: прошивка без этого состояния, провалив разбор
   файла, просто сбрасывается, и признак отказа - только тишина. 1500
   кадров - около 30 с. */
#define SESSION_FRAMES 1500u

/* Отказов платы подряд, пока плеер сам идёт по списку: на REJECT_MAX - стоп,
   каталог из незнакомых файлов целиком не перебирается. Счёт с нуля - трек
   заиграл или пользователь сам выбрал или пропустил трек. */
#define REJECT_MAX 10
static u8 s_rejects;

/* Шафл: сыгранные перед текущим, для B - последние HIST_N по кругу. */
#define HIST_N 8
static u16 s_hist[HIST_N];
static u8 s_hist_at, s_hist_n;

/* B: трек играет дольше RESTART_SEC - заново с начала, иначе предыдущий. */
#define RESTART_SEC 3

/* Громкость, клавиша V: шаг 1..UI_VOL_MAX на плате; режим V - стрелки
   меняют громкость и AUTO VOLUME, пока клавиши жмут не реже VOL_FRAMES. */
#define VOL_FRAMES 250
static bool_t s_vol_mode;
static u16 s_vol_end;

/* Имя в dst, не больше max - 1 знаков и ноль; возвращает место нуля. */
static char *copy_name(char *dst, const char *src, u8 max)
{
    while (*src && --max) *dst++ = *src++;
    *dst = 0;
    return dst;
}

/* -- Каталог -- */

/** Запись в fat_ent_* - это ".."? */
static bool_t ent_is_updir(void)
{
    return (bool_t)(fat_ent_name[0] == '.' && fat_ent_name[1] == '.' && fat_ent_name[2] == 0);
}

/** Запись idx списка в fat_ent_*. */
static void ent_get(u16 idx)
{
    if (idx < s_fake_updir) {
        fat_ent_name[0] = '.';
        fat_ent_name[1] = '.';
        fat_ent_name[2] = 0;
        fat_ent_attr = FW_ATTR_DIR;
        fat_ent_clus = 0;
        return;
    }
    fw_dir_get(idx - s_fake_updir);
}

/** Кластер текущего каталога; у корня нулевой. */
static u32 cur_dir_clus(void)
{
    return s_depth ? s_path[s_depth - 1] : 0;
}

/* -- Образ TR-DOS как каталог --
 *
 * Файл .TRD или .SCL открывается каталогом: его файлы - участки
 * образа, в записи таблицы в поле кластера начало файла в образе, в поле
 * размера длина. Файл образа играет так: открыт сам образ, к смещениям
 * запросов платы прибавляется начало файла.
 */
/** Каталог образа - файла из fat_ent_* - в таблицу. 0 - получилось. */
u8 img_load(void);
bool_t img_is_image(const char *name);
/** Запись fat_ent_* к открытию на игру: файл образа - открыть образ. */
void img_play(bool_t in_img);
/** fw_seek на смещение в играющем файле. */
void img_seek(u32 off);
extern u8 img_odd;              /* играющее не на границе сектора карты */
extern u8 img_base[4];          /* начало играющего в файле, младшим вперёд */

/* Показан каталог образа, плейлиста или песен файла (уровень s_depth).
   У двух последних строки - песни одного файла (m3u_kss_*). */
#define VIEW_IMG   1
#define VIEW_M3U   2
#define VIEW_SONGS 3
static u8 s_img;

/* Перемотка бесплатна: fw_seek встаёт на любую позицию. Окно уходит
   в порт порциями по сектору, подряд: плата считает байты порта, порции
   для неё не видны. При сбое чтения часть окна уже ушла, NAK - поверх. */
#define S_CHUNK_BYTES 512u
#define s_chunk ((u8 *)0x5B00) /* область TR-DOS, после старта свободна (crt0.s) */

/* Ответ на BUS_EV_READ: отдать len байт с offset и подтвердить. Не
   прочиталось - bus_nak, плата попросит то же окно. Смещение кратно
   сектору, длина не больше остатка файла: за конец файла плата не
   просит. У файла образа к смещению прибавляется его начало. */
static void plat_send_data(u32 offset, u16 len)
{
    u16 left = len;
    /* Первая порция - до границы сектора карты, дальше каждая порция - ровно
       сектор, а не кусок двух. Смещение кратно 512: границу задаёт только
       начало играющего в файле. */
    u16 n = 512u - ((img_base[0] | ((u16)img_base[1] << 8)) & 511u);

    img_seek(offset);
    while (left) {
        if (n > left) n = left;
        if (fw_read_bytes(s_chunk, n)) { bus_nak(); return; }
        bus_send(s_chunk, n);
        left -= n;
        n = (u16)S_CHUNK_BYTES;
    }
    ui_load_frames = UI_LOAD_FRAMES;
    bus_sent_external(len);
    bus_done();
}

/* Ответ на BUS_EV_READ_FAST: то же, но ровно BUS_WINDOW_BYTES байт. */
static void plat_send_data_fast(u32 offset)
{
    u8 err;

    /* Файл образа может начинаться не на границе сектора карты: быстрое
       чтение берёт только целые сектора, тогда - точным. */
    if (img_odd) {
        plat_send_data(offset, (u16)BUS_WINDOW_BYTES);
        return;
    }
    img_seek(offset);

    err = fw_read_sectors_to_bus((u16)(BUS_WINDOW_BYTES / 512u));
    if (err) { bus_nak(); return; }
    ui_load_frames = UI_LOAD_FRAMES;

    bus_sent_external((u16)BUS_WINDOW_BYTES);
    bus_done();
}

/* Ответить на запрос данных; остальные события - телеметрия, её уже
   разобрал bus_client. */
static void serve(u8 ev)
{
    if (ev == BUS_EV_READ_FAST) plat_send_data_fast(bus_req_offset);
    else if (ev == BUS_EV_READ) plat_send_data(bus_req_offset, bus_req_length);
}

/* Опрос платы изнутри долгой работы: чтение каталога, сортировка,
   отрисовка списка. Не чаще раза в кадр, без ожидания: что плата
   выставила, то и разобрать, затем экран. CARD_BUSY - карта занята
   каталогом, запрос чтения ждёт. Конец трека разбирает главный цикл:
   здесь карту под новый файл не открыть. */
#define CARD_FREE TRUE
#define CARD_BUSY FALSE
static void bus_service(bool_t reads)
{
    static u8 last;
    u8 n, ev;
    if ((u8)fw_ticks == last || !bus_board_found) return;
    last = (u8)fw_ticks;
    for (n = 0; n < 4; ++n) {
        ev = bus_poll_now(reads);
        if (ev == BUS_EV_NONE) break;
        serve(ev);
    }
    ui_update();
}

/* Вызов из сортировки списка, не чаще раза в кадр. Карта свободна; отдача данных
   переключает страницу, поэтому страница каталога включается заново. */
void dir_sort_tick(void)
{
    bus_service(CARD_FREE);
    fw_dir_page(fat_page_dir);
}

/* Чтение каталога: с какого кадра идёт и показан ли счёт записей. */
#define LOAD_SHOW_AFTER 10      /* кадров: короткое чтение плашку не трогает */
static u8 s_load_t0;
static bool_t s_load_slow;

static void load_begin(void)
{
    s_load_t0 = (u8)fw_ticks;
    s_load_slow = FALSE;
}

/* Вызов из цикла чтения каталога. Читается дольше LOAD_SHOW_AFTER кадров -
   в плашке бежит число записей, раз в четыре кадра. */
static void dir_load_tick(void)
{
    static u8 shown;
    const u8 now = (u8)fw_ticks;
    bus_service(CARD_BUSY);
    if (!s_load_slow) {
        if ((u8)(now - s_load_t0) < LOAD_SHOW_AFTER) return;
        s_load_slow = TRUE;
        ui_plate_counts(0, 0);
    }
    if ((now & 3) || now == shown) return;
    shown = now;
    ui_plate_read(fat_dir_count);
}

/* -- Список -- */

/* Цвет записи idx: курсор и играющее. */
static u8 mark(u16 idx)
{
    const bool_t playing = (bool_t)(idx == s_play_idx || (s_pair_lit && idx == s_play_idx + 1u));
    return (u8)((idx == s_cursor ? UI_MARK_CURSOR : 0) | (s_here && playing ? UI_MARK_PLAYING : 0));
}

/* Номер курсора и число записей в плашку без "." и "..": на ".." номера
   нет. */
static void plate_pos(void)
{
    ui_plate_pos(s_cursor >= s_first_counted && s_cursor < s_count ? s_cursor - s_first_counted + 1u : 0, s_count - s_first_counted);
}

/* Видимая строка с записью idx; за концом каталога - пустая. */
static void row_draw(u16 idx)
{
    const u8 row = (u8)(idx - s_top);
    if (idx >= s_count) {
        ui_draw_entry(row, "", 0, 0);
        return;
    }
    if (!s_in_dev) {
        ui_draw_entry(row, s_dev_name[idx], 1, mark(idx));
        return;
    }
    ent_get(idx);
    /* Файл с несколькими песнями - синий, как образ: открывается каталогом. */
    ui_draw_entry(row, fat_ent_name, (fat_ent_attr & FW_ATTR_DIR) ? UI_ENTRY_DIR
                  : !s_img && songs_many(idx - s_fake_updir) ? UI_ENTRY_LIST
                                                             : UI_ENTRY_FILE, mark(idx));
}

/* Цвет записи idx, если она на экране: текст там уже верный. */
static void row_attr(u16 idx)
{
    if (idx >= s_top && idx < s_top + UI_LIST_ROWS) ui_entry_attr((u8)(idx - s_top), mark(idx));
}

static void list_draw(void)
{
    u16 idx;
    for (idx = s_top; idx < s_top + UI_LIST_ROWS; ++idx) {
        row_draw(idx);
        bus_service(CARD_FREE);
    }
    ui_scrollbar(s_top - s_first_shown, s_count - s_first_shown);
    plate_pos();
}

/* Окно (s_top) уже сдвинуто на n строк, вниз - больше нуля: сдвинуть экран
   и нарисовать открывшиеся. */
static void list_shift(i8 n)
{
    u8 k = (u8)(n < 0 ? -n : n);
    u16 idx = n < 0 ? s_top : s_top + UI_LIST_ROWS - k;
    ui_scroll_list(n);
    do row_draw(idx++);
    while (--k);
    ui_scrollbar(s_top - s_first_shown, s_count - s_first_shown);
}

/* Курсор на запись idx. Окно стоит - перекрасить две строки; сдвинулось на
   строку - сдвинуть экран и нарисовать открывшуюся; иначе весь список. */
static void cursor_to(u16 idx)
{
    const u16 old = s_cursor, top = s_top;
    if (idx >= s_count) return;

    s_cursor = idx;
    if (s_cursor < s_top) s_top = s_cursor;
    if (s_cursor >= s_top + UI_LIST_ROWS) s_top = s_cursor - UI_LIST_ROWS + 1;
    if (s_top == top + 1 || s_top + 1 == top) {
        list_shift((i8)(s_top - top));
    } else if (s_top != top) {
        list_draw();
        return;
    }
    row_attr(old);
    row_attr(s_cursor);
    plate_pos();
}

/* Страница вперёд или назад: окно и курсор сдвигаются на UI_LIST_ROWS, курсор
   остаётся в той же строке экрана. У края списка окно упирается, курсор
   встаёт на крайнюю запись. */
static void page_move(bool_t down)
{
    u16 c, t;

    if (s_count <= s_first_shown) return;
    if (down) {
        c = s_cursor + UI_LIST_ROWS;
        if (c >= s_count) c = s_count - 1u;
        if (s_top + UI_LIST_ROWS >= s_count) t = s_top;
        else if (s_top + UI_LIST_ROWS * 2u > s_count) t = s_count - UI_LIST_ROWS;
        else t = s_top + UI_LIST_ROWS;
    } else {
        c = s_cursor >= s_first_shown + UI_LIST_ROWS ? s_cursor - UI_LIST_ROWS : s_first_shown;
        t = s_top >= s_first_shown + UI_LIST_ROWS ? s_top - UI_LIST_ROWS : s_first_shown;
    }
    if (t == s_top || c < t || c >= t + UI_LIST_ROWS) { cursor_to(c); return; }
    s_top = t;
    s_cursor = c;
    list_draw();
}

/* Окно на запись t; курсор - на своей записи, пока она видна, иначе на
   краю окна. До SHIFT_MAX строк экран сдвигается, дальше - весь список
   заново. Каталог короче экрана стоит. */
#define SHIFT_MAX 3
static void window_to(u16 t)
{
    const u16 top = s_top;
    if (s_count <= s_first_shown + UI_LIST_ROWS) return;
    if (t > s_count - UI_LIST_ROWS) t = s_count - UI_LIST_ROWS;
    if (t == top) return;
    if (s_cursor < t) s_cursor = t;
    if (s_cursor >= t + UI_LIST_ROWS) s_cursor = t + UI_LIST_ROWS - 1u;
    if (t > top + SHIFT_MAX || top > t + SHIFT_MAX) {
        s_top = t;
        list_draw();
        return;
    }
    /* Новую строку курсора красим до сдвига: на место приезжает цветной. */
    row_attr(s_cursor);
    s_top = t;
    list_shift((i8)(t - top));
    plate_pos();
}

/* -- Сортировка списка --
 *
 * Каталоги вперёд, дальше по имени без учёта регистра.
 * Переставляются только указатели в странице каталога (8 байт с ключом из
 * знаков имени): записи лежат в страницах данных. Сортируется один раз
 * при загрузке каталога, не при перерисовке. Ключи после сортировки -
 * черновик: повторная (каталог дочитан) сначала строит их заново.
 */

void dir_sort_ptrs(u16 n);
void dir_sort_rekey(u16 n);

static void dir_sort(bool_t again)
{
    const u8 saved = (u8)(fat_port_shadow & P7FFD_PAGE_MASK);
    if (fat_dir_count < 2) return;
    fw_dir_page(fat_page_dir);
    if (again) dir_sort_rekey(fat_dir_count);
    else dir_sort_ptrs(fat_dir_count);
    fw_dir_page(saved);
}

/* Каталоги и файлы в плашку. Каталоги в списке впереди: первый файл -
   двоичным поиском, около 10 чтений записи. "." не считается. */
static void plate_counts(void)
{
    u16 lo = s_first_shown, hi = s_count, mid;
    u16 dirs;
    while (lo < hi) {
        mid = lo + (u16)((hi - lo) >> 1);
        ent_get(mid);
        if (!(fat_ent_attr & FW_ATTR_DIR)) hi = mid;
        else lo = (u16)(mid + 1u);
    }
    dirs = lo - s_first_shown;
    s_first_counted = s_first_shown;
    if (dirs) {
        ent_get(s_first_shown);
        if (ent_is_updir()) {
            --dirs;
            ++s_first_counted;
        }
    }
    ui_plate_counts(dirs, s_count - lo);
}

/* -- Кэш каталогов: показанный и его родитель --
 *
 * Две области списка (z80_fw/dir.s) растут навстречу: показанный каталог в
 * одной, его родитель в другой. Подкаталог ложится на место деда; не
 * хватило места - забирает хвост родителя, последние прочитанные записи,
 * по отметкам обхода. Вверх - родитель из памяти: сверяются суммы секторов
 * в начале и в конце каталога (или на месте обрыва), вытесненное
 * дочитывается с отметки. Не сошлось - каталог читается заново.
 */
typedef struct {
    u32 clus;                   /* каталог (корень - 0) или файл образа */
    u16 count, doff;
    u8 dev, valid, img, trunc, full, ncp;
    u16 cur, top;               /* курсор и верх окна при уходе в подкаталог */
    u8 resume[FW_POS_SIZE];     /* место обрыва */
    u8 endp[FW_POS_SIZE];       /* конец каталога */
    u8 cp[FW_CP_MAX * FW_CP_SIZE];
} region_t;
static region_t s_rg[2];
static u8 s_rg_cur;             /* область показанного каталога */
static u32 s_play_clus;         /* кластер играющего: найти его после дочитывания */
/* Вернулись наверх: курсор - на запись с кластером s_seek_clus, ещё до
   отрисовки списка. */
static bool_t s_seek;
static u32 s_seek_clus;

/* Состояние области из библиотеки - в s_rg. */
static void rg_save(void)
{
    region_t *r = &s_rg[s_rg_cur];
    r->count = fat_dir_count;
    r->doff = fat_tab_doff;
    r->full = fat_dir_full;
    r->ncp = fat_cp_n;
}

/* Край чужой области - библиотеке. */
static void rg_limits(void)
{
    const region_t *o = &s_rg[s_rg_cur ^ 1];
    fat_tab_lim = o->doff;
    fat_tab_slots = FW_TAB_MAX - o->count;
}

/* Область k - текущая. */
static void rg_use(u8 k)
{
    region_t *r = &s_rg[k];
    s_rg_cur = k;
    fat_tab_dir = k;
    fat_dir_count = r->count;
    fat_tab_doff = r->doff;
    fat_dir_full = r->full;
    fat_cp_n = r->ncp;
    fat_cp_tab = r->cp;
    rg_limits();
}

static void rg_clear(u8 k)
{
    region_t *r = &s_rg[k];
    r->valid = FALSE;
    r->count = 0;
    r->doff = k ? FW_TAB_DATA_END : 0;
    r->trunc = r->full = r->ncp = 0;
}

/* Обе области пусты, текущая - 0: другое устройство или корень заново. */
static void rg_reset(void)
{
    rg_clear(0);
    rg_clear(1);
    rg_use(0);
}

/* Указатели области k, чьи записи за pos (вверх - выше, вниз - ниже), -
   прочь; порядок остальных тот же. */
static void rg_cut(u8 k, u16 pos)
{
    const u8 saved = (u8)(fat_port_shadow & P7FFD_PAGE_MASK);
    const int step = k ? -8 : 8;
    u8 *p = (u8 *)(k ? 0xFFF0u : 0xC000u);
    u8 *w = p;
    u16 n = s_rg[k].count, v;
    fw_dir_page(fat_page_dir);
    while (n--) {
        v = p[0] | (u16)p[1] << 8;
        if (k ? v >= pos : v < pos) {
            if (w != p) memcpy(w, p, 8);
            w += step;
        }
        p += step;
    }
    fw_dir_page(saved);
}

/* fat_dir_room: отдать подкаталогу хвост родителя - записи с последней
   отметки, за которой они есть. 1 - отдано. */
static u8 rg_room(void)
{
    const u8 k = s_rg_cur ^ 1;
    region_t *o = &s_rg[k];
    const u8 *cp;
    u16 pos;
    while (o->ncp && (u16)(o->ncp - 1u) * FW_CP_STEP >= o->count) --o->ncp;
    if (!o->ncp) return 0;
    --o->ncp;
    cp = o->cp + o->ncp * FW_CP_SIZE;
    pos = cp[0] | (u16)cp[1] << 8;
    rg_cut(k, pos);
    o->count = (u16)o->ncp * FW_CP_STEP;
    o->doff = pos;
    o->trunc = TRUE;
    o->full = FALSE;
    memcpy(o->resume, cp + 2, FW_POS_SIZE);
    rg_limits();
    return 1;
}

static void play_forget(void);

/* Номер записи области с кластером clus или FW_NOT_FOUND. */
static u16 find_clus(u32 clus)
{
    fat_ent_clus = clus;
    fw_find_chr = 0;
    return fw_dir_find(0, fat_dir_count);
}

/* Играющее - в показанном каталоге, а список дочитан и пересортирован:
   номер записи - заново по кластеру. Не нашлось - забыть. */
static void play_refind(void)
{
    u16 k;
    if (!(s_play_marked && s_play_dev == s_dev && s_play_dir == cur_dir_clus())) return;
    s_hist_n = 0;
    k = find_clus(s_play_clus);
    if (k == FW_NOT_FOUND) play_forget();
    else s_play_idx = (u16)(k + (s_depth == 0));
}

static void list_shown(void);

/* Курсор и окно - на запись с кластером s_seek_clus. Сначала там, где она
   стояла при уходе (область помнит); список с тех пор другой - поиском, и
   окно тогда по курсору. */
static void cursor_seek(void)
{
    const region_t *r = &s_rg[s_rg_cur];
    u16 k = r->cur, top = r->top;
    bool_t same = (bool_t)(k < s_count);
    s_seek = FALSE;
    if (same) {
        ent_get(k);
        same = (bool_t)(fat_ent_clus == s_seek_clus);
    }
    if (!same) {
        k = find_clus(s_seek_clus);
        if (k == FW_NOT_FOUND) return;
        k += s_fake_updir;
    }
    if (!same || top < s_first_shown || top > k || k >= top + UI_LIST_ROWS)
        top = k >= s_first_shown + UI_LIST_ROWS ? k - UI_LIST_ROWS + 1u : s_first_shown;
    s_cursor = k;
    s_top = top;
}

static void list_reload(void)
{
    region_t *r = &s_rg[s_rg_cur];
    r->valid = FALSE;
    load_begin();
    if (s_img == VIEW_SONGS ? songs_load() : s_img == VIEW_M3U ? m3u_load() : s_img ? img_load() : fw_dir_load()) {
        rg_save();
        ui_alarm("dir read error");
        s_count = 0;
        return;
    }
    /* До любого fw_dir_get: он читает уже упорядоченный список. У образа
       порядок каталога TR-DOS, у плейлиста - его строк. */
    if (!s_img) dir_sort(FALSE);
    rg_save();
    r->valid = TRUE;
    r->dev = s_dev;
    r->clus = cur_dir_clus();
    r->img = s_img;
    r->trunc = FALSE;
    memcpy(r->endp, fat_dir_endpos, FW_POS_SIZE);
    list_shown();
}

/* Список уже в области: показать. */
static void list_shown(void)
{
    s_lfsr_taps = 0;            /* круг шафла - по новому каталогу */
    ui_click = 0;               /* нажатие - по прежнему списку */
    s_fake_updir = (u8)(s_depth == 0);
    s_count = fat_dir_count + s_fake_updir;

    /* "." в FAT всегда первая, но проверяем явно, а не по порядку. Прятать
       её достаточно тем, что окно списка ниже неё не опускается. */
    s_first_shown = 0;
    if (s_count) {
        ent_get(0);
        if (fat_ent_name[0] == '.' && fat_ent_name[1] == 0) s_first_shown = 1;
    }
    s_cursor = s_first_shown;
    s_top = s_first_shown;
    if (s_seek) cursor_seek();
    plate_counts();
    /* Играющее подсвечивается и очередь идёт только в своём каталоге:
       номер записи в чужом означает чужой файл. Ушли - автопереход
       стоит, трек на плате доигрывает; вернулись - очередь продолжается,
       а доигравший без нас трек сменится сразу (bus_state ENDED). */
    s_here = (bool_t)(s_play_marked && s_play_dev == s_dev && cur_dir_clus() == s_play_dir);
    s_play_active = s_here;
    list_draw();
    if (fat_dir_full) ui_alarm("too many entries, list cut");
}

static void path_draw(void)
{
    const u8 len = s_path_end[s_depth];
    s_path_str[len] = 0;
    ui_draw_path(s_path_str, len);
}

/* Путь и список открытого каталога глубины s_depth. */
static void show_dir(void)
{
    path_draw();
    list_reload();
}

/* Родитель - из своей области вместо чтения: тот же каталог, суммы
   сошлись, вытесненное дочитано. FALSE - читать заново (область
   показанного - уже его). */
static bool_t rg_parent(void)
{
    region_t *r;
    rg_clear(s_rg_cur);
    rg_use(s_rg_cur ^ 1);
    r = &s_rg[s_rg_cur];
    if (!r->valid || r->img || r->dev != s_dev || r->clus != cur_dir_clus() || !r->ncp) return FALSE;
    if (fw_dir_seek(r->cp + 2)) return FALSE;
    if (r->trunc) {
        load_begin();
        if (fw_dir_seek(r->resume) || fw_dir_cont()) return FALSE;
        rg_save();
        r->trunc = FALSE;
        memcpy(r->endp, fat_dir_endpos, FW_POS_SIZE);
        dir_sort(TRUE);
        play_refind();
    } else if (!r->full && fw_dir_seek(r->endp)) {
        return FALSE;
    }
    path_draw();
    list_shown();
    return TRUE;
}

/* Подкаталог - в область деда: родитель остаётся в памяти. */
static void rg_child(void)
{
    rg_save();
    s_rg[s_rg_cur].cur = s_cursor;
    s_rg[s_rg_cur].top = s_top;
    rg_clear(s_rg_cur ^ 1);
    rg_use(s_rg_cur ^ 1);
}

/* Открыть каталог глубины s_depth заново от корня и показать. Хранить
   открытым только текущий каталог дешевле, чем держать состояние обхода на
   каждый уровень; каталогов на пути единицы, лишние чтения незаметны. */
static bool_t reopen(void)
{
    u8 i;
    if (fw_dir_open_root()) {
        ui_alarm("no root");
        return FALSE;
    }
    for (i = 0; i < s_depth; ++i) {
        fat_ent_clus = s_path[i];
        if (fw_dir_open_ent()) {
            ui_alarm("dir open error");
            return FALSE;
        }
    }
    show_dir();
    return TRUE;
}

/** Открыть корень устройства и показать его. Путь - "/ИМЯ/". */
static void go_root(void)
{
    char *end;
    s_depth = 0;
    s_path_str[0] = '/';
    end = copy_name(s_path_str + 1, s_dev_name[s_dev], NAME_KEEP);
    *end = '/';
    s_path_end[0] = (u8)(end + 1 - s_path_str);
    rg_reset();
    (void)reopen();
}

/** Список устройств, курсор на устройстве cur. */
static void show_devices(u8 cur)
{
    s_in_dev = FALSE;
    s_play_active = FALSE;
    s_here = FALSE;
    s_count = FW_DEV_COUNT;
    s_first_shown = 0;
    s_first_counted = 0;
    ui_plate_counts(0, 0);
    s_cursor = cur < FW_DEV_COUNT ? cur : 0;
    s_top = 0;
    ui_draw_path("/", 1);
    list_draw();
}

/**
 * Войти в устройство: поднять карту и том, если смонтирован чужой, и
 * показать корень. Играющий трек с другого устройства не прерывается.
 */
static void open_dev(u8 dev)
{
    if (dev != s_dev) {
        s_dev = DEV_NONE;
        sd_use(dev);
        if (fw_sd_init()) { ui_alarm("no card"); return; }
        if (fw_mount())   { ui_alarm("no fat32"); return; }
        s_dev = dev;
    }
    s_in_dev = TRUE;
    go_root();
}

/* Уровень пути вниз - запись под курсором. Запомнить, откуда пришли: у FAT
   в подкаталоге есть "..", но у корня его нет, и вести учёт самим
   надёжнее, чем разбирать особый случай. Имя копируем до открытия: оно
   затрёт fat_ent_*. FALSE - глубже некуда. */
static bool_t path_push(void)
{
    char *end;
    if (s_depth + 1 >= MAX_DEPTH) return FALSE;
    s_path[s_depth] = fat_ent_clus;
    end = copy_name(s_path_str + s_path_end[s_depth], fat_ent_name, NAME_KEEP);
    *end = '/';
    s_path_end[s_depth + 1] = (u8)(end + 1 - s_path_str);
    ++s_depth;
    return TRUE;
}

/** Войти в каталог под курсором. */
static void go_into(void)
{
    /* Нулевой кластер - не каталог: так в FAT32 записан ".." первого
       уровня, и означает он корень. Ходить наверх - дело go_up. */
    if (fat_ent_clus == 0) { ui_alarm("bad dir"); return; }

    if (!path_push()) return;
    if (fw_dir_open_ent()) {
        ui_alarm("dir open error");
        --s_depth;
        return;
    }
    rg_child();
    show_dir();
}

/** Подняться на уровень выше. */
static void go_up(void)
{
    if (!s_in_dev) return;
    if (s_depth == 0) { show_devices(s_dev); return; }
    --s_depth;
    s_img = FALSE;
    /* Курсор на тот каталог или образ, из которого вышли, а не в начало
       списка: по кластеру, а не по имени - имя в записи обрезано и в своём
       регистре, а первый кластер у каталога и файла свой. Ставит его
       list_shown, до отрисовки. */
    s_seek_clus = s_path[s_depth];
    s_seek = TRUE;
    if (!rg_parent()) (void)reopen();
    s_seek = FALSE;
}

/** Войти в образ TRD или SCL под курсором; не прочитался - назад. */
static void go_into_image(void)
{
    if (!path_push()) return;
    rg_child();
    s_img = VIEW_IMG;
    show_dir();
    if (!s_count) go_up();
}

/** Войти в список песен view - запись в fat_ent_*; пустой - назад. */
static void go_into_list(u8 view)
{
    if (!path_push()) return;
    rg_child();
    s_img = view;
    show_dir();
    if (s_count <= 1) go_up();
}

/** Войти в плейлист под курсором: строки - песни его KSS. */
static void go_into_m3u(void)
{
    if (m3u_open(s_cursor - s_fake_updir)) { ui_alarm("no kss for m3u"); return; }
    ent_get(s_cursor);
    go_into_list(VIEW_M3U);
}

/* -- Плеер -- */

/* Играющее забыто: автопереход выключен, подсветки нет. */
static void play_forget(void)
{
    s_play_active = FALSE;
    s_play_marked = FALSE;
    s_here = FALSE;
}

/**
 * Отдать плате запись idx списка; она читается в fat_ent_* здесь же.
 *
 * Сброс перед стартом обязателен: только он останавливает то, что плата
 * играет сейчас, а память трека у неё одна.
 */
static void play_entry(u16 idx)
{
    const u16 was = s_play_idx;
    u32 size;
    u16 song = 0xFFFF, seconds = 0;
    u8 fade = 0;
    bool_t unnamed = FALSE;
    const char *name = s_playing, *title = s_playing;

    ent_get(idx);
    s_play_clus = fat_ent_clus;
    if (s_img >= VIEW_M3U) {
        /* Строка плейлиста или песня файла: играет файл списка, песня - из
           записи. */
        song = M3U_SONG(fat_ent_clus);
        seconds = M3U_SECONDS(fat_ent_clus);
        fade = (u8)fat_ent_size;
        unnamed = SONG_UNNAMED(fat_ent_size);
        fat_ent_clus = m3u_kss_clus;
        fat_ent_size = m3u_kss_size;
    }
    size = fat_ent_size;

    /* Подсветка X2 прежней пары гаснет; число чипов - заново от платы. */
    ui_chips = 0;
    if (s_pair_lit) { s_pair_lit = FALSE; row_attr((u16)(was + 1u)); }

    copy_name(s_playing, fat_ent_name, sizeof(s_playing));
    if (song != 0xFFFF) {
        /* Точка, добавленная m3u_load к названию с точкой. */
        char *e = s_playing;
        while (*e) ++e;
        if (e != s_playing && e[-1] == '.') e[-1] = 0;
    }
    s_play_attr = fat_ent_attr;

    img_play(s_img == VIEW_IMG);
    if (fw_open()) {
        /* "ovf" - отрезков больше, чем держит страница, иначе карта не
           ответила. */
        ui_alarm(fat_ext_overflow ? "open failed: ovf" : "open failed: io");
        play_forget();
        row_attr(was);
        return;
    }

    bus_reset();
    if (s_img == VIEW_SONGS) {
        /* FILE - имя файла и номер песни; у "Song N" название - от платы. */
        char *e = copy_name(s_play_file, s_song_file, SONG_FILE_LEN);
        *e++ = ' ';
        *e++ = '#';
        *put_num(e, idx) = 0;
        name = s_play_file;
        if (unnamed) title = 0;
    }
    if (song != 0xFFFF) bus_song(song, seconds, fade);
    /* Размер плата должна знать заранее, чтобы понимать, где конец файла.
       Перемотка здесь бесплатна (fw_seek встаёт куда угодно), поэтому
       порядок - по воспроизведению, а не по файлу. */
    bus_start(size, BUS_LOAD_BY_PLAYBACK);
    /* После bus_start: иначе строка инфо начинается с названия плеера. */
    ui_set_file(name, size);
    if (song != 0xFFFF) ui_title = title;

    s_play_idx = idx;
    s_play_active = TRUE;
    s_play_dir = cur_dir_clus();
    s_play_dev = s_dev;
    s_play_marked = TRUE;
    s_here = TRUE;
    s_quiet_from = fw_ticks;
    row_attr(was);

    /* Курсор - на играющую запись, последним: перерисовка списка затирает
       fat_ent_*, откуда выше взяты имя и размер. */
    cursor_to(idx);
}

/** Enter на записи под курсором: каталог - войти, файл - играть. */
static void play_selected(void)
{
    /* ".." - это подъём, а не вход: кластер ".." первого уровня нулевой:
       это корень, а не номер кластера. */
    if (ent_is_updir()) { go_up(); return; }
    if (fat_ent_attr & FW_ATTR_DIR) { go_into(); return; }
    /* У файла образа тип в один знак: образом он не окажется. */
    if (img_is_image(fat_ent_name)) { go_into_image(); return; }
    if (m3u_is(fat_ent_name)) { go_into_m3u(); return; }
    if (!s_img && songs_many(s_cursor - s_fake_updir)) {
        copy_name(s_song_file, fat_ent_name, SONG_FILE_LEN - 5); /* место под " #256" */
        songs_open();
        go_into_list(VIEW_SONGS);
        return;
    }
    /* KSS с одноимённым плейлистом сам не играет: курсор - на плейлист, и
       в него. */
    {
        const u16 j = m3u_sibling();
        if (j != 0xFFFF) {
            cursor_to(j + s_fake_updir);
            ent_get(s_cursor);
            go_into_m3u();
            return;
        }
        ent_get(s_cursor);
    }
    s_rejects = 0;
    play_entry(s_cursor);
}

/** Запись i - файл для очереди: не каталог, не плейлист, не файл с
    несколькими песнями и не KSS при одноимённом плейлисте. Оставляет её в
    fat_ent_* (is_twin). */
static bool_t is_file(u16 i)
{
    ent_get(i);
    if ((fat_ent_attr & FW_ATTR_DIR) || m3u_is(fat_ent_name)) return FALSE;
    if (!s_img && songs_many(i - s_fake_updir)) return FALSE;
    if (m3u_sibling() != 0xFFFF) return FALSE;
    ent_get(i);
    return TRUE;
}

/* Расширение .tfc или .tfd: с точки. */
static bool_t is_tfm(const char *e)
{
    return (bool_t)(ASCII_FOLD(e[1]) == 't' && ASCII_FOLD(e[2]) == 'f' && (ASCII_FOLD(e[3]) == 'c' || ASCII_FOLD(e[3]) == 'd') && !e[4]);
}

/**
 * Запись i в fat_ent_* - вторая половина сыгранного: X2 за парой X1, если
 * плата сыграла её на двух чипах, или та же песня в TFC и TFD подряд.
 */
static bool_t is_twin(u16 i)
{
    const char *a = s_playing, *b = fat_ent_name;
    if (i != s_play_idx + 1u) return FALSE;
    if (s_play_attr & FW_ATTR_PAIR) return (bool_t)(ui_chips >= 2);
    while (*a && *a == *b && *a != '.') { ++a; ++b; }
    return (bool_t)(*a == '.' && *b == '.' && is_tfm(a) && is_tfm(b));
}

/* -- QAOP и Kempston -- */

/* Порт Kempston: единица - нажато, разряды 0-7: вправо, влево, вниз, вверх,
   FIRE, FIRE2..FIRE4. 0xFF - джойстика нет. */
__sfr __at(0x1F) s_kempston;
#define KEMP_RIGHT 0x01
#define KEMP_LEFT  0x02
#define KEMP_DOWN  0x04
#define KEMP_UP    0x08

/* Направления повторяются, как стрелки клавиатуры, огонь -
   нет. Кадры прерывания. */
#define PAD_REP_DELAY 15
#define PAD_REP_EVERY 3

static const u8 s_pad_keys[8] = {FW_KEY_RIGHT, FW_KEY_LEFT, FW_KEY_DOWN, FW_KEY_UP, FW_KEY_ENTER, FW_KEY_SPACE, 'f', 'm'};
#define PAD_NO_REP 0xFF
static u8 s_pad_prev, s_pad_rep = PAD_NO_REP; /* повторяемое направление: номер разряда */
static u8 s_pad_rep_mask;       /* и его разряд */
static u16 s_pad_time;
static u8 s_pad_frame;          /* кадр последнего опроса джойстика и QAOP */

/* Нажатое сейчас в разрядах Kempston: джойстик и QAOP - стандартное
   управление Спектрума. Матрица - нулём нажатая. */
static u8 pad_bits(void)
{
    u8 b = s_kempston;
    if (b == 0xFF) b = 0;
    if (FW_KBD_DOWN(FW_KBD_SS)) return b; /* с SYMBOL SHIFT это буквы прыжка */
    if (FW_KBD_DOWN(FW_KBD_Q)) b |= KEMP_UP;
    if (FW_KBD_DOWN(FW_KBD_A)) b |= KEMP_DOWN;
    if (FW_KBD_DOWN(FW_KBD_O)) b |= KEMP_LEFT;
    if (FW_KBD_DOWN(FW_KBD_P)) b |= KEMP_RIGHT;
    return b;
}

/** Код клавиши от джойстика и QAOP: свежее нажатие или повтор; 0 - нет. */
static u8 pad_key(void)
{
    const u8 b = pad_bits(), fresh = (u8)(b & ~s_pad_prev);
    u8 i, m;
    s_pad_prev = b;
    if (!b) return 0;           /* ничего не нажато: ни свежего, ни повтора */
    for (i = 0, m = 1; fresh && i < 8; ++i, m <<= 1) {
        if (fresh & m) {
            s_pad_rep = i < 4 ? i : PAD_NO_REP;
            s_pad_rep_mask = m;
            s_pad_time = (u16)(fw_ticks + PAD_REP_DELAY);
            return s_pad_keys[i];
        }
    }
    if (s_pad_rep == PAD_NO_REP || !(b & s_pad_rep_mask) || !TICKS_REACHED16(s_pad_time)) return 0; /* срок не наступил */
    s_pad_time = (u16)(fw_ticks + PAD_REP_EVERY);
    return s_pad_keys[s_pad_rep];
}

/**
 * Enter на играющем треке (или на X2 его пары), пока он не доиграл, - пауза
 * и продолжение: плата гасит выход затуханием и перестаёт звать движок,
 * позиция стоит. Пока трек грузится, Enter на нём ничего не делает: второй
 * нажим (дребезг, автоповтор) иначе ставил ещё не начатый трек на паузу.
 */
static bool_t on_playing(void)
{
    return (bool_t)(s_play_active && s_here && bus_board_found && bus_state != BUS_STATE_ENDED &&
                    (s_cursor == s_play_idx || (s_pair_lit && s_cursor == s_play_idx + 1u)));
}

/** Следующий номер шафла; s_count, если файлов нет. */
static u16 shuffle_next(void)
{
    u16 n, idx;
    if (!s_lfsr_taps) {
        u8 w = 0;
        u16 mask = 3;
        while (mask < s_count) { mask = (u16)(mask << 1 | 1u); ++w; }
        s_lfsr_taps = s_taps[w];
        /* Начало круга - от часов, любое из 1..mask. */
        s_lfsr = fw_ticks & mask;
        if (!s_lfsr) s_lfsr = 1;
    }
    for (n = 0; n < SHUFFLE_MAX_STEPS; ++n) {
        s_lfsr = (u16)((s_lfsr >> 1) ^ ((s_lfsr & 1u) ? s_lfsr_taps : 0u));
        idx = (u16)(s_lfsr - 1u);
        if (idx < s_count && idx >= s_first_shown && is_file(idx)) return idx;
    }
    return s_count;
}

/** Шафл: номер сыгранного - в историю для B. */
static void hist_push(u16 idx)
{
    s_hist[s_hist_at] = idx;
    s_hist_at = (u8)((s_hist_at + 1u) % HIST_N);
    if (s_hist_n < HIST_N) ++s_hist_n;
}

/**
 * B: трек играет дольше RESTART_SEC - заново с начала; иначе предыдущий:
 * в шафле - сыгранный перед ним, по списку - файл выше, по кругу, если
 * повтор не "один раз".
 */
static void play_prev(void)
{
    u16 i = s_play_idx, n;
    if (!s_play_active || !s_here) return;
    s_rejects = 0;
    if (bus_state == BUS_STATE_PLAYING && (bus_pos_min || bus_pos_sec >= RESTART_SEC)) {
        play_entry(i);
        return;
    }
    if (s_repeat == REP_SHUFFLE) {
        if (!s_hist_n) return;
        --s_hist_n;
        s_hist_at = (u8)((s_hist_at + HIST_N - 1u) % HIST_N);
        i = s_hist[s_hist_at];
        if (i < s_count && is_file(i)) play_entry(i);
        return;
    }
    for (n = s_count - s_first_shown; n; --n) {
        if (i <= s_first_shown) {
            if (s_repeat == REP_ONCE) return;
            i = s_count;
        }
        if (is_file(--i)) { play_entry(i); return; }
    }
}

/** Esc: стоп - плата перестаёт играть, автопереход выключен. */
static void play_stop(void)
{
    /* И из чужого каталога: там автопереход стоит, а трек на плате играет. */
    if (!s_play_marked) return;
    bus_reset();
    play_forget();
    row_attr(s_play_idx);
}

/** Курсор - на следующую за ним запись с буквы c, по кругу; ".." мимо. */
static void jump_letter(char c)
{
    /* Записи области: строка списка минус s_fake_updir. С записи за
       курсором до конца, потом с начала по курсор. */
    const u16 from = s_cursor + 1u - s_fake_updir;
    u16 k;
    if (!s_in_dev || !fat_dir_count) return;
    fw_find_chr = (u8)(c >= 'a' && c <= 'z' ? c - 0x20 : c);
    k = fw_dir_find(from, fat_dir_count - from);
    if (k == FW_NOT_FOUND) k = fw_dir_find(0, from);
    if (k != FW_NOT_FOUND) cursor_to(k + s_fake_updir);
}

static bool_t s_board_volume; /* плата умеет громкость: версия 0.60 и новее */

/** Пункт show строки инфо; режим V держится ещё VOL_FRAMES. */
static void vol_show(u8 show)
{
    ui_volume(show);
    s_vol_end = (u16)(fw_ticks + VOL_FRAMES);
}

/** Громкость и AUTO - на плату и на экран; show - пункт строки инфо. */
static void vol_set(u8 show)
{
    bus_transport((u8)(BUS_TRANS_VOLUME | (ui_vol_auto ? BUS_VOLUME_AUTO : 0) | ui_vol));
    vol_show(show);
}

/** Режим V кончается, если клавиши не жали VOL_FRAMES кадров. */
static void vol_mode_expire(void)
{
    if (s_vol_mode && TICKS_REACHED16(s_vol_end)) s_vol_mode = FALSE;
}

/** Клавиша в режиме V: TRUE - её съел режим. Вверх, вниз - громкость,
    влево, вправо - AUTO выключить, включить; прочее - выход из режима. */
static bool_t vol_key(u8 key)
{
    if (!s_vol_mode || !key) return FALSE;
    if (key == FW_KEY_UP && ui_vol < UI_VOL_MAX) ++ui_vol;
    else if (key == FW_KEY_DOWN && ui_vol > 1) --ui_vol;
    else if (key == FW_KEY_LEFT || key == FW_KEY_RIGHT) {
        ui_vol_auto = (bool_t)(key == FW_KEY_RIGHT);
        vol_set(UI_SHOW_AUTO);
        return TRUE;
    } else if (key != FW_KEY_UP && key != FW_KEY_DOWN) {
        s_vol_mode = FALSE;
        return FALSE;
    }
    vol_set(UI_SHOW_VOLUME);
    return TRUE;
}

#define NEXT_AUTO FALSE /* трек доиграл: в режиме "один" - он же заново */
#define NEXT_SKIP TRUE  /* пропуск: и в режиме "один" дальше по списку */

/**
 * Трек доиграл или пропущен - следующий по режиму повтора, каталоги
 * пропускаются. skip - пропуск клавишей: и в режиме "один" идём дальше.
 */
static void play_next(bool_t skip)
{
    u16 i = s_play_idx, n;

    ui_flash(UI_FLASH_NEXT);
    if (s_repeat == REP_ONE && !skip && is_file(i)) { play_entry(i); return; }
    if (s_repeat == REP_SHUFFLE) {
        i = shuffle_next();
        if (i < s_count) { hist_push(s_play_idx); play_entry(i); return; }
    } else {
        /* Со следующей по кругу до играющей включительно; "один раз" - до
           конца каталога. */
        for (n = s_count - s_first_shown; n; --n) {
            if (++i >= s_count) {
                if (s_repeat == REP_ONCE) break;
                i = s_first_shown;
            }
            if (is_file(i) && !is_twin(i)) { play_entry(i); return; }
        }
    }

    s_play_active = FALSE;
}

/* -- Главный цикл -- */

/* Фатальная ошибка старта: показать и дождаться клавиши. Без ожидания
 * сообщение не прочитать: после выхода из main - rst 0, и экран гаснет. */
static void fatal(const char *text)
{
    ui_alarm(text);
    while (fw_kbd_get() == 0) ui_update();
}

/** Клавиша с клавиатуры, иначе с джойстика и QAOP; 0 - нет. Буквы -
    строчными (коды FW_KEY_* ниже 'A'); QAOP буквами не нужны: стрелками их
    отдаст pad_key. Джойстик и матрицу прерывание обновляет раз в кадр -
    и pad_key зовётся раз в кадр, а не на каждом круге главного цикла. */
static u8 read_key(void)
{
    u8 key = fw_kbd_get();
    key = (u8)ASCII_LOWER(key);
    if (key == 'q' || key == 'a' || key == 'o' || key == 'p') key = 0;
    if (key || (u8)fw_ticks == s_pad_frame) return key;
    s_pad_frame = (u8)fw_ticks;
    return pad_key();
}

/** AUTO на значке - как плата говорит в позиции трека (не в режиме V). */
static void vol_auto_follow(void)
{
    if (!s_vol_mode && bus_session_started && bus_auto_volume != ui_vol_auto) {
        ui_vol_auto = bus_auto_volume;
        ui_volume(0);
    }
}

static void on_key(u8 key);

/** Мышь: колесо листает список, нажатие - код клавиши, 0 - уже сделано. */
static u8 mouse_key(void)
{
    const i8 w = ui_wheel;
    const u8 k = ui_click;
    u16 i;
    static u8 s_frame;
    if (w && s_frame != (u8)fw_ticks) {
        /* Чем больше накручено, тем крупнее шаг. Он идёт два-три
           кадра и начинается с начала кадра - ход ровный. */
        const u8 n = (u8)(w < 0 ? -w : w), step = n > 8 ? 3 : n > 3 ? 2 : 1;
        i = s_top;
        if (w < 0) {
            ui_wheel += step;
            window_to(i + step);
        } else {
            ui_wheel -= step;
            window_to(i > s_first_shown + step ? i - step : s_first_shown);
        }
        if (s_top == i) ui_wheel = 0; /* край списка */
        s_frame = (u8)fw_ticks;
    }
    if (!k) return 0;
    ui_click = 0;
    if (k < UI_CLICK_VOL) return k;
    if (k >= UI_CLICK_ROW) {
        i = s_top + (k - UI_CLICK_ROW);
        if (i == s_cursor) return FW_KEY_ENTER;
        cursor_to(i);
    } else if (k == UI_CLICK_BAR) {
        window_to(s_first_shown + ui_scroll_at());
    } else if (k == UI_CLICK_PLAY) {
        if (!s_play_marked || bus_state > BUS_STATE_PLAYING) return FW_KEY_ENTER;
        if (bus_state == BUS_STATE_PLAYING) bus_transport(BUS_TRANS_PAUSE);
    } else {
        /* Громкость - как клавишей V, стрелки дальше меняют её же. */
        on_key('v');
        if (!s_vol_mode) return 0;
        if (k == UI_CLICK_AUTO) ui_vol_auto = (bool_t)!ui_vol_auto;
        else ui_vol = (u8)(k - UI_CLICK_VOL);
        vol_set(k == UI_CLICK_AUTO ? UI_SHOW_AUTO : UI_SHOW_VOLUME);
    }
    return 0;
}

/** Клавиша главного цикла. */
static void on_key(u8 key)
{
    switch (key) {
    case FW_KEY_UP:    if (s_cursor > s_first_shown) cursor_to(s_cursor - 1u); break;
    case FW_KEY_DOWN:  cursor_to(s_cursor + 1u); break;
    /* Влево/вправо - страница назад и вперёд: в длинном каталоге
       построчно долго, а прыжок в начало или конец мало что даёт. */
    case FW_KEY_LEFT:  page_move(FALSE); break;
    case FW_KEY_RIGHT: page_move(TRUE); break;
    case FW_KEY_ENTER:
        if (!s_in_dev) open_dev((u8)s_cursor);
        else if (on_playing()) {
            if (bus_state == BUS_STATE_PLAYING) bus_transport(BUS_TRANS_PAUSE);
        }
        else if (s_count) { ent_get(s_cursor); play_selected(); }
        break;
    case FW_KEY_DEL:
        go_up();
        break;
    case FW_KEY_SPACE:
        /* Пропустить трек. Играет он или уже доиграл - неважно:
           play_next просто идёт дальше по списку. */
        if (s_play_active) {
            s_rejects = 0;
            play_next(NEXT_SKIP);
        }
        break;
    case 'm':
        s_repeat = (u8)((s_repeat + 1u) & 3u);
        s_lfsr_taps = 0;
        ui_set_repeat(s_repeat);
        ui_flash(UI_FLASH_REPEAT);
        break;
    case 'h':
        ui_help();
        break;
    case 'b':
        play_prev();
        break;
    case 'v':
        /* Старая плата команду громкости молча отбросит: режима нет. */
        if (!bus_board_found || !s_board_volume) {
            ui_volume(UI_SHOW_NONE);
            break;
        }
        s_vol_mode = TRUE;
        vol_show(UI_SHOW_VOLUME);
        break;
    case FW_KEY_ESC:
        play_stop();
        break;
    case 'f':
        /* Перемотка вперёд на шаг. Плата гасит выход, прогоняет тики и
           возвращает звук; нажатия копятся. Назад движок не умеет. */
        if (s_play_active && bus_board_found && bus_seek_ok) {
            bus_transport(BUS_TRANS_FORWARD);
            ui_flash(UI_FLASH_FORWARD);
        }
        break;
    default:
        break;
    }
}

/** Ответ платы, пара X1/X2, конец трека и отказ файла. */
static void serve_board(void)
{
    const u8 frame = (u8)fw_ticks;
    u8 ev = bus_poll(), next = ev;
    serve(ev);
    /* За окном плата выставляет до двух кадров телеметрии и следующее окно:
       разобрать их подряд, пока они есть и кадр экрана тот же, - без
       круга главного цикла на каждый. Клавиши ждут не дольше кадра. */
    while (next != BUS_EV_NONE && (u8)fw_ticks == frame) {
        next = bus_poll_now(CARD_FREE);
        serve(next);
    }
    /* Пара X1 и X2 играет на двух чипах (строка чипов 0x1B) - X2
       подсвечена как играющая. */
    if ((bool_t)((s_play_attr & FW_ATTR_PAIR) && ui_chips >= 2) != s_pair_lit) {
        s_pair_lit = (bool_t)!s_pair_lit;
        row_attr((u16)(s_play_idx + 1u));
    }
    if (ev != BUS_EV_NONE || !s_play_active || bus_state != BUS_STATE_LOADING) s_quiet_from = fw_ticks;

    if (s_play_active) {
        if (bus_state == BUS_STATE_PLAYING) s_rejects = 0;
        /* Трек доиграл. bus_state приходит с телеметрией позиции,
           а bus_start сразу ставит его в "загрузку" - так что
           второй раз на том же ENDED мы не сработаем. */
        if (bus_state == BUS_STATE_ENDED) {
            play_next(NEXT_AUTO);
        } else if (bus_state == BUS_STATE_FAILED || (u16)(fw_ticks - s_quiet_from) > SESSION_FRAMES) {
            /* Файл не принят: плата говорит это сама или молчит
               на загрузке дольше SESSION_FRAMES кадров. */
            if (++s_rejects < REJECT_MAX) {
                ui_alarm("file rejected");
                play_next(NEXT_SKIP);
            } else {
                ui_alarm(STR(REJECT_MAX) " files rejected in a row, stopped");
                s_rejects = 0;
                s_play_active = FALSE;
            }
        }
    }
}

void main(void)
{
    static u8 s_ui_frame;
    u8 key;
    char letter;

    /* Страницы под отрезки файла, указатели каталога и его записи: банки
       2 и 5 уже видны в других окнах, 1 - интерфейс. */
    fat_port_shadow = P7FFD_ROM48; /* страница 0, экран 5, ПЗУ 48К */
    fat_page_work = 0;
    fat_page_dir = 6;
    fat_page_data[0] = 3;
    fat_page_data[1] = 4;
    fw_tab_reset();
    fat_dir_room = rg_room;
    rg_reset();

    /* Большой каталог читается секундами: плату обслуживать изнутри. */
    fat_dir_hook = dir_load_tick;
    fw_irq_init();
    ui_init();

    if (fw_page_check()) { fatal("bad pages"); goto done; }

    /* Плата может и не отозваться - навигатор от этого работать не
       перестанет, просто играть будет нечему. */
    bus_ping();
    s_board_volume = ui_board();
    ui_update();

    show_devices(FW_DEV_ZC);

    for (;;) {
        key = read_key();
        if (!key) key = mouse_key();
        letter = ui_letter();
        if (letter) jump_letter(letter);
        vol_mode_expire();
        if (vol_key(key)) key = 0;
        vol_auto_follow();
        on_key(key);

        /* Обслужить плату. Это же и есть пауза главного цикла -
           клавиатуру опрашивает прерывание. Трек кончился или нет,
           навигатору всё равно: список остаётся живым. */
        if (bus_board_found) serve_board();
        else fw_wait_frames(1);
        /* Анимация экрана - раз в кадр; сам вызов идёт через страницу
           интерфейса, поэтому кадр сверяется здесь. */
        if ((u8)fw_ticks != s_ui_frame) {
            s_ui_frame = (u8)fw_ticks;
            ui_update();
        }
    }

done:
    /* Сюда - только ошибка старта, до bus_ping(): выхода из плеера нет. */
    fw_irq_stop();
}
