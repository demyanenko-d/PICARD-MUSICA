;; m3u_glue.s - переходники z80_fw для m3u.c и songs.c (только Ugly Player): соглашение
;; SDCC, ошибка - код возврата, IX сохраняется.

        .module m3u_glue

        .globl  _fw_tab_clear
        .globl  _fw_tab_add
        .globl  _fw_next_clus
        .globl  _fat_tab_clear
        .globl  _fat_tab_add
        .globl  _fat_next_clus
        .globl  _fat_clus
        .globl  _fat_ent_clus
        .globl  m32_copy
        .globl  _fw_tab_or
        .globl  _fat_tab_rec
        .globl  fat_page_leave

        .area   _CODE

;; Флаг переноса -> код возврата: 0 получилось, 1 нет.
mg_cy:
        ld      a, #0
        rla
        ret

;; u8 fw_next_clus(void) - в _fat_ent_clus следующий кластер его цепочки.
;; 1 - цепочка кончилась или карта не ответила.
_fw_next_clus::
        push    ix
        ld      hl, #_fat_clus
        ld      de, #_fat_ent_clus
        call    m32_copy
        call    _fat_next_clus
        push    af
        ld      hl, #_fat_ent_clus
        ld      de, #_fat_clus
        call    m32_copy
        pop     af
        pop     ix
        jp      mg_cy

;; void fw_tab_clear(void) - пустая область _fat_tab_dir.
_fw_tab_clear::
        jp      _fat_tab_clear

;; u8 fw_tab_add(void) - запись из _fat_ent_* в область, _fat_ent_end - на
;; нуле имени. 1 - места нет.
_fw_tab_add::
        push    ix
        call    _fat_tab_add
        pop     ix
        jp      mg_cy

;; void fw_tab_or(u8 bits, u16 i) - разряды bits в атрибуты записи i
;; области; номер не проверяется.
_fw_tab_or::
        push    ix
        push    af
        ex      de, hl
        call    _fat_tab_rec
        pop     af
        or      (hl)
        ld      (hl), a
        call    fat_page_leave
        pop     ix
        ret
