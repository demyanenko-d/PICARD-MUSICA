/*
 * main.c - навигатор образов Beta Disk.
 *
 * Список держит плата и раскладывает окно строк по странице обмена в N0;
 * здесь - запросы, отрисовка и клавиши. Раскладка страницы - из
 * заголовка платы.
 *
 * Экран 32x24:
 *
 *   0       том и путь
 *   1..20   список: каталоги в скобках, образы и файлы как есть,
 *           отмеченные файлы - пурпурным текстом
 *   21..22  дисководы A, B / C, D; образ для записи - красным, "!"
 *           вместо ":"
 *   23      клавиши, число и размер отмеченных или сообщение
 *
 * Рисуется всегда в экран 5: если виден экран 7, бит 3 7FFD на время
 * работы снимается, при выходе 7FFD возвращается как был.
 */

#include "../z80_fw/fw.h"
#include "obj/nav_page.h"

u8 nav_screen_save(void);
void nav_screen_restore(void);
void nav_out_7ffd(u8 v);
void nav_wait_ms(u8 n);
void nav_copy(u16 dest, u16 len);
void nav_run(void);

#define PAGE    ((u8 *)0x2000)
#define PAGE_V  ((volatile u8 *)0x2000)

#define ROW_LIST   1
#define ROWS       20
#define ROW_DRIVES 21
#define ROW_HELP   23
#define SCR_COLS   32
#define ROW_NAME   1            /* имя в строке списка - за байтом признаков */
#define DRIVE_COLS (SCR_COLS / 2) /* дисковод: буква, знак, имя */
#define DRIVE_FIELD (DRIVE_COLS - 2)

#define ATTR_TITLE  (FW_INK(FW_WHITE) | FW_PAPER(FW_BLUE) | FW_BRIGHT)
#define ATTR_LIST   (FW_INK(FW_BLACK) | FW_PAPER(FW_WHITE))
#define ATTR_DIR    (FW_INK(FW_BLUE) | FW_PAPER(FW_WHITE))
#define ATTR_CURSOR (FW_INK(FW_WHITE) | FW_PAPER(FW_BLACK) | FW_BRIGHT)
#define ATTR_MARK   (FW_INK(FW_MAGENTA) | FW_PAPER(FW_WHITE))
#define ATTR_CURSOR_MARK (FW_INK(FW_MAGENTA) | FW_PAPER(FW_BLACK) | FW_BRIGHT)
#define ATTR_MARKS  (FW_INK(FW_MAGENTA) | FW_BRIGHT)
#define ATTR_PLAIN  FW_INK(FW_WHITE)
#define ATTR_HELP   FW_INK(FW_CYAN)
#define ATTR_ALARM  (FW_INK(FW_RED) | FW_BRIGHT)
#define ATTR_MENU   (FW_INK(FW_BLACK) | FW_PAPER(FW_CYAN))
#define ATTR_CELL   (FW_INK(FW_WHITE) | FW_PAPER(FW_RED) | FW_BRIGHT)
#define ATTR_CHOSEN (FW_INK(FW_BLUE) | FW_PAPER(FW_CYAN))

/* Меню: рамка двойной линией (CP866) посреди экрана. */
#define MENU_X 3
#define MENU_W 26 /* заголовок "Needs computer reset" с рамкой */
#define BOX_H  0xCD
#define BOX_V  0xBA
#define BOX_TL 0xC9
#define BOX_TR 0xBB
#define BOX_BL 0xC8
#define BOX_BR 0xBC
#define BOX_SEP_L 0xC7          /* одиночная линия под строкой sub */
#define BOX_SEP_H 0xC4
#define BOX_SEP_R 0xB6
#define MENU_CANCEL 0xFF        /* menu: отказ (Esc, Backspace) */

#define FLAGS PAGE_V[NP_FLAGS] /* плата: EXT BDI, эмулятор, сброс */

static u16 s_count;  /* пунктов в списке */
static u16 s_first;  /* пункт первой строки окна на странице */
static u16 s_top;    /* пункт первой строки экрана */
static u16 s_cur;
static bool_t s_note; /* в строке клавиш сообщение */
static bool_t s_quit; /* закрыть навигатор: EXIT или MOUNT AND EXIT */
static u8 s_r;        /* ответ платы на пункт диалога */

static u16 get16(u8 at)
{
    return (u16)(PAGE[at] | (PAGE[at + 1] << 8));
}

/* Запрос плате. Ответ или NP_RESULT_FAIL, если она молчит три секунды. */
static u8 ask(u8 cmd, u16 arg, u8 drive)
{
    u16 t;
    PAGE[NP_CMD] = cmd;
    PAGE[NP_ARG_LO] = (u8)arg;
    PAGE[NP_ARG_HI] = (u8)(arg >> 8);
    PAGE[NP_ARG_DRIVE] = drive;
    PAGE_V[NP_REQ] = (u8)(PAGE_V[NP_REQ] + 1);
    for (t = 0; t < 3000; ++t) {
        if (PAGE_V[NP_ACK] == PAGE_V[NP_REQ]) {
            s_count = get16(NP_COUNT);
            s_first = get16(NP_FIRST);
            return PAGE[NP_RESULT];
        }
        nav_wait_ms(1);
    }
    return NP_RESULT_FAIL;
}

/* Текст с колонки x, добитый пробелами до width. */
static void field(u8 x, u8 y, u8 width, const char *s, u8 attr)
{
    fw_scr_attr = attr;
    fw_scr_at(x, y);
    while (*s && width) {
        fw_scr_putc((u8)*s++);
        --width;
    }
    fw_scr_fill(width);
}

/* Строка пункта i на странице или NULL, если он вне окна. */
static const u8 *item(u16 i)
{
    if (i >= s_count || i < s_first || i - s_first >= NP_ROW_COUNT) return NULL;
    return PAGE + NP_ROWS + (i - s_first) * NP_ROW_BYTES;
}

static void draw_row(u8 r)
{
    const u16 i = s_top + r;
    const u8 *row = item(i);
    const char *name;
    u8 n = SCR_COLS;
    bool_t dir;

    if (row == NULL) {
        field(0, ROW_LIST + r, SCR_COLS, "", ATTR_LIST);
        return;
    }
    dir = (row[0] & NP_ROW_KIND_MASK) < NP_KIND_IMAGE;
    if (row[0] & NP_ROW_MARKED_BIT) {
        fw_scr_attr = i == s_cur ? ATTR_CURSOR_MARK : ATTR_MARK;
    } else if (i == s_cur) {
        fw_scr_attr = ATTR_CURSOR;
    } else if (!(row[0] & NP_ROW_LOCKED_BIT) && (dir || (row[0] & NP_ROW_KIND_MASK) == NP_KIND_ENTRY)) {
        /* Синие - каталоги и программы каталога образа, в которые можно войти. */
        fw_scr_attr = ATTR_DIR;
    } else {
        fw_scr_attr = ATTR_LIST;
    }
    fw_scr_at(0, ROW_LIST + r);
    if (dir) {
        fw_scr_putc('[');
        --n;
    }
    /* Файл - во всю ширину, каталог - на знак ] короче. */
    for (name = (const char *)row + ROW_NAME; *name && n > (u8)dir; --n) fw_scr_putc((u8)*name++);
    if (dir) {
        fw_scr_putc(']');
        --n;
    }
    fw_scr_fill(n);
}

/* Опрос клавиатуры - и между строками: прерываний нет, а перерисовка
   длится несколько кадров, короткое нажатие в ней иначе пропадает. */
static void draw_list(void)
{
    u8 r;
    for (r = 0; r < ROWS; ++r) {
        draw_row(r);
        if ((r & 3) == 3) fw_kbd_scan();
    }
}

/* Цифры вычитанием: деление u16 SDCC тянет из библиотеки. */
static const u16 s_pow10[] = {10000u, 1000u, 100u, 10u};

static void put_num(u16 v)
{
    const u16 *p;
    char c;
    bool_t lead = TRUE;
    for (p = s_pow10; p != s_pow10 + sizeof(s_pow10) / sizeof(s_pow10[0]); ++p) {
        for (c = '0'; v >= *p; ++c) v -= *p;
        if (c != '0' || !lead) { fw_scr_putc((u8)c); lead = FALSE; }
    }
    fw_scr_putc((u8)('0' + (u8)v));
}

/* Нижняя строка: клавиши; есть отмеченные файлы - их число и место на диске. */
static void draw_help(void)
{
    const u16 marked = get16(NP_MARKED);
    s_note = FALSE;
    if (marked == 0) {
        field(0, ROW_HELP, SCR_COLS, (FLAGS & (NP_FLAG_EXT | NP_FLAG_EMU_ON)) == NP_FLAG_EXT ? "BDI OFF  ENTER open  M menu" : "ENTER open  SPACE mark  M menu",
              ATTR_HELP);
        return;
    }
    fw_scr_attr = ATTR_MARKS;
    fw_scr_at(0, ROW_HELP);
    fw_scr_puts(" Marked files: ");
    put_num(marked);
    fw_scr_puts(", ");
    put_num(get16(NP_MARKED_KB));
    fw_scr_puts(" KB");
    fw_scr_fill((u8)(SCR_COLS - fw_scr_x));
}

static void note(const char *s)
{
    field(0, ROW_HELP, SCR_COLS, s, ATTR_ALARM);
    s_note = TRUE;
}

static void draw_all(void)
{
    u8 d;
    field(0, 0, SCR_COLS, (const char *)PAGE + NP_TITLE, ATTR_TITLE);
    draw_list();
    for (d = 0; d < 4; ++d) {
        const char *name = (const char *)PAGE + NP_DRIVES + d * NP_DRIVE_NAME_BYTES;
        const u8 x = (d & 1) ? DRIVE_COLS : 0, y = ROW_DRIVES + (d >> 1);
        const bool_t rw = (PAGE[NP_DRIVE_RW] >> d) & 1;
        fw_scr_attr = rw ? ATTR_ALARM : ATTR_PLAIN;
        fw_scr_at(x, y);
        fw_scr_putc((u8)('A' + d));
        fw_scr_putc(rw ? '!' : ':');
        field(x + 2, y, DRIVE_FIELD, *name ? name : "-", fw_scr_attr);
    }
    draw_help();
}

/* Курсор в экране, окно страницы покрывает экран. */
static void follow(u16 old)
{
    const u16 top = s_top;
    if (s_cur < s_top) s_top = s_cur;
    if (s_cur >= s_top + ROWS) s_top = s_cur - (ROWS - 1);
    if (s_top < s_first || s_top + ROWS > s_first + NP_ROW_COUNT) ask(NP_CMD_WINDOW, s_top, 0);
    if (s_top != top) {
        draw_list();
    } else {
        draw_row((u8)(old - s_top));
        draw_row((u8)(s_cur - s_top));
    }
}

/* Линия рамки меню: углы left и right, линия знаком mid. */
static void menu_line(u8 y, u8 left, u8 mid, u8 right)
{
    u8 i;
    fw_scr_attr = ATTR_MENU;
    fw_scr_at(MENU_X, y);
    fw_scr_putc(left);
    for (i = MENU_W - 2; i; --i) fw_scr_putc(mid);
    fw_scr_putc(right);
}

/* Строка меню в рамке. */
static void menu_row(u8 y, const char *s, u8 attr)
{
    fw_scr_attr = ATTR_MENU;
    fw_scr_at(MENU_X, y);
    fw_scr_putc(BOX_V);
    fw_scr_attr = attr;
    fw_scr_putc(' ');
    field(MENU_X + 2, y, MENU_W - 3, s, attr);
    fw_scr_attr = ATTR_MENU;
    fw_scr_putc(BOX_V);
}

/* QAOP - те же стрелки: на клавиатуре Спектрума стрелки - CAPS SHIFT с
   цифрами. Буквы - строчными. */
static u8 arrow(u8 k)
{
    k = (u8)ASCII_LOWER(k);
    if (k == 'q') return FW_KEY_UP;
    if (k == 'a') return FW_KEY_DOWN;
    if (k == 'o') return FW_KEY_LEFT;
    if (k == 'p') return FW_KEY_RIGHT;
    return k;
}

static u8 key(void)
{
    u8 k;
    do {
        nav_wait_ms(20);
        fw_kbd_scan();
        k = fw_kbd_take();
    } while (k == 0);
    return arrow(k);
}

/* Рамка меню: заголовок в верхней линии, под ней строка sub (NULL - нет),
   отделённая одиночной линией, место под n пунктов. Возврат - строка
   первого пункта. */
static u8 box(const char *title, const char *sub, u8 n)
{
    u8 y = (u8)((ROW_DRIVES - n - (sub ? 4 : 2)) / 2 + 1);
    menu_line(y, BOX_TL, BOX_H, BOX_TR);
    fw_scr_at(MENU_X + 2, y);
    fw_scr_putc(' ');
    fw_scr_puts(title);
    fw_scr_putc(' ');
    if (sub) {
        menu_row(++y, sub, ATTR_MENU);
        menu_line(++y, BOX_SEP_L, BOX_SEP_H, BOX_SEP_R);
    }
    menu_line((u8)(y + n + 1), BOX_BL, BOX_H, BOX_BR);
    return (u8)(y + 1);
}

/* Курсор меню из n пунктов после клавиши k: вверх и вниз в пределах пунктов,
   прочие клавиши его не двигают. */
static u8 menu_step(u8 k, u8 sel, u8 n)
{
    if (k == FW_KEY_UP && sel > 0) return (u8)(sel - 1);
    if (k == FW_KEY_DOWN && sel + 1 < n) return (u8)(sel + 1);
    return sel;
}

/* Меню из n пунктов. Возврат - пункт или MENU_CANCEL. */
static u8 menu(const char *title, const char *sub, const char *const *items, u8 n)
{
    const u8 y = box(title, sub, n);
    u8 sel = 0, i, k;
    for (;;) {
        for (i = 0; i < n; ++i) menu_row((u8)(y + i), items[i], i == sel ? ATTR_CURSOR : ATTR_MENU);
        k   = key();
        sel = menu_step(k, sel, n);
        if (k == FW_KEY_ENTER) return sel;
        if (k == FW_KEY_ESC || k == FW_KEY_DEL) return MENU_CANCEL;
    }
}

static const char *const k_go[2] = {"Continue", "Cancel"};

/* Выключение эмулятора (EXT BDI) - сбросом машины: согласие пользователя. */
static bool_t reset_ok(void)
{
    return menu((FLAGS & NP_FLAG_RESET) ? "Computer will reset" : "Needs computer reset", NULL, k_go, 2) == 0;
}

/* Заказ выключения эмулятора. Дальше - сброс машины: платой или кнопкой
   машины; навигатор ждёт его. Возврат - только при отказе платы. */
static void emulator_off(void)
{
    const u8 r = ask(NP_CMD_EMULATOR, 0, 0);
    if (r != NP_RESULT_RESET && r != NP_RESULT_WAIT) return;
    draw_all();
    note(r == NP_RESULT_RESET ? " Resetting the computer..." : " Press RESET on the computer");
    for (;;) nav_wait_ms(20);
}

/* Строки диалога. */
#define D_DRIVE      0
#define D_MODE       1
#define D_MOUNT      2
#define D_MOUNT_EXIT 3
#define D_RUN        4
#define D_FILES      5
#define D_EJECT      6
#define D_EMU        7
#define D_EXIT       8
#define D_CANCEL     9

/* Итог диалога. */
#define GO_STAY 0
#define GO_EXIT 1
#define GO_FAIL 2 /* отказ, ответ платы в s_r */
#define GO_RUN  3 /* план запуска готов */
#define GO_LIST 4 /* список сменился: каталог образа */
#define GO_PICK 5 /* в списке программы: выбор, что запустить */

static const char *const k_rows[10] = {
    "Drive", "Mode", "Mount", "Mount and exit", "Mount A and run", "Show files", "Eject", "Disable emulator", "Exit navigator", "Cancel",
};
static const char *const k_letters[4] = {"A", "B", "C", "D"};
static const char *const k_modes[2]  = {"R/O", "R/W"};

/* Строка выбора: метка слева, все варианты справа, текущий в скобках и
   синим; на строке курсора - красной ячейкой. */
static void choice_row(u8 y, const char *label, const char *const *opt, u8 n, u8 cur, u8 attr)
{
    u8 i, len = 0;
    const char *s;
    for (i = 0; i < n; ++i)
        for (s = opt[i]; *s; ++s) ++len;
    menu_row(y, label, attr);
    fw_scr_at((u8)(MENU_X + MENU_W - 1 - len - 2 * n), y);
    for (i = 0; i < n; ++i) {
        fw_scr_attr = i != cur ? attr : attr == ATTR_CURSOR ? ATTR_CELL : ATTR_CHOSEN;
        fw_scr_putc(i == cur ? '[' : ' ');
        fw_scr_puts(opt[i]);
        fw_scr_putc(i == cur ? ']' : ' ');
    }
}

/* Диалог навигатора. С образом name - дисковод и режим (выбор влево,
   вправо), MOUNT, MOUNT AND EXIT, MOUNT AND RUN и SHOW FILES (запуск - из
   A); без образа (меню M) - дисковод и EJECT. Дальше выключение эмулятора
   (EXT BDI, эмулятор включён; включает его вставка образа), EXIT, CANCEL.
   Возврат - GO_*. */
static u8 dialog(const char *name)
{
    const bool_t ext = (FLAGS & NP_FLAG_EXT) != 0;
    const bool_t off = ext && !(FLAGS & NP_FLAG_EMU_ON);
    u8 rows[9], n = 0, sel = 0, drive = 0, ro = 1, i, k, a, y = 0;
    rows[n++] = D_DRIVE;
    if (name) {
        rows[n++] = D_MODE;
        rows[n++] = D_MOUNT;
        rows[n++] = D_MOUNT_EXIT;
        rows[n++] = D_RUN;
        rows[n++] = D_FILES;
    } else {
        rows[n++] = D_EJECT;
    }
    if (ext && !off) rows[n++] = D_EMU;
    rows[n++] = D_EXIT;
    rows[n++] = D_CANCEL;
    for (;;) {
        if (y == 0) y = box(name ? "Insert image" : "Navigator", name, n);
        for (i = 0; i < n; ++i) {
            a = i == sel ? ATTR_CURSOR : ATTR_MENU;
            k = rows[i];
            if (k == D_DRIVE) choice_row((u8)(y + i), k_rows[k], k_letters, 4, drive, a);
            else if (k == D_MODE) choice_row((u8)(y + i), k_rows[k], k_modes, 2, ro ? 0 : 1, a);
            else menu_row((u8)(y + i), k_rows[k], a);
        }
        k   = key();
        i   = rows[sel];
        sel = menu_step(k, sel, n); /* вверх и вниз дальше не совпадут ни с чем */
        if (k == FW_KEY_ESC || k == FW_KEY_DEL) return GO_STAY;
        else if (i == D_DRIVE && k == FW_KEY_LEFT && drive > 0) --drive;
        else if (i == D_DRIVE && k == FW_KEY_RIGHT && drive < 3) ++drive;
        else if (i == D_MODE && (k == FW_KEY_LEFT || k == FW_KEY_RIGHT)) ro = k == FW_KEY_LEFT;
        else if (k == FW_KEY_ENTER && i != D_DRIVE && i != D_MODE) {
            if (i == D_EXIT) return GO_EXIT;
            if (i == D_CANCEL) return GO_STAY;
            /* Выключение эмулятора - со сбросом машины. Вопрос - на чистом
               экране, не внахлёст с диалогом. */
            if (i == D_EMU) {
                draw_all();
                if (!reset_ok()) {
                    draw_all();
                    y = 0;
                    continue;
                }
                emulator_off();
                return GO_STAY;
            }
            if (i == D_EJECT) {
                s_r = ask(NP_CMD_EJECT, 0, drive);
                return s_r == NP_RESULT_OK ? GO_STAY : GO_FAIL;
            }
            a = ro ? NP_ARG_READ_ONLY_BIT : 0;
            if (i >= D_RUN) {
                s_r = ask(NP_CMD_FILES, 0, (u8)(a | (i == D_RUN ? NP_ARG_RUN_BIT : 0)));
                return s_r == NP_RESULT_PROGRAM ? GO_RUN : s_r == NP_RESULT_MOVED ? GO_LIST : s_r == NP_RESULT_CHOOSE ? GO_PICK : GO_FAIL;
            }
            /* Вставка при выключенном эмуляторе включает его сразу. */
            s_r = ask(NP_CMD_MOUNT, 0, (u8)(drive | a));
            if (s_r == NP_RESULT_FAIL || (off && ask(NP_CMD_EMULATOR, 0, 1) != NP_RESULT_OK)) return GO_FAIL;
            return i == D_MOUNT_EXIT ? GO_EXIT : GO_STAY;
        }
    }
}

/* Список сменился: курсор - куда сказала плата, по возможности посреди
   экрана. */
static void moved(void)
{
    s_cur = get16(NP_CURSOR);
    s_top = s_cur < ROWS ? 0 : s_cur - ROWS / 2;
    if (s_top + ROWS > s_count && s_count > ROWS) s_top = s_count - ROWS;
    if (s_top + ROWS > NP_ROW_COUNT) ask(NP_CMD_WINDOW, s_top, 0);
    draw_all();
}

/* Отказ платы словами. */
static void refused(u8 r)
{
    note(r == NP_RESULT_TOO_LONG    ? " Too long: over 255 sectors"
         : r == NP_RESULT_TOO_MANY  ? " 128 files is the limit"
         : r == NP_RESULT_NO_ROOM   ? " No room: the disk holds 1 MB"
         : r == NP_RESULT_NO_FILE   ? " This file does not open"
         : r == NP_RESULT_FRAGMENTS ? " This file is in too many pieces"
                                    : " Drive busy: disk not made");
}

/* Пробел: отметка файла под курсором, курсор - на строку ниже. Чего
   отметить нельзя, пропускается: файл - с сообщением. FALSE - курсор уже
   на последней строке. */
static bool_t mark(void)
{
    const u8 *row = item(s_cur);
    const u16 old = s_cur;
    u8 r;
    if (row != NULL && (row[0] & NP_ROW_KIND_MASK) == NP_KIND_FILE) {
        r = ask(NP_CMD_MARK, s_cur, 0);
        if (r == NP_RESULT_OK) {
            draw_help();
        } else {
            refused(r);
        }
    }
    if (s_cur + 1 < s_count) ++s_cur;
    follow(old);
    return s_cur != old;
}

static const char *const k_drives[4] = {"Drive A", "Drive B", "Drive C", "Drive D"};
enum { MARKED_DISK, MARKED_CLEAR, MARKED_INSERT };
static const char *const k_marked[3] = {"Disk of marked files", "Clear all marks", "Insert this image"};

/* Диск TR-DOS из отмеченных файлов (отметок нет - из файла под курсором) -
   в дисковод. */
static void make_disk(void)
{
    const u8 d = menu("Disk of files into", NULL, k_drives, 4);
    const u8 r = d == MENU_CANCEL ? NP_RESULT_OK : ask(NP_CMD_MOUNT_SET, s_cur, d);
    const u16 old = s_cur;
    draw_all();
    if (r == NP_RESULT_OK) return;
    /* Сборка встала на файле: курсор - на него. */
    if (r == NP_RESULT_NO_FILE || r == NP_RESULT_FRAGMENTS) {
        s_cur = get16(NP_CURSOR);
        follow(old);
    }
    refused(r);
}

/* Клавиши отпущены: до программы не дойдут ни Enter, ни Esc. Esc - это
   CAPS SHIFT + SPACE, то есть BREAK: TR-DOS бросил бы им дисковую операцию
   (цикл ожидания INTRQ опрашивает BREAK). */
static void release(void)
{
    u8 r, up;
    for (;;) {
        fw_kbd_scan();
        up = 0x1F;
        for (r = 0; r < 8; ++r)
            up &= fw_kbd_matrix[r];
        if ((up & 0x1F) == 0x1F) return;
        nav_wait_ms(20);
    }
}

/* Отказ платы на запуск или вставку; прочие отказы - словами other. */
static void failed(u8 r, const char *other)
{
    note(r == NP_RESULT_LOCKED ? " 7FFD locked: reset first" : r == NP_RESULT_NO_BASIC ? " No BASIC program on the disk" : other);
}

/* Запуск файла (SNA, Hobeta $C): куски в память машины, затем регистры и
   выход в программу. Возврат - отказ на первом куске: память машины ещё
   не тронута. */
static void run(void)
{
    u16 i = 0;
    u8 r;
    note(" Loading...");
    for (;;) {
        r = ask(NP_CMD_RUN, i, 0);
        if (r != NP_RESULT_OK && r != NP_RESULT_LAST) break;
        nav_out_7ffd(PAGE[NP_RUN_PORT]);
        nav_copy(get16(NP_RUN_DEST), get16(NP_RUN_LEN));
        if (r == NP_RESULT_LAST) {
            release();
            nav_run();
        }
        ++i;
    }
    if (i != 0) {
        note(" Load failed: reset the computer");
        for (;;) nav_wait_ms(20);
    }
    failed(r, " Can not run this file");
}

/* Меню выбора программы на бейсике: пункты - строки списка, плата оставила
   в нём только программы. Затем список - прежний. */
#define PICK_MAX 16
static const char *s_pick[PICK_MAX];

static void pick(void)
{
    const u8 n = s_count > PICK_MAX ? PICK_MAX : (u8)s_count;
    u8 i, r;
    for (i = 0; i < n; ++i) s_pick[i] = (const char *)PAGE + NP_ROWS + i * NP_ROW_BYTES + ROW_NAME;
    draw_all();
    i = menu("Run from drive A", NULL, s_pick, n);
    r = ask(i == MENU_CANCEL ? NP_CMD_BACK : NP_CMD_ENTER, i, 0);
    moved();
    if (r == NP_RESULT_PROGRAM) run();
    else if (i != MENU_CANCEL) failed(r, " Can not run this file");
}

static void enter(void)
{
    const u8 *row = item(s_cur);
    u8 kind, r, d;
    if (row == NULL || (row[0] & NP_ROW_LOCKED_BIT)) return;
    kind = row[0] & NP_ROW_KIND_MASK;
    if (kind >= NP_KIND_IMAGE && get16(NP_MARKED) != 0) {
        r = menu("Marked files", NULL, k_marked, kind == NP_KIND_FILE ? 2 : 3);
        if (r == MARKED_CLEAR) ask(NP_CMD_UNMARK, 0, 0);
        if (r != MARKED_INSERT) {
            if (r == MARKED_DISK) {
                make_disk();
            } else {
                draw_all();
            }
            return;
        }
    } else if (kind == NP_KIND_FILE) {
        /* SNA и Hobeta $C - запуск сразу, прочее - диск из файла. */
        if (ask(NP_CMD_ENTER, s_cur, 0) == NP_RESULT_PROGRAM) {
            run();
            return;
        }
        make_disk();
        return;
    }
    r = ask(NP_CMD_ENTER, s_cur, 0);
    if (r == NP_RESULT_PROGRAM) {
        run();
    } else if (r == NP_RESULT_MOVED) {
        moved();
    } else if (r == NP_RESULT_IMAGE) {
        d = dialog((const char *)PAGE + NP_PICKED);
        if (d == GO_EXIT) {
            s_quit = TRUE;
            return;
        }
        if (d == GO_LIST) {
            moved();
            return;
        }
        if (d == GO_PICK) {
            pick();
            return;
        }
        draw_all();
        if (d == GO_RUN) run();
        if (d == GO_FAIL) failed(s_r, " Image not inserted");
    } else {
        failed(r, " Can not open");
    }
}

/* Автоповтор удержанного пробела и QAOP, в опросах клавиатуры: до первого
   повтора и между следующими. Опрос клавиатуры z80_fw сам повторяет только
   стрелки. */
#define REP_DELAY 25
#define REP_RATE  3
#define REP_OFF   0xFF

/* Удержанная клавиша с повтором, кодом стрелки; 0 - нет. С CAPS SHIFT -
   стрелки (их повторяет опрос клавиатуры) и Esc. */
static u8 held_key(void)
{
    if (FW_KBD_DOWN(FW_KBD_CS)) return 0;
    if (FW_KBD_DOWN(FW_KBD_SPACE)) return ' ';
    if (FW_KBD_DOWN(FW_KBD_Q)) return FW_KEY_UP;
    if (FW_KBD_DOWN(FW_KBD_A)) return FW_KEY_DOWN;
    if (FW_KBD_DOWN(FW_KBD_O)) return FW_KEY_LEFT;
    if (FW_KBD_DOWN(FW_KBD_P)) return FW_KEY_RIGHT;
    return 0;
}

void main(void)
{
    u8 port, k, h, go;
    u8 rep = 0;  /* удержанная клавиша */
    u8 held = 0; /* опросов с удержанной; REP_OFF - до отпускания */
    u16 old;
    bool_t shown;

    if (nav_screen_save()) return;
    s_quit = FALSE;
    PAGE_V[NP_REQ] = PAGE_V[NP_ACK];
    if (ask(NP_CMD_OPEN, 0, 0) == NP_RESULT_FAIL) {
        nav_screen_restore();
        return;
    }
    port = PAGE[NP_PORT7FFD];
    shown = (port & (P7FFD_SCREEN7 | P7FFD_LOCK)) == P7FFD_SCREEN7; /* 7FFD не закрыт */
    if (shown) nav_out_7ffd(port & (u8)~P7FFD_SCREEN7);
    moved();

    for (;;) {
        nav_wait_ms(20);
        fw_kbd_scan();
        k = arrow(fw_kbd_take());
        h = held_key();
        if (h != rep) {
            rep = h;
            held = 0;
        } else if (h && k == 0 && held != REP_OFF && ++held == REP_DELAY) {
            held = REP_DELAY - REP_RATE;
            k = h;
        }
        if (k == 0) continue;
        if (s_note) draw_help();
        if (k == FW_KEY_ESC) break;
        if (k == FW_KEY_ENTER) {
            enter();
            if (s_quit) break;
        } else if (k == 'm') {
            go = dialog(NULL);
            if (go == GO_EXIT) break;
            draw_all();
            if (go == GO_FAIL) note(" Drive busy: try again");
        } else if (k == FW_KEY_DEL) {
            if (ask(NP_CMD_BACK, 0, 0) == NP_RESULT_MOVED) moved();
        } else if (k == ' ') {
            /* На последней строке повтор снимал бы и ставил отметку. */
            if (!mark()) held = REP_OFF;
        } else {
            old = s_cur;
            if (k == FW_KEY_UP && s_cur > 0) --s_cur;
            if (k == FW_KEY_DOWN && s_cur + 1 < s_count) ++s_cur;
            /* Влево, вправо - страница. */
            if (k == FW_KEY_LEFT) s_cur = s_cur > ROWS ? (u16)(s_cur - ROWS) : 0;
            if (k == FW_KEY_RIGHT && s_count) {
                s_cur += ROWS;
                if (s_cur >= s_count) s_cur = s_count - 1;
            }
            if (s_cur != old) follow(old);
        }
    }
    release();
    ask(NP_CMD_LEAVE, 0, 0);
    nav_screen_restore();
    if (shown) nav_out_7ffd(port);
}
