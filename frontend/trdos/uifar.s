;; uifar.s - вызовы интерфейса в странице UI_PAGE.
;;
;; Код экрана, картинки и шрифт живут в окне 0xC000 страницы
;; UI_PAGE (область _UIBANK и _FONT с 0xC000). Снаружи их зовут переходники
;; под именами без суффикса _b, реализации - с ним (ui_init_b). Код
;; страницы не переключает окно сам и не зовет того, кто переключает: он
;; выключил бы себя.
;;
;; ui_far подменяет адрес возврата, поэтому аргументы на стеке остаются там,
;; где их ждет вызываемая функция. Ячейки одни: зовет только основной поток;
;; ui_frame_isr прерывания держит страницу на стеке.

        .module uifar
        .globl  _fat_port_shadow
        .globl  s__UIBANK
        .globl  l__UIBANK
        .globl  s__DATA
        .globl  _ui_init_b, _ui_update_b, _ui_draw_path_b, _ui_draw_entry_b
        .globl  _ui_entry_attr_b, _ui_scroll_list_b, _ui_set_file_b
        .globl  _ui_set_repeat_b, _ui_flash_b, _ui_alarm_b, _ui_help_b, _ui_volume_b, _ui_board_b, _ui_scrollbar_b, _ui_plate_counts_b, _ui_plate_pos_b, _ui_plate_read_b, _ui_scroll_at_b, _ui_letter_b, _plat_track_meta_b
        .globl  _ui_frame
        .globl  _arr_held, _arrow_on

        .include "../z80_fw/fw_ports.inc"

UI_PAGE .equ    1

        .area   _DATA
far_a:          .ds 1           ; A вызова и возврата
far_old:        .ds 1           ; теневая копия 0x7FFD до вызова
far_ret:        .ds 2           ; адрес возврата вызывающего
_ui_click::     .ds 1           ; мышь: нажатие и колесо, см. ui.h
_ui_wheel::     .ds 1

        .area   _CODE

_ui_init::          ld bc, #_ui_init_b
                    jr ui_far
_ui_update::        ld bc, #_ui_update_b
                    jr ui_far
_ui_draw_path::     ld bc, #_ui_draw_path_b
                    jr ui_far
_ui_draw_entry::    ld bc, #_ui_draw_entry_b
                    jr ui_far
_ui_entry_attr::    ld bc, #_ui_entry_attr_b
                    jr ui_far
_ui_scroll_list::   ld bc, #_ui_scroll_list_b
                    jr ui_far
_ui_set_file::      ld bc, #_ui_set_file_b
                    jr ui_far
_ui_set_repeat::    ld bc, #_ui_set_repeat_b
                    jr ui_far
_ui_flash::         ld bc, #_ui_flash_b
                    jr ui_far
_ui_alarm::         ld bc, #_ui_alarm_b
                    jr ui_far
_ui_help::          ld bc, #_ui_help_b
                    jr ui_far
_ui_volume::        ld bc, #_ui_volume_b
                    jr ui_far
_ui_board::         ld bc, #_ui_board_b
                    jr ui_far
_ui_scrollbar::     ld bc, #_ui_scrollbar_b
                    jr ui_far
_ui_plate_counts::  ld bc, #_ui_plate_counts_b
                    jr ui_far
_ui_plate_pos::     ld bc, #_ui_plate_pos_b
                    jr ui_far
_ui_plate_read::    ld bc, #_ui_plate_read_b
                    jr ui_far
_ui_scroll_at::     ld bc, #_ui_scroll_at_b
                    jr ui_far
_ui_letter::        ld bc, #_ui_letter_b
                    jr ui_far
_plat_track_meta::  ld bc, #_plat_track_meta_b

;; BC - функция в странице; A, HL, DE и стек - ее аргументы. BC в sdcccall(1)
;; не несет ни аргументов, ни результата.
ui_far:
        ld      (far_a), a
        ld      a, (_fat_port_shadow)
        ld      (far_old), a
        and     #0xFF - P7FFD_PAGE_MASK
        or      #UI_PAGE
        push    bc
        ld      bc, #PORT_7FFD
        ld      (_fat_port_shadow), a
        out     (c), a
        pop     bc
        ex      (sp), hl                ; HL - адрес возврата, на стеке - HL
        ld      (far_ret), hl
        ld      hl, #far_back
        ex      (sp), hl
        push    bc
        ld      a, (far_a)
        ret                             ; в функцию; вернется она в far_back

;; Результат - в A, DE, HL: их не трогаем. Функция рисовала - стрелка мыши
;; возвращается на экран.
far_back:
        ld      (far_a), a
        ld      a, (_arr_held)
        or      a
        jr      z, far_page
        push    hl
        push    de
        call    _arrow_on
        pop     de
        pop     hl
far_page:
        ld      a, (far_old)
        ld      bc, #PORT_7FFD
        ld      (_fat_port_shadow), a
        out     (c), a
        ld      a, (far_a)
        push    hl
        ld      hl, (far_ret)
        ex      (sp), hl
        ret

;; Хук прерывания (fw_irq_hook): страница - на время ui_frame, потом та, что
;; была в порту при входе. Теневую копию не пишет: основной поток мог
;; прерваться между ее записью и выводом в порт.
_ui_frame_isr::
        ld      a, (_fat_port_shadow)
        push    af
        and     #0xFF - P7FFD_PAGE_MASK
        or      #UI_PAGE
        ld      bc, #PORT_7FFD
        out     (c), a
        call    _ui_frame
        pop     af
        ld      bc, #PORT_7FFD
        out     (c), a
        ret

;; Из crt0 до обнуления переменных: страница лежит в файле с s__DATA,
;; переписать ее в 0xC000 страницы UI_PAGE. Хвост файла за 0xC000 загрузка
;; положила в страницу 0: он идет через место ниже 0xC000, уже
;; переписанное, порциями по UI_CHUNK (место не меньше, проверяет
;; cutbin.js). Окно - назад в страницу 0.
UI_CHUNK .equ   0x1000
_ui_bank_load::
        ld      a, #P7FFD_ROM48 | UI_PAGE
        call    bank_out
        ld      hl, #0xC000
        ld      de, #s__DATA
        or      a
        sbc     hl, de
        ld      b, h
        ld      c, l                    ; BC - место до 0xC000
        ld      hl, #s__UIBANK
        ld      de, #l__UIBANK
        add     hl, de
        ld      de, #0xC000
        or      a
        sbc     hl, de                  ; HL - длина страницы
        sbc     hl, bc
        jr      nc, 00001$              ; HL - хвост за 0xC000
        add     hl, bc
        ld      b, h
        ld      c, l
        ld      hl, #0
00001$:
        push    hl
        ld      hl, #s__DATA
        ld      de, #0xC000
        ldir
        pop     hl
        ld      ix, #0xC000             ; IX - хвост в странице 0, DE - куда
00002$:
        ld      a, h
        or      l
        jr      z, 00004$
        ld      bc, #UI_CHUNK
        sbc     hl, bc
        jr      nc, 00003$
        add     hl, bc
        ld      b, h
        ld      c, l
        ld      hl, #0
00003$:                                 ; BC - порция, HL - хвост за ней
        push    hl
        push    de
        push    bc
        ld      a, #P7FFD_ROM48
        call    bank_out
        push    ix
        pop     hl
        ld      de, #s__DATA
        ldir
        push    hl
        pop     ix
        pop     bc
        pop     de
        ld      a, #P7FFD_ROM48 | UI_PAGE
        call    bank_out
        ld      hl, #s__DATA
        ldir
        pop     hl
        jr      00002$
00004$:
        ld      a, #P7FFD_ROM48
bank_out:
        push    bc
        ld      bc, #PORT_7FFD
        out     (c), a
        pop     bc
        ret
