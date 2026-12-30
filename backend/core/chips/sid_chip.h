// SPDX-License-Identifier: MIT
#pragma once

// MOS 6581 и 8580 (SID, Commodore 64): три голоса, фильтр и громкость.
// Цифровая часть - с точностью до такта. Аналоговая часть и волны считаются
// шагами по kStep тактов: ровный участок волны - циклом, шаг с фронтом,
// сбросом или сдвигом шума - по такту. Шаги чип прибавляет на шину, дальше
// их ведёт SidOut.

#include <cstdint>

#include "core/chips/sid_voice.h"

namespace soundsinth::chips {

// Шаги выхода чипов по сторонам: чип прибавляет, SidOut забирает.
struct SidBus {
    static constexpr uint32_t kSteps = 140;
    static constexpr uint32_t kLate  = 12; // шагов чип бывает впереди забранного
    uint32_t first                   = 0;  // такт чипа первого шага
    float y[2][kSteps]               = {};
};

class SidChip {
public:
    static constexpr uint32_t kVoices = 3;
    static constexpr uint32_t kStep   = 4;

    enum class Model : uint8_t { Mos6581, Mos8580 };

    // Отрезок таблицы: значение в x - a + b * x.
    struct Line {
        float a, b;
        float at(float x) const { return a + b * x; }
    };
    static constexpr uint32_t kLines     = 128;
    static constexpr uint32_t kVoltStep  = 16; // отрезков на вольт
    static constexpr uint32_t kVoltLines = 172;
    // Вход интегратора 6581 по напряжению источника при срезе и резонансе
    // регистров: затвор, ток со стороны источника за шаг, квадрат обратной
    // связи BP. Считается при первом чтении: gate.a == 0 - ещё нет.
    struct Drive {
        Line gate, in, back;
    };
    // Кривые каскадов 6581 при нынешних регистрах. Память - от владельца: у
    // 8580 их нет.
    struct Curves {
        Drive drive[kVoltLines];
        Line sum[kLines];
        Line loud[kLines]; // микшер и громкость вместе
        float gate;        // для чего они посчитаны
        uint8_t res, sum_ins, loud_ins, loud_vol;
    };

    // Место чипа на шине: стороны (разряды 0 и 1) и усиление.
    struct Place {
        SidBus* bus;
        uint8_t sides;
        float gain;
    };

    // clock - такт чипа, Гц; curves нужны 6581.
    void init(uint32_t clock, Model model, const Place& place, Curves* curves, SidMixes* mixes);
    // Счёт до такта cycle; запись после него действует с этого такта.
    void run_to(uint32_t cycle);
    void write(uint8_t reg, uint8_t v);
    uint32_t heard() const;

private:
    static constexpr uint32_t kBlock = 128; // шагов разом

    struct Voice {
        SidOsc osc;
        SidEnvelope env;
        uint32_t inc       = 0; // шаг фазы: частота, при TEST - 0
        int32_t sum        = 0; // уровень волны, сумма за такты шага
        uint16_t held      = 0; // последний выход волны: держится при волне 0
        uint32_t fade      = 0; // шагов до потери разрядов held
        uint32_t test_from = 0; // такт установки TEST
        bool quiet         = true;
        // Готовая таблица сочетания волн, одна из двух: на время block() и
        // voice().
        const uint8_t* cut   = nullptr;
        const int16_t* level = nullptr; // SidMixes::levels()
    };

    // Интегратор 6581: напряжение на конденсаторе и вход каскада, оба со
    // сдвигом kShift.
    struct Stage {
        float u    = 0;
        float node = 0;
        float out() const { return node - u; }
        void feed(const Drive& d, float vi);
    };

    // Такты блока, на которых меняется старший разряд фазы.
    struct Edges {
        uint16_t at[16] = {}; // у прижатой фазы подъём и спад - в одном такте
        uint8_t n       = 0;
        bool high       = false; // разряд в начале блока
        bool rises(uint32_t i) const { return high == ((i & 1u) != 0); }
        bool ends_high() const { return high != ((n & 1u) != 0); }
        void turn(uint32_t t) { at[n++] = static_cast<uint16_t>(t); }
    };

    bool old() const { return model_ == Model::Mos6581; }
    void block(uint32_t n);
    void cycles(uint32_t n);
    void finish();
    uint32_t wave(Voice& o, uint32_t ring);
    int32_t tone(Voice& o, uint32_t ring);
    uint32_t phase(Voice& o, uint32_t ring);
    void edges(uint32_t v, uint32_t n);
    void pass(uint32_t v, uint32_t n);
    float step(Voice& o, const Edges& src, uint32_t t, uint32_t turns, uint32_t& i, bool& high, Edges* own);
    void voice(uint32_t v, uint32_t n, float* y, Edges* own);
    void mixed(const Voice& o, uint32_t ring, uint32_t n, float* y, const float (&c)[3]) const;
    void fade(Voice& o);
    // Голос идёт на выход; третий мимо фильтра отключается разрядом 7 в 0x18.
    bool heard_out(uint32_t v) const { return v != 2 || (reson_ & 4u) != 0 || (mode_ & 0x80u) == 0; }
    void find_cut(Voice& o) {
        const uint8_t* const t = mixed_wave(o.osc.ctrl) ? mixes_->find(o.osc.ctrl, old(), now_, dac_) : nullptr;
        const bool levels      = SidMixes::levels(o.osc.ctrl);
        o.cut                  = levels ? nullptr : t;
        o.level                = levels ? reinterpret_cast<const int16_t*>(t) : nullptr;
    }
    // Сочетание волн без шума.
    static bool mixed_wave(uint32_t ctrl) { return (ctrl & 0x80u) == 0 && (ctrl >> 4 & ((ctrl >> 4) - 1u)) != 0; }
    void analog(const float* in, float* direct, uint32_t n, uint32_t vol);
    // direct - на входе звук мимо фильтра, на выходе итог; он же прибавлен к to.
    void analog_6581(const float* in, float* direct, float* to, uint32_t n, uint32_t vol);
    void analog_8580(const float* in, float* direct, float* to, uint32_t n, uint32_t vol);
    int32_t dac(uint32_t w) const { return dac_[0][w >> 6] + dac_[1][w & 63u]; }
    void set_filter();
    bool hold(float in, float* direct, uint32_t n, float part);
    void fill(uint32_t i);
    const Drive& drive(float v);
    void renew(uint32_t ins);
    void fill_loud(uint32_t i);

    Voice v_[kVoices];
    Edges edges_[kVoices];
    bool lead_[kVoices] = {}; // фазу голоса слушает следующий
    uint32_t now_       = 0;  // такт чипа
    uint32_t clock_     = 0;
    Model model_        = Model::Mos8580;
    Place place_        = {};
    // Регистры фильтра и громкости.
    uint16_t cutoff_ = 0;
    uint8_t reson_   = 0; // 0x17: резонанс и голоса в фильтр
    uint8_t mode_    = 0; // 0x18: вид фильтра и громкость
    uint32_t vol_    = 0; // сумма громкости за такты шага
    // Коэффициенты и состояние аналоговой части.
    float w0_ = 0, damp_ = 0;
    float bp_ = 0, lp_ = 0;
    float gate_ = 0; // 6581: квадрат выхода ЦАП среза
    Stage stage_[2]; // 6581: BP и LP
    Curves* curves_     = nullptr;
    SidMixes* mixes_    = nullptr;
    bool flat_          = false; // вход фильтра в блоке постоянный
    uint32_t idle_      = 0;     // шагов без выбранного режима фильтра
    int32_t zero_       = 0;     // уровень ЦАП волны без звука
    int16_t dac_[2][64] = {};    // старшие 6 разрядов волны, младшие
    int16_t env_[256]   = {};
};

} // namespace soundsinth::chips
