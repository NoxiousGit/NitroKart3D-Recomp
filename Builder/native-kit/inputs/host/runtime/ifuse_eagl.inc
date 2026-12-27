/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * The UIAccelerometer singleton, weak delegate and event object follow
 * touchHLE's uikit/ui_accelerometer.rs. Android supplies the events.
 */

static bool invoke_guest_event(Runtime *rt, uint32_t entry, const uint32_t args[4]) {
    uint32_t regs[16], vfp[16];
    memcpy(regs, rt->guest.r, sizeof regs);
    memcpy(vfp, rt->guest.vfp_saved, sizeof vfp);
    uint32_t cpsr = rt->guest.cpsr;
    memcpy(rt->guest.r, args, 4 * sizeof(uint32_t));
    rt->guest.r[13] = GUEST_BASE + 0x2000u;
    rt->guest.r[14] = GUEST_HOST_RETURN;
    enter(&rt->guest, entry);
    bool returned = run_guest(rt);
    memcpy(rt->guest.r, regs, sizeof regs);
    memcpy(rt->guest.vfp_saved, vfp, sizeof vfp);
    rt->guest.cpsr = cpsr;
    return returned;
}

static bool enable_accelerometer(Runtime *rt, bool enable) {
    Accelerometer *sensor = &rt->accelerometer;
    if (enable == sensor->enabled) return true;
    if (!sensor->queue) return false;
    int result = enable
        ? ASensorEventQueue_registerSensor(sensor->queue, sensor->sensor, sensor->interval_us, 0)
        : ASensorEventQueue_disableSensor(sensor->queue, sensor->sensor);
    if (result != 0) {
        __android_log_print(ANDROID_LOG_ERROR, TAG, "UIAccelerometer subscription failed result=%d", result);
        return false;
    }
    sensor->enabled = enable;
    sensor->due = 0;
    return true;
}

static int accelerometer_event(int fd, int events, void *data) {
    (void)fd;
    Runtime *rt = data;
    Accelerometer *sensor = &rt->accelerometer;
    if (!(events & ALOOPER_EVENT_INPUT)) return 1;
    ASensorEvent samples[16];
    ssize_t count;
    while ((count = ASensorEventQueue_getEvents(sensor->queue, samples, 16)) > 0) {
        for (ssize_t i = 0; i < count; ++i) {
            const ASensorEvent *sample = &samples[i];
            if (!sensor->enabled || !sensor->delegate || sample->type != ASENSOR_TYPE_ACCELEROMETER ||
                sample->timestamp <= sensor->timestamp) continue;
            sensor->timestamp = sample->timestamp;
#if GUEST_WIDE_PROJECTION_POINT
            if (sample->timestamp - sensor->rotation_checked >= INT64_C(250000000)) {
                refresh_display_rotation(rt->activity);
                sensor->rotation_checked = sample->timestamp;
            }
#endif
            if (sample->timestamp + 1000000 < sensor->due) continue;
            const int64_t period_ns = (int64_t)sensor->interval_us * 1000;
            if (!sensor->due || sample->timestamp - sensor->due >= period_ns) sensor->due = sample->timestamp;
            sensor->due += period_ns;
            // Android's Surface.ROTATION_270 reverses the two axes in the screen plane.
            double horizontal_sign = rt->graphics.display_rotation == 3 ? 1.0 : -1.0;
            float x = sample->acceleration.x, y = sample->acceleration.y, z = sample->acceleration.z;
#ifdef IFUSE_ISOLATED_SENSOR_TEST
            bool synthetic = false;
            char path[1024];
#ifdef IFUSE_GRAPHICS_PROBE
            int timeline_length = snprintf(path, sizeof path, "%s/nitro-sensor-ticks.txt", rt->activity->internalDataPath);
            FILE *timeline = timeline_length > 0 && (size_t)timeline_length < sizeof path ? fopen(path, "r") : NULL;
            if (timeline) {
                if (!sensor->test_timeline_active) {
                    sensor->test_timeline_active = true;
                    sensor->test_timeline_start = rt->graphics.probe.updates;
                }
                uint32_t elapsed = rt->graphics.probe.updates - sensor->test_timeline_start;
                unsigned tick;
                float tx, ty, tz;
                while (fscanf(timeline, "%u %f %f %f", &tick, &tx, &ty, &tz) == 4) {
                    if (tick > elapsed) break;
                    if (isfinite(tx) && isfinite(ty) && isfinite(tz)) {
                        x = tx; y = ty; z = tz;
                        synthetic = true;
                    }
                }
                fclose(timeline);
            } else {
                sensor->test_timeline_active = false;
            }
#endif
            int length = snprintf(path, sizeof path, "%s/nitro-sensor-test.txt", rt->activity->internalDataPath);
            if (!synthetic && length > 0 && (size_t)length < sizeof path) {
                FILE *input = fopen(path, "r");
                if (input) {
                    float test_x, test_y, test_z;
                    if (fscanf(input, "%f %f %f", &test_x, &test_y, &test_z) == 3 &&
                        isfinite(test_x) && isfinite(test_y) && isfinite(test_z)) {
                        x = test_x;
                        y = test_y;
                        z = test_z;
                        synthetic = true;
                    }
                    fclose(input);
                }
            }
#endif
            const double values[4] = {
                horizontal_sign * x / 9.80665,
                horizontal_sign * y / 9.80665,
                -z / 9.80665, (double)sample->timestamp / 1000000000.0,
            };
#ifdef IFUSE_ISOLATED_SENSOR_TEST
            static bool last_synthetic;
            static float last_x, last_y, last_z;
            if (synthetic != last_synthetic || (synthetic && (x != last_x || y != last_y || z != last_z))) {
                __android_log_print(ANDROID_LOG_INFO, TAG, "sensor test source=%s raw=%.5f,%.5f,%.5f guest=%.5f,%.5f,%.5f"
#ifdef IFUSE_GRAPHICS_PROBE
                                    " tick=%u timestamp_ns=%lld"
#endif
                                    , synthetic ? "synthetic" : "physical", x, y, z, values[0], values[1], values[2]
#ifdef IFUSE_GRAPHICS_PROBE
                                    , rt->graphics.probe.updates, (long long)sample->timestamp
#endif
                                    );
                last_synthetic = synthetic;
                last_x = x; last_y = y; last_z = z;
            }
#endif
            memcpy(guest_memory(rt, sensor->acceleration + 4u, sizeof values), values, sizeof values);
            const uint32_t arguments[4] = {sensor->delegate, GUEST_SEL_ACCELERATE, sensor->singleton,
                                           sensor->acceleration};
            if (!invoke_guest_event(rt, GUEST_ACCELERATE_ENTRY, arguments)) {
                enable_accelerometer(rt, false);
                __android_log_print(ANDROID_LOG_ERROR, TAG, "UIAcceleration original callback stopped");
                continue;
            }
            if (++sensor->delivered <= 2) {
                __android_log_print(ANDROID_LOG_INFO, TAG,
                                    "UIAcceleration original callback returned timestamp=%.6f xyz=%.5f,%.5f,%.5f",
                                    values[3], values[0], values[1], values[2]);
            }
        }
    }
    return 1;
}

static bool initialize_accelerometer(Runtime *rt) {
    Accelerometer *sensor = &rt->accelerometer;
    if (sensor->singleton) return true;
    sensor->manager = ASensorManager_getInstanceForPackage("org.nitrokart3d.recomp");
    ALooper *looper = ALooper_forThread();
    if (!sensor->manager || !looper) return false;
    sensor->sensor = ASensorManager_getDefaultSensor(sensor->manager, ASENSOR_TYPE_ACCELEROMETER);
    if (!sensor->sensor) return false;
    sensor->queue = ASensorManager_createEventQueue(sensor->manager, looper, ALOOPER_POLL_CALLBACK,
                                                   accelerometer_event, rt);
    if (!sensor->queue) return false;
    sensor->interval_us = 16667;
    sensor->acceleration = allocate(rt, find_class(GUEST_ACCELERATION_CLASS));
    if (sensor->acceleration) sensor->singleton = allocate(rt, find_class(GUEST_ACCELEROMETER_CLASS));
    return sensor->singleton != 0;
}

static bool set_acceleration_interval(Runtime *rt) {
    Accelerometer *sensor = &rt->accelerometer;
    double seconds;
    memcpy(&seconds, rt->guest.r + 2, sizeof seconds);
    if (!isfinite(seconds) || seconds < 0 || seconds > INT32_MAX / 1000000.0) return false;
    int32_t period = (int32_t)lround(seconds * 1000000.0);
    int minimum = ASensor_getMinDelay(sensor->sensor);
    if (period < 16667) period = 16667;
    if (period < minimum) period = minimum;
    if (sensor->enabled && ASensorEventQueue_setEventRate(sensor->queue, sensor->sensor, period) != 0) return false;
    sensor->interval_us = period;
    sensor->due = 0;
    __android_log_print(ANDROID_LOG_INFO, TAG, "UIAccelerometer interval=%d us", period);
    return true;
}

#if GUEST_HAS_TITLE_RENDER
static void update_presentation_viewport(Graphics *g) {
    DisplayRect content = display_content_rect(g->surface_width, g->surface_height, g->surface_insets,
                                               g->width, g->height, g->expand_view);
    g->presentation = display_viewport(content, g->width, g->drawable_height, g->height, g->width < g->height);
    g->hud_margin_left = display_hud_inset(g->presentation, g->surface_width, g->surface_insets, g->width, false);
    g->hud_margin_right = display_hud_inset(g->presentation, g->surface_width, g->surface_insets, g->width, true);
    g->hud_margin_pause = g->hud_margin_rank = g->hud_margin_left;
    if (g->drawable_height > g->height && g->hud_cutout_count >= 0) {
        const int bottom_margin = (g->width + 63) / 64;
        const DisplayControlBounds pause = {0, g->width - 46 - bottom_margin, 48, g->width};
        const DisplayControlBounds rank = {0, 0, 122, 62};
        g->hud_margin_pause = display_left_hud_margin(g->presentation, g->surface_height, g->width,
                                                    g->hud_hard_left, g->hud_cutouts, g->hud_cutout_count, pause);
        g->hud_margin_rank = display_left_hud_margin(g->presentation, g->surface_height, g->width,
                                                   g->hud_hard_left, g->hud_cutouts, g->hud_cutout_count, rank);
    }
}
#endif

static bool choose_eagl_surface(Runtime *rt) {
    Graphics *g = &rt->graphics;
    Object *view = find_object(rt, g->view);
    if (!rt->native_window || !view || !view->has_frame) return false;
    int width = (int)view->frame[2], height = (int)view->frame[3];
    if (width <= 0 || height <= 0) return false;
#if GUEST_HAS_TITLE_RENDER
    if (ANativeWindow_setBuffersGeometry(rt->native_window, 0, 0, g->visual) != 0) return false;
    g->width = width;
    g->height = height;
    EGLint *surface_width = &g->surface_width, *surface_height = &g->surface_height;
#else
    if (ANativeWindow_setBuffersGeometry(rt->native_window, width, height, g->visual) != 0) return false;
    EGLint *surface_width = &g->width, *surface_height = &g->height;
#endif
    g->surface = eglCreateWindowSurface(g->display, g->config, rt->native_window, NULL);
    if (g->surface == EGL_NO_SURFACE ||
        !eglQuerySurface(g->display, g->surface, EGL_WIDTH, surface_width) ||
        !eglQuerySurface(g->display, g->surface, EGL_HEIGHT, surface_height)) return false;
    if (!g->drawable_height) {
        g->drawable_height = g->height;
#if GUEST_HAS_TITLE_RENDER
        DisplayRect content = display_content_rect(g->surface_width, g->surface_height, g->surface_insets,
                                                   g->width, g->height, g->expand_view);
        g->drawable_height = display_drawable_height(content, g->width, g->height, 16384,
                                                      g->expand_view && g->width < g->height);
#endif
#if GUEST_WIDE_HUD_RIGHT
        g->scissor[2] = g->width;
        g->scissor[3] = g->height;
#endif
    }
#if GUEST_HAS_TITLE_RENDER
    update_presentation_viewport(g);
    g->geometry_dirty = true;
#endif
    return true;
}

static bool initialize_eagl(Runtime *rt, uint32_t context, unsigned api) {
    Graphics *g = &rt->graphics;
    if (api != 1 || g->guest_context || !g->configured || g->retain_backing || !g->opaque) return false;
    g->display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    if (g->display == EGL_NO_DISPLAY || !eglInitialize(g->display, NULL, NULL) || !eglBindAPI(EGL_OPENGL_ES_API))
        return false;
#ifdef IFUSE_VISIBILITY_TEST
    for (EGLint requested = 2; requested <= 4; requested += 2) {
        const EGLint probe[] = {EGL_SURFACE_TYPE, EGL_WINDOW_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES_BIT,
                                EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8,
                                EGL_SAMPLE_BUFFERS, 1, EGL_SAMPLES, requested, EGL_NONE};
        EGLConfig candidate;
        EGLint available = 0, actual = 0;
        EGLBoolean ok = eglChooseConfig(g->display, probe, &candidate, 1, &available);
        if (ok && available) eglGetConfigAttrib(g->display, candidate, EGL_SAMPLES, &actual);
        __android_log_print(ANDROID_LOG_INFO, TAG, "HD EGL probe requested_samples=%d found=%d actual_samples=%d result=%d",
                            requested, available, actual, ok);
    }
#endif
    const EGLint config[] = {EGL_SURFACE_TYPE, EGL_WINDOW_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES_BIT,
                             EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8, EGL_NONE};
    const EGLint attributes[] = {EGL_CONTEXT_CLIENT_VERSION, 1, EGL_NONE};
    EGLint count;
    if (!eglChooseConfig(g->display, config, &g->config, 1, &count) || count != 1 ||
        !eglGetConfigAttrib(g->display, g->config, EGL_NATIVE_VISUAL_ID, &g->visual) || !choose_eagl_surface(rt))
        return false;
    g->context = eglCreateContext(g->display, g->config, EGL_NO_CONTEXT, attributes);
    if (g->context == EGL_NO_CONTEXT) return false;
    g->guest_context = context;
    return true;
}

static bool extension_supported(const char *extensions, const char *name) {
    size_t length = strlen(name);
    if (!extensions) return false;
    for (const char *match = extensions; (match = strstr(match, name)); match += length) {
        if ((match == extensions || match[-1] == ' ') && (match[length] == ' ' || match[length] == '\0')) return true;
    }
    return false;
}

#ifdef IFUSE_HD_EXPERIMENT
typedef struct {
    GLfloat value;
    GLenum error;
    unsigned method;
} HdAnisotropy;

static bool hd_get_anisotropy(GLfloat *value, GLenum *error) {
    *value = 0.0f;
    glGetTexParameterfv(GL_TEXTURE_2D, GL_TEXTURE_MAX_ANISOTROPY_EXT, value);
    *error = glGetError();
    if (*error == GL_NO_ERROR && isfinite(*value) && *value >= 1.0f) return true;
    GLint integer = 0;
    glGetTexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_MAX_ANISOTROPY_EXT, &integer);
    *error = glGetError();
    if (*error != GL_NO_ERROR || integer < 1) return false;
    *value = (GLfloat)integer;
    return true;
}

static void hd_set_anisotropy(unsigned method, GLfloat value) {
    const GLint integer = (GLint)value;
    switch (method) {
        case 1: glTexParameterf(GL_TEXTURE_2D, GL_TEXTURE_MAX_ANISOTROPY_EXT, value); break;
        case 2: glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_ANISOTROPY_EXT, integer); break;
        case 3: glTexParameterfv(GL_TEXTURE_2D, GL_TEXTURE_MAX_ANISOTROPY_EXT, &value); break;
        case 4: glTexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_MAX_ANISOTROPY_EXT, &integer); break;
    }
}

static HdAnisotropy hd_verify_anisotropy(const char *extensions, unsigned requested) {
    HdAnisotropy state = {1.0f, GL_NO_ERROR, 0};
    if (requested <= 1 || !extension_supported(extensions, "GL_EXT_texture_filter_anisotropic")) return state;

    GLfloat maximum = 0, previous;
    glGetFloatv(GL_MAX_TEXTURE_MAX_ANISOTROPY_EXT, &maximum);
    state.error = glGetError();
    if (state.error != GL_NO_ERROR || !isfinite(maximum) || maximum < 2.0f ||
        !hd_get_anisotropy(&previous, &state.error)) return state;

    const GLfloat target = fminf((GLfloat)requested, floorf(maximum));
    for (unsigned method = 1; method <= 4; ++method) {
        hd_set_anisotropy(method, target);
        state.error = glGetError();
        if (state.error != GL_NO_ERROR) continue;

        GLfloat observed;
        if (hd_get_anisotropy(&observed, &state.error) && fabsf(observed - target) < 0.01f)
            return (HdAnisotropy){observed, GL_NO_ERROR, method};

        // Restore the previous texture state before trying a different entry.
        // Stop if this entry cannot restore the value we read before changing it.
        hd_set_anisotropy(method, previous);
        state.error = glGetError();
        if (state.error != GL_NO_ERROR || !hd_get_anisotropy(&observed, &state.error) ||
            fabsf(observed - previous) >= 0.01f) return state;
    }
    return state;
}
#endif

#ifdef IFUSE_VISIBILITY_TEST
static void hd_probe_offscreen_samples(const Graphics *g, const char *extensions) {
    typedef void (*StorageMultisample)(GLenum, GLsizei, GLenum, GLsizei, GLsizei);
    typedef void (*AttachMultisample)(GLenum, GLenum, GLenum, GLuint, GLint, GLsizei);
    typedef void (*Attach)(GLenum, GLenum, GLenum, GLuint, GLint);
    const bool ext = extension_supported(extensions, "GL_EXT_multisampled_render_to_texture");
    const bool img = extension_supported(extensions, "GL_IMG_multisampled_render_to_texture");
    if (!ext && !img) {
        __android_log_print(ANDROID_LOG_INFO, TAG, "HD offscreen MSAA no direct texture resolve extension");
        return;
    }
    const StorageMultisample storage = (StorageMultisample)eglGetProcAddress(
        ext ? "glRenderbufferStorageMultisampleEXT" : "glRenderbufferStorageMultisampleIMG");
    const AttachMultisample attach = (AttachMultisample)eglGetProcAddress(
        ext ? "glFramebufferTexture2DMultisampleEXT" : "glFramebufferTexture2DMultisampleIMG");
    const Attach attach_plain = (Attach)eglGetProcAddress("glFramebufferTexture2DOES");
    const PFNGLDELETEFRAMEBUFFERSOESPROC delete_fbo =
        (PFNGLDELETEFRAMEBUFFERSOESPROC)eglGetProcAddress("glDeleteFramebuffersOES");
    const PFNGLDELETERENDERBUFFERSOESPROC delete_rbo =
        (PFNGLDELETERENDERBUFFERSOESPROC)eglGetProcAddress("glDeleteRenderbuffersOES");
    if (!storage || !attach || !attach_plain || !delete_fbo || !delete_rbo) {
        __android_log_print(ANDROID_LOG_INFO, TAG, "HD offscreen MSAA resolve entry points unavailable");
        return;
    }
    GLint maximum = 0, previous_fbo = 0, previous_rbo = 0, previous_texture = 0;
    glGetIntegerv(ext ? 0x8d57 : 0x9135, &maximum);
    glGetIntegerv(GL_FRAMEBUFFER_BINDING_OES, &previous_fbo);
    glGetIntegerv(GL_RENDERBUFFER_BINDING_OES, &previous_rbo);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &previous_texture);
    if (glGetError() != GL_NO_ERROR) return;

    for (GLsizei samples = 2; samples <= 4 && samples <= maximum; samples *= 2) {
        GLuint fbo = 0, resolve_fbo = 0, depth = 0, color = 0;
        g->gen_fbo(1, &fbo);
        g->gen_fbo(1, &resolve_fbo);
        g->gen_rbo(1, &depth);
        glGenTextures(1, &color);
        glBindTexture(GL_TEXTURE_2D, color);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 8, 8, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
        g->bind_fbo(GL_FRAMEBUFFER_OES, fbo);
        attach(GL_FRAMEBUFFER_OES, GL_COLOR_ATTACHMENT0_OES, GL_TEXTURE_2D, color, 0, samples);
        g->bind_rbo(GL_RENDERBUFFER_OES, depth);
        storage(GL_RENDERBUFFER_OES, samples, GL_DEPTH_COMPONENT16_OES, 8, 8);
        g->attach_rbo(GL_FRAMEBUFFER_OES, GL_DEPTH_ATTACHMENT_OES, GL_RENDERBUFFER_OES, depth);
        const GLenum framebuffer_status = g->status_fbo(GL_FRAMEBUFFER_OES);
        GLint actual = 0;
        g->get_rbo(GL_RENDERBUFFER_OES, ext ? 0x8cab : 0x9133, &actual);
        const GLenum setup_error = glGetError();
        GLubyte pixel[4] = {0};
        GLenum resolve_error = setup_error;
        if (!setup_error && framebuffer_status == GL_FRAMEBUFFER_COMPLETE_OES) {
            GLfloat previous_clear[4];
            glGetFloatv(GL_COLOR_CLEAR_VALUE, previous_clear);
            const GLboolean scissor = glIsEnabled(GL_SCISSOR_TEST);
            if (scissor) glDisable(GL_SCISSOR_TEST);
            glClearColor(1.0f, 0.0f, 0.25f, 1.0f);
            glClear(GL_COLOR_BUFFER_BIT);
            // Binding a different framebuffer resolves EXT/IMG color to the texture.
            g->bind_fbo(GL_FRAMEBUFFER_OES, resolve_fbo);
            attach_plain(GL_FRAMEBUFFER_OES, GL_COLOR_ATTACHMENT0_OES, GL_TEXTURE_2D, color, 0);
            glReadPixels(2, 2, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel);
            resolve_error = glGetError();
            glClearColor(previous_clear[0], previous_clear[1], previous_clear[2], previous_clear[3]);
            if (scissor) glEnable(GL_SCISSOR_TEST);
        }
        __android_log_print(ANDROID_LOG_INFO, TAG,
            "HD offscreen MSAA %s requested=%d actual=%d max=%d status=%04x setup=%04x resolve=%04x pixel=%02x%02x%02x%02x",
            ext ? "EXT" : "IMG", samples, actual, maximum, framebuffer_status, setup_error, resolve_error,
            pixel[0], pixel[1], pixel[2], pixel[3]);
        g->bind_fbo(GL_FRAMEBUFFER_OES, (GLuint)previous_fbo);
        g->bind_rbo(GL_RENDERBUFFER_OES, (GLuint)previous_rbo);
        glBindTexture(GL_TEXTURE_2D, (GLuint)previous_texture);
        delete_fbo(1, &resolve_fbo);
        delete_fbo(1, &fbo);
        delete_rbo(1, &depth);
        glDeleteTextures(1, &color);
    }
}
#endif

static bool make_eagl_current(Runtime *rt, uint32_t context) {
    Graphics *g = &rt->graphics;
    if (!context) return g->display != EGL_NO_DISPLAY &&
        eglMakeCurrent(g->display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    if (context != g->guest_context) return false;
    if (g->status_fbo && eglGetCurrentContext() == g->context && eglGetCurrentSurface(EGL_DRAW) == g->surface &&
        eglGetCurrentSurface(EGL_READ) == g->surface) return true;
    if (!eglMakeCurrent(g->display, g->surface, g->surface, g->context)) return false;
    const char *extensions = (const char *)glGetString(GL_EXTENSIONS);
    g->presentation_npot = extension_supported(extensions, "GL_OES_texture_npot") ||
                           extension_supported(extensions, "GL_APPLE_texture_2D_limited_npot");
#ifdef IFUSE_VISIBILITY_TEST
    {
        bool anisotropic = extension_supported(extensions, "GL_EXT_texture_filter_anisotropic");
        bool multisample = extension_supported(extensions, "GL_EXT_multisampled_render_to_texture") ||
                           extension_supported(extensions, "GL_IMG_multisampled_render_to_texture") ||
                           extension_supported(extensions, "GL_APPLE_framebuffer_multisample");
        GLfloat max_anisotropy = 1.0f;
        GLint max_texture = 0;
        EGLint samples = 0, sample_buffers = 0;
        if (anisotropic) glGetFloatv(0x84ff, &max_anisotropy);
        glGetIntegerv(GL_MAX_TEXTURE_SIZE, &max_texture);
        eglGetConfigAttrib(g->display, g->config, EGL_SAMPLES, &samples);
        eglGetConfigAttrib(g->display, g->config, EGL_SAMPLE_BUFFERS, &sample_buffers);
        __android_log_print(ANDROID_LOG_INFO, TAG,
                            "HD capabilities anisotropic=%d max_anisotropy=%.1f multisample_extension=%d egl_samples=%d egl_sample_buffers=%d max_texture=%d",
                            anisotropic, max_anisotropy, multisample, samples, sample_buffers, max_texture);
        if (anisotropic) {
            GLint previous = 0, state_i = -1;
            GLfloat state_f = -1.0f;
            GLuint scratch = 0;
            uint8_t rgba[4 * 4 * 4];
            memset(rgba, 255, sizeof rgba);
            glGetIntegerv(GL_TEXTURE_BINDING_2D, &previous);
            glGenTextures(1, &scratch);
            glBindTexture(GL_TEXTURE_2D, scratch);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 4, 4, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
            GLenum setup_error = glGetError();
            glGetTexParameterfv(GL_TEXTURE_2D, 0x84fe, &state_f);
            GLenum get_f_error = glGetError();
            glGetTexParameteriv(GL_TEXTURE_2D, 0x84fe, &state_i);
            GLenum get_i_error = glGetError();
            glTexParameterf(GL_TEXTURE_2D, 0x84fe, 2.0f);
            GLenum set_f_error = glGetError();
            glTexParameteri(GL_TEXTURE_2D, 0x84fe, 2);
            GLenum set_i_error = glGetError();
            const GLfloat vector_f = 4;
            const GLint vector_i = 8;
            glTexParameterfv(GL_TEXTURE_2D, GL_TEXTURE_MAX_ANISOTROPY_EXT, &vector_f);
            const GLenum set_fv_error = glGetError();
            glTexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_MAX_ANISOTROPY_EXT, &vector_i);
            const GLenum set_iv_error = glGetError();
            PFNGLGENERATEMIPMAPOESPROC generate = (PFNGLGENERATEMIPMAPOESPROC)eglGetProcAddress("glGenerateMipmapOES");
            if (generate) generate(GL_TEXTURE_2D);
            GLenum mip_error = glGetError();
            __android_log_print(ANDROID_LOG_INFO, TAG,
                "HD scratch aniso setup=%04x getf=%04x value=%g geti=%04x value=%d setf=%04x seti=%04x mip_proc=%d mip=%04x",
                setup_error, get_f_error, state_f, get_i_error, state_i, set_f_error, set_i_error, generate != NULL, mip_error);
            __android_log_print(ANDROID_LOG_INFO, TAG, "HD scratch anisotropy vector setfv=%04x setiv=%04x",
                                set_fv_error, set_iv_error);
#ifdef IFUSE_HD_EXPERIMENT
            for (unsigned level = 4; level <= 16; level *= 2) {
                const HdAnisotropy probe = hd_verify_anisotropy(extensions, level);
                __android_log_print(ANDROID_LOG_INFO, TAG,
                    "HD scratch anisotropy requested=%u actual=%g method=%u error=%04x",
                    level, probe.value, probe.method, probe.error);
            }
#endif
            glBindTexture(GL_TEXTURE_2D, (GLuint)previous);
            glDeleteTextures(1, &scratch);
        }
    }
#endif
    if (!extension_supported(extensions, "GL_OES_framebuffer_object") ||
        !extension_supported(extensions, "GL_OES_rgb8_rgba8")) return false;
    g->gen_fbo = (PFNGLGENFRAMEBUFFERSOESPROC)eglGetProcAddress("glGenFramebuffersOES");
    g->gen_rbo = (PFNGLGENRENDERBUFFERSOESPROC)eglGetProcAddress("glGenRenderbuffersOES");
    g->bind_fbo = (PFNGLBINDFRAMEBUFFEROESPROC)eglGetProcAddress("glBindFramebufferOES");
    g->bind_rbo = (PFNGLBINDRENDERBUFFEROESPROC)eglGetProcAddress("glBindRenderbufferOES");
    g->get_rbo = (PFNGLGETRENDERBUFFERPARAMETERIVOESPROC)eglGetProcAddress("glGetRenderbufferParameterivOES");
    g->storage_rbo = (PFNGLRENDERBUFFERSTORAGEOESPROC)eglGetProcAddress("glRenderbufferStorageOES");
    g->attach_rbo = (PFNGLFRAMEBUFFERRENDERBUFFEROESPROC)eglGetProcAddress("glFramebufferRenderbufferOES");
    g->status_fbo = (PFNGLCHECKFRAMEBUFFERSTATUSOESPROC)eglGetProcAddress("glCheckFramebufferStatusOES");
    if (!g->gen_fbo || !g->gen_rbo || !g->bind_fbo || !g->bind_rbo || !g->get_rbo ||
        !g->storage_rbo || !g->attach_rbo || !g->status_fbo) return false;
#ifdef IFUSE_VISIBILITY_TEST
    if (rt->hd_enabled) hd_probe_offscreen_samples(g, extensions);
#endif
#if GUEST_HAS_TITLE_RENDER
    GLint max_texture = 0;
    glGetIntegerv(GL_MAX_RENDERBUFFER_SIZE_OES, &g->drawable_limit);
    glGetIntegerv(GL_MAX_TEXTURE_SIZE, &max_texture);
    if (max_texture < g->drawable_limit) g->drawable_limit = max_texture;
    if (g->drawable_limit > 16384) g->drawable_limit = 16384;
    g->drawable_limit /= drawable_scale(g);
    if (!g->drawable_fbo) {
        DisplayRect content = display_content_rect(g->surface_width, g->surface_height, g->surface_insets,
                                                   g->width, g->height, g->expand_view);
        g->drawable_height = display_drawable_height(content, g->width, g->height, g->drawable_limit,
                                                      g->expand_view && g->width < g->height);
        update_presentation_viewport(g);
    }
#endif
    __android_log_print(ANDROID_LOG_INFO, TAG, "EAGL current version=%s renderer=%s surface=%dx%d",
                        glGetString(GL_VERSION), glGetString(GL_RENDERER), g->width, g->height);
    return true;
}

#ifdef IFUSE_HD_EXPERIMENT
#include "ifuse_hd_msaa.inc"
#endif

static bool drawable_storage(Runtime *rt) {
    const uint32_t *r = rt->guest.r;
    Graphics *g = &rt->graphics;
    if (r[0] != g->guest_context || r[3] != g->layer || r[2] != GL_RENDERBUFFER_OES ||
        !g->storage_rbo || eglGetCurrentContext() != g->context) return false;
    const int scale = drawable_scale(g);
    g->storage_rbo(r[2], GL_RGBA8_OES, g->width * scale, g->drawable_height * scale);
    GLenum error = glGetError();
#if GUEST_HAS_TITLE_RENDER
    if (error == GL_NO_ERROR) g->color_rbo = g->bound_rbo;
#endif
    __android_log_print(error ? ANDROID_LOG_ERROR : ANDROID_LOG_INFO, TAG,
                        "EAGL drawable storage RGBA8 %dx%d logical_height=%d glError=%04x",
                        g->width * scale, g->drawable_height * scale, g->height, error);
    return error == GL_NO_ERROR;
}

#if GUEST_HAS_FRAME_LIFECYCLE
#if GUEST_HAS_TITLE_RENDER
static PresentationViewport presentation_viewport(const Graphics *g) {
    return g->presentation;
}

#ifdef IFUSE_HD_EXPERIMENT
// The game owns the depth renderbuffer. Keep its name and verify the format
// after allocation, once both drawable attachments are bound.
static GLenum hd_try_depth24(Graphics *g, GLsizei height) {
    if (!g->hd_depth24_requested || g->depth_format != GL_DEPTH_COMPONENT16_OES || !g->depth_rbo)
        return GL_FRAMEBUFFER_COMPLETE_OES;
    const char *extensions = (const char *)glGetString(GL_EXTENSIONS);
    const bool supported = extension_supported(extensions, "GL_OES_depth24");
    GLenum error = GL_NO_ERROR, status = GL_FRAMEBUFFER_COMPLETE_OES;
    GLint bits = 0;
    if (supported) {
        const int scale = drawable_scale(g);
        const GLsizei width = g->width * scale;
        height *= scale;
        g->bind_rbo(GL_RENDERBUFFER_OES, g->depth_rbo);
        g->storage_rbo(GL_RENDERBUFFER_OES, GL_DEPTH_COMPONENT24_OES, width, height);
        g->get_rbo(GL_RENDERBUFFER_OES, GL_RENDERBUFFER_DEPTH_SIZE_OES, &bits);
        status = g->status_fbo(GL_FRAMEBUFFER_OES);
        error = glGetError();
        if (!error && bits == 24 && status == GL_FRAMEBUFFER_COMPLETE_OES) {
            g->depth_format = GL_DEPTH_COMPONENT24_OES;
        } else {
            g->storage_rbo(GL_RENDERBUFFER_OES, GL_DEPTH_COMPONENT16_OES, width, height);
            status = g->status_fbo(GL_FRAMEBUFFER_OES);
            if (glGetError() != GL_NO_ERROR) status = GL_FRAMEBUFFER_UNSUPPORTED_OES;
        }
        g->bind_rbo(GL_RENDERBUFFER_OES, g->bound_rbo);
    }
    __android_log_print(status == GL_FRAMEBUFFER_COMPLETE_OES ? ANDROID_LOG_INFO : ANDROID_LOG_ERROR, TAG,
        "HD drawable depth requested=24 advertised=%d reported=%d active=%d status=%04x error=%04x",
        supported, bits, g->depth_format == GL_DEPTH_COMPONENT24_OES ? 24 : 16, status, error);
    return status;
}
#endif

#ifdef IFUSE_HD_MODERN
static void hd_attach_drawable_texture(Graphics *g, GLsizei height) {
    if (!g->raster_scale || g->raster_scale == 1 || g->hd_copy_present ||
        !g->presentation_npot || g->hd_msaa_resolve) return;
    const PFNGLFRAMEBUFFERTEXTURE2DOESPROC attach =
        (PFNGLFRAMEBUFFERTEXTURE2DOESPROC)eglGetProcAddress("glFramebufferTexture2DOES");
    if (!attach) return;
    GLint previous = 0;
    GLuint color = 0;
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &previous);
    glGenTextures(1, &color);
    if (color) {
        glBindTexture(GL_TEXTURE_2D, color);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, g->width * g->raster_scale,
                     height * g->raster_scale, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
        attach(GL_FRAMEBUFFER_OES, GL_COLOR_ATTACHMENT0_OES, GL_TEXTURE_2D, color, 0);
        glBindTexture(GL_TEXTURE_2D, (GLuint)previous);
    }
    if (!color || g->status_fbo(GL_FRAMEBUFFER_OES) != GL_FRAMEBUFFER_COMPLETE_OES || glGetError()) {
        g->attach_rbo(GL_FRAMEBUFFER_OES, GL_COLOR_ATTACHMENT0_OES, GL_RENDERBUFFER_OES, g->color_rbo);
        if (color) glDeleteTextures(1, &color);
        glGetError();
        color = 0;
    }
    if (g->hd_drawable_texture) glDeleteTextures(1, &g->hd_drawable_texture);
    g->hd_drawable_texture = color;
    __android_log_print(ANDROID_LOG_INFO, TAG, "HD presentation route=%s raster=%dx%d",
                        color ? "drawable-texture" : "copy", g->width * g->raster_scale, height * g->raster_scale);
}
#endif

static bool storage_for_drawable(Graphics *g, GLsizei height) {
    const int scale = drawable_scale(g);
#ifdef IFUSE_HD_EXPERIMENT
    if (g->hd_msaa_resolve) hd_release_msaa(g);
#endif
#ifdef IFUSE_HD_MODERN
    if (g->hd_drawable_texture) {
        g->attach_rbo(GL_FRAMEBUFFER_OES, GL_COLOR_ATTACHMENT0_OES, GL_RENDERBUFFER_OES, g->color_rbo);
        glDeleteTextures(1, &g->hd_drawable_texture);
        g->hd_drawable_texture = 0;
    }
#endif
    g->bind_rbo(GL_RENDERBUFFER_OES, g->color_rbo);
    g->storage_rbo(GL_RENDERBUFFER_OES, GL_RGBA8_OES, g->width * scale, height * scale);
    g->bind_rbo(GL_RENDERBUFFER_OES, g->depth_rbo);
    g->storage_rbo(GL_RENDERBUFFER_OES, g->depth_format, g->width * scale, height * scale);
    GLenum status = g->status_fbo(GL_FRAMEBUFFER_OES);
    GLenum error = glGetError();
#ifdef IFUSE_HD_EXPERIMENT
    if ((error || status != GL_FRAMEBUFFER_COMPLETE_OES) && g->hd_depth24_requested &&
        g->depth_format == GL_DEPTH_COMPONENT24_OES) {
        g->storage_rbo(GL_RENDERBUFFER_OES, GL_DEPTH_COMPONENT16_OES, g->width * scale, height * scale);
        status = g->status_fbo(GL_FRAMEBUFFER_OES);
        error = glGetError();
        if (!error && status == GL_FRAMEBUFFER_COMPLETE_OES) {
            g->depth_format = GL_DEPTH_COMPONENT16_OES;
            __android_log_print(ANDROID_LOG_WARN, TAG, "HD drawable resize fell back to D16");
        }
    }
#endif
    if (error || status != GL_FRAMEBUFFER_COMPLETE_OES) return false;
#ifdef IFUSE_HD_EXPERIMENT
    hd_configure_msaa(g, height);
#endif
#ifdef IFUSE_HD_MODERN
    hd_attach_drawable_texture(g, height);
#endif
    return true;
}

// Called between guest frames on the EGL owner's looper. Window resizes and
// explicit aspect changes must update both the game projection and the blit.
static bool set_eagl_display_mode(Runtime *rt, bool expand) {
    Graphics *g = &rt->graphics;
    if (g->context == EGL_NO_CONTEXT || g->surface == EGL_NO_SURFACE ||
        eglGetCurrentContext() != g->context || eglGetCurrentSurface(EGL_DRAW) != g->surface) return false;
    EGLint width, height;
    if (!eglQuerySurface(g->display, g->surface, EGL_WIDTH, &width) ||
        !eglQuerySurface(g->display, g->surface, EGL_HEIGHT, &height) || width <= 0 || height <= 0) return false;
    bool changed = expand != g->expand_view || width != g->surface_width || height != g->surface_height;
    DisplayRect content = display_content_rect(width, height, g->surface_insets,
                                               g->width, g->height, expand);
    const int target = display_drawable_height(content, g->width, g->height, g->drawable_limit,
                                               expand && g->width < g->height);
    if (target != g->drawable_height) {
        if (!g->drawable_fbo || !g->color_rbo || !g->depth_rbo || !g->depth_format) return false;
        g->bind_fbo(GL_FRAMEBUFFER_OES, g->drawable_fbo);
        const bool resized = storage_for_drawable(g, target);
        if (!resized) {
            bool restored = storage_for_drawable(g, g->drawable_height);
            __android_log_print(restored ? ANDROID_LOG_WARN : ANDROID_LOG_ERROR, TAG,
                                "EGL drawable resize failed at %d previous=%d restored=%d",
                                target, g->drawable_height, restored);
        }
        g->bind_rbo(GL_RENDERBUFFER_OES, g->bound_rbo);
        g->bind_fbo(GL_FRAMEBUFFER_OES, g->bound_fbo);
        if (!resized) return false;
#if GUEST_WIDE_PROJECTION_POINT
        GLint old_logical, old_physical, old_offset;
        wide_clip_transform(g, &old_logical, &old_physical, &old_offset);
#endif
        g->drawable_height = target;
        changed = true;
#if GUEST_WIDE_HUD_RIGHT
        g->hud_shift = 0;
        g->view_y = g->guest_view_y;
        g->view_height = g->guest_view_height;
        widen_vertical_rect(g, &g->view_y, &g->view_height);
        drawable_viewport(g, g->view_x, g->view_y, g->view_width, g->view_height);
        if (g->scissor_enabled) apply_wide_scissor(g);
#endif
#if GUEST_WIDE_PROJECTION_POINT
        if (old_logical > 0 && old_physical > 0) {
            // Preserve the guest projection even if the game's matrix cache skips a reload.
            // Compose the two clip-space transforms before rounding the resulting matrix.
            GLint logical, physical, offset;
            wide_clip_transform(g, &logical, &physical, &offset);
            GLfloat matrix[16];
            glGetFloatv(GL_PROJECTION_MATRIX, matrix);
            for (unsigned i = 1; i < 16u; i += 4u) {
                double guest_y = ((double)matrix[i] * old_physical - (double)matrix[i + 2] * old_offset) / old_logical;
                matrix[i] = (GLfloat)((guest_y * logical + (double)matrix[i + 2] * offset) / physical);
            }
            glMatrixMode(GL_PROJECTION);
            glLoadMatrixf(matrix);
            glMatrixMode(g->matrix_mode ? g->matrix_mode : GL_MODELVIEW);
        }
#endif
    }
    g->expand_view = expand;
    g->surface_width = width;
    g->surface_height = height;
    update_presentation_viewport(g);
    g->geometry_dirty = false;
    if (changed) {
        PresentationViewport view = presentation_viewport(g);
        __android_log_print(ANDROID_LOG_INFO, TAG,
                            "EGL resized surface=%dx%d drawable=%dx%d viewport=%d,%d,%dx%d",
                            width, height, g->width, g->drawable_height,
                            view.left, view.bottom, view.width, view.height);
    }
    return true;
}

static void refresh_eagl_geometry(Runtime *rt) {
    Graphics *g = &rt->graphics;
    // EGL may report the previous buffer at the first callback and update it after a swap.
    if (!g->geometry_dirty && ++g->geometry_poll_frames < 12) return;
    g->geometry_poll_frames = 0;
#if GUEST_WIDE_PROJECTION_POINT
    if (g->rotation_refresh_polls) {
        --g->rotation_refresh_polls;
        refresh_display_rotation(rt->activity);
    }
#endif
    set_eagl_display_mode(rt, g->expand_view);
}
#endif

#ifdef IFUSE_GRAPHICS_PROBE
#include "ifuse_graphics_probe.inc"
#endif
#include "ifuse_race_profile.h"
#include "ifuse_race_profile.inc"
#ifdef IFUSE_HD_MODERN
#include "ifuse_hd_hud_motion.inc"
#include "ifuse_hd_atc.inc"
#include "ifuse_hd_models.inc"
static GLint hd_emulator_texture_units(void) {
    const char *renderer = (const char *)glGetString(GL_RENDERER);
    if (!renderer || strstr(renderer, "Android Emulator OpenGL ES Translator") != renderer) return 0;
    GLint active = 0, client = 0;
    glGetIntegerv(GL_ACTIVE_TEXTURE, &active);
    glGetIntegerv(GL_CLIENT_ACTIVE_TEXTURE, &client);
    if (glGetError() != GL_NO_ERROR || active < GL_TEXTURE0 || client < GL_TEXTURE0) return 0;
    GLint count = 0;
    for (GLenum unit = GL_TEXTURE0; unit <= GL_TEXTURE1; ++unit) {
        GLint seen_active = 0, seen_client = 0;
        glActiveTexture(unit);
        glClientActiveTexture(unit);
        glGetIntegerv(GL_ACTIVE_TEXTURE, &seen_active);
        glGetIntegerv(GL_CLIENT_ACTIVE_TEXTURE, &seen_client);
        if (glGetError() != GL_NO_ERROR || seen_active != (GLint)unit || seen_client != (GLint)unit) break;
        ++count;
    }
    glActiveTexture((GLenum)active);
    glClientActiveTexture((GLenum)client);
    return glGetError() == GL_NO_ERROR ? count : 0;
}
#endif

#if GUEST_FRAME_PROFILE
static _Thread_local bool frame_profile_active;
static _Thread_local uint32_t frame_profile_end;

void guest_frame_phase(uint32_t pc) {
#ifdef IFUSE_RACE_PROFILE
    race_profile_guest_phase(pc);
#endif
#ifdef IFUSE_GRAPHICS_PROBE
    probe_guest_phase(trace_runtime, pc);
#endif
    if (!frame_profile_active) return;
    if (pc == frame_profile_end) {
        ATrace_endSection();
        frame_profile_end = 0;
    } else if (!frame_profile_end) {
        const char *name = NULL;
        switch (pc) {
        case 0x182d4: name = "Nitro Game::Update"; frame_profile_end = 0x4a88c; break;
        case 0x180bc: name = "Nitro Game::Render"; frame_profile_end = 0x49fd0; break;
        case 0x48390: name = "Nitro Menu::MainRender"; frame_profile_end = 0x33bc4; break;
        }
        if (name) ATrace_beginSection(name);
    }
}
#endif

static int64_t current_frame_period(const Runtime *rt, double interval, bool high_rate) {
#ifdef IFUSE_SCENE_CADENCE
    return frame_scene_period_ns(interval, high_rate, rt->frame_scene);
#else
    (void)rt;
    return frame_period_ns(interval, high_rate);
#endif
}

static bool program_frame_timer(int fd, int64_t ns) {
    struct timespec period = {(time_t)(ns / 1000000000), (long)(ns % 1000000000)};
    struct itimerspec schedule = {.it_interval = period, .it_value = period};
    return timerfd_settime(fd, 0, &schedule, NULL) == 0;
}

static bool sync_frame_timer_rate(Runtime *rt, int64_t ns) {
    if (frame_timer_sync(rt->frame_timer_fd, &rt->frame_timer_period, ns,
                         rt->session.foreground && !rt->frame_timer_halted, rt->window_is_key,
                         rt->native_window && rt->graphics.surface != EGL_NO_SURFACE, program_frame_timer)) return true;
    __android_log_print(ANDROID_LOG_ERROR, TAG, "frame timer transition failed errno=%d", errno);
    return false;
}

static void sync_frame_timer(Runtime *rt) {
    sync_frame_timer_rate(rt, current_frame_period(rt, rt->guest_frame_interval, rt->high_frame_rate));
}

#ifdef IFUSE_SCENE_CADENCE
static void apply_observed_frame_scene(Runtime *rt) {
    if (rt->frame_scene == rt->observed_frame_scene) return;
    const FrameScene previous = rt->frame_scene;
    rt->frame_scene = rt->observed_frame_scene;
    const int64_t period = current_frame_period(rt, rt->guest_frame_interval, rt->high_frame_rate);
    if (!sync_frame_timer_rate(rt, period)) {
        rt->frame_scene = previous;
        return;
    }
    static const char *const names[] = {"menu", "loading", "race", "pause", "results"};
    __android_log_print(ANDROID_LOG_INFO, TAG, "frame cadence scene=%s period_ns=%lld frame=%u",
                        names[rt->frame_scene], (long long)period, rt->graphics.presentation_count);
}
#endif

static int halt_frame_timer(Runtime *rt) {
    rt->frame_timer_halted = true;
    sync_frame_timer(rt);
    return 0;
}

#if defined(IFUSE_ISOLATED_GRAPHICS_TEST) || defined(IFUSE_GRAPHICS_MENU)
// This runs between guest callbacks on the NativeActivity main looper.
static bool apply_graphics_settings(Runtime *rt, bool wide, bool high_rate) {
    bool old_wide = rt->graphics.expand_view;
    int64_t ns = current_frame_period(rt, rt->guest_frame_interval, high_rate);
    jmethodID save = movie_activity_method(rt, "saveGraphicsPreferences", "(ZZ)Z");
    if (!save || !set_eagl_display_mode(rt, wide)) return false;
    bool rate_changed = high_rate != rt->high_frame_rate;
    if (rate_changed && !sync_frame_timer_rate(rt, ns)) {
        if (!set_eagl_display_mode(rt, old_wide))
            __android_log_print(ANDROID_LOG_ERROR, TAG, "graphics viewport rollback failed");
        return false;
    }
    JNIEnv *env = rt->activity->env;
    jboolean saved = (*env)->CallBooleanMethod(env, rt->activity->clazz, save, (jboolean)wide, (jboolean)high_rate);
    if (!movie_jni_ok(env) || !saved) {
        if (rate_changed && !sync_frame_timer_rate(rt,
                                                 current_frame_period(rt, rt->guest_frame_interval, rt->high_frame_rate)))
            __android_log_print(ANDROID_LOG_ERROR, TAG, "graphics timer rollback failed");
        if (!set_eagl_display_mode(rt, old_wide))
            __android_log_print(ANDROID_LOG_ERROR, TAG, "graphics viewport rollback failed");
        return false;
    }
    rt->high_frame_rate = high_rate;
    refresh_display_rotation(rt->activity);
    rt->graphics.geometry_dirty = true;
    __android_log_print(ANDROID_LOG_INFO, TAG, "graphics applied wide=%d scheduled_ns=%lld presentation=%u",
                        wide, (long long)ns, rt->graphics.presentation_count);
    return true;
}
#endif

#ifdef IFUSE_GRAPHICS_MENU
#include "ifuse_graphics_menu.inc"

void graphics_options_prepare(uint32_t menu) {
    if (trace_runtime) graphics_menu_prepare(trace_runtime, menu);
}

int graphics_options_select(uint32_t menu, uint32_t slot) {
    return trace_runtime && graphics_menu_select(trace_runtime, menu, slot);
}
#endif

#ifdef IFUSE_ISOLATED_GRAPHICS_TEST
static void poll_graphics_request(Runtime *rt) {
    struct timespec now;
    if (clock_gettime(CLOCK_MONOTONIC, &now) != 0) return;
    uint64_t ns = (uint64_t)now.tv_sec * 1000000000 + now.tv_nsec;
    if (ns < rt->next_graphics_poll_ns) return;
    rt->next_graphics_poll_ns = ns + 100000000;
    for (unsigned i = 0; i < MAX_TOUCHES; ++i)
        if (rt->touch_points[i].active) return;
    if (rt->movie.active) return;
    char path[512], claimed[512];
    int n = snprintf(path, sizeof path, "%s/graphics-request", rt->activity->internalDataPath);
    if (n < 0 || (size_t)n >= sizeof path) return;
    n = snprintf(claimed, sizeof claimed, "%s.processing", path);
    if (n < 0 || (size_t)n >= sizeof claimed || rename(path, claimed) != 0) return;
    FILE *request = fopen(claimed, "r");
    bool applied = false;
    if (request) {
        char fps[4], aspect[9], extra;
        if (fscanf(request, "%3s %8s %c", fps, aspect, &extra) == 2 &&
            (!strcmp(fps, "60") || !strcmp(fps, "120")) &&
            (!strcmp(aspect, "original") || !strcmp(aspect, "wide"))) {
            applied = apply_graphics_settings(rt, !strcmp(aspect, "wide"), !strcmp(fps, "120"));
        }
        fclose(request);
    }
    unlink(claimed);
    if (!applied) __android_log_print(ANDROID_LOG_ERROR, TAG, "graphics request rejected");
}
#endif

#ifdef IFUSE_VISIBILITY_TEST
static void release_comparison(Graphics *g) {
    PFNGLDELETEFRAMEBUFFERSOESPROC delete_fbo =
        (PFNGLDELETEFRAMEBUFFERSOESPROC)eglGetProcAddress("glDeleteFramebuffersOES");
    PFNGLDELETERENDERBUFFERSOESPROC delete_rbo =
        (PFNGLDELETERENDERBUFFERSOESPROC)eglGetProcAddress("glDeleteRenderbuffersOES");
    if (delete_fbo) delete_fbo(4, g->comparison_fbo);
    if (delete_rbo) {
        delete_rbo(4, g->comparison_color);
        delete_rbo(4, g->comparison_depth);
    }
    memset(g->comparison_fbo, 0, sizeof g->comparison_fbo);
    memset(g->comparison_color, 0, sizeof g->comparison_color);
    memset(g->comparison_depth, 0, sizeof g->comparison_depth);
    g->comparison_frames = 0;
}

static void begin_comparison(Runtime *rt) {
    Graphics *g = &rt->graphics;
    if (!rt->hd_enabled || g->comparison_frames || !g->depth_format || eglGetCurrentContext() != g->context) return;
    const uint64_t now = probe_now();
    if (now < g->comparison_poll_after) return;
    g->comparison_poll_after = now + 100000000u;
    char request[512];
    if (!probe_path(rt, request, "hd-raster.request") || unlink(request) != 0) return;
    GLint limit = 0;
    glGetIntegerv(GL_MAX_RENDERBUFFER_SIZE_OES, &limit);
    if (g->width * 4 > limit || g->drawable_height * 4 > limit) return;
    g->gen_fbo(4, g->comparison_fbo);
    g->gen_rbo(4, g->comparison_color);
    g->gen_rbo(4, g->comparison_depth);
    bool complete = true;
    for (int i = 0; i < 4; ++i) {
        const int scale = i + 1;
        g->bind_fbo(GL_FRAMEBUFFER_OES, g->comparison_fbo[i]);
        g->bind_rbo(GL_RENDERBUFFER_OES, g->comparison_color[i]);
        g->storage_rbo(GL_RENDERBUFFER_OES, GL_RGBA8_OES, g->width * scale, g->drawable_height * scale);
        g->attach_rbo(GL_FRAMEBUFFER_OES, GL_COLOR_ATTACHMENT0_OES, GL_RENDERBUFFER_OES, g->comparison_color[i]);
        g->bind_rbo(GL_RENDERBUFFER_OES, g->comparison_depth[i]);
        g->storage_rbo(GL_RENDERBUFFER_OES, g->depth_format, g->width * scale, g->drawable_height * scale);
        g->attach_rbo(GL_FRAMEBUFFER_OES, GL_DEPTH_ATTACHMENT_OES, GL_RENDERBUFFER_OES, g->comparison_depth[i]);
        if (g->status_fbo(GL_FRAMEBUFFER_OES) != GL_FRAMEBUFFER_COMPLETE_OES) complete = false;
    }
    g->bind_rbo(GL_RENDERBUFFER_OES, g->bound_rbo);
    g->bind_fbo(GL_FRAMEBUFFER_OES, g->bound_fbo);
    if (!complete || glGetError() != GL_NO_ERROR) {
        release_comparison(g);
        __android_log_print(ANDROID_LOG_WARN, TAG, "HD raster comparison framebuffer setup failed");
        return;
    }
    // Replay preceding clears and draws as well, for render paths that retain their colour buffer.
    g->comparison_frames = 3;
}
#endif

static int run_frame_timer(int fd, int events, void *data) {
    Runtime *rt = data;
    uint64_t count;
    if (!(events & ALOOPER_EVENT_INPUT) || read(fd, &count, sizeof count) != sizeof count) return 1;
    if (!rt->session.foreground || !rt->window_is_key || rt->graphics.surface == EGL_NO_SURFACE) return 1;
#ifdef IFUSE_RACE_PROFILE
    const unsigned previous_presentations = rt->graphics.presentation_count;
    race_profile_begin(&rt->graphics);
#endif
#ifdef IFUSE_HD_MODERN
    hd_scene_begin_frame(&rt->graphics);
#endif
#ifdef IFUSE_GRAPHICS_MENU
    graphics_menu_apply_pending(rt);
#endif
#ifdef IFUSE_ISOLATED_GRAPHICS_TEST
    poll_graphics_request(rt);
#endif
#if GUEST_HAS_TITLE_RENDER
    refresh_eagl_geometry(rt);
#endif
#ifdef IFUSE_GRAPHICS_PROBE
    probe_callback(rt, count);
#endif
#ifdef IFUSE_VISIBILITY_TEST
    begin_comparison(rt);
#endif
#if GUEST_HAS_AUDIO_PLAYBACK
    if (!pump_audio_playback(rt)) return halt_frame_timer(rt);
#endif
#if GUEST_HAS_MOVIE
    if (!pump_movie_notification(rt)) return halt_frame_timer(rt);
#endif
    const uint32_t args[4] = {rt->delegate, GUEST_SEL_RUN_FRAME, rt->frame_timer, 0};
#if GUEST_FRAME_PROFILE
    frame_profile_active = ATrace_isEnabled();
    if (frame_profile_active) ATrace_beginSection("Nitro frame callback");
#endif
#ifdef IFUSE_SCENE_CADENCE
    rt->observed_frame_scene = FRAME_SCENE_MENU;
#if GUEST_WIDE_HUD_RIGHT && defined(IFUSE_ADAPTIVE_CONTROLS)
    rt->graphics.pending_confirm_offset = 0;
    rt->graphics.story_lap_left = 0;
#endif
#endif
    const bool returned = invoke_guest_event(rt, GUEST_RUN_FRAME_ENTRY, args);
#ifdef IFUSE_SCENE_CADENCE
    if (returned) apply_observed_frame_scene(rt);
#endif
#ifdef IFUSE_RACE_PROFILE
    race_profile_finish(&rt->graphics, previous_presentations);
#endif
#if GUEST_FRAME_PROFILE
#ifdef IFUSE_GRAPHICS_PROBE
    probe_restore_camera(rt);
#endif
    if (frame_profile_active) {
        if (frame_profile_end) ATrace_endSection();
        frame_profile_end = 0;
        ATrace_endSection();
        frame_profile_active = false;
    }
#endif
#if GUEST_APPLICATION_EXIT
    if (rt->application_exit_requested) return halt_frame_timer(rt);
#endif
    return returned ? 1 : halt_frame_timer(rt);
}

static bool schedule_frame_timer(Runtime *rt, const Class *cls) {
    uint32_t *r = rt->guest.r;
    uint32_t *args = guest_memory(rt, r[13], 4 * sizeof *args);
    double interval;
    memcpy(&interval, r + 2, sizeof interval);
    if (!args || args[0] != rt->delegate || args[1] != GUEST_SEL_RUN_FRAME || args[2] || args[3] != 1 ||
        !isfinite(interval) || interval <= 0 || interval > 60 || rt->frame_timer_fd >= 0) return false;
    ALooper *looper = ALooper_forThread();
    uint32_t timer = looper ? allocate(rt, cls) : 0;
    if (!timer) return false;
    int fd = timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK | TFD_CLOEXEC);
    if (fd < 0) return false;
    // MainLoop advances its original 50 ms accumulator using elapsed monotonic time.
    int64_t ns = current_frame_period(rt, interval, rt->high_frame_rate);
    rt->frame_timer_fd = fd;
    if (!sync_frame_timer_rate(rt, ns) ||
        ALooper_addFd(looper, fd, ALOOPER_POLL_CALLBACK, ALOOPER_EVENT_INPUT, run_frame_timer, rt) != 1) {
        close(fd);
        rt->frame_timer_fd = -1;
        rt->frame_timer_period = 0;
        return false;
    }
    ALooper_acquire(looper);
    rt->frame_looper = looper;
    rt->frame_timer = timer;
    rt->guest_frame_interval = interval;
    r[0] = timer;
    __android_log_print(ANDROID_LOG_INFO, TAG, "NSTimer runFrame original=%.9f scheduled_ns=%lld", interval,
                        (long long)ns);
    return true;
}

static GLuint copy_drawable_for_presentation(Graphics *g, int scale, int capture_slot, int width, int height) {
    (void)capture_slot;
    GLint old_texture;
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &old_texture);
    if (!g->presentation_texture) {
        glGenTextures(1, &g->presentation_texture);
        if (!g->presentation_texture) return 0;
        glBindTexture(GL_TEXTURE_2D, g->presentation_texture);
#if !GUEST_HAS_TITLE_RENDER
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
#endif
    } else {
        glBindTexture(GL_TEXTURE_2D, g->presentation_texture);
    }
    if (g->presentation_sampler_scale != scale) {
        const GLint filter = scale > 1 ? GL_LINEAR : GL_NEAREST;
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, filter);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filter);
        if (scale > 1 || g->presentation_sampler_scale > 1) {
            const GLint wrap = scale > 1 ? GL_CLAMP_TO_EDGE : GL_REPEAT;
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, wrap);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, wrap);
        }
        g->presentation_sampler_scale = scale;
    }
#if GUEST_HAS_TITLE_RENDER
    if (width != g->presentation_texture_width || height != g->presentation_texture_height) {
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
        g->presentation_texture_width = width;
        g->presentation_texture_height = height;
    }
#endif
#ifdef IFUSE_HD_EXPERIMENT
    const bool resolve = g->hd_msaa_resolve && capture_slot <= 0 && g->bound_fbo == g->drawable_fbo;
    if (resolve) g->bind_fbo(GL_FRAMEBUFFER_OES, g->hd_msaa_resolve);
#endif
    glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 0, 0, g->width * scale, g->drawable_height * scale);
#ifdef IFUSE_HD_EXPERIMENT
    if (resolve) g->bind_fbo(GL_FRAMEBUFFER_OES, g->drawable_fbo);
#endif
    glBindTexture(GL_TEXTURE_2D, (GLuint)old_texture);
    return g->presentation_texture;
}

static bool present_drawable(Runtime *rt, int scale, int capture_slot) {
    RACE_PROFILE_SCOPE(RACE_PROFILE_PRESENT);
    Graphics *g = &rt->graphics;
    if (!rt->native_window || g->surface == EGL_NO_SURFACE || eglGetCurrentContext() != g->context ||
        g->width <= 0 || g->height <= 0) return false;
    if (g->presentation_context == EGL_NO_CONTEXT) {
        const EGLint attributes[] = {EGL_CONTEXT_CLIENT_VERSION, 1, EGL_NONE};
        g->presentation_context = eglCreateContext(g->display, g->config, g->context, attributes);
        if (g->presentation_context == EGL_NO_CONTEXT) return false;
    }
    const int raster_width = g->width * scale, raster_height = g->drawable_height * scale;
    int width = 1, height = 1;
    while (width < raster_width) width *= 2;
    while (height < raster_height) height *= 2;
    if (scale > 1 && g->presentation_npot) {
        width = raster_width;
        height = raster_height;
    }
    GLuint sample_texture = 0;
#ifdef IFUSE_HD_MODERN
    if (capture_slot <= 0 && g->bound_fbo == g->drawable_fbo)
        sample_texture = g->hd_drawable_texture;
#endif
#ifdef IFUSE_GRAPHICS_PROBE
    if (capture_slot < 0) probe_pixel_operation(g, "drawable before presentation", 0, true);
#endif
#ifdef IFUSE_GRAPHICS_PROBE
    // Fuse briefly sets an extreme eye distance when entering the grid.
    // Cache only the opening valid frame and reuse it during that transient.
    // No guest writes or changes to render timing, simulation or camera state.
    if (capture_slot < 0) {
        if (!g->probe.have_pose || !g->probe.game_frame || g->probe.engine_state != 1) {
            g->grid_age = 0;
            g->grid_cached = g->grid_outlier = false;
        } else if (g->grid_age < 32) {
            const int32_t *p = g->probe.camera;
            double distance2 = 0;
            for (int i=0; i<3; ++i) {
                double delta = ((double)p[i]-p[i+3])/65536.;
                distance2 += delta*delta;
            }
            if (g->grid_age++ == 0 && distance2 < 64.*64.) {
                g->grid_cached = copy_drawable_for_presentation(g,scale,capture_slot,width,height) != 0;
                if (g->grid_cached) sample_texture = g->presentation_texture;
            } else if (g->grid_cached) {
                if (distance2 > 256.*256.) g->grid_outlier = true;
                if (g->grid_outlier && distance2 < 64.*64.) {
                    g->grid_cached = g->grid_outlier = false;
                } else if (g->grid_outlier && g->presentation_texture_width == width &&
                           g->presentation_texture_height == height && g->presentation_sampler_scale == scale) {
                    sample_texture = g->presentation_texture;
                }
            }
        }
    }
#endif

    if (!sample_texture)
        sample_texture = copy_drawable_for_presentation(g, scale, capture_slot, width, height);
    if (!sample_texture || glGetError() != GL_NO_ERROR ||
        !eglMakeCurrent(g->display, g->surface, g->surface, g->presentation_context))
        return false;

    // Blit the original drawable using a separate context so the guest GLES state survives.
    const GLfloat x = (GLfloat)raster_width / (GLfloat)width, y = (GLfloat)raster_height / (GLfloat)height;
    const GLfloat portrait_uv[] = {0, 0, x, 0, 0, y, x, y};
    const GLfloat *uv = portrait_uv;
    const GLfloat vertices[] = {-1, -1, 1, -1, -1, 1, 1, 1};
#if GUEST_HAS_TITLE_RENDER
    PresentationViewport viewport = presentation_viewport(g);
    const GLfloat sample_low = viewport.sample_offset * scale / height;
    const GLfloat sample_high = (viewport.sample_offset + viewport.sample_height) * scale / height;
    const GLfloat landscape_uv[] = {0, sample_high, 0, sample_low, x, sample_high, x, sample_low};
    if (viewport.landscape) uv = landscape_uv;
    if (viewport.width < g->surface_width || viewport.height < g->surface_height) {
        glClearColorx(0, 0, 0, 65536);
        glClear(GL_COLOR_BUFFER_BIT);
    }
    glViewport(viewport.left, viewport.bottom, viewport.width, viewport.height);
    if (!g->presentation_count)
        __android_log_print(ANDROID_LOG_INFO, TAG, "EGL presentation viewport=%d,%d,%dx%d surface=%dx%d rotation=%d copy=%dx%d backing_texture=%dx%d",
                            viewport.left, viewport.bottom, viewport.width, viewport.height,
                            g->surface_width, g->surface_height, viewport.landscape ? 90 : 0,
                            raster_width, raster_height, width, height);
#else
    glViewport(0, 0, g->width, g->height);
#endif
#if GUEST_HAS_MOVIE
    if (rt->movie.active) {
        // The Android video surface is composed above this native window.
        glClearColorx(0, 0, 0, 65536);
        glClear(GL_COLOR_BUFFER_BIT);
    } else
#endif
    {
        glEnable(GL_TEXTURE_2D);
        glBindTexture(GL_TEXTURE_2D, sample_texture);
        glEnableClientState(GL_VERTEX_ARRAY);
        glEnableClientState(GL_TEXTURE_COORD_ARRAY);
        glVertexPointer(2, GL_FLOAT, 0, vertices);
        glTexCoordPointer(2, GL_FLOAT, 0, uv);
        glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    }
#ifdef IFUSE_VISIBILITY_TEST
    if (capture_slot >= 0) {
        const uint32_t size[] = {(uint32_t)g->surface_width, (uint32_t)g->surface_height};
        const uint64_t byte_count = (uint64_t)size[0] * size[1] * 4u;
        uint8_t *pixels = byte_count <= 64u * 1024u * 1024u ? malloc((size_t)byte_count) : NULL;
        bool saved = false;
        if (pixels) {
            glReadPixels(0, 0, g->surface_width, g->surface_height, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
            char name[48], path[512];
            snprintf(name, sizeof name, "hd-raster-%d.rgba", capture_slot);
            if (glGetError() == GL_NO_ERROR && probe_path(rt, path, name)) {
                FILE *file = fopen(path, "wb");
                if (file) {
                    saved = fwrite(size, sizeof size, 1, file) == 1 &&
                            fwrite(pixels, 1, (size_t)byte_count, file) == byte_count;
                    if (fclose(file) != 0) saved = false;
                }
            }
            free(pixels);
        }
        return eglMakeCurrent(g->display, g->surface, g->surface, g->context) && saved;
    }
#endif
#ifdef IFUSE_GRAPHICS_PROBE
    uint64_t swap_started = probe_now();
#endif
    bool swapped;
    {
        RACE_PROFILE_SCOPE(RACE_PROFILE_SWAP);
        swapped = glGetError() == GL_NO_ERROR && eglSwapBuffers(g->display, g->surface);
    }
#ifdef IFUSE_GRAPHICS_PROBE
    uint64_t swap_elapsed = probe_now() - swap_started;
#endif
    if (!eglMakeCurrent(g->display, g->surface, g->surface, g->context) || !swapped) return false;
#ifdef IFUSE_HD_MODERN
#ifdef IFUSE_HD_MODEL_DIAGNOSTICS
    if (!rt->hd_diagnostic_fixed_workload)
#endif
    hd_model_preload(g);
#endif
#ifdef IFUSE_GRAPHICS_PROBE
    probe_present(rt, swap_elapsed);
#endif
#if GUEST_WIDE_HUD_RIGHT && defined(IFUSE_SCENE_CADENCE) && defined(IFUSE_ADAPTIVE_CONTROLS)
    // Inputs may arrive during the next frame. Only publish the last swapped layout.
    g->presented_story_lap_left = g->story_lap_left;
    g->podium_confirm_offset = g->pending_confirm_offset;
    g->podium_confirm_bounds = g->pending_confirm_bounds;
#endif
    if (++g->presentation_count <= 5 || !(g->presentation_count % 120)) {
        __android_log_print(ANDROID_LOG_INFO, TAG, "%s frame=%u draws=%u size=%dx%d",
                            g->draw_count ? "original rendered" : "EAGL drawable presented",
                            g->presentation_count, g->draw_count, g->width, g->drawable_height);
#if GUEST_FRAME_PROFILE
        if (g->presentation_count >= 120)
            __android_log_print(ANDROID_LOG_INFO, TAG, "performance frame=%u guest_alloc=%u guest_free=%u heap_top=%u texture_uploads=%u",
                                g->presentation_count, rt->cpp_profile_allocations, rt->cpp_profile_frees,
                                rt->cpp_heap_used, g->texture_upload_count);
#endif
    }
    return true;
}

static bool present_renderbuffer(Runtime *rt) {
    Graphics *g = &rt->graphics;
#ifdef IFUSE_VISIBILITY_TEST
    if (g->comparison_frames && g->bound_fbo == g->drawable_fbo && --g->comparison_frames == 0) {
        bool complete = present_drawable(rt, drawable_scale(g), 0);
        for (int i = 0; i < 4 && eglGetCurrentContext() == g->context; ++i) {
            g->bind_fbo(GL_FRAMEBUFFER_OES, g->comparison_fbo[i]);
            if (!present_drawable(rt, i + 1, i + 1)) complete = false;
        }
        if (eglGetCurrentContext() != g->context) return false;
        g->bind_fbo(GL_FRAMEBUFFER_OES, g->bound_fbo);
        release_comparison(g);
        __android_log_print(complete ? ANDROID_LOG_INFO : ANDROID_LOG_WARN, TAG,
            "HD raster comparison frame=%u native=%dx%d complete=%d",
            g->presentation_count + 1, g->surface_width, g->surface_height, complete);
    }
#endif
    return present_drawable(rt, drawable_scale(g), -1);
}

static const void *frame_array(Runtime *rt, GuestVertexArray *array, uint32_t components,
                               GLenum type, uint32_t stride, uint32_t address) {
    unsigned element = (type == GL_BYTE || type == GL_UNSIGNED_BYTE) ? 1 : type == GL_SHORT ? 2 :
        (type == GL_FLOAT || type == GL_FIXED) ? 4 : 0;
    if (!element || components < 2 || components > 4 || stride > INT32_MAX) return NULL;
    uint32_t bytes = components * element;
    const void *data = guest_readable_memory(rt, address, bytes);
    if (data) *array = (GuestVertexArray){address, stride ? stride : bytes, bytes, type, components};
    return data;
}

static bool frame_array_has_vertices(Runtime *rt, const GuestVertexArray *array, uint32_t first, uint32_t count) {
    uint64_t span = count ? ((uint64_t)first + count - 1) * array->stride + array->bytes : 0;
    return array->address && span <= GUEST_SIZE && (!span || guest_readable_memory(rt, array->address, (size_t)span));
}

#ifdef IFUSE_HD_MODERN
#define HD_EFFECT_SOURCE_SEEK 1624123u
#define HD_EFFECT_ATLAS "hd/effects-atlas.rgba"

static size_t hd_effect_image_size(const uint8_t header[12], unsigned *width, unsigned *height) {
    const unsigned w = header[4] | (unsigned)header[5] << 8;
    const unsigned h = header[8] | (unsigned)header[9] << 8;
    if (memcmp(header, "HPE1", 4) || header[6] || header[7] || header[10] || header[11] ||
        !((w == 256 && h == 128) || (w == 512 && h == 256))) return 0;
    *width = w;
    *height = h;
    return (size_t)w * h * 4;
}

static void hd_load_effect_atlas(Runtime *rt) {
    Graphics *g = &rt->graphics;
    if (g->hd_effect_atlas_attempted) return;
    g->hd_effect_atlas_attempted = true;

    // The loose graphics pack can supersede the copy embedded in the APK.
    uint8_t external[12];
    unsigned width = 0, height = 0;
    uint8_t *pixels = NULL;
    char path[512];
    const char *root = hd_pack_root(rt, false);
    const int n = root ? snprintf(path, sizeof path, "%s/" HD_EFFECT_ATLAS, root) : -1;
    FILE *file = n > 0 && (size_t)n < sizeof path ? fopen(path, "rb") : NULL;
    if (file) {
        const size_t bytes = fread(external, 1, sizeof external, file) == sizeof external ?
            hd_effect_image_size(external, &width, &height) : 0;
        if (bytes) {
            pixels = malloc(bytes);
            if (pixels && (fread(pixels, 1, bytes, file) != bytes || fgetc(file) != EOF)) {
                free(pixels);
                pixels = NULL;
            }
        }
        fclose(file);
    }
    AAsset *asset = pixels || rt->hd_managed_packs ? NULL :
        AAssetManager_open(rt->activity->assetManager, HD_EFFECT_ATLAS, AASSET_MODE_BUFFER);
    const uint8_t *data = pixels;
    if (asset && AAsset_getLength(asset) > (off_t)sizeof external) {
        const uint8_t *record = AAsset_getBuffer(asset);
        const size_t bytes = record ? hd_effect_image_size(record, &width, &height) : 0;
        if (bytes && AAsset_getLength(asset) == (off_t)(sizeof external + bytes))
            data = record + sizeof external;
    }
    if (data) {
        glGenTextures(1, &g->hd_effect_atlas);
        if (g->hd_effect_atlas) {
            glBindTexture(GL_TEXTURE_2D, g->hd_effect_atlas);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            const int atc_path = pixels ? snprintf(path, sizeof path, "%s/hd/effects-atlas.ktx", root) : -1;
            const bool atc = atc_path > 0 && (size_t)atc_path < sizeof path &&
                hd_atc_file(g, path, width, height, false);
            if (!atc)
                glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, width, height,
                             0, GL_RGBA, GL_UNSIGNED_BYTE, data);
            const GLenum error = glGetError();
            glBindTexture(GL_TEXTURE_2D, rt->hd_texture0);
            if (error) {
                glDeleteTextures(1, &g->hd_effect_atlas);
                g->hd_effect_atlas = 0;
            } else {
                __android_log_print(ANDROID_LOG_INFO, TAG,
                    "HD exhaust atlas upload source=%s size=%ux%u format=%s sampler=linear",
                    pixels ? "pack" : "apk", width, height, atc ? "ATC" : "RGBA8");
            }
        }
    }
    if (asset) AAsset_close(asset);
    free(pixels);
}

static bool hd_draw_exhaust(Runtime *rt, GLenum mode, GLint first, GLsizei count) {
    if (!rt->hd_enabled || mode != GL_TRIANGLE_FAN || first || (count != 4 && count != 8)) return false;
#ifdef IFUSE_HD_MODEL_DIAGNOSTICS
    if (!(rt->hd_diagnostic_mask & HD_DIAG_EXHAUST)) return false;
#endif
    Graphics *g = &rt->graphics;
    const GuestVertexArray *uv = &g->texcoords[0];
    if (uv->type != GL_FIXED || uv->components != 2 || uv->stride != 8) return false;
    // The effect manager alternates the two 4-vertex smoke UV tables in place.
    const uint32_t uv_address = uv->address;
    const uint32_t vertices = g->vertices.address;
    const bool cone = count == 8 && uv_address == 0x808b4u && vertices == 0x80914u;
    const bool smoke = count == 4 && (uv_address == 0x809b4u || uv_address == 0x809d4u) &&
        vertices >= 0x809f4u && vertices < 0x80ab4u && (vertices - 0x809f4u) % 32u == 0;
    if (!cone && !smoke) return false;
    RACE_PROFILE_SCOPE(RACE_PROFILE_PARTICLES);

    const GLfixed (*original)[3] = NULL;
    if (cone && g->hd_boost_width && g->hd_boost_length) {
        if (g->hd_boost_width != 65536 || g->hd_boost_length != 65536)
            original = guest_readable_memory(rt, vertices, sizeof g->hd_boost_vertices);
        if (original) {
            for (unsigned i = 0; i < 8; ++i) {
                for (unsigned axis = 0; axis < 3; ++axis) {
                    const int32_t scale = axis == 2 ? g->hd_boost_length : g->hd_boost_width;
                    g->hd_boost_vertices[i][axis] = (GLfixed)((int64_t)original[i][axis] * scale / 65536);
                }
            }
            glVertexPointer(3, GL_FIXED, 0, g->hd_boost_vertices);
        }
        g->hd_boost_width = g->hd_boost_length = 0;
    }
    bool atlas = g->active_texture <= GL_TEXTURE0 && g->hd_effect_source &&
        rt->hd_texture0 == g->hd_effect_source;
    if (atlas) {
        hd_load_effect_atlas(rt);
        atlas = g->hd_effect_atlas != 0;
    }
    if (atlas) glBindTexture(GL_TEXTURE_2D, g->hd_effect_atlas);
    glDrawArrays(mode, first, count);
    if (atlas) {
        glBindTexture(GL_TEXTURE_2D, rt->hd_texture0);
        const unsigned phase = cone ? 2 : uv_address == 0x809d4u;
        if (!(g->hd_effect_draw_report & (1u << phase))) {
            g->hd_effect_draw_report |= 1u << phase;
            __android_log_print(ANDROID_LOG_INFO, TAG, "HD exhaust atlas draw kind=%s phase=%u scaled=%u",
                cone ? "boost" : "smoke", cone ? 0 : phase, original != NULL);
        }
    }
    if (original) glVertexPointer(3, GL_FIXED, 0, original);
    return true;
}
#endif

static bool frame_arrays_cover(Runtime *rt, uint32_t first, uint32_t count) {
    RACE_PROFILE_SCOPE(RACE_PROFILE_MESH);
    Graphics *g = &rt->graphics;
    if (!frame_array_has_vertices(rt, &g->vertices, first, count)) return false;
#ifdef GUEST_FRAME_GL_NORMALS
    if (g->normals_enabled && !frame_array_has_vertices(rt, &g->normals, first, count)) return false;
#endif
#if GUEST_HAS_TITLE_RENDER
    for (unsigned unit = 0; unit < sizeof g->texcoords / sizeof *g->texcoords; ++unit) {
        if (g->texcoords_enabled[unit] && !frame_array_has_vertices(rt, &g->texcoords[unit], first, count)) return false;
    }
#endif
#if GUEST_HAS_GLYPH_RENDER
    if (g->colors_enabled && !frame_array_has_vertices(rt, &g->colors, first, count)) return false;
#endif
    return true;
}
#endif

static bool dispatch_eagl_message(Runtime *rt, const Class *cls, Object *object, uint32_t site) {
    uint32_t *r = rt->guest.r;
    uint32_t sel = r[1], receiver = r[0];
    Accelerometer *sensor = &rt->accelerometer;
    Graphics *g = &rt->graphics;
    if (receiver == GUEST_ACCELEROMETER_CLASS && sel == GUEST_SEL_SHARED_ACCELEROMETER) {
        if (!initialize_accelerometer(rt)) return false;
        r[0] = sensor->singleton;
    } else if (receiver == sensor->singleton && sel == GUEST_SEL_SET_INTERVAL) {
        if (!set_acceleration_interval(rt)) return false;
    } else if (receiver == sensor->singleton && sel == GUEST_SEL_SET_DELEGATE) {
        Object *delegate = find_object(rt, r[2]);
        if (r[2] && (!delegate || delegate->cls != GUEST_VIEW_CLASS)) return false;
        if (!enable_accelerometer(rt, r[2] && rt->session.foreground)) return false;
        sensor->delegate = r[2];
        __android_log_print(ANDROID_LOG_INFO, TAG, "UIAccelerometer delegate=%08x interval=%d us",
                            sensor->delegate, sensor->interval_us);
    } else if (receiver == sensor->acceleration &&
               (sel == GUEST_SEL_ACCEL_X || sel == GUEST_SEL_ACCEL_Y || sel == GUEST_SEL_ACCEL_Z)) {
        unsigned index = sel == GUEST_SEL_ACCEL_X ? 0 : sel == GUEST_SEL_ACCEL_Y ? 1 : 2;
        memcpy(r, guest_memory(rt, receiver + 4u + 8u * index, 8), 8);
        enter(&rt->guest, r[14]);
        return true;
    } else if (object && object->cls == GUEST_VIEW_CLASS && sel == GUEST_SEL_LAYER) {
        if (!object->has_frame || (g->view && g->view != receiver)) return false;
        g->view = receiver;
        if (!g->layer) g->layer = allocate(rt, find_class(GUEST_LAYER_CLASS));
        if (!g->layer) return false;
        r[0] = g->layer;
    } else if (receiver == GUEST_NUMBER_CLASS && sel == GUEST_SEL_NUMBER_BOOL) {
        uint32_t *result = &g->boolean[r[2] != 0];
        if (!*result) *result = allocate(rt, cls);
        if (!*result) return false;
        r[0] = *result;
    } else if (receiver == GUEST_DICTIONARY_CLASS && sel == GUEST_SEL_DICTIONARY_PAIRS) {
        const void *stack = guest_memory(rt, r[13], 12);
        uint32_t tail[3];
        if (!stack || !r[2] || (r[2] != g->boolean[0] && r[2] != g->boolean[1]) || r[3] != g->keys[0]) return false;
        memcpy(tail, stack, sizeof tail);
        if (tail[0] != g->keys[1] || tail[1] != g->keys[2] || tail[2]) return false;
        if (!g->dictionary) g->dictionary = allocate(rt, cls);
        if (!g->dictionary) return false;
        g->retain_backing = r[2] == g->boolean[1];
        r[0] = g->dictionary;
    } else if (receiver == g->layer && sel == GUEST_SEL_SET_OPAQUE) {
        g->opaque = r[2] != 0;
    } else if (receiver == g->layer && sel == GUEST_SEL_DRAWABLE_PROPERTIES) {
        if (!g->dictionary || r[2] != g->dictionary) return false;
        g->configured = true;
    } else if (object && object->cls == GUEST_EAGL_CONTEXT_CLASS && sel == GUEST_SEL_INIT_API) {
        r[0] = initialize_eagl(rt, receiver, r[2]) ? receiver : 0;
        if (!r[0]) __android_log_print(ANDROID_LOG_ERROR, TAG, "EAGL initialize failed api=%u eglError=%04x",
                                        r[2], eglGetError());
    } else if (receiver == GUEST_EAGL_CONTEXT_CLASS && sel == GUEST_SEL_SET_CONTEXT) {
        r[0] = make_eagl_current(rt, r[2]);
        if (!r[0]) __android_log_print(ANDROID_LOG_ERROR, TAG, "EAGL make current failed eglError=%04x", eglGetError());
    } else if (object && object->cls == GUEST_EAGL_CONTEXT_CLASS && sel == GUEST_SEL_DRAWABLE_STORAGE) {
        r[0] = drawable_storage(rt);
    } else if (object && object->cls == GUEST_VIEW_CLASS && sel == GUEST_SEL_CREATE_FRAMEBUFFER) {
        if (!object->has_frame || receiver != g->view) return false;
        enter(&rt->guest, GUEST_CREATE_FRAMEBUFFER_ENTRY);
        return true;
    } else if (object && object->cls == GUEST_VIEW_CLASS && sel == GUEST_SEL_MULTITOUCH) {
        object->multiple_touch = r[2] != 0;
    } else if (receiver == GUEST_THREAD_CLASS && sel == GUEST_SEL_CURRENT_THREAD) {
        if (!g->thread) g->thread = allocate(rt, cls);
        if (!g->thread) return false;
        r[0] = g->thread;
    } else if (receiver == rt->window && sel == GUEST_SEL_ADD_SUBVIEW) {
        Object *view = find_object(rt, r[2]);
        if (!view || r[2] != g->view || !view->has_frame || !rt->native_window) return false;
        view->parent = receiver;
#if GUEST_HAS_FRAME_LIFECYCLE
    } else if (receiver == rt->delegate && sel == GUEST_SEL_START_ANIMATION) {
        enter(&rt->guest, GUEST_START_ANIMATION_ENTRY);
        return true;
    } else if (receiver == GUEST_TIMER_CLASS && sel == GUEST_SEL_TIMER_SCHEDULE) {
        if (!schedule_frame_timer(rt, cls)) return false;
    } else if (receiver == rt->window && sel == GUEST_SEL_KEY_VISIBLE) {
        Object *view = find_object(rt, g->view);
        if (!view || view->parent != receiver || !rt->native_window) return false;
        rt->window_is_key = true;
        sync_frame_timer(rt);
    } else if (receiver == g->guest_context && sel == GUEST_SEL_PRESENT) {
        if (r[2] != GL_RENDERBUFFER_OES) return false;
#if GUEST_FRAME_PROFILE
        if (frame_profile_active) ATrace_beginSection("Nitro EAGL present");
#endif
        r[0] = present_renderbuffer(rt);
#if GUEST_FRAME_PROFILE
        if (frame_profile_active) ATrace_endSection();
#endif
        if (!r[0]) __android_log_print(ANDROID_LOG_ERROR, TAG, "EAGL present failed eglError=%04x", eglGetError());
#if GUEST_HAS_TITLE_RENDER
    } else if (receiver == g->view && sel == GUEST_SEL_DRAW_VIEW) {
        enter(&rt->guest, GUEST_DRAW_VIEW_ENTRY);
        return true;
#endif
#endif
    } else {
        return false;
    }
    if (!GUEST_RELEASE)
        __android_log_print(ANDROID_LOG_INFO, TAG, "guest=%08x %s selector=%08x result=%08x",
                            site, cls->name, sel, r[0]);
    enter(&rt->guest, r[14]);
    return true;
}

#if GUEST_HAS_VFS_TEXTURE
#ifdef IFUSE_HD_EXPERIMENT
#include "hd_world_catalog.h"
#include "hd_course_detail_catalog.h"
#define HD_COURSE_FLAME_SEEK 4199335u

static bool hd_texture_list_has(const uint32_t *offsets, unsigned count, uint32_t offset) {
    unsigned first = 1, end = count;
    while (first < end) {
        const unsigned mid = first + (end - first) / 2;
        if (offsets[mid] < offset) first = mid + 1;
        else end = mid;
    }
    return first < count && offsets[first] == offset;
}

static bool hd_course_detail(uint32_t offset) {
    return hd_texture_list_has(hd_course_detail_offsets,
                               sizeof hd_course_detail_offsets / sizeof *hd_course_detail_offsets, offset);
}

static bool hd_world_texture(uint32_t offset) {
    return hd_texture_list_has(hd_world_offsets, sizeof hd_world_offsets / sizeof *hd_world_offsets, offset) ||
           hd_course_detail(offset) || offset == 276628u;
}

static bool hd_cutout_texture(uint32_t offset) {
    for (size_t i = 1; i < sizeof hd_cutout_offsets / sizeof *hd_cutout_offsets; ++i)
        if (offset == hd_cutout_offsets[i]) return true;
    return hd_texture_list_has(hd_course_detail_cutouts,
                               sizeof hd_course_detail_cutouts / sizeof *hd_course_detail_cutouts, offset);
}

static void hd_forget_world_sampler(Runtime *rt, GLuint name) {
#ifdef IFUSE_HD_MODERN
    if (rt->graphics.hd_course_flame == name) rt->graphics.hd_course_flame = 0;
#endif
    for (unsigned i = 0; name && i < rt->hd_world_mipmap_count; ++i) {
        if (rt->hd_world_mipmap_names[i] != name) continue;
        rt->hd_world_mipmap_names[i] = rt->hd_world_mipmap_names[--rt->hd_world_mipmap_count];
        break;
    }
}

static GLint hd_keep_world_mipmaps(const Runtime *rt, GLenum target, GLenum parameter, GLint value) {
    if (target != GL_TEXTURE_2D ||
        (parameter != GL_TEXTURE_MIN_FILTER && parameter != GL_TEXTURE_MAG_FILTER) ||
        (value != GL_LINEAR && value != GL_NEAREST)) return value;
    GLint name = rt->hd_texture0;
    if (rt->graphics.active_texture > GL_TEXTURE0) glGetIntegerv(GL_TEXTURE_BINDING_2D, &name);
#ifdef IFUSE_HD_MODERN
    if (name && (GLuint)name == rt->graphics.hd_course_flame) value = GL_LINEAR;
#endif
    if (parameter != GL_TEXTURE_MIN_FILTER || value != GL_LINEAR) return value;
    for (unsigned i = 0; name && i < rt->hd_world_mipmap_count; ++i)
        if ((GLuint)name == rt->hd_world_mipmap_names[i]) return GL_LINEAR_MIPMAP_LINEAR;
    return value;
}

static void hd_world_sampler(Runtime *rt, uint32_t offset, uint32_t width, uint32_t height, bool premipped) {
    if (!hd_world_texture(offset) || (!rt->hd_mipmaps && rt->hd_anisotropy <= 1)) return;
    if (!width || !height || (width & (width - 1u)) || (height & (height - 1u))) return;
    const char *extensions = (const char *)glGetString(GL_EXTENSIONS);
    GLint min_filter = 0, mag_filter = 0, name = 0, wrap_s = 0, wrap_t = 0;
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &name);
    glGetTexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, &min_filter);
    if (glGetError() != GL_NO_ERROR) return;
    GLenum mip_error = GL_NO_ERROR;
    bool mip_active = false;
    if (rt->hd_mipmaps && (premipped || extension_supported(extensions, "GL_OES_framebuffer_object")) &&
        (min_filter == GL_LINEAR || min_filter == GL_NEAREST ||
         (min_filter >= GL_NEAREST_MIPMAP_NEAREST && min_filter <= GL_LINEAR_MIPMAP_LINEAR))) {
        PFNGLGENERATEMIPMAPOESPROC generate = premipped ? NULL :
            (PFNGLGENERATEMIPMAPOESPROC)eglGetProcAddress("glGenerateMipmapOES");
        if (premipped || generate) {
            if (generate) {
                generate(GL_TEXTURE_2D);
                mip_error = glGetError();
            }
            if (!mip_error) {
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER,
                                min_filter == GL_NEAREST ? GL_NEAREST_MIPMAP_NEAREST : GL_LINEAR_MIPMAP_LINEAR);
                mip_error = glGetError();
                mip_active = mip_error == GL_NO_ERROR;
                if (!mip_active) {
                    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, min_filter);
                    (void)glGetError();
                }
            }
        }
    }
    const HdAnisotropy anisotropy = rt->hd_aniso_rejected ? (HdAnisotropy){1.f, GL_INVALID_ENUM, 0} :
        hd_verify_anisotropy(extensions, rt->hd_anisotropy);
    rt->hd_aniso_rejected |= anisotropy.error == GL_INVALID_ENUM;
    glGetTexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, &min_filter);
    glGetTexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, &mag_filter);
    glGetTexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, &wrap_s);
    glGetTexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, &wrap_t);
    const GLenum verify_error = glGetError();
    if (name && mip_active && verify_error == GL_NO_ERROR &&
        (min_filter == GL_LINEAR_MIPMAP_LINEAR || min_filter == GL_NEAREST_MIPMAP_NEAREST) &&
        rt->hd_world_mipmap_count < sizeof rt->hd_world_mipmap_names / sizeof *rt->hd_world_mipmap_names)
        rt->hd_world_mipmap_names[rt->hd_world_mipmap_count++] = (GLuint)name;
    __android_log_print(ANDROID_LOG_INFO, TAG,
                        "HD world sampler offset=%u name=%d raster=%ux%u generated_levels=%u min=%04x mag=%04x wrap=%04x,%04x mip_error=%04x aniso=%g aniso_error=%04x verify=%04x requested=%u method=%u",
                        offset, name, width, height, mip_active ? 32u - (unsigned)__builtin_clz(width > height ? width : height) : 0u,
                        min_filter, mag_filter, wrap_s, wrap_t, mip_error, anisotropy.value, anisotropy.error, verify_error,
                        rt->hd_anisotropy, anisotropy.method);
}
static int hd_font_slot(uint32_t seek, uint32_t height) {
    switch (seek) {
        case 263230: return 0; // font1
        case 270524: return height == 32 ? 2 : 1; // font2, two pages
        case 4442576: return 3; // fonttimer
        case 3433005: return 4; // Candy Randy 12
        case 3539289: return 5; // Candy Randy 18
        case 5473301: return 6; // Candy Randy 24
        default: return -1;
    }
}

static void hd_trace_upload(Runtime *rt, const char *source, GLenum format, GLenum type,
                            unsigned width, unsigned height, const uint8_t *bytes, size_t length) {
    if (!rt->hd_upload_trace || !bytes || !length) return;
    const int64_t seek = rt->hd_last_vfs_seek;
    __android_log_print(ANDROID_LOG_INFO, TAG,
        "HD upload actual source=%s seek=%lld format=%04x type=%04x size=%ux%u bytes=%zu fnv1a=%08x",
        source, (long long)seek, format, type, width, height, length, surface_digest(bytes, length));
    const uint32_t selections[] = {263230, 3539289, 2573271, 1277361};
    for (unsigned i = 0; i < sizeof selections / sizeof *selections; ++i) {
        if (seek != selections[i] || (rt->hd_upload_dumped & (1u << i))) continue;
        char path[512];
        const int size = snprintf(path, sizeof path, "%s/hd-upload-%u.bin", rt->activity->internalDataPath, selections[i]);
        if (size < 0 || (size_t)size >= sizeof path) return;
        FILE *file = fopen(path, "wb");
        if (!file) return;
        const bool complete = fwrite(bytes, 1, length, file) == length;
        if (fclose(file) == 0 && complete) rt->hd_upload_dumped |= 1u << i;
        else unlink(path);
        return;
    }
}

/* Private diagnostic pack: exact GPU input bytes avoid 32-bit hash collisions.
 * Header: magic and eight little-endian u32 values followed by original bytes
 * and tightly packed RGBA8. Only a complete level-zero image is admitted. */
#include "hd_transfer_digest.h"

#ifdef IFUSE_HD_MODERN
static bool hd_atc_record(Runtime *rt, const uint32_t h[8], const uint8_t *rgba, size_t len, unsigned scale) {
    const char *root = hd_pack_root(rt, h[0] == 2723587u);
    if (!root || !hd_atc_supported(&rt->graphics) || hd_font_slot(h[0], h[2]) >= 0 || h[0] == 1277361u)
        return false;
    HdSha256 hash;
    uint8_t digest[32];
    char hex[65], path[1024];
    static const char alphabet[] = "0123456789abcdef";
    hd_sha_init(&hash);
    hd_sha_update(&hash, rgba, len);
    hd_sha_finish(&hash, digest);
    for (unsigned i = 0; i < sizeof digest; ++i) {
        hex[2 * i] = alphabet[digest[i] >> 4];
        hex[2 * i + 1] = alphabet[digest[i] & 15];
    }
    hex[64] = '\0';
    const int n = snprintf(path, sizeof path, "%s/hd-atc/%s.ktx", root, hex);
    return n > 0 && (size_t)n < sizeof path &&
        hd_atc_file(&rt->graphics, path, h[6]*scale, h[7]*scale, rt->hd_mipmaps && hd_world_texture(h[0]));
}
#endif
#include "hd_original_clock.h"
static bool hd_menu_foliage(uint32_t offset) {
    return offset == 231494u || offset == 2539251u;
}

static bool hd_menu_material(uint32_t offset) {
    return hd_menu_foliage(offset) || offset == 3669553u || offset == 3516587u || offset == 236313u;
}

static bool hd_course_pickup(uint32_t offset) {
    return offset == 2479388u || offset == 2887711u || offset == 2932910u ||
           offset == 3541851u || offset == 3566148u || offset == 5167934u ||
           offset == 5190760u || offset == 5480905u || offset == 6833280u;
}

// data/levels/{adven,fairy,solar,egypt}/{1,2,3}.png, in VFS order.
static const struct { uint32_t offset, digest; } hd_minimap_records[] = {
    {284028, 0x6374f6d1}, {376055, 0x6efc5601}, {502851, 0x80facaad},
    {1280096, 0xbb1823a1}, {1407014, 0x919630d1}, {1500631, 0xb2555331},
    {2897003, 0xbb66ff6d}, {2940512, 0x7d4d152d}, {3104446, 0xc3e6d581},
    {3781278, 0xd54dac21}, {3874385, 0x5ffbd88d}, {4020962, 0x8f593a29},
};

#ifdef IFUSE_HD_MODEL_DIAGNOSTICS
static bool hd_diagnostic_texture(const Runtime *rt, uint32_t offset, unsigned height) {
    if (rt->hd_diagnostic_mask == HD_DIAG_ALL || hd_font_slot(offset, height) >= 0 || offset == 1277361u) return true;
    for (unsigned i = 0; i < sizeof hd_minimap_records / sizeof *hd_minimap_records; ++i)
        if (hd_minimap_records[i].offset == offset) return true;
    return (rt->hd_diagnostic_mask & (hd_course_pickup(offset) ? HD_DIAG_OBJECT : HD_DIAG_WORLD)) != 0;
}
#endif

static bool hd_solar_asteroid_texture(uint32_t offset) {
    return offset == 5167123u || offset == 2553207u;
}

enum { HD_START_LIGHTS_SEEK = 2804298, HD_WOOD_BRIDGE_SEEK = 276628, HD_LARGE_PLANKS_SEEK = 3489807,
       HD_ADVEN_DECK_SEEK = 1273639 };

// iFuse 1.7.7. Classify the caller of a group, including nested font and frame draws.
static DisplayControlOffset adaptive_offset(const Graphics *g, unsigned control);

// Logical landscape coordinates. Hor+ already centers the original canvas.
static DisplayControlOffset tutorial_offset(Runtime *rt, const uint32_t r[16], unsigned count) {
    Graphics *g = &rt->graphics;
    const DisplayControlOffset zero = {0};
    if (g->drawable_height <= g->height || !g->presentation.landscape || !g->view_width || g->hud_shift)
        return zero;
    const unsigned lr = r[14] & ~1u;
    if (lr != 0x67b02 && lr != 0x67974) return zero;
    const int center = (g->hud_margin_left - g->hud_margin_right) / 2;
    uint32_t fp = r[7];
    for (unsigned depth = 0; depth < 6 && fp && !(fp & 3u); ++depth) {
        const uint32_t *f = guest_memory(rt, fp, 8);
        if (!f) break;
        switch (f[1] & ~1u) {
        case 0x2573c: {
            // The final Blit is shared with steering hints. Only the item
            // branch saves the icon origin in r5 and uses icon state 4 or 5.
            const uint32_t *saved = fp >= 12 ? guest_memory(rt, fp - 12, 8) : NULL;
            if (!saved || saved[1] != (unsigned)(g->height - 66)) return zero;
            const uint32_t *t = guest_memory(rt, saved[0], 0x6f4);
            if (!t || (saved[0] & 3u) || t[0] != 0x8c1d8 || (t[0x6f0/4] != 4 && t[0x6f0/4] != 5)) return zero;
            return adaptive_offset(g, DISPLAY_BOTTOM_ITEM);
        }
        case 0x25ab8: // renderInfoText, including window and glyphs
        case 0x251b8: // renderAkuAkuMask
            // DrawCrashWindow uses a 244-wide window at (width - 240)/2.
            return (DisplayControlOffset){center - 2, 0};
        case 0x25218: { // DrawAkuAku2D from renderQuickMessage. Saved r10 is GETutorial.
            const uint32_t *saved = fp >= 20 ? guest_memory(rt, fp - 20, 4) : NULL;
            const uint32_t *t = saved ? guest_memory(rt, *saved, 0x6d4) : NULL;
            if (!t || (saved[0] & 3u) || t[0] != 0x8c1d8) return zero;
            if (g->hint_frame != g->presentation_count || !g->hint_id) {
                // The mask precedes the text. Measure a new localized message
                // offscreen for one frame, then move all its lines together.
                const uint32_t id = t[0x6d0/4] + 1;
                g->hint_right = g->hint_id == id ?
                    (g->hint_extent ? g->hint_extent : g->height - (g->height / 4 - 64)) : 0;
                g->hint_extent = 0;
                g->hint_id = id;
                g->hint_frame = g->presentation_count;
            }
            // fall through
        }
        case 0x252f4: {
            if (g->hint_frame != g->presentation_count || !g->hint_id) return zero;
            if ((f[1] & ~1u) == 0x252f4 && count && count <= 256 &&
                g->vertices.type == GL_FIXED && g->vertices.components == 2 && g->vertices.stride == 16) {
                // PFNT places landscape X in the first Q16 clip coordinate.
                const int32_t *v = guest_readable_memory(rt, g->vertices.address, count * 16);
                for (unsigned i = 0; v && i < count; ++i) {
                    if (v[4*i] < -65536 || v[4*i] > 65536) continue;
                    const int x = ((v[4*i] + 65536) * g->height + 65536) / 131072;
                    if (x > g->hint_extent) g->hint_extent = x;
                }
            }
            const int left = g->height / 4 - 64;
            const int dx = g->hint_right ? center + (g->height - left - g->hint_right) / 2 : g->drawable_height;
            return (DisplayControlOffset){dx, 0};
        }

        }
        if (f[0] <= fp || f[0] - fp > 16384) break;
        fp = f[0];
    }
    return zero;
}


// The guest uses r7 as frame pointer. Only inspect validated ascending frames.
static int story_anchor(Runtime *rt, const uint32_t r[16]) {
    Graphics *g = &rt->graphics;
    if (g->drawable_height <= g->height || !g->presentation.landscape || !g->view_width || g->hud_shift) return 0;
    const unsigned lr = r[14] & ~1u;
    if (!(lr == 0x67b02 && r[0] == GL_TRIANGLE_FAN && !r[1] && r[2] == 4) &&
        !(lr == 0x67974 && r[2] == GL_UNSIGNED_BYTE)) return 0;
    bool column = false, lap = false, right = false, confirm = false;
    DisplayControlBounds box = {0};
    uint32_t fp = r[7];
    for (unsigned depth = 0; depth < 9 && fp && !(fp & 3u); ++depth) {
        const uint32_t *f = guest_memory(rt, fp, 8);
        if (!f) return 0;
        switch (f[1] & ~1u) {
        case 0x1c240: case 0x1c290: case 0x1c2e0: case 0x1c330: case 0x1c380: case 0x1c3d0:
            column = true; break;
        case 0x2190c: case 0x20444: case 0x2036c:
            if (!column) return 0; // rank has its own anchor
            box = (DisplayControlBounds){0, 52, 56, 276}; break;
        case 0x20730: case 0x20760: right = true; // fall through
        case 0x206c0: case 0x206ec:
            box = (DisplayControlBounds){0, 0, 70, 100}; break;
        case 0x218d8: case 0x21940: case 0x20348:
            box = (DisplayControlBounds){0, 222, 80, 272}; break;
        case 0x1c780: case 0x1c81c: lap = true; break;
        case 0x219a0:
            if (!lap) return 0;
            right = true; box = display_lap_group(); break;
        case 0x25aec: // GETutorial::render after GameEngine::renderOkButton
        case 0x20a28:
            right = confirm = true; box = (DisplayControlBounds){0, 276, 48, 320}; break;
        }
        if (box.right) break;
        if (f[0] <= fp || f[0] - fp > 16384) return 0;
        fp = f[0];
    }
    if (!box.right) return 0;
    const int inset = g->hud_cutout_count < 0 ? (right ? g->hud_margin_right : g->hud_margin_left) :
        display_hud_edge_margin(g->presentation, g->surface_width, g->surface_height, g->width,
            right ? g->surface_insets.right : g->surface_insets.left, g->hud_cutouts, g->hud_cutout_count, box, right);
    const int padding = (g->width + 63) / 64;
    const int delta = (g->drawable_height - g->height) / 2 - (inset > padding ? inset : padding);
    // GEStory::render calls renderLap before renderPlayerPickup. GECup returns elsewhere.
    if (lap && right && !confirm)
        g->story_lap_left = g->height + (delta > 0 ? delta : 0) - box.right;
    if (delta <= 0) return 0;
    if (confirm) {
        const int edge = g->height + delta;
        g->pending_confirm_bounds = (DisplayControlBounds){edge - box.right, box.top, edge, box.bottom};
        g->pending_confirm_offset = delta;
    }
    return right ? -delta : delta;
}

static bool story_material(uint32_t seek) {
    switch (seek) {
    case 1277361: case 1936055: case 2753309: case 3395221:
    case 2625144: case 5167934: case 270524: case 4442576: return true;
    default: return false;
    }
}


static bool hd_try_record(Runtime *rt, bool compressed, const uint32_t *r,
                          const uint32_t *args, const uint8_t *pixels, size_t length,
                          const uint8_t *buf, size_t size, bool external) {
    uint32_t h[8];
    const bool digest_record = external && buf && size >= 68 && !memcmp(buf, "HD03", 4);
    const size_t rgba_offset = digest_record ? 68u : 36u + length;
    bool ok = buf && size >= 36 && (digest_record || !memcmp(buf, "HD01", 4));
    if (ok) memcpy(h, buf + 4, sizeof h);
    if (ok) {
        uint64_t rgba_len = (uint64_t)h[6] * h[7] * 4;
        ok = r[0] == GL_TEXTURE_2D && r[1] == 0 && args[1] == 0 &&
             h[0] == (uint32_t)rt->hd_last_vfs_seek && h[1] == r[3] && h[2] == args[0] &&
             h[3] == r[2] && h[4] == (uint32_t)compressed && h[5] == length &&
             h[1] <= INT32_MAX / 4u && h[2] <= INT32_MAX / 4u &&
             h[1] > 0 && h[2] > 0 && h[6] > 0 && h[7] > 0 && h[6] <= 4096 && h[7] <= 4096 &&
             rgba_len <= 64u * 1024u * 1024u && (uint64_t)size == rgba_offset + rgba_len;
        if (ok && external) {
            const unsigned scale = h[6] / h[1];
            const bool menu = rt->hd_menu_track && hd_menu_material(h[0]);
            const uint32_t scene = rt->hd_scene_vfs_offset;
            const bool scoped_cutout = (h[0] == 2554029u && scene == 4021681u) ||
                (h[0] == 6134547u && scene == 1501489u) ||
                (h[0] == 276628u && (scene == 3874980u || scene == 376645u));
            const bool scoped_solar = h[0] == 3373452u && scene == 2897304u;
            const bool bridge = digest_record && h[0] == HD_WOOD_BRIDGE_SEEK;
            const bool cutout = hd_cutout_texture(h[0]) || (menu && hd_menu_foliage(h[0])) || scoped_cutout || bridge;
            const bool pickup = hd_course_pickup(h[0]) || h[0] == 2723587u;
            const bool solar_atlas = digest_record && hd_solar_asteroid_texture(h[0]) &&
                h[1] == 64 && h[2] == 32 && h[6] == 2048 && h[7] == 1024;
            const bool large_planks = digest_record && h[0] == HD_LARGE_PLANKS_SEEK &&
                h[1] == 64 && h[2] == 64 && h[6] == 2048 && h[7] == 2048;
            const bool start_lights = digest_record && h[0] == HD_START_LIGHTS_SEEK && !compressed &&
                h[1] == 256 && h[2] == 32 && h[6] == 1024 && h[7] == 128 &&
                h[3] == GL_RGBA && args[3] == GL_UNSIGNED_SHORT_5_5_5_1;
            const bool story = digest_record && scale == 4 && story_material(h[0]);
            ok = (story || hd_world_texture(h[0]) || cutout || menu || pickup || scoped_solar || start_lights) &&
                 (scale == 2 || scale == 4 || scale == 8 || scale == 16 || solar_atlas || large_planks) &&
                 h[6] == h[1] * scale && h[7] == h[2] * scale &&
                 !(h[6] & (h[6] - 1u)) && !(h[7] & (h[7] - 1u));
            const bool flame = digest_record && h[0] == HD_COURSE_FLAME_SEEK && h[1] == 64 && h[2] == 32;
            bool transparent = false, opaque = false;
            for (size_t i = rgba_offset + 3; ok && !story && !pickup && !flame && !start_lights && i < size; i += 4) {
                opaque |= buf[i] == 255;
                transparent |= buf[i] == 0;
                ok = buf[i] == 255 || (cutout && buf[i] == 0);
            }
            if (cutout && !flame && (!transparent || !opaque)) ok = false;
        } else if (ok) ok = h[6] == h[1] * 4u && h[7] == h[2] * 4u;
        if (ok && !compressed) {
            ok = (r[2] == GL_RGBA && args[2] == GL_RGBA && args[3] == GL_UNSIGNED_SHORT_5_5_5_1) ||
                 (r[2] == GL_RGBA && args[2] == GL_RGBA && args[3] == GL_UNSIGNED_SHORT_4_4_4_4) ||
                 (r[2] == GL_RGB && args[2] == GL_RGB && args[3] == GL_UNSIGNED_SHORT_5_6_5) ||
                 (r[2] == GL_LUMINANCE_ALPHA && args[2] == GL_LUMINANCE_ALPHA && args[3] == GL_UNSIGNED_BYTE);
        }
        if (ok && compressed && r[2] != 0x8b92 && r[2] != 0x8b94 && r[2] != 0x8b97 && r[2] != 0x8b99) ok = false;
        if (ok && digest_record) {
            uint8_t digest[32];
            hd_transfer_digest(h, pixels, length, digest);
            ok = !memcmp(buf + 36, digest, sizeof digest);
        } else if (ok && compressed && (r[2] == 0x8b92 || r[2] == 0x8b94) && length == 32u + ((uint64_t)r[3] * args[0] + 1u) / 2u) {
            const uint8_t *expected = buf + 36;
            ok = !memcmp(expected + 32, pixels + 32, length - 32);
            bool used[16] = {false};
            for (size_t i = 32; i < length; ++i) {
                used[pixels[i] >> 4] = true;
                used[pixels[i] & 15] = true;
            }
            for (size_t i = 0; ok && i < 16; ++i)
                if (used[i] && memcmp(expected + 2*i, pixels + 2*i, 2)) ok = false;
        } else if (ok && compressed && (r[2] == 0x8b97 || r[2] == 0x8b99) && length == 512u + (uint64_t)r[3] * args[0]) {
            const uint8_t *expected = buf + 36;
            ok = !memcmp(expected + 512, pixels + 512, length - 512);
            bool used[256] = {false};
            for (size_t i = 512; i < length; ++i) used[pixels[i]] = true;
            for (size_t i = 0; ok && i < 256; ++i)
                if (used[i] && memcmp(expected + 2*i, pixels + 2*i, 2)) ok = false;
        } else if (ok) ok = !memcmp(buf + 36, pixels, length);
    }
    if (ok) {
        GLint maximum = 0;
        glGetIntegerv(GL_MAX_TEXTURE_SIZE, &maximum);
        ok = maximum > 0 && h[6] <= (uint32_t)maximum && h[7] <= (uint32_t)maximum;
        if (ok) {
            bool atc = false;
#ifdef IFUSE_HD_MODERN
            if (digest_record && rt->hd_managed_packs && h[0] != HD_START_LIGHTS_SEEK) {
                const bool full_deck = rt->hd_adven_deck_upload && h[0] == HD_ADVEN_DECK_SEEK &&
                    h[6] == 1024 && h[7] == 1024;
                atc = hd_atc_record(rt, h, buf + rgba_offset, size - rgba_offset, full_deck ? 2 : 1);
            }
#endif
            if (!atc)
                glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, (GLsizei)h[6], (GLsizei)h[7], 0,
                             GL_RGBA, GL_UNSIGNED_BYTE, buf + rgba_offset);
            GLenum error = glGetError();
            ok = error == GL_NO_ERROR;
            if (ok) {
                if (!atc)
                    hd_trace_upload(rt, external ? "external" : "pack", GL_RGBA, GL_UNSIGNED_BYTE,
                                    h[6], h[7], buf + rgba_offset, size - rgba_offset);
                hd_world_sampler(rt, h[0], h[6], h[7], atc);
#ifdef IFUSE_HD_MODERN
                if (digest_record && h[0] == HD_COURSE_FLAME_SEEK && rt->graphics.active_texture <= GL_TEXTURE0) {
                    rt->graphics.hd_course_flame = rt->hd_texture0;
                    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
                    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER,
                                    hd_keep_world_mipmaps(rt, GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR));
                    __android_log_print(ANDROID_LOG_INFO, TAG, "HD course flames atlas=%ux%u phases=4 format=%s",
                                        h[6], h[7], atc ? "ATC" : "RGBA8");
                }
#endif
                const int slot = hd_font_slot(h[0], h[2]);
                if (slot >= 0 && (!rt->graphics.active_texture || rt->graphics.active_texture == GL_TEXTURE0)) {
                    rt->hd_font_textures[slot] = rt->hd_texture0;
                    rt->hd_font_draw_logged &= ~(1u << slot);
                }
                if ((h[0] == 2753309u || h[0] == 1936055u) && rt->graphics.active_texture <= GL_TEXTURE0)
                    rt->hd_story_soft[h[0] == 1936055u] = rt->hd_texture0;
                if (h[0] == 1277361u && (!rt->graphics.active_texture || rt->graphics.active_texture == GL_TEXTURE0)) {
                    rt->hd_hud_icons = rt->hd_texture0;
                    rt->hd_icon_draw_logged = 0;
                }
                if (digest_record && h[0] == HD_START_LIGHTS_SEEK && rt->graphics.active_texture <= GL_TEXTURE0) {
                    rt->hd_start_lights_texture = rt->hd_texture0;
                    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
                    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
                    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
                    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
                }
                if (slot >= 0 || h[0] == 1277361u)
                    __android_log_print(ANDROID_LOG_INFO, TAG,
                        "HD HUD upload seek=%u slot=%d name=%u source=%08x rgba8=%08x level=0 size=%ux%u",
                        h[0], slot, rt->hd_texture0, surface_digest(pixels, length),
                        surface_digest(buf + rgba_offset, size - rgba_offset), h[6], h[7]);
            }
            __android_log_print(ok ? ANDROID_LOG_INFO : ANDROID_LOG_ERROR, TAG,
                                "HD replacement seek=%u %ux%u -> %ux%u error=%04x",
                                h[0], h[1], h[2], h[6], h[7], error);
        }
    }
    return ok;
}

#ifdef IFUSE_HD_MODERN
static bool hd_course_art_offset(uint32_t offset) {
    switch (offset) {
    case 14260u: case 236313u: case 276628u: case 2213881u: case 2216557u: case 2276750u:
    case 2536814u: case 2549484u: case 2551546u: case 2573271u: case 2582310u:
    case 2691392u: case 2798811u: case 3383373u: case 3434402u: case 3565058u:
    case 3567654u: case 3577475u: case 3608898u: case 3609701u: case 3668497u:
    case 3694082u: case 3727392u: case 4137446u: case 4911741u: case 5241443u:
    case 5477488u: case 5687856u: case 6132374u: case 6401810u:
        return true;
    default:
        return hd_course_pickup(offset);
    }
}

static bool hd_border_art_offset(uint32_t offset) {
    switch (offset) {
    case 276628u: case 1262244u:
    case 2213881u: case 2216557u: case 2275371u: case 2276750u: case 2473728u:
    case 2536814u: case 2549484u: case 2551546u: case 2554029u: case 2573271u: case 2582310u: case 2682681u:
    case 2676304u: case 2691392u: case 2737805u: case 2754817u: case 2798811u: case 2862013u: case 3291644u:
    case 3371559u: case 3373452u: case 3383373u: case 3410054u: case 3434402u:
    case 3565058u: case 3567654u: case 3577475u: case 3608898u: case 3609701u: case 3668497u:
    case 4138896u: case 5208200u: case 5241443u: case 5477867u: case 6132374u: case 6134547u:
        return true;
    default: return false;
    }
}

static bool hd_course_art_file(Runtime *rt, bool compressed, const uint32_t *r, const uint32_t *args,
                               const uint8_t *pixels, size_t length, const char *key) {
    char path[768];
    const char *root = hd_pack_root(rt, false);
    const int n = root ? snprintf(path, sizeof path, "%s/hd-course-art/%s", root, key) : -1;
    const uint32_t offset = (uint32_t)rt->hd_last_vfs_seek;
    size_t max_bytes = 4u * 1024u * 1024u;
    if (offset == 1936055u) max_bytes = 68u + 2048u * 512u * 4u;
    else if (offset == HD_LARGE_PLANKS_SEEK) max_bytes = 68u + 2048u * 2048u * 4u;
    else if (offset == HD_WOOD_BRIDGE_SEEK || (offset == HD_ADVEN_DECK_SEEK && rt->hd_adven_deck_upload))
        max_bytes = 68u + 1024u * 1024u * 4u;
    else if (hd_solar_asteroid_texture(offset)) max_bytes = 68u + 2048u * 1024u * 4u;
    bool replaced = false;
    FILE *input = n > 0 && (size_t)n < sizeof path ? fopen(path, "rb") : NULL;
    if (input) {
        struct stat info;
        if (!fstat(fileno(input), &info) && S_ISREG(info.st_mode) && info.st_size >= 68 && (uint64_t)info.st_size <= max_bytes) {
            const size_t bytes = (size_t)info.st_size;
            uint8_t *data = malloc(bytes);
            if (data && fread(data, 1, bytes, input) == bytes)
                replaced = hd_try_record(rt, compressed, r, args, pixels, length, data, bytes, true);
            free(data);
        }
        fclose(input);
    }
    if (!replaced && !rt->hd_managed_packs) {
        snprintf(path, sizeof path, "hd/course-art/%s", key);
        AAsset *asset = AAssetManager_open(rt->activity->assetManager, path, AASSET_MODE_BUFFER);
        if (asset) {
            const off_t bytes = AAsset_getLength(asset);
            if (bytes >= 68 && bytes <= 4*1024*1024)
                replaced = hd_try_record(rt, compressed, r, args, pixels, length, AAsset_getBuffer(asset), (size_t)bytes, true);
            AAsset_close(asset);
        }
    }
    return replaced;
}

static void hd_adventure_deck_load(Runtime *rt, bool compressed, const uint32_t *r, const uint32_t *args,
                                   const uint8_t *pixels, size_t length, const char *key) {
    if (!rt->hd_texture0 || !compressed || (r[2] != 0x8b92 && r[2] != 0x8b94) || !rt->hd_managed_packs ||
        rt->graphics.active_texture > GL_TEXTURE0) return;
    const unsigned slot = r[2] == 0x8b94;
    const GLuint original = rt->hd_texture0;
    if (rt->hd_adven_deck_source[slot] == original) return;
    GLuint replacement = 0;
    glGenTextures(1, &replacement);
    if (!replacement) return;
    glBindTexture(GL_TEXTURE_2D, replacement);
    rt->hd_texture0 = replacement;
    char scoped[128];
    snprintf(scoped, sizeof scoped, "376645-%s", key);
    rt->hd_adven_deck_upload = true;
    bool loaded = hd_course_art_file(rt, compressed, r, args, pixels, length, scoped);
    rt->hd_adven_deck_upload = false;
    if (loaded) {
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER,
                        hd_keep_world_mipmaps(rt, GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR));
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
        loaded = glGetError() == GL_NO_ERROR;
    }
    glBindTexture(GL_TEXTURE_2D, original);
    rt->hd_texture0 = original;
    if (!loaded) {
        hd_forget_world_sampler(rt, replacement);
        glDeleteTextures(1, &replacement);
        return;
    }
    hd_forget_world_sampler(rt, rt->hd_adven_deck_texture[slot]);
    if (rt->hd_adven_deck_texture[slot]) glDeleteTextures(1, &rt->hd_adven_deck_texture[slot]);
    rt->hd_adven_deck_source[slot] = original;
    rt->hd_adven_deck_texture[slot] = replacement;
}

static bool hd_course_art(Runtime *rt, bool compressed, const uint32_t *r,
                          const uint32_t *args, const uint8_t *pixels, size_t length) {
    const uint32_t offset = (uint32_t)rt->hd_last_vfs_seek;
    const bool course = story_material(offset) || hd_course_art_offset(offset) || (!rt->hd_menu_track && hd_course_detail(offset));
    const bool border = rt->hd_scene_vfs_offset && hd_border_art_offset(offset);
    if ((!course && !border) || length > UINT32_MAX) return false;
    const uint32_t header[8] = {offset, r[3], args[0], r[2], compressed, (uint32_t)length, 0, 0};
    uint8_t digest[32];
    hd_transfer_digest(header, pixels, length, digest);
    char key[102];
    const int count = snprintf(key, sizeof key, "%u-%04x-%u-%u-%u-%02x%02x%02x%02x.hd03",
                               offset, r[2], r[3], args[0], compressed,
                               digest[0], digest[1], digest[2], digest[3]);
    if (count < 0 || (size_t)count >= sizeof key) return false;
    if (offset == HD_ADVEN_DECK_SEEK && rt->hd_scene_vfs_offset == 376645u)
        hd_adventure_deck_load(rt, compressed, r, args, pixels, length, key);
    if (border) {
        char scoped[128];
        snprintf(scoped, sizeof scoped, "%u-%s", rt->hd_scene_vfs_offset, key);
        if (hd_course_art_file(rt, compressed, r, args, pixels, length, scoped)) {
            if (rt->hd_scene_vfs_offset == 1501489u && offset == 6134547u &&
                rt->graphics.active_texture <= GL_TEXTURE0)
                rt->graphics.hd_fairy_rail_texture = rt->hd_texture0;
            __android_log_print(ANDROID_LOG_INFO, TAG, "HD border art scene=%u transfer=%s", rt->hd_scene_vfs_offset, key);
            return true;
        }
    }
    const bool replaced = course && hd_course_art_file(rt, compressed, r, args, pixels, length, key);
    if (replaced) __android_log_print(ANDROID_LOG_INFO, TAG, "HD course art offset=%u transfer=%s", offset, key);
    return replaced;
}

static bool hd_external_world(Runtime *rt, bool compressed, const uint32_t *r,
                              const uint32_t *args, const uint8_t *pixels, size_t length) {
    const uint32_t offset = (uint32_t)rt->hd_last_vfs_seek;
    const bool menu = rt->hd_menu_track && hd_menu_material(offset);
    if (!menu && !hd_world_texture(offset) && !hd_cutout_texture(offset) && offset != HD_START_LIGHTS_SEEK) return false;
    char path[512];
    const bool egypt1 = rt->hd_egypt1_track && (offset == 3434402u || offset == 5241443u);
    const bool adven1 = rt->hd_adven1_track && offset == 6132374u;
    const char *root = hd_pack_root(rt, false);
    if (!root) return false;
    const int size = menu
        ? snprintf(path, sizeof path, "%s/hd-world/menu/%u.hd03", root, offset)
        : egypt1
        ? snprintf(path, sizeof path, "%s/hd-world/egypt1/%u.hd03", root, offset)
        : adven1 ? snprintf(path, sizeof path, "%s/hd-world/adven1/%u.hd03", root, offset)
        : snprintf(path, sizeof path, "%s/hd-world/%u.hd03", root, offset);
    if (size < 0 || (size_t)size >= sizeof path) return false;
    FILE *input = fopen(path, "rb");
    if (!input) {
        memcpy(path + size - 4, "hd01", 4);
        input = fopen(path, "rb");
    }
    if (!input) return false;
    bool replaced = false;
    struct stat info;
    if (fstat(fileno(input), &info) == 0 && S_ISREG(info.st_mode) && info.st_size >= 36 &&
        (uint64_t)info.st_size <= 68u + length + 64u * 1024u * 1024u) {
        const size_t bytes = (size_t)info.st_size;
        uint8_t *data = malloc(bytes);
        if (data && fread(data, 1, bytes, input) == bytes && fgetc(input) == EOF)
            replaced = hd_try_record(rt, compressed, r, args, pixels, length, data, bytes, true);
        free(data);
    }
    fclose(input);
    if (menu && replaced)
        __android_log_print(ANDROID_LOG_INFO, TAG, "HD menu ZIP texture offset=%u", offset);
    return replaced;
}

static bool hd_private_shield(Runtime *rt, bool compressed, const uint32_t *r,
                              const uint32_t *args, const uint8_t *pixels, size_t length) {
    if (!rt->hd_managed_packs || !compressed || rt->hd_last_vfs_seek != 2723587 ||
        r[0] != GL_TEXTURE_2D || r[1] != 0 || r[3] != 128 || args[0] != 128) return false;
    Graphics *g = &rt->graphics;
    const char *root = hd_pack_root(rt, true);
    if (!root) return false;
    char path[768];
    const int n = snprintf(path, sizeof path, "%s/hd-effects/shield.hd03", root);
    FILE *file = n > 0 && (size_t)n < sizeof path ? fopen(path, "rb") : NULL;
    if (!file) return false;
    const size_t size = 68 + 512 * 512 * 4;
    uint8_t *data = malloc(size);
    const bool loaded = data && fread(data, 1, size, file) == size && fgetc(file) == EOF &&
        !memcmp(data, "HD03", 4);
    fclose(file);
    if (loaded && !g->hd_shield_model) {
        const int mesh_path = snprintf(path, sizeof path, "%s/hd-effects/shield.nrv", root);
        FILE *mesh = mesh_path > 0 && (size_t)mesh_path < sizeof path ? fopen(path, "rb") : NULL;
        if (mesh) {
            struct stat info;
            if (!fstat(fileno(mesh), &info) && S_ISREG(info.st_mode) && info.st_size >= 52 && info.st_size <= 128*1024) {
                const size_t mesh_size = (size_t)info.st_size;
                uint8_t *record = malloc(mesh_size);
                if (record && fread(record, 1, mesh_size, mesh) == mesh_size) {
                    const float bounds[6] = {-1.f, -1.f, -1.f, 1.f, 1.f, 1.f};
                    g->hd_shield_model = hd_static_model_load(record, mesh_size, data + 36, bounds, &g->hd_shield_draw);
                }
                free(record);
            }
            fclose(mesh);
        }
    }
    const bool replaced = loaded && g->hd_shield_model &&
        hd_try_record(rt, compressed, r, args, pixels, length, data, size, true);
    if (replaced) g->hd_shield_texture = rt->hd_texture0;
    free(data);
    return replaced;
}

static bool hd_draw_private_shield(Runtime *rt) {
    Graphics *g = &rt->graphics;
    const uint32_t *r = rt->guest.r;
    if (!rt->hd_enabled || !g->hd_shield_model || !g->hd_shield_texture || g->hd_shield_texture != rt->hd_texture0 ||
        g->active_texture > GL_TEXTURE0 || r[0] != GL_TRIANGLE_FAN || r[1] != 0 || r[2] != 4 ||
        g->texcoords[0].address != 0x80974u || g->vertices.components != 2 || g->vertices.type != GL_FIXED ||
        g->vertices.stride != 2 * sizeof(GLfixed) || g->matrix_mode != GL_MODELVIEW) return false;
    const GLfixed (*quad)[2] = guest_readable_memory(rt, g->vertices.address, 8 * sizeof(GLfixed));
    const void *uv = guest_readable_memory(rt, g->texcoords[0].address, 8 * sizeof(GLfixed));
    if (!quad || !uv || quad[1][0] <= 0 || quad[1][0] != quad[2][1] ||
        quad[0][0] != -quad[1][0] || quad[0][1] != quad[0][0] ||
        quad[1][1] != quad[0][1] || quad[2][0] != quad[1][0] ||
        quad[3][0] != quad[0][0] || quad[3][1] != quad[2][1]) return false;
    const HdReplacementDraw *draw = &g->hd_shield_draw;
    const uint8_t *vertices = draw->vertices;
    glPushMatrix();
    glScalex(quad[1][0], quad[1][0], quad[1][0]);
    glDepthMask(GL_FALSE);
    glVertexPointer(3, GL_FLOAT, (GLsizei)draw->stride, vertices);
    glTexCoordPointer(2, GL_FLOAT, (GLsizei)draw->stride, vertices + 6 * sizeof(float));
    glDrawElements(GL_TRIANGLES, (GLsizei)draw->index_count, GL_UNSIGNED_SHORT, draw->indices);
    glVertexPointer(2, GL_FIXED, (GLsizei)g->vertices.stride, quad);
    glTexCoordPointer(2, GL_FIXED, (GLsizei)g->texcoords[0].stride, uv);
    glDepthMask(g->depth_write_disabled ? GL_FALSE : GL_TRUE);
    glPopMatrix();
    if (glGetError() != GL_NO_ERROR) return false;
    if (!g->hd_shield_reported) {
        g->hd_shield_reported = true;
        __android_log_print(ANDROID_LOG_INFO, TAG, "HD shield shell triangles=%u", draw->index_count / 3);
    }
    return true;
}
#endif

static bool hd_replace_texture(Runtime *rt, bool compressed, const uint32_t *r,
                               const uint32_t *args, const uint8_t *pixels, size_t length) {
#ifdef IFUSE_HD_MODERN
    if (r[0] == GL_TEXTURE_2D && r[1] == 0 && rt->graphics.active_texture <= GL_TEXTURE0) {
        Graphics *g = &rt->graphics;
        if (g->hd_fairy_rail_texture == rt->hd_texture0) g->hd_fairy_rail_texture = 0;
        if (g->hd_shield_texture == rt->hd_texture0) g->hd_shield_texture = 0;
        for (unsigned i = 0; i < 2; ++i)
            if (g->hd_crate_textures[i] == rt->hd_texture0) g->hd_crate_textures[i] = 0;
        if (pixels && rt->hd_last_vfs_seek == 2887711) g->hd_crate_textures[0] = rt->hd_texture0;
        if (pixels && rt->hd_last_vfs_seek == 5480905) g->hd_crate_textures[1] = rt->hd_texture0;
    }
#endif
    if (rt->hd_enabled && r[0] == GL_TEXTURE_2D && r[1] == 0 &&
        rt->graphics.active_texture <= GL_TEXTURE0) {
        for (unsigned i = 0; i < 2; ++i)
            if (rt->hd_story_soft[i] == rt->hd_texture0) rt->hd_story_soft[i] = 0;
        if (rt->hd_hud_icons == rt->hd_texture0) rt->hd_hud_icons = 0;
        for (unsigned i = 0; i < sizeof rt->hd_font_textures / sizeof *rt->hd_font_textures; ++i)
            if (rt->hd_font_textures[i] == rt->hd_texture0) rt->hd_font_textures[i] = 0;
        if (rt->hd_start_lights_texture == rt->hd_texture0) rt->hd_start_lights_texture = 0;
        if (pixels && hd_cutout_texture((uint32_t)rt->hd_last_vfs_seek)) rt->hd_cutout_name = rt->hd_texture0;
        else if (rt->hd_cutout_name == rt->hd_texture0) rt->hd_cutout_name = 0;
    }
    if (r[0] == GL_TEXTURE_2D && r[1] == 0 && rt->hd_world_mipmap_count) {
        GLint name = rt->hd_texture0;
        if (rt->graphics.active_texture > GL_TEXTURE0) glGetIntegerv(GL_TEXTURE_BINDING_2D, &name);
        hd_forget_world_sampler(rt, (GLuint)name);
    }
    if (!pixels || r[1] != 0) return false;
#ifdef IFUSE_HD_CAPTURE
    /* Record every observed transfer, including distinct representations of
     * one VFS member. The hash is only a filename discriminator: the pack
     * matcher still checks the complete input bytes and used palette. */
    if (rt->hd_last_vfs_seek >= 0 && pixels && length && length <= 8u * 1024u * 1024u) {
        uint32_t digest = 2166136261u;
        for (size_t i = 0; i < length; ++i) digest = (digest ^ pixels[i]) * 16777619u;
        char path[1024];
        int n = snprintf(path, sizeof path, "%s/hd-capture-%u-%08x.bin", rt->activity->internalDataPath,
                         (uint32_t)rt->hd_last_vfs_seek, digest);
        if (n > 0 && (size_t)n < sizeof path) {
            FILE *f = fopen(path, "wb");
            if (f) {
                const uint32_t header[] = {0x50434448u, (uint32_t)rt->hd_last_vfs_seek, r[2], r[3],
                                           args[0], compressed, (uint32_t)length,
                                           compressed ? 0u : args[2], compressed ? 0u : args[3]};
                size_t head = fwrite(header, 1, sizeof header, f);
                size_t written = fwrite(pixels, 1, length, f);
                fclose(f);
                __android_log_print(ANDROID_LOG_INFO, TAG, "HD capture seek=%u format=%04x size=%ux%u bytes=%zu written=%zu header=%zu",
                                    header[1], r[2], r[3], args[0], length, written, head);
            }
        }
    }
#endif
    if (!rt->hd_enabled) return false;
#ifdef IFUSE_HD_MODEL_DIAGNOSTICS
    if (!hd_diagnostic_texture(rt, (uint32_t)rt->hd_last_vfs_seek, args[0])) return false;
#endif
#ifdef IFUSE_HD_MODERN
    if (hd_menu_foliage((uint32_t)rt->hd_last_vfs_seek) && !rt->hd_menu_track) return false;
#endif
#ifdef IFUSE_HD_MODERN
    if (hd_private_shield(rt, compressed, r, args, pixels, length)) return true;
    if (hd_course_art(rt, compressed, r, args, pixels, length)) return true;
    if (hd_external_world(rt, compressed, r, args, pixels, length)) return true;
#endif
    if (rt->hd_managed_packs) return false;
    if (!rt->hd_asset_attempted) {
        rt->hd_asset_attempted = true;
        rt->hd_asset = AAssetManager_open(rt->activity->assetManager, "hd/pack.bin", AASSET_MODE_BUFFER);
        if (rt->hd_asset) {
            if (rt->hd_upload_trace) __android_log_print(ANDROID_LOG_INFO, TAG, "HD pack opened for this session");
            off_t size = AAsset_getLength(rt->hd_asset);
            if (size > 0) {
                rt->hd_pack = AAsset_getBuffer(rt->hd_asset);
                rt->hd_pack_size = (size_t)size;
            }
        }
    }
    const uint8_t *buf = rt->hd_pack;
    size_t asset_size = rt->hd_pack_size;
    bool replaced = false;
    if (buf && asset_size >= 4 && !memcmp(buf, "HD01", 4)) {
        replaced = hd_try_record(rt, compressed, r, args, pixels, length, buf, asset_size, false);
    } else if (buf && asset_size >= 8 && !memcmp(buf, "HD02", 4)) {
        uint32_t count;
        memcpy(&count, buf + 4, sizeof count);
        size_t pos = 8, size = asset_size;
        /* Validate the complete container before touching GL. */
        bool valid = count > 0 && count <= 1024;
        for (uint32_t i = 0; valid && i < count; ++i) {
            uint32_t bytes;
            if (size - pos < 4) { valid = false; break; }
            memcpy(&bytes, buf + pos, 4); pos += 4;
            if (bytes < 36 || bytes > size - pos || memcmp(buf + pos, "HD01", 4)) { valid = false; break; }
            pos += bytes;
        }
        if (valid && pos == size) {
            pos = 8;
            for (uint32_t i = 0; i < count && !replaced; ++i) {
                uint32_t bytes;
                memcpy(&bytes, buf + pos, 4); pos += 4;
                replaced = hd_try_record(rt, compressed, r, args, pixels, length, buf + pos, bytes, false);
                pos += bytes;
            }
        }
    }
    return replaced;
}

static bool hd_minimap_source(Runtime *rt, bool compressed, const uint32_t *r,
                              const uint32_t *args, const uint8_t *pixels, size_t length) {
    if (!rt->hd_enabled || !pixels || compressed || r[1] || r[2] != GL_RGBA ||
        r[3] != 256 || args[0] != 256 || args[1] || args[2] != GL_RGBA ||
        args[3] != GL_UNSIGNED_SHORT_5_5_5_1 || length != 256u * 256u * 2u ||
        !rt->hd_texture0 || (rt->graphics.active_texture && rt->graphics.active_texture != GL_TEXTURE0)) return false;
    for (size_t i = 0; i < sizeof hd_minimap_records / sizeof *hd_minimap_records; ++i)
        if (hd_minimap_records[i].offset == rt->hd_last_vfs_seek)
            return surface_digest(pixels, length) == hd_minimap_records[i].digest;
    return false;
}

static bool hd_upload_original_minimap(Runtime *rt, const uint8_t *pixels) {
    const size_t texels = 256u * 256u;
    uint8_t *rgba = malloc(texels * 4);
    if (!rgba) return false;
    // Keep the binary coverage, but give transparent texels the adjacent
    // white RGB so linear filtering cannot introduce a magenta fringe.
    memset(rgba, 255, texels * 4);
    for (size_t i = 0; i < texels; ++i)
        rgba[i * 4 + 3] = (pixels[i * 2] & 1u) ? 255 : 0;
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 256, 256, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
    const bool uploaded = glGetError() == GL_NO_ERROR;
    if (uploaded) hd_trace_upload(rt, "hd-map", GL_RGBA, GL_UNSIGNED_BYTE, 256, 256, rgba, texels * 4);
    free(rgba);
    return uploaded;
}

static void hd_draw_soft_hud(Runtime *rt, GLenum mode, GLint first, GLsizei count, bool keep_zero_cutoff) {
    RACE_PROFILE_SCOPE(RACE_PROFILE_HUD_SUBMIT);
    Graphics *g = &rt->graphics;
    const bool alpha_test = rt->hd_alpha_test;
    const bool blend = rt->hd_blend_enabled;
    if (alpha_test) {
        if (keep_zero_cutoff) glAlphaFuncx(GL_GREATER, 0);
        else glDisable(GL_ALPHA_TEST);
    }
    if (!blend) glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    COMPARE_DRAW(mode, first, count, 0, NULL, 0);
    glDrawArrays(mode, first, count);
    glBlendFunc(rt->hd_blend_src, rt->hd_blend_dst);
    if (!blend) glDisable(GL_BLEND);
    if (alpha_test) {
        if (keep_zero_cutoff)
            glAlphaFuncx(g->hd_alpha_function ? g->hd_alpha_function : GL_ALWAYS, g->hd_alpha_reference);
        else glEnable(GL_ALPHA_TEST);
    }
}

static void hd_draw_minimap(Runtime *rt, GLenum mode, GLint first, GLsizei count) {
    hd_draw_soft_hud(rt, mode, first, count, false);
    if (!rt->hd_minimap_draw_logged) {
        rt->hd_minimap_draw_logged = true;
        __android_log_print(ANDROID_LOG_INFO, TAG,
            "HD minimap draw framebuffer=%u raster=%dx%d scale=%d original_alpha_test=%d",
            rt->graphics.bound_fbo, rt->graphics.width * drawable_scale(&rt->graphics),
            rt->graphics.drawable_height * drawable_scale(&rt->graphics), drawable_scale(&rt->graphics), rt->hd_alpha_test);
    }
}

static int hd_bound_font(const Runtime *rt) {
    if (!rt->hd_enabled || !rt->hd_texture0) return -1;
    for (unsigned i = 0; i < sizeof rt->hd_font_textures / sizeof *rt->hd_font_textures; ++i)
        if (rt->hd_texture0 == rt->hd_font_textures[i]) return (int)i;
    return -1;
}

static unsigned hd_hud_icon_quad(Runtime *rt) {
    const Graphics *g = &rt->graphics;
    const GuestVertexArray *uv = &g->texcoords[0];
    if (!rt->hd_hud_icons || rt->hd_texture0 != rt->hd_hud_icons ||
        !g->texcoords_enabled[0] || uv->bytes != 8 || uv->stride != 8) return 0;
    const void *data = guest_readable_memory(rt, uv->address, 4u * 8u);
    if (!data) return 0;
    GLfixed corners[4][2];
    memcpy(corners, data, sizeof corners);
    // PSurface3D::Blit emits (left, top), (right, top),
    // (right, bottom), (left, bottom) in Q16.16.
    const GLfixed left = corners[0][0], right = corners[1][0];
    if (corners[2][0] != right || corners[3][0] != left ||
        corners[0][1] != 0 || corners[1][1] != 0 ||
        corners[2][1] != 44 * 1024 || corners[3][1] != 44 * 1024) return 0;
    if (left == 0 && right == 37 * 512) return 4;
    if (right != left + 42 * 512) return 0;
    return left == 40 * 512 ? 1 : left == 84 * 512 ? 2 : 0;
}

enum { HD_COVERAGE_BLENDING = 1, HD_COVERAGE_ALPHA_TEST = 2, HD_COVERAGE_STRAIGHT = 4 };

static unsigned hd_begin_coverage(const Runtime *rt) {
    if (rt->hd_blend_enabled &&
        (rt->hd_blend_src != GL_SRC_ALPHA || rt->hd_blend_dst != GL_ONE_MINUS_SRC_ALPHA)) return 0;
    unsigned state = HD_COVERAGE_STRAIGHT;
    if (rt->hd_alpha_test) {
        glDisable(GL_ALPHA_TEST);
        state |= HD_COVERAGE_ALPHA_TEST;
    }
    if (!rt->hd_blend_enabled) {
        glEnable(GL_BLEND);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        state |= HD_COVERAGE_BLENDING;
    }
    return state;
}

static void hd_end_coverage(const Runtime *rt, unsigned state) {
    if (state & HD_COVERAGE_BLENDING) {
        glBlendFunc(rt->hd_blend_src, rt->hd_blend_dst);
        glDisable(GL_BLEND);
    }
    if (state & HD_COVERAGE_ALPHA_TEST) glEnable(GL_ALPHA_TEST);
}

static void hd_draw_icon(Runtime *rt, unsigned icon) {
    RACE_PROFILE_SCOPE(RACE_PROFILE_HUD_SUBMIT);
    Graphics *g = &rt->graphics;
    const unsigned state = hd_begin_coverage(rt);
    COMPARE_DRAW(GL_TRIANGLE_FAN, 0, 4, 0, NULL, 0);
    glDrawArrays(GL_TRIANGLE_FAN, 0, 4);
    hd_end_coverage(rt, state);
    if (!(rt->hd_icon_draw_logged & icon)) {
        rt->hd_icon_draw_logged |= icon;
        __android_log_print(ANDROID_LOG_INFO, TAG,
            "HD HUD draw icon=%s name=%u framebuffer=%u raster=%dx%d coverage=%d",
            icon == 1 ? "wumpa" : icon == 2 ? "flag" : "clock", rt->hd_texture0, g->bound_fbo, g->width * drawable_scale(g),
            g->drawable_height * drawable_scale(g), !!(state & HD_COVERAGE_STRAIGHT));
    }
}

static void hd_draw_font(Runtime *rt, int slot, GLenum mode, GLsizei count,
                         GLenum type, const void *indices) {
    RACE_PROFILE_SCOPE(RACE_PROFILE_HUD_SUBMIT);
    Graphics *g = &rt->graphics;
    // Preserve additive and other special guest blend modes. On the ordinary
    // path composite straight alpha so fractional coverage is visible.
    const unsigned state = hd_begin_coverage(rt);
    COMPARE_DRAW(mode, 0, count, type, indices, 0);
    glDrawElements(mode, count, type, indices);
    hd_end_coverage(rt, state);
    if (!(rt->hd_font_draw_logged & (1u << slot))) {
        rt->hd_font_draw_logged |= 1u << slot;
        __android_log_print(ANDROID_LOG_INFO, TAG,
            "HD PFNT draw slot=%d name=%u framebuffer=%u raster=%dx%d coverage=%d",
            slot, rt->hd_texture0, g->bound_fbo, g->width * drawable_scale(g),
            g->drawable_height * drawable_scale(g), !!(state & HD_COVERAGE_STRAIGHT));
    }
}

#ifdef IFUSE_HD_MODERN
static void hd_outline_stable_text(Runtime *rt, const uint8_t (*fill)[4], uint32_t vertices,
                                   GLenum mode, GLsizei count, GLenum type, const void *indices) {
    RACE_PROFILE_SCOPE(RACE_PROFILE_HUD_SUBMIT);
    Graphics *g = &rt->graphics;
    if (mode != GL_TRIANGLES) return;
    GLint viewport[4];
    glGetIntegerv(GL_VIEWPORT, viewport);
    if (viewport[2] <= 0 || viewport[3] <= 0) return;
    const unsigned coverage = hd_begin_coverage(rt);
    if (!(coverage & HD_COVERAGE_STRAIGHT)) return;
    GLfloat base[16];
    GLboolean depth_write;
    glGetFloatv(GL_PROJECTION_MATRIX, base);
    glGetBooleanv(GL_DEPTH_WRITEMASK, &depth_write);
    glDepthMask(GL_FALSE);
    uint8_t outline[256][4];
    for (uint32_t i = 0; i < vertices; ++i) {
        const uint8_t dark[] = {48, 24, 9, 255};
        memcpy(outline[i], dark, sizeof dark);
    }
    glColorPointer(4, GL_UNSIGNED_BYTE, 0, outline);
    glMatrixMode(GL_PROJECTION);
    const float width = 2.6f * drawable_scale(g);
    static const float offsets[][2] = {
        {1,0}, {.707f,.707f}, {0,1}, {-.707f,.707f},
        {-1,0}, {-.707f,-.707f}, {0,-1}, {.707f,-.707f},
    };
    for (unsigned step = 0; step < sizeof offsets / sizeof *offsets; ++step) {
        GLfloat projection[16];
        memcpy(projection, base, sizeof projection);
        for (unsigned column = 0; column < 16; column += 4) {
            projection[column] += width * offsets[step][0] * projection[column+3] / viewport[2];
            projection[column+1] += width * offsets[step][1] * projection[column+3] / viewport[3];
        }
        glLoadMatrixf(projection);
        COMPARE_DRAW(mode, 0, count, type, indices, 0);
        glDrawElements(mode, count, type, indices);
    }
    glLoadMatrixf(base);
    glMatrixMode(g->matrix_mode ? g->matrix_mode : GL_MODELVIEW);
    glDepthMask(depth_write);
    glColorPointer(4, GL_UNSIGNED_BYTE, 0, fill);
    hd_end_coverage(rt, coverage);
}
#endif
#endif
#if GUEST_HAS_VFS_PNG_DECODE
static void trace_paletted_upload(unsigned transfer, uint32_t format, uint64_t texels,
                                  const uint8_t *bytes, size_t length) {
    static const unsigned entry_width[] = {3, 4, 2, 2, 2};
    if (format < 0x8b90 || format > 0x8b99) return;
    const bool four_bit = format < 0x8b95;
    const unsigned entries = four_bit ? 16 : 256;
    const unsigned width = entry_width[(format - 0x8b90) % 5];
    const size_t palette_length = entries * width;
    const uint64_t index_length = four_bit ? (texels + 1u) / 2u : texels;
    if (palette_length + index_length != length) return;
    const uint8_t *indices = bytes + palette_length;
    bool used[256] = {false};
    for (uint64_t i = 0; i < texels; ++i) {
        unsigned index = four_bit ? (indices[i / 2] >> ((i & 1u) ? 0 : 4)) & 15u : indices[i];
        used[index] = true;
    }
    uint8_t referenced[256 * 4];
    size_t referenced_length = 0;
    for (unsigned i = 0; i < entries; ++i) {
        if (!used[i]) continue;
        memcpy(referenced + referenced_length, bytes + i * width, width);
        referenced_length += width;
    }
    __android_log_print(ANDROID_LOG_INFO, TAG,
                        "GL original palette transfer=%u indices_fnv1a=%08x used_palette_fnv1a=%08x used_entries=%zu",
                        transfer, surface_digest(indices, (size_t)index_length),
                        surface_digest(referenced, referenced_length), referenced_length / width);
}
#endif

static bool upload_original_texture(Runtime *rt, bool compressed) {
    const uint32_t *r = rt->guest.r;
    uint32_t args[5];
    const size_t arguments = compressed ? 4u : 5u;
    const void *source = guest_memory(rt, r[13], arguments * sizeof args[0]);
    if (!source || r[0] != GL_TEXTURE_2D || r[3] == 0 || r[3] > INT32_MAX)
        return false;
    memcpy(args, source, arguments * sizeof args[0]);
    if (args[0] == 0 || args[0] > INT32_MAX) return false;
    uint64_t length;
    uint32_t address;
    if (compressed) {
        length = args[2];
        address = args[3];
        if (length > INT32_MAX) return false;
    } else {
        unsigned bytes;
        switch (args[3]) {
            case GL_UNSIGNED_SHORT_5_6_5:
            case GL_UNSIGNED_SHORT_4_4_4_4:
            case GL_UNSIGNED_SHORT_5_5_5_1: bytes = 2; break;
            case GL_UNSIGNED_BYTE:
                switch (args[2]) {
                    case GL_ALPHA:
                    case GL_LUMINANCE: bytes = 1; break;
                    case GL_LUMINANCE_ALPHA: bytes = 2; break;
                    case GL_RGB: bytes = 3; break;
                    case GL_RGBA: bytes = 4; break;
                    default: return false;
                }
                break;
            default: return false;
        }
        GLint alignment = 0;
        glGetIntegerv(GL_UNPACK_ALIGNMENT, &alignment);
        if (alignment != 1 && alignment != 2 && alignment != 4 && alignment != 8) return false;
        const uint64_t row = (uint64_t)r[3] * bytes;
        const uint64_t pitch = (row + (unsigned)alignment - 1u) & ~((uint64_t)alignment - 1u);
        length = (args[0] - 1u) * pitch + row;
        address = args[4];
    }
    if (length > GUEST_SIZE || (compressed && (!address || !length))) return false;
    const uint8_t *pixels = address ? guest_memory(rt, address, (size_t)length) : NULL;
    if (address && !pixels) return false;
    bool replaced = false;
#ifdef IFUSE_HD_EXPERIMENT
    replaced = hd_replace_texture(rt, compressed, r, args, pixels, (size_t)length);
    if (hd_minimap_source(rt, compressed, r, args, pixels, (size_t)length)) {
        if (!replaced) replaced = hd_upload_original_minimap(rt, pixels);
        if (replaced) {
            rt->hd_minimap_texture = rt->hd_texture0;
            rt->hd_minimap_draw_logged = false;
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        }
    }
    if (!replaced && pixels && !compressed && r[0] == GL_TEXTURE_2D && r[1] == 0 &&
        r[2] == GL_RGBA && r[3] == 128 && args[0] == 64 && args[1] == 0 &&
        args[2] == GL_RGBA && args[3] == GL_UNSIGNED_SHORT_5_5_5_1 && length == 16384 &&
        rt->hd_last_vfs_seek == 1277361 && surface_digest(pixels, (size_t)length) == 0xbbbe6401u) {
        uint8_t *corrected = malloc((size_t)length);
        if (corrected) {
            unsigned count = hd_clean_original_clock(pixels, corrected, (size_t)length);
            if (count) {
                glTexImage2D(r[0], (GLint)r[1], (GLint)r[2], (GLsizei)r[3], (GLsizei)args[0],
                             (GLint)args[1], args[2], args[3], corrected);
                replaced = glGetError() == GL_NO_ERROR;
                if (replaced) __android_log_print(ANDROID_LOG_INFO, TAG,
                    "HUD original clock transparent RGB corrected pixels=%u", count);
            }
            free(corrected);
        }
    }
#endif
    if (replaced) {
        /* The replacement is already uploaded; sampler state is untouched. */
    } else if (compressed) {
        glCompressedTexImage2D(r[0], (GLint)r[1], r[2], (GLsizei)r[3], (GLsizei)args[0],
                               (GLint)args[1], (GLsizei)length, pixels);
    } else {
        glTexImage2D(r[0], (GLint)r[1], (GLint)r[2], (GLsizei)r[3], (GLsizei)args[0],
                     (GLint)args[1], args[2], args[3], pixels);
    }
    const GLenum error = glGetError();
#ifdef IFUSE_HD_EXPERIMENT
    if (!replaced && !error && r[1] == 0)
        hd_trace_upload(rt, "original", r[2], compressed ? 0 : args[3], r[3], args[0], pixels, (size_t)length);
#ifdef IFUSE_HD_MODERN
    if (rt->hd_enabled && !error && r[1] == 0 && rt->graphics.active_texture <= GL_TEXTURE0) {
        Graphics *g = &rt->graphics;
        // Track the base format of the original level, before HD atlas substitution.
        const bool rgb = compressed ? (r[2] == 0x8b92 || r[2] == 0x8b97) : r[2] == GL_RGB;
        g->hd_rgb_source[rt->hd_texture0 % 512] = rgb ? rt->hd_texture0 : 0;
        if (pixels && r[3] == 64 && args[0] == 32 && rt->hd_last_vfs_seek == HD_EFFECT_SOURCE_SEEK)
            g->hd_effect_source = rt->hd_texture0;
        else if (rt->hd_texture0 == g->hd_effect_source) g->hd_effect_source = 0;
    }
#endif
#endif
    if (!error && pixels) ++rt->graphics.texture_upload_count;
    if (GUEST_RELEASE) {
        if (error) __android_log_print(ANDROID_LOG_ERROR, TAG, "GL original texture upload error=%04x", error);
    } else {
        uint32_t digest = 2166136261u;
        if (pixels) for (size_t i = 0; i < (size_t)length; ++i) digest = (digest ^ pixels[i]) * 16777619u;
        __android_log_print(error ? ANDROID_LOG_ERROR : ANDROID_LOG_INFO, TAG,
                            "GL original texture transfer count=%u format=%04x width=%u height=%u bytes=%u fnv1a=%08x error=%04x",
                            rt->graphics.texture_upload_count, r[2], r[3], args[0], (unsigned)length, digest, error);
    }
#if GUEST_HAS_VFS_PNG_DECODE
    if (!GUEST_RELEASE && !error && compressed && pixels && r[1] == 0 && rt->graphics.texture_upload_count > 7)
        trace_paletted_upload(rt->graphics.texture_upload_count, r[2], (uint64_t)r[3] * args[0], pixels, (size_t)length);
    if (error != GL_NO_ERROR && rt->graphics.texture_upload_error == GL_NO_ERROR)
        rt->graphics.texture_upload_error = error;
    return true;
#else
    return error == GL_NO_ERROR;
#endif
}
#endif

static bool dispatch_eagl_import(Runtime *rt, uint32_t pc) {
    Graphics *g = &rt->graphics;
    uint32_t *r = rt->guest.r;
    if (pc == GUEST_MUL_DOUBLE) {
        double x, y;
        memcpy(&x, r, 8);
        memcpy(&y, r + 2, 8);
        x *= y;
        memcpy(r, &x, 8);
    } else if (pc == GUEST_DOUBLE_TO_INT) {
        double x;
        memcpy(&x, r, 8);
        if (!isfinite(x) || x < INT32_MIN || x > INT32_MAX) return false;
        r[0] = (uint32_t)(int32_t)x;
    } else if (pc == GUEST_NSLOG && (r[14] & ~1u) == 0x7ed4au) {
        __android_log_print(ANDROID_LOG_ERROR, TAG, "EAGLView original detected incomplete framebuffer status=0x%04x", r[1]);
    } else {
        if (!g->status_fbo || eglGetCurrentContext() != g->context) return false;
        if (pc == GUEST_GL_GEN_FBO || pc == GUEST_GL_GEN_RBO) {
            if (r[0] != 1 || !guest_memory(rt, r[1], sizeof(GLuint))) return false;
            GLuint name = 0;
            if (pc == GUEST_GL_GEN_FBO) g->gen_fbo(1, &name);
            else g->gen_rbo(1, &name);
            word(rt, r[1], name);
            __android_log_print(ANDROID_LOG_INFO, TAG, "GL %s name=%u",
                                pc == GUEST_GL_GEN_FBO ? "framebuffer" : "renderbuffer", name);
        } else if (pc == GUEST_GL_BIND_FBO) {
            g->bind_fbo(r[0], r[1]);
#if GUEST_HAS_TITLE_RENDER
            g->bound_fbo = r[1];
#endif
        } else if (pc == GUEST_GL_BIND_RBO) {
            g->bind_rbo(r[0], r[1]);
#if GUEST_HAS_TITLE_RENDER
            g->bound_rbo = r[1];
#endif
        } else if (pc == GUEST_GL_GET_RBO) {
            if (!guest_memory(rt, r[2], sizeof(GLint))) return false;
            GLint value = 0;
            g->get_rbo(r[0], r[1], &value);
            const int scale = drawable_scale(g);
            if (r[1] == GL_RENDERBUFFER_HEIGHT_OES && value == g->drawable_height * scale) value = g->height;
            if (scale > 1 && r[1] == GL_RENDERBUFFER_WIDTH_OES && value == g->width * scale) value = g->width;
            word(rt, r[2], (uint32_t)value);
        } else if (pc == GUEST_GL_RBO_STORAGE) {
            GLsizei height = (GLsizei)r[3];
            const bool drawable_size = r[2] == (uint32_t)g->width && height == g->height;
            const int scale = drawable_size ? drawable_scale(g) : 1;
            if (drawable_size) height = g->drawable_height;
            g->storage_rbo(r[0], r[1], (GLsizei)r[2] * scale, height * scale);
#if GUEST_HAS_TITLE_RENDER
            if ((r[1] == GL_DEPTH_COMPONENT16_OES || r[1] == GL_DEPTH_COMPONENT24_OES) &&
                r[2] == (uint32_t)g->width && height == g->drawable_height) g->depth_format = r[1];
#endif
            __android_log_print(ANDROID_LOG_INFO, TAG, "GL renderbuffer storage format=0x%04x %ux%u",
                                r[1], r[2] * scale, (unsigned)height * scale);
        } else if (pc == GUEST_GL_ATTACH_RBO) {
            g->attach_rbo(r[0], r[1], r[2], r[3]);
#if GUEST_HAS_TITLE_RENDER
            if (r[1] == GL_COLOR_ATTACHMENT0_OES && r[3] == g->color_rbo) g->drawable_fbo = g->bound_fbo;
            if (r[1] == GL_DEPTH_ATTACHMENT_OES && g->bound_fbo == g->drawable_fbo) g->depth_rbo = r[3];
#endif
        } else if (pc == GUEST_GL_FBO_STATUS) {
            r[0] = g->status_fbo(r[0]);
#if defined(IFUSE_HD_EXPERIMENT) && GUEST_HAS_FRAME_LIFECYCLE && GUEST_HAS_TITLE_RENDER
            if (r[0] == GL_FRAMEBUFFER_COMPLETE_OES && g->drawable_fbo && g->bound_fbo == g->drawable_fbo)
                r[0] = hd_try_depth24(g, g->drawable_height);
#endif
            __android_log_print(ANDROID_LOG_INFO, TAG, "GL framebuffer status=0x%04x", r[0]);
#if defined(IFUSE_VISIBILITY_TEST) && GUEST_HAS_TITLE_RENDER
            if (r[0] == GL_FRAMEBUFFER_COMPLETE_OES && g->drawable_fbo && g->bound_fbo == g->drawable_fbo) {
                GLint values[2][3] = {{0}};
                const GLuint names[] = {g->color_rbo, g->depth_rbo};
                const GLenum fields[] = {GL_RENDERBUFFER_WIDTH_OES, GL_RENDERBUFFER_HEIGHT_OES, GL_RENDERBUFFER_INTERNAL_FORMAT_OES};
                for (unsigned attachment = 0; attachment < 2; ++attachment) {
                    if (!names[attachment]) continue;
                    g->bind_rbo(GL_RENDERBUFFER_OES, names[attachment]);
                    for (unsigned field = 0; field < 3; ++field)
                        g->get_rbo(GL_RENDERBUFFER_OES, fields[field], &values[attachment][field]);
                }
                g->bind_rbo(GL_RENDERBUFFER_OES, g->bound_rbo);
                __android_log_print(ANDROID_LOG_INFO, TAG,
                    "HD attachments framebuffer=%u color=%dx%d:0x%04x depth=%dx%d:0x%04x",
                    g->drawable_fbo, values[0][0], values[0][1], values[0][2], values[1][0], values[1][1], values[1][2]);
            }
#endif
#ifdef IFUSE_HD_EXPERIMENT
            if (r[0] == GL_FRAMEBUFFER_COMPLETE_OES && g->drawable_fbo && g->bound_fbo == g->drawable_fbo)
                hd_configure_msaa(g, g->drawable_height);
#endif
#ifdef IFUSE_HD_MODERN
            if (r[0] == GL_FRAMEBUFFER_COMPLETE_OES && g->drawable_fbo && g->bound_fbo == g->drawable_fbo &&
                !g->hd_drawable_texture)
                hd_attach_drawable_texture(g, g->drawable_height);
#endif
        } else if (pc == GUEST_GL_VIEWPORT) {
            GLint top = (GLint)r[1];
            GLsizei height = (GLsizei)r[3];
#if GUEST_WIDE_HUD_RIGHT
            g->guest_view_y = top;
            g->guest_view_height = height;
            // Scene portals use the same bounds for viewport and scissor.
            widen_vertical_rect(g, &top, &height);
            g->view_x = (GLint)r[0];
            g->view_y = top;
            g->view_width = (GLsizei)r[2];
            g->view_height = height;
            top += g->hud_shift;
#endif
            drawable_viewport(g, (GLint)r[0], top, (GLsizei)r[2], height);
            if (!GUEST_RELEASE)
                __android_log_print(ANDROID_LOG_INFO, TAG, "GL viewport x=%d y=%d width=%u height=%u",
                                    (GLint)r[0], (GLint)r[1], r[2], r[3]);
#if GUEST_HAS_FRAME_LIFECYCLE
        } else if (pc == GUEST_FRAME_GL_COLOR) {
            glColor4x((GLfixed)r[0], (GLfixed)r[1], (GLfixed)r[2], (GLfixed)r[3]);
        } else if (pc == GUEST_FRAME_GL_BLEND) {
            glBlendFunc(r[0], r[1]);
#ifdef IFUSE_HD_EXPERIMENT
            rt->hd_blend_src = r[0];
            rt->hd_blend_dst = r[1];
#endif
#ifdef GUEST_COURSE_GL_DEPTH_RANGE
        } else if (pc == GUEST_COURSE_GL_DEPTH_RANGE) {
            glDepthRangex((GLfixed)r[0], (GLfixed)r[1]);
#endif
        } else if (pc == GUEST_FRAME_GL_PUSH_MATRIX) {
            glPushMatrix();
        } else if (pc == GUEST_FRAME_GL_POP_MATRIX) {
            glPopMatrix();
        } else if (pc == GUEST_FRAME_GL_VERTICES) {
            const void *vertices = frame_array(rt, &g->vertices, r[0], r[1], r[2], r[3]);
            if (!vertices) return false;
            glVertexPointer((GLint)r[0], r[1], (GLsizei)r[2], vertices);
#ifdef GUEST_FRAME_GL_NORMALS
        } else if (pc == GUEST_FRAME_GL_NORMALS) {
            const void *normals = frame_array(rt, &g->normals, 3, r[0], r[1], r[2]);
            if (!normals) return false;
            glNormalPointer(r[0], (GLsizei)r[1], normals);
#endif
#if GUEST_HAS_TITLE_RENDER
        } else if (pc == GUEST_FRAME_GL_CLEAR_COLOR) {
            glClearColorx((GLfixed)r[0], (GLfixed)r[1], (GLfixed)r[2], (GLfixed)r[3]);
        } else if (pc == GUEST_FRAME_GL_TRANSLATE) {
            glTranslatex((GLfixed)r[0], (GLfixed)r[1], (GLfixed)r[2]);
        } else if (pc == GUEST_FRAME_GL_ROTATE) {
            glRotatex((GLfixed)r[0], (GLfixed)r[1], (GLfixed)r[2], (GLfixed)r[3]);
        } else if (pc == GUEST_FRAME_GL_TEXCOORDS) {
            const void *texcoords = frame_array(rt, &g->texcoords[g->client_texture], r[0], r[1], r[2], r[3]);
            if (!texcoords) return false;
            glTexCoordPointer((GLint)r[0], r[1], (GLsizei)r[2], texcoords);
#endif
#ifdef GUEST_MENU_GL_MATERIAL
        } else if (pc == GUEST_MENU_GL_MATERIAL) {
            glMaterialx(r[0], r[1], (GLfixed)r[2]);
        } else if (pc == GUEST_MENU_GL_MATERIAL_VECTOR) {
            GLfixed values[4] = {0};
            size_t size = r[1] == GL_SHININESS ? sizeof values[0] : sizeof values;
            const void *params = guest_readable_memory(rt, r[2], size);
            if (!params) return false;
            memcpy(values, params, size);
            glMaterialxv(r[0], r[1], values);
        } else if (pc == GUEST_MENU_GL_DEPTH_MASK) {
            glDepthMask((GLboolean)r[0]);
#if GUEST_WIDE_HUD_RIGHT
            g->depth_write_disabled = !r[0];
#endif
        } else if (pc == GUEST_MENU_GL_SCALE) {
            glScalex((GLfixed)r[0], (GLfixed)r[1], (GLfixed)r[2]);
#endif
        } else if (pc == GUEST_FRAME_GL_DRAW_ARRAYS) {
            if (r[1] > INT32_MAX || r[2] > INT32_MAX || !frame_arrays_cover(rt, r[1], r[2])) return false;
#if GUEST_WIDE_PROJECTION_POINT
            const unsigned overlay = wide_overlay_quad(rt, r);
            GLfloat overlay_projection[16];
            GLint overlay_scissor[4];
            if (overlay) {
                // The guest emits clip-space rectangles with identity matrices.
                // Use their full viewport for both passes of this effect.
                glGetFloatv(GL_PROJECTION_MATRIX, overlay_projection);
                glMatrixMode(GL_PROJECTION);
                glLoadIdentity();
                glMatrixMode(g->matrix_mode ? g->matrix_mode : GL_MODELVIEW);
                if (g->scissor_enabled) {
                    glGetIntegerv(GL_SCISSOR_BOX, overlay_scissor);
                    drawable_scissor(g, 0, 0, g->width, g->drawable_height);
                }
                if (!(g->wide_overlay_passes & overlay)) {
                    g->wide_overlay_passes |= overlay;
                    const char *name = overlay == WIDE_MENU_FADE ? "menu fade" :
                        overlay == WIDE_CANDLE_DEPTH ? "candle depth" : "candle color";
                    __android_log_print(ANDROID_LOG_INFO, TAG, "wide %s pass %d -> %d",
                                        name, g->height, g->drawable_height);
                }
            }
#endif
#ifdef IFUSE_HD_MODERN
            const DisplayControlOffset tutorial = tutorial_offset(rt, r, 0);
            const int anchor = tutorial.x ? -tutorial.x : story_anchor(rt, r);
            if (anchor) set_wide_hud_shift(g, anchor);
            if (tutorial.y) drawable_viewport(g, g->view_x - tutorial.y, g->view_y + anchor, g->view_width, g->view_height);
            GLfloat hd_saved_projection[16];
            const bool hd_projection = hd_hud_projection_begin(g, hd_saved_projection);
#endif
#if GUEST_WIDE_HUD_RIGHT && defined(IFUSE_SCENE_CADENCE) && defined(IFUSE_ADAPTIVE_CONTROLS)
            const int results_previous_shift = g->hud_shift;
            int results_shift, results_from, results_to;
            bool podium_ok = false;
            const bool results_ok = adaptive_confirmation_quad(rt, r, &results_shift, &results_from, &results_to,
                                                                &podium_ok);
            if (results_ok) {
                set_wide_hud_shift(g, results_shift);
                bool *logged = podium_ok ? &g->podium_anchor_logged : &g->results_anchor_logged;
                if (!*logged) {
                    *logged = true;
                    const DisplayControlBounds target = podium_ok ? g->pending_confirm_bounds : adaptive_results_bounds(g);
                    __android_log_print(ANDROID_LOG_INFO, TAG,
                        "%s OK anchored right from=%d to=%d touch=%d,%d,%d,%d",
                        podium_ok ? "podium" : "results", results_from, results_to,
                        target.left, target.top, target.right, target.bottom);
                }
            }
#endif
#ifdef IFUSE_HD_EXPERIMENT
            const unsigned icon = r[0] == GL_TRIANGLE_FAN && r[1] == 0 && r[2] == 4 ? hd_hud_icon_quad(rt) : 0;
            if (rt->hd_minimap_in_pass && rt->hd_minimap_texture && rt->hd_texture0 == rt->hd_minimap_texture &&
                r[0] == GL_TRIANGLE_FAN && r[1] == 0 && r[2] == 4) {
                hd_draw_minimap(rt, r[0], (GLint)r[1], (GLsizei)r[2]);
            } else if (rt->hd_enabled && rt->hd_start_lights_texture && rt->hd_texture0 == rt->hd_start_lights_texture &&
                       g->active_texture <= GL_TEXTURE0 && r[0] == GL_TRIANGLE_FAN && r[1] == 0 && r[2] == 4) {
                hd_draw_soft_hud(rt, GL_TRIANGLE_FAN, 0, 4, true);
            } else if (rt->hd_texture0 && (rt->hd_texture0 == rt->hd_story_soft[0] ||
                       rt->hd_texture0 == rt->hd_story_soft[1]) && g->active_texture <= GL_TEXTURE0 &&
                       r[0] == GL_TRIANGLE_FAN && !r[1] && r[2] == 4) {
                const unsigned state = hd_begin_coverage(rt);
                COMPARE_DRAW(GL_TRIANGLE_FAN, 0, 4, 0, NULL, 0);
                glDrawArrays(GL_TRIANGLE_FAN, 0, 4);
                hd_end_coverage(rt, state);
            } else if (icon) {
                hd_draw_icon(rt, icon);
            } else
#endif
            {
                COMPARE_DRAW(r[0], (GLint)r[1], (GLsizei)r[2], 0, NULL, 0);
#ifdef IFUSE_HD_MODERN
                if (!hd_draw_polar_shadow(rt, r) && !hd_draw_private_shield(rt) && !hd_draw_wumpa(rt) &&
                    !hd_draw_exhaust(rt, r[0], (GLint)r[1], (GLsizei)r[2]))
#endif
                glDrawArrays(r[0], (GLint)r[1], (GLsizei)r[2]);
            }
#ifdef IFUSE_HD_MODERN
            hd_hud_projection_end(g, hd_projection, hd_saved_projection, r[2] > 0);
            if (anchor) set_wide_hud_shift(g, 0);
            else if (tutorial.y) drawable_viewport(g, g->view_x, g->view_y, g->view_width, g->view_height);
#endif
#if GUEST_WIDE_HUD_RIGHT && defined(IFUSE_SCENE_CADENCE) && defined(IFUSE_ADAPTIVE_CONTROLS)
            if (results_ok) set_wide_hud_shift(g, results_previous_shift);
#endif
#if GUEST_WIDE_PROJECTION_POINT
            if (overlay) {
                glMatrixMode(GL_PROJECTION);
                glLoadMatrixf(overlay_projection);
                glMatrixMode(g->matrix_mode ? g->matrix_mode : GL_MODELVIEW);
                if (g->scissor_enabled)
                    glScissor(overlay_scissor[0], overlay_scissor[1], overlay_scissor[2], overlay_scissor[3]);
            }
#endif
            GLenum error = glGetError();
            if (error) {
                __android_log_print(ANDROID_LOG_ERROR, TAG, "GL original draw error=%04x", error);
                return false;
            }
#ifdef IFUSE_GRAPHICS_PROBE
            probe_draw(rt, NULL, 0);
#endif
            if (r[2] && ++g->draw_count <= 8)
                __android_log_print(ANDROID_LOG_INFO, TAG, "GL original draw count=%u mode=%04x first=%u vertices=%u",
                                    g->draw_count, r[0], r[1], r[2]);
#if GUEST_HAS_GLYPH_RENDER
        } else if (pc == GUEST_FONT_GL_COLORS) {
            const void *colors = frame_array(rt, &g->colors, r[0], r[1], r[2], r[3]);
            if (!colors) return false;
            glColorPointer((GLint)r[0], r[1], (GLsizei)r[2], colors);
        } else if (pc == GUEST_FONT_GL_DRAW_ELEMENTS) {
            unsigned stride = r[2] == GL_UNSIGNED_BYTE ? 1 : r[2] == GL_UNSIGNED_SHORT ? 2 : 0;
            if (!stride || r[1] > INT32_MAX || r[1] > GUEST_SIZE / stride) return false;
            const uint8_t *indices = r[1] ? guest_readable_memory(rt, r[3], r[1] * stride) : NULL;
            if (r[1] && !indices) return false;
            uint32_t maximum = 0;
            for (uint32_t i = 0; i < r[1]; ++i) {
                const uint8_t *index = indices + i * stride;
                uint32_t value = stride == 1 ? index[0] : index[0] | (uint32_t)index[1] << 8;
                if (value > maximum) maximum = value;
            }
            if (r[1] && !frame_arrays_cover(rt, 0, maximum + 1)) return false;
#ifdef IFUSE_HD_MODERN
            const DisplayControlOffset tutorial = tutorial_offset(rt, r, r[1] ? maximum + 1 : 0);
            const int anchor = tutorial.x ? -tutorial.x : story_anchor(rt, r);
            if (anchor) set_wide_hud_shift(g, anchor);
            if (tutorial.y) drawable_viewport(g, g->view_x - tutorial.y, g->view_y + anchor, g->view_width, g->view_height);
            GLfloat hd_saved_projection[16];
            const bool hd_projection = hd_hud_projection_begin(g, hd_saved_projection);
            uint8_t hd_colors[256][4];
            const void *hd_original_colors = hd_hud_ink_begin(rt, r[1] ? maximum + 1 : 0, hd_colors);
            if (hd_original_colors)
                hd_outline_stable_text(rt, hd_colors, maximum + 1, r[0], (GLsizei)r[1], r[2], indices);
#endif
#if defined(IFUSE_HD_EXPERIMENT)
            const int font_slot = r[1] && r[2] == GL_UNSIGNED_BYTE && r[0] == GL_TRIANGLES ? hd_bound_font(rt) : -1;
            if (font_slot >= 0) {
                hd_draw_font(rt, font_slot, r[0], (GLsizei)r[1], r[2], indices);
            } else
#endif
#ifdef IFUSE_HD_MODERN
            if (!hd_story_guide(rt, indices, stride, r[1] ? maximum + 1 : 0) &&
                !hd_draw_crate(rt, indices, maximum + 1) && !hd_fairy_limb(rt, indices, stride) && !hd_scene_at_draw(rt) &&
                !hd_draw_replacement(rt, indices, stride, r[1] ? maximum + 1 : 0))
#endif
#if GUEST_WORLD_SKY_ANGLES
            if (r[2] != GL_UNSIGNED_BYTE || !draw_world_sky(rt, r[3]))
#endif
                {
#ifdef IFUSE_HD_MODERN
                    GLuint hd_previous_texture = 0;
                    const GLuint hd_material = hd_scene_material_begin(rt, &hd_previous_texture);
#endif
                    COMPARE_DRAW(r[0], 0, (GLsizei)r[1], r[2], indices, 0);
                    glDrawElements(r[0], (GLsizei)r[1], r[2], indices);
#ifdef IFUSE_HD_MODERN
                    if (hd_material) glBindTexture(GL_TEXTURE_2D, hd_previous_texture);
                    hd_draw_rail_edges(rt, indices, stride, maximum + 1);
#endif
                }
#ifdef IFUSE_HD_MODERN
            if (rt->hd_scene_vfs_offset==1280924u) g->hd_scene_batch=0;
            if (hd_original_colors) glColorPointer(4, GL_UNSIGNED_BYTE, (GLsizei)g->colors.stride, hd_original_colors);
            hd_hud_projection_end(g, hd_projection, hd_saved_projection, r[1] > 0);
            if (anchor) set_wide_hud_shift(g, 0);
            else if (tutorial.y) drawable_viewport(g, g->view_x, g->view_y, g->view_width, g->view_height);
#endif
            GLenum error = glGetError();
            if (error) {
                __android_log_print(ANDROID_LOG_ERROR, TAG, "GL original indexed draw error=%04x", error);
                return false;
            }
#ifdef IFUSE_GRAPHICS_PROBE
            probe_draw(rt, indices, stride);
#endif
            if (r[1]) ++g->draw_count;
#endif
#endif
#if GUEST_HAS_VFS_TITLE
        } else if (pc == GUEST_TITLE_GL_IDENTITY) {
            glLoadIdentity();
#if GUEST_WIDE_PROJECTION_POINT
            if (g->matrix_mode == GL_PROJECTION && (g->drawable_height > g->height
#if GUEST_WIDE_MAP_BEGIN
                                                  || g->minimap_scale
#endif
                                                  )) {
                GLint logical, physical, offset;
                wide_clip_transform(g, &logical, &physical, &offset);
#if GUEST_WIDE_MAP_BEGIN
                if (g->minimap_scale) {
                    glTranslatex(g->minimap_x, g->minimap_y, 0);
                    glScalex(g->minimap_scale, g->minimap_scale, 65536);
                }
#endif
                if (offset) glTranslatex(0, (GLfixed)((int64_t)65536 * offset / physical), 0);
                if (logical != physical) glScalex(65536, (GLfixed)((int64_t)65536 * logical / physical), 65536);
            }
#endif
        } else if (pc == GUEST_TITLE_GL_FRUSTUM
#ifdef GUEST_COURSE_GL_ORTHO
                   || pc == GUEST_COURSE_GL_ORTHO
#endif
        ) {
            const void *stack = guest_memory(rt, r[13], 2 * sizeof(GLfixed));
            GLfixed depth[2];
            if (!stack) return false;
            memcpy(depth, stack, sizeof depth);
#ifdef GUEST_COURSE_GL_ORTHO
            if (pc == GUEST_COURSE_GL_ORTHO) {
                glOrthox((GLfixed)r[0], (GLfixed)r[1], (GLfixed)r[2], (GLfixed)r[3], depth[0], depth[1]);
            } else
#endif
            {
                glFrustumx((GLfixed)r[0], (GLfixed)r[1], (GLfixed)r[2], (GLfixed)r[3], depth[0], depth[1]);
#if GUEST_VIEW_DEPTH_TEST_COURSE
                if (!g->view_far_observed && g->view_far_candidate &&
                    (uint32_t)depth[1] == g->view_far_candidate) {
                    g->view_far_observed = true;
                    __android_log_print(ANDROID_LOG_INFO, TAG, "GLES course frustum near=%d far=%d",
                                        depth[0], depth[1]);
                }
#endif
                if (!GUEST_RELEASE)
                    __android_log_print(ANDROID_LOG_INFO, TAG, "GL original frustum fixed=%d,%d,%d,%d,%d,%d",
                                        (GLfixed)r[0], (GLfixed)r[1], (GLfixed)r[2], (GLfixed)r[3], depth[0], depth[1]);
            }
#endif
        } else if (pc == GUEST_GL_CLEAR) {
#ifdef IFUSE_GRAPHICS_PROBE
            probe_race_pose(rt);
#endif
#if GUEST_WIDE_HUD_RIGHT
            if (g->drawable_height > g->height && r[0] == GL_DEPTH_BUFFER_BIT && (r[14] & ~1u) == 0x6710au) {
                const uint32_t *frame = guest_memory(rt, r[13], 2u * sizeof *frame);
                if (frame && (frame[1] == 0x18130u || frame[1] == 0x343fcu)) {
                    // The original scene clears only depth. Paint the extended bands before the next scene draw.
                    int margin = (g->drawable_height - g->height) / 2;
                    if (!g->scissor_enabled) glEnable(GL_SCISSOR_TEST);
                    if (g->depth_write_disabled) glDepthMask(GL_TRUE);
                    drawable_scissor(g, 0, 0, g->width, margin);
                    COMPARE_DRAW(0, 0, 0, 0, NULL, GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
                    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
                    drawable_scissor(g, 0, g->height + margin, g->width, margin);
                    COMPARE_DRAW(0, 0, 0, 0, NULL, GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
                    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
#ifdef IFUSE_GRAPHICS_PROBE
                    probe_pixel_operation(g, "extended bands clear", frame[1], false);
#endif
                    apply_wide_scissor(g);
                    if (g->depth_write_disabled) glDepthMask(GL_FALSE);
                    if (!g->scissor_enabled) glDisable(GL_SCISSOR_TEST);
                    bool *logged = frame[1] == 0x18130u ? &g->wide_game_clear_logged : &g->wide_menu_clear_logged;
                    if (!*logged) {
                        *logged = true;
                        __android_log_print(ANDROID_LOG_INFO, TAG, "wide scene color and depth bands cleared for %08x",
                                            frame[1]);
                    }
                }
            }
#endif
            if (r[0]) COMPARE_DRAW(0, 0, 0, 0, NULL, r[0]);
            glClear(r[0]);
#ifdef IFUSE_GRAPHICS_PROBE
            probe_pixel_operation(g, "original clear", r[14] & ~1u, false);
            if (r[0] == GL_DEPTH_BUFFER_BIT && (r[14] & ~1u) == 0x6710au) probe_seed_pixel(g);
#endif
            if (++g->clear_count == 1) {
                uint8_t rgba[4] = {0};
                glReadPixels(0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
                GLenum error = glGetError();
                __android_log_print(error ? ANDROID_LOG_ERROR : ANDROID_LOG_INFO, TAG,
                                    "GL original clear=0x%04x readback=%02x%02x%02x%02x error=0x%04x",
                                    r[0], rgba[0], rgba[1], rgba[2], rgba[3], error);
                if (error) return false;
            }
#if GUEST_HAS_RENDER_INIT
        } else if (pc == GUEST_GL_STRING) {
            if (r[0] != GL_EXTENSIONS) return false;
            const char *extensions = (const char *)glGetString(GL_EXTENSIONS);
            if (!extensions) return false;
            size_t length = strlen(extensions) + 1;
            uint32_t address = GUEST_BASE + GUEST_GL_EXTENSION_BUFFER_OFFSET;
            void *storage = guest_memory(rt, address, length);
            if (!storage) return false;
            memcpy(storage, extensions, length);
            r[0] = address;
            __android_log_print(ANDROID_LOG_INFO, TAG, "GL extension string bytes=%zu", length - 1);
        } else if (pc == GUEST_GL_GET_INT) {
            if (r[0] != GL_MAX_TEXTURE_UNITS && !(GUEST_HAS_VFS_TEXTURE && r[0] == GL_MAX_TEXTURE_SIZE)) return false;
            if (!guest_memory(rt, r[1], sizeof(GLint))) return false;
            GLint value = 0;
            glGetIntegerv(r[0], &value);
#ifdef IFUSE_HD_MODERN
            if (r[0] == GL_MAX_TEXTURE_UNITS) {
                const GLenum query_error = glGetError();
                if (query_error == GL_INVALID_ENUM) {
                    value = hd_emulator_texture_units();
                    if (value <= 0) return false;
                    __android_log_print(ANDROID_LOG_WARN, TAG, "GLES emulator verified %d active texture units", value);
                } else if (query_error != GL_NO_ERROR) return false;
            }
#endif
            word(rt, r[1], (uint32_t)value);
            __android_log_print(ANDROID_LOG_INFO, TAG, "%s=%d",
                                r[0] == GL_MAX_TEXTURE_UNITS ? "GL_MAX_TEXTURE_UNITS" : "GL_MAX_TEXTURE_SIZE", value);
        } else if (pc == GUEST_GL_ACTIVE_TEXTURE) {
            glActiveTexture(r[0]);
#if GUEST_WORLD_SKY_ANGLES
            g->active_texture = r[0];
#endif
        } else if (pc == GUEST_GL_MATRIX_MODE) {
            g->matrix_mode = r[0];
            glMatrixMode(r[0]);
        } else if (pc == GUEST_GL_LOAD_MATRIX
#ifdef GUEST_MENU_GL_MULT_MATRIX
                   || pc == GUEST_MENU_GL_MULT_MATRIX
#endif
        ) {
            GLfixed matrix[16];
            const void *source = guest_memory(rt, r[0], sizeof matrix);
#if GUEST_HAS_GL_ROM_DATA
            if (!source) source = guest_readonly_range(r[0], sizeof matrix);
#endif
#if GUEST_HAS_TITLE_RENDER
            static const struct {uint32_t address; GLfixed values[16];} original[] = GUEST_FRAME_MATRICES;
            for (size_t i = 0; !source && i < sizeof original / sizeof *original; ++i) {
                if (r[0] == original[i].address) {
                    source = original[i].values;
                    if (!GUEST_RELEASE && g->presentation_count < 300)
                        __android_log_print(ANDROID_LOG_INFO, TAG, "GL original matrix ROM address=%08x", r[0]);
                }
            }
#endif
            if (!source) {
                __android_log_print(ANDROID_LOG_ERROR, TAG, "GL original matrix unavailable address=%08x", r[0]);
                return false;
            }
            memcpy(matrix, source, sizeof matrix);
#ifdef IFUSE_GRAPHICS_PROBE
            probe_matrix(g, matrix);
#endif
#ifdef GUEST_MENU_GL_MULT_MATRIX
            if (pc == GUEST_MENU_GL_MULT_MATRIX) glMultMatrixx(matrix);
            else
#endif
            {
#if GUEST_WIDE_PROJECTION_POINT
                if (g->matrix_mode == GL_PROJECTION) widen_projection(g, matrix);
#if GUEST_WIDE_MAP_BEGIN
                if (g->matrix_mode == GL_PROJECTION && g->minimap_scale) minimap_project(g, matrix);
#endif
#endif
                glLoadMatrixx(matrix);
            }
#endif
#if GUEST_HAS_P3D
        } else if (pc == GUEST_GL_ENABLE) {
#ifdef IFUSE_HD_MODERN
            hd_scene_server_state(g, r[0], true);
#endif
#ifdef IFUSE_HD_EXPERIMENT
            if (r[0] == GL_ALPHA_TEST) rt->hd_alpha_test = true;
            else if (r[0] == GL_BLEND) rt->hd_blend_enabled = true;
#endif
#if GUEST_WIDE_HUD_RIGHT
            if (r[0] == GL_SCISSOR_TEST) {
                g->scissor_enabled = true;
                apply_wide_scissor(g);
            }
#endif
            glEnable(r[0]);
        } else if (pc == GUEST_GL_DISABLE) {
#ifdef IFUSE_HD_MODERN
            hd_scene_server_state(g, r[0], false);
#endif
#ifdef IFUSE_HD_EXPERIMENT
            if (r[0] == GL_ALPHA_TEST) rt->hd_alpha_test = false;
            else if (r[0] == GL_BLEND) rt->hd_blend_enabled = false;
#endif
#if GUEST_WIDE_HUD_RIGHT
            if (r[0] == GL_SCISSOR_TEST) g->scissor_enabled = false;
#endif
            glDisable(r[0]);
        } else if (pc == GUEST_GL_ENABLE_CLIENT) {
            glEnableClientState(r[0]);
#ifdef GUEST_FRAME_GL_NORMALS
            if (r[0] == GL_NORMAL_ARRAY) g->normals_enabled = true;
#endif
#if GUEST_HAS_TITLE_RENDER
            if (r[0] == GL_TEXTURE_COORD_ARRAY) g->texcoords_enabled[g->client_texture] = true;
#endif
#if GUEST_HAS_GLYPH_RENDER
            if (r[0] == GL_COLOR_ARRAY) g->colors_enabled = true;
#endif
        } else if (pc == GUEST_GL_DISABLE_CLIENT) {
            glDisableClientState(r[0]);
#ifdef GUEST_FRAME_GL_NORMALS
            if (r[0] == GL_NORMAL_ARRAY) g->normals_enabled = false;
#endif
#if GUEST_HAS_TITLE_RENDER
            if (r[0] == GL_TEXTURE_COORD_ARRAY) g->texcoords_enabled[g->client_texture] = false;
#endif
#if GUEST_HAS_GLYPH_RENDER
            if (r[0] == GL_COLOR_ARRAY) g->colors_enabled = false;
#endif
        } else if (pc == GUEST_GL_CLIENT_ACTIVE_TEXTURE) {
#if GUEST_HAS_TITLE_RENDER
            if (r[0] < GL_TEXTURE0 || r[0] - GL_TEXTURE0 >= sizeof g->texcoords / sizeof *g->texcoords) return false;
            g->client_texture = r[0] - GL_TEXTURE0;
#endif
            glClientActiveTexture(r[0]);
        } else if (pc == GUEST_GL_SHADE_MODEL) {
            glShadeModel(r[0]);
        } else if (pc == GUEST_GL_HINT) {
            glHint(r[0], r[1]);
        } else if (pc == GUEST_GL_FRONT_FACE) {
            glFrontFace(r[0]);
        } else if (pc == GUEST_GL_CULL_FACE) {
            glCullFace(r[0]);
        } else if (pc == GUEST_GL_ALPHA_FUNC) {
#ifdef IFUSE_HD_MODERN
            if (r[0] >= GL_NEVER && r[0] <= GL_ALWAYS) {
                g->hd_alpha_function = r[0];
                g->hd_alpha_reference = (GLfixed)r[1];
            }
#endif
            glAlphaFuncx(r[0], (GLfixed)r[1]);
        } else if (pc == GUEST_GL_SCISSOR) {
#if GUEST_WIDE_HUD_RIGHT
            g->scissor[0] = (GLint)r[0];
            g->scissor[1] = (GLint)r[1];
            g->scissor[2] = (GLsizei)r[2];
            g->scissor[3] = (GLsizei)r[3];
            apply_wide_scissor(g);
#else
            drawable_scissor(g, (GLint)r[0], (GLint)r[1], (GLsizei)r[2], (GLsizei)r[3]);
#endif
        } else if (pc == GUEST_GL_TEX_ENV_VECTOR) {
            GLfixed values[4] = {0};
            size_t length = r[1] == GL_TEXTURE_ENV_COLOR ? sizeof values : sizeof values[0];
            const void *source = guest_memory(rt, r[2], length);
            if (!source) return false;
            memcpy(values, source, length);
#ifdef IFUSE_HD_MODERN
            if (r[0] == GL_TEXTURE_ENV && r[1] == GL_TEXTURE_ENV_MODE && g->active_texture <= GL_TEXTURE0)
                g->hd_scene_env = values[0];
#endif
            glTexEnvxv(r[0], r[1], values);
#endif
#if GUEST_HAS_VFS_TEXTURE
#if GUEST_HAS_VFS_PNG_DECODE
        } else if (pc == GUEST_PNG_GL_ERROR) {
            r[0] = g->texture_upload_error;
            if (r[0] == GL_NO_ERROR) r[0] = glGetError();
            g->texture_upload_error = GL_NO_ERROR;
        } else if (pc == GUEST_PNG_GL_TEXTURE_PARAMETER) {
            GLint value = (GLint)r[2];
#ifdef IFUSE_HD_EXPERIMENT
            value = hd_keep_world_mipmaps(rt, r[0], r[1], value);
#endif
            glTexParameteri(r[0], r[1], value);
#endif
#if GUEST_HAS_VFS_MODEL
        } else if (pc == GUEST_MODEL_GL_TEXTURE_PARAMETER_FIXED) {
            GLfixed value = (GLfixed)r[2];
#ifdef IFUSE_HD_EXPERIMENT
            value = hd_keep_world_mipmaps(rt, r[0], r[1], value);
            if (rt->hd_texture0 && (rt->hd_texture0 == rt->hd_minimap_texture || rt->hd_texture0 == rt->hd_start_lights_texture) &&
                (!g->active_texture || g->active_texture == GL_TEXTURE0) &&
                r[0] == GL_TEXTURE_2D && value == GL_NEAREST &&
                (r[1] == GL_TEXTURE_MIN_FILTER || r[1] == GL_TEXTURE_MAG_FILTER))
                value = GL_LINEAR;
#endif
            glTexParameterx(r[0], r[1], value);
#endif
        } else if (pc == GUEST_GL_GEN_TEXTURES || pc == GUEST_GL_DELETE_TEXTURES) {
            if (r[0] > GUEST_SIZE / sizeof(GLuint) || r[1] % _Alignof(GLuint)) return false;
            GLuint *names = guest_memory(rt, r[1], r[0] * sizeof *names);
            if (!names) return false;
            if (pc == GUEST_GL_GEN_TEXTURES) glGenTextures((GLsizei)r[0], names);
            else {
#ifdef IFUSE_HD_EXPERIMENT
                if (rt->hd_enabled) {
                    for (uint32_t i = 0; i < r[0]; ++i) {
                        if (names[i] == rt->hd_texture0) rt->hd_texture0 = 0;
#ifdef IFUSE_HD_MODERN
                        if (g->hd_rgb_source[names[i] % 512] == names[i]) g->hd_rgb_source[names[i] % 512] = 0;
                        if (g->hd_fairy_rail_texture == names[i]) g->hd_fairy_rail_texture = 0;
                        if (g->hd_shield_texture == names[i]) g->hd_shield_texture = 0;
                        for (unsigned j = 0; j < 2; ++j) {
                            if (g->hd_crate_textures[j] == names[i]) g->hd_crate_textures[j] = 0;
                            if (rt->hd_adven_deck_source[j] == names[i]) {
                                hd_forget_world_sampler(rt, rt->hd_adven_deck_texture[j]);
                                glDeleteTextures(1, &rt->hd_adven_deck_texture[j]);
                                rt->hd_adven_deck_texture[j] = rt->hd_adven_deck_source[j] = 0;
                            }
                        }
#endif
                        if (names[i] == rt->hd_minimap_texture) rt->hd_minimap_texture = 0;
                        if (names[i] == rt->hd_start_lights_texture) rt->hd_start_lights_texture = 0;
                        if (names[i] == rt->hd_cutout_name) rt->hd_cutout_name = 0;
                        for (unsigned j = 0; j < 2; ++j)
                            if (names[i] == rt->hd_story_soft[j]) rt->hd_story_soft[j] = 0;
                        if (names[i] == rt->hd_hud_icons) rt->hd_hud_icons = 0;
#ifdef IFUSE_HD_MODERN
                        if (names[i] == g->hd_effect_source) g->hd_effect_source = 0;
#endif
                        hd_forget_world_sampler(rt, names[i]);
                        for (unsigned slot = 0; slot < sizeof rt->hd_font_textures / sizeof *rt->hd_font_textures; ++slot)
                            if (names[i] == rt->hd_font_textures[slot]) rt->hd_font_textures[slot] = 0;
                    }
                }
#endif
                glDeleteTextures((GLsizei)r[0], names);
#if GUEST_APPLICATION_EXIT
                if (rt->application_exit_started) rt->shutdown_texture_deletions += r[0];
#endif
            }
        } else if (pc == GUEST_GL_BIND_TEXTURE) {
            glBindTexture(r[0], r[1]);
#ifdef IFUSE_HD_EXPERIMENT
            if (r[0] == GL_TEXTURE_2D && (!g->active_texture || g->active_texture == GL_TEXTURE0))
                rt->hd_texture0 = r[1];
#endif
        } else if (pc == GUEST_GL_COMPRESSED_TEX_IMAGE || pc == GUEST_GL_TEX_IMAGE) {
            if (!upload_original_texture(rt, pc == GUEST_GL_COMPRESSED_TEX_IMAGE)) return false;
#endif
        } else {
            return false;
        }
        GLenum error = glGetError();
        if (error) {
            __android_log_print(ANDROID_LOG_ERROR, TAG, "GL import=%08x error=0x%04x", pc, error);
            return false;
        }
    }
    enter(&rt->guest, r[14]);
    return true;
}

static void destroy_eagl_surface(Graphics *g) {
    if (g->surface == EGL_NO_SURFACE) return;
    eglMakeCurrent(g->display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    eglDestroySurface(g->display, g->surface);
    g->surface = EGL_NO_SURFACE;
}

static void destroy_eagl(Runtime *rt) {
    Accelerometer *sensor = &rt->accelerometer;
    if (sensor->queue) ASensorManager_destroyEventQueue(sensor->manager, sensor->queue);
    Graphics *g = &rt->graphics;
#ifdef IFUSE_HD_MODERN
    if (g->hd_hud_trace) fclose(g->hd_hud_trace);
    if (g->hd_vehicle_trace) fclose(g->hd_vehicle_trace);
    hd_model_release_graphics(g);
    hd_models_close(g->hd_models);
    hd_static_model_close(g->hd_shield_model);
    hd_scene_close(g);
#endif
#ifdef IFUSE_GRAPHICS_PROBE
    if (g->probe.motion) fclose(g->probe.motion);
    if (g->probe.draw) fclose(g->probe.draw);
#endif
    if (g->display == EGL_NO_DISPLAY) return;
    destroy_eagl_surface(g);
#if GUEST_HAS_FRAME_LIFECYCLE
    if (g->presentation_context != EGL_NO_CONTEXT) eglDestroyContext(g->display, g->presentation_context);
#endif
    if (g->context != EGL_NO_CONTEXT) eglDestroyContext(g->display, g->context);
    eglTerminate(g->display);
}
