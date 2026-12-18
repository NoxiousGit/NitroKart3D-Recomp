#ifdef IFUSE_RACE_PROFILE

static _Thread_local struct {
    bool enabled;
    uint64_t begin_wall, begin_callback, begin_update, begin_render;
    uint64_t cpu[RACE_PROFILE_PHASES];
    uint32_t draws, triangles, vertex_bytes, index_bytes, client_skin_bytes;
    uint8_t body[6], pilot[6];
#ifdef IFUSE_HD_MODEL_DIAGNOSTICS
    uint32_t model[MODEL_PROFILE_COUNTERS];
#endif
} race_profile;

#ifdef IFUSE_HD_MODEL_DIAGNOSTICS
void race_profile_model_count(ModelProfileCounter counter, uint32_t amount) {
    if (race_profile.enabled) race_profile.model[counter] += amount;
}
#endif

static uint64_t race_profile_thread_clock(void) {
    struct timespec now;
    return clock_gettime(CLOCK_THREAD_CPUTIME_ID, &now) == 0
        ? (uint64_t)now.tv_sec * UINT64_C(1000000000) + (uint64_t)now.tv_nsec : 0;
}

uint64_t race_profile_cpu_start(void) {
    return race_profile.enabled ? race_profile_thread_clock() : 0;
}

void race_profile_cpu_end(RaceProfilePhase phase, uint64_t begin) {
    if (!begin) return;
    const uint64_t end = race_profile_thread_clock();
    if (end >= begin) race_profile.cpu[phase] += end - begin;
}

static void race_profile_begin(Graphics *g) {
    if (g->probe.engine_state != 1 || !g->probe.have_pose || g->presentation_count % 16u) return;
    memset(&race_profile, 0, sizeof race_profile);
    race_profile.enabled = true;
    race_profile.begin_wall = probe_now();
    race_profile.begin_callback = race_profile_cpu_start();
}

static void race_profile_guest_phase(uint32_t pc) {
    if (!race_profile.enabled) return;
    switch (pc) {
    case 0x182d4: race_profile.begin_update = race_profile_cpu_start(); break;
    case 0x4a88c:
        race_profile_cpu_end(RACE_PROFILE_UPDATE, race_profile.begin_update);
        race_profile.begin_update = 0;
        break;
    case 0x180bc: race_profile.begin_render = race_profile_cpu_start(); break;
    case 0x49fd0:
        race_profile_cpu_end(RACE_PROFILE_RENDER, race_profile.begin_render);
        race_profile.begin_render = 0;
        break;
    }
}

static void race_profile_finish(Graphics *g, unsigned previous_presentations) {
    if (!race_profile.enabled) return;
    race_profile_cpu_end(RACE_PROFILE_CALLBACK, race_profile.begin_callback);
    race_profile.enabled = false;
    if (g->presentation_count == previous_presentations || g->probe.engine_state != 1) return;
    const uint64_t end = probe_now();
    char phase_values[256];
    size_t pos = 0;
    for (unsigned phase = 0; phase < RACE_PROFILE_PHASES; ++phase) {
        const int length = snprintf(phase_values + pos, sizeof phase_values - pos, " %llu",
            (unsigned long long)(race_profile.cpu[phase] / 1000u));
        if (length < 0 || (size_t)length >= sizeof phase_values - pos) return;
        pos += (size_t)length;
    }
    __android_log_print(ANDROID_LOG_INFO, TAG,
        "race-profile frame=%u tick=%u begin_ns=%llu wall_us=%llu draws=%u triangles=%u vbo_bytes=%u ebo_bytes=%u"
        " skin_client_bytes=%u body=%u%u%u%u%u%u pilot=%u%u%u%u%u%u cpu_us=%s",
        g->presentation_count, g->probe.updates, (unsigned long long)race_profile.begin_wall,
        (unsigned long long)((end - race_profile.begin_wall) / 1000u), race_profile.draws, race_profile.triangles,
        race_profile.vertex_bytes, race_profile.index_bytes, race_profile.client_skin_bytes,
        race_profile.body[0], race_profile.body[1], race_profile.body[2],
        race_profile.body[3], race_profile.body[4], race_profile.body[5],
        race_profile.pilot[0], race_profile.pilot[1], race_profile.pilot[2],
        race_profile.pilot[3], race_profile.pilot[4], race_profile.pilot[5], phase_values);
#ifdef IFUSE_HD_MODEL_DIAGNOSTICS
    const uint32_t *m = race_profile.model;
    __android_log_print(ANDROID_LOG_INFO, TAG,
        "model-profile frame=%u pose_conversions=%u pose_bytes=%u skin_runs=%u skin_vertices=%u skin_hits=%u"
        " pose_growths=%u hd_draws=%u gl_binds=%u gl_state=%u"
#ifdef IFUSE_HD_SKIN_VBO
        " skin_vbo_resident=%u"
#endif
        ,
        g->presentation_count, m[MODEL_POSE_CONVERSIONS], m[MODEL_POSE_BYTES], m[MODEL_SKIN_RUNS],
        m[MODEL_SKIN_VERTICES], m[MODEL_SKIN_HITS], m[MODEL_POSE_GROWTHS], m[MODEL_HD_DRAWS],
        m[MODEL_GL_BINDS], m[MODEL_GL_STATE_CHANGES]
#ifdef IFUSE_HD_SKIN_VBO
        , g->hd_skin_vbo_bytes
#endif
    );
#endif
}

static void race_profile_count_draw(GLenum mode, GLsizei count) {
    if (!race_profile.enabled || count <= 0) return;
    ++race_profile.draws;
    if (mode == GL_TRIANGLES) race_profile.triangles += (uint32_t)count / 3u;
    else if ((mode == GL_TRIANGLE_STRIP || mode == GL_TRIANGLE_FAN) && count > 2)
        race_profile.triangles += (uint32_t)count - 2u;
}

static void race_profile_draw_arrays(GLenum mode, GLint first, GLsizei count) {
    race_profile_count_draw(mode, count);
    RACE_PROFILE_SCOPE(RACE_PROFILE_DRAW);
    glDrawArrays(mode, first, count);
}

static void race_profile_draw_elements(GLenum mode, GLsizei count, GLenum type, const void *indices) {
    race_profile_count_draw(mode, count);
    RACE_PROFILE_SCOPE(RACE_PROFILE_DRAW);
    glDrawElements(mode, count, type, indices);
}

static void race_profile_buffer_data(GLenum target, GLsizeiptr size, const void *data, GLenum usage) {
    if (race_profile.enabled && data && size > 0) {
        if (target == GL_ARRAY_BUFFER) race_profile.vertex_bytes += (uint32_t)size;
        else if (target == GL_ELEMENT_ARRAY_BUFFER) race_profile.index_bytes += (uint32_t)size;
    }
    RACE_PROFILE_SCOPE(RACE_PROFILE_BUFFER_UPLOAD);
    glBufferData(target, size, data, usage);
}

static void race_profile_vehicle(const Graphics *g, bool body, bool skin, const HdReplacementDraw *draw,
                                 bool vertex_buffer) {
    if (!race_profile.enabled) return;
    if (skin && !vertex_buffer) race_profile.client_skin_bytes += draw->vertex_count * draw->stride;
    if (!body && !skin) return;
    for (unsigned kart = 0; kart < 6; ++kart) {
        if (g->hd_trace_cart && g->hd_trace_cart == g->hd_race_carts[kart]) {
            uint8_t *levels = body ? race_profile.body : race_profile.pilot;
            levels[kart] = draw->lod;
            return;
        }
    }
}

#define glDrawArrays race_profile_draw_arrays
#define glDrawElements race_profile_draw_elements
#define glBufferData race_profile_buffer_data

#ifdef IFUSE_HD_MODEL_DIAGNOSTICS
// These wrappers count calls submitted by the frame bridge, including historical draws.
static void race_profile_bind_texture(GLenum target, GLuint name) {
    PROFILE_MODEL_COUNT(MODEL_GL_BINDS, 1);
    glBindTexture(target, name);
}

static void race_profile_bind_buffer(GLenum target, GLuint name) {
    PROFILE_MODEL_COUNT(MODEL_GL_BINDS, 1);
    glBindBuffer(target, name);
}

static void race_profile_enable(GLenum cap) {
    PROFILE_MODEL_COUNT(MODEL_GL_STATE_CHANGES, 1);
    glEnable(cap);
}

static void race_profile_disable(GLenum cap) {
    PROFILE_MODEL_COUNT(MODEL_GL_STATE_CHANGES, 1);
    glDisable(cap);
}

#define glBindTexture race_profile_bind_texture
#define glBindBuffer race_profile_bind_buffer
#define glEnable race_profile_enable
#define glDisable race_profile_disable
#endif

#endif
