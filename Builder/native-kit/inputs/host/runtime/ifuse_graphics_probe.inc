/* Compiled only into the separate diagnostic package. */

static uint64_t probe_now(void) {
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (uint64_t)now.tv_sec * 1000000000u + (uint64_t)now.tv_nsec;
}

#ifdef IFUSE_HD_REPLAY_PROBE
void guest_replay_rng(uint32_t object) {
    Runtime *rt = trace_runtime;
    if (!rt) return;
    Graphics *g = &rt->graphics;
    const uint32_t *before = guest_readable_memory(rt, object, sizeof *before);
    if (!before) {
        ++g->probe.rng_invalid;
        return;
    }
    g->probe.rng_state = (g->probe.rng_state ^ *before) * UINT64_C(1099511628211);
    ++g->probe.rng_calls;
}
#endif

static bool probe_path(const Runtime *rt, char path[512], const char *name) {
    // Retain camera/pose observations for the renderer. No file-driven guest controls.
    (void)rt; (void)path; (void)name;
    return false;
}

static void probe_callback(Runtime *rt, uint64_t expirations) {
    Graphics *g = &rt->graphics;
    g->probe.expirations = expirations;
    uint64_t now = probe_now();
    if (now - g->probe.last_request_check < 100000000u) return;
    g->probe.last_request_check = now;
    char path[512];
#if GUEST_WIDE_VISIBILITY_RESET
    if (probe_path(rt, path, "nitro-visibility.request")) {
        FILE *visibility = fopen(path, "r");
        if (visibility) {
            unsigned baseline, cell, leaf;
            if (fscanf(visibility, "%u %u %u", &baseline, &cell, &leaf) == 3 && cell <= 32768u) {
                g->probe.visibility_baseline = baseline != 0;
                g->probe.visibility_cell = cell;
                g->probe.visibility_leaf = leaf;
                g->probe.visibility_reported = g->probe.visibility_draw_reported = false;
            }
            fclose(visibility);
            unlink(path);
        }
    }
#endif
    if (probe_path(rt, path, "nitro-motion.request") && unlink(path) == 0) {
        if (g->probe.motion) fclose(g->probe.motion);
        g->probe.motion = NULL;
        g->probe.frames = 0;
    }
    if (probe_path(rt, path, "nitro-camera.request")) {
        FILE *camera = fopen(path, "r");
        if (camera) {
            int32_t pose[10];
            unsigned read = 0;
            while (read < 10 && fscanf(camera, "%d", &pose[read]) == 1) ++read;
            if (read == 10) memcpy(g->probe.frozen_camera, pose, sizeof pose);
            fclose(camera);
            unlink(path);
        }
    }
    if (g->probe.draw || eglGetCurrentContext() != g->context ||
        !probe_path(rt, path, "nitro-draw.request")) return;
    FILE *request = fopen(path, "r");
    if (!request) return;
    GLint x, y;
    bool accepted = fscanf(request, "%d %d", &x, &y) == 2 &&
        x >= 0 && x < g->width && y >= 0 && y < g->drawable_height;
    fclose(request);
    unlink(path);
    if (!accepted || !probe_path(rt, path, "nitro-draw.txt")) return;
    g->probe.draw = fopen(path, "w");
    if (!g->probe.draw) return;
    g->probe.pixel_x = x;
    g->probe.pixel_y = y;
    glReadPixels(x, y, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, g->probe.pixel);
    fprintf(g->probe.draw, "pixel %d %d initial=%02x%02x%02x%02x\n", x, y,
            g->probe.pixel[0], g->probe.pixel[1], g->probe.pixel[2], g->probe.pixel[3]);
}

static void probe_guest_phase(Runtime *rt, uint32_t pc) {
    if (!rt) return;
    Graphics *g = &rt->graphics;
    if (pc == 0x182d4) ++g->probe.updates;
    if (pc == 0x49fd0) g->probe.rendering = false;
    if (pc != 0x180bc) return;
#ifdef IFUSE_SCENE_CADENCE
    rt->observed_frame_scene = FRAME_SCENE_RACE;
#endif
    g->probe.rendering = g->probe.game_frame = true;
    g->probe.frame_begin = probe_now();
    g->probe.have_view = g->probe.have_pose = false;
    g->probe.matrix_hash = 2166136261u;
    g->probe.matrix_count = 0;
}

#ifdef IFUSE_HD_CUP_WITNESS
static void probe_cortex_boost(Runtime *rt, uint32_t cart, uint32_t state) {
    static unsigned remaining;
    char path[512];
    int32_t *driver = guest_memory(rt, cart, 0x230);
    if (state != 1 || !driver || (uint32_t)driver[0] != 0x8b5b0u || driver[0xd4/4] != 1) return;
    if (!remaining && probe_path(rt, path, "nitro-cortex-boost.request") && unlink(path) == 0) {
        remaining = 100;
        __android_log_print(ANDROID_LOG_INFO, TAG, "isolated Cortex visual boost witness");
    }
    if (remaining) {
        --remaining;
        driver[0x22c/4] = 1;
    }
}

static void probe_rotating_mask(Runtime *rt, uint32_t cart, uint32_t state) {
    char path[512];
    int32_t *driver = guest_memory(rt, cart, 0x2b8);
    if (state != 1 || !driver || (uint32_t)driver[0] != 0x8b5b0u || (uint32_t)driver[0xd4/4] >= 8 ||
        !probe_path(rt, path, "nitro-mask.request") || unlink(path)) return;
    // The original mask activation sets these two fields. The next original
    // update and draw rotate the mask and expire the effect.
    driver[0x2b0/4] = 1;
    driver[0x2b4/4] = 10000;
    __android_log_print(ANDROID_LOG_INFO, TAG, "isolated rotating mask witness driver=%d", driver[0xd4/4]);
}

static void probe_podium_roster(Runtime *rt, int32_t *const drivers[6]) {
    char path[512];
    if (!probe_path(rt, path, "nitro-podium-roster.request")) return;
    FILE *file = fopen(path, "r");
    if (!file) return;
    unsigned types[3];
    const int count = fscanf(file, "%u %u %u", &types[0], &types[1], &types[2]);
    fclose(file);
    if (count != 3 || types[0] >= 8 || types[1] >= 8 || types[2] >= 8 ||
        types[0] == types[1] || types[0] == types[2] || types[1] == types[2] || unlink(path)) return;
    // The isolated race has ended. Menu::PodiumInit still obtains the
    // standings from Fuse and selects the original animation at each rank.
    for (unsigned i = 0; i < 6; ++i) {
        const unsigned rank = drivers[i][0x37c/4];
        if (rank < 3) drivers[i][0xd4/4] = (int32_t)types[rank];
    }
    __android_log_print(ANDROID_LOG_INFO, TAG, "isolated podium witness types=%u,%u,%u",
                        types[0], types[1], types[2]);
}

static void probe_cup_finish(Runtime *rt, uint32_t engine, const uint32_t *carts, uint32_t state) {
    char path[512];
    uint32_t *cup = guest_memory(rt, engine, 0x6d8);
    if (state != 1 || !cup || cup[0] != 0x8c044u) return;
    const bool one_race = probe_path(rt, path, "nitro-race-finish.request") && !access(path, F_OK);
    if (!one_race && (cup[0x6d4/4] || !probe_path(rt, path, "nitro-cup-finish.request") ||
                      access(path, F_OK))) return;
    const uint8_t *course = guest_readable_memory(rt, cup[0x6d0/4], 2);
    const int32_t *game = guest_readable_memory(rt, cup[0x428/4], 0x20);
    if (!course || course[0] != 4 || course[1] != 6 || cup[0x6d4/4] >= course[0] || !game ||
        game[0x0c/4] < 1 || game[0x0c/4] > 5 || game[0x18/4] < 0) return;
    int32_t *drivers[6];
    for (unsigned i = 0; i < 6; ++i) {
        drivers[i] = guest_memory(rt, carts[i], 0x380);
        if (!drivers[i] || (uint32_t)drivers[i][0] != 0x8b5b0u ||
            (uint32_t)drivers[i][0xd4/4] >= 8) return;
    }
    if (unlink(path)) return;
    // Choose standings for a visual witness. The original update still opens
    // the results, loads the podium, and selects and animates all three karts.
    unsigned rank = 1;
    drivers[0][0x37c/4] = 0;
    for (unsigned i = 1; i < 6; ++i)
        if (drivers[i][0xd4/4] <= 2) drivers[i][0x37c/4] = (int32_t)rank++;
    for (unsigned i = 1; i < 6; ++i)
        if (drivers[i][0xd4/4] > 2) drivers[i][0x37c/4] = (int32_t)rank++;
    if (!one_race) {
        cup[0x6d4/4] = course[0] - 1;
        probe_podium_roster(rt, drivers);
    }
    drivers[0][0x360/4] = game[0x0c/4] + 1;
    __android_log_print(ANDROID_LOG_INFO, TAG,
        "isolated cup visual witness roster=%d,%d,%d,%d,%d,%d",
        drivers[0][0xd4/4], drivers[1][0xd4/4], drivers[2][0xd4/4],
        drivers[3][0xd4/4], drivers[4][0xd4/4], drivers[5][0xd4/4]);
}

#endif

static void probe_race_pose(Runtime *rt) {
    Graphics *g = &rt->graphics;
    const uint32_t *r = rt->guest.r;
    // Game::Render calls this clear after UpdateCurrentState with Game in r5 and the Q16 fraction in r6.
    if (!g->probe.rendering || r[0] != GL_DEPTH_BUFFER_BIT || (r[14] & ~1u) != 0x6710au) return;
    const uint32_t *frame = guest_memory(rt, r[13], 2 * sizeof *frame);
    if (!frame || frame[1] != 0x18130u) return;
    const uint32_t *engine = guest_memory(rt, r[5] + 0x10u, sizeof *engine);
    if (!engine || !*engine) return;
#ifdef IFUSE_SCENE_CADENCE
    // setState installs the actual mode-specific update member at +0x394.
    const uint32_t *update = guest_memory(rt, *engine + 0x394u, sizeof *update);
    if (update) {
        switch (*update) {
        case 0x1f518: // GECup::updateLoadRace
            rt->observed_frame_scene = FRAME_SCENE_LOADING;
            break;
        case 0x1f29c: // GECup::updateRaceResults
        case 0x1e1e4: // GECup::updateCupResults
        case 0x20eb0: // GEStory::updateRaceResults
        case 0x24044: // GETimeTrial::updateRaceResults
            rt->observed_frame_scene = FRAME_SCENE_RESULTS;
            break;
        }
    }
#endif
    const uint32_t *camera = guest_memory(rt, *engine + 0x620u, sizeof *camera);
    const uint32_t *scene = guest_memory(rt, *engine + 0x42cu, sizeof *scene);
    const uint32_t *state = guest_memory(rt, *engine + 0x38cu, sizeof *state);
    const uint32_t *carts = guest_memory(rt, *engine + 0x430u, 6 * sizeof *carts);
    void *pose = camera && *camera ? guest_memory(rt, *camera + 0x2cu, sizeof g->probe.saved_camera) : NULL;
    if (!pose || !state || !carts) return;
#if defined(IFUSE_CANDLE_WITNESS) && defined(IFUSE_SCENE_CADENCE) && GUEST_WIDE_PROJECTION_POINT
    if (rt->frame_scene == FRAME_SCENE_RACE && carts[0]) {
        int32_t *timer = guest_memory(rt, carts[0] + 0x2acu, sizeof *timer);
        char request[512];
        if (timer && *timer <= 0 && probe_path(rt, request, "nitro-candle-test.request") && !unlink(request)) {
            // Cart::InitPowerupStatus writes 4000 in the original status path.
            *timer = 4000;
            g->wide_overlay_passes &= ~(WIDE_CANDLE_DEPTH | WIDE_CANDLE_COLOR);
            __android_log_print(ANDROID_LOG_INFO, TAG, "QA candle timer activated in player cart");
        }
    }
#endif
#ifdef IFUSE_HD_CUP_WITNESS
    probe_cortex_boost(rt, carts[0], *state);
    probe_rotating_mask(rt, carts[0], *state);
    probe_cup_finish(rt, *engine, carts, *state);
#endif
#ifdef IFUSE_ISOLATED_SENSOR_TEST
    /* One-shot diagnostic: meet the original story result conditions and
       let GEStory::updateRunning perform the real end-of-race transition. */
    {
        const uint32_t *vtable = guest_memory(rt, *engine, sizeof *vtable);
        char request_path[512];
        if (vtable && *vtable == 0x8c0d0u && probe_path(rt, request_path, "nitro-story-success.request")) {
            FILE *request = fopen(request_path, "r");
            if (request) {
                unsigned expected = 8;
                bool parsed = fscanf(request, "%u", &expected) == 1 && expected < 8;
                fclose(request);
                const uint32_t *desc_ptr = guest_memory(rt, *engine + 0x6d0u, sizeof *desc_ptr);
                const uint32_t *info_ptr = guest_memory(rt, *engine + 0x428u, sizeof *info_ptr);
                const uint32_t *mission = desc_ptr && *desc_ptr ? guest_readable_memory(rt, *desc_ptr + 8u, 4) : NULL;
                const int32_t *laps = info_ptr && *info_ptr ? guest_memory(rt, *info_ptr + 0x0cu, 4) : NULL;
                int32_t *player = carts[0] ? guest_memory(rt, carts[0], 0x384u) : NULL;
                int32_t *rival1 = carts[1] ? guest_memory(rt, carts[1], 0x384u) : NULL;
                int32_t *rival2 = carts[2] ? guest_memory(rt, carts[2], 0x384u) : NULL;
                bool need_rival1 = expected == 0 || expected == 1 || expected == 2 || expected == 6;
                static uint32_t last_story_check;
                if (g->probe.updates - last_story_check >= 100u) {
                    __android_log_print(ANDROID_LOG_INFO, TAG,
                        "isolated story request check expected=%u mission=%u state=%u laps=%d player=%08x rival1=%08x rival2=%08x",
                        expected, mission ? *mission : UINT32_MAX, *state, laps ? *laps : -1,
                        carts[0], carts[1], carts[2]);
                    last_story_check = g->probe.updates;
                }
                bool valid = parsed && *state == 2 && mission && *mission == expected && laps && *laps >= 0 && *laps < 20 &&
                    player && (uint32_t)player[0] == 0x8b5b0u &&
                    (!need_rival1 || (rival1 && (uint32_t)rival1[0] == 0x8b5b0u)) &&
                    (expected != 0 || (rival2 && (uint32_t)rival2[0] == 0x8b5b0u));
                if (valid) {
                    /* Offsets and comparisons come from GEStory::processResult. */
                    if (expected == 0) { rival1[0x37cu / 4u] = 0; rival2[0x37cu / 4u] = 1; }
                    if (expected == 1) { player[0x370u / 4u] = 1; rival1[0x370u / 4u] = 0; }
                    if (expected >= 2) player[0x37cu / 4u] = 0;
                    if (expected == 2) rival1[0x380u / 4u] = 3;
                    if (expected == 4) player[0x370u / 4u] = 10;
                    if (expected == 6) rival1[0x380u / 4u] = 1;
                    player[0x360u / 4u] = *laps + 1;
                    unlink(request_path);
                    __android_log_print(ANDROID_LOG_INFO, TAG,
                        "isolated story success conditions injected mission=%u engine=%08x tick=%u",
                        expected, *engine, g->probe.updates);
                }
            }
        }
    }
    static uint32_t last_telemetry_tick;
    if (g->probe.updates != last_telemetry_tick && carts[0]) {
        const int32_t *player = guest_memory(rt, carts[0], 0x200u);
        if (player && (uint32_t)player[0] == 0x8b5b0u && player[0xd8u / 4u] == 0) {
            char pending[512], current[512];
            if (probe_path(rt, pending, "nitro-pilot.pending") && probe_path(rt, current, "nitro-pilot.tsv")) {
                FILE *out = fopen(pending, "w");
                if (out) {
                    fprintf(out, "%u\t%llu\t%d\t%d\t%d\t%d\t%d\t%d\t%d\n", g->probe.updates,
                            (unsigned long long)probe_now(), player[0x1bcu / 4u], player[0x1c0u / 4u],
                            player[0x1c4u / 4u], player[0x1c8u / 4u], player[0x1ccu / 4u],
                            player[0x1d0u / 4u], player[0x1fcu / 4u]);
                    if (fclose(out) == 0) rename(pending, current);
                    last_telemetry_tick = g->probe.updates;
                }
            }
        }
    }
#endif
    const uint32_t *cells = scene && *scene ? guest_memory(rt, *scene + 0x194u, sizeof *cells) : NULL;
    const int32_t frozen_cell = g->probe.frozen_camera[9];
    if (!g->probe.frozen_camera_address && cells && frozen_cell > 0 && (uint32_t)frozen_cell <= *cells) {
        g->probe.frozen_camera_address = *camera + 0x2cu;
        memcpy(g->probe.saved_camera, pose, sizeof g->probe.saved_camera);
        memcpy(pose, g->probe.frozen_camera, sizeof g->probe.frozen_camera);
    }
    g->probe.fraction = r[6];
    g->probe.engine_state = *state;
    memcpy(g->probe.camera, pose, sizeof g->probe.camera);
#ifdef IFUSE_HD_MODERN
    memcpy(g->hd_race_carts, carts, sizeof g->hd_race_carts);
    g->hd_lod_frame = g->presentation_count;
#endif
#ifdef IFUSE_HD_REPLAY_PROBE
    g->probe.camera_cell = ((const uint32_t *)pose)[9];
#endif
    for (unsigned i = 0; i < 6; ++i) {
        int32_t *cart = g->probe.cart[i];
        const int32_t *values = carts[i] ? guest_memory(rt, carts[i] + 0x484u, 10 * sizeof *values) : NULL;
        if (values) memcpy(cart, values, 10 * sizeof *values);
        else memset(cart, 0, 10 * sizeof *cart);
    }
    g->probe.have_pose = true;
}

static void probe_restore_camera(Runtime *rt) {
    Graphics *g = &rt->graphics;
    if (!g->probe.frozen_camera_address) return;
    void *pose = guest_memory(rt, g->probe.frozen_camera_address, sizeof g->probe.saved_camera);
    if (pose) memcpy(pose, g->probe.saved_camera, sizeof g->probe.saved_camera);
    g->probe.frozen_camera_address = 0;
}

static void probe_seed_pixel(Graphics *g) {
    if (!g->probe.draw || !g->probe.have_pose) return;
    GLint box[4];
    GLfixed color[4];
    GLboolean mask[4];
    const GLboolean scissor = glIsEnabled(GL_SCISSOR_TEST);
    glGetIntegerv(GL_SCISSOR_BOX, box);
    glGetFixedv(GL_COLOR_CLEAR_VALUE, color);
    glGetBooleanv(GL_COLOR_WRITEMASK, mask);
    glEnable(GL_SCISSOR_TEST);
    glScissor(g->probe.pixel_x, g->probe.pixel_y, 1, 1);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glClearColorx(0, 0, 0, 0);
    glClear(GL_COLOR_BUFFER_BIT);
    glClearColorx(color[0], color[1], color[2], color[3]);
    glColorMask(mask[0], mask[1], mask[2], mask[3]);
    glScissor(box[0], box[1], box[2], box[3]);
    if (!scissor) glDisable(GL_SCISSOR_TEST);
    memset(g->probe.pixel, 0, sizeof g->probe.pixel);
    fputs("seed transparent\n", g->probe.draw);
}

static void probe_pixel_operation(Graphics *g, const char *operation, uint32_t caller, bool always) {
    if (!g->probe.draw) return;
    uint8_t pixel[4];
    glReadPixels(g->probe.pixel_x, g->probe.pixel_y, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel);
    if (always || memcmp(pixel, g->probe.pixel, sizeof pixel)) {
        fprintf(g->probe.draw, "%s pc=%08x rgba=%02x%02x%02x%02x\n", operation, caller,
                pixel[0], pixel[1], pixel[2], pixel[3]);
        memcpy(g->probe.pixel, pixel, sizeof pixel);
    }
}

static void probe_matrix(Graphics *g, const GLfixed matrix[16]) {
    if (!g->probe.rendering || g->matrix_mode != GL_MODELVIEW) return;
    if (!g->probe.have_view) {
        static const GLfixed identity[16] = {65536, 0, 0, 0, 0, 65536, 0, 0, 0, 0, 65536, 0, 0, 0, 0, 65536};
        if (memcmp(matrix, identity, sizeof identity)) {
            memcpy(g->probe.view, matrix, sizeof g->probe.view);
            g->probe.have_view = true;
        }
    }
    ++g->probe.matrix_count;
    for (unsigned i = 0; i < 16; ++i)
        g->probe.matrix_hash = (g->probe.matrix_hash ^ (uint32_t)matrix[i]) * 16777619u;
}

static void probe_present(Runtime *rt, uint64_t swap_ns) {
    Graphics *g = &rt->graphics;
    if (g->probe.draw) {
        fprintf(g->probe.draw, "present frame=%u\n", g->presentation_count + 1);
        fclose(g->probe.draw);
        g->probe.draw = NULL;
    }
    if (!g->probe.game_frame) return;
    g->probe.game_frame = g->probe.rendering = false;
    if (g->probe.frames >= 7200) return;
    if (!g->probe.motion) {
        char path[512];
        if (!probe_path(rt, path, "nitro-motion.tsv")) return;
        g->probe.motion = fopen(path, "w");
        if (!g->probe.motion) return;
        fputs("present\tbegin_ns\tend_ns\tswap_ns\texpirations\tupdates\tmatrix_count\tmatrix_hash\tview_valid", g->probe.motion);
        for (unsigned i = 0; i < 16; ++i) fprintf(g->probe.motion, "\tm%u", i);
        fputs("\tpose_valid\tfraction_q16\tengine_state", g->probe.motion);
        for (unsigned i = 0; i < 9; ++i) fprintf(g->probe.motion, "\tcam%u", i);
        for (unsigned i = 0; i < 6; ++i)
            for (unsigned j = 0; j < 10; ++j) fprintf(g->probe.motion, "\tcart%u_%u", i, j);
#ifdef IFUSE_HD_REPLAY_PROBE
        fputs("\tcamera_cell\trng_state\trng_calls\trng_invalid", g->probe.motion);
#endif
        fputc('\n', g->probe.motion);
    }
    FILE *out = g->probe.motion;
    fprintf(out, "%u\t%llu\t%llu\t%llu\t%llu\t%u\t%u\t%08x\t%d", g->presentation_count + 1,
            (unsigned long long)g->probe.frame_begin, (unsigned long long)probe_now(), (unsigned long long)swap_ns,
            (unsigned long long)g->probe.expirations, g->probe.updates, g->probe.matrix_count,
            g->probe.matrix_hash, g->probe.have_view);
    for (unsigned i = 0; i < 16; ++i) fprintf(out, "\t%d", g->probe.have_view ? g->probe.view[i] : 0);
    fprintf(out, "\t%d\t%u\t%u", g->probe.have_pose, g->probe.have_pose ? g->probe.fraction : 0,
            g->probe.have_pose ? g->probe.engine_state : 0);
    for (unsigned i = 0; i < 9; ++i) fprintf(out, "\t%d", g->probe.have_pose ? g->probe.camera[i] : 0);
    for (unsigned i = 0; i < 6; ++i)
        for (unsigned j = 0; j < 10; ++j) fprintf(out, "\t%d", g->probe.have_pose ? g->probe.cart[i][j] : 0);
#ifdef IFUSE_HD_REPLAY_PROBE
    fprintf(out, "\t%u\t%llu\t%u\t%u", g->probe.have_pose ? g->probe.camera_cell : 0,
            (unsigned long long)g->probe.rng_state, g->probe.rng_calls, g->probe.rng_invalid);
#endif
    fputc('\n', out);
    if (++g->probe.frames == 7200u) {
        fclose(out);
        g->probe.motion = NULL;
    } else if (!(g->probe.frames % 60u)) {
        fflush(out);
    }
}

static void probe_draw(Runtime *rt, const uint8_t *indices, unsigned stride) {
    Graphics *g = &rt->graphics;
    FILE *out = g->probe.draw;
    if (!out) return;
    uint8_t pixel[4];
    glReadPixels(g->probe.pixel_x, g->probe.pixel_y, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel);
    if (!memcmp(pixel, g->probe.pixel, sizeof pixel)) return;
    const uint32_t *r = rt->guest.r;
    unsigned count = indices ? r[1] : r[2];
    GLint viewport[4], scissor[4], texture, depth, cull, front, blend_src, blend_dst, alpha_func, active;
    GLfixed view[16], projection[16], alpha_ref, depth_range[2];
    GLboolean depth_write;
    glGetIntegerv(GL_VIEWPORT, viewport);
    glGetIntegerv(GL_SCISSOR_BOX, scissor);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &texture);
    glGetIntegerv(GL_ACTIVE_TEXTURE, &active);
    glGetIntegerv(GL_DEPTH_FUNC, &depth);
    glGetIntegerv(GL_CULL_FACE_MODE, &cull);
    glGetIntegerv(GL_FRONT_FACE, &front);
    glGetIntegerv(GL_BLEND_SRC, &blend_src);
    glGetIntegerv(GL_BLEND_DST, &blend_dst);
    glGetIntegerv(GL_ALPHA_TEST_FUNC, &alpha_func);
    glGetBooleanv(GL_DEPTH_WRITEMASK, &depth_write);
    glGetFixedv(GL_DEPTH_RANGE, depth_range);
    glGetFixedv(GL_ALPHA_TEST_REF, &alpha_ref);
    glGetFixedv(GL_MODELVIEW_MATRIX, view);
    glGetFixedv(GL_PROJECTION_MATRIX, projection);
    fprintf(out, "draw %u lr=%08x mode=%x count=%u type=%x indices=%08x vertices=%08x/%u/%u "
                 "texture=%x/%d %02x%02x%02x%02x=>%02x%02x%02x%02x\n",
            g->draw_count + 1, r[14], r[0], count, indices ? r[2] : 0, indices ? r[3] : 0,
            g->vertices.address, g->vertices.stride, g->vertices.bytes, active, texture,
            g->probe.pixel[0], g->probe.pixel[1], g->probe.pixel[2], g->probe.pixel[3],
            pixel[0], pixel[1], pixel[2], pixel[3]);
    memcpy(g->probe.pixel, pixel, sizeof pixel);
    fprintf(out, "depth=%d/%x/%d/%d,%d cull=%d/%x/%x blend=%d/%x/%x alpha=%d/%x/%d fog=%d scissor=%d\n",
            glIsEnabled(GL_DEPTH_TEST), depth, depth_write, depth_range[0], depth_range[1],
            glIsEnabled(GL_CULL_FACE), cull, front, glIsEnabled(GL_BLEND), blend_src, blend_dst,
            glIsEnabled(GL_ALPHA_TEST), alpha_func, alpha_ref, glIsEnabled(GL_FOG), glIsEnabled(GL_SCISSOR_TEST));
    fprintf(out, "viewport=%d,%d,%d,%d scissor=%d,%d,%d,%d\n", viewport[0], viewport[1], viewport[2], viewport[3],
            scissor[0], scissor[1], scissor[2], scissor[3]);
    const uint32_t *stack = guest_memory(rt, r[13], 12u * sizeof *stack);
    for (unsigned i = 0; stack && i < 12; ++i) fprintf(out, " %08x", stack[i]);
    if ((r[14] & ~1u) >= 0x67810u && (r[14] & ~1u) < 0x67980u) {
        const uint32_t *wrapper = guest_memory(rt, r[7] - 12u, 5 * sizeof *wrapper);
        if (wrapper) {
            fprintf(out, " caller=%08x", wrapper[4]);
            if (wrapper[4] == 0x41facu) {
                const uint8_t *material = guest_readable_memory(rt, wrapper[0], 8);
                const uint8_t *leaf = guest_readable_memory(rt, wrapper[1], 14);
                fprintf(out, " material=%08x:", wrapper[0]);
                for (unsigned i = 0; material && i < 8; ++i) fprintf(out, "%02x", material[i]);
                fprintf(out, " leaf=%08x:", wrapper[1]);
                for (unsigned i = 0; leaf && i < 14; ++i) fprintf(out, "%02x", leaf[i]);
            }
        }
    }
    fputs("\nview", out);
    for (unsigned i = 0; i < 16; ++i) fprintf(out, " %d", view[i]);
    fputs("\nprojection", out);
    for (unsigned i = 0; i < 16; ++i) fprintf(out, " %d", projection[i]);
    fputs("\ngeometry", out);
    for (unsigned i = 0; i < count; ++i) {
        unsigned index = indices ? indices[i * stride] : r[1] + i;
        if (stride == 2) index |= (unsigned)indices[i * stride + 1] << 8;
        const uint8_t *vertex = guest_readable_memory(rt, g->vertices.address + index * g->vertices.stride,
                                                       g->vertices.bytes);
        fprintf(out, " %u:", index);
        for (unsigned j = 0; vertex && j < g->vertices.bytes; ++j) fprintf(out, "%02x", vertex[j]);
    }
    fputc('\n', out);
}
