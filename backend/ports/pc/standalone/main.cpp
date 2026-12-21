// SPDX-License-Identifier: MIT
// player_standalone: плеер без хоста под управлением одной задачи - модель
// устройства со своим экраном (lilka). Задача экрана шлёт команды в
// очередь; задача управления их исполняет и зовёт только player/player.h и
// player/status.h; звук идёт цепочкой плеера своими задачами в WAV.
//
//   player_standalone ФАЙЛ ВЫХОД.wav [СЕКУНДЫ]
//
// Сценарий экрана: открыть, через треть времени пауза на секунду, дальше
// до конца времени, стоп. В конце - строка с числом кадров WAV.
#include <cstdio>
#include <cstdlib>

#include "FreeRTOS.h"
#include "queue.h"
#include "task.h"

#include "core/io/byte_source.h"
#include "core/memory/track_memory.h"

#include "player/audio/audio_chain.h"
#include "player/player.h"
#include "player/status.h"

#include "standalone.h"
#include "pc/wav_writer.h"

namespace pc::standalone {

namespace {

// --- Источник трека: файл с диска ---

struct FileSource {
    std::FILE* f  = nullptr;
    uint32_t size = 0;
};

uint32_t file_read(void* self, void* dst, uint32_t n) {
    return static_cast<uint32_t>(std::fread(dst, 1, n, static_cast<FileSource*>(self)->f));
}
bool file_seek(void* self, uint32_t offset) {
    auto* s = static_cast<FileSource*>(self);
    return offset <= s->size && std::fseek(s->f, static_cast<long>(offset), SEEK_SET) == 0;
}
uint32_t file_size(void* self) {
    return static_cast<FileSource*>(self)->size;
}

// --- Команды экрана ---

enum class Op : uint8_t { Open, Pause, Resume, Stop, Quit };

struct Args {
    const char* path = nullptr;
    const char* out  = nullptr;
    uint32_t seconds = 10;
};

Args s_args;
QueueHandle_t s_cmds = nullptr;
WavWriter s_wav;
uint32_t s_frames = 0;

void send(Op op) {
    xQueueSend(s_cmds, &op, portMAX_DELAY);
}

void ended(void*, uint32_t played_frames) {
    std::printf("standalone: track ended, %u frames\n", static_cast<unsigned>(played_frames));
}

// Задача управления: единственная, кто зовёт плеер.
void control_task(void*) {
    static FileSource src;
    static player::TrackRequest req;
    for (;;) {
        Op op;
        if (xQueueReceive(s_cmds, &op, pdMS_TO_TICKS(10)) == pdTRUE) {
            switch (op) {
                case Op::Open: {
                    src.f = std::fopen(s_args.path, "rb");
                    if (src.f == nullptr) {
                        std::printf("standalone: cannot open %s\n", s_args.path);
                        std::exit(1);
                    }
                    std::fseek(src.f, 0, SEEK_END);
                    src.size = static_cast<uint32_t>(std::ftell(src.f));
                    std::fseek(src.f, 0, SEEK_SET);
                    req.src                           = soundsinth::io::ByteSource{&src, &file_read, &file_seek, &file_size};
                    req.length                        = src.size;
                    req.client.ended                  = &ended;
                    const uint32_t ms                 = player::track_begin(nullptr, nullptr);
                    const player::LoadOutcome outcome = player::track_load(req, ms);
                    std::printf("standalone: open %s - %s, %u frames\n", s_args.path, outcome == player::LoadOutcome::Playing ? "playing" : "FAILED",
                                static_cast<unsigned>(player::track_total_frames()));
                    break;
                }
                case Op::Pause:
                case Op::Resume:
                    player::set_paused(op == Op::Pause);
                    break;
                case Op::Stop:
                    player::track_drop("standalone stop");
                    break;
                case Op::Quit:
                    s_wav.close();
                    std::printf("standalone: wav %u frames, %u s\n", static_cast<unsigned>(s_frames), static_cast<unsigned>(s_frames / 44100u));
                    std::exit(0);
            }
        }
        if (player::track_playing()) {
            player::track_step();
            player::track_poll_end();
        }
    }
}

// Задача экрана: сценарий вместо человека.
void screen_task(void*) {
    const uint32_t ms = s_args.seconds * 1000u;
    send(Op::Open);
    vTaskDelay(pdMS_TO_TICKS(ms / 3));
    send(Op::Pause);
    vTaskDelay(pdMS_TO_TICKS(1000));
    std::printf("standalone: paused %u, position %u frames\n", static_cast<unsigned>(player::playback().playback_paused.load()),
                static_cast<unsigned>(player::playback().playback_frames.load()));
    send(Op::Resume);
    vTaskDelay(pdMS_TO_TICKS(ms - ms / 3));
    send(Op::Stop);
    vTaskDelay(pdMS_TO_TICKS(500));
    send(Op::Quit);
    vTaskDelete(nullptr);
}

} // namespace

void wav_put(const int16_t* interleaved, uint32_t frames) {
    s_wav.write_frames(interleaved, frames);
    s_frames += frames;
}

} // namespace pc::standalone

int main(int argc, char** argv) {
    using namespace pc::standalone;
    if (argc < 3) {
        std::printf("usage: player_standalone FILE OUT.wav [SECONDS]\n");
        return 2;
    }
    s_args.path = argv[1];
    s_args.out  = argv[2];
    if (argc > 3) s_args.seconds = static_cast<uint32_t>(std::atoi(argv[3]));
    if (!s_wav.open(s_args.out, 44100)) {
        std::printf("standalone: cannot write %s\n", s_args.out);
        return 1;
    }
    soundsinth::memory::track_memory_create(player::track_memory());
    s_cmds = xQueueCreate(8, sizeof(Op));
    xTaskCreate(&player::audio::audio_chain_task, "app_task", 4096, nullptr, tskIDLE_PRIORITY + 1, nullptr);
    xTaskCreate(&control_task, "control", 4096, nullptr, tskIDLE_PRIORITY + 1, nullptr);
    xTaskCreate(&screen_task, "screen", 1024, nullptr, tskIDLE_PRIORITY + 1, nullptr);
    vTaskStartScheduler();
    return 1;
}
