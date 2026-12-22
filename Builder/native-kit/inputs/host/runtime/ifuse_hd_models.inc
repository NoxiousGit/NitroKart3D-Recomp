#include "ifuse_hd_scene_registry.inc"
#include "hd_vehicle_lod.h"

enum { HD_MODEL_CAPTURE_LIMIT = 128 };

static void hd_model_capture_next_epoch(Graphics *g) {
    if (!g->hd_model_capture_requested) return;
    ++g->hd_model_capture_epoch;
    g->hd_model_capture_budget = HD_MODEL_CAPTURE_LIMIT;
    g->hd_capture_body_batch = 0;
    memset(g->hd_pose_samples, 0, sizeof g->hd_pose_samples);
}

void hd_model_scope(uint32_t mesh, uint32_t batch) {
    Runtime *rt = trace_runtime;
    if (!rt) return;
    Graphics *g = &rt->graphics;
    g->hd_model = rt->hd_enabled && (g->hd_models || g->hd_model_capture_budget) ? mesh : 0;
    g->hd_model_batch = g->hd_model ? batch : 0;
    g->hd_scene_model = false;
}

void hd_scene_model_scope(uint32_t scene, uint32_t batch) {
    Runtime *rt = trace_runtime;
    if (rt) {
        Graphics *g = &rt->graphics;
        g->hd_scene_batch = batch;
        g->hd_adven_deck_batch = false;
        if (rt->hd_scene_vfs_offset == 376645u && (rt->hd_adven_deck_texture[0] || rt->hd_adven_deck_texture[1])) {
            static const uint16_t deck_batches[] = {5, 6, 19, 20, 21, 32, 49, 50, 64, 82, 92, 153, 164,
                                                    174, 184, 185, 198, 423, 455, 465};
            const uint32_t *object = guest_memory(rt, scene, 0x28);
            if (object && batch >= object[9] && (batch - object[9]) % 14 == 0) {
                const uint32_t index = (batch - object[9]) / 14;
                for (unsigned i = 0; i < sizeof deck_batches / sizeof *deck_batches; ++i)
                    if (index == deck_batches[i]) { g->hd_adven_deck_batch = true; break; }
            }
        }
    }
    if (!rt || !rt->graphics.probe.rendering || !rt->hd_cutout_name ||
        rt->hd_cutout_name != rt->hd_texture0 || !rt->hd_alpha_test) return;
    hd_model_scope(scene, batch);
    rt->graphics.hd_scene_model = rt->graphics.hd_model != 0;
}

static const uint32_t *hd_model_data(Runtime *rt, uint32_t mesh) {
    const uint32_t *object = guest_memory(rt, mesh, 0x20);
    return object ? guest_memory(rt, object[7], 0x20) : NULL;
}

static void hd_capture_record(Runtime *rt, const char *kind, uint32_t mesh, unsigned record,
                              const void *data, size_t length) {
    char path[768];
    const int size = snprintf(path, sizeof path, "%s/hd-%s-%08x-%02u.bin",
                              rt->activity->internalDataPath, kind, mesh, record);
    if (size <= 0 || (size_t)size >= sizeof path) return;
    FILE *file = fopen(path, "wb");
    if (!file) return;
    fwrite(data, 1, length, file);
    fclose(file);
}

static void hd_capture_skeleton(Runtime *rt, uint32_t mesh, unsigned record, uint32_t flat, uint32_t bones) {
    const uint32_t *nodes = guest_readable_memory(rt, flat, bones * 12u);
    if (!nodes) return;
    int32_t joints[128][4];
    for (unsigned i = 0; i < bones; ++i) {
        const uint32_t parent_distance = nodes[i*3 + 1] & 0xffffu;
        const uint32_t *node = guest_readable_memory(rt, nodes[i*3], 0x54);
        if (!node || parent_distance > i) return;
        joints[i][0] = parent_distance ? (int32_t)(i - parent_distance) : -1;
        memcpy(joints[i] + 1, node + 0x48/4, 12);
    }
    hd_capture_record(rt, "rig", mesh, record, joints, bones * sizeof joints[0]);
}

static bool hd_model_atlas_large(const HdReplacementDraw *draw) {
    return (uint64_t)draw->texture_width * draw->texture_height * 4 > 8u * 1024 * 1024;
}

static void hd_model_atlas_parameters(void) {
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
}

static bool hd_model_upload_atc(unsigned width, unsigned height, GLenum format, const uint8_t *blocks) {
    const size_t bytes = hd_atc_size(width, height, format);
    const uint64_t start = probe_now();
    const bool uploaded = hd_atc_level(width, height, format, 0, bytes, blocks);
    madvise((void *)blocks, bytes, MADV_DONTNEED);
    if (uploaded)
        __android_log_print(ANDROID_LOG_INFO, TAG, "HD ATC upload width=%u height=%u format=%04x bytes=%zu call_ms=%.3f",
                            width, height, format, bytes, (probe_now() - start) / 1000000.0);
    return uploaded;
}

static GLuint hd_model_atlas(Graphics *g, const HdReplacementDraw *draw, GLint original) {
    for (unsigned i = 0; i < sizeof g->hd_model_atlases / sizeof *g->hd_model_atlases; ++i) {
        typeof(g->hd_model_atlases[0]) *atlas = &g->hd_model_atlases[i];
        if (atlas->rgba == draw->rgba) return atlas->queued ? 0 : atlas->name;
        if (atlas->rgba) continue;
        atlas->rgba = draw->rgba;
        atlas->atc = draw->atc_blocks && hd_atc_supported(g) ? draw->atc_blocks : NULL;
        atlas->atc_format = draw->atc_format;
        if (hd_model_atlas_large(draw)) {
            atlas->width = draw->texture_width;
            atlas->height = draw->texture_height;
            atlas->queued = true;
            ++g->hd_model_atlas_pending;
            return 0;
        }
        GLuint name = 0;
        glGenTextures(1, &name);
        if (name) {
            glBindTexture(GL_TEXTURE_2D, name);
            if (!atlas->atc || !hd_model_upload_atc(draw->texture_width, draw->texture_height,
                                                    atlas->atc_format, atlas->atc)) {
                glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, draw->texture_width, draw->texture_height,
                             0, GL_RGBA, GL_UNSIGNED_BYTE, draw->rgba);
                // These immutable file-backed bytes can be faulted in again if EGL is recreated.
                madvise((void *)draw->rgba, (size_t)draw->texture_width * draw->texture_height * 4, MADV_DONTNEED);
            }
            hd_model_atlas_parameters();
            glBindTexture(GL_TEXTURE_2D, (GLuint)original);
        }
        if (glGetError() && name) {
            glDeleteTextures(1, &name);
            name = 0;
        }
        return atlas->name = name;
    }
    return 0;
}

// One large atlas at a time. Draws can fall back until the texture is complete.
// Keep both the upload and sampling on the existing EGL context.
static bool hd_model_upload_atlas_rows(Graphics *g) {
    if (!g->hd_model_atlas_pending || g->active_texture > GL_TEXTURE0) return false;
    for (unsigned i = 0; i < sizeof g->hd_model_atlases / sizeof *g->hd_model_atlases; ++i) {
        typeof(g->hd_model_atlases[0]) *atlas = &g->hd_model_atlases[i];
        if (!atlas->queued) continue;
        if (!atlas->name && atlas->atc) {
            const size_t bytes = hd_atc_size(atlas->width, atlas->height, atlas->atc_format);
            if (atlas->atc_prefetched < bytes && bytes > (2u << 20)) {
                if (!atlas->atc_prefetched)
                    madvise((void *)atlas->atc, bytes, MADV_WILLNEED);
                const size_t available = bytes - atlas->atc_prefetched;
                const size_t batch = available > (2u << 20) ? (2u << 20) : available;
                const long page_size = sysconf(_SC_PAGESIZE);
                const size_t stride = page_size > 0 ? (size_t)page_size : 4096u;
                const volatile uint8_t *mapping = atlas->atc + atlas->atc_prefetched;
                for (size_t byte = 0; byte < batch; byte += stride) (void)mapping[byte];
                atlas->atc_prefetched += batch;
                return true;
            }
        }
        GLint original = 0;
        glGetIntegerv(GL_TEXTURE_BINDING_2D, &original);
        if (!atlas->name) {
            glGenTextures(1, &atlas->name);
            if (atlas->name) {
                glBindTexture(GL_TEXTURE_2D, atlas->name);
                if (atlas->atc && hd_model_upload_atc(atlas->width, atlas->height, atlas->atc_format, atlas->atc))
                    atlas->rows = atlas->height;
                else
                    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, atlas->width, atlas->height,
                                 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
                hd_model_atlas_parameters();
            }
        } else {
            const size_t row_bytes = atlas->width * 4;
            const unsigned budget = (2 * 1024 * 1024) / row_bytes;
            const unsigned remaining = atlas->height - atlas->rows;
            const unsigned count = budget < remaining ? budget : remaining;
            glBindTexture(GL_TEXTURE_2D, atlas->name);
            glTexSubImage2D(GL_TEXTURE_2D, 0, 0, atlas->rows, atlas->width, count, GL_RGBA,
                            GL_UNSIGNED_BYTE, atlas->rgba + atlas->rows * row_bytes);
            atlas->rows += count;
        }
        glBindTexture(GL_TEXTURE_2D, (GLuint)original);
        if (glGetError() != GL_NO_ERROR || !atlas->name) {
            if (atlas->name) glDeleteTextures(1, &atlas->name);
            atlas->name = 0;
            atlas->queued = false;
            --g->hd_model_atlas_pending;
            madvise((void *)atlas->rgba, (size_t)atlas->width * atlas->height * 4, MADV_DONTNEED);
            __android_log_print(ANDROID_LOG_WARN, TAG, "HD atlas upload failed width=%u height=%u",
                                atlas->width, atlas->height);
        } else if (atlas->rows == atlas->height) {
            atlas->queued = false;
            --g->hd_model_atlas_pending;
            madvise((void *)atlas->rgba, (size_t)atlas->width * atlas->height * 4, MADV_DONTNEED);
            __android_log_print(ANDROID_LOG_INFO, TAG, "HD atlas ready width=%u height=%u",
                                atlas->width, atlas->height);
        }
        return true;
    }
    return false;
}

static void hd_model_release_graphics(Graphics *g) {
    if (g->context == EGL_NO_CONTEXT || eglGetCurrentContext() != g->context) return;
    for (unsigned i = 0; i < sizeof g->hd_model_atlases / sizeof *g->hd_model_atlases; ++i)
        if (g->hd_model_atlases[i].name) glDeleteTextures(1, &g->hd_model_atlases[i].name);
    for (unsigned i = 0; i < sizeof g->hd_model_draw_state / sizeof *g->hd_model_draw_state; ++i) {
        if (g->hd_model_draw_state[i].buffers[1]) glDeleteBuffers(1, &g->hd_model_draw_state[i].buffers[1]);
#ifdef IFUSE_HD_SKIN_VBO
        if (g->hd_model_draw_state[i].skin_buffer) glDeleteBuffers(1, &g->hd_model_draw_state[i].skin_buffer);
#endif
    }
    for (unsigned i = 0; i < sizeof g->hd_model_index_buffers / sizeof *g->hd_model_index_buffers; ++i)
        if (g->hd_model_index_buffers[i].name) glDeleteBuffers(1, &g->hd_model_index_buffers[i].name);
}

#ifndef IFUSE_VISIBILITY_TEST
static GLuint hd_model_indices(Graphics *g, const HdReplacementDraw *draw) {
    const void *key = draw->index_key ? draw->index_key : draw->indices;
    for (unsigned i = 0; i < sizeof g->hd_model_index_buffers / sizeof *g->hd_model_index_buffers; ++i) {
        if (g->hd_model_index_buffers[i].key == key) return g->hd_model_index_buffers[i].name;
        if (g->hd_model_index_buffers[i].key) continue;
        g->hd_model_index_buffers[i].key = key;
        g->hd_model_index_buffers[i].name = hd_model_buffer(GL_ELEMENT_ARRAY_BUFFER, draw->indices,
                                                           draw->index_count * sizeof(uint16_t));
        return g->hd_model_index_buffers[i].name;
    }
    return 0;
}
#endif

static unsigned hd_model_buffer_slot(const Graphics *g, const HdReplacementDraw *draw) {
    const unsigned count = sizeof g->hd_model_draw_state / sizeof *g->hd_model_draw_state;
    const void *key = draw->vertex_key ? draw->vertex_key : draw->vertices;
    unsigned i = 0;
    while (i < count && g->hd_model_draw_state[i].vertices && g->hd_model_draw_state[i].vertices != key) ++i;
    return i;
}

static GLuint *hd_model_prepare_buffers(Graphics *g, const HdReplacementDraw *draw, bool skinned, unsigned slot) {
    if (slot == sizeof g->hd_model_draw_state / sizeof *g->hd_model_draw_state) return NULL;
    g->hd_model_draw_state[slot].vertices = draw->vertex_key ? draw->vertex_key : draw->vertices;
#ifndef IFUSE_VISIBILITY_TEST
    if (!g->hd_model_draw_state[slot].buffers_attempted) {
        g->hd_model_draw_state[slot].buffers_attempted = true;
        GLuint *buffers = g->hd_model_draw_state[slot].buffers;
        buffers[0] = hd_model_indices(g, draw);
        if (!skinned) buffers[1] = hd_model_buffer(GL_ARRAY_BUFFER, draw->vertices, draw->vertex_count * draw->stride);
    }
#else
    (void)skinned;
#endif
    return g->hd_model_draw_state[slot].buffers;
}

#ifdef IFUSE_HD_SKIN_VBO
static GLuint hd_model_skin_buffer(Graphics *g, unsigned slot, const HdReplacementDraw *draw) {
    enum { budget = 8 * 1024 * 1024 };
    typeof(g->hd_model_draw_state[0]) *state = &g->hd_model_draw_state[slot];
    if (!draw->vertex_revision || state->skin_failed) return 0;
    if (state->skin_revision == draw->vertex_revision) return state->skin_buffer;
    const uint64_t size = (uint64_t)draw->vertex_count * draw->stride;
    const uint32_t other_bytes = g->hd_skin_vbo_bytes - state->skin_size;
    if (!size || size > budget - other_bytes) return 0;
    if (!state->skin_buffer) glGenBuffers(1, &state->skin_buffer);
    if (state->skin_buffer) {
        glBindBuffer(GL_ARRAY_BUFFER, state->skin_buffer);
        glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)size, draw->vertices, GL_DYNAMIC_DRAW);
        glBindBuffer(GL_ARRAY_BUFFER, 0);
    }
    if (glGetError() || !state->skin_buffer) {
        if (state->skin_buffer) glDeleteBuffers(1, &state->skin_buffer);
        state->skin_buffer = 0;
        state->skin_revision = 0;
        state->skin_size = 0;
        state->skin_failed = true;
        g->hd_skin_vbo_bytes = other_bytes;
        return 0;
    }
    state->skin_size = (uint32_t)size;
    g->hd_skin_vbo_bytes = other_bytes + state->skin_size;
    state->skin_revision = draw->vertex_revision;
    return state->skin_buffer;
}
#endif

static void hd_model_preload(Graphics *g) {
    if (hd_model_upload_atlas_rows(g)) return;
    if (!g->hd_models || g->presentation_count < 3 ||
        g->active_texture > GL_TEXTURE0 || (g->hd_lod_warm_done && g->hd_pilot_warm_done)) return;
    HdReplacementDraw pilot;
    const bool have_pilot = !g->hd_pilot_warm_done &&
        hd_models_preload_pilot_at(g->hd_models, g->hd_pilot_warm_cursor, &pilot);
    g->hd_pilot_warm_done = !have_pilot;
    if (g->hd_lod_warm_done && !have_pilot) return;
    GLint original;
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &original);
    if (!g->hd_default_pilot_queued) {
        g->hd_default_pilot_queued = true;
        if (hd_models_preload_default_pilot(g->hd_models, &pilot) && pilot.rgba) {
            hd_model_atlas(g, &pilot, original);
            return;
        }
    }
    if (have_pilot) {
        ++g->hd_pilot_warm_cursor;
        hd_model_atlas(g, &pilot, original);
    }
    if (g->hd_lod_warm_done) return;
    for (unsigned budget = 0; budget < 3; ++budget) {
        HdReplacementDraw draw;
        if (!hd_models_preload_at(g->hd_models, g->hd_lod_warm_cursor, &draw)) {
            g->hd_lod_warm_done = true;
            if (g->hd_lod_warm_cursor)
                __android_log_print(ANDROID_LOG_INFO, TAG, "HD LOD preload complete draws=%u mode=%s",
                                    g->hd_lod_warm_cursor, g->hd_lod_baseline ? "lod1" : "dynamic");
            return;
        }
        if (draw.rgba && !hd_model_atlas_large(&draw)) hd_model_atlas(g, &draw, original);
        hd_model_prepare_buffers(g, &draw, draw.vertex_count == 0, hd_model_buffer_slot(g, &draw));
        ++g->hd_lod_warm_cursor;
    }
}

#ifdef IFUSE_HD_MODEL_DIAGNOSTICS
static int hd_diagnostic_kart_slot(const Graphics *g) {
    if (!g->hd_trace_cart || !g->probe.rendering || !g->probe.have_pose ||
        g->hd_lod_frame != g->presentation_count) return -1;
    for (unsigned slot = 0; slot < 6; ++slot)
        if (g->hd_race_carts[slot] == g->hd_trace_cart) return (int)slot;
    return -1;
}
#endif

static unsigned hd_model_vehicle_lod(Runtime *rt) {
    Graphics *g = &rt->graphics;
    const bool ready = (g->hd_lod_warm_done && g->hd_lod_warm_cursor)
#ifdef IFUSE_HD_MODEL_DIAGNOSTICS
        || rt->hd_diagnostic_fixed_workload
#endif
        ;
    if (!g->hd_trace_cart || g->hd_lod_baseline || !ready ||
        !g->probe.rendering || !g->probe.have_pose || g->hd_lod_frame != g->presentation_count ||
        g->hd_trace_cart == g->hd_race_carts[0]) return 1;
    unsigned slot = 1;
    while (slot < 6 && g->hd_race_carts[slot] != g->hd_trace_cart) ++slot;
    if (slot == 6) return 1;
    if (g->hd_lod_carts[slot].cart == g->hd_trace_cart && g->hd_lod_carts[slot].frame == g->presentation_count)
        return g->hd_lod_carts[slot].level & HD_MODEL_LOD_ECONOMY ? 3 : g->hd_lod_carts[slot].level;
    if (g->hd_lod_view_frame != g->presentation_count) {
        GLfloat projection[16];
        glGetFloatv(GL_PROJECTION_MATRIX, projection);
        g->hd_lod_vertical = hd_vehicle_lod_vertical_scale(projection);
        g->hd_lod_view_frame = g->presentation_count;
    }
    const int32_t *camera = g->probe.camera;
    const int32_t *cart = g->probe.cart[slot];
    float direction[3], position[3];
    for (unsigned i = 0; i < 3; ++i) {
        direction[i] = (float)((int64_t)camera[i+3] - camera[i]) / 65536.f;
        position[i] = (float)((int64_t)cart[i+3] - camera[i]) / 65536.f;
    }
    const float length = sqrtf(direction[0]*direction[0] + direction[1]*direction[1] + direction[2]*direction[2]);
    const float distance = sqrtf(position[0]*position[0] + position[1]*position[1] + position[2]*position[2]);
    const float depth = length > .001f ? (direction[0]*position[0] + direction[1]*position[1] + direction[2]*position[2]) / length : 0.f;
    const unsigned previous = g->hd_lod_carts[slot].cart == g->hd_trace_cart &&
        g->presentation_count - g->hd_lod_carts[slot].frame <= 4 ? g->hd_lod_carts[slot].level : 1;
    unsigned level = 2;
    if (depth > .01f && g->hd_lod_vertical > .01f) {
        const float height = 2.4f * 160.f * g->hd_lod_vertical / depth;
        level = hd_vehicle_lod_near(previous, height) ? 1 :
            hd_vehicle_lod_select(previous & ~HD_MODEL_LOD_ECONOMY, height, distance);
        const uint32_t *driver = guest_memory(rt, g->hd_trace_cart + 0xd4u, sizeof *driver);
        // Keep Dingodile's cockpit detail a little longer during an overtake.
        const float economy_height = driver && *driver == 7 ? height + 7.f : height;
        if (level == 2 && hd_vehicle_lod_economy(previous & HD_MODEL_LOD_ECONOMY, economy_height, distance))
            level |= HD_MODEL_LOD_ECONOMY;
    }
    g->hd_lod_carts[slot].cart = g->hd_trace_cart;
    g->hd_lod_carts[slot].frame = g->presentation_count;
    g->hd_lod_carts[slot].level = level;
    return level & HD_MODEL_LOD_ECONOMY ? 3 : level;
}

void hd_model_pose(uint32_t mesh, uint32_t matrices) {
    Runtime *rt = trace_runtime;
    if (!rt || !rt->hd_enabled || (!rt->graphics.hd_models && !rt->graphics.hd_model_capture_budget)) return;
#ifdef IFUSE_HD_MODEL_DIAGNOSTICS
    if (!hd_diagnostic_allows(rt->hd_diagnostic_mask, HD_DIAG_DRIVER, hd_diagnostic_kart_slot(&rt->graphics))) return;
#endif
    const uint32_t *object = guest_memory(rt, mesh, 0x40);
    const uint32_t *data = object ? guest_memory(rt, object[7], 0x48) : NULL;
    if (!data || !object[15] || !data[16] || !data[17] || data[17] > 128 || object[15] > data[17]) return;
    const int32_t *pose = guest_readable_memory(rt, matrices, data[17] * 48u);
    if (pose) {
        Graphics *g = &rt->graphics;
        if (g->hd_model_capture_budget) {
            const bool in_race = g->probe.rendering;
            for (unsigned i = 0; i < 64; ++i) {
                if (g->hd_pose_samples[i].mesh == mesh && g->hd_pose_samples[i].in_race == in_race) {
                    if (g->hd_pose_samples[i].count >= 3 ||
                        g->presentation_count - g->hd_pose_samples[i].last_frame < 30) break;
                } else if (g->hd_pose_samples[i].mesh) continue;
                g->hd_pose_samples[i].mesh = mesh;
                g->hd_pose_samples[i].in_race = in_race;
                g->hd_pose_samples[i].last_frame = g->presentation_count;
                const unsigned record = g->hd_model_capture_epoch * 256 + i * 3 + g->hd_pose_samples[i].count++;
                hd_capture_record(rt, "pose", mesh, record, pose, data[17] * 48u);
                if (g->hd_pose_samples[i].count == 1) {
                    hd_capture_skeleton(rt, mesh, record, object[14], data[17]);
                }
                break;
            }
        }
        hd_models_pose(g->hd_models, mesh, pose, data[17]);
    }
}

enum { HD_CART_TRACE_BYTES = 0x4b4 };

void hd_vehicle_owner(uint32_t cart, uint32_t data) {
    if (!trace_runtime) return;
    trace_runtime->graphics.hd_trace_cart = cart;
    trace_runtime->graphics.hd_trace_cart_data = data;
    trace_runtime->graphics.hd_wheel_chassis = NULL;
}

void hd_vehicle_wheel(unsigned wheel) {
    if (trace_runtime)
        trace_runtime->graphics.hd_trace_wheel = wheel;
}

static void hd_exhaust_register(Runtime *rt, const HdExhaustOutlet *outlets) {
    Graphics *g = &rt->graphics;
    const uint32_t *visual = guest_memory(rt, g->hd_trace_cart_data, 0x28);
    if (!g->hd_trace_cart || !visual) return;
    unsigned slot = 0;
    for (; slot < sizeof g->hd_exhaust_bindings / sizeof *g->hd_exhaust_bindings; ++slot) {
        if (g->hd_exhaust_bindings[slot].cart == g->hd_trace_cart ||
            !g->hd_exhaust_bindings[slot].cart ||
            g->presentation_count - g->hd_exhaust_bindings[slot].frame > 1) break;
    }
    if (slot == sizeof g->hd_exhaust_bindings / sizeof *g->hd_exhaust_bindings) return;
    g->hd_exhaust_bindings[slot].cart = g->hd_trace_cart;
    g->hd_exhaust_bindings[slot].layout = visual[0x24 / 4];
    g->hd_exhaust_bindings[slot].frame = g->presentation_count;
    g->hd_exhaust_bindings[slot].outlets = outlets;
}

uint64_t hd_exhaust_args(uint32_t cart, uint32_t origin, uint32_t angles, uint32_t cone) {
    const uint64_t unchanged = ((uint64_t)angles << 32) | origin;
    Runtime *rt = trace_runtime;
    if (!rt || !rt->hd_enabled || !cart) return unchanged;
#ifdef IFUSE_HD_MODEL_DIAGNOSTICS
    if (!(rt->hd_diagnostic_mask & HD_DIAG_EXHAUST)) return unchanged;
#endif
    Graphics *g = &rt->graphics;
    if (cone) g->hd_boost_width = g->hd_boost_length = 0;
    for (unsigned i = 0; i < sizeof g->hd_exhaust_bindings / sizeof *g->hd_exhaust_bindings; ++i) {
        if (g->hd_exhaust_bindings[i].cart != cart ||
            g->hd_exhaust_bindings[i].frame != g->presentation_count || !g->hd_exhaust_bindings[i].outlets) continue;
        const uint32_t relative = origin - g->hd_exhaust_bindings[i].layout;
        if (relative != 0xb4u && relative != 0xc0u) return unchanged;
        const unsigned side = relative == 0xc0u;
        const HdExhaustOutlet *outlet = &g->hd_exhaust_bindings[i].outlets[side];
        // Explicit host scratch in the startup globals page, below the guest
        // C++ heap. The render function consumes these copies synchronously.
        const uint32_t scratch = GUEST_BASE + 0x3f00u;
        int32_t *args = guest_memory(rt, scratch, 24);
        if (!args || !guest_readable_memory(rt, angles, 12)) return unchanged;
        memcpy(args, cone ? outlet->boost_position : outlet->position, 12);
        args[3] = cone ? outlet->cone_pitch : outlet->smoke_pitch;
        args[4] = cone ? outlet->cone_yaw : 0;
        args[5] = 0;
        if (cone) {
            g->hd_boost_width = outlet->boost_width;
            g->hd_boost_length = outlet->boost_length;
        }
        const unsigned report = 1u << (side + 2u * cone);
        if (!(g->hd_exhaust_reports & report)) {
            g->hd_exhaust_reports |= report;
            __android_log_print(ANDROID_LOG_INFO, TAG,
                                "HD exhaust slot=%u kind=%s xyz=%d,%d,%d pitch=%d yaw=%d width=%d length=%d",
                                side, cone ? "boost" : "smoke", args[0], args[1], args[2], args[3], args[4],
                                cone ? outlet->boost_width : 65536, cone ? outlet->boost_length : 65536);
        }
        return ((uint64_t)(scratch+12) << 32) | scratch;
    }
    return unchanged;
}

typedef struct {
    const void *cart;
    uint8_t snapshot[HD_CART_TRACE_BYTES];
    int32_t center[3], wheel, steer, scale, speed, force_brake;
    bool have_center;
} HdCartTrace;

static bool hd_cart_trace_begin(Runtime *rt, HdCartTrace *trace) {
    Graphics *g = &rt->graphics;
    if (!g->hd_vehicle_trace || !g->hd_trace_cart || g->hd_vehicle_trace_rows >= 3000) return false;
    const uint32_t *cart = guest_memory(rt, g->hd_trace_cart, HD_CART_TRACE_BYTES);
    const int32_t *visual = guest_memory(rt, g->hd_trace_cart_data, 0x40);
    if (!cart || !visual) return false;
    trace->cart = cart;
    memcpy(trace->snapshot, cart, sizeof trace->snapshot);
    const unsigned slot = g->hd_trace_wheel;
    trace->center[0] = trace->center[1] = trace->center[2] = 0;
    trace->wheel = trace->steer = trace->scale = 0;
    trace->speed = (int32_t)cart[0x1fc / 4];
    trace->force_brake = (int32_t)cart[0x148 / 4];
    trace->have_center = false;
    if (slot > 4) return false;
    if (slot) {
        // CartData::Render uses four consecutive centers and two axle scales.
        const uint32_t layout = (uint32_t)visual[0x24 / 4];
        const uint32_t first = 4 + (slot - 1) * 12;
        trace->have_center = true;
        for (unsigned axis = 0; axis < 3; ++axis) {
            const int32_t *coord = guest_readable_memory(rt, layout + first + axis * 4, 4);
            if (coord) memcpy(&trace->center[axis], coord, 4);
            else trace->have_center = false;
        }
        if (trace->have_center)
            trace->center[1] = (int32_t)((uint32_t)trace->center[1] - (uint32_t)visual[0x30 / 4 + slot - 1]);
        trace->wheel = slot % 2 ? visual[0x28 / 4] : (int32_t)(0u - (uint32_t)visual[0x28 / 4]);
        trace->steer = slot < 3 ? visual[0x2c / 4] : 0;
        const int32_t *scale = guest_readable_memory(rt, layout + (slot < 3 ? 0x34 : 0x38), 4);
        if (scale) {
            memcpy(&trace->scale, scale, 4);
            if (!trace->scale) trace->scale = 65536;
        }
    }
    return true;
}

static void hd_cart_trace_end(Graphics *g, const HdCartTrace *trace, const HdSourceDraw *draw,
                              const HdReplacementDraw *replacement) {
    const uint64_t seed = UINT64_C(14695981039346656037);
    const uint64_t before_hash = hd_scene_hash(seed, trace->snapshot, sizeof trace->snapshot);
    const bool same = !memcmp(trace->snapshot, trace->cart, sizeof trace->snapshot);
    const uint64_t after_hash = same ? before_hash : hd_scene_hash(seed, trace->cart, sizeof trace->snapshot);
    const uint64_t posed_hash = draw->bones
        ? hd_scene_hash(seed, replacement->vertices, replacement->vertex_count * replacement->stride) : 0;
    FILE *file = g->hd_vehicle_trace;
    fprintf(file, "%u\t%u\t%08x\t%u\t%u\t%u\t%d\t%d\t%d\t%d\t%d\t%d\t%d\t%d\t%d\t%016llx\t%016llx\t%016llx\n",
            g->presentation_count, g->probe.updates, g->hd_trace_cart, g->hd_trace_wheel,
            draw->indices, draw->bones, trace->have_center, trace->center[0], trace->center[1], trace->center[2],
            trace->wheel, trace->steer, trace->scale, trace->speed, trace->force_brake, (unsigned long long)before_hash,
            (unsigned long long)after_hash, (unsigned long long)posed_hash);
    if (++g->hd_vehicle_trace_rows == 3000) {
        fclose(file);
        g->hd_vehicle_trace = NULL;
    }
}

static bool hd_draw_distant_wheels(Runtime *rt, const HdReplacementDraw wheels[2], const uint8_t *chassis,
                                  GLint original, bool with_normals) {
    Graphics *g = &rt->graphics;
    const int32_t *visual = guest_readable_memory(rt, g->hd_trace_cart_data, 0x40);
    if (!visual || !original || g->matrix_mode != GL_MODELVIEW) return false;
    const int32_t *layout = guest_readable_memory(rt, (uint32_t)visual[0x24/4], 0x3c);
    if (!layout) return false;
    const GLuint atlases[] = {hd_model_atlas(g, &wheels[0], original), hd_model_atlas(g, &wheels[1], original)};
    if (!atlases[0] || !atlases[1]) return false;
    for (unsigned slot = 0; slot < 4; ++slot) {
        const unsigned side = slot & 1u;
        const HdReplacementDraw *draw = &wheels[side];
        const float *vertices = draw->vertices;
        const int32_t *center = layout + 1 + 3*slot;
        const GLfixed y = (GLfixed)((uint32_t)center[1] - (uint32_t)visual[0x30/4+slot]);
        const GLfixed spin = side ? (GLfixed)(0u - (uint32_t)visual[0x28/4]) : visual[0x28/4];
        const GLfixed scale = layout[(slot < 2 ? 0x34 : 0x38)/4];
        glPushMatrix();
        glTranslatex(center[0], y, center[2]);
        if (side) glRotatex(180*65536, 0, 65536, 0);
        if (slot < 2 && visual[0x2c/4]) glRotatex(visual[0x2c/4], 0, 65536, 0);
        glRotatex(spin, 65536, 0, 0);
        if (scale) glScalex(scale, scale, scale);
        const int32_t inset = hd_vehicle_front_axle_inset(chassis, slot + 1);
        if (inset) glTranslatex(inset, 0, 0);
        glBindTexture(GL_TEXTURE_2D, atlases[side]);
        const GLuint *buffers = hd_model_prepare_buffers(g, draw, false, hd_model_buffer_slot(g, draw));
        const GLuint index = buffers ? buffers[0] : 0, vbo = buffers ? buffers[1] : 0;
        if (vbo) glBindBuffer(GL_ARRAY_BUFFER, vbo);
        glVertexPointer(3, GL_FLOAT, (GLsizei)draw->stride, vbo ? NULL : vertices);
        glTexCoordPointer(2, GL_FLOAT, (GLsizei)draw->stride, vbo ? (const void *)(6*sizeof(float)) : vertices + 6);
        if (with_normals) glNormalPointer(GL_FLOAT, (GLsizei)draw->stride, vbo ? (const void *)(3*sizeof(float)) : vertices + 3);
        if (index) glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, index);
        COMPARE_DRAW(GL_TRIANGLES, 0, (GLsizei)draw->index_count, GL_UNSIGNED_SHORT, draw->indices, 0);
        glDrawElements(GL_TRIANGLES, (GLsizei)draw->index_count, GL_UNSIGNED_SHORT, index ? NULL : draw->indices);
        if (index) glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
        if (vbo) glBindBuffer(GL_ARRAY_BUFFER, 0);
        glPopMatrix();
    }
    return true;
}

static bool hd_draw_pickup(Runtime *rt, const uint8_t *indices, unsigned vertices, unsigned count,
                           unsigned material, const char *kind) {
    Graphics *g = &rt->graphics;
    if (!rt->hd_enabled || !g->hd_models || g->hd_hud_kind || !rt->hd_texture0 ||
        g->active_texture > GL_TEXTURE0 || g->client_texture || g->colors_enabled || g->normals_enabled ||
        !g->texcoords_enabled[0] || g->texcoords_enabled[1] ||
        g->vertices.type != GL_FIXED || g->vertices.components != 3 || g->vertices.stride != 12 ||
        g->texcoords[0].type != GL_FIXED || g->texcoords[0].components != 2 || g->texcoords[0].stride != 8)
        return false;
#ifdef IFUSE_HD_MODEL_DIAGNOSTICS
    if (!(rt->hd_diagnostic_mask & HD_DIAG_OBJECT)) return false;
#endif
    const int32_t *positions = guest_readable_memory(rt, g->vertices.address, vertices * 12u);
    const void *uv = guest_readable_memory(rt, g->texcoords[0].address, vertices * 8u);
    HdSourceDraw source = {0, vertices, count, 1, material, positions, uv, indices};
    HdReplacementDraw draw;
    if (hd_models_draw(g->hd_models, 0, &source, positions, &draw) != HD_MODEL_REPLACED || !draw.rgba)
        return false;
    const unsigned slot = hd_model_buffer_slot(g, &draw);
    if (slot == sizeof g->hd_model_draw_state / sizeof *g->hd_model_draw_state ||
        g->hd_model_draw_state[slot].rejected) return false;
    const GLuint atlas = hd_model_atlas(g, &draw, (GLint)rt->hd_texture0);
    if (!atlas) return false;
    GLuint *buffers = hd_model_prepare_buffers(g, &draw, false, slot);
    const float *visual = draw.vertices;
    glBindTexture(GL_TEXTURE_2D, atlas);
    if (buffers[1]) glBindBuffer(GL_ARRAY_BUFFER, buffers[1]);
    glVertexPointer(3, GL_FLOAT, (GLsizei)draw.stride, buffers[1] ? NULL : visual);
    glTexCoordPointer(2, GL_FLOAT, (GLsizei)draw.stride,
                      buffers[1] ? (const void *)(6 * sizeof(float)) : visual + 6);
    if (buffers[0]) glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, buffers[0]);
    if (draw.alpha_cutout) {
        if (!rt->hd_alpha_test) glEnable(GL_ALPHA_TEST);
        glAlphaFuncx(GL_GEQUAL, 32768);
    }
    COMPARE_DRAW(GL_TRIANGLES, 0, (GLsizei)draw.index_count, GL_UNSIGNED_SHORT, draw.indices, 0);
    glDrawElements(GL_TRIANGLES, (GLsizei)draw.index_count, GL_UNSIGNED_SHORT, buffers[0] ? NULL : draw.indices);
    PROFILE_MODEL_COUNT(MODEL_HD_DRAWS, 1);
    if (draw.alpha_cutout) {
        glAlphaFuncx(g->hd_alpha_function ? g->hd_alpha_function : GL_ALWAYS, g->hd_alpha_reference);
        if (!rt->hd_alpha_test) glDisable(GL_ALPHA_TEST);
    }
    if (buffers[0]) glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
    if (buffers[1]) glBindBuffer(GL_ARRAY_BUFFER, 0);
    glVertexPointer(3, GL_FIXED, 12, positions);
    glTexCoordPointer(2, GL_FIXED, 8, uv);
    glBindTexture(GL_TEXTURE_2D, rt->hd_texture0);
    const GLenum error = glGetError();
    if (error) {
        g->hd_model_draw_state[slot].rejected = true;
        __android_log_print(ANDROID_LOG_WARN, TAG, "HD pickup draw rejected kind=%s error=%04x", kind, error);
        return false;
    }
    if (!g->hd_model_draw_state[slot].logged) {
        g->hd_model_draw_state[slot].logged = true;
        __android_log_print(ANDROID_LOG_INFO, TAG, "HD pickup draw kind=%s triangles=%u frame=%u",
                            kind, draw.index_count / 3, g->presentation_count);
    }
    return true;
}

static bool hd_draw_wumpa(Runtime *rt) {
    const Graphics *g = &rt->graphics;
    const uint32_t *r = rt->guest.r;
    // GfxUtils::DrawSprite has already applied the historical billboard transform.
    if (r[0] != GL_TRIANGLE_FAN || r[1] || r[2] != 4 ||
        g->vertices.address != 0x82024u || g->texcoords[0].address != 0x82054u) return false;
    static const uint8_t triangles[] = {0, 1, 2, 0, 2, 3};
    return hd_draw_pickup(rt, triangles, 4, sizeof triangles, 0x20000u, "wumpa");
}

static bool hd_draw_crate(Runtime *rt, const uint8_t *indices, uint32_t vertices) {
    const Graphics *g = &rt->graphics;
    const uint32_t *r = rt->guest.r;
    // RenderCrate uses shared box geometry. Its two UV tables and texture select the variant.
    if (r[0] != GL_TRIANGLES || r[1] != 36 || r[2] != GL_UNSIGNED_BYTE || r[3] != 0x81f30u ||
        vertices != 14 || g->vertices.address != 0x81da8u || !rt->hd_texture0) return false;
    const uint32_t uv = g->texcoords[0].address;
    if (uv == 0x81e50u && rt->hd_texture0 == g->hd_crate_textures[0])
        return hd_draw_pickup(rt, indices, vertices, r[1], 0x20001u, "question");
    if (uv == 0x81ec0u && rt->hd_texture0 == g->hd_crate_textures[0])
        return hd_draw_pickup(rt, indices, vertices, r[1], 0x20002u, "wood");
    if (uv == 0x81e50u && rt->hd_texture0 == g->hd_crate_textures[1])
        return hd_draw_pickup(rt, indices, vertices, r[1], 0x20003u, "tnt");
    return false;
}

static void hd_draw_rail_edges(Runtime *rt, const uint8_t *indices, unsigned width, uint32_t vertices) {
    Graphics *g = &rt->graphics;
    const uint32_t *r = rt->guest.r;
    enum { max_indices = 39, cell_edge = 50 * 65536, rail_thickness = 6554 };
    if (!rt->hd_enabled || rt->hd_scene_vfs_offset != 1501489u || !g->hd_fairy_rail_texture ||
        g->hd_fairy_rail_texture != rt->hd_texture0 || !rt->hd_alpha_test || !g->hd_scene_batch ||
        !indices || r[0] != GL_TRIANGLES || r[1] < 9 || r[1] > max_indices || r[1] % 3 ||
        (width != 1 && width != 2) || !vertices || vertices > 256 ||
        g->active_texture > GL_TEXTURE0 || g->client_texture || g->texcoords_enabled[1] ||
        !g->texcoords_enabled[0] || g->normals_enabled ||
        g->vertices.type != GL_FIXED || g->vertices.components != 3 || g->vertices.stride != 12 ||
        g->texcoords[0].type != GL_FIXED || g->texcoords[0].components != 2 || g->texcoords[0].stride != 8 ||
        (g->colors_enabled && (g->colors.type != GL_UNSIGNED_BYTE || g->colors.components != 4 || g->colors.stride != 4)))
        return;
    const GLfixed (*positions)[3] = guest_readable_memory(rt, g->vertices.address, vertices * 12u);
    const GLfixed (*uv)[2] = guest_readable_memory(rt, g->texcoords[0].address, vertices * 8u);
    const uint32_t *colors = g->colors_enabled ? guest_readable_memory(rt, g->colors.address, vertices * 4u) : NULL;
    if (!positions || !uv || (g->colors_enabled && !colors)) return;

    unsigned start[max_indices], end[max_indices];
    for (unsigned i = 0; i < r[1]; ++i) {
        const uint8_t *a = indices + i * width, *b = indices + (i % 3 == 2 ? i - 2 : i + 1) * width;
        start[i] = a[0] | (width == 2 ? (unsigned)a[1] << 8 : 0);
        end[i] = b[0] | (width == 2 ? (unsigned)b[1] << 8 : 0);
    }
    GLfixed edge_positions[max_indices * 6][3], edge_uv[max_indices * 6][2];
    uint32_t edge_colors[max_indices * 6];
    unsigned written = 0;
    for (unsigned i = 0; i < r[1]; ++i) {
        const unsigned a = start[i], b = end[i];
        const GLfixed *p = positions[a], *q = positions[b];
        if (!memcmp(p, q, sizeof *positions) ||
            (p[0] == q[0] && (p[0] == cell_edge || p[0] == -cell_edge)) ||
            (p[2] == q[2] && (p[2] == cell_edge || p[2] == -cell_edge))) continue;
        bool shared = false;
        for (unsigned j = 0; j < r[1] && !shared; ++j) {
            if (j == i) continue;
            shared = !memcmp(p, positions[end[j]], sizeof *positions) &&
                     !memcmp(q, positions[start[j]], sizeof *positions);
        }
        if (shared) continue;
        const unsigned endpoints[] = {a, a, b, b, a, b};
        const bool inset[] = {false, true, false, false, true, true};
        for (unsigned j = 0; j < 6; ++j, ++written) {
            const unsigned vertex = endpoints[j];
            memcpy(edge_positions[written], positions[vertex], sizeof *positions);
            memcpy(edge_uv[written], uv[vertex], sizeof *uv);
            if (inset[j]) edge_positions[written][1] -= rail_thickness;
            if (colors) edge_colors[written] = colors[vertex];
        }
    }
    if (!written) return;
    glVertexPointer(3, GL_FIXED, 12, edge_positions);
    glTexCoordPointer(2, GL_FIXED, 8, edge_uv);
    if (colors) glColorPointer(4, GL_UNSIGNED_BYTE, 4, edge_colors);
    COMPARE_DRAW(GL_TRIANGLES, 0, (GLsizei)written, 0, NULL, 0);
    glDrawArrays(GL_TRIANGLES, 0, (GLsizei)written);
    if (!g->hd_fairy_rail_submitted) {
        g->hd_fairy_rail_submitted = true;
        __android_log_print(ANDROID_LOG_INFO, TAG,
                            "HD Fairy 3 rail edge triangles=%u batch=%08x", written / 3, g->hd_scene_batch);
    }
    glVertexPointer(3, GL_FIXED, 12, positions);
    glTexCoordPointer(2, GL_FIXED, 8, uv);
    if (colors) glColorPointer(4, GL_UNSIGNED_BYTE, 4, colors);
}

static unsigned hd_podium_place(Runtime *rt) {
    // ARM frame links lead from the GLES wrapper to CartData::Render. Its
    // saved return identifies one of the three Podium::render call sites.
    uint32_t frame = rt->guest.r[7];
    for (unsigned depth = 0; depth < 12 && frame >= rt->guest.r[13] &&
         frame < GUEST_BASE + 0x2000u && !(frame & 3); ++depth) {
        const uint32_t *link = guest_memory(rt, frame, 8);
        if (!link) break;
        switch (link[1] & ~1u) {
            case 0x3a188: return 1;
            case 0x3a2ac: return 2;
            case 0x3a3d4: return 3;
        }
        if (link[0] <= frame) break;
        frame = link[0];
    }
    return 0;
}

static void hd_podium_draw_report(Graphics *g, unsigned place, const HdSourceDraw *source,
                                  unsigned reason) {
    if (!place || !source->bones) return;
    typeof(g->hd_podium_draw[0]) *report = &g->hd_podium_draw[place - 1];
    if (report->mesh != g->hd_model) {
        *report = (typeof(*report)){0};
        report->mesh = g->hd_model;
    }
    if (!reason && !report->repair_reported && hd_models_last_podium_pose_repaired(g->hd_models)) {
        report->repair_reported = true;
        __android_log_print(ANDROID_LOG_INFO, TAG, "HD podium pose repaired place=%u frame=%u mesh=%08x lod=1",
                            place, g->presentation_count, g->hd_model);
    }
    if (report->reports >= 24 || (report->reports && report->reason == reason)) return;
    report->reason = reason;
    ++report->reports;
    __android_log_print(ANDROID_LOG_INFO, TAG,
        "HD podium place=%u frame=%u mesh=%08x bones=%u vertices=%u indices=%u material=%u lod=1 reason=%u",
        place, g->presentation_count, g->hd_model, source->bones, source->vertices,
        source->indices, source->material, reason);
}

// The story PSkin has three coloured batches. Reuse the Complete rigid
// model only on the original story render path and only as a single unit.
static bool hd_story_guide(Runtime *rt, const uint8_t *indices, unsigned width, unsigned vertices) {
    Graphics *g = &rt->graphics;
    const uint32_t *r = rt->guest.r;
    if (!rt->hd_enabled || !g->hd_models || !g->colors_enabled || !indices ||
        !g->hd_model || !g->hd_model_batch || g->hd_scene_model || g->hd_hud_kind ||
        r[0] != GL_TRIANGLES || (r[14] & ~1u) != 0x67974u ||
        !(vertices == 96 || vertices == 274 || vertices == 281)) return false;
    uint32_t fp = r[7];
    for (unsigned i = 1; i <= 3; ++i) {
        const uint32_t *f = guest_memory(rt, fp, 8);
        if (!fp || (fp & 3u) || !f) return false;
        if (i == 3 && (f[1] & ~1u) != 0x20820u) return false;
        if (i < 3 && (f[0] <= fp || f[0] - fp > 16384)) return false;
        fp = f[0];
    }
    const uint16_t *batch = guest_memory(rt, g->hd_model_batch, 20);
    const uint32_t *object = guest_memory(rt, g->hd_model, 32);
    if (!batch || !object || object[0] != 0x8d4b4u) return false;
    if (vertices != 96) {
        if (g->guide_mesh != g->hd_model || g->guide_frame != g->presentation_count ||
            !g->guide_next || width != 2) return false;
        const bool match = batch[8] == g->guide_next &&
            ((batch[8] == 3 && vertices == 274 && r[1] == 285 && surface_digest(indices,570) == 0xdd93c722u) ||
             (batch[8] == 1 && vertices == 281 && r[1] == 30 && surface_digest(indices,60) == 0xd04e7744u));
        g->guide_next = match && batch[8] == 3 ? 1 : 0;
        return match;
    }
    g->guide_next = 0;
    if (batch[8] != 2 || width != 1 || r[1] != 96 || surface_digest(indices,96) != 0xeb99eaa5u ||
        g->client_texture || g->active_texture > GL_TEXTURE0 || g->texcoords_enabled[1] ||
        !g->texcoords_enabled[0] || g->normals_enabled ||
        g->vertices.type != GL_FIXED || g->vertices.components != 3 || g->vertices.stride != 12 ||
        g->texcoords[0].type != GL_FIXED || g->texcoords[0].components != 2 || g->texcoords[0].stride != 8)
        return false;
    const int32_t *v = guest_readable_memory(rt,g->vertices.address,281*12);
    const uint8_t *uv = guest_readable_memory(rt,g->texcoords[0].address,281*8);
    if (!v || !uv || surface_digest(uv,281*8) != 0x96a35b34u) return false;
    HdReplacementDraw draw;
    if (!hd_models_rigid(g->hd_models,"8d6d8bd11e5c0d862fc5f0aa8c21be1c8738d4e1b16156e2fffd9b54c890793c",&draw)
        || !draw.rgba || !draw.vertices || !draw.indices || draw.index_count != 5250 || draw.vertex_count != 1778)
        return false;
    const GLuint atlas = hd_model_atlas(g,&draw,(GLint)rt->hd_texture0);
    if (!atlas) return false;
    // Drive the rigid accessory from the current PSkin expression, never a
    // presentation clock. Weights are continuous across the atlas seams.
    if (draw.stride != 8*sizeof(float)) return false;
    const float jaw = fmaxf(-.14f,fminf(.22f,(-41592.f-v[204*3+1])*(.44f/65536.f)));
    const float left = fmaxf(-.09f,fminf(.09f,(v[96*3+1]-62844.f)*(.42f/65536.f)));
    const float right = fmaxf(-.09f,fminf(.09f,(v[120*3+1]-62845.f)*(.42f/65536.f)));
    float *visual = g->guide_vertices;
    memcpy(visual,draw.vertices,sizeof g->guide_vertices);
    for (unsigned i=0; i<draw.vertex_count; ++i) {
        float *point = visual+8*i;
        const float x=point[0], y=point[1];
        const float brow = fmaxf(0.f,1.f-fabsf(y-1.48f)*2.f);
        point[1] += brow*(x<0.f ? left : right) - jaw*fminf(1.f,fmaxf(0.f,(.1f-y)*2.2f));
    }
    GLint mode = GL_MODULATE;
    glGetTexEnviv(GL_TEXTURE_ENV,GL_TEXTURE_ENV_MODE,&mode);
    glTexEnvx(GL_TEXTURE_ENV,GL_TEXTURE_ENV_MODE,GL_REPLACE);
    glDisableClientState(GL_COLOR_ARRAY);
    // The GLES1 translator can fault on glIsEnabled. Both guest state changes are tracked.
    const GLboolean cull = g->hd_scene_server[1];
    if (cull) glDisable(GL_CULL_FACE);
    glBindTexture(GL_TEXTURE_2D,atlas);
    glVertexPointer(3,GL_FLOAT,(GLsizei)draw.stride,visual);
    glTexCoordPointer(2,GL_FLOAT,(GLsizei)draw.stride,visual+6);
    if (!rt->hd_alpha_test) glEnable(GL_ALPHA_TEST);
    glAlphaFuncx(GL_GEQUAL,32768);
    glMatrixMode(GL_MODELVIEW);
    glPushMatrix();
    glTranslatef(0.f,-.81f,.5f);
    // Enlarge by 50 percent around the midpoint of the mesh height.
    const float size = .70f*1.50f;
    glTranslatef(0.f,1.425f*(.70f-size),0.f);
    glScalef(size,size,size);
    COMPARE_DRAW(GL_TRIANGLES,0,(GLsizei)draw.index_count,GL_UNSIGNED_SHORT,draw.indices,0);
    glDrawElements(GL_TRIANGLES,(GLsizei)draw.index_count,GL_UNSIGNED_SHORT,draw.indices);
    glPopMatrix();
    glMatrixMode(g->matrix_mode ? g->matrix_mode : GL_MODELVIEW);
    glAlphaFuncx(g->hd_alpha_function ? g->hd_alpha_function : GL_ALWAYS,g->hd_alpha_reference);
    if (!rt->hd_alpha_test) glDisable(GL_ALPHA_TEST);
    glVertexPointer(3,GL_FIXED,12,v);
    glTexCoordPointer(2,GL_FIXED,8,uv);
    glEnableClientState(GL_COLOR_ARRAY);
    glTexEnvx(GL_TEXTURE_ENV,GL_TEXTURE_ENV_MODE,mode);
    if (cull) glEnable(GL_CULL_FACE);
    glBindTexture(GL_TEXTURE_2D,rt->hd_texture0);
    g->guide_mesh = g->hd_model;
    g->guide_frame = g->presentation_count;
    g->guide_next = 3;
    PROFILE_MODEL_COUNT(MODEL_HD_DRAWS,1);
    return true;
}


static bool hd_draw_replacement(Runtime *rt, const uint8_t *indices, unsigned index_width, uint32_t vertices) {
    Graphics *g = &rt->graphics;
    if (g->hd_model_capture_budget && g->hd_model && !g->hd_scene_model && g->hd_skin_draw_reports < 32) {
        const uint32_t *obj = guest_memory(rt, g->hd_model, 0x20);
        if (obj && obj[0] == 0x8d4b4u) {
            ++g->hd_skin_draw_reports;
            __android_log_print(ANDROID_LOG_INFO, TAG,
                "HD skin draw candidate owner=%08x batch=%08x vertices=%u mode=%x color=%d positions=%x/%u uv=%x/%u tex=%d/%d",
                g->hd_model, g->hd_model_batch, vertices, rt->guest.r[0], g->colors_enabled,
                g->vertices.type, g->vertices.stride, g->texcoords[0].type, g->texcoords[0].stride,
                g->texcoords_enabled[0], g->texcoords_enabled[1]);
        }
    }
    if (!rt->hd_enabled || !g->hd_model || !g->hd_model_batch || g->hd_hud_kind ||
        g->client_texture || g->colors_enabled || g->texcoords_enabled[1] || !g->texcoords_enabled[0] ||
        g->vertices.type != GL_FIXED || g->vertices.components != 3 || g->vertices.stride != 12 ||
        g->texcoords[0].type != GL_FIXED || g->texcoords[0].components != 2 || g->texcoords[0].stride != 8 ||
        !vertices || vertices > 8192 || (rt->guest.r[14] & ~1u) != 0x67974u ||
        rt->guest.r[0] != GL_TRIANGLES || !rt->guest.r[1] || rt->guest.r[1] > 65535) return false;
    const int32_t *posed = guest_readable_memory(rt, g->vertices.address, vertices * 12u);
    const void *uv = guest_readable_memory(rt, g->texcoords[0].address, vertices * 8u);
    if (!posed || !uv || !indices) return false;
    HdSourceDraw source = {0, vertices, rt->guest.r[1], index_width, 0, posed, uv, indices};
    if (g->hd_scene_model) {
        const uint8_t *batch = guest_readable_memory(rt, g->hd_model_batch, 14);
        if (!batch) return false;
        source.material = 0x10000u | batch[0] | ((uint32_t)batch[1] << 8);
    } else {
        const uint16_t *batch = guest_memory(rt, g->hd_model_batch, 20);
        const uint32_t *object = guest_memory(rt, g->hd_model, 0x20);
        if (!batch || !object) return false;
        source.material = batch[8];
        // These are the shared PMesh/PSkin tables used at the same translated draw call.
        if (object[0] != 0x8d4b4u && object[0] != 0x8d058u) return false;
        if (object[0] == 0x8d4b4u) {
            const uint32_t *data = guest_memory(rt, object[7], 0x48);
            if (!data || !data[17] || data[17] > 128) return false;
            const uint32_t array = data[10] ? data[10] : data[1];
            const uint32_t *bind = guest_memory(rt, array, 16);
            if (!bind || !array || data[11] > 8192 || bind[3] > GUEST_SIZE)
                return false;
            const uint64_t address = (uint64_t)array + 16 + bind[3] + data[11] * 12u;
            if (address > UINT32_MAX) return false;
            source.bones = data[17];
            source.bind_positions = guest_readable_memory(rt, (uint32_t)address, vertices * 12u);
            if (!source.bind_positions) return false;
        } else if (!hd_model_data(rt, g->hd_model)) return false;
    }
    const bool rigidBody = !source.bones && !g->hd_scene_model && !g->hd_trace_wheel;
    const bool mask_anchor = rigidBody && source.material == 2 && source.vertices == 52 &&
        source.indices == 96 && index_width == 1;
#ifdef IFUSE_HD_MODEL_DIAGNOSTICS
    const bool mask_tail = rigidBody && g->hd_mask_next_material && g->hd_mask_mesh == g->hd_model &&
        g->hd_mask_frame == g->presentation_count && source.material == g->hd_mask_next_material;
    const unsigned component = g->hd_scene_model ? HD_DIAG_WORLD : mask_anchor || mask_tail ? HD_DIAG_OBJECT :
        source.bones ? HD_DIAG_DRIVER : HD_DIAG_KART;
    if (!hd_diagnostic_allows(rt->hd_diagnostic_mask, component, hd_diagnostic_kart_slot(g))) return false;
#endif
    if (mask_anchor) g->hd_mask_next_material = 0;
    if (rigidBody && g->hd_mask_next_material && g->hd_mask_mesh == g->hd_model &&
        g->hd_mask_frame == g->presentation_count) {
        const bool matches = index_width == 1 && source.material == g->hd_mask_next_material &&
            (source.material == 3 ? source.indices == 60 && vertices == 88 : source.indices == 30 && vertices == 102);
        g->hd_mask_next_material = matches && source.material == 3 ? 1 : 0;
        if (matches) return true;
    }
    bool captured = false;
    if (g->hd_model_capture_budget && (!g->hd_scene_model || g->hd_capture_scene_models)) {
        if (rigidBody) g->hd_capture_body_batch = g->hd_model_batch;
        const uint32_t body = g->hd_trace_wheel ? g->hd_capture_body_batch : 0;
        const unsigned seen = HD_MODEL_CAPTURE_LIMIT - g->hd_model_capture_budget;
        const bool in_race = g->probe.rendering;
        bool known = false;
        for (unsigned i = 0; i < seen; ++i)
            known |= g->hd_model_capture_seen[i].batch == g->hd_model_batch &&
                     g->hd_model_capture_seen[i].body == body &&
                     g->hd_model_capture_seen[i].wheel == g->hd_trace_wheel &&
                     g->hd_model_capture_seen[i].in_race == in_race;
        if (!known) {
            captured = true;
            g->hd_model_capture_seen[seen].batch = g->hd_model_batch;
            g->hd_model_capture_seen[seen].body = body;
            g->hd_model_capture_seen[seen].wheel = g->hd_trace_wheel;
            g->hd_model_capture_seen[seen].in_race = in_race;
            --g->hd_model_capture_budget;
            const uint32_t identity = hd_models_capture(rt->activity->internalDataPath, &source);
            const unsigned record = g->presentation_count;
            GLfloat matrices[32];
            glGetFloatv(GL_MODELVIEW_MATRIX, matrices);
            glGetFloatv(GL_PROJECTION_MATRIX, matrices + 16);
            const unsigned view = g->hd_model_capture_epoch * 256 + seen;
            hd_capture_record(rt, "view", g->hd_model_batch, view, matrices, sizeof matrices);
            __android_log_print(ANDROID_LOG_INFO, TAG,
                "HD model source identity=%08x mesh=%08x batch=%08x cart=%08x slot=%u bones=%u vertices=%u indices=%u material=%u frame=%u race=%d body=%08x view=%u",
                identity, g->hd_model, g->hd_model_batch, g->hd_trace_cart, g->hd_trace_wheel,
                source.bones, vertices, source.indices, source.material, record, in_race, body, view);
        }
    }
    const unsigned podium = !g->probe.rendering && !g->hd_scene_model ? hd_podium_place(rt) : 0;
    const bool cartBody = !source.bones && !g->hd_scene_model && g->hd_trace_cart && !g->hd_trace_wheel;
    const bool same_chassis = g->hd_wheel_chassis_frame == g->presentation_count &&
        g->hd_wheel_chassis_cart == g->hd_trace_cart &&
        (g->hd_trace_wheel || g->hd_wheel_chassis_mesh == g->hd_model);
    const uint8_t *chassis = same_chassis ? g->hd_wheel_chassis : NULL;
    HdReplacementDraw replacement;
    const unsigned lod = g->hd_scene_model || podium ? 1 : hd_model_vehicle_lod(rt);
    bool aku = false;
    int status = HD_MODEL_MISSING;
    if (mask_anchor && g->probe.rendering && g->hd_race_carts[0]) {
        const uint32_t *driver = guest_memory(rt, g->hd_race_carts[0] + 0xd4u, sizeof *driver);
        // The original game has one rotating mask. Cortex uses the alternate HD art.
        if (driver && *driver != 1) {
            source.material = 0x40002u;
            status = hd_models_draw(g->hd_models, g->hd_model, &source, posed, &replacement);
            aku = status == HD_MODEL_REPLACED;
            source.material = 2u;
        }
    }
    if (podium && source.bones) {
        status = hd_models_draw_podium_pilot(g->hd_models, g->hd_model, &source, posed,
                                            g->normals_enabled, &replacement);
    } else if (!aku) {
        status = hd_models_draw_at_lod(g->hd_models, g->hd_model, &source, posed, chassis,
                                      g->hd_trace_wheel, lod, g->normals_enabled, &replacement);
    }
    if (status == HD_MODEL_SUPPRESSED) {
        if (captured)
            __android_log_print(ANDROID_LOG_INFO, TAG, "HD model supplemental draw suppressed batch=%08x frame=%u",
                                g->hd_model_batch, g->presentation_count);
        return true;
    }
    if (cartBody) hd_exhaust_register(rt, NULL);
    if (rigidBody) g->hd_wheel_chassis = NULL;
    if (status != HD_MODEL_REPLACED) {
        const unsigned reason = hd_models_last_failure(g->hd_models);
        hd_podium_draw_report(g, podium, &source, reason);
        if (source.bones == 17 && g->hd_vehicle_trace && g->hd_skin_variant_reports < 12) {
            ++g->hd_skin_variant_reports;
            __android_log_print(ANDROID_LOG_INFO, TAG,
                "HD 17-bone draw outside registry mesh=%08x vertices=%u indices=%u material=%u reason=%u frame=%u",
                g->hd_model, source.vertices, source.indices, source.material, reason, g->presentation_count);
        }
        if (source.bones && g->hd_model_capture_budget && g->hd_skin_fallbacks < 12) {
            __android_log_print(ANDROID_LOG_INFO, TAG, "HD skin fallback reason=%u mesh=%08x frame=%u",
                                reason, g->hd_model, g->presentation_count);
            ++g->hd_skin_fallbacks;
        }
        return false;
    }
    // A pilot without its atlas must keep the original geometry and UVs together.
    if (source.bones && !replacement.rgba) return false;
    const unsigned draw_state = hd_model_buffer_slot(g, &replacement);
    const unsigned draw_limit = sizeof g->hd_model_draw_state / sizeof *g->hd_model_draw_state;
    if (draw_state == draw_limit || g->hd_model_draw_state[draw_state].rejected) return false;
    const void *normals = g->normals_enabled ? guest_readable_memory(rt, g->normals.address, g->normals.bytes) : NULL;
    if (g->normals_enabled && !normals) return false;
    GLint texture = 0;
    if (replacement.rgba) {
        if (g->active_texture > GL_TEXTURE0) return false;
        glGetIntegerv(GL_TEXTURE_BINDING_2D, &texture);
        if (glGetError() || !texture) return false;
        const GLuint atlas = hd_model_atlas(g, &replacement, texture);
        if (!atlas) {
            hd_podium_draw_report(g, podium, &source, 4);
            return false;
        }
        glBindTexture(GL_TEXTURE_2D, atlas);
    }
    const float *visual = replacement.vertices;
    HdCartTrace trace;
    const bool traced = g->hd_vehicle_trace && hd_cart_trace_begin(rt, &trace);
    GLuint *buffers = hd_model_prepare_buffers(g, &replacement, source.bones != 0, draw_state);
    GLuint vertex_buffer = buffers[1];
#ifdef IFUSE_HD_SKIN_VBO
    if (g->probe.rendering && !podium && source.bones
#ifdef IFUSE_HD_MODEL_DIAGNOSTICS
        && g->hd_diagnostic_skin_vbo
#endif
    )
        vertex_buffer = hd_model_skin_buffer(g, draw_state, &replacement);
#endif
    if (vertex_buffer) glBindBuffer(GL_ARRAY_BUFFER, vertex_buffer);
    glVertexPointer(3, GL_FLOAT, (GLsizei)replacement.stride, vertex_buffer ? NULL : visual);
    glTexCoordPointer(2, GL_FLOAT, (GLsizei)replacement.stride,
                      vertex_buffer ? (const void *)(6 * sizeof(float)) : visual + 6);
    if (normals)
        glNormalPointer(GL_FLOAT, (GLsizei)replacement.stride,
                        vertex_buffer ? (const void *)(3 * sizeof(float)) : visual + 3);
    if (buffers[0]) glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, buffers[0]);
    if (replacement.alpha_cutout) {
        if (!rt->hd_alpha_test) glEnable(GL_ALPHA_TEST);
        glAlphaFuncx(GL_GEQUAL, 32768);
    }
    const int32_t front_inset = g->matrix_mode == GL_MODELVIEW ?
        hd_vehicle_front_axle_inset(chassis, g->hd_trace_wheel) : 0;
    if (front_inset) {
        // The right-hand transform already mirrors the local X axis.
        glPushMatrix();
        glTranslatex(front_inset, 0, 0);
    }
    COMPARE_DRAW(GL_TRIANGLES, 0, (GLsizei)replacement.index_count, GL_UNSIGNED_SHORT, replacement.indices, 0);
    glDrawElements(GL_TRIANGLES, (GLsizei)replacement.index_count, GL_UNSIGNED_SHORT,
                   buffers[0] ? NULL : replacement.indices);
    PROFILE_MODEL_COUNT(MODEL_HD_DRAWS, 1);
    if (front_inset) glPopMatrix();
    if (buffers[0]) glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
    if (vertex_buffer) glBindBuffer(GL_ARRAY_BUFFER, 0);
    if (replacement.alpha_cutout) {
        glAlphaFuncx(g->hd_alpha_function ? g->hd_alpha_function : GL_ALWAYS, g->hd_alpha_reference);
        if (!rt->hd_alpha_test) glDisable(GL_ALPHA_TEST);
    }
    const bool distant_wheels = replacement.distant_wheels && cartBody &&
        hd_draw_distant_wheels(rt, replacement.distant_wheels, hd_models_last_chassis(g->hd_models),
                               texture, normals != NULL);
    glVertexPointer(3, GL_FIXED, 12, posed);
    glTexCoordPointer(2, GL_FIXED, 8, uv);
    if (normals) glNormalPointer(g->normals.type, (GLsizei)g->normals.stride, normals);
    if (replacement.rgba) glBindTexture(GL_TEXTURE_2D, (GLuint)texture);
    const GLenum error = glGetError();
    if (error) {
        g->hd_model_draw_state[draw_state].rejected = true;
        __android_log_print(ANDROID_LOG_WARN, TAG, "HD model draw rejected, GL error=%04x", error);
        hd_podium_draw_report(g, podium, &source, 5);
        return false;
    }
    hd_podium_draw_report(g, podium, &source, 0);
    if (podium && front_inset && !g->hd_podium_cortex_reported) {
        g->hd_podium_cortex_reported = true;
        __android_log_print(ANDROID_LOG_INFO, TAG,
                            "HD podium Cortex place=%u front axle correction frame=%u lod=%u",
                            podium, g->presentation_count, replacement.lod);
    }
    if (traced) hd_cart_trace_end(g, &trace, &source, &replacement);
#ifdef IFUSE_RACE_PROFILE
    race_profile_vehicle(g, cartBody, source.bones != 0, &replacement, vertex_buffer != 0);
#endif
    if (mask_anchor) {
        g->hd_mask_mesh = g->hd_model;
        g->hd_mask_frame = g->presentation_count;
        g->hd_mask_next_material = 3;
        if (!g->hd_model_draw_state[draw_state].logged)
            __android_log_print(ANDROID_LOG_INFO, TAG, "HD pickup draw kind=%s triangles=%u frame=%u",
                                aku ? "aku-aku" : "uka-uka", replacement.index_count / 3, g->presentation_count);
    }
    if (rigidBody) {
        g->hd_wheel_chassis = hd_models_last_chassis(g->hd_models);
        g->hd_wheel_chassis_frame = g->presentation_count;
        g->hd_wheel_chassis_mesh = g->hd_model;
        g->hd_wheel_chassis_cart = g->hd_trace_cart;
    }
    if (cartBody && replacement.exhaust) hd_exhaust_register(rt, replacement.exhaust);
    if (!g->hd_model_draw_state[draw_state].logged) {
        g->hd_model_draw_state[draw_state].logged = true;
        __android_log_print(ANDROID_LOG_INFO, TAG, "HD model draw bones=%u material=%u source_indices=%u visual_indices=%u",
                            source.bones, source.material, source.indices, replacement.index_count);
        if (g->hd_trace_cart && replacement.lod > 1)
            __android_log_print(ANDROID_LOG_INFO, TAG, "HD vehicle LOD cart=%08x frame=%u level=%u bones=%u wheel=%u vertices=%u indices=%u",
                                g->hd_trace_cart, g->presentation_count, replacement.lod, source.bones,
                                g->hd_trace_wheel, replacement.vertex_count, replacement.index_count);
        if (distant_wheels)
            __android_log_print(ANDROID_LOG_INFO, TAG, "HD distant wheels restored cart=%08x slots=4 frame=%u",
                                g->hd_trace_cart, g->presentation_count);
    }
    return true;
}
