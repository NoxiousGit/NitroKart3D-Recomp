#include "hd_hud_math.h"

void hd_podium_position(int32_t x_q16) {
    if (trace_runtime) trace_runtime->graphics.hd_podium_residue = (x_q16 % 65536) / 65536.f;
}

void hd_hud_motion_end(void) {
    if (trace_runtime) trace_runtime->graphics.hd_hud_kind = 0;
}

void hd_hud_motion(uint32_t kind, uint32_t owner, int32_t x, int32_t y) {
    Runtime *rt = trace_runtime;
    if (!rt) return;
    Graphics *g = &rt->graphics;
    g->hd_hud_kind = kind;
    g->hd_hud_x = x;
    g->hd_hud_y = y;
    g->hd_hud_dx = g->hd_hud_dy = 0.f;
    const unsigned fraction = g->probe.have_pose ? g->probe.fraction : 0;
    g->hd_hud_fraction = fraction;
    const float elapsed = fraction < 65536 ? fraction * (50.f / 65536.f) : 0.f;
    if (!g->hd_hud_baseline && kind <= 3 && g->probe.have_pose) {
        if (kind <= 2) {
            const uint32_t offset = kind == 1 ? 0x664 : 0x688;
            const int32_t *data = guest_readable_memory(rt, owner + offset, kind == 1 ? 32 : 36);
            if (data) {
                const int32_t remaining = data[kind == 1 ? 7 : 8];
                const int index = kind == 1 ? 0 : 2;
                if (remaining > 0 && remaining <= (kind == 1 ? 400 : 16384)) {
                    const int32_t target_x = data[kind == 1 ? 5 : 6], target_y = data[kind == 1 ? 6 : 7];
                    const float from_x = hd_pickup_position(target_x, data[index], remaining);
                    const float from_y = hd_pickup_position(target_y, data[index + 1], remaining);
                    if (floorf(from_x) == (float)data[kind == 1 ? 2 : 0] &&
                        floorf(from_y) == (float)data[kind == 1 ? 3 : 1]) {
                        g->hd_hud_dx = hd_pickup_position(target_x, data[index], remaining - elapsed) - floorf(from_x);
                        g->hd_hud_dy = hd_pickup_position(target_y, data[index + 1], remaining - elapsed) - floorf(from_y);
                    }
                }
            }
        } else {
            const uint32_t *clock = guest_readable_memory(rt, owner + 0x344u, 0x2cu);
            const uint32_t *display = guest_readable_memory(rt, owner + 0x414u, 4);
            const int32_t *width = display ? guest_readable_memory(rt, *display, 4) : NULL;
            if (clock && width && *width > 0 && *width <= 2048) {
                const uint32_t age = clock[0] - clock[10];
                if (age <= 2512) g->hd_hud_dx = hd_lap_position((float)age + elapsed, *width) - x;
            }
        }
    }
    if (!g->hd_hud_baseline && (kind == 4 || kind == 5))
        g->hd_hud_dx = kind == 4 ? g->hd_podium_residue : -g->hd_podium_residue;
    if (!g->hd_hud_baseline && kind == 7 && g->probe.have_pose) {
        const uint32_t *state = guest_readable_memory(rt, owner + 0x488u, 8);
        const uint32_t *clock = guest_readable_memory(rt, owner + 0x344u, 4);
        const uint32_t *display = guest_readable_memory(rt, owner + 0x414u, 4);
        const int32_t *height = display ? guest_readable_memory(rt, *display + 4, 4) : NULL;
        if (state && clock && height && *height > 0 && *height <= 2048 &&
            (state[0] == 0 || state[0] == 1 || state[0] == 10)) {
            const uint32_t age = *clock - state[1];
            if (age <= 3000) {
                const float start = hd_start_position(state[0], (float)age, *height);
                if (fabsf(start - y) <= 1.05f)
                    g->hd_hud_dy = hd_start_position(state[0], (float)age + elapsed, *height) - y;
            }
        }
    }
}

static bool hd_hud_projection_begin(const Graphics *g, GLfloat saved[16]) {
    if (!g->hd_hud_kind || (!g->hd_hud_dx && !g->hd_hud_dy)) return false;
    GLfloat projection[16];
    GLint viewport[4];
    glGetFloatv(GL_PROJECTION_MATRIX, saved);
    glGetIntegerv(GL_VIEWPORT, viewport);
    if (viewport[2] <= 0 || viewport[3] <= 0) return false;
    memcpy(projection, saved, sizeof projection);
    const float scale = 2.f * drawable_scale(g);
    for (unsigned i = 0; i < 16; i += 4) {
        projection[i] -= g->hd_hud_dy * scale * projection[i + 3] / viewport[2];
        projection[i + 1] -= g->hd_hud_dx * scale * projection[i + 3] / viewport[3];
    }
    glMatrixMode(GL_PROJECTION);
    glLoadMatrixf(projection);
    glMatrixMode(g->matrix_mode ? g->matrix_mode : GL_MODELVIEW);
    return true;
}

static void hd_hud_projection_end(const Graphics *g, bool applied, const GLfloat saved[16], bool drawn) {
    if (applied) {
        glMatrixMode(GL_PROJECTION);
        glLoadMatrixf(saved);
        glMatrixMode(g->matrix_mode ? g->matrix_mode : GL_MODELVIEW);
    }
    if (drawn && g->hd_hud_trace && g->hd_hud_kind)
        fprintf(g->hd_hud_trace, "%u\t%llu\t%u\t%d\t%d\t%.4f\t%.4f\t%u\t%u\n",
            g->presentation_count + 1, (unsigned long long)probe_now(), g->hd_hud_kind,
            g->hd_hud_x, g->hd_hud_y, g->hd_hud_x + (applied ? g->hd_hud_dx : 0.f),
            g->hd_hud_y + (applied ? g->hd_hud_dy : 0.f), g->hd_hud_fraction, g->probe.updates);
}

static const void *hd_hud_ink_begin(Runtime *rt, uint32_t vertices, uint8_t (*colors)[4]) {
    const Graphics *g = &rt->graphics;
    if (g->hd_hud_kind < 4 || g->hd_hud_kind > 6 || g->hd_hud_baseline || !g->colors_enabled ||
        g->colors.components != 4 || g->colors.type != GL_UNSIGNED_BYTE || vertices > 256 || !vertices) return NULL;
    const uint8_t *original = guest_readable_memory(rt, g->colors.address, (vertices - 1) * g->colors.stride + 4);
    if (!original) return NULL;
    bool has_dark = false, has_light = false;
    for (uint32_t i = 0; i < vertices; ++i) {
        memcpy(colors[i], original + i * g->colors.stride, 4);
        const unsigned alpha = colors[i][3];
        if (!hd_hud_ink(g->hd_hud_kind, colors[i])) return NULL;
        has_dark |= alpha == 50;
        has_light |= alpha == 255;
    }
    if (!has_dark || !has_light) return NULL;
    if (g->hd_hud_trace && !(rt->hd_hud_ink_logged & (1u << g->hd_hud_kind))) {
        rt->hd_hud_ink_logged |= 1u << g->hd_hud_kind;
        __android_log_print(ANDROID_LOG_INFO, TAG, "HD HUD ink kind=%u vertices=%u blend=%d:%04x,%04x",
            g->hd_hud_kind, vertices, rt->hd_blend_enabled, rt->hd_blend_src, rt->hd_blend_dst);
    }
    glColorPointer(4, GL_UNSIGNED_BYTE, 0, colors);
    return original;
}
