/*
 * mouse.h - мышь Kempston: стрелка и нажатия. Код в странице интерфейса.
 */

#ifndef MOUSE_H
#define MOUSE_H

#include "fw.h"

/* mouse.s */
#define ARROW_H 9               /* и в mouse.s */
extern volatile u8 arr_x, arr_y, arr_dx, arr_dy, arr_want, arr_drawn, arr_held, arr_show;
extern u8 arr_tab[];
void arrow_erase(void);
/** Вернуть стрелку, снять запрет её двигать; главный цикл. */
void arrow_on(void);
/** Перед записью главного цикла в строки точек y..y+h-1. */
void arrow_off(u8 y, u8 h);

/** Таблица сдвигов стрелки. */
void mouse_init(void);

/** Начало кадра в прерывании: опрос мыши, стрелка на новое место. Вернёт,
    что из рисуемого прерыванием под стрелкой; с CHIPS и SCOPE она уже
    стёрта. Без мыши - сразу 0, с ней работает mouse_track. */
#define ARROW_CHIPS 1
#define ARROW_INFO  2
#define ARROW_SCOPE 4           /* VU и спектр */
u8 mouse_frame(void);
u8 mouse_track(void);

/** Нарисовать, если в этом кадре она нужна и ещё не на экране. */
void arrow_put(void);

/** Что под точкой x, y: код для ui_click или 0 (ui.c). */
u8 ui_hit(u8 x, u8 y);

#endif /* MOUSE_H */
