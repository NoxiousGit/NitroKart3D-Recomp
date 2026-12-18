#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <math.h>

typedef enum {
    FRAME_SCENE_MENU,
    FRAME_SCENE_LOADING,
    FRAME_SCENE_RACE,
    FRAME_SCENE_PAUSE,
    FRAME_SCENE_RESULTS,
} FrameScene;

static inline int64_t frame_period_ns(double interval, bool high_frame_rate) {
    const bool double_refresh = high_frame_rate && fabs(interval - 1.0 / 60.0) < 0.000001;
    return llround(interval * (double_refresh ? 500000000.0 : 1000000000.0));
}

static inline int64_t frame_scene_period_ns(double interval, bool high_frame_rate, FrameScene scene) {
    if (!high_frame_rate || fabs(interval - 1.0 / 60.0) >= 0.000001)
        return frame_period_ns(interval, false);
    if (scene == FRAME_SCENE_LOADING || scene == FRAME_SCENE_PAUSE)
        return llround(interval * 2000000000.0);
    return frame_period_ns(interval, scene == FRAME_SCENE_RACE);
}

static inline bool frame_timer_sync(int fd, int64_t *armed_period, int64_t requested_period,
                                    bool foreground, bool key_window, bool surface_ready,
                                    bool (*program)(int, int64_t)) {
    const int64_t target = foreground && key_window && surface_ready ? requested_period : 0;
    if (fd < 0 || target == *armed_period) return true;
    if (!program(fd, target)) return false;
    *armed_period = target;
    return true;
}
