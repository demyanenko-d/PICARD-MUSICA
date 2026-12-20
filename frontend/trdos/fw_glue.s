;; fw_glue.s - переходники между z80_fw и соглашением SDCC: библиотека
;; отдаёт ошибку во флаге CY, u32 в DEHL (у SDCC старшее слово в HL),
;; приёмник в IX.
;;
;; IX сохраняется вокруг каждого вызова: SDCC держит в нём указатель кадра,
;; а разбор FAT и приём в память его портят.

        .module fw_glue

        .globl  _fw_sd_init
        .globl  _fw_mount
        .globl  _fw_page_check
        .globl  _fw_dir_open_root
        .globl  _fw_dir_open_ent
        .globl  _fw_dir_load
        .globl  _fw_dir_get
        .globl  _fw_dir_find
        .globl  _fw_find_chr
        .globl  _fw_dir_cont
        .globl  _fw_dir_seek
        .globl  _fw_tab_reset
        .globl  _fw_dir_page
        .globl  _fw_open
        .globl  _fw_seek
        .globl  _fw_read_sectors_to_bus
        .globl  _fw_read_bytes

        .globl  _sd_init
        .globl  _fat_mount
        .globl  _fat_page_check
        .globl  _fat_dir_open
        .globl  _fat_dir_open_root
        .globl  _fat_dir_load
        .globl  _fat_dir_get
        .globl  _fat_tab_find
        .globl  _fat_dir_cont
        .globl  _fat_dir_seek
        .globl  _fat_tab_reset
        .globl  _fat_open
        .globl  _fat_seek
        .globl  _fat_read_sectors_to_port
        .globl  _fat_read_bytes
        .globl  _fat_clus
        .globl  _fat_ent_clus
        .globl  _fw_clus_read
        .globl  _fat_clus_to_lba
        .globl  _fat_lba
        .globl  _sd_read_sector
        .globl  m32_copy

        .area   _DATA
_fw_find_chr::  .ds     1       ; что ищет fw_dir_find

        .area   _CODE

;; Флаг переноса -> код возврата: 0 получилось, 1 нет.
fw_cy:
        ld      a, #0
        rla                     ; перенос въезжает в младший бит
        ret

;; u8 fw_sd_init(void)
_fw_sd_init::
        push    ix
        call    _sd_init
        pop     ix
        jp      fw_cy

;; u8 fw_mount(void)
_fw_mount::
        push    ix
        call    _fat_mount
        pop     ix
        jp      fw_cy

;; u8 fw_page_check(void)
_fw_page_check::
        push    ix
        call    _fat_page_check
        pop     ix
        jp      fw_cy

;; u8 fw_dir_open_root(void)
_fw_dir_open_root::
        push    ix
        call    _fat_dir_open_root
        pop     ix
        jp      fw_cy

;; u8 fw_dir_open_ent(void) - открыть каталог, чей кластер лежит в записи
;; fat_ent_clus, то есть в той, которую только что выбрали.
_fw_dir_open_ent::
        ld      hl, #_fat_clus
        ld      de, #_fat_ent_clus
        call    m32_copy
        push    ix
        call    _fat_dir_open
        pop     ix
        jp      fw_cy

;; u8 fw_dir_load(void)
_fw_dir_load::
        push    ix
        call    _fat_dir_load
        pop     ix
        jp      fw_cy

;; u8 fw_dir_cont(void) - дочитать каталог в область с места fw_dir_seek.
_fw_dir_cont::
        push    ix
        call    _fat_dir_cont
        pop     ix
        jp      fw_cy

;; u8 fw_dir_seek(const u8 *pos) - встать на место обхода; 0 - встали,
;; 1 - карта не ответила, 2 - сектор каталога уже не тот.
_fw_dir_seek::
        push    ix
        call    _fat_dir_seek
        pop     ix
        ret     c
        xor     a
        ret

;; void fw_tab_reset(void)
_fw_tab_reset::
        jp      _fat_tab_reset

;; u8 fw_dir_get(u16 i) - номер записи уже в HL, как и надо библиотеке.
_fw_dir_get::
        push    ix
        call    _fat_dir_get
        pop     ix
        jp      fw_cy

;; u16 fw_dir_find(u16 from, u16 n) - номер записи среди n подряд с номера
;; from: с кластером fat_ent_clus, а при fw_find_chr не ноль - с именем на
;; этот знак. 0xFFFF - такой нет.
_fw_dir_find::
        ld      b, d
        ld      c, e
        ld      a, (_fw_find_chr)
        call    _fat_tab_find
        ex      de, hl
        ret     nc
        ld      de, #0xFFFF
        ret

;; void fw_dir_page(u8 page) - включить страницу в окно 0xC000.
;;
;; Нужна сортировке списка: таблица указателей каталога лежит в этой
;; странице.
_fw_dir_page::
        push    ix
        call    _fat_page_set
        pop     ix
        ret

;; u8 fw_clus_read(u8 n, void *dst) - сектор n кластера fat_ent_clus
;; текущего тома в dst, мимо открытого файла: так читается каталог образа,
;; пока играет другой файл. n меньше fat_spc - забота вызывающего.
_fw_clus_read::
        push    ix
        push    de
        push    af
        ld      hl, #_fat_clus
        ld      de, #_fat_ent_clus
        call    m32_copy
        call    _fat_clus_to_lba
        pop     af
        ld      hl, (_fat_lba)
        ld      e, a
        ld      d, #0
        add     hl, de
        ld      de, (_fat_lba + 2)
        jr      nc, fw_cr_lba
        inc     de
fw_cr_lba:
        pop     ix              ; IX = dst: приёмник сектора
        call    _sd_read_sector
        pop     ix
        jp      fw_cy

;; u8 fw_open(void)
_fw_open::
        push    ix
        call    _fat_open
        pop     ix
        jp      fw_cy

;; void fw_seek(u32 pos)
;;
;; Единственное место, где половинки 32-битного числа меняются местами:
;; SDCC держит старшее слово в HL, библиотека - в DE.
_fw_seek::
        ex      de, hl
        push    ix
        call    _fat_seek
        pop     ix
        ret

;; u8 fw_read_sectors_to_bus(u16 sectors)
_fw_read_sectors_to_bus::
        push    ix
        ld      b, h
        ld      c, l
        call    _fat_read_sectors_to_port
        pop     ix
        jp      fw_cy

;; u8 fw_read_bytes(void *dst, u16 count)
_fw_read_bytes::
        push    ix
        push    hl
        pop     ix
        ld      b, d
        ld      c, e
        call    _fat_read_bytes
        pop     ix
        jp      fw_cy

