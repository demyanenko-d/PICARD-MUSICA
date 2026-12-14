;; nav_io.s - окно ОЗУ навигатора, 7FFD, время и запуск программы.
;;
;; Пока в окне N1, стек и данные навигатора (они в N0) не видны: копирование
;; экрана идёт без call и push.

        .module nav_io
        .globl  _nav_screen_save
        .globl  _nav_screen_restore
        .globl  _nav_out_7ffd
        .globl  _nav_wait_ms
        .globl  _nav_copy
        .globl  _nav_run
        .globl  nav_exit
        .globl  nav_exit_ei

        .include "obj/nav_page.inc"
        .include "../z80_fw/fw_ports.inc"

PAGE    .equ    0x2000
SCREEN  .equ    0x4000
SCR_LEN .equ    6912
REGS    .equ    PAGE + NP_RUN_REGS

        .area   _CODE

;; u8 nav_screen_save(void): экран 5 - в N1. 0 - сохранён; 1 - окно не
;; переключилось, экран не тронут.
_nav_screen_save::
        ld      a, #1
        out     (NP_BANK_PORT), a
        ld      bc, #0
save_wait:
        ld      a, (PAGE + NP_BANK)
        dec     a
        jr      z, save_copy
        dec     bc
        ld      a, b
        or      a, c
        jr      nz, save_wait
        xor     a
        out     (NP_BANK_PORT), a
        inc     a
        ret
save_copy:
        ld      hl, #SCREEN
        ld      de, #PAGE + NP_SAVE_SCREEN
        ld      bc, #SCR_LEN
        ldir
        jr      to_n0

;; void nav_screen_restore(void): экран 5 - из N1.
_nav_screen_restore::
        ld      a, #1
        out     (NP_BANK_PORT), a
restore_wait:
        ld      a, (PAGE + NP_BANK)
        dec     a
        jr      nz, restore_wait
        ld      hl, #PAGE + NP_SAVE_SCREEN
        ld      de, #SCREEN
        ld      bc, #SCR_LEN
        ldir
to_n0:
        xor     a
        out     (NP_BANK_PORT), a
n0_wait:
        ld      a, (PAGE + NP_BANK)
        or      a
        jr      nz, n0_wait
        ret

;; void nav_copy(u16 dest, u16 len): len (больше нуля) байт данных Run из N1
;; по адресу dest.
_nav_copy::
        ld      b, d
        ld      c, e
        ex      de, hl
        ld      a, #1
        out     (NP_BANK_PORT), a
copy_wait:
        ld      a, (PAGE + NP_BANK)
        dec     a
        jr      nz, copy_wait
        ld      hl, #PAGE + NP_RUN_DATA
        ldir
        jr      to_n0

;; void nav_run(void): регистры программы из страницы (NP_RUN_REGS) и выход
;; в неё RETN навигатора: адрес запуска лежит на её стеке. Не возвращается.
;; Регистры снимаются со страницы как со стека; IY - последним, до него он
;; держит путь выхода: с EI или с DI.
_nav_run::
        ld      a, (REGS + NP_RUN_REG_BORDER)
        out     (0xFE), a
        ld      a, (REGS + NP_RUN_REG_PORT)
        ld      bc, #PORT_7FFD
        out     (c), a
        ld      a, (REGS + NP_RUN_REG_I)
        ld      i, a
        ld      a, (REGS + NP_RUN_REG_IM)
        im      0
        or      a
        jr      z, run_im
        im      1
        dec     a
        jr      z, run_im
        im      2
run_im:
        ld      iy, #run_di
        ld      a, (REGS + NP_RUN_REG_IFF)
        or      a
        jr      z, run_iff
        ld      iy, #run_ei
run_iff:
        ld      a, (REGS + NP_RUN_REG_R)
        ld      r, a
        ld      sp, #REGS
        pop     af
        ex      af, af'
        pop     bc
        pop     de
        pop     hl
        exx
        pop     ix
        pop     bc
        pop     de
        pop     hl
        pop     af
        jp      (iy)
run_ei:
        pop     iy
        ld      sp, (REGS + NP_RUN_REG_SP)
        jp      nav_exit_ei
run_di:
        pop     iy
        ld      sp, (REGS + NP_RUN_REG_SP)
        di
        jp      nav_exit

;; void nav_out_7ffd(u8 v)
_nav_out_7ffd::
        ld      bc, #PORT_7FFD
        out     (c), a
        ret

;; void nav_wait_ms(u8 n): n по 3328 тактов, около миллисекунды при 3.5 МГц.
_nav_wait_ms::
        ld      c, a
wait_ms:
        ld      b, #0
wait_inner:
        djnz    wait_inner
        dec     c
        jr      nz, wait_ms
        ret
