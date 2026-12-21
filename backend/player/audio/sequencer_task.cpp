// SPDX-License-Identifier: MIT
#include "player/audio/sequencer_task.h"

#include "player/base/config.h"

namespace player::audio {

namespace {

// Задача и её семафоры - одни на всю работу прошивки.
ParkedTask s_task;
platform::Semaphore* s_go   = nullptr; // рендер -> секвенсор: пора делать тик
platform::Semaphore* s_done = nullptr; // секвенсор -> рендер: тик сделан
platform::OsObjectPlace s_go_place;
platform::OsObjectPlace s_done_place;

} // namespace

SequencerTask::SequencerTask(soundsinth::engine::TrackerEngine& engine) : engine_(engine) {
    if (!s_task.created()) {
        s_go   = platform::os_sem_create(s_go_place, 0, 1);
        s_done = platform::os_sem_create(s_done_place, 0, 1);
        s_task.create<SequencerTask, &SequencerTask::run>(platform::TaskRole::Sequencer, "sequencer_task", SOUNDSINTH_RENDER_TASK_PRIORITY);
    }
    // Тик с прошлого трека не переносится: остаток обернулся бы пропущенным
    // тиком. Сбрасывается здесь, а не в задаче: задача сейчас заведомо стоит
    // на старте, а рендер нового трека ещё не заведён и тика не просил.
    while (platform::os_sem_try_wait(s_go)) {
    }
    while (platform::os_sem_try_wait(s_done)) {
    }
    s_task.launch(this);
}

void SequencerTask::run_tick([[maybe_unused]] void* user) {
    platform::os_sem_post(s_go);
    platform::os_sem_wait(s_done);
}

void SequencerTask::stop() {
    s_task.request_stop();
    platform::os_sem_post(s_go); // разбудить, если ждёт тика
    s_task.wait_stopped(nullptr);
}

void SequencerTask::run() {
    for (;;) {
        platform::os_sem_wait(s_go);
        // Остановка проверяется после пробуждения: stop() будит этим же
        // семафором, и тик делать уже не нужно.
        if (s_task.stop_requested()) break;
        engine_.run_tick();
        ++ticks_;
        platform::os_sem_post(s_done);
    }
}

} // namespace player::audio
