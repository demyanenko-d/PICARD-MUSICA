// SPDX-License-Identifier: MIT
#pragma once

// USB-адаптер Bluetooth для экрана конфигуратора. Реализует порт; на ПК
// адаптера нет. Только с Core1.

#include <cstdint>

namespace platform {

enum class BtState : uint8_t {
    None, // адаптер не вставлен
    Starting,
    Silent, // вставлен, на команды не отвечает
    Ready,
    Search,
};

struct BtAdapter {
    BtState state;
    uint16_t vid;
    uint16_t pid;
    uint16_t company; // изготовитель чипа по списку Bluetooth SIG
    uint8_t version;  // номер версии HCI: 6 - Bluetooth 4.0
    bool classic;
    bool le;
};
BtAdapter bt_adapter();

enum class BtKind : uint8_t { Other, Keyboard, Mouse, KeyboardMouse, Gamepad, Hid };

struct BtDevice {
    uint8_t addr[6]; // старший байт первым, как пишут на устройстве
    bool le;
    BtKind kind;
    int8_t rssi;         // дБм, 0 - не известен
    char name[32];       // пустое - имени нет
    uint32_t cod;        // класс устройства Classic
    uint16_t appearance; // вид устройства LE
};

// Поиск около 20 с; список прошлого поиска стирается. false - адаптер занят.
bool bt_search();
void bt_search_stop();
// Найденные в порядке появления; номер устройства до нового поиска постоянен.
uint32_t bt_device_count();
bool bt_device(uint32_t i, BtDevice& out);

// --- Подключение по слову пользователя, одно ---

enum class BtPhase : uint8_t { None, Connecting, Pairing, Passkey, Opening, Done, Failed };
struct BtAttempt {
    BtPhase phase;
    uint8_t digits; // знаков кода, который набирают на клавиатуре
    uint32_t passkey;
    const char* fault; // причина отказа
    bool pairs;        // с новым сопряжением
    bool again;        // сохранённый ключ не подошёл: bt_pair_again
};
// Найденное устройство: с сопряжением. false - занято другим делом или уже
// подключено.
bool bt_connect(uint32_t found);
BtAttempt bt_attempt();
void bt_cancel();
// То же устройство с новым сопряжением. false - прежняя связь ещё закрывается.
bool bt_pair_again();

// --- Сопряжённые: подключаются сами, пока их не отключили ---

inline constexpr uint32_t kBtSavedMax = 8;
struct BtSaved {
    BtDevice device; // rssi, cod и appearance - нули
    bool connected;
};
// false - место i пусто.
bool bt_saved(uint32_t i, BtSaved& out);
bool bt_saved_connect(uint32_t i);
void bt_saved_disconnect(uint32_t i); // до bt_saved_connect или перезапуска
void bt_saved_forget(uint32_t i);

// --- Верхний ряд клавиатуры: клавиши нажимают по очереди, с F1 по F12 ---

inline constexpr uint32_t kBtFKeys = 12;
enum class BtFKey : uint8_t { Wait, Own, Set, Skipped };  // Own - F1-F12 шлёт сама
enum class BtFKeyNote : uint8_t { None, Used, Ordinary }; // почему нажатие не принято
struct BtFKeys {
    bool active; // false - не начато или клавиатура отключилась
    uint8_t at;  // какую ждём; kBtFKeys - всё, раскладка действует
    BtFKeyNote note;
    BtFKey key[kBtFKeys];
};
// Сопряжённая и подключённая клавиатура. Прежняя раскладка - до конца настройки.
bool bt_fkeys_start(uint32_t i);
BtFKeys bt_fkeys();
void bt_fkeys_skip();
void bt_fkeys_stop();

// Перед перезапуском платы: закрыть соединения и сбросить адаптер. Звать, пока
// не вернёт true; работу делает виток USB.
bool bt_shut_down();
// Все места подряд для записи в настройки; nullptr - хоста нет.
const uint8_t* bt_saved_store();

} // namespace platform
