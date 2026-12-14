// SPDX-License-Identifier: MIT
#pragma once

// Диалог файла конфигуратора: навигатор machine::nav по носителям SD и
// USB, с каталогами.
//
// Выбор: годный файл - заданной длины (и расширения, если задано);
// остальные видны, но не выбираются. Выбранный открывается, и его читает
// тот, кто открыл диалог.
//
// Запись: каталог выбирается так же, N - новый файл в нём, ENTER на годном
// файле - записать поверх него; имя правится в строке под списком.
// Существующий файл заменяется после второго ENTER.

#include <cstdint>

#include "devices/storage/fatfs.h"

#include "machine/nav/nav.h"
#include "setup/ui/ui_dialogs.h"

namespace setup::ui {

class FileDialog final : public UiDialog {
public:
    // Файл открыт, длина проверена: прочитать. chunk - буфер kChunkBytes в
    // SRAM. Возвращает nullptr или причину отказа для строки состояния -
    // тогда диалог остаётся открытым.
    using TakeFn                          = const char* (*)(FIL& f, uint8_t* chunk, const char* name, void* ctx);
    static constexpr uint32_t kChunkBytes = 512;
    static constexpr uint32_t kNameMax    = 40;

    // bytes - длина годного файла; ext - его расширение с точкой, nullptr -
    // любое.
    void open(uint32_t bytes, TakeFn take, void* ctx, const char* ext = nullptr);
    // Запись bytes байт из data под именем name (по умолчанию).
    void open_save(const uint8_t* data, uint32_t bytes, const char* ext, const char* name);
    // Закрылся записью или чтением, а не отменой.
    bool done() const { return done_; }
    bool key(ConfigUi& ui, uint8_t k) override;
    const char* render(const ConfigUi& ui, Pen& p, const char* label) const override;
    bool full_screen() const override { return true; }

private:
    static constexpr int kItems = 128;

    void start(uint32_t bytes, const char* ext);
    void close();
    bool take(const machine::nav::Place& at);
    void name_from(const char* s);
    bool name_key(uint8_t k);
    bool write();

    machine::nav::Navigator nv_;
    machine::nav::Item items_[kItems];
    machine::nav::Memory mem_;
    FATFS fs_[2];
    FIL file_;
    uint8_t chunk_[kChunkBytes];
    bool held_[2]{}; // том был подключён до диалога: не снимать
    uint32_t bytes_      = 0;
    TakeFn take_         = nullptr;
    void* ctx_           = nullptr;
    const uint8_t* data_ = nullptr; // запись: что писать; nullptr - выбор
    bool saving() const { return data_ != nullptr; }
    const char* ext_ = nullptr;
    char name_[kNameMax + 1]{};
    uint8_t name_len_ = 0;
    bool naming_      = false;     // правится имя
    bool replace_     = false;     // файл есть, следующий ENTER - заменить
    machine::nav::Place target_{}; // каталог записи
    bool done_          = false;
    uint8_t top_        = 0;
    const char* status_ = "";
};

} // namespace setup::ui
