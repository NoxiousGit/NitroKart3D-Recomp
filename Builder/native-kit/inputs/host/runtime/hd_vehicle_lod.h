#pragma once

#include <math.h>
#include <stdint.h>
#include <string.h>

static inline float hd_vehicle_lod_vertical_scale(const float projection[16]) {
    // The eye-space vertical axis lands in clip-space X on a rotated drawable.
    return sqrtf(projection[4]*projection[4] + projection[5]*projection[5]);
}

// Projected height is measured in pixels on the 320-line reference viewport.
// Distance is the camera-space distance in Fuse world units.
static inline unsigned hd_vehicle_lod_select(unsigned previous, float height, float distance) {
    if (previous >= 3 ? height > 55.f || distance < 18.f : height >= 46.f || distance <= 22.f)
        return 2;
    if (previous == 4 ? height <= 25.f && distance >= 35.f : height < 19.f && distance > 42.f)
        return 4;
    return 3;
}

static inline int hd_vehicle_lod_near(unsigned previous, float height) {
    return previous == 1 ? height >= 76.f : height > 88.f;
}

static inline int hd_vehicle_lod_economy(int previous, float height, float distance) {
    return previous ? height < 65.f && distance > 13.f : height < 58.f && distance > 16.f;
}

static inline int32_t hd_vehicle_front_axle_inset(const uint8_t *chassis, unsigned wheel) {
    static const uint8_t cortex[][32] = {
        {0x02,0x12,0xd2,0x94,0x6b,0x9b,0xac,0x23,0x3b,0x3f,0x7d,0x02,0x7d,0xaa,0x98,0xc0,
         0x32,0xb0,0x49,0xb8,0x4e,0x31,0x21,0x21,0x9b,0xeb,0x9f,0x19,0x2c,0x43,0x84,0xcc},
        {0x17,0x77,0xa3,0xf6,0x60,0x68,0xb7,0x36,0x37,0x89,0xeb,0x11,0x8e,0x93,0x21,0x3a,
         0xf1,0x72,0xcb,0x9e,0xba,0xb0,0x09,0x30,0xd5,0x25,0x14,0x79,0x1a,0x2c,0x9b,0x6f},
        {0x10,0xbf,0x9c,0xa4,0xb0,0xbc,0x50,0x89,0xb5,0x60,0xdb,0x0b,0x8c,0x97,0xaf,0xb4,
         0xf4,0xc6,0x02,0x11,0x6c,0x48,0xbb,0x2e,0xaf,0x2a,0xd3,0xaf,0xdc,0x45,0x0b,0x40},
    };
    if (!chassis || wheel == 0 || wheel > 2) return 0;
    for (unsigned i = 0; i < sizeof cortex / sizeof *cortex; ++i)
        if (!memcmp(chassis, cortex[i], sizeof cortex[i])) return 27594; // 0.40 units after front wheel scale.
    return 0;
}
