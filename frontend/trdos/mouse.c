/*
 * mouse.c - мышь Kempston: опрос раз в кадр из прерывания.
 *
 * Стрелка появляется с первым движением и прячется через IDLE_FRAMES без
 * движения и нажатий. Левая кнопка - код места под стрелкой в ui_click,
 * колесо - строки в ui_wheel, забирает их главный цикл (main.c).
 */

#include "ui.h"
#include "mouse.h"

/* Переменные файла - в странице интерфейса (build_trdos.bat, --dataseg): на
   старте в них не нули. ui_click и ui_wheel читает main.c, они в uifar.s. */

/* Кнопки: ноль - нажата, разряд 0 - левая; старшая половина - счётчик
   колеса. Координаты - счётчики по модулю 256, Y растёт вверх. */
__sfr __banked __at(0xFADF) s_port_btn;
__sfr __banked __at(0xFBDF) s_port_x;
__sfr __banked __at(0xFFDF) s_port_y;

#define IDLE_FRAMES 150

#define WHEEL_ROWS 3            /* строк на щелчок */
#define WHEEL_MAX  24           /* больше не копится: список не едет долго после колеса */

/* Ускорение: множитель сдвига в четвертях растёт со скоростью - суммой
   больших сдвигов этого и прошлого кадра (отчёты мыши ложатся в кадры
   неровно). До точки за кадр - один к одному, от шести - в 2.25 раза. */
#define GAIN_ONE  4
#define GAIN_MAX  9
#define GAIN_FROM 2             /* сумма, с которой множитель растёт: четверть на 2 */

#define X_MIN 1                 /* слева от острия - обводка */
#define X_MAX 255               /* за край уходит всё, кроме острия */
#define Y_MAX 183               /* низ списка: ниже нажимать нечего */

/* Мышь признана: столько кадров подряд небольших сдвигов. До того большой
   сдвиг - мусор порта, счёт с начала. */
#define SURE      3
#define JUMP_MAX  64

static u8 s_x, s_y, s_btn, s_seen, s_idle;
static u8 s_fast;               /* больший сдвиг прошлого кадра */
static u8 s_rem_x, s_rem_y;     /* недоданные четверти точки */
static bool_t s_drag;           /* держат ползунок */

/* Тело и оно же с обводкой справа и снизу; слева обводка - точка у строк до
   OUTLINE_ROWS. */
#define OUTLINE_ROWS 7
static const u8 s_ink[ARROW_H]  = {0x80, 0xC0, 0xE0, 0xF0, 0xF8, 0xE0, 0xB0, 0x30, 0x00};
static const u8 s_mask[ARROW_H] = {0xC0, 0xE0, 0xF0, 0xF8, 0xFC, 0xFC, 0xF8, 0xF8, 0x78};

void mouse_init(void)
{
    u8 *p = arr_tab;
    u8 s, r;
    u16 m, k;
    s_seen = 0;
    s_rem_x = s_rem_y = 0;
    for (s = 0; s < 8; ++s) {
        for (r = 0; r < ARROW_H; ++r) {
            m = (u16)s_mask[r] << 7;
            if (r < OUTLINE_ROWS) m |= 0x8000u;
            m = (u16)~(m >> s);
            k = ((u16)s_ink[r] << 7) >> s;
            *p++ = (u8)(m >> 8);
            *p++ = (u8)(k >> 8);
            *p++ = (u8)m;
            *p++ = (u8)k;
        }
    }
}

static u8 clamp(i16 v, u8 min, u8 max)
{
    return v < min ? min : v > max ? max : (u8)v;
}

static u8 mag(i8 v)
{
    return (u8)(v < 0 ? -v : v);
}

/* Сдвиг d с множителем gain в точках; остаток меньше точки - в *rem. */
static i16 scaled(i8 d, u8 gain, u8 *rem)
{
    const i16 v = (i16)d * gain + *rem;
    *rem = (u8)v & 3;
    return v >> 2;
}

static void move(i8 dx, i8 dy)
{
    u8 m = mag(dx), n = mag(dy), gain;
    u16 sum;
    if (n > m) m = n;
    sum = (u16)m + s_fast;
    s_fast = m;
    if (!m) return;
    gain = sum <= GAIN_FROM ? GAIN_ONE : sum >= GAIN_FROM + (GAIN_MAX - GAIN_ONE) * 2 ? GAIN_MAX : (u8)(GAIN_ONE + (sum - GAIN_FROM) / 2);
    arr_x = clamp((i16)arr_x + scaled(dx, gain, &s_rem_x), X_MIN, X_MAX);
    arr_y = clamp((i16)arr_y - scaled(dy, gain, &s_rem_y), 0, Y_MAX);
}

static void mouse_poll(void)
{
    const u8 b = s_port_btn, x = s_port_x, y = s_port_y;
    const i8 dx = (i8)(x - s_x), dy = (i8)(y - s_y);
    const u8 was = s_btn;
    i8 w;

    /* Мыши нет (mouse_frame) или значение не стоит на месте. */
    if ((x == y && x == b) || s_port_x != x) return;
    s_x = x;
    s_y = y;
    s_btn = b;
    if (s_seen < SURE) {
        if (dx > JUMP_MAX || dx < -JUMP_MAX || dy > JUMP_MAX || dy < -JUMP_MAX) s_seen = 0;
        else if (dx | dy) ++s_seen;
        return;
    }
    move(dx, dy);
    if ((dx | dy) || !(b & 1) || ((b ^ was) & 0x0F)) {
        s_idle = IDLE_FRAMES;
        arr_want = 1;
    } else if (s_idle) {
        --s_idle;
    } else {
        arr_want = 0;
    }

    w = (i8)((b & 0xF0) - (was & 0xF0));
    if (w) {
        w = (i8)(w / 16) * WHEEL_ROWS;
        if (mag(ui_wheel) < WHEEL_MAX) ui_wheel += w;
    }

    if (b & 1) {
        s_drag = FALSE;
    } else if (was & 1) {
        ui_click = ui_hit(arr_x, arr_y);
        s_drag = (bool_t)(ui_click == UI_CLICK_BAR);
    } else if (s_drag && dy) {
        ui_click = UI_CLICK_BAR;
    }
}

u8 mouse_track(void)
{
    u8 y, z = 0;
    mouse_poll();
    if (arr_held) {
        arr_show = arr_drawn;     /* главный цикл рисует: только на прежнем месте */
    } else {
        if (arr_drawn && !(arr_want && arr_x == arr_dx && arr_y == arr_dy)) arrow_erase();
        arr_show = arr_want;
        arr_dx = arr_x;
        arr_dy = arr_y;
    }
    y = arr_dy;
    if (!arr_show || arr_dx >= 224 || y >= 48) return 0;
    if (y < 32) {
        if (y > 24 - ARROW_H) z = ARROW_CHIPS;
        /* Спектр: x до 65, y с 9; VU: x до 128, y с 18. */
        if (y > 9 - ARROW_H && (arr_dx < 67 || (arr_dx < 130 && y > 18 - ARROW_H))) z |= ARROW_SCOPE;
    }
    if (z && arr_drawn) arrow_erase();
    if (y > 35 - ARROW_H) z |= ARROW_INFO;
    return z;
}
