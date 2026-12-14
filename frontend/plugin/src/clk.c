/* Частота процессора на TS-Config. */

#include "inc/clk.h"
#include "inc/wc_api.h"

// Частота в младших двух битах WC_PORT_SYSCONF.
#define CPU_3M5 0
#define CPU_14M 2

/*
 * Порт WC_PORT_SYSCONF (0x20AF), младшие два бита: 0 = 3.5 МГц, 1 = 7, 2 = 14, 3 = 28.
 * Переключение занимает один такт, задержка после смены не нужна.
 *
 * Напрямую, а не через WC: её процедура смены турбо включает кэш обратно
 * (так делает WC), а он должен оставаться выключенным всю сессию. Биты AY при
 * этом обнуляются - их возвращает WC_TURBO_RESTORE на выходе main().
 */
void clk_3m5(void) __naked
{
    __asm
    xor  a, a       ; CPU_3M5 = 0
    ld   bc, #WC_PORT_SYSCONF
    out  (c), a
    ret
    __endasm;
}

void clk_14m(void) __naked
{
    __asm
    ld   a, #CPU_14M
    ld   bc, #WC_PORT_SYSCONF
    out  (c), a
    ret
    __endasm;
}
