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

#include "fw.h"
#include "ui.h"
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
static char s_path_str[MAX_DEPTH * NAME_KEEP + 2];
static u8 s_path_end[MAX_DEPTH];

/* Первая показываемая запись: "." - ссылка каталога на самого себя,
   смотреть в ней нечего. Прошивка её отдаёт намеренно, решать нам. */
static u16 s_first_shown;
/* Первая запись, которую считает плашка: ".." - не каталог, а выход вверх. */
static u16 s_first_counted;

static char s_playing[32];      /* имя того, что играет */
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

static bool_t s_img;            /* показан каталог образа (уровень s_depth) */

/* Перемотка бесплатна: fw_seek встаёт на любую позицию. Окно уходит
   в порт порциями по сектору, подряд: плата считает байты порта, порции
   для неё не видны. При сбое чтения часть окна уже ушла, NAK - поверх. */
static u8 s_chunk[512];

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
        n = (u16)sizeof(s_chunk);
    }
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

/* Вызов из цикла чтения каталога. */
static void dir_load_tick(void)
{
    bus_service(CARD_BUSY);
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
    ui_draw_entry(row, fat_ent_name, (u8)((fat_ent_attr & FW_ATTR_DIR) != 0), mark(idx));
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
        ui_scroll_list((bool_t)(s_top > top));
        row_draw(s_top > top ? s_top + UI_LIST_ROWS - 1 : s_top);
        ui_scrollbar(s_top - s_first_shown, s_count - s_first_shown);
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

/* -- Сортировка списка --
 *
 * Каталоги вперёд, дальше по имени без учёта регистра.
 * Переставляется только таблица указателей: записи лежат в своей
 * странице, указатель два байта против десятков у записи. Сортируется один
 * раз при загрузке каталога, не при перерисовке.
 */

void dir_sort_ptrs(u16 n);

static void dir_sort(void)
{
    const u8 saved = (u8)(fat_port_shadow & P7FFD_PAGE_MASK);
    if (fat_dir_count < 2) return;
    fw_dir_page(fat_page_dir);
    dir_sort_ptrs(fat_dir_count);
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

static void list_reload(void)
{
    s_lfsr_taps = 0;            /* круг шафла - по новому каталогу */
    if (s_img ? img_load() : fw_dir_load()) {
        ui_alarm("dir read error");
        s_count = 0;
        return;
    }
    /* До любого fw_dir_get: он читает уже упорядоченный список. У образа
       порядок каталога TR-DOS. */
    if (!s_img) dir_sort();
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
    plate_counts();
    /* Играющее подсвечивается и очередь идёт только в своём каталоге:
       номер записи в чужом означает чужой файл. Ушли - автопереход
       стоит, трек на плате доигрывает; вернулись - очередь продолжается,
       а доигравший без нас трек сменится сразу (bus_state ENDED). */
    s_here = (bool_t)(s_play_marked && s_play_dev == s_dev && cur_dir_clus() == s_play_dir);
    s_play_active = s_here;
    list_draw();
}

/* Путь и список открытого каталога глубины s_depth. */
static void show_dir(void)
{
    const u8 len = s_path_end[s_depth];
    s_path_str[len] = 0;
    ui_draw_path(s_path_str, len);
    list_reload();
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
    show_dir();
}

/** Подняться на уровень выше. */
static void go_up(void)
{
    u32 came_from;
    u16 k;

    if (!s_in_dev) return;
    if (s_depth == 0) { show_devices(s_dev); return; }
    --s_depth;
    s_img = FALSE;
    came_from = s_path[s_depth];
    if (!reopen()) return;

    /* Курсор на тот каталог или образ, из которого вышли, а не в начало
       списка: по кластеру, а не по имени - имя в записи обрезано и в своём
       регистре, а первый кластер у каталога и файла свой. */
    for (k = s_first_shown; k < s_count; ++k) {
        ent_get(k);
        if (fat_ent_clus == came_from) {
            cursor_to(k);
            return;
        }
    }
}

/** Войти в образ TRD или SCL под курсором; не прочитался - назад. */
static void go_into_image(void)
{
    if (!path_push()) return;
    s_img = TRUE;
    show_dir();
    if (!s_count) go_up();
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

    ent_get(idx);
    size = fat_ent_size;

    /* Подсветка X2 прежней пары гаснет; число чипов - заново от платы. */
    ui_chips = 0;
    if (s_pair_lit) { s_pair_lit = FALSE; row_attr((u16)(was + 1u)); }

    copy_name(s_playing, fat_ent_name, sizeof(s_playing));
    s_play_attr = fat_ent_attr;

    img_play(s_img);
    if (fw_open()) {
        /* "ovf" - отрезков больше, чем держит страница, иначе карта не
           ответила. */
        ui_alarm(fat_ext_overflow ? "open failed: ovf" : "open failed: io");
        play_forget();
        row_attr(was);
        return;
    }

    bus_reset();
    /* Размер плата должна знать заранее, чтобы понимать, где конец файла.
       Перемотка здесь бесплатна (fw_seek встаёт куда угодно), поэтому
       порядок - по воспроизведению, а не по файлу. */
    bus_start(size, BUS_LOAD_BY_PLAYBACK);
    /* После bus_start: иначе строка инфо начинается с названия плеера. */
    ui_set_file(s_playing, size);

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
    s_rejects = 0;
    play_entry(s_cursor);
}

/** Запись i - файл, а не каталог. Оставляет её в fat_ent_* (is_twin). */
static bool_t is_file(u16 i)
{
    ent_get(i);
    return (bool_t)(!(fat_ent_attr & FW_ATTR_DIR));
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
static u16 s_pad_time;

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
    u8 i;
    s_pad_prev = b;
    for (i = 0; i < 8; ++i) {
        if (fresh & (u8)(1u << i)) {
            s_pad_rep = i < 4 ? i : PAD_NO_REP;
            s_pad_time = (u16)(fw_ticks + PAD_REP_DELAY);
            return s_pad_keys[i];
        }
    }
    if (s_pad_rep == PAD_NO_REP || !(b & (u8)(1u << s_pad_rep)) || !TICKS_REACHED16(s_pad_time)) return 0; /* срок не наступил */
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
    if (!s_play_active) return;
    bus_reset();
    play_forget();
    row_attr(s_play_idx);
}

/* Буква по месту в матрице (полуряд * 5 + разряд), 0 - не буква. */
static const char s_letter_at[40] = {
    0,   'z', 'x', 'c', 'v', 'a', 's', 'd', 'f', 'g', 'q', 'w', 'e', 'r', 't', 0,   0,   0,   0,   0,
    0,   0,   0,   0,   0,   'p', 'o', 'i', 'u', 'y', 0,   'l', 'k', 'j', 'h', 0,   0,   'm', 'n', 'b',
};
static u8 s_ss_prev[8];

/** SS + буква: свежее нажатие буквы при удержанном SYMBOL SHIFT; 0 - нет.
    Библиотека отдаёт такое нажатие знаком, а у SS+Q, W, E, I знака нет. */
static char ss_letter(void)
{
    const bool_t ss = (bool_t)FW_KBD_DOWN(FW_KBD_SS);
    u8 r, b, now, fresh;
    char c = 0;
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

/** Курсор - на следующую за ним запись с буквы c, по кругу; ".." мимо. */
static void jump_letter(char c)
{
    u16 i = s_cursor, n;
    char e;
    if (!s_in_dev) return;
    for (n = s_count; n; --n) {
        if (++i >= s_count) i = 0;
        if (i < s_fake_updir) continue;
        ent_get(i);
        e = fat_ent_name[0];
        e = (char)ASCII_LOWER(e);
        if (e == c) { cursor_to(i); return; }
    }
}

const char *board_ver;
static bool_t s_board_volume; /* плата умеет громкость: версия 0.60 и новее */

/** Номер платы из имени "PI-MUSICA V0.60" - один раз, после bus_ping. */
static void board_version_parse(void)
{
    const char *p = bus_board_name;
    u8 major = 0, minor = 0;
    if (!bus_board_found) return;
    while (*p && *p != 'V') ++p;
    if (!*p) return;
    board_ver = ++p;
    for (; *p >= '0' && *p <= '9'; ++p) major = (u8)(major * 10u + (u8)(*p - '0'));
    if (*p++ != '.') return;
    for (; *p >= '0' && *p <= '9'; ++p) minor = (u8)(minor * 10u + (u8)(*p - '0'));
    s_board_volume = (bool_t)(major || minor >= 60);
}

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
    отдаст pad_key. */
static u8 read_key(void)
{
    u8 key = fw_kbd_get();
    key = (u8)ASCII_LOWER(key);
    if (key == 'q' || key == 'a' || key == 'o' || key == 'p') key = 0;
    return key ? key : pad_key();
}

/** AUTO на значке - как плата говорит в позиции трека (не в режиме V). */
static void vol_auto_follow(void)
{
    if (!s_vol_mode && bus_session_started && bus_auto_volume != ui_vol_auto) {
        ui_vol_auto = bus_auto_volume;
        ui_volume(0);
    }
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
    const u8 ev = bus_poll();
    serve(ev);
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
    u8 key;
    char letter;

    /* Страницы под отрезки файла и таблицу каталога: банки 2 и 5 уже
       видны в других окнах. */
    fat_port_shadow = P7FFD_ROM48; /* страница 0, экран 5, ПЗУ 48К */
    fat_page_work = 0;
    fat_page_dir = 6;

    /* Большой каталог читается секундами: плату обслуживать изнутри. */
    fat_dir_hook = dir_load_tick;
    fw_irq_init();
    ui_init();

    if (fw_page_check()) { fatal("bad pages"); goto done; }

    /* Плата может и не отозваться - навигатор от этого работать не
       перестанет, просто играть будет нечему. */
    bus_ping();
    board_version_parse();
    ui_update();

    show_devices(FW_DEV_ZC);

    for (;;) {
        key = read_key();
        letter = ss_letter();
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
        /* Анимация экрана; рисует не чаще раза в кадр. */
        ui_update();
    }

done:
    /* Сюда - только ошибка старта, до bus_ping(): выхода из плеера нет. */
    fw_irq_stop();
}
