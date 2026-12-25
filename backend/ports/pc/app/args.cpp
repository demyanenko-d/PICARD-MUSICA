// SPDX-License-Identifier: MIT
// Ключи командной строки ПК-плеера.

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>

#include "core/midi/midi.h"
#include "core/voice/voice.h"
#include "player/load/session_loader.h"

#include "app.h"

namespace pc::app {

uint8_t g_mod_pan     = 100;
bool g_mod_steps      = false;
int32_t g_highpass_hz = -1;
bool g_auto_volume    = false;
std::vector<uint8_t> g_bank_bytes;
soundsinth::midi::bank::Bank g_bank;

int parse_args(int argc, char** argv, AppArgs& args) {
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--render-wav") == 0 && i + 1 < argc) {
            args.wav_path = argv[++i];
        } else if (std::strcmp(argv[i], "--bank") == 0 && i + 1 < argc) {
            std::ifstream bf(argv[i + 1], std::ios::binary);
            if (!bf) {
                std::fprintf(stderr, "bank cannot be opened: %s\n", argv[i + 1]);
                return 1;
            }
            g_bank_bytes.assign(std::istreambuf_iterator<char>(bf), std::istreambuf_iterator<char>());
            const char* berr = nullptr;
            if (!soundsinth::midi::bank::bank_open(g_bank_bytes.data(), static_cast<uint32_t>(g_bank_bytes.size()), g_bank, &berr)) {
                std::fprintf(stderr, "bank cannot be read: %s\n", berr ? berr : "?");
                return 1;
            }
            std::printf("bank: %s, instruments %u, samples %u\n", g_bank.header->name, g_bank.header->instrument_count, g_bank.header->sample_count);
            // Загрузчику сэмплов по плану: без банка .mid ему взять PCM
            // неоткуда. На плате это делает open_bank при старте.
            player::load::session_loader_set_bank(&g_bank);
            ++i;
        } else if (std::strcmp(argv[i], "--seconds") == 0 && i + 1 < argc) {
            args.seconds          = std::atof(argv[++i]);
            args.seconds_explicit = true;
        } else if (std::strcmp(argv[i], "--song") == 0 && i + 1 < argc) {
            args.song = static_cast<uint16_t>(std::strtoul(argv[++i], nullptr, 0));
        } else if (std::strcmp(argv[i], "--song-seconds") == 0 && i + 1 < argc) {
            args.song_seconds = static_cast<uint16_t>(std::strtoul(argv[++i], nullptr, 10));
        } else if (std::strcmp(argv[i], "--song-fade") == 0 && i + 1 < argc) {
            args.song_fade = static_cast<uint8_t>(std::strtoul(argv[++i], nullptr, 10));
        } else if (std::strcmp(argv[i], "--list-image") == 0 && i + 1 < argc) {
            args.list_image_path = argv[++i];
        } else if (std::strcmp(argv[i], "--play-file") == 0 && i + 1 < argc) {
            args.play_file_path = argv[++i];
        } else if (std::strcmp(argv[i], "--by-channel-dir") == 0 && i + 1 < argc) {
            args.by_channel_dir = argv[++i];
        } else if (std::strcmp(argv[i], "--mod-panning") == 0 && i + 1 < argc) {
            const unsigned long pan = std::strtoul(argv[++i], nullptr, 10);
            g_mod_pan               = static_cast<uint8_t>(pan > 100u ? 100u : pan);
        } else if (std::strcmp(argv[i], "--psram-kb") == 0 && i + 1 < argc) {
            args.psram_kb = static_cast<uint32_t>(std::strtoul(argv[++i], nullptr, 10));
        } else if (std::strcmp(argv[i], "--prefetch-seconds") == 0 && i + 1 < argc) {
            args.prefetch_seconds = static_cast<uint32_t>(std::strtoul(argv[++i], nullptr, 10));
        } else if (std::strcmp(argv[i], "--grid") == 0 && i + 1 < argc) {
            // "16:3" - строк на долю и тиков на строку, вместо выбора по темпу.
            const char* g  = argv[++i];
            char* end      = nullptr;
            const long rpb = std::strtol(g, &end, 10);
            const long tpr = (end && *end == ':') ? std::strtol(end + 1, nullptr, 10) : 0;
            if (rpb > 0 && tpr > 0) soundsinth::midi::set_forced_grid(static_cast<uint8_t>(rpb), static_cast<uint8_t>(tpr));
        } else if (std::strcmp(argv[i], "--keep-lead") == 0) {
            // Не срезать ведущую паузу .mid. Нужно поканальным замерам: иначе
            // каждый вырезанный канал начинается своей первой нотой и рендеры
            // расходятся между собой на десятки секунд.
            soundsinth::midi::set_trim_lead_silence(false);
        } else if (std::strcmp(argv[i], "--keep-tail") == 0) {
            // Не срезать тишину после последней ноты .mid: чужой экспорт её
            // сохраняет, и для сверки длительностей она нужна.
            soundsinth::midi::set_trim_tail_silence(false);
        } else if (std::strcmp(argv[i], "--comp") == 0 && i + 1 < argc) {
            // "порог%:степень" - например 90:4 это порог на 90% шкалы и
            // сжатие 4:1. Порог в процентах, а не в децибелах: у полной
            // шкалы проценты нагляднее. Компрессор - ступень лимитера, ключ
            // включает её; без ключа её не включает ни один формат.
            const char* c       = argv[++i];
            char* end           = nullptr;
            const double pct    = std::strtod(c, &end);
            const double ratio  = (end && *end == ':') ? std::strtod(end + 1, nullptr) : 2.0;
            args.comp_threshold = static_cast<int32_t>(32768.0 * pct / 100.0);
            args.comp_amount    = static_cast<int32_t>(32768.0 * (1.0 - 1.0 / (ratio > 1.0 ? ratio : 1.0)));
        } else if (std::strcmp(argv[i], "--auto-volume") == 0) {
            g_auto_volume = true;
        } else if (std::strcmp(argv[i], "--no-limiter") == 0) {
            args.no_limiter = true;
        } else if (std::strcmp(argv[i], "--ay-stereo") == 0 && i + 1 < argc) {
            const char* v  = argv[++i];
            args.ay_stereo = static_cast<uint8_t>(std::strcmp(v, "abc") == 0 ? 1 : std::strcmp(v, "mono") == 0 ? 2 : 0);
        } else if (std::strcmp(argv[i], "--ay-ym") == 0) {
            args.ay_ym = true;
        } else if (std::strcmp(argv[i], "--save-log") == 0 && i + 1 < argc) {
            args.save_log = argv[++i];
        } else if (std::strcmp(argv[i], "--linear-interp") == 0) {
            args.linear_interp = true;
        } else if (std::strcmp(argv[i], "--highpass") == 0 && i + 1 < argc) {
            g_highpass_hz = static_cast<int32_t>(std::strtol(argv[++i], nullptr, 10));
        } else if (std::strcmp(argv[i], "--mod-steps") == 0) {
            g_mod_steps = true;
        } else if (std::strcmp(argv[i], "--no-interp") == 0) {
            soundsinth::engine::voice_set_hold_render(true);
        } else if (std::strcmp(argv[i], "--hermite") == 0) {
            args.hermite_interp = true;
        } else if (std::strcmp(argv[i], "--voice-cull") == 0) {
            args.voice_cull = true;
        } else if (std::strcmp(argv[i], "--trace-rows") == 0) {
            args.trace_rows = true;
        } else if (std::strcmp(argv[i], "--prefetch-positions") == 0 && i + 1 < argc) {
            args.prefetch_positions = static_cast<uint16_t>(std::strtoul(argv[++i], nullptr, 10));
            args.progressive        = true;
        } else if (std::strcmp(argv[i], "--unused-samples") == 0) {
            args.unused_samples = true;
        } else if (std::strcmp(argv[i], "--load-plan") == 0) {
            args.load_plan = true;
        } else if (std::strcmp(argv[i], "--sample-report") == 0 && i + 1 < argc) {
            args.sample_report      = argv[++i];
            args.prefetch_positions = 0xffff;
            args.progressive        = true;
        } else if (std::strcmp(argv[i], "--soft-knee") == 0 && i + 1 < argc) {
            args.soft_knee = std::atof(argv[++i]);
        } else if (std::strcmp(argv[i], "--then") == 0 && i + 1 < argc) {
            args.then_path = argv[++i];
        } else if (std::strcmp(argv[i], "--ym2608-rom") == 0 && i + 1 < argc) {
            args.rhythm_rom_path = argv[++i];
        } else if (std::strcmp(argv[i], "--vgm-loading") == 0 && i + 1 < argc) {
            args.vgm_loading_bps = std::atoi(argv[++i]);
        } else if (std::strcmp(argv[i], "--board-load") == 0) {
            args.board_load = true;
        } else if (std::strcmp(argv[i], "--through-pool") == 0) {
            args.through_pool = true;
        } else if (std::strcmp(argv[i], "--load-kbps") == 0 && i + 1 < argc) {
            args.load_kbps = static_cast<uint32_t>(std::strtoul(argv[++i], nullptr, 10));
        } else if (std::strcmp(argv[i], "--partial") == 0) {
            // Грузить весь план, но не отменять трек из-за сэмплов, которые не
            // влезли, - как ведёт себя плата. Строгий путь (умолчание) на таком
            // файле не играет; здесь звучит то, что поместилось, и печатается,
            // сколько не влезло.
            args.prefetch_positions = 0xffff;
            args.progressive        = true;
        }
    }
    return -1;
}

} // namespace pc::app
