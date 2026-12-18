#pragma once

#include <stdint.h>

static inline float hd_pickup_position(int32_t target, int32_t slope, float remaining) {
    if (remaining < 0.f) remaining = 0.f;
    return (float)target + (float)slope * (remaining / 16384.f);
}

static inline float hd_lap_position(float elapsed, int32_t width) {
    if (elapsed < 512.f) return (float)width * (1.f - elapsed / 512.f);
    if (elapsed <= 2000.f) return 0.f;
    if (elapsed > 2512.f) elapsed = 2512.f;
    return -(float)width * ((elapsed - 2000.f) / 512.f);
}

static inline float hd_start_position(unsigned state, float elapsed, int32_t height) {
    const float center = (float)(((int64_t)height * 0x4ccc) >> 16) + 32.f;
    const float progress = elapsed / 1500.f;
    float position = state == 0 ? center * (progress < 1.f ? progress : 1.f) : center * (1.f - progress);
    if (position < -32.f) position = -32.f;
    return position - 32.f;
}

static inline int hd_hud_ink(unsigned kind, uint8_t rgba[4]) {
    /* Match the exact stable gradient endpoints. Animated colors keep their alpha. */
    if (kind < 4 || kind > 6 || rgba[0] != 255 || rgba[2] != 0) return 0;
    const int dark = rgba[1] == 160 && rgba[3] == 50;
    const int light = rgba[1] == 255 && rgba[3] == 255;
    if (!dark && !light) return 0;
    rgba[0] = 255;
    rgba[1] = dark ? 184 : 232;
    rgba[2] = dark ? 38 : 111;
    rgba[3] = 255;
    return 1;
}
