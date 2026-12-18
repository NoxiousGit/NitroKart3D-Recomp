/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * The pool stack, UIApplication launch sequence, and UIScreen singleton and
 * bounds, bundle singleton, and path messages adapt the corresponding
 * touchHLE Foundation and UIKit modules.
 */
#include <android/log.h>
#include <android/native_activity.h>
#ifdef IFUSE_HD_EXPERIMENT
#include <android/asset_manager.h>
#ifndef IFUSE_HD_ANISOTROPY_DEFAULT
#define IFUSE_HD_ANISOTROPY_DEFAULT 16
#endif
#endif
#include <android/window.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/sendfile.h>
#include <unistd.h>
#include "ifuse_frame_timer.h"

#include "ifuse_bindings.h"
#ifdef IFUSE_HD_MODERN
#include "hd_model_runtime.h"
#endif
#ifdef IFUSE_HD_MODEL_DIAGNOSTICS
#include "hd_model_diagnostics.h"
#endif
#if GUEST_HAS_TITLE_RENDER
#include "display_geometry.h"
#endif

#if GUEST_HAS_VFS_SKIN
#include "ifuse_heap.h"
#endif

#ifndef GUEST_RELEASE
#define GUEST_RELEASE 0
#endif

#if GUEST_FRAME_PROFILE
#include <android/trace.h>
#endif

#if GUEST_MESH_SYSCTL
#include <sys/system_properties.h>
#endif

#if GUEST_HAS_VFS_PREFERENCES
#include <linux/fs.h>
#include <sys/syscall.h>
#endif

#ifndef GUEST_HAS_BUNDLE
#define GUEST_HAS_BUNDLE 0
#endif
#ifndef GUEST_HAS_CPP
#define GUEST_HAS_CPP 0
#endif
#ifndef GUEST_HAS_AUDIO
#define GUEST_HAS_AUDIO 0
#endif
#ifndef GUEST_HAS_DISPLAY
#define GUEST_HAS_DISPLAY 0
#endif
#ifndef GUEST_HAS_EAGL
#define GUEST_HAS_EAGL 0
#endif
#ifndef GUEST_HAS_RENDER_INIT
#define GUEST_HAS_RENDER_INIT 0
#endif
#ifndef GUEST_HAS_P3D
#define GUEST_HAS_P3D 0
#endif
#ifndef GUEST_HAS_VFS
#define GUEST_HAS_VFS 0
#endif
#ifndef GUEST_HAS_VFS_MEMBERS
#define GUEST_HAS_VFS_MEMBERS 0
#endif
#ifndef GUEST_HAS_VFS_INFLATE
#define GUEST_HAS_VFS_INFLATE 0
#endif
#ifndef GUEST_HAS_VFS_DECODE
#define GUEST_HAS_VFS_DECODE 0
#endif
#ifndef GUEST_HAS_VFS_FONT
#define GUEST_HAS_VFS_FONT 0
#endif
#ifndef GUEST_HAS_VFS_ATLAS
#define GUEST_HAS_VFS_ATLAS 0
#endif
#ifndef GUEST_HAS_VFS_TEXTURE
#define GUEST_HAS_VFS_TEXTURE 0
#endif
#ifndef GUEST_HAS_VFS_FONTS
#define GUEST_HAS_VFS_FONTS 0
#endif
#ifndef GUEST_HAS_VFS_ENGINE
#define GUEST_HAS_VFS_ENGINE 0
#endif
#ifndef GUEST_HAS_VFS_SETTINGS
#define GUEST_HAS_VFS_SETTINGS 0
#endif
#ifndef GUEST_HAS_VFS_MESH
#define GUEST_HAS_VFS_MESH 0
#endif
#if GUEST_HAS_AUDIO
#include <aaudio/AAudio.h>
#endif
#ifndef GUEST_HAS_SESSION
#define GUEST_HAS_SESSION 0
#endif
#if GUEST_HAS_SESSION
#include <android/looper.h>
#include <limits.h>
#include <sys/eventfd.h>
#include <sys/time.h>
#endif
#if GUEST_HAS_EAGL
#include <android/sensor.h>
#include <EGL/egl.h>
#include <GLES/gl.h>
#include <GLES/glext.h>
#endif
#if GUEST_HAS_FRAME_LIFECYCLE
#include <sys/timerfd.h>
#endif
#if GUEST_HAS_TOUCH
#include <android/input.h>
#endif
#define TAG "IFuseAOT"
#define ROOT_CLASS (GUEST_BASE + 0x3080u)
#define APPLICATION_CLASS (GUEST_BASE + 0x30c0u)
#define CALLBACK_RETURN (GUEST_BASE + 0x400u)
#define THUMB_FLAG 0x20u
#if GUEST_HAS_BUNDLE
#define STRING_CLASS (GUEST_BASE + 0x3180u)
#define GUEST_PATH_BUFFER 0x200u
#endif

#if GUEST_WIDE_PORTAL_BEGIN
typedef struct {
    int32_t *display, *viewport, *scene, *projection;
    int32_t saved_viewport[4], saved_scene[10], saved_projection[17];
    GLint scissor[4];
    GLint view_x, view_y, guest_view_y;
    GLsizei view_width, view_height, guest_view_height;
    bool active, logged;
} WidePortalState;
#endif

#if GUEST_WIDE_VISIBILITY_RESET
enum { VISIBILITY_BUCKET_CAPACITY = 8, VISIBILITY_LAST_BUCKET = 5, QUADTREE_SORT_OFFSET = 0x5c };
typedef struct {
    uint32_t count, leaf[VISIBILITY_BUCKET_CAPACITY], distance[VISIBILITY_BUCKET_CAPACITY];
} VisibilityBucket;
typedef struct {
    uint32_t leaf, distance;
} VisibilityEntry;
typedef struct {
    uint32_t owner;
    size_t count, next, capacity;
    VisibilityEntry *entries;
    VisibilityBucket saved;
    bool paging;
} WideVisibility;
_Static_assert(sizeof(VisibilityBucket) == 0x44, "ARM32 BucketSort layout");
#endif

typedef struct {
    uint32_t r[16];
    uint32_t cpsr;
    uint8_t memory[GUEST_SIZE];
#if GUEST_HAS_BUNDLE
    uint32_t vfp_saved[16];
#endif
} GuestState;

_Static_assert(sizeof(GuestState) == 68 + GUEST_SIZE + 64 * GUEST_HAS_BUNDLE, "AOT state layout");
extern int translated(GuestState *guest);

typedef struct {
    uint32_t address;
    uint32_t superclass;
    uint32_t size;
    const char *name;
} Class;

static const Class classes[] = {
    {ROOT_CLASS, 0, 4, "NSObject"},
    {GUEST_POOL_CLASS, ROOT_CLASS, 4, "NSAutoreleasePool"},
    {APPLICATION_CLASS, ROOT_CLASS, 4, "UIApplication"},
    {GUEST_SCREEN_CLASS, ROOT_CLASS, 4, "UIScreen"},
    {GUEST_WINDOW_CLASS, ROOT_CLASS, 20, "UIWindow"},
    {GUEST_BUNDLE_CLASS, ROOT_CLASS, 4, "NSBundle"},
#if GUEST_HAS_BUNDLE
    {STRING_CLASS, ROOT_CLASS, 4, "NSString"},
#endif
    {GUEST_DELEGATE_CLASS, ROOT_CLASS, GUEST_DELEGATE_SIZE, "iFuseAppDelegate"},
#if GUEST_HAS_DISPLAY
    {GUEST_ACCELEROMETER_CLASS, ROOT_CLASS, 4, "UIAccelerometer"},
    {GUEST_VIEW_CLASS, ROOT_CLASS, GUEST_VIEW_SIZE, "EAGLView"},
#endif
#if GUEST_HAS_EAGL
    {GUEST_LAYER_CLASS, ROOT_CLASS, 4, "CAEAGLLayer"},
    {GUEST_ACCELERATION_CLASS, ROOT_CLASS, 36, "UIAcceleration"},
    {GUEST_NUMBER_CLASS, ROOT_CLASS, 4, "NSNumber"},
    {GUEST_DICTIONARY_CLASS, ROOT_CLASS, 4, "NSDictionary"},
    {GUEST_EAGL_CONTEXT_CLASS, ROOT_CLASS, 4, "EAGLContext"},
    {GUEST_THREAD_CLASS, ROOT_CLASS, 4, "NSThread"},
#endif
#if GUEST_HAS_FRAME_LIFECYCLE
    {GUEST_TIMER_CLASS, ROOT_CLASS, 4, "NSTimer"},
#endif
#if GUEST_HAS_TOUCH
    {GUEST_TOUCH_SET_CLASS, ROOT_CLASS, 8, "NSSet"},
    {GUEST_TOUCH_CLASS, ROOT_CLASS, 4, "UITouch"},
#endif
#if GUEST_HAS_MOVIE
    {GUEST_MEDIA_CLASS, ROOT_CLASS, GUEST_MEDIA_SIZE, "iMediaPlayer"},
    {GUEST_MOVIE_URL_CLASS, ROOT_CLASS, 4, "NSURL"},
    {GUEST_MOVIE_CONTROLLER_CLASS, ROOT_CLASS, 4, "MPMoviePlayerController"},
    {GUEST_MOVIE_COLOR_CLASS, ROOT_CLASS, 4, "UIColor"},
    {GUEST_MOVIE_CENTER_CLASS, ROOT_CLASS, 4, "NSNotificationCenter"},
    {GUEST_MOVIE_NOTIFICATION_CLASS, ROOT_CLASS, 4, "NSNotification"},
#endif
};

typedef struct {
    uint32_t address;
    uint32_t cls;
#if GUEST_HAS_BUNDLE
    char *string;
#endif
#if GUEST_HAS_DISPLAY
    float frame[4];
    bool has_frame;
#endif
#if GUEST_HAS_EAGL
    uint32_t parent;
    bool multiple_touch;
#endif
} Object;

#if GUEST_HAS_CPP
typedef struct {
    uint32_t address;
    uint32_t size;
} CppAllocation;
#endif
#if GUEST_HAS_AUDIO
#if GUEST_HAS_AUDIO_PLAYBACK
typedef struct {
    uint32_t header, capacity, frames, written;
    int64_t end_frame;
} AudioBuffer;
#endif
typedef struct {
    AAudioStream *stream;
    uint32_t callback;
    uint32_t user_data;
    uint32_t end;
    uint32_t common_mode;
    unsigned buffers;
#if GUEST_HAS_AUDIO_PLAYBACK
    AudioBuffer samples[3];
    unsigned pending[3], head, count, submitted;
    uint32_t timer_data;
    double fire_date, interval;
    bool timer_created, timer_active, playing;
#endif
} AudioQueue;
#endif
#if GUEST_HAS_SESSION
typedef struct {
    ALooper *looper;
    int route_event;
    uint32_t callback;
    uint32_t user_data;
    uint32_t category;
    bool active;
    bool foreground;
    bool interrupted;
    bool disconnected;
} AudioSession;
#endif
#if GUEST_HAS_EAGL
typedef struct {
    ASensorManager *manager;
    ASensorEventQueue *queue;
    const ASensor *sensor;
    uint32_t singleton, acceleration, delegate;
    int32_t interval_us;
    int64_t timestamp, due;
#if GUEST_WIDE_PROJECTION_POINT
    int64_t rotation_checked;
#endif
    unsigned delivered;
    bool enabled;
#if defined(IFUSE_ISOLATED_SENSOR_TEST) && defined(IFUSE_GRAPHICS_PROBE)
    bool test_timeline_active;
    uint32_t test_timeline_start;
#endif
} Accelerometer;

#if GUEST_HAS_FRAME_LIFECYCLE
typedef struct {
    uint32_t address, stride, bytes, type, components;
} GuestVertexArray;
#endif

typedef struct {
    EGLDisplay display;
    EGLConfig config;
    EGLContext context;
    EGLSurface surface;
    EGLint visual, width, height;
    EGLint drawable_height;
#ifdef IFUSE_HD_EXPERIMENT
    int raster_scale;
    unsigned hd_samples_requested;
    bool hd_depth24_requested;
    GLuint hd_msaa_color, hd_msaa_depth, hd_msaa_resolve;
#ifdef IFUSE_HD_MODERN
    unsigned hd_hud_kind;
    int32_t hd_hud_x, hd_hud_y;
    unsigned hd_hud_fraction;
    float hd_hud_dx, hd_hud_dy, hd_podium_residue;
    FILE *hd_hud_trace;
    bool hd_hud_baseline;
    HdModels *hd_models;
    HdStaticModel *hd_shield_model;
    HdReplacementDraw hd_shield_draw;
    GLuint hd_shield_texture;
    bool hd_shield_reported;
    struct {
        const uint8_t *rgba, *atc;
        GLuint name;
        uint32_t width, height, rows;
        GLenum atc_format;
        size_t atc_prefetched;
        bool queued;
    } hd_model_atlases[64];
    unsigned hd_model_atlas_pending;
    bool hd_atc_checked, hd_atc_available;
    struct HdSceneRegistry *hd_scene_registry;
    bool hd_scene_registry_opened, hd_scene_skip;
    bool hd_scene_server[5];
    GLint hd_scene_env;
    uint32_t hd_scene_first, hd_scene_batch;
    bool hd_adven_deck_batch;
    unsigned hd_scene_instance;
    uint32_t hd_model, hd_model_batch;
    GLuint hd_crate_textures[2];
    GLuint hd_fairy_rail_texture;
    bool hd_fairy_rail_submitted;
    uint32_t hd_mask_mesh, hd_mask_frame;
    unsigned hd_mask_next_material;
    bool hd_scene_model;
    uint32_t hd_model_capture_budget;
    struct { uint32_t batch, body; unsigned wheel; bool in_race; } hd_model_capture_seen[128];
    uint32_t hd_capture_body_batch;
    unsigned hd_model_capture_epoch;
    bool hd_model_capture_requested;
    struct { uint32_t mesh, count, last_frame; bool in_race; } hd_pose_samples[64];
    bool hd_capture_scene_models;
    unsigned hd_skin_draw_reports, hd_skin_fallbacks;
    FILE *hd_vehicle_trace;
    unsigned hd_vehicle_trace_rows;
    uint32_t hd_trace_cart;
    uint32_t hd_trace_cart_data;
    unsigned hd_trace_wheel;
    uint32_t hd_race_carts[6];
    unsigned hd_lod_frame, hd_lod_view_frame, hd_lod_warm_cursor, hd_pilot_warm_cursor;
    float hd_lod_vertical;
    bool hd_lod_warm_done, hd_pilot_warm_done, hd_lod_baseline, hd_default_pilot_queued;
    bool hd_copy_present;
    GLuint hd_drawable_texture;
    struct { uint32_t cart; unsigned frame, level; } hd_lod_carts[6];
    const uint8_t *hd_wheel_chassis;
    unsigned hd_wheel_chassis_frame;
    uint32_t hd_wheel_chassis_mesh, hd_wheel_chassis_cart;
    GLenum hd_alpha_function;
    GLfixed hd_alpha_reference;
    struct {
        uint32_t cart, layout, frame;
        const HdExhaustOutlet *outlets;
    } hd_exhaust_bindings[16];
    unsigned hd_exhaust_reports, hd_skin_variant_reports;
    struct { uint32_t mesh; unsigned reason, reports; bool repair_reported; } hd_podium_draw[3];
    bool hd_podium_cortex_reported;
    int32_t hd_boost_width, hd_boost_length;
    GLfixed hd_boost_vertices[8][3];
    GLuint hd_effect_source, hd_effect_atlas;
    GLuint hd_course_flame;
    bool hd_effect_atlas_attempted;
    unsigned hd_effect_draw_report;
    struct {
        const void *vertices;
        GLuint buffers[2];
#ifdef IFUSE_HD_SKIN_VBO
        GLuint skin_buffer;
        uint32_t skin_size;
        uint64_t skin_revision;
        bool skin_failed;
#endif
        bool rejected, logged, buffers_attempted;
    } hd_model_draw_state[256];
#ifdef IFUSE_HD_SKIN_VBO
    uint32_t hd_skin_vbo_bytes;
#ifdef IFUSE_HD_MODEL_DIAGNOSTICS
    bool hd_diagnostic_skin_vbo;
#endif
#endif
    struct { const void *key; GLuint name; } hd_model_index_buffers[256];
#endif
#endif
#ifdef IFUSE_VISIBILITY_TEST
    GLuint comparison_fbo[4], comparison_color[4], comparison_depth[4];
    unsigned comparison_frames;
    uint64_t comparison_poll_after;
#endif
    bool expand_view;
    int display_rotation;
    GLenum matrix_mode;
    unsigned wide_overlay_passes;
#if GUEST_WIDE_HUD_RIGHT
    int hud_shift;
    bool results_anchor_logged;
    bool podium_anchor_logged;
    int podium_confirm_offset;
    DisplayControlBounds podium_confirm_bounds;
    uint32_t menu_frame_width_address;
    GLint view_x, view_y;
    GLsizei view_width, view_height;
    GLint guest_view_y;
    GLsizei guest_view_height;
    bool wide_guest_projection_logged;
#if GUEST_WIDE_PAUSE_VEIL_BEGIN
    bool wide_pause_veil;
#endif
#if GUEST_WIDE_MAP_BEGIN
    GLfixed minimap_scale, minimap_x, minimap_y;
    GLfixed minimap_saved_projection[16];
#ifdef IFUSE_ADAPTIVE_CONTROLS
    DisplayRect minimap_scissor;
#endif
#endif
#if GUEST_WORLD_SKY_ANGLES
    uint32_t sky_azimuth, sky_object;
    unsigned sky_sampled_octants[3];
    unsigned sky_angular_strips;
    GLfixed sky_translation, sky_vertical_translation, sky_scale_x, sky_scale_y;
    GLfixed sky_focal_x, sky_focal_y, sky_projection_x, sky_projection_y;
    GLfixed sky_world_x[3], sky_world_z[3];
    GLenum active_texture;
#endif
#if GUEST_VIEW_DEPTH_TEST_COURSE
    uint32_t view_far_original, view_far_candidate;
    bool view_far_observed, view_far_scene_observed, view_far_projection_observed;
    unsigned view_bucket_rejects, view_bucket_last_frame;
#endif
    GLint scissor[4];
    bool scissor_enabled, depth_write_disabled;
    bool wide_menu_clear_logged, wide_game_clear_logged;
#if GUEST_WIDE_PORTAL_BEGIN
    WidePortalState portal;
#endif
#if GUEST_WIDE_VISIBILITY_RESET
    WideVisibility visibility;
#endif
#endif
    PFNGLGENFRAMEBUFFERSOESPROC gen_fbo;
    PFNGLGENRENDERBUFFERSOESPROC gen_rbo;
    PFNGLBINDFRAMEBUFFEROESPROC bind_fbo;
    PFNGLBINDRENDERBUFFEROESPROC bind_rbo;
    PFNGLGETRENDERBUFFERPARAMETERIVOESPROC get_rbo;
    PFNGLRENDERBUFFERSTORAGEOESPROC storage_rbo;
    PFNGLFRAMEBUFFERRENDERBUFFEROESPROC attach_rbo;
    PFNGLCHECKFRAMEBUFFERSTATUSOESPROC status_fbo;
    uint32_t layer, dictionary, boolean[2], guest_context, thread, keys[3];
    uint32_t view;
    bool opaque, configured, retain_backing;
    unsigned clear_count;
#if GUEST_HAS_FRAME_LIFECYCLE
    EGLContext presentation_context;
    GLuint presentation_texture;
    int presentation_sampler_scale;
    bool presentation_npot;
    GuestVertexArray vertices;
#ifdef GUEST_FRAME_GL_NORMALS
    GuestVertexArray normals;
    bool normals_enabled;
#endif
#if GUEST_HAS_TITLE_RENDER
    GuestVertexArray texcoords[2];
    bool texcoords_enabled[2];
    unsigned client_texture;
    EGLint surface_width, surface_height;
    DisplayInsets surface_insets;
    unsigned rotation_refresh_polls;
    PresentationViewport presentation;
    int hud_margin_left, hud_margin_right;
    int hud_margin_pause, hud_margin_rank;
    int hud_hard_left, hud_cutout_count; /* -1 if Android has not supplied the rectangles. */
    DisplayControlBounds hud_cutouts[4];
    bool geometry_dirty;
    unsigned geometry_poll_frames;
    GLint drawable_limit;
    GLuint bound_fbo, bound_rbo, drawable_fbo, color_rbo, depth_rbo;
    GLenum depth_format;
    int presentation_texture_width, presentation_texture_height;
#endif
#if GUEST_HAS_GLYPH_RENDER
    GuestVertexArray colors;
    bool colors_enabled;
#endif
    unsigned draw_count, presentation_count;
#ifdef IFUSE_GRAPHICS_PROBE
    struct {
        FILE *motion, *draw;
        uint64_t frame_begin, expirations, last_request_check;
        uint32_t updates, frames, matrix_hash, matrix_count;
        bool rendering, game_frame, have_view, have_pose;
        GLfixed view[16];
        uint32_t fraction, engine_state;
        int32_t camera[9], cart[6][10];
        int32_t frozen_camera[10], saved_camera[10];
        uint32_t frozen_camera_address;
#ifdef IFUSE_HD_REPLAY_PROBE
        uint64_t rng_state;
        uint32_t rng_calls, rng_invalid, camera_cell;
#endif
#if GUEST_WIDE_VISIBILITY_RESET
        uint32_t visibility_cell, visibility_leaf;
        bool visibility_baseline, visibility_reported, visibility_draw_reported;
#endif
        GLint pixel_x, pixel_y;
        uint8_t pixel[4];
    } probe;
#endif
#endif
#if GUEST_HAS_VFS_TEXTURE
    unsigned texture_upload_count;
#if GUEST_HAS_VFS_PNG_DECODE
    GLenum texture_upload_error;
#endif
#endif
} Graphics;

static int drawable_scale(const Graphics *g) {
#ifdef IFUSE_HD_EXPERIMENT
    return g->raster_scale > 0 ? g->raster_scale : 1;
#else
    (void)g;
    return 1;
#endif
}

static inline void drawable_viewport(const Graphics *g, GLint x, GLint y, GLsizei width, GLsizei height) {
    const int scale = drawable_scale(g);
    glViewport(x * scale, y * scale, width * scale, height * scale);
}

static inline void drawable_scissor(const Graphics *g, GLint x, GLint y, GLsizei width, GLsizei height) {
    const int scale = drawable_scale(g);
    glScissor(x * scale, y * scale, width * scale, height * scale);
}

#ifdef IFUSE_VISIBILITY_TEST
static void draw_comparison(Graphics *g, GLenum mode, GLint first, GLsizei count,
                            GLenum type, const void *indices, GLbitfield clear) {
    if (!g->comparison_frames || g->bound_fbo != g->drawable_fbo) return;
    GLint viewport[4], scissor[4];
    glGetIntegerv(GL_VIEWPORT, viewport);
    glGetIntegerv(GL_SCISSOR_BOX, scissor);
    const int source = drawable_scale(g);
    for (int i = 0; i < 4; ++i) {
        const int scale = i + 1;
        g->bind_fbo(GL_FRAMEBUFFER_OES, g->comparison_fbo[i]);
        glViewport(viewport[0] / source * scale, viewport[1] / source * scale,
                   viewport[2] / source * scale, viewport[3] / source * scale);
        glScissor(scissor[0] / source * scale, scissor[1] / source * scale,
                  scissor[2] / source * scale, scissor[3] / source * scale);
        if (clear) glClear(clear);
        else if (indices) glDrawElements(mode, count, type, indices);
        else glDrawArrays(mode, first, count);
    }
    g->bind_fbo(GL_FRAMEBUFFER_OES, g->bound_fbo);
    glViewport(viewport[0], viewport[1], viewport[2], viewport[3]);
    glScissor(scissor[0], scissor[1], scissor[2], scissor[3]);
}
#define COMPARE_DRAW(...) draw_comparison(g, __VA_ARGS__)
#else
#define COMPARE_DRAW(...) ((void)0)
#endif
#if GUEST_HAS_TITLE_RENDER
static PresentationViewport presentation_viewport(const Graphics *g);
#endif
#endif

#if GUEST_HAS_TOUCH
enum { MAX_TOUCHES = 16 };

typedef struct {
    uint32_t address;
    int32_t pointer;
    float point[2];
    bool active;
#if GUEST_WIDE_HUD_RIGHT && defined(IFUSE_SCENE_CADENCE) && defined(IFUSE_ADAPTIVE_CONTROLS)
    int podium_offset;
#endif
} TouchPoint;
#endif

typedef struct {
    ANativeActivity *activity;
#ifdef IFUSE_HD_EXPERIMENT
    bool hd_enabled, hd_upload_trace, hd_managed_packs;
    char hd_graphics_root[512], hd_models_root[512];
    unsigned hd_upload_dumped;
    bool hd_visibility, hd_mipmaps;
    unsigned hd_anisotropy;
#ifdef IFUSE_HD_MODERN
    unsigned hd_hud_ink_logged;
#endif
    GLuint hd_world_mipmap_names[512];
    unsigned hd_world_mipmap_count;
    bool hd_aniso_rejected;
    int64_t hd_last_vfs_seek;
#ifdef IFUSE_HD_MODERN
    uint32_t hd_scene_vfs_offset;
#endif
    bool hd_egypt1_track, hd_adven1_track, hd_menu_track;
    AAsset *hd_asset;
    const uint8_t *hd_pack;
    size_t hd_pack_size;
    bool hd_asset_attempted;
    GLuint hd_texture0, hd_minimap_texture, hd_hud_icons, hd_cutout_name;
    GLuint hd_font_textures[7];
    unsigned hd_font_draw_logged, hd_icon_draw_logged;
    GLenum hd_blend_src, hd_blend_dst;
    bool hd_alpha_test, hd_blend_enabled;
    bool hd_minimap_in_pass, hd_minimap_draw_logged;
    GLuint hd_start_lights_texture;
    GLuint hd_adven_deck_texture[2], hd_adven_deck_source[2];
    bool hd_adven_deck_upload;
#ifdef IFUSE_VISIBILITY_TEST
    unsigned test_view_depth;
#endif
#endif
    ANativeWindow *native_window;
#ifdef IFUSE_HD_MODEL_DIAGNOSTICS
    unsigned hd_diagnostic_mask;
    bool hd_diagnostic_fixed_workload;
#endif
    GuestState guest;
#if GUEST_HAS_GL_ROM_DATA
    struct {
        uint64_t key;
        const void *source;
    } readonly_ranges[512];
#endif
#if GUEST_HAS_MOVIE
    Object objects[64];
#else
    Object objects[GUEST_HAS_EAGL ? 32 : 16];
#endif
    uint32_t pools[8];
    uint32_t heap;
    uint32_t application;
    uint32_t delegate;
    uint32_t screen;
    uint32_t window;
#if GUEST_HAS_MOVIE
    struct {
        uint32_t controller, observer, selector, name, center, white, notification;
        uint32_t background, scaling;
        bool active, consume_touch;
    } movie;
#endif
#if GUEST_HAS_FRAME_LIFECYCLE
    ALooper *frame_looper;
    int frame_timer_fd;
    int64_t frame_timer_period;
    bool frame_timer_halted;
#ifdef IFUSE_SCENE_CADENCE
    FrameScene frame_scene, observed_frame_scene;
#endif
#if GUEST_APPLICATION_EXIT
    bool application_exit_started;
    bool application_exit_requested;
    unsigned shutdown_texture_deletions;
#endif
    uint32_t frame_timer;
    double guest_frame_interval;
#ifdef IFUSE_ISOLATED_GRAPHICS_TEST
    uint64_t next_graphics_poll_ns;
#endif
    bool window_is_key;
    bool high_frame_rate;
#ifdef IFUSE_GRAPHICS_MENU
    uint32_t graphics_menu_storage, graphics_menu_pending;
#endif
#endif
#if GUEST_HAS_TOUCH
    AInputQueue *input_queue;
    TouchPoint touch_points[MAX_TOUCHES];
    uint32_t touch_set, touch_mutation, touch_items[MAX_TOUCHES];
    unsigned touch_count;
#ifdef IFUSE_ADAPTIVE_CONTROLS
    uint32_t adaptive_screen;
    struct {
        DisplayControlBounds *target;
        DisplayControlBounds before;
    } adaptive_triggers[DISPLAY_MOVED_TRIGGER_LIMIT];
    unsigned adaptive_trigger_count;
#endif
#endif
#if GUEST_HAS_BUNDLE
    int bundle_fd;
    uint32_t bundle;
    uint32_t bundle_path;
    char resource_path[GUEST_PATH_BUFFER];
#endif
#if GUEST_HAS_CPP
    uint32_t sjlj_head;
    uint32_t cpp_heap_used;
#if GUEST_FRAME_PROFILE
    uint32_t cpp_profile_allocations;
    uint32_t cpp_profile_frees;
#endif
#if GUEST_HAS_VFS_SKIN
    CppAllocation cpp_allocations[GUEST_HEAP_ALLOCATION_SLOTS];
    GuestFreeList cpp_free_list;
    uint32_t cpp_reused;
#elif GUEST_HAS_VFS_KARTS
    CppAllocation cpp_allocations[4096];
#else
    CppAllocation cpp_allocations[GUEST_HAS_VFS_FONTS ? 64 : GUEST_HAS_SESSION ? 32 : 8];
#endif
#endif
#if GUEST_HAS_VFS
    int archive_fd;
#endif
#if GUEST_HAS_VFS_MEMBERS
    int loose_font_fd;
    char loose_resource_path[GUEST_PATH_BUFFER];
#endif
#if GUEST_HAS_VFS_PREFERENCES
    int settings_directory;
    int settings_write_fd;
    uint32_t settings_written;
    char settings_temporary[48];
#if GUEST_HAS_RECORD_PERSISTENCE
    char record_file[12];
#endif
#endif
#if GUEST_HAS_VFS_MESH
    uint32_t traced_mesh;
#endif
#if GUEST_HAS_AUDIO
    AudioQueue audio;
#endif
#if GUEST_HAS_SESSION
    AudioSession session;
#endif
#if GUEST_HAS_EAGL
    Accelerometer accelerometer;
    Graphics graphics;
#endif
    unsigned pool_count;
    bool started;
} Runtime;

#ifdef IFUSE_HD_EXPERIMENT
static const char *hd_pack_root(const Runtime *rt, bool models) {
    if (!rt->hd_managed_packs) return rt->activity->internalDataPath;
    const char *root = models ? rt->hd_models_root : rt->hd_graphics_root;
    return *root ? root : NULL;
}
#endif

typedef enum {
    ALLOCATE, INIT_OBJECT, INIT_POOL, HIDE_STATUS_BAR, DISABLE_IDLE_TIMER,
    MAIN_SCREEN, SCREEN_BOUNDS, INIT_WINDOW, FINISH_LAUNCHING,
#if GUEST_HAS_DISPLAY
    INIT_EAGL_VIEW,
#endif
#if GUEST_HAS_BUNDLE
    MAIN_BUNDLE, RESOURCE_PATH, DELETE_LAST_COMPONENT, GET_C_STRING, APPEND_STRING,
#endif
} MethodKind;

typedef struct {
    uint32_t cls;
    uint32_t selector;
    bool class_method;
    MethodKind kind;
    const char *name;
} Method;

static const Method methods[] = {
    {ROOT_CLASS, GUEST_SEL_ALLOC, true, ALLOCATE, "alloc"},
    {ROOT_CLASS, GUEST_SEL_INIT, false, INIT_OBJECT, "init"},
    {GUEST_POOL_CLASS, GUEST_SEL_INIT, false, INIT_POOL, "init"},
    {APPLICATION_CLASS, GUEST_SEL_STATUS, false, HIDE_STATUS_BAR, "setStatusBarHidden:"},
    {APPLICATION_CLASS, GUEST_SEL_IDLE, false, DISABLE_IDLE_TIMER, "setIdleTimerDisabled:"},
    {GUEST_SCREEN_CLASS, GUEST_SEL_MAIN_SCREEN, true, MAIN_SCREEN, "mainScreen"},
    {GUEST_SCREEN_CLASS, GUEST_SEL_BOUNDS, false, SCREEN_BOUNDS, "bounds"},
    {GUEST_WINDOW_CLASS, GUEST_SEL_INIT_FRAME, false, INIT_WINDOW, "initWithFrame:"},
    {GUEST_DELEGATE_CLASS, GUEST_SEL_LAUNCH, false, FINISH_LAUNCHING, "applicationDidFinishLaunching:"},
#if GUEST_HAS_DISPLAY
    {GUEST_VIEW_CLASS, GUEST_SEL_INIT_FRAME, false, INIT_EAGL_VIEW, "initWithFrame:"},
#endif
#if GUEST_HAS_BUNDLE
    {GUEST_BUNDLE_CLASS, GUEST_SEL_MAIN_BUNDLE, true, MAIN_BUNDLE, "mainBundle"},
    {GUEST_BUNDLE_CLASS, GUEST_SEL_RESOURCE_PATH, false, RESOURCE_PATH, "resourcePath"},
    {STRING_CLASS, GUEST_SEL_DELETE_LAST, false, DELETE_LAST_COMPONENT, "stringByDeletingLastPathComponent"},
    {STRING_CLASS, GUEST_SEL_GET_C_STRING, false, GET_C_STRING, "getCString:"},
    {STRING_CLASS, GUEST_SEL_APPEND_STRING, false, APPEND_STRING, "stringByAppendingString:"},
#endif
};

static void *guest_memory(Runtime *rt, uint32_t address, size_t size) {
    uint32_t offset = address - GUEST_BASE;
    if (offset > GUEST_SIZE || size > GUEST_SIZE - offset) return NULL;
    return rt->guest.memory + offset;
}

#if GUEST_HAS_GL_ROM_DATA
extern const void *guest_readonly_range(uint32_t address, uint32_t size);
#endif

#if GUEST_HAS_FRAME_LIFECYCLE || GUEST_HAS_VFS_DECODE
static const void *guest_readable_memory(Runtime *rt, uint32_t address, size_t size) {
    const void *source = guest_memory(rt, address, size);
#if GUEST_HAS_GL_ROM_DATA
    if (!source && size && size <= UINT32_MAX) {
        // Guest ROM mappings are immutable for the lifetime of this runtime.
        const uint64_t key = ((uint64_t)address << 32) | (uint32_t)size;
        const uint32_t hash = (address ^ (address >> 13)) * 0x9e3779b1u ^ (uint32_t)size * 0x85ebca6bu;
        const unsigned slot = (hash ^ (hash >> 16)) & 511u;
        if (rt->readonly_ranges[slot].key != key) {
            rt->readonly_ranges[slot].source = guest_readonly_range(address, (uint32_t)size);
            rt->readonly_ranges[slot].key = key;
        }
        source = rt->readonly_ranges[slot].source;
    }
#endif
    return source;
}
#endif

static void word(Runtime *rt, uint32_t address, uint32_t value) {
    memcpy(guest_memory(rt, address, sizeof value), &value, sizeof value);
}

static const Class *find_class(uint32_t address) {
    for (size_t i = 0; i < sizeof classes / sizeof *classes; ++i) {
        if (classes[i].address == address) return &classes[i];
    }
    return NULL;
}

static Object *find_object(Runtime *rt, uint32_t address) {
    if (!address) return NULL;
    for (size_t i = 0; i < sizeof rt->objects / sizeof *rt->objects; ++i) {
        if (rt->objects[i].address == address) return &rt->objects[i];
    }
    return NULL;
}

static uint32_t allocate(Runtime *rt, const Class *cls) {
    if (!cls || cls->size < sizeof(uint32_t)) return 0;
    uint32_t address = rt->heap;
#if GUEST_HAS_EAGL
    if (address >= GUEST_BASE + 0x3800u || cls->size > GUEST_BASE + 0x3800u - address) return 0;
#endif
    void *memory = guest_memory(rt, address, cls->size);
    if (!memory) return 0;
    for (size_t i = 0; i < sizeof rt->objects / sizeof *rt->objects; ++i) {
        if (rt->objects[i].address) continue;
        memset(memory, 0, cls->size);
        word(rt, address, cls->address);
        rt->objects[i] = (Object){.address = address, .cls = cls->address};
        rt->heap += (cls->size + 7u) & ~7u;
        return address;
    }
    __android_log_print(ANDROID_LOG_ERROR, TAG, "Objective-C object table exhausted allocating %s", cls->name);
    return 0;
}

static const Method *lookup(const Class *cls, uint32_t selector, bool class_method) {
    for (; cls; cls = find_class(cls->superclass)) {
        for (size_t i = 0; i < sizeof methods / sizeof *methods; ++i) {
            const Method *method = &methods[i];
            if (cls->address == method->cls && selector == method->selector &&
                class_method == method->class_method) return method;
        }
    }
    return NULL;
}

static bool push_pool(Runtime *rt, uint32_t pool) {
    Object *object = find_object(rt, pool);
    if (!object || object->cls != GUEST_POOL_CLASS ||
        rt->pool_count == sizeof rt->pools / sizeof *rt->pools) return false;
    for (unsigned i = 0; i < rt->pool_count; ++i) {
        if (rt->pools[i] == pool) return false;
    }
    rt->pools[rt->pool_count++] = pool;
    return true;
}

static uint32_t create(Runtime *rt, uint32_t cls) {
    const Class *type = find_class(cls);
    const Method *alloc = lookup(type, GUEST_SEL_ALLOC, true);
    const Method *init = lookup(type, GUEST_SEL_INIT, false);
    if (!alloc || !init || alloc->kind != ALLOCATE) return 0;
    uint32_t address = allocate(rt, type);
    if (!address || (init->kind == INIT_POOL && !push_pool(rt, address))) return 0;
    return address;
}

static bool drain_empty_bootstrap_pool(Runtime *rt, uint32_t pool) {
    if (!rt->pool_count || rt->pools[rt->pool_count - 1] != pool) return false;
    Object *object = find_object(rt, pool);
    if (!object) return false;
    rt->pools[--rt->pool_count] = 0;
    word(rt, pool, 0);
    *object = (Object){0};
    return true;
}

static void enter(GuestState *guest, uint32_t address) {
    guest->r[15] = address & ~1u;
    guest->cpsr = (guest->cpsr & ~THUMB_FLAG) | ((address & 1u) ? THUMB_FLAG : 0u);
}

#if GUEST_HAS_BUNDLE
static uint32_t make_string(Runtime *rt, const char *text, size_t length) {
    if (length >= GUEST_PATH_BUFFER - 1) return 0;
    char *copy = strndup(text, length);
    if (!copy) return 0;
    uint32_t result = allocate(rt, find_class(STRING_CLASS));
    if (result) find_object(rt, result)->string = copy;
    else free(copy);
    return result;
}

static bool open_bundle(Runtime *rt) {
#if GUEST_HAS_CPP
    const char *root = rt->activity->internalDataPath;
#else
    const char *root = rt->activity->externalDataPath;
#endif
    if (!root) return false;
    int length = snprintf(rt->resource_path, sizeof rt->resource_path, "%s/Payload/iFuse.app", root);
    if (length < 0 || (size_t)length >= sizeof rt->resource_path - sizeof "/Documents/") return false;
    int directory_flags = O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW;
    int external = open(root, directory_flags);
    if (external < 0) return false;
    int payload = openat(external, "Payload", directory_flags);
    close(external);
    if (payload < 0) return false;
    int bundle = openat(payload, "iFuse.app", directory_flags);
    int info = bundle < 0 ? -1 : openat(bundle, "Info.plist", O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    struct stat metadata;
    char header[8];
    bool valid = info >= 0 && fstat(info, &metadata) == 0 && S_ISREG(metadata.st_mode) &&
                 read(info, header, sizeof header) == sizeof header &&
                 (!memcmp(header, "bplist00", sizeof header) || !memcmp(header, "<?xml", 5));
    if (info >= 0) close(info);
    if (valid) {
        if (mkdirat(payload, "Documents", 0700) != 0 && errno != EEXIST) valid = false;
        int docs = valid ? openat(payload, "Documents", directory_flags) : -1;
        valid = docs >= 0;
        if (docs >= 0) close(docs);
    }
    close(payload);
    if (!valid) {
        if (bundle >= 0) close(bundle);
        return false;
    }
    rt->bundle_fd = bundle;
    __android_log_print(ANDROID_LOG_INFO, TAG, "bundle Info.plist header verified size=%lld resourcePath=%s",
                        (long long)metadata.st_size, rt->resource_path);
    return true;
}

static const char *guest_c_string(Runtime *rt, uint32_t address) {
    const char *value = guest_memory(rt, address, 1);
    if (!value) return NULL;
    size_t remaining = GUEST_SIZE - (address - GUEST_BASE);
    if (remaining > GUEST_PATH_BUFFER) remaining = GUEST_PATH_BUFFER;
    return memchr(value, '\0', remaining) ? value : NULL;
}

static bool dispatch_bundle_libc(Runtime *rt, uint32_t target) {
    uint32_t *r = rt->guest.r;
    uint32_t site = (r[14] & ~1u) - 4u;
    if (target == GUEST_STRLEN_STUB) {
        const char *value = guest_c_string(rt, r[0]);
        if (!value) return false;
        r[0] = (uint32_t)strlen(value);
        __android_log_print(ANDROID_LOG_INFO, TAG, "guest=%08x strlen length=%u", site, r[0]);
    } else {
        bool app_path = r[0] == GUEST_APP_ENV;
        if ((!app_path && r[0] != GUEST_SAVE_ENV) || rt->bundle_fd < 0) return false;
        const char *name = app_path ? "FUSEAPPPATH" : "FUSEAPP_SAVEPATH";
        const char *value = guest_c_string(rt, r[1]);
        const char *slash = strrchr(rt->resource_path, '/');
        size_t prefix = app_path ? strlen(rt->resource_path) : (size_t)(slash - rt->resource_path);
        if (!value || strncmp(rt->resource_path, value, prefix) ||
            strcmp(value + prefix, app_path ? "/" : "/Documents/")) return false;
        int result = setenv(name, value, r[2] != 0);
        r[0] = (uint32_t)result;
        if (result != 0 || !getenv(name) || strcmp(getenv(name), value)) return false;
        __android_log_print(ANDROID_LOG_INFO, TAG, "guest=%08x setenv %s=%s", site, name, value);
    }
    enter(&rt->guest, r[14]);
    return true;
}
#endif

#if GUEST_HAS_CPP
/* The ARM32 SjLj context begins with a pointer to the preceding context.
 * Keep that linked list in the guest stack, with its head in this launch thread.
 * Landing pads are guest addresses and cannot be raised via the host unwinder.
 */
static bool dispatch_sjlj(Runtime *rt, bool registering) {
    uint32_t *r = rt->guest.r;
    uint32_t address = r[0];
    const void *bytes = guest_memory(rt, address, 11 * sizeof(uint32_t));
    if (!bytes || address % 4) return false;
    uint32_t frame[11];
    memcpy(frame, bytes, sizeof frame);
    uint32_t previous = frame[0];
    if (registering) {
#if GUEST_HAS_AUDIO
        bool valid_metadata = frame[7] >= GUEST_LSDA_BASE && frame[7] < GUEST_LSDA_END &&
                              (frame[9] & 1u) && frame[9] >= GUEST_TEXT_BASE && frame[9] < GUEST_TEXT_END;
#else
        bool valid_metadata = frame[7] == GUEST_MANAGER_LSDA && frame[9] == 0x7e1ddu;
#endif
        if (rt->sjlj_head == address || frame[6] != GUEST_PERSONALITY ||
            !valid_metadata || frame[10] != r[13]) return false;
        previous = rt->sjlj_head;
        word(rt, address, previous);
        rt->sjlj_head = address;
    } else {
        if (rt->sjlj_head != address ||
            (frame[0] != 0 && (!guest_memory(rt, frame[0], sizeof frame) || frame[0] <= address))) return false;
        rt->sjlj_head = frame[0];
    }
    __android_log_print(ANDROID_LOG_INFO, TAG,
                        "guest=%08x SjLj %s context=%08x prev=%08x head=%08x personality=%08x lsda=%08x",
                        (r[14] & ~1u) - 4u, registering ? "Register" : "Unregister", address,
                        previous, rt->sjlj_head, frame[6], frame[7]);
    enter(&rt->guest, r[14]);
    return true;
}

static bool dispatch_cpp_allocator(Runtime *rt, bool allocating) {
    uint32_t *r = rt->guest.r;
    uint32_t site = (r[14] & ~1u) - 4u;
    if (allocating) {
        uint32_t limit = GUEST_HAS_AUDIO ? 0x8000u : 0x1000u;
        uint32_t length = r[0];
#if GUEST_HAS_VFS_KARTS
        if (length > GUEST_SIZE) goto out_of_memory;
        // Zero-size requests still receive a distinct, freeable allocation.
        if (!length) length = 1;
#elif GUEST_HAS_VFS
        if (length > (GUEST_HAS_VFS_FONTS ? 0x40000u : 0x8000u)) return false;
#else
        if (length == 0 || length > limit) return false;
#endif
        if (!length) return false;
        uint32_t aligned = (length + 7u) & ~7u;
        uint32_t offset = rt->cpp_heap_used;
        if (GUEST_HAS_AUDIO && offset <= 0x1000u && aligned > 0x1000u - offset) offset = 0x4000u;
#if GUEST_HAS_VFS
        if (offset > limit || aligned > limit - offset) {
            if (offset < 0x10000u) offset = 0x10000u;
            limit = GUEST_GL_EXTENSION_BUFFER_OFFSET;
        }
#if GUEST_HAS_VFS_DECODE
        if (offset > limit || aligned > limit - offset) {
            if (offset < 0x20000u) offset = 0x20000u;
            limit = GUEST_SIZE;
        }
#endif
#endif
        bool extends_heap = aligned <= limit && offset <= limit - aligned;
#if !GUEST_HAS_VFS_SKIN
        if (!extends_heap) {
#if GUEST_HAS_VFS_KARTS
            goto out_of_memory;
#else
            return false;
#endif
        }
#endif
        for (size_t i = 0; i < sizeof rt->cpp_allocations / sizeof *rt->cpp_allocations; ++i) {
            CppAllocation *allocation = &rt->cpp_allocations[i];
            if (allocation->address) continue;
#if GUEST_HAS_VFS_SKIN
            if (!extends_heap) {
                if (!guest_heap_reuse(&rt->cpp_free_list, aligned, &offset)) goto out_of_memory;
                if (++rt->cpp_reused <= 8) {
                    __android_log_print(ANDROID_LOG_INFO, TAG, "guest heap reused offset=%x size=%x top=%x",
                                        offset, aligned, rt->cpp_heap_used);
                }
            }
#endif
            uint32_t address = GUEST_BASE + offset;
            if (extends_heap) rt->cpp_heap_used = offset + aligned;
            *allocation = (CppAllocation){address, length};
            r[0] = address;
#if GUEST_FRAME_PROFILE
            ++rt->cpp_profile_allocations;
#endif
#if !GUEST_HAS_VFS_SKIN
            __android_log_print(ANDROID_LOG_INFO, TAG, "guest=%08x malloc size=%x result=%08x",
                                site, length, address);
#endif
            enter(&rt->guest, r[14]);
            return true;
        }
#if GUEST_HAS_VFS_KARTS
out_of_memory:
        __android_log_print(ANDROID_LOG_ERROR, TAG, "guest=%08x malloc exhausted size=%x top=%x",
                            site, length, rt->cpp_heap_used);
        r[0] = 0;
        enter(&rt->guest, r[14]);
        return true;
#endif
    } else {
#if GUEST_HAS_VFS_KARTS
        if (!r[0]) {
            enter(&rt->guest, r[14]);
            return true;
        }
#endif
        for (size_t i = 0; i < sizeof rt->cpp_allocations / sizeof *rt->cpp_allocations; ++i) {
            CppAllocation *allocation = &rt->cpp_allocations[i];
            if (allocation->address != r[0] || !allocation->address) continue;
            uint32_t aligned = (allocation->size + 7u) & ~7u;
#if GUEST_HAS_VFS_SKIN
            if (!guest_heap_release(&rt->cpp_free_list, &rt->cpp_heap_used, allocation->address - GUEST_BASE, aligned))
                return false;
#else
            if (allocation->address + aligned == GUEST_BASE + rt->cpp_heap_used) rt->cpp_heap_used -= aligned;
#endif
#ifdef IFUSE_HD_MODERN
            if (rt->graphics.hd_models)
                hd_models_forget(rt->graphics.hd_models, allocation->address,
                                 guest_memory(rt, allocation->address, aligned), aligned);
#endif
            *allocation = (CppAllocation){0};
#if GUEST_FRAME_PROFILE
            ++rt->cpp_profile_frees;
#endif
#if !GUEST_HAS_VFS_SKIN
            __android_log_print(ANDROID_LOG_INFO, TAG, "guest=%08x free address=%08x", site, r[0]);
#endif
            enter(&rt->guest, r[14]);
            return true;
        }
    }
    return false;
}

#if !GUEST_HAS_AUDIO
static void report_audio_open(Runtime *rt) {
    uint32_t manager = 0;
    uint32_t vptr = 0;
    uint32_t skeleton_vptr = 0;
    CppAllocation first = rt->cpp_allocations[0];
    CppAllocation second = rt->cpp_allocations[1];
    CppAllocation third = rt->cpp_allocations[2];
    memcpy(&manager, rt->guest.memory + GUEST_MANAGER_GLOBAL_OFFSET, sizeof manager);
    const void *first_object = guest_memory(rt, first.address, sizeof vptr);
    const void *second_object = guest_memory(rt, second.address, sizeof skeleton_vptr);
    if (first_object) memcpy(&vptr, first_object, sizeof vptr);
    if (second_object) memcpy(&skeleton_vptr, second_object, sizeof skeleton_vptr);
    const void *audio = guest_memory(rt, second.address + 36u + 0x14u, sizeof(uint32_t));
    const void *buffer = guest_memory(rt, third.address, third.size);
    const void *settings = guest_memory(rt, rt->guest.r[0], 20);
    uint32_t audio_buffer = 0;
    uint32_t audio_fields[5];
    if (audio) memcpy(&audio_buffer, audio, sizeof audio_buffer);
    if (!first_object || !second_object || !buffer || !settings || first.size != 0x220u ||
        second.size != 0xd34u || third.size != 0x8cu || audio_buffer != third.address ||
        manager != first.address || rt->sjlj_head || vptr != GUEST_MANAGER_VPTR ||
        skeleton_vptr != GUEST_SKELETON_VPTR) {
        __android_log_print(ANDROID_LOG_ERROR, TAG, "invalid C++ object state at PAudioPlayer::Open");
        return;
    }
    for (uint32_t i = 0; i < third.size; ++i) {
        if (((const uint8_t *)buffer)[i]) {
            __android_log_print(ANDROID_LOG_ERROR, TAG, "invalid PAllocZ contents at PAudioPlayer::Open");
            return;
        }
    }
    memcpy(audio_fields, settings, sizeof audio_fields);
    __android_log_print(ANDROID_LOG_INFO, TAG,
                        "manager=%08x vptr=%08x virtual-init=%08x skeleton=%08x vptr=%08x audio-buffer=%08x",
                        manager, vptr, GUEST_MANAGER_INIT_ENTRY, second.address, skeleton_vptr, audio_buffer);
    __android_log_print(ANDROID_LOG_INFO, TAG, "audio settings=%08x,%08x,%08x,%08x,%08x",
                        audio_fields[0], audio_fields[1], audio_fields[2], audio_fields[3], audio_fields[4]);
    __android_log_print(ANDROID_LOG_ERROR, TAG, "guest=0000388c uncompiled PAudioPlayer::Open");
}
#endif
#endif

#if GUEST_HAS_AUDIO
#define AUDIO_QUEUE_ADDRESS (GUEST_BASE + 0x8000u)
#if GUEST_HAS_SESSION
#define AUDIO_AMBIENT 0x616d6269u
#define AUDIO_MEDIA 0x6d656469u
#define AUDIO_NOT_INITIALIZED 0x21696e69u
#define AUDIO_ALREADY_INITIALIZED 0x696e6974u
#define AUDIO_CANNOT_ACTIVATE 0x21616374u
#define AUDIO_BAD_PROPERTY 0x2173697au
#define AUDIO_UNSUPPORTED_PROPERTY 0x7074793fu

static bool run_guest(Runtime *rt);
static int audio_route_event(int fd, int events, void *data);

#if GUEST_HAS_VFS_DECODE
static _Thread_local Runtime *trace_runtime;
#endif

#if GUEST_WIDE_PROJECTION_POINT
enum { WIDE_CANDLE_DEPTH = 1, WIDE_CANDLE_COLOR = 2, WIDE_MENU_FADE = 4 };

static unsigned wide_overlay_quad(Runtime *rt, const uint32_t r[16]) {
    const Graphics *g = &rt->graphics;
    if (g->drawable_height <= g->height || g->view_height != g->drawable_height ||
        r[0] != GL_TRIANGLE_FAN || r[1] || r[2] != 4 || (r[14] & ~1u) != 0x67b02u)
        return 0;
    const uint32_t *gles_frame = guest_memory(rt, r[7], 2 * sizeof *gles_frame);
    if (!gles_frame) return 0;
    const uint32_t call = gles_frame[1] & ~1u;
    if (call != 0x27c34u && call != 0x28a78u && call != 0x593c8u) return 0;
    const uint32_t *quad_frame = guest_memory(rt, gles_frame[0], 2 * sizeof *quad_frame);
    if (!quad_frame) return 0;
    const uint32_t caller = quad_frame[1] & ~1u;
    // The four depth-mask quads and four textured quads share the same opening.
    if (call == 0x27c34u)
        return (caller == 0x19374u || caller == 0x19394u || caller == 0x193c4u || caller == 0x193f0u)
            ? WIDE_CANDLE_DEPTH : 0;
    if (call == 0x28a78u)
        return (caller == 0x1924cu || caller == 0x19264u || caller == 0x1927cu || caller == 0x19294u)
            ? WIDE_CANDLE_COLOR : 0;

    // P3D::FillRect(PRect) and DrawSemiWindow, as called by DoFade/DoFadeIn.
    if (caller != 0x5941au) return 0;
    const uint32_t *rect_frame = guest_memory(rt, quad_frame[0], 2 * sizeof *rect_frame);
    if (!rect_frame || (rect_frame[1] & ~1u) != 0x29018u) return 0;
    const uint32_t *window_frame = guest_memory(rt, rect_frame[0], 2 * sizeof *window_frame);
    if (!window_frame) return 0;
    const uint32_t fade_call = window_frame[1] & ~1u;
    return (fade_call == 0x3139cu || fade_call == 0x31438u) ? WIDE_MENU_FADE : 0;
}

static void wide_clip_transform(const Graphics *g, GLint *logical, GLint *physical, GLint *offset) {
    const int margin = (g->drawable_height - g->height) / 2;
    *logical = g->guest_view_height > 0 ? g->guest_view_height : g->height;
    *physical = g->view_height > 0 ? g->view_height : g->drawable_height;
    *offset = g->view_height > 0 ? 2 * (g->guest_view_y + margin - g->view_y) + *logical - *physical : 0;
#if GUEST_WIDE_PAUSE_VEIL_BEGIN
    if (g->wide_pause_veil) {
        *logical = *physical;
        *offset = 0;
    }
#endif
#if GUEST_WIDE_PORTAL_BEGIN
    if (g->portal.active) {
        *logical = *physical;
        *offset = 0;
    }
#endif
}

static void widen_projection(const Graphics *g, GLfixed *matrix) {
    if (g->drawable_height <= g->height) return;
    GLint logical, physical, offset;
    wide_clip_transform(g, &logical, &physical, &offset);
    for (unsigned i = 1; i < 16u; i += 4u)
        matrix[i] = (GLfixed)(((int64_t)matrix[i] * logical + (int64_t)matrix[i + 2] * offset) / physical);
}

static void widen_guest_projection(Graphics *g, GLfixed *matrix) {
#if GUEST_WIDE_PORTAL_BEGIN
    if (g->portal.active) return; // The original portal projection already uses the expanded width.
#endif
    GLint logical, physical, offset;
    wide_clip_transform(g, &logical, &physical, &offset);
    const GLfixed original_x = matrix[0];
    // The software projection is still in landscape. The portrait drawable's
    // positive Y axis points left when presented, opposite guest X.
    for (unsigned i = 0; i < 16u; i += 4u)
        matrix[i] = (GLfixed)(((int64_t)matrix[i] * logical - (int64_t)matrix[i + 3] * offset) / physical);
#if GUEST_VIEW_DEPTH_TEST_COURSE
    const bool report = true;
#else
    const bool report = original_x > 0 && matrix[5] > 0;
#endif
    if (report && !g->wide_guest_projection_logged && original_x != matrix[0]) {
        g->wide_guest_projection_logged = true;
        __android_log_print(ANDROID_LOG_INFO, TAG, "original landscape frustum x=%d->%d y=%d width=%d->%d",
                            original_x, matrix[0], matrix[5], logical, physical);
    }
}
#endif

#if GUEST_WORLD_SKY_ANGLES
static bool sky_viewport_edges(const GLfixed source[][3], unsigned rows, GLfixed left[], GLfixed right[]) {
    GLfloat projection[16], view[16];
    glGetFloatv(GL_PROJECTION_MATRIX, projection);
    glGetFloatv(GL_MODELVIEW_MATRIX, view);
    double clip_y[4] = {0}, clip_w[4] = {0};
    for (unsigned col = 0; col < 4; ++col) {
        for (unsigned row = 0; row < 4; ++row) {
            clip_y[col] += (double)projection[4 * row + 1] * view[4 * col + row];
            clip_w[col] += (double)projection[4 * row + 3] * view[4 * col + row];
        }
    }
    // The portrait drawable maps the sky's horizontal axis to clip Y.
    for (unsigned row = 0; row < rows; ++row) {
        const double y = source[2 * row][1] / 65536.0, z = source[2 * row][2] / 65536.0;
        const double y_offset = clip_y[1] * y + clip_y[2] * z + clip_y[3];
        const double w_offset = clip_w[1] * y + clip_w[2] * z + clip_w[3];
        const double l = source[1][0] / 65536.0, r = source[0][0] / 65536.0;
        const double l_w = clip_w[0] * l + w_offset, r_w = clip_w[0] * r + w_offset;
        if (!(l_w > 0 && r_w > 0)) return false;
        const double l_clip = (clip_y[0] * l + y_offset) / l_w;
        const double r_clip = (clip_y[0] * r + y_offset) / r_w;
        const double direction = r_clip > l_clip ? 1.0 : -1.0;
        const double target = direction * 1.001;
        const double l_edge = (-target * w_offset - y_offset) / (clip_y[0] + target * clip_w[0]);
        const double r_edge = (target * w_offset - y_offset) / (clip_y[0] - target * clip_w[0]);
        if (!(l_edge <= r_edge && l_edge * 65536.0 >= INT32_MIN && r_edge * 65536.0 <= INT32_MAX &&
              clip_w[0] * l_edge + w_offset > 0 && clip_w[0] * r_edge + w_offset > 0)) return false;
        left[row] = l_clip * direction > -1.0 ? (GLfixed)floor(l_edge * 65536.0) : source[1][0];
        right[row] = r_clip * direction < 1.0 ? (GLfixed)ceil(r_edge * 65536.0) : source[0][0];
    }
    return true;
}

static bool draw_angular_sky(Runtime *rt, unsigned unit, unsigned strip, int phase) {
    Graphics *g = &rt->graphics;
    const GuestVertexArray *vertices = &g->vertices;
    const GuestVertexArray *uv = &g->texcoords[unit];
    if (g->sky_focal_x <= 0 || g->sky_focal_y <= 0 || g->sky_scale_x <= 0 || g->sky_scale_y <= 0 ||
        vertices->stride != 3 * sizeof(GLfixed) ||
        uv->stride != 2 * sizeof(GLfixed) || g->colors_enabled || g->texcoords_enabled[unit ^ 1u]) return false;
#ifdef GUEST_FRAME_GL_NORMALS
    if (g->normals_enabled) return false;
#endif
    enum { source_columns = 17, max_columns = source_columns + 2, max_rows = 4 };
    const unsigned source_first = strip == 2 ? 8 : 0;
    const unsigned rows = strip == 1 ? 4 : 3;
    const unsigned source_count = source_first + 2 * rows;
    const GLfixed (*original_positions)[3] = guest_readable_memory(rt, vertices->address,
                                                                  source_count * vertices->stride);
    const GLfixed (*original_uv)[2] = guest_readable_memory(rt, uv->address, source_count * uv->stride);
    if (!original_positions || !original_uv) return false;
    const GLfixed (*source)[3] = original_positions + source_first;
    const GLfixed (*source_uv)[2] = original_uv + source_first;
    const GLfixed x_right = source[0][0], x_left = source[1][0];
    if (x_right <= x_left || vertices->address != g->sky_object + 0x18u) return false;
    for (unsigned i = 0; i < 2 * rows; i += 2) {
        if (source[i][0] != x_right || source[i + 1][0] != x_left || source[i][1] != source[i + 1][1] ||
            source[i][2] != source[i + 1][2] || source_uv[i][1] != source_uv[i + 1][1]) return false;
    }
    GLfixed left[max_rows], right[max_rows];
    bool pad_left = false, pad_right = false;
    if (sky_viewport_edges(source, rows, left, right)) {
        for (unsigned row = 0; row < rows; ++row) {
            pad_left |= left[row] < x_left;
            pad_right |= right[row] > x_right;
        }
    }
    const unsigned columns = source_columns + pad_left + pad_right;
#ifdef IFUSE_GRAPHICS_PROBE
    if (g->probe.draw)
        fprintf(g->probe.draw, "sky viewport strip=%u original-x=%d,%d padding left=%d right=%d\n",
                strip, x_left, x_right, pad_left, pad_right);
#endif
    GLfixed positions[max_rows * max_columns][3], texcoords[max_rows * max_columns][2];
    GLubyte triangles[(max_rows - 1) * (max_columns - 1) * 6];
    for (unsigned col = 0; col < columns; ++col) {
        for (unsigned row = 0; row < rows; ++row) {
            GLfixed x;
            if (pad_right && col == 0) x = right[row];
            else if (pad_left && col == columns - 1) x = left[row];
            else x = x_right + (GLfixed)(((int64_t)x_left - x_right) * (col - pad_right) / (source_columns - 1));
            const double camera_x = (((double)x + g->sky_translation) * g->sky_scale_x / 65536.0 +
                                     g->sky_projection_x) / g->sky_focal_x;
            const unsigned dst = row * columns + col, src = 2 * row;
            const double camera_y = (((double)source[src][1] + g->sky_vertical_translation) *
                                     g->sky_scale_y / 65536.0 + g->sky_projection_y) / g->sky_focal_y;
            const double world_x = camera_x * g->sky_world_x[0] + camera_y * g->sky_world_x[1] - g->sky_world_x[2];
            const double world_z = camera_x * g->sky_world_z[0] + camera_y * g->sky_world_z[1] - g->sky_world_z[2];
            const int longitude = (int)lround(atan2(-world_x, -world_z) * (65536.0 / (2.0 * M_PI)));
            // Unwrap around the forward axis so triangles never interpolate across the panorama seam.
            const int delta = (int)((uint32_t)(longitude - (int)g->sky_azimuth + 32768) & 65535u) - 32768;
            positions[dst][0] = x;
            positions[dst][1] = source[src][1];
            positions[dst][2] = source[src][2];
            texcoords[dst][0] = phase + delta;
            texcoords[dst][1] = source_uv[src][1];
        }
    }
    unsigned count = 0;
    for (unsigned row = 0; row + 1 < rows; ++row) {
        for (unsigned col = 0; col + 1 < columns; ++col) {
            const unsigned top = row * columns + col, bottom = top + columns;
            triangles[count++] = (GLubyte)top;
            triangles[count++] = (GLubyte)(top + 1);
            triangles[count++] = (GLubyte)bottom;
            triangles[count++] = (GLubyte)bottom;
            triangles[count++] = (GLubyte)(top + 1);
            triangles[count++] = (GLubyte)(bottom + 1);
        }
    }
    if (unit != g->client_texture) glClientActiveTexture(GL_TEXTURE0 + unit);
    glVertexPointer(3, GL_FIXED, 0, positions);
    glTexCoordPointer(2, GL_FIXED, 0, texcoords);
    COMPARE_DRAW(GL_TRIANGLES, 0, (GLsizei)count, GL_UNSIGNED_BYTE, triangles, 0);
    glDrawElements(GL_TRIANGLES, (GLsizei)count, GL_UNSIGNED_BYTE, triangles);
    glVertexPointer(3, GL_FIXED, 0, original_positions);
    glTexCoordPointer(2, GL_FIXED, 0, original_uv);
    if (unit != g->client_texture) glClientActiveTexture(GL_TEXTURE0 + g->client_texture);
    if (!(g->sky_angular_strips & (1u << strip))) {
        g->sky_angular_strips |= 1u << strip;
        __android_log_print(ANDROID_LOG_INFO, TAG, "sky world ray strip=%u focal_x=%d scale_x=%d columns=%u",
                            strip, g->sky_focal_x, g->sky_scale_x, (unsigned)columns);
    }
    return true;
}

static bool draw_world_sky(Runtime *rt, GLenum mode, GLsizei count, uint32_t indices, const uint8_t *source) {
    Graphics *g = &rt->graphics;
    if (g->drawable_height <= g->height) return false;
    unsigned strip;
    int repeats, yaw_speed;
    switch (indices) {
    case GUEST_WORLD_SKY_SINGLE_INDICES: strip = 0; repeats = 3; yaw_speed = 4; break;
    case GUEST_WORLD_SKY_BOTTOM_INDICES: strip = 1; repeats = 4; yaw_speed = 0; break;
    case GUEST_WORLD_SKY_TOP_INDICES: strip = 2; repeats = 4; yaw_speed = 3; break;
    default: return false;
    }
    GLenum unit = GL_TEXTURE0;
    while (unit - GL_TEXTURE0 < sizeof g->texcoords / sizeof *g->texcoords) {
        const unsigned index = unit - GL_TEXTURE0;
        if (g->texcoords_enabled[index] && g->texcoords[index].address == g->sky_object + 0xc0u) break;
        ++unit;
    }
    if (unit - GL_TEXTURE0 >= sizeof g->texcoords / sizeof *g->texcoords) return false;
    const GLenum active = g->active_texture ? g->active_texture : GL_TEXTURE0;
    if (unit != active) glActiveTexture(unit);
    const int yaw = (int)g->sky_azimuth;
    // Remove the original camera shift while preserving independent animation.
    const int animation = yaw_speed ? g->sky_translation / 2 - yaw * yaw_speed : 0;
    const int32_t offset = yaw + animation - 32768 - g->sky_translation / (2 * repeats);
    const unsigned octant = ((g->sky_azimuth + 4096u) >> 13) & 7u;
    const unsigned mask = 1u << octant;
    if (!(g->sky_sampled_octants[strip] & mask)) {
        g->sky_sampled_octants[strip] |= mask;
        GLint texture = 0;
        glGetIntegerv(GL_TEXTURE_BINDING_2D, &texture);
        __android_log_print(ANDROID_LOG_INFO, TAG,
                            "sky draw yaw=%u/65536 translate=%d phase=%u repeat=%d strip=%u unit=%u texture=%d",
                            g->sky_azimuth, g->sky_translation, (uint32_t)(yaw + animation) & 65535u,
                            repeats, strip, unit - GL_TEXTURE0, texture);
    }
    if (!draw_angular_sky(rt, unit - GL_TEXTURE0, strip, (yaw + animation) & 65535u)) {
        glMatrixMode(GL_TEXTURE);
        glPushMatrix();
        glTranslatex((GLfixed)((uint32_t)offset & 65535u), 0, 0);
        glScalex((65536 + repeats / 2) / repeats, 65536, 65536);
        glMatrixMode(g->matrix_mode ? g->matrix_mode : GL_MODELVIEW);
        COMPARE_DRAW(mode, 0, count, GL_UNSIGNED_BYTE, source, 0);
        glDrawElements(mode, count, GL_UNSIGNED_BYTE, source);
        glMatrixMode(GL_TEXTURE);
        glPopMatrix();
        glMatrixMode(g->matrix_mode ? g->matrix_mode : GL_MODELVIEW);
    }
    if (unit != active) glActiveTexture(active);
    return true;
}
#endif

#if GUEST_WIDE_HUD_RIGHT
static void widen_vertical_rect(const Graphics *g, GLint *bottom, GLsizei *height) {
#if GUEST_WIDE_PORTAL_BEGIN
    if (g->portal.active) return;
#endif
    const int margin = (g->drawable_height - g->height) / 2;
    if (*height <= 0 || margin <= 0) return;
    const int64_t end = (int64_t)*bottom + *height;
    if (end >= g->height - 1) *height += margin;
    if (*bottom <= 1) *height += margin;
    else *bottom += margin;
}

static void apply_wide_scissor(const Graphics *g) {
#if GUEST_WIDE_MAP_BEGIN
    if (g->minimap_scale) {
        const DisplayRect map = g->minimap_scissor;
        drawable_scissor(g, map.left, map.bottom, map.width, map.height);
        return;
    }
#endif
    GLint bottom = g->scissor[1];
    GLsizei height = g->scissor[3];
    const int margin = (g->drawable_height - g->height) / 2;
    if (height > 0 && margin > 0) {
        const int64_t end = (int64_t)bottom + height;
        const bool spans_original_width = bottom <= 1 && end >= g->height - 1;
        if (g->hud_shift && !spans_original_width) {
            bottom += margin + g->hud_shift;
        } else widen_vertical_rect(g, &bottom, &height);
    }
    drawable_scissor(g, g->scissor[0], bottom, g->scissor[2], height);
}

#if GUEST_WIDE_PORTAL_BEGIN
static void begin_wide_portals(Runtime *rt, uint32_t scene_address, uint32_t gles_address) {
    Graphics *g = &rt->graphics;
    WidePortalState *portal = &g->portal;
    if (portal->active || g->drawable_height <= g->height || g->view_width != g->width ||
        g->view_height != g->drawable_height || g->hud_shift) return;
    const uint32_t *gles = guest_memory(rt, gles_address, sizeof *gles);
    if (!gles) return;
    const uint32_t base = *gles;
    const uint32_t *display_state = guest_memory(rt, base + 0x2e90u, 4u * sizeof *display_state);
    const uint32_t *projection_stack = guest_memory(rt, base + 0xd6cu, 2u * sizeof *projection_stack);
    if (!display_state || !projection_stack || (display_state[3] != 2 && display_state[3] != 8)) return;
    const uint32_t stack_index = projection_stack[1] & 255u;
    if (!projection_stack[0] || stack_index >= 16u) return;
    int32_t *display = guest_memory(rt, display_state[0], 2u * sizeof *display);
    int32_t *viewport = guest_memory(rt, base + 0x2c5cu, sizeof portal->saved_viewport);
    int32_t *scene = guest_memory(rt, scene_address + 0x1c9cu, sizeof portal->saved_scene);
    int32_t *projection = guest_memory(rt, projection_stack[0] + 0x44u * stack_index,
                                       sizeof portal->saved_projection);
    const int32_t original_width = g->height * 65536;
    if (!display || !viewport || !scene || !projection || display[0] != g->height ||
        display[1] != g->width || viewport[0] != 0 || viewport[1] != 0 || viewport[2] != g->height ||
        viewport[3] != g->width || scene[0] != original_width || scene[1] != g->width * 65536 ||
        scene[2] <= 0 || scene[6] != 0 || scene[8] != original_width || (projection[16] & 1)) return;

    portal->display = display;
    portal->viewport = viewport;
    portal->scene = scene;
    portal->projection = projection;
    memcpy(portal->saved_viewport, viewport, sizeof portal->saved_viewport);
    memcpy(portal->saved_scene, scene, sizeof portal->saved_scene);
    memcpy(portal->saved_projection, projection, sizeof portal->saved_projection);
    memcpy(portal->scissor, g->scissor, sizeof portal->scissor);
    portal->view_x = g->view_x;
    portal->view_y = g->view_y;
    portal->view_width = g->view_width;
    portal->view_height = g->view_height;
    portal->guest_view_y = g->guest_view_y;
    portal->guest_view_height = g->guest_view_height;

    // The guest now projects and clips portal polygons in the expanded logical frame.
    display[0] = viewport[2] = g->drawable_height;
    scene[0] = scene[8] = g->drawable_height * 65536;
    scene[2] = (int32_t)((int64_t)scene[2] * g->drawable_height / g->height);
    for (unsigned i = 0; i < 16u; i += 4u)
        projection[i] = (int32_t)((int64_t)projection[i] * g->height / g->drawable_height);
    projection[16] |= 2;
    portal->active = true;
    if (!portal->logged) {
        portal->logged = true;
        __android_log_print(ANDROID_LOG_INFO, TAG, "original portal screen coordinates=%dx%d",
                            g->drawable_height, g->width);
    }
}

static void end_wide_portals(Graphics *g) {
    WidePortalState *portal = &g->portal;
    if (!portal->active) return;
    const bool changed_viewport = g->view_x != portal->view_x || g->view_y != portal->view_y ||
                                  g->view_width != portal->view_width || g->view_height != portal->view_height;
    const bool changed_scissor = memcmp(g->scissor, portal->scissor, sizeof g->scissor) != 0;
    portal->display[0] = g->height;
    memcpy(portal->viewport, portal->saved_viewport, sizeof portal->saved_viewport);
    memcpy(portal->scene, portal->saved_scene, sizeof portal->saved_scene);
    memcpy(portal->projection, portal->saved_projection, sizeof portal->saved_projection);
    portal->projection[16] |= 2;
    memcpy(g->scissor, portal->scissor, sizeof g->scissor);
    g->view_x = portal->view_x;
    g->view_y = portal->view_y;
    g->view_width = portal->view_width;
    g->view_height = portal->view_height;
    g->guest_view_y = portal->guest_view_y;
    g->guest_view_height = portal->guest_view_height;
    portal->active = false;
    if (changed_viewport) drawable_viewport(g, g->view_x, g->view_y, g->view_width, g->view_height);
    if (changed_scissor && g->scissor_enabled) apply_wide_scissor(g);
}
#endif

#if GUEST_WIDE_VISIBILITY_RESET
static VisibilityBucket *last_visibility_bucket(Runtime *rt, uint32_t owner) {
    return guest_memory(rt, owner + VISIBILITY_LAST_BUCKET * sizeof(VisibilityBucket),
                        sizeof(VisibilityBucket));
}

static void begin_visibility_bucket(Runtime *rt, uint32_t owner) {
    WideVisibility *state = &rt->graphics.visibility;
    // The normal consumer restores this page before returning. Also recover after an interrupted draw.
    if (state->paging) {
        VisibilityBucket *old = last_visibility_bucket(rt, state->owner);
        if (old) *old = state->saved;
    }
    state->owner = owner;
    state->count = state->next = 0;
    state->paging = false;
}

#ifdef IFUSE_GRAPHICS_PROBE
static bool visibility_is_watched(Runtime *rt, uint32_t owner, uint32_t leaf) {
    Graphics *g = &rt->graphics;
    if (!g->probe.visibility_cell || g->probe.visibility_leaf != leaf) return false;
    const uint32_t *scene = guest_memory(rt, owner - QUADTREE_SORT_OFFSET + 0x44u, 4);
    const uint32_t *cells = scene ? guest_memory(rt, *scene + 0x151cu, 4) : NULL;
    const uint32_t *tree = cells ? guest_memory(rt, *cells + (g->probe.visibility_cell - 1) * 16u, 4) : NULL;
    return tree && *tree + QUADTREE_SORT_OFFSET == owner;
}
#endif

static void collect_visibility_overflow(Runtime *rt, uint32_t owner, uint32_t distance, uint32_t leaf,
                                        uint32_t sp) {
    WideVisibility *state = &rt->graphics.visibility;
    if (state->owner != owner || state->paging) return;
    const VisibilityBucket *bucket = last_visibility_bucket(rt, owner);
    const uint32_t *leaf_count = guest_memory(rt, owner - QUADTREE_SORT_OFFSET + 0x2cu, 4);
    if (!bucket || bucket->count != VISIBILITY_BUCKET_CAPACITY || !leaf_count ||
        *leaf_count > 32768u || leaf >= *leaf_count || state->count >= *leaf_count) return;
#ifdef IFUSE_GRAPHICS_PROBE
    Graphics *g = &rt->graphics;
    if (!g->probe.visibility_reported && visibility_is_watched(rt, owner, leaf)) {
        g->probe.visibility_reported = true;
        const uint32_t *caller = guest_memory(rt, sp + 8u, 4);
        __android_log_print(ANDROID_LOG_INFO, TAG,
                            "visibility rejected pc=%08x lr=%08x cell=%u leaf=%u count=%u distance_q16=%u baseline=%d",
                            GUEST_WIDE_VISIBILITY_REJECT, caller ? *caller : 0, g->probe.visibility_cell,
                            leaf, bucket->count, distance, g->probe.visibility_baseline);
    }
    if (g->probe.visibility_baseline) return;
#else
    (void)sp;
#endif
    if (state->capacity < *leaf_count) {
        VisibilityEntry *entries = realloc(state->entries, *leaf_count * sizeof *entries);
        if (!entries) return;
        state->entries = entries;
        state->capacity = *leaf_count;
    }
    state->entries[state->count++] = (VisibilityEntry){leaf, distance};
#ifdef IFUSE_VISIBILITY_TEST
    static unsigned diagnostic_rejects;
    if (diagnostic_rejects++ < 8)
        __android_log_print(ANDROID_LOG_INFO, TAG, "visibility diagnostic queued leaf=%u distance=%u owner=%08x", leaf, distance, owner);
#endif
}

static void refill_visibility_bucket(Runtime *rt, uint32_t sp) {
    WideVisibility *state = &rt->graphics.visibility;
    if (!state->count) return;
    // AOT keeps registers in private slots. Read the original consumer's stack at the loop header.
    uint32_t *frame = guest_memory(rt, sp, 0x34);
    if (!frame || frame[0x30 / 4] != 0x54198u || frame[0x24 / 4] + QUADTREE_SORT_OFFSET != state->owner ||
        frame[1] != VISIBILITY_LAST_BUCKET * 0x40u || frame[2] != VISIBILITY_LAST_BUCKET * 4u) return;
    VisibilityBucket *bucket = last_visibility_bucket(rt, state->owner);
    uint32_t *index = &frame[0x10 / 4];
    if (!bucket || *index < bucket->count) return;
    if (state->next == state->count) {
        // Finish with the first page in place and the loop index at its original exit value.
        *bucket = state->saved;
        *index = bucket->count;
        state->paging = false;
        state->count = state->next = 0;
        return;
    }
    if (!state->paging) {
        state->saved = *bucket;
        state->paging = true;
    }
    size_t remaining = state->count - state->next;
    bucket->count = remaining > VISIBILITY_BUCKET_CAPACITY ? VISIBILITY_BUCKET_CAPACITY : (uint32_t)remaining;
#ifdef IFUSE_VISIBILITY_TEST
    static unsigned diagnostic_pages;
    if (diagnostic_pages++ < 8)
        __android_log_print(ANDROID_LOG_INFO, TAG, "visibility diagnostic submitted page count=%u owner=%08x", bucket->count, state->owner);
#endif
    for (uint32_t i = 0; i < bucket->count; ++i) {
        VisibilityEntry entry = state->entries[state->next++];
        bucket->leaf[i] = entry.leaf;
        bucket->distance[i] = entry.distance;
#ifdef IFUSE_GRAPHICS_PROBE
        Graphics *g = &rt->graphics;
        if (!g->probe.visibility_draw_reported && visibility_is_watched(rt, state->owner, entry.leaf)) {
            g->probe.visibility_draw_reported = true;
            __android_log_print(ANDROID_LOG_INFO, TAG, "visibility queued for original render cell=%u leaf=%u",
                                g->probe.visibility_cell, entry.leaf);
        }
#endif
    }
    *index = 0;
}
#endif

#if GUEST_WIDE_MAP_BEGIN
typedef struct {
    int origin_x, origin_y;
    int left, top, right, bottom;
} MinimapBounds;

// Opaque bounds of the twelve 256x256 map textures. Origins come from the guest's mapofsTbl.
static const MinimapBounds minimap_bounds[] = {
    { 700, 650,  10, 11, 100, 138}, {110, 1450,  5,  9, 144, 117}, {1130, 730,  2, 14, 118, 186},
    { 500, 550,  17, 23,  83,  62}, {370,  160,  4,  9, 186, 156}, {  50,   0,  4,  9, 233, 212},
    { 400, 250,   6,  3, 149, 161}, {750,  350,  2,  4, 170, 103}, { 200, 220,  4, 11, 165, 176},
    { 260,-280,  52,  2, 172, 256}, {340,  110,  3,  2, 173, 181}, { 220,-110, 18,  3, 131, 204},
};

static int minimap_pan(int32_t origin, int32_t focus) {
    const int64_t offset_fixed = (((int64_t)origin - focus) * 0x2800) >> 16;
    return (int)(offset_fixed / 65536);
}

static void minimap_project(const Graphics *g, GLfixed *matrix) {
    display_minimap_project(matrix, g->minimap_scale, g->minimap_x, g->minimap_y);
}

static void load_minimap_projection(const Graphics *g, const GLfixed *matrix) {
    glMatrixMode(GL_PROJECTION);
    glLoadMatrixx(matrix);
    glMatrixMode(g->matrix_mode ? g->matrix_mode : GL_MODELVIEW);
}

static void begin_minimap(Runtime *rt, uint32_t address) {
    Graphics *g = &rt->graphics;
    if (!g->expand_view || g->drawable_height <= g->height ||
        g->view_width != g->width || g->view_height != g->drawable_height)
        return;
    const int32_t *map = guest_memory(rt, address, 11u * sizeof *map);
    if (!map || !map[0] || g->surface_height <= 0) return;
    const int32_t *texture = guest_memory(rt, (uint32_t)map[0], 2u * sizeof *texture);
    if (!texture || texture[0] <= 0 || texture[1] <= 0 || texture[0] > 512 || texture[1] > 512) return;

    MinimapBounds bounds = {0, 0, 0, 0, texture[0], texture[1]};
    if (texture[0] == 256 && texture[1] == 256) {
        for (size_t i = 0; i < sizeof minimap_bounds / sizeof *minimap_bounds; ++i) {
            const MinimapBounds *known = &minimap_bounds[i];
            if (map[2] == known->origin_x * 65536 && map[3] == known->origin_y * 65536) {
                bounds = *known;
                break;
            }
        }
    }

    // Keep the original pans and marker calculations. Rescale their shared projection around the map image.
    const int center_x = map[4] + map[6] / 2;
    const int center_y = map[5] + map[7] / 2;
    const int image_x = center_x - 127 + minimap_pan(map[2], map[9]) + (bounds.left + bounds.right) / 2;
    const int image_y = center_y - 127 + minimap_pan(map[3], map[10]) + (bounds.top + bounds.bottom) / 2;
    const int margin = (g->drawable_height - g->height) / 2;
    const int source_x = g->width - image_y;
    const int source_y = g->height + margin + g->hud_shift - image_x;
    const int safe_inset = g->hud_margin_right;
    const int longest_side = texture[0] > texture[1] ? texture[0] : texture[1];
    DisplayMinimap area = display_minimap(g->height, g->width, g->drawable_height, safe_inset, longest_side,
                                          bounds.right - bounds.left, bounds.bottom - bounds.top);
#ifdef IFUSE_ADAPTIVE_CONTROLS
    if (area.scale_q16 > 0 && g->hud_cutout_count >= 0) {
        const DisplayControlBounds footprint = {0, area.top - area.padding, area.width + 2 * area.padding,
                                                 area.top + area.height + area.padding};
        const int margin_right = display_hud_edge_margin(g->presentation, g->surface_width, g->surface_height,
                                                        g->width, g->surface_insets.right, g->hud_cutouts,
                                                        g->hud_cutout_count, footprint, true);
        if (margin_right > safe_inset)
            area = display_minimap(g->height, g->width, g->drawable_height, margin_right, longest_side,
                                   bounds.right - bounds.left, bounds.bottom - bounds.top);
    }
#endif
    if (area.scale_q16 <= 0) return;
    g->minimap_scissor = display_minimap_scissor(area, g->width);
    const int anchor_x = g->width - area.top - area.height / 2;
    const GLfixed scale = area.scale_q16;
    g->minimap_x = display_minimap_clip_translation(source_x, anchor_x, g->view_x, g->view_width, scale);
    g->minimap_y = display_minimap_clip_translation(source_y, area.right_inset + area.width / 2,
                                            g->view_y + g->hud_shift, g->view_height, scale);
    g->minimap_scale = scale;

    // The original GLES matrix cache can reuse an identity matrix without a driver call.
    // Change the active projection for the whole map draw and restore the exact matrix afterwards.
    GLfixed projection[16];
    glGetFixedv(GL_PROJECTION_MATRIX, g->minimap_saved_projection);
    memcpy(projection, g->minimap_saved_projection, sizeof projection);
    minimap_project(g, projection);
    load_minimap_projection(g, projection);
    if (g->scissor_enabled) apply_wide_scissor(g);
}
#endif

static void set_wide_hud_shift(Graphics *g, int offset) {
    if (offset == g->hud_shift) return;
    g->hud_shift = offset;
    drawable_viewport(g, g->view_x, g->view_y + offset, g->view_width, g->view_height);
    if (g->scissor_enabled) apply_wide_scissor(g);
}

static void set_wide_hud_offset(Graphics *g, int direction) {
    if (g->drawable_height <= g->height || !g->view_width) return;
    const int margin = (g->drawable_height - g->height) / 2;
    // Positive portrait Y points toward the left edge of the landscape surface.
    const int reserved = direction < 0 ? g->hud_margin_right : g->hud_margin_left;
    const int offset = margin > reserved ? (margin - reserved) * direction : 0;
    set_wide_hud_shift(g, offset);
}

#if defined(IFUSE_SCENE_CADENCE) && defined(IFUSE_ADAPTIVE_CONTROLS)
static DisplayControlBounds adaptive_results_bounds(const Graphics *g) {
    const DisplayControlBounds bounds = display_control_bounds(g->height, g->width, DISPLAY_PAUSE);
    const int inset = g->hud_cutout_count < 0 ? g->hud_margin_right :
        display_hud_edge_margin(g->presentation, g->surface_width, g->surface_height, g->width,
                                g->surface_insets.right, g->hud_cutouts, g->hud_cutout_count, bounds, true);
    return display_results_bounds(g->height, g->width, g->drawable_height, inset);
}

static bool adaptive_confirmation_quad(Runtime *rt, const uint32_t r[16], int *shift, int *from, int *to,
                                       bool *podium) {
    Graphics *g = &rt->graphics;
    if (g->drawable_height <= g->height ||
        !g->view_width || !g->presentation.landscape || r[0] != GL_TRIANGLE_FAN || r[1] || r[2] != 4 ||
        (r[14] & ~1u) != 0x67b02u) return false;
    // GLES::glDrawArrays ← PSurface3D::Blit ← the scene's confirmation draw.
    const uint32_t *draw = guest_memory(rt, r[7], 2 * sizeof *draw);
    if (!draw || (draw[1] & ~1u) != 0x589fau) return false;
    const uint32_t *blit = guest_memory(rt, draw[0], 2 * sizeof *blit);
    if (!blit) return false;
    *podium = (blit[1] & ~1u) == 0x3a954u;
    if (!*podium && (rt->observed_frame_scene != FRAME_SCENE_RESULTS ||
                    (blit[1] & ~1u) != 0x18bfcu)) return false;

    const GuestVertexArray *array = &g->vertices;
    if (array->type != GL_FIXED || array->bytes != 2 * sizeof(GLfixed) || array->stride != array->bytes)
        return false;
    GLfixed points[4][2];
    const void *source = guest_readable_memory(rt, array->address, sizeof points);
    if (!source) return false;
    memcpy(points, source, sizeof points);

    GLint viewport[4];
    GLfloat model[16], projection[16];
    glGetIntegerv(GL_VIEWPORT, viewport);
    glGetFloatv(GL_MODELVIEW_MATRIX, model);
    glGetFloatv(GL_PROJECTION_MATRIX, projection);
    if (viewport[3] <= 0) return false;
    float low = 2.f, high = -2.f, left = 2.f, right = -2.f;
    for (unsigned i = 0; i < 4; ++i) {
        const float x = points[i][0] / 65536.f, y = points[i][1] / 65536.f;
        float eye[4];
        for (unsigned row = 0; row < 4; ++row)
            eye[row] = model[row] * x + model[4 + row] * y + model[12 + row];
        float cx = 0, cy = 0, cw = 0;
        for (unsigned col = 0; col < 4; ++col) {
            cx += projection[4 * col] * eye[col];
            cy += projection[4 * col + 1] * eye[col];
            cw += projection[4 * col + 3] * eye[col];
        }
        if (!isfinite(cy) || !isfinite(cw) || cw <= 0.f || fabsf(cy) > 2.f * cw) return false;
        const float ndc = cy / cw;
        low = fminf(low, ndc);
        high = fmaxf(high, ndc);
        left = fminf(left, cx / cw);
        right = fmaxf(right, cx / cw);
    }
    if (high <= low) return false;

    // Presentation maps increasing framebuffer Y to decreasing landscape X.
    // Measure the original quad in the same logical coordinates used by touch.
    const int scale = drawable_scale(g);
    if (scale <= 0) return false;
    const float origin_y = (viewport[1] + viewport[3] * (.5f + .25f * (low + high))) / scale;
    const int margin = (g->drawable_height - g->height) / 2;
    const int center_x = g->drawable_height - margin - (int)lroundf(origin_y);
    int target_x;
    if (*podium) {
        if (right <= left || left < -2.f || right > 2.f) return false;
        const int top = g->width - (int)ceilf((viewport[0] + viewport[2] * .5f * (1.f + right)) / scale);
        const int bottom = g->width - (int)floorf((viewport[0] + viewport[2] * .5f * (1.f + left)) / scale);
        const int width = (int)lroundf(viewport[3] * .5f * (high - low) / scale);
        if (width <= 0 || bottom <= top) return false;
        const DisplayControlBounds footprint = {0, top, width, bottom};
        const int inset = g->hud_cutout_count < 0 ? g->hud_margin_right :
            display_hud_edge_margin(g->presentation, g->surface_width, g->surface_height, g->width,
                                    g->surface_insets.right, g->hud_cutouts, g->hud_cutout_count, footprint, true);
        const int edge = g->height + margin - inset;
        target_x = edge - width / 2;
        g->podium_confirm_bounds = (DisplayControlBounds){edge - width, top, edge, bottom};
        g->podium_confirm_offset = target_x - center_x;
    } else {
        const DisplayControlBounds target = adaptive_results_bounds(g);
        target_x = (target.left + target.right) / 2;
    }
    *shift = g->hud_shift + center_x - target_x;
    *from = center_x;
    *to = target_x;
    return true;
}
#endif

void adaptive_time_trial_hud_anchor(int32_t direction) {
    if (!trace_runtime) return;
    Graphics *g = &trace_runtime->graphics;
    /* The timer and split time occupy the same top-left band as the rank.
     * Reuse its cutout intersection margin instead of reserving the whole edge. */
    const int left = g->hud_margin_left;
    if (direction > 0) g->hud_margin_left = g->hud_margin_rank;
    set_wide_hud_offset(g, direction);
    g->hud_margin_left = left;
}
#endif

#if GUEST_HAS_VFS_ATLAS
static void trace_original_atlas(Runtime *rt, uint32_t address) {
    const uint8_t *object = guest_memory(rt, address, 0x24);
    if (!object) return;
    uint32_t words[9];
    memcpy(words, object, sizeof words);
    const uint32_t width = words[2], height = words[3], pitch = words[4];
    const uint64_t length = (uint64_t)pitch * height;
    if (words[0] != GUEST_ATLAS_SURFACE_VPTR || !width || !height || !pitch || length > GUEST_SIZE) return;
    const uint8_t *pixels = guest_memory(rt, words[6], (size_t)length);
    if (!pixels) return;
    uint32_t digest = 2166136261u;
    for (size_t i = 0; i < (size_t)length; ++i) digest = (digest ^ pixels[i]) * 16777619u;
    __android_log_print(ANDROID_LOG_INFO, TAG,
                        "original POL atlas width=%u height=%u pitch=%u format=%u bytes=%u fnv1a=%08x palette=%08x",
                        width, height, pitch, object[4], (unsigned)length, digest, words[7]);
}
#endif

#if GUEST_HAS_VFS_PNG_DECODE
static uint32_t surface_digest(const uint8_t *bytes, size_t length) {
    uint32_t hash = 2166136261u;
    for (size_t i = 0; i < length; ++i) hash = (hash ^ bytes[i]) * 16777619u;
    return hash;
}

static void trace_decoded_surface(Runtime *rt, uint32_t address) {
    uint32_t surface[9];
    const void *object = guest_memory(rt, address, sizeof surface);
    if (!object) return;
    memcpy(surface, object, sizeof surface);
    const uint64_t length = (uint64_t)surface[3] * surface[4];
    if (surface[0] != GUEST_ATLAS_SURFACE_VPTR || length == 0 || length > GUEST_SIZE) return;
    const uint8_t *pixels = guest_memory(rt, surface[6], (size_t)length);
    if (!pixels) return;
    __android_log_print(ANDROID_LOG_INFO, TAG,
                        "original decoded surface width=%u height=%u pitch=%u key=%08x fnv1a=%08x",
                        surface[2], surface[3], surface[4], surface[5], surface_digest(pixels, (size_t)length));
    uint32_t palette[3];
    const void *palette_object = guest_memory(rt, surface[7], sizeof palette);
    if (!palette_object) return;
    memcpy(palette, palette_object, sizeof palette);
    if (!palette[2] || palette[2] > 256) return;
    const uint8_t *colors = guest_memory(rt, palette[0], palette[2] * 2u);
    if (colors)
        __android_log_print(ANDROID_LOG_INFO, TAG, "original decoded palette colors=%u fnv1a=%08x",
                            palette[2], surface_digest(colors, palette[2] * 2u));
}
#endif

#if GUEST_HAS_VFS_MESH
static void trace_mesh_arrays(Runtime *rt) {
    const uint8_t *mesh = guest_memory(rt, rt->traced_mesh, 0x2c);
    if (!mesh) return;
    uint16_t materials;
    uint32_t data_address, material_address;
    memcpy(&materials, mesh + 0x14, sizeof materials);
    memcpy(&data_address, mesh + 0x1c, sizeof data_address);
    memcpy(&material_address, mesh + 0x24, sizeof material_address);
    const uint8_t *data = guest_memory(rt, data_address, 32);
    if (!data) return;
    uint32_t arrays[8];
    memcpy(arrays, data, sizeof arrays);
    __android_log_print(ANDROID_LOG_INFO, TAG, "original mesh materials=%u flags=%08x index_arrays=%u",
                        materials, arrays[5], arrays[6]);
    const uint8_t *material_table = guest_memory(rt, material_address, (size_t) materials * 16);
    for (unsigned slot = 0; material_table && slot < materials; slot++) {
        uint32_t record[4];
        memcpy(record, material_table + slot * sizeof record, sizeof record);
        __android_log_print(ANDROID_LOG_INFO, TAG,
                            "original mesh material slot=%u texture=%u flags=%08x auxiliary=%08x",
                            slot, record[0], record[1], record[3]);
    }
    for (unsigned slot = 1; slot <= 4; slot++) {
        if (!arrays[slot]) continue;
        const uint8_t *header = guest_memory(rt, arrays[slot], 16);
        if (!header) continue;
        uint16_t format, components;
        uint32_t count, extra;
        memcpy(&format, header, sizeof format);
        memcpy(&components, header + 2, sizeof components);
        memcpy(&count, header + 4, sizeof count);
        memcpy(&extra, header + 8, sizeof extra);
        unsigned width = format == 0x1406 || format == 0x140c ? 4 :
                         format == 0x1402 || format == 0x1403 ? 2 : 1;
        uint64_t size = ((uint64_t) count + extra) * components * width;
        if (size > GUEST_SIZE - 16) continue;
        const uint8_t *buffer = guest_memory(rt, arrays[slot], 16 + (size_t) size);
        if (buffer)
            __android_log_print(ANDROID_LOG_INFO, TAG,
                                "original mesh vertex slot=%u format=%04x components=%u count=%u extra=%u bytes=%zu fnv1a=%08x",
                                slot, format, components, count, extra, (size_t) size,
                                surface_digest(buffer + 16, (size_t) size));
    }
    if (arrays[6] > GUEST_SIZE / sizeof(uint32_t)) return;
    const uint8_t *entries = guest_memory(rt, arrays[0], (size_t) arrays[6] * sizeof(uint32_t));
    if (!entries) return;
    for (uint32_t slot = 0; slot < arrays[6]; slot++) {
        uint32_t address, count;
        uint16_t mode, format, material;
        memcpy(&address, entries + slot * sizeof(address), sizeof address);
        if (!address) continue;
        const uint8_t *header = guest_memory(rt, address, 20);
        if (!header) continue;
        memcpy(&count, header, sizeof count);
        memcpy(&mode, header + 12, sizeof mode);
        memcpy(&format, header + 14, sizeof format);
        memcpy(&material, header + 16, sizeof material);
        uint64_t size = (uint64_t) count * (format == 0x1403 ? 2 : 1);
        if (size > GUEST_SIZE - 20) continue;
        const uint8_t *buffer = guest_memory(rt, address, 20 + (size_t) size);
        if (buffer)
            __android_log_print(ANDROID_LOG_INFO, TAG,
                                "original mesh index slot=%u mode=%04x format=%04x count=%u material=%u bytes=%zu fnv1a=%08x",
                                slot, mode, format, count, material, (size_t) size,
                                surface_digest(buffer + 20, (size_t) size));
    }
}
#endif

void guest_trace(uint32_t site, uint32_t r0, uint32_t r1, uint32_t r2, uint32_t r3, uint32_t sp) {
#if GUEST_APPLICATION_EXIT
    if (site == 0x75266u && trace_runtime) trace_runtime->application_exit_started = true;
#endif
#if GUEST_WIDE_VISIBILITY_RESET
    if (site == GUEST_WIDE_VISIBILITY_RESET || site == GUEST_WIDE_VISIBILITY_REJECT ||
        site == GUEST_WIDE_VISIBILITY_REFILL) {
        Runtime *rt = trace_runtime;
        if (!rt) return;
        bool visibility_active = rt->graphics.portal.active;
#ifdef IFUSE_HD_EXPERIMENT
        visibility_active = visibility_active || rt->hd_visibility;
#endif
        if (!visibility_active) return;
        if (site == GUEST_WIDE_VISIBILITY_REFILL) {
            refill_visibility_bucket(rt, sp);
        } else if (site == GUEST_WIDE_VISIBILITY_RESET) {
            begin_visibility_bucket(rt, r0);
        } else {
            collect_visibility_overflow(rt, r0, r1, r2, sp);
        }
        return;
    }
#endif
#if GUEST_WORLD_SKY_ANGLES
    if (site == GUEST_WORLD_SKY_BEGIN || site == GUEST_WORLD_SKY_ANGLES || site == GUEST_WORLD_SKY_SINGLE_SHIFT ||
        site == GUEST_WORLD_SKY_SCALE || site == GUEST_WORLD_SKY_BOTTOM_SHIFT || site == GUEST_WORLD_SKY_TOP_SHIFT) {
        Runtime *rt = trace_runtime;
        if (!rt || rt->graphics.drawable_height <= rt->graphics.height) return;
        Graphics *g = &rt->graphics;
        if (site == GUEST_WORLD_SKY_BEGIN) {
            g->sky_scale_x = g->sky_scale_y = 65536;
            g->sky_focal_x = 0;
            const uint32_t *base = guest_memory(rt, r1, sizeof *base);
            const uint32_t *stacks = base ? guest_memory(rt, *base + 0xd64u, 4 * sizeof *stacks) : NULL;
            if (stacks && stacks[0] && stacks[2] && (stacks[1] & 255u) < 16u && (stacks[3] & 255u) < 16u) {
                const GLfixed *view = guest_memory(rt, stacks[0] + 0x44u * (stacks[1] & 255u),
                                                   16 * sizeof *view);
                const GLfixed *projection = guest_memory(rt, stacks[2] + 0x44u * (stacks[3] & 255u),
                                                         16 * sizeof *projection);
                // Capture the course camera before Skydome replaces it with the identity.
                if (view && projection && projection[11] == -65536 && projection[15] == 0) {
                    g->sky_focal_x = projection[0];
                    g->sky_focal_y = projection[5];
                    g->sky_projection_x = projection[8];
                    g->sky_projection_y = projection[9];
                    memcpy(g->sky_world_x, view, sizeof g->sky_world_x);
                    memcpy(g->sky_world_z, view + 8, sizeof g->sky_world_z);
                }
            }
            if (g->sky_object != r0) {
                g->sky_object = r0;
                g->sky_angular_strips = 0;
                memset(g->sky_sampled_octants, 0, sizeof g->sky_sampled_octants);
            }
        } else if (site == GUEST_WORLD_SKY_ANGLES) {
            const uint32_t *azimuth = guest_memory(rt, sp + 0x18u, sizeof *azimuth);
            if (!azimuth) return;
            g->sky_azimuth = *azimuth & 65535u;
        } else if (site == GUEST_WORLD_SKY_SCALE) {
            g->sky_scale_x = (GLfixed)r1;
            g->sky_scale_y = (GLfixed)r2;
        } else {
            g->sky_translation = (GLfixed)r1;
            g->sky_vertical_translation = (GLfixed)r2;
        }
        return;
    }
#endif
#if GUEST_WIDE_PORTAL_BEGIN
    if (site == GUEST_WIDE_PORTAL_BEGIN || site == GUEST_WIDE_PORTAL_END) {
        Runtime *rt = trace_runtime;
        if (rt && site == GUEST_WIDE_PORTAL_BEGIN) begin_wide_portals(rt, r0, r1);
        if (rt && site == GUEST_WIDE_PORTAL_END) end_wide_portals(&rt->graphics);
        return;
    }
#endif
#if GUEST_VIEW_DEPTH_TEST_COURSE
#ifdef GUEST_VIEW_DEPTH_TEST_BUCKET_REJECT
    if (site == GUEST_VIEW_DEPTH_TEST_BUCKET_REJECT) {
        Runtime *rt = trace_runtime;
        if (rt && rt->graphics.drawable_height > rt->graphics.height) {
            Graphics *g = &rt->graphics;
            ++g->view_bucket_rejects;
            if (g->view_bucket_rejects == 1 || g->presentation_count - g->view_bucket_last_frame >= 60u) {
                g->view_bucket_last_frame = g->presentation_count;
                __android_log_print(ANDROID_LOG_INFO, TAG,
                                    "original visibility bucket full frame=%u rejected=%u bucket=%08x distance_squared=%u leaf=%u",
                                    g->presentation_count, g->view_bucket_rejects, r0, r1, r2);
            }
        }
        return;
    }
#endif
    if (site == GUEST_VIEW_DEPTH_TEST_FRUSTUM || site == GUEST_VIEW_DEPTH_TEST_SCENE) {
        Runtime *rt = trace_runtime;
        if (!rt) return;
        Graphics *g = &rt->graphics;
        if (!g->view_far_candidate) return;
        if (site == GUEST_VIEW_DEPTH_TEST_FRUSTUM && !g->view_far_projection_observed) {
            const uint32_t *depth = guest_memory(rt, sp + 4u, 2u * sizeof *depth);
            if (depth && depth[1] == g->view_far_candidate) {
                g->view_far_projection_observed = true;
                __android_log_print(ANDROID_LOG_INFO, TAG, "original frustum near=%u far=%u", depth[0], depth[1]);
            }
        } else if (site == GUEST_VIEW_DEPTH_TEST_SCENE && !g->view_far_scene_observed &&
                   r2 == g->view_far_candidate) {
            g->view_far_scene_observed = true;
            __android_log_print(ANDROID_LOG_INFO, TAG, "original scene depth near=%u far=%u", r1, r2);
        }
        return;
    }
    if (site == GUEST_VIEW_DEPTH_TEST_COURSE
#ifdef GUEST_VIEW_DEPTH_TEST_MENU
        || site == GUEST_VIEW_DEPTH_TEST_MENU
#endif
    ) {
        Runtime *rt = trace_runtime;
        if (!rt) return;
#ifdef IFUSE_HD_EXPERIMENT
        if (!rt->hd_visibility && rt->graphics.drawable_height <= rt->graphics.height) return;
#else
        if (rt->graphics.drawable_height <= rt->graphics.height) return;
#endif
        Graphics *g = &rt->graphics;
        const uint32_t offset = site == GUEST_VIEW_DEPTH_TEST_COURSE ? 0x24u : 8u;
        uint32_t *far = guest_memory(rt, sp + offset, sizeof *far);
        if (far && *far == 0x00f50000u) {
            const uint32_t original = *far;
#ifdef GUEST_WIDE_COURSE_DEPTH
            *far = GUEST_WIDE_COURSE_DEPTH;
#else
            *far += original / 4u;
#endif
#ifdef IFUSE_HD_STABILISATION
            if (rt->hd_enabled && g->depth_format == GL_DEPTH_COMPONENT24_OES) *far = 700u * 65536u;
#endif
#ifdef IFUSE_VISIBILITY_TEST
            if (rt->hd_enabled && rt->test_view_depth) *far = rt->test_view_depth * 65536u;
#endif
            if (site == GUEST_VIEW_DEPTH_TEST_COURSE && original != g->view_far_original) {
                g->view_far_original = original;
                g->view_far_candidate = *far;
                g->view_far_observed = false;
                g->view_far_projection_observed = false;
                g->view_far_scene_observed = false;
                __android_log_print(ANDROID_LOG_INFO, TAG, "view depth test pc=%08x original=%u candidate=%u",
                                    site, original, *far);
            }
        }
        return;
    }
#endif
#if GUEST_WIDE_HUD_RIGHT
#if GUEST_WIDE_PAUSE_VEIL_BEGIN
    const bool veil_begin = site == GUEST_WIDE_PAUSE_VEIL_BEGIN
#ifdef GUEST_WIDE_OPTIONS_VEIL_BEGIN
        || site == GUEST_WIDE_OPTIONS_VEIL_BEGIN
#endif
        ;
    const bool veil_end = site == GUEST_WIDE_PAUSE_VEIL_END
#ifdef GUEST_WIDE_OPTIONS_VEIL_END
        || site == GUEST_WIDE_OPTIONS_VEIL_END
#endif
        ;
    if (veil_begin || veil_end) {
        Runtime *rt = trace_runtime;
        if (rt) {
            Graphics *g = &rt->graphics;
            // The original fade quad fills normalized screen coordinates. Keep
            // that full coverage for this draw, then resume centered menu UI.
            g->wide_pause_veil = veil_begin && g->drawable_height > g->height;
#ifdef IFUSE_SCENE_CADENCE
            if (site == GUEST_WIDE_PAUSE_VEIL_BEGIN) rt->observed_frame_scene = FRAME_SCENE_PAUSE;
#endif
        }
        return;
    }
#endif
#if GUEST_WIDE_MAP_BEGIN
    if (site == GUEST_WIDE_MAP_BEGIN || site == GUEST_WIDE_MAP_END) {
        Runtime *rt = trace_runtime;
#ifdef IFUSE_HD_EXPERIMENT
        if (rt) rt->hd_minimap_in_pass = rt->hd_enabled && site == GUEST_WIDE_MAP_BEGIN;
#endif
        if (rt && site == GUEST_WIDE_MAP_BEGIN) {
            begin_minimap(rt, r0);
        } else if (rt && rt->graphics.minimap_scale) {
            rt->graphics.minimap_scale = 0;
            load_minimap_projection(&rt->graphics, rt->graphics.minimap_saved_projection);
            if (rt->graphics.scissor_enabled) apply_wide_scissor(&rt->graphics);
        }
        return;
    }
#endif
    if (site == GUEST_WIDE_MENU_FRAME_BEGIN || site == GUEST_WIDE_MENU_FRAME_END) {
        Runtime *rt = trace_runtime;
        if (!rt || rt->graphics.drawable_height <= rt->graphics.height) return;
        Graphics *g = &rt->graphics;
        if (site == GUEST_WIDE_MENU_FRAME_END) {
            if (g->menu_frame_width_address) word(rt, g->menu_frame_width_address, (uint32_t)g->height);
            g->menu_frame_width_address = 0;
        } else if ((r3 & 0x11u) && !g->menu_frame_width_address) {
            const uint32_t address = r0 + 0x4f4u;
            uint32_t *width = guest_memory(rt, address, sizeof *width);
            if (width && *width == (uint32_t)g->height) {
                // Let the original foreground draw repeat its border tile across the wide viewport.
                g->menu_frame_width_address = address;
                *width = (uint32_t)g->drawable_height;
            }
        }
        return;
    }
    if (site == GUEST_WIDE_HUD_RIGHT || site == GUEST_WIDE_HUD_LEFT ||
        site == GUEST_WIDE_HUD_MINIMAP || site == GUEST_WIDE_HUD_RESET || site == GUEST_WIDE_HUD_LAST_LAP) {
        if (trace_runtime) {
            // The portrait drawable is presented with its positive Y axis pointing left.
            int direction = 0;
            if (site == GUEST_WIDE_HUD_LEFT) direction = 1;
            else if (site == GUEST_WIDE_HUD_RIGHT || site == GUEST_WIDE_HUD_MINIMAP) direction = -1;
            set_wide_hud_offset(&trace_runtime->graphics, direction);
        }
        return;
    }
#endif
#if GUEST_WIDE_PROJECTION_POINT
    if (site == GUEST_WIDE_PROJECTION_POINT) {
        Runtime *rt = trace_runtime;
        if (rt && rt->graphics.drawable_height > rt->graphics.height) {
            GLfixed *projection = guest_memory(rt, sp + 288u, 16u * sizeof *projection);
            if (projection) widen_guest_projection(&rt->graphics, projection);
        }
        return;
    }
#endif
    __android_log_print(ANDROID_LOG_INFO, TAG, "original pc=%08x r0=%08x r1=%08x r2=%08x r3=%08x",
                        site, r0, r1, r2, r3);
    (void)sp;
#if GUEST_HAS_VFS_TITLE
    if (site == 0x322e0 && trace_runtime) {
        int32_t args[3];
        const void *stack = guest_memory(trace_runtime, sp, sizeof args);
        if (stack) {
            memcpy(args, stack, sizeof args);
            __android_log_print(ANDROID_LOG_INFO, TAG, "original P3D frustum fixed=%d,%d,%d,%d,%d,%d",
                                (int32_t)r1, (int32_t)r2, (int32_t)r3, args[0], args[1], args[2]);
        }
    }
#endif
#if GUEST_HAS_VFS_DECODE
    if (site == GUEST_INFLATED_MAGIC_POINT && trace_runtime) {
        const uint8_t *bytes = guest_memory(trace_runtime, r0, 4);
        if (bytes)
            __android_log_print(ANDROID_LOG_INFO, TAG, "original inflate output prefix=%02x%02x%02x%02x",
                                bytes[0], bytes[1], bytes[2], bytes[3]);
    }
#endif
#if GUEST_HAS_VFS_ATLAS
    if (site == GUEST_ATLAS_TRACE_POINT && trace_runtime) trace_original_atlas(trace_runtime, r0);
#endif
#if GUEST_HAS_VFS_PNG_DECODE
    if (site == GUEST_PNG_EFFECT_SURFACE_POINT && trace_runtime) trace_decoded_surface(trace_runtime, r3);
#endif
#if GUEST_HAS_VFS_IFF
    if (site == 0x5d180 && trace_runtime) {
        const uint8_t *header = guest_memory(trace_runtime, r2, 0x4c);
        if (header)
            __android_log_print(ANDROID_LOG_INFO, TAG, "original mesh header bytes=76 fnv1a=%08x",
                                surface_digest(header, 0x4c));
    }
#endif
#if GUEST_HAS_VFS_MESH
    if (trace_runtime) {
        if (site == 0x5d180) trace_runtime->traced_mesh = r0;
        if (site == 0x5d184 && r0) trace_mesh_arrays(trace_runtime);
    }
#endif
#if GUEST_HAS_VFS_EFFECTS
    if (site == 0x5690e && r0 == 8 && trace_runtime) {
        const uint8_t *bytes = guest_memory(trace_runtime, r1, 8);
        if (bytes)
            __android_log_print(ANDROID_LOG_INFO, TAG, "original effect signature=%02x%02x%02x%02x%02x%02x%02x%02x",
                                bytes[0], bytes[1], bytes[2], bytes[3], bytes[4], bytes[5], bytes[6], bytes[7]);
    }
#endif
#if GUEST_HAS_VFS_PNG_HEADER
    if (site == 0x57186 && trace_runtime) {
        const uint8_t *loader = guest_memory(trace_runtime, r0, 0x26);
        if (loader) {
            uint32_t dimensions[2];
            memcpy(dimensions, loader + 0x1c, sizeof dimensions);
            __android_log_print(ANDROID_LOG_INFO, TAG, "original PNG IHDR width=%u height=%u depth=%u color=%u",
                                dimensions[0], dimensions[1], loader[0x25], loader[0x24]);
        }
    }
    if (site == 0x5746c && r0 && trace_runtime) {
        const uint8_t *surface = guest_memory(trace_runtime, r0, 0x14);
        if (surface) {
            uint32_t layout[3];
            memcpy(layout, surface + 8, sizeof layout);
            __android_log_print(ANDROID_LOG_INFO, TAG, "original PNG surface width=%u height=%u pitch=%u format=%u",
                                layout[0], layout[1], layout[2], surface[4]);
        }
    }
#endif
}

static void audio_stream_error(AAudioStream *stream, void *data, aaudio_result_t error) {
    (void)stream;
    const Runtime *rt = data;
    if (error == AAUDIO_ERROR_DISCONNECTED && rt->session.route_event >= 0) {
        const uint64_t signal = 1;
        ssize_t result;
        do { result = write(rt->session.route_event, &signal, sizeof signal); } while (result < 0 && errno == EINTR);
    }
}

static int initialize_audio_session(Runtime *rt) {
    AudioSession *session = &rt->session;
    const uint32_t *r = rt->guest.r;
    if (session->callback) return AUDIO_ALREADY_INITIALIZED;
    uint32_t vptr = 0;
    const void *device = guest_memory(rt, r[3], 0x74);
    if (device) memcpy(&vptr, device, sizeof vptr);
    if (r[0] || r[1] || r[2] != GUEST_INTERRUPTION_CALLBACK || !r[3] ||
        vptr != GUEST_WAVE_VPTR || r[3] != rt->audio.user_data) return -50;
    if (session->route_event < 0) return -108;
    ALooper *looper = ALooper_forThread();
    if (!looper || ALooper_addFd(looper, session->route_event, ALOOPER_POLL_CALLBACK,
                                 ALOOPER_EVENT_INPUT, audio_route_event, rt) != 1) return AUDIO_NOT_INITIALIZED;
    ALooper_acquire(looper);
    session->looper = looper;
    session->callback = r[2];
    session->user_data = r[3];
    __android_log_print(ANDROID_LOG_INFO, TAG, "AudioSession listener=%08x userdata=%08x looper=registered",
                        session->callback, session->user_data);
    return 0;
}

static bool audio_playing(aaudio_stream_state_t state) {
    return state == AAUDIO_STREAM_STATE_STARTING || state == AAUDIO_STREAM_STATE_STARTED ||
           state == AAUDIO_STREAM_STATE_PAUSING || state == AAUDIO_STREAM_STATE_PAUSED;
}

static int stop_audio_queue(Runtime *rt, bool immediate) {
    if (!rt->audio.stream) return -50;
    aaudio_stream_state_t state = AAudioStream_getState(rt->audio.stream);
    if (state == AAUDIO_STREAM_STATE_DISCONNECTED || state == AAUDIO_STREAM_STATE_STOPPING ||
        !audio_playing(state)) {
#if GUEST_HAS_AUDIO_PLAYBACK
        rt->audio.playing = false;
        rt->audio.head = rt->audio.count = 0;
#endif
        return 0;
    }
    if (!immediate) return -50;
    aaudio_result_t result = AAudioStream_requestStop(rt->audio.stream);
#if GUEST_HAS_AUDIO_PLAYBACK
    if (result == AAUDIO_OK || result == AAUDIO_ERROR_DISCONNECTED) {
        rt->audio.playing = false;
        rt->audio.head = rt->audio.count = 0;
    }
#endif
    return result == AAUDIO_OK || result == AAUDIO_ERROR_DISCONNECTED ? 0 : -66680;
}

static int dispose_audio_queue(Runtime *rt, bool immediate) {
    if (!rt->audio.stream) return -50;
    if (!immediate && audio_playing(AAudioStream_getState(rt->audio.stream))) return -50;
    aaudio_result_t result = AAudioStream_close(rt->audio.stream);
    rt->audio.stream = NULL;
    rt->audio.buffers = 0;
#if GUEST_HAS_AUDIO_PLAYBACK
    rt->audio.playing = false;
    rt->audio.head = rt->audio.count = 0;
#endif
    return result == AAUDIO_OK ? 0 : -66680;
}

static int set_audio_session_active(Runtime *rt, bool active) {
    AudioSession *session = &rt->session;
    if (!session->callback) return AUDIO_NOT_INITIALIZED;
    if (active && (!session->category || session->disconnected ||
                   (session->category == AUDIO_AMBIENT && !session->foreground))) return AUDIO_CANNOT_ACTIVATE;
    if (!active && rt->audio.stream) {
        int result = stop_audio_queue(rt, true);
        if (result) return result;
    }
    session->active = active;
    __android_log_print(ANDROID_LOG_INFO, TAG, "AudioSession active=%u", active);
    return 0;
}

static int set_audio_session_property(Runtime *rt) {
    AudioSession *session = &rt->session;
    const uint32_t *r = rt->guest.r;
    if (!session->callback) return AUDIO_NOT_INITIALIZED;
    if (r[0] != 0x61636174u) return AUDIO_UNSUPPORTED_PROPERTY;
    if (r[1] != sizeof(uint32_t)) return AUDIO_BAD_PROPERTY;
    const void *bytes = guest_memory(rt, r[2], sizeof(uint32_t));
    if (!bytes) return -50;
    uint32_t category;
    memcpy(&category, bytes, sizeof category);
    if (category != AUDIO_AMBIENT && category != AUDIO_MEDIA) return -50;
    session->category = category;
    __android_log_print(ANDROID_LOG_INFO, TAG, "AudioSession category=%s",
                        category == AUDIO_AMBIENT ? "ambi" : "medi");
    return 0;
}

static void deliver_audio_interruption(Runtime *rt, bool began, const char *source) {
#if GUEST_APPLICATION_EXIT
    if (rt->application_exit_requested) return;
#endif
    AudioSession *session = &rt->session;
    if (!session->callback || !session->category || session->interrupted == began) return;
    if (began && !rt->audio.stream && !session->active) return;
    session->interrupted = began;
    uint32_t regs[16], vfp[16];
    memcpy(regs, rt->guest.r, sizeof regs);
    memcpy(vfp, rt->guest.vfp_saved, sizeof vfp);
    uint32_t cpsr = rt->guest.cpsr;
    rt->guest.r[0] = session->user_data;
    rt->guest.r[1] = began;
    rt->guest.r[13] = GUEST_BASE + 0x2000u;
    rt->guest.r[14] = GUEST_HOST_RETURN;
    enter(&rt->guest, session->callback);
    __android_log_print(ANDROID_LOG_INFO, TAG, "AudioSession interruption=%s source=%s",
                        began ? "begin" : "end", source);
    bool returned = run_guest(rt);
    memcpy(rt->guest.r, regs, sizeof regs);
    memcpy(rt->guest.vfp_saved, vfp, sizeof vfp);
    rt->guest.cpsr = cpsr;
    if (!returned && began && rt->audio.stream) stop_audio_queue(rt, true);
}

static int audio_route_event(int fd, int events, void *data) {
    Runtime *rt = data;
    uint64_t notifications;
    if (events & ALOOPER_EVENT_INPUT && read(fd, &notifications, sizeof notifications) == sizeof notifications &&
        rt->audio.stream && AAudioStream_getState(rt->audio.stream) == AAUDIO_STREAM_STATE_DISCONNECTED) {
        rt->session.disconnected = true;
        deliver_audio_interruption(rt, true, "AAudio");
        rt->session.disconnected = false;
        if (rt->session.foreground) deliver_audio_interruption(rt, false, "AAudio");
    }
    return 1;
}
#endif

void guest_memory_fault(uint32_t site, uint32_t address, uint32_t width) {
    __android_log_print(ANDROID_LOG_ERROR, TAG, "guest=%08x memory fault address=%08x width=%u",
                        site, address, width);
}

#if GUEST_HAS_VFS_SKIN
void guest_control_fault(uint32_t site, uint32_t target, uint32_t lr) {
    __android_log_print(ANDROID_LOG_ERROR, TAG, "guest=%08x unresolved control target=%08x lr=%08x", site, target, lr);
}
#endif

static int create_audio_queue(Runtime *rt) {
    uint32_t *r = rt->guest.r;
    const void *format_bytes = guest_memory(rt, r[0], 40);
    const void *stack_bytes = guest_memory(rt, r[13], 12);
    if (!format_bytes || !stack_bytes || !guest_memory(rt, r[2], 0x74)) return -50;
    uint32_t stack[3];
    uint32_t format[8];
    double sample_rate;
    memcpy(stack, stack_bytes, sizeof stack);
    memcpy(&sample_rate, format_bytes, sizeof sample_rate);
    memcpy(format, (const uint8_t *)format_bytes + sizeof sample_rate, sizeof format);
    if (rt->audio.stream || !rt->audio.common_mode || r[1] != GUEST_AUDIO_CALLBACK || r[3] != 0 ||
        stack[0] != rt->audio.common_mode || stack[1] != 0 || stack[2] != r[2] + 0x60u ||
        !guest_memory(rt, stack[2], sizeof(uint32_t)) || !isfinite(sample_rate) ||
        sample_rate < 8000 || sample_rate > 192000 || (double)(int32_t)sample_rate != sample_rate ||
        format[0] != 0x6c70636du || format[1] != 12 || format[3] != 1 ||
        (format[5] != 1 && format[5] != 2) || format[6] != 16 ||
        format[2] != format[5] * 2 || format[4] != format[2]) {
        __android_log_print(ANDROID_LOG_ERROR, TAG,
                            "AudioQueue rejected rate=%.0f id=%08x flags=%x frame=%u channels=%u bits=%u",
                            sample_rate, format[0], format[1], format[4], format[5], format[6]);
        return -50;
    }
    AAudioStreamBuilder *builder = NULL;
    aaudio_result_t status = AAudio_createStreamBuilder(&builder);
    if (status != AAUDIO_OK) return -66680;
    AAudioStreamBuilder_setDirection(builder, AAUDIO_DIRECTION_OUTPUT);
    AAudioStreamBuilder_setSampleRate(builder, (int32_t)sample_rate);
    AAudioStreamBuilder_setChannelCount(builder, (int32_t)format[5]);
    AAudioStreamBuilder_setFormat(builder, AAUDIO_FORMAT_PCM_I16);
    AAudioStreamBuilder_setSharingMode(builder, AAUDIO_SHARING_MODE_SHARED);
#if GUEST_HAS_SESSION
    AAudioStreamBuilder_setUsage(builder, AAUDIO_USAGE_GAME);
    AAudioStreamBuilder_setErrorCallback(builder, audio_stream_error, rt);
#endif
    AAudioStream *stream = NULL;
    status = AAudioStreamBuilder_openStream(builder, &stream);
    AAudioStreamBuilder_delete(builder);
    if (status != AAUDIO_OK) {
        __android_log_print(ANDROID_LOG_ERROR, TAG, "AAudio open failed: %s", AAudio_convertResultToText(status));
        return -66680;
    }
    if (!stream || AAudioStream_getFormat(stream) != AAUDIO_FORMAT_PCM_I16 ||
        AAudioStream_getSampleRate(stream) != (int32_t)sample_rate ||
        AAudioStream_getChannelCount(stream) != (int32_t)format[5]) {
        if (stream) AAudioStream_close(stream);
        return -66680;
    }
    rt->audio.stream = stream;
    rt->audio.callback = r[1];
    rt->audio.user_data = r[2];
    rt->audio.end = AUDIO_QUEUE_ADDRESS + 8u;
    word(rt, AUDIO_QUEUE_ADDRESS, 0);
    word(rt, stack[2], AUDIO_QUEUE_ADDRESS);
    __android_log_print(ANDROID_LOG_INFO, TAG,
                        "AAudio stream opened rate=%d channels=%d format=%d state=%d callback=%08x userdata=%08x",
                        AAudioStream_getSampleRate(stream), AAudioStream_getChannelCount(stream),
                        AAudioStream_getFormat(stream), AAudioStream_getState(stream), rt->audio.callback, r[2]);
    return 0;
}

static int allocate_audio_buffer(Runtime *rt) {
    uint32_t *r = rt->guest.r;
    if (!rt->audio.stream || r[0] != AUDIO_QUEUE_ADDRESS || r[1] == 0 ||
        r[1] > GUEST_SIZE || !guest_memory(rt, r[2], 4) || rt->audio.buffers >= 3) return -50;
    uint32_t address = rt->audio.end;
    uint32_t data = address + 32u;
    void *storage = guest_memory(rt, data, r[1]);
    if (!storage || !guest_memory(rt, address, 32)) return -108;
    memset(guest_memory(rt, address, 32), 0, 32);
    memset(storage, 0, r[1]);
    word(rt, address, r[1]);
    word(rt, address + 4u, data);
    word(rt, r[2], address);
#if GUEST_HAS_AUDIO_PLAYBACK
    rt->audio.samples[rt->audio.buffers] = (AudioBuffer){.header = address, .capacity = r[1]};
#endif
    rt->audio.end = (data + r[1] + 7u) & ~7u;
    ++rt->audio.buffers;
    __android_log_print(ANDROID_LOG_INFO, TAG, "AudioQueue buffer=%u capacity=%u header=%08x data=%08x",
                        rt->audio.buffers, r[1], address, data);
    return 0;
}

#if GUEST_HAS_AUDIO_PLAYBACK
static bool invoke_guest_event(Runtime *rt, uint32_t entry, const uint32_t args[4]);
#include "ifuse_audio_queue.inc"
#endif

static bool dispatch_audio(Runtime *rt, uint32_t pc) {
    uint32_t *r = rt->guest.r;
#if GUEST_HAS_AUDIO_PLAYBACK
    if (dispatch_playback(rt, pc)) return true;
#endif
    if (pc == GUEST_UDIV) {
        if (!r[1]) return false;
        r[0] /= r[1];
    } else if (pc == GUEST_UINT_TO_DOUBLE) {
        double value = (double)r[0];
        memcpy(r, &value, sizeof value);
    } else if (pc == GUEST_QUEUE_NEW) {
        r[0] = (uint32_t)create_audio_queue(rt);
    } else if (pc == GUEST_QUEUE_ALLOC) {
        r[0] = (uint32_t)allocate_audio_buffer(rt);
#if GUEST_HAS_SESSION
    } else if (pc == GUEST_SESSION_INIT) {
        r[0] = (uint32_t)initialize_audio_session(rt);
    } else if (pc == GUEST_SESSION_PROPERTY) {
        r[0] = (uint32_t)set_audio_session_property(rt);
    } else if (pc == GUEST_SESSION_ACTIVE) {
        r[0] = (uint32_t)set_audio_session_active(rt, r[0] != 0);
    } else if (pc == GUEST_QUEUE_STOP || pc == GUEST_QUEUE_DISPOSE) {
        int status = -50;
        if (r[0] == AUDIO_QUEUE_ADDRESS)
            status = pc == GUEST_QUEUE_STOP ? stop_audio_queue(rt, r[1] != 0) : dispose_audio_queue(rt, r[1] != 0);
        __android_log_print(ANDROID_LOG_INFO, TAG, "AudioQueue %s status=%d",
                            pc == GUEST_QUEUE_STOP ? "stop" : "dispose", status);
        r[0] = (uint32_t)status;
    } else if (pc == GUEST_GETTIMEOFDAY) {
        void *result = guest_memory(rt, r[0], 8);
        struct timeval now;
        if (!result || r[1] || gettimeofday(&now, NULL) != 0 || now.tv_sec > INT32_MAX) return false;
        word(rt, r[0], (uint32_t)now.tv_sec);
        word(rt, r[0] + 4u, (uint32_t)now.tv_usec);
        r[0] = 0;
    } else if (pc == GUEST_SDIV) {
        if (!r[1]) return false;
        r[0] = (uint32_t)((int64_t)(int32_t)r[0] / (int32_t)r[1]);
#endif
    } else {
        return false;
    }
    enter(&rt->guest, r[14]);
    return true;
}
#endif

#if GUEST_HAS_MOVIE
static bool pump_movie_notification(Runtime *rt);
static void skip_movie_on_touch(Runtime *rt);
static bool movie_jni_ok(JNIEnv *env);
static jmethodID movie_activity_method(Runtime *rt, const char *name, const char *signature);
#endif
#if GUEST_WIDE_PROJECTION_POINT
static void refresh_display_rotation(ANativeActivity *activity);
#endif
#if GUEST_HAS_EAGL
#include "ifuse_eagl.inc"
#endif
#if GUEST_HAS_TOUCH
#ifdef IFUSE_ADAPTIVE_CONTROLS
#include "ifuse_adaptive_controls.inc"
#endif
#include "ifuse_touch.inc"
#endif
#if GUEST_HAS_VFS
#include "ifuse_vfs.inc"
#endif
#if GUEST_HAS_MOVIE
#include "ifuse_movie.inc"
#endif

static bool dispatch_message(Runtime *rt, bool structure_return) {
    uint32_t *r = rt->guest.r;
    uint32_t receiver = r[structure_return ? 1 : 0];
#if GUEST_HAS_MOVIE
    if (!structure_return) {
        if (!receiver) {
            r[0] = 0;
            enter(&rt->guest, r[14]);
            return true;
        }
        if (receiver == GUEST_BUNDLE_CLASS && r[1] == GUEST_SEL_MOVIE_BUNDLE) r[1] = GUEST_SEL_MAIN_BUNDLE;
        if (receiver == rt->bundle && r[1] == GUEST_SEL_MOVIE_RESOURCE) r[1] = GUEST_SEL_RESOURCE_PATH;
        if (r[1] == GUEST_SEL_MOVIE_INIT) r[1] = GUEST_SEL_INIT;
        if (dispatch_movie_message(rt, receiver, r[1])) return true;
    }
#endif
    uint32_t selector = r[structure_return ? 2 : 1];
    const Class *class_receiver = find_class(receiver);
    Object *object = find_object(rt, receiver);
    const Class *cls = class_receiver ? class_receiver : object ? find_class(object->cls) : NULL;
    const Method *method = lookup(cls, selector, class_receiver != NULL);
    uint32_t site = (r[14] & ~1u) - 4u;
#if GUEST_HAS_TOUCH
    if (dispatch_touch_message(rt, receiver, selector, structure_return)) return true;
#endif
#if GUEST_HAS_EAGL
    if (cls && !structure_return && dispatch_eagl_message(rt, cls, object, site)) return true;
#endif
    if (!structure_return && receiver == GUEST_BUNDLE_CLASS && selector == GUEST_SEL_MAIN_BUNDLE) {
            uint32_t window, delegate;
            memcpy(&window, rt->guest.memory + GUEST_WINDOW_GLOBAL_OFFSET, sizeof window);
            memcpy(&delegate, rt->guest.memory + GUEST_DELEGATE_GLOBAL_OFFSET, sizeof delegate);
            if (window == rt->window && delegate == rt->delegate && window && delegate) {
                __android_log_print(ANDROID_LOG_INFO, TAG, "guest globals window=%08x delegate=%08x", window, delegate);
            } else {
                __android_log_print(ANDROID_LOG_ERROR, TAG, "invalid startup globals window=%08x delegate=%08x",
                                    window, delegate);
                return false;
            }
    }
    if (!method || structure_return != (method->kind == SCREEN_BOUNDS)) {
        if (!structure_return && receiver == GUEST_BUNDLE_CLASS && selector == GUEST_SEL_MAIN_BUNDLE) {
            __android_log_print(ANDROID_LOG_ERROR, TAG, "guest=%08x unbound NSBundle mainBundle", site);
        } else {
            __android_log_print(ANDROID_LOG_ERROR, TAG, "guest=%08x unbound receiver=%08x selector=%08x", site,
                                receiver, selector);
        }
        return false;
    }
    switch (method->kind) {
    case ALLOCATE:
        r[0] = allocate(rt, cls);
        if (r[0] == 0) return false;
        break;
    case INIT_OBJECT:
        r[0] = receiver;
        break;
    case INIT_POOL:
        if (!push_pool(rt, receiver)) return false;
        r[0] = receiver;
        break;
    case HIDE_STATUS_BAR:
    case DISABLE_IDLE_TIMER: {
        uint32_t flag = method->kind == HIDE_STATUS_BAR ? AWINDOW_FLAG_FULLSCREEN : AWINDOW_FLAG_KEEP_SCREEN_ON;
        ANativeActivity_setWindowFlags(rt->activity, r[2] ? flag : 0, r[2] ? 0 : flag);
        break;
    }
    case MAIN_SCREEN:
        if (!rt->screen) rt->screen = allocate(rt, cls);
        if (!rt->screen) return false;
        r[0] = rt->screen;
        break;
    case SCREEN_BOUNDS: {
        const float bounds[] = {0, 0, 320, 480};
        void *result = guest_memory(rt, r[0], sizeof bounds);
        if (!result || (r[0] & 3u)) return false;
        memcpy(result, bounds, sizeof bounds);
        __android_log_print(ANDROID_LOG_INFO, TAG, "CGRect 0 0 320 480 stored at %08x", r[0]);
        break;
    }
    case INIT_WINDOW: {
        float frame[4];
        void *stack = guest_memory(rt, r[13], 2 * sizeof(float));
        void *stored_frame = guest_memory(rt, receiver + 4u, sizeof frame);
        if (!stack || !stored_frame || !rt->native_window || rt->window) return false;
        memcpy(&frame[0], &r[2], 2 * sizeof(float));
        memcpy(&frame[2], stack, 2 * sizeof(float));
        if (!isfinite(frame[0]) || !isfinite(frame[1]) || !isfinite(frame[2]) ||
            !isfinite(frame[3]) || frame[2] <= 0 || frame[3] <= 0) return false;
        memcpy(stored_frame, frame, sizeof frame);
        rt->window = receiver;
        r[0] = receiver;
        __android_log_print(ANDROID_LOG_INFO, TAG, "UIWindow frame %.0f %.0f %.0f %.0f native=%dx%d",
                            frame[0], frame[1], frame[2], frame[3],
                            ANativeWindow_getWidth(rt->native_window), ANativeWindow_getHeight(rt->native_window));
        break;
    }
#if GUEST_HAS_DISPLAY
    case INIT_EAGL_VIEW:
        if (!rt->native_window) return false;
        enter(&rt->guest, GUEST_VIEW_INIT);
        __android_log_print(ANDROID_LOG_INFO, TAG, "guest=%08x EAGLView initWithFrame: receiver=%08x",
                            site, receiver);
        return true;
#endif
#if GUEST_HAS_BUNDLE
    case MAIN_BUNDLE:
        if (!rt->bundle) {
            if (!open_bundle(rt)) {
                __android_log_print(ANDROID_LOG_ERROR, TAG, "guest=%08x bundle missing or unreadable: Payload/iFuse.app/Info.plist", site);
                return false;
            }
            rt->bundle = allocate(rt, cls);
        }
        if (!rt->bundle) return false;
        r[0] = rt->bundle;
        break;
    case RESOURCE_PATH:
        if (receiver != rt->bundle || rt->bundle_fd < 0) return false;
        if (!rt->bundle_path) rt->bundle_path = make_string(rt, rt->resource_path, strlen(rt->resource_path));
        if (!rt->bundle_path) return false;
        r[0] = rt->bundle_path;
        break;
    case DELETE_LAST_COMPONENT: {
        if (!object->string) return false;
        const char *last = strrchr(object->string, '/');
        if (!last || last == object->string) return false;
        r[0] = make_string(rt, object->string, (size_t)(last - object->string));
        if (!r[0]) return false;
        break;
    }
    case APPEND_STRING: {
        if (!object->string || r[2] != GUEST_DOCUMENTS_STRING) return false;
        char joined[GUEST_PATH_BUFFER];
        int length = snprintf(joined, sizeof joined, "%s/Documents/", object->string);
        if (length < 0 || (size_t)length >= sizeof joined) return false;
        r[0] = make_string(rt, joined, (size_t)length);
        if (!r[0]) return false;
        break;
    }
    case GET_C_STRING: {
        if (!object->string || r[2] != r[13] + 8u) return false;
        size_t length = strlen(object->string) + 1;
        char *destination = guest_memory(rt, r[2], GUEST_PATH_BUFFER);
        if (!destination || length >= GUEST_PATH_BUFFER) return false;
        memcpy(destination, object->string, length);
        break;
    }
#endif
    case FINISH_LAUNCHING:
        return false;
    }
    __android_log_print(ANDROID_LOG_INFO, TAG, "guest=%08x %s %s receiver=%08x r0=%08x",
                        site, cls->name, method->name, receiver, r[0]);
    enter(&rt->guest, r[14]);
    return true;
}

static bool launch_application(Runtime *rt) {
    uint32_t *r = rt->guest.r;
    if (!rt->pool_count || r[0] != 1 || !guest_memory(rt, r[1], 8) ||
        r[2] != 0 || r[3] != GUEST_DELEGATE_STRING) return false;
    __android_log_print(ANDROID_LOG_INFO, TAG, "guest=%08x UIApplicationMain argc=%u delegate=iFuseAppDelegate",
                        (r[14] & ~1u) - 4u, r[0]);
    uint32_t setup_pool = create(rt, GUEST_POOL_CLASS);
    rt->application = create(rt, APPLICATION_CLASS);
    rt->delegate = create(rt, GUEST_DELEGATE_CLASS);
    if (!setup_pool || !rt->application || !rt->delegate ||
        !drain_empty_bootstrap_pool(rt, setup_pool) || !create(rt, GUEST_POOL_CLASS)) return false;

    Object *delegate = find_object(rt, rt->delegate);
    const Method *launch = lookup(find_class(delegate->cls), GUEST_SEL_LAUNCH, false);
    if (!launch || launch->kind != FINISH_LAUNCHING) return false;
    r[0] = rt->delegate;
    r[1] = launch->selector;
    r[2] = rt->application;
#if GUEST_HAS_FRAME_LIFECYCLE
    r[14] = GUEST_HOST_RETURN;
#else
    r[14] = CALLBACK_RETURN | 1u;
#endif
    enter(&rt->guest, GUEST_DELEGATE_ENTRY);
    __android_log_print(ANDROID_LOG_INFO, TAG, "guest=%08x iFuseAppDelegate %s self=%08x app=%08x",
                        r[15], launch->name, r[0], r[2]);
    return true;
}

#if GUEST_HAS_DISPLAY
static bool initialize_view_super(Runtime *rt) {
    uint32_t *r = rt->guest.r;
    const void *super = guest_memory(rt, r[0], 8);
    const void *size = guest_memory(rt, r[13], 8);
    if (!super || !size || r[1] != GUEST_SEL_INIT_FRAME) return false;
    uint32_t descriptor[2];
    memcpy(descriptor, super, sizeof descriptor);
    Object *view = find_object(rt, descriptor[0]);
    if (!view || descriptor[1] != GUEST_VIEW_CLASS || view->cls != GUEST_VIEW_CLASS || view->has_frame) return false;
    float frame[4];
    memcpy(frame, &r[2], 8);
    memcpy(frame + 2, size, 8);
    r[0] = 0;
    if (rt->native_window && isfinite(frame[0]) && isfinite(frame[1]) &&
        isfinite(frame[2]) && isfinite(frame[3]) && frame[2] > 0 && frame[3] > 0) {
        memcpy(view->frame, frame, sizeof frame);
        view->has_frame = true;
        r[0] = view->address;
        __android_log_print(ANDROID_LOG_INFO, TAG, "UIView initWithFrame: receiver=%08x frame=%.0f,%.0f,%.0f,%.0f",
                            r[0], frame[0], frame[1], frame[2], frame[3]);
    }
    enter(&rt->guest, r[14]);
    return true;
}
#endif

static bool run_guest(Runtime *rt);

static void run_startup(Runtime *rt) {
    const uint32_t stack = GUEST_BASE + 0x2600u;
    const uint32_t argv0 = GUEST_BASE + 0x1000u;
    memcpy(guest_memory(rt, argv0, sizeof "iFuse"), "iFuse", sizeof "iFuse");
    word(rt, stack, 1);
    word(rt, stack + 4, argv0);
    rt->guest.r[13] = stack;
    rt->heap = GUEST_BASE + 0x3200u;
    for (size_t i = 0; i < sizeof classes / sizeof *classes; ++i) {
        uint32_t address = classes[i].address;
        if (address == GUEST_DELEGATE_CLASS
#if GUEST_HAS_DISPLAY
            || address == GUEST_VIEW_CLASS
#endif
#if GUEST_HAS_MOVIE
            || address == GUEST_MEDIA_CLASS
#endif
        ) continue;
        word(rt, address, address + 20u);
        word(rt, address + 4u, classes[i].superclass);
        word(rt, address + 20u, address + 20u);
    }
#if GUEST_HAS_MOVIE
    static const char completion[] = "MPMoviePlayerPlaybackDidFinishNotification";
    rt->movie.name = make_string(rt, completion, sizeof completion - 1);
    if (!rt->movie.name) return;
    word(rt, GUEST_BASE + GUEST_MOVIE_NOTIFICATION_OFFSET, rt->movie.name);
#endif
#if GUEST_HAS_AUDIO
    const char mode[] = "kCFRunLoopCommonModes";
    rt->audio.common_mode = make_string(rt, mode, sizeof mode - 1);
    if (!rt->audio.common_mode) return;
    word(rt, GUEST_COMMON_MODE_SLOT, rt->audio.common_mode);
#endif
#if GUEST_HAS_EAGL
    const char *keys[] = {"RetainedBacking", "RGBA8", "ColorFormat"};
    for (size_t i = 0; i < sizeof keys / sizeof *keys; ++i) {
        uint32_t object = make_string(rt, keys[i], strlen(keys[i]));
        if (!object) return;
        rt->graphics.keys[i] = object;
        uint32_t slot = GUEST_BASE + GUEST_EAGL_KEYS_OFFSET + (uint32_t)i * 4;
        uint32_t storage = slot + 0x10u;
        word(rt, slot, storage);
        word(rt, storage, object);
    }
#endif
    enter(&rt->guest, GUEST_START_ENTRY);
    run_guest(rt);
}

static bool run_guest(Runtime *rt) {
    while (true) {
#if GUEST_HAS_VFS_DECODE
        trace_runtime = rt;
#endif
        int status = translated(&rt->guest);
#if GUEST_HAS_VFS_DECODE
        trace_runtime = NULL;
#endif
        uint32_t pc = rt->guest.r[15];
        if (status != 0) {
            __android_log_print(ANDROID_LOG_ERROR, TAG, "blocked: AOT status=%d pc=%08x", status, pc);
            return false;
        }
#if GUEST_HAS_SESSION
        if (pc == GUEST_HOST_RETURN) return true;
#endif
#if GUEST_APPLICATION_EXIT
        if (pc == GUEST_APPLICATION_EXIT && rt->guest.r[14] == GUEST_APPLICATION_EXIT_RETURN && !rt->guest.r[0]) {
            __android_log_print(ANDROID_LOG_INFO, TAG,
                "Original runFrame shutdown completed; GL texture deletions=%u; finishing Android game activity",
                rt->shutdown_texture_deletions);
            rt->application_exit_requested = true;
            rt->session.foreground = false;
            sync_frame_timer(rt);
            if (rt->accelerometer.enabled) enable_accelerometer(rt, false);
            ANativeActivity_finish(rt->activity);
            return true;
        }
#endif
        if (pc == GUEST_UIKIT_STUB && launch_application(rt)) continue;
        if (pc == GUEST_OBJC_STUB && dispatch_message(rt, false)) continue;
        if (pc == GUEST_STRET_STUB && dispatch_message(rt, true)) continue;
#if GUEST_HAS_VFS
        if (dispatch_vfs_import(rt, pc)) continue;
#if GUEST_HAS_VFS_MEMBERS
#if GUEST_HAS_VFS_SETTINGS
#if GUEST_HAS_VFS_PREFERENCES
#if GUEST_HAS_VFS_EFFECTS
#if GUEST_HAS_VFS_TITLE
        if (pc == GUEST_TITLE_STARTUP_BOUNDARY) {
#if GUEST_HAS_VFS_MENU_INIT_TAIL
            __android_log_print(ANDROID_LOG_INFO, TAG,
                                "original Menu::Init returned pc=%08x result=%u uploads=%u",
                                pc, rt->guest.r[0], rt->graphics.texture_upload_count);
#else
            __android_log_print(ANDROID_LOG_INFO, TAG,
#if GUEST_HAS_VFS_SCENE
                                "original menu finished loading scene resources pc=%08x uploads=%u",
#elif GUEST_HAS_VFS_SKIN
                                "original menu reached track resource loading pc=%08x uploads=%u",
#elif GUEST_HAS_VFS_KARTS
                                "original kart resource load reached skinned mesh loader pc=%08x uploads=%u",
#else
                                "original menu static resources reached kart constructor pc=%08x uploads=%u",
#endif
                                pc, rt->graphics.texture_upload_count);
#endif
            return false;
        }
#elif GUEST_HAS_VFS_MESH
        if (pc == GUEST_MESH_STARTUP_BOUNDARY) {
            __android_log_print(ANDROID_LOG_INFO, TAG,
                                "original menu construction reached display setup pc=%08x uploads=%u",
                                pc, rt->graphics.texture_upload_count);
            return false;
        }
#elif GUEST_HAS_VFS_IFF
        if (pc == GUEST_MESH_PAYLOAD_BOUNDARY) {
            __android_log_print(ANDROID_LOG_INFO, TAG,
                                "original mesh header read; next mesh payload pc=%08x uploads=%u",
                                pc, rt->graphics.texture_upload_count);
            return false;
        }
#elif GUEST_HAS_VFS_MODEL
        if (pc == GUEST_MODEL_LOADER_BOUNDARY) {
            __android_log_print(ANDROID_LOG_INFO, TAG,
                                "original mesh stream opened; next model parser pc=%08x uploads=%u",
                                pc, rt->graphics.texture_upload_count);
            return false;
        }
#elif GUEST_HAS_VFS_PNG_DECODE
        if (pc == GUEST_EFFECT_SURFACE3D_BOUNDARY) {
            __android_log_print(ANDROID_LOG_INFO, TAG,
                                "original effect textures returned; next Surface3D pc=%08x uploads=%u",
                                pc, rt->graphics.texture_upload_count);
            return false;
        }
#elif GUEST_HAS_VFS_PNG_HEADER
        if (pc == GUEST_PNG_CHUNKS_BOUNDARY) {
            __android_log_print(ANDROID_LOG_INFO, TAG,
                                "original effect surface allocated; next PNG chunks pc=%08x uploads=%u",
                                pc, rt->graphics.texture_upload_count);
            return false;
        }
#else
        if (pc == GUEST_PNG_DECODE_BOUNDARY) {
            __android_log_print(ANDROID_LOG_INFO, TAG,
                                "original effect texture identified as PNG; next decode pc=%08x uploads=%u",
                                pc, rt->graphics.texture_upload_count);
            return false;
        }
#endif
#else
        if (pc == GUEST_EFFECTS_CONSTRUCTION_BOUNDARY) {
            __android_log_print(ANDROID_LOG_INFO, TAG,
                                "original ResourceManager constructed; next effects allocation pc=%08x uploads=%u",
                                pc, rt->graphics.texture_upload_count);
            return false;
        }
#endif
#endif
        if (pc == GUEST_SETTINGS_DELETE_BOUNDARY
#if !GUEST_HAS_VFS_PREFERENCES
            || pc == GUEST_SETTINGS_SAVE_BOUNDARY
#endif
        ) {
            __android_log_print(ANDROID_LOG_INFO, TAG, "original settings path paused at pc=%08x uploads=%u",
                                pc, rt->graphics.texture_upload_count);
            return false;
        }
#elif GUEST_HAS_VFS_ENGINE
        if (pc == GUEST_SETTINGS_READ_BOUNDARY) {
            __android_log_print(ANDROID_LOG_INFO, TAG,
                                "original settings load entered; next ResFile::Load target=%08x uploads=%u",
                                pc, rt->graphics.texture_upload_count);
            return false;
        }
#elif GUEST_HAS_VFS_FONTS
        if (pc == GUEST_FONTS_RETURN_BOUNDARY) {
            __android_log_print(ANDROID_LOG_INFO, TAG,
                                "original Fonts::Init returned result=%u uploads=%u; next GameSkeleton::Init pc=%08x",
                                rt->guest.r[0], rt->graphics.texture_upload_count, pc);
            return false;
        }
#elif GUEST_HAS_VFS_TEXTURE
        if (pc == GUEST_FONT_RETURN_BOUNDARY) {
            __android_log_print(ANDROID_LOG_INFO, TAG,
                                "original first font returned result=%u uploads=%u; next Fonts::Init pc=%08x",
                                rt->guest.r[0], rt->graphics.texture_upload_count, pc);
            return false;
        }
#elif GUEST_HAS_VFS_ATLAS
        if (pc == GUEST_ATLAS_READY_BOUNDARY) {
            __android_log_print(ANDROID_LOG_INFO, TAG,
                                "original font data returned result=%u; next PUnicodeFont3D texture setup pc=%08x",
                                rt->guest.r[0], pc);
            return false;
        }
#elif GUEST_HAS_VFS_FONT
        if (pc == GUEST_FONT_ATLAS_BOUNDARY) {
            __android_log_print(ANDROID_LOG_INFO, TAG,
                                "original font atlas header read; next PSurface::AllocSurface target=%08x width=%u height=%u",
                                pc, rt->guest.r[0], rt->guest.r[1]);
            return false;
        }
#elif GUEST_HAS_VFS_DECODE
        if (pc == GUEST_FONT_LOAD_VIRTUAL_CALL) {
            __android_log_print(ANDROID_LOG_INFO, TAG,
                                "original PZStream::Open returned; next font decoder target=%08x stream=%08x",
                                rt->guest.r[3], rt->guest.r[1]);
            return false;
        }
#elif GUEST_HAS_VFS_INFLATE
        if (pc == GUEST_PACKED_OPEN_BOUNDARY) {
            __android_log_print(ANDROID_LOG_INFO, TAG,
                                "original VFS opened packed stream; next PZStream::DoOpen target=%08x file=%08x",
                                pc, rt->guest.r[0]);
            return false;
        }
#else
        if (pc == GUEST_PACKED_STREAM_BOUNDARY) {
            __android_log_print(ANDROID_LOG_INFO, TAG,
                                "original PVFS selected packed stream; next PZStream constructor target=%08x object=%08x source=%08x",
                                pc, rt->guest.r[0], rt->guest.r[1]);
            return false;
        }
#endif
#else
        if (pc == GUEST_FONT_INIT_BOUNDARY) {
            __android_log_print(ANDROID_LOG_INFO, TAG, "original VFS constructor returned; next Fonts::Init target=%08x",
                                pc);
            return false;
        }
#endif
#endif
#if GUEST_HAS_EAGL
        if (dispatch_eagl_import(rt, pc)) continue;
#if GUEST_HAS_FRAME_LIFECYCLE
        if (pc == GUEST_FRAME_USLEEP) {
            rt->guest.r[0] = (uint32_t)usleep(rt->guest.r[0]);
            enter(&rt->guest, rt->guest.r[14]);
            continue;
        }
#endif
#if GUEST_HAS_TOUCH
        if (dispatch_touch_import(rt, pc)) continue;
#endif
#if GUEST_HAS_P3D
#if !GUEST_HAS_VFS
        if (pc == GUEST_PVFS_ENTRY) {
            __android_log_print(ANDROID_LOG_INFO, TAG, "InitGL returned; next original PVFS constructor target=%08x",
                                pc);
            return false;
        }
#endif
#elif GUEST_HAS_RENDER_INIT
        if (pc == GUEST_GL_STATE_BOUNDARY) {
            __android_log_print(ANDROID_LOG_ERROR, TAG,
                                "guest=%08x uncompiled GLES::glStateUpdate target=%08x mask=%08x flags=%08x",
                                (rt->guest.r[14] & ~1u) - 4u, pc, rt->guest.r[1], rt->guest.r[2]);
            return false;
        }
#else
        if (pc == 0x2b02cu) {
            __android_log_print(ANDROID_LOG_INFO, TAG,
                                "original PDisplay::Get3D returned display=%08x; next GameSkeleton::Init pc=%08x",
                                rt->guest.r[0], pc);
            return false;
        }
#endif
#endif
#if GUEST_HAS_DISPLAY
        if (pc == GUEST_SUPERSEND && initialize_view_super(rt)) continue;
        if (pc == GUEST_DISPLAY_MEMCPY && rt->guest.r[0] == GUEST_DISPLAY_CONFIG && rt->guest.r[2] == 7) {
            void *config = rt->guest.memory + GUEST_DISPLAY_CONFIG_OFFSET;
            const void *source = guest_memory(rt, rt->guest.r[1], 7);
            if (source) {
                memcpy(config, source, 7);
                enter(&rt->guest, rt->guest.r[14]);
                continue;
            }
        }
#if !GUEST_HAS_EAGL
        if (pc == GUEST_OBJC_STUB && rt->guest.r[0] == GUEST_ACCELEROMETER_CLASS &&
            rt->guest.r[1] == GUEST_SEL_SHARED_ACCELEROMETER)
            __android_log_print(ANDROID_LOG_ERROR, TAG, "guest=%08x unbound UIAccelerometer sharedAccelerometer",
                                (rt->guest.r[14] & ~1u) - 4u);
#endif
#endif
#if GUEST_HAS_BUNDLE
        if ((pc == GUEST_STRLEN_STUB || pc == GUEST_SETENV_STUB) && dispatch_bundle_libc(rt, pc)) continue;
#if GUEST_HAS_CPP
        if (pc == GUEST_SJLJ_REGISTER_STUB && dispatch_sjlj(rt, true)) continue;
        if (pc == GUEST_SJLJ_UNREGISTER_STUB && dispatch_sjlj(rt, false)) continue;
        if (pc == GUEST_MALLOC_STUB && dispatch_cpp_allocator(rt, true)) continue;
        if (pc == GUEST_FREE_STUB && dispatch_cpp_allocator(rt, false)) continue;
        if (pc == GUEST_SJLJ_RESUME_STUB)
            __android_log_print(ANDROID_LOG_ERROR, TAG, "exception propagation unavailable for guest personality %08x", GUEST_PERSONALITY);
#if GUEST_HAS_AUDIO
        if (dispatch_audio(rt, pc)) continue;
#if !GUEST_HAS_SESSION
        if (pc == GUEST_AUDIO_SESSION_INIT)
            __android_log_print(ANDROID_LOG_ERROR, TAG,
                                "guest=0007d22c unbound AudioSessionInitialize queue-buffers=%u interruption=%08x",
                                rt->audio.buffers, rt->guest.r[2]);
#endif
#else
        if (pc == GUEST_AUDIO_OPEN) report_audio_open(rt);
#endif
#else
        if (pc == GUEST_SJLJ_REGISTER_STUB) {
            const uint32_t sp = rt->guest.r[13];
            const uint32_t context_pointer = rt->guest.r[0];
            const void *bytes = guest_memory(rt, context_pointer, 11 * sizeof(uint32_t));
            const void *saved = guest_memory(rt, sp + 0x3cu, sizeof rt->guest.vfp_saved);
            if (bytes && saved && context_pointer == sp + 8u) {
                uint32_t context[11];
                memcpy(context, bytes, sizeof context);
                bool vfp_matches = !memcmp(saved, rt->guest.vfp_saved, sizeof rt->guest.vfp_saved);
                __android_log_print(ANDROID_LOG_INFO, TAG,
                                    "manager SjLj frame=%08x personality=%08x lsda=%08x landing=%08x sp=%08x vfp=%s",
                                    context_pointer, context[6], context[7], context[9], context[10],
                                    vfp_matches ? "saved" : "mismatch");
                if (!vfp_matches || context[7] != GUEST_MANAGER_LSDA || context[9] != 0x7e1ddu || context[10] != sp) {
                    __android_log_print(ANDROID_LOG_ERROR, TAG, "invalid manager SjLj frame");
                    return;
                }
            } else {
                __android_log_print(ANDROID_LOG_ERROR, TAG, "invalid manager SjLj frame pointer");
                return;
            }
            __android_log_print(ANDROID_LOG_ERROR, TAG, "guest=%08x unbound _Unwind_SjLj_Register and __gxx_personality_sj0",
                                (rt->guest.r[14] & ~1u) - 4u);
        }
#endif
#endif
        __android_log_print(ANDROID_LOG_ERROR, TAG, "blocked: import=%08x lr=%08x", pc, rt->guest.r[14]);
        return false;
    }
}

#if GUEST_WIDE_PROJECTION_POINT
static void refresh_display_rotation(ANativeActivity *activity) {
    Runtime *rt = activity->instance;
    if (!rt) return;
    JNIEnv *env = activity->env;
    jmethodID method = movie_activity_method(rt, "displayRotation", "()I");
    if (!method) return;
    jint rotation = (*env)->CallIntMethod(env, activity->clazz, method);
    if (movie_jni_ok(env)) rt->graphics.display_rotation = rotation;
#if GUEST_HAS_TITLE_RENDER
    jmethodID inset = movie_activity_method(rt, "gameSurfaceInsets", "()J");
    if (!inset) return;
    uint64_t pixels = (uint64_t)(*env)->CallLongMethod(env, activity->clazz, inset);
    if (!movie_jni_ok(env)) return;
    DisplayInsets current = {(int)(pixels & 0xffff), (int)((pixels >> 16) & 0xffff),
                             (int)((pixels >> 32) & 0xffff), (int)(pixels >> 48)};
    DisplayInsets old = rt->graphics.surface_insets;
    if (current.left != old.left || current.top != old.top || current.right != old.right || current.bottom != old.bottom) {
        rt->graphics.surface_insets = current;
        rt->graphics.geometry_dirty = true;
    }
#ifdef IFUSE_ADAPTIVE_CONTROLS
    Graphics *g = &rt->graphics;
    int hard_left = current.left, count = -1;
    DisplayControlBounds cutouts[4] = {0};
    jmethodID method_cutouts = movie_activity_method(rt, "gameHudCutouts", "()[I");
    if (method_cutouts) {
        jintArray array = (jintArray)(*env)->CallObjectMethod(env, activity->clazz, method_cutouts);
        if (movie_jni_ok(env) && array) {
            const jsize length = (*env)->GetArrayLength(env, array);
            if (length >= 1 && length <= 17 && (length - 1) % 4 == 0) {
                jint values[17];
                (*env)->GetIntArrayRegion(env, array, 0, length, values);
                if (movie_jni_ok(env)) {
                    hard_left = values[0];
                    count = (length - 1) / 4;
                    for (int i = 0; i < count; ++i)
                        cutouts[i] = (DisplayControlBounds){values[1+4*i], values[2+4*i],
                                                           values[3+4*i], values[4+4*i]};
                }
            }
            (*env)->DeleteLocalRef(env, array);
        }
    }
    if (count != g->hud_cutout_count || hard_left != g->hud_hard_left ||
        memcmp(cutouts, g->hud_cutouts, sizeof cutouts)) {
        g->hud_cutout_count = count;
        g->hud_hard_left = hard_left;
        memcpy(g->hud_cutouts, cutouts, sizeof cutouts);
        g->geometry_dirty = true;
    }
#endif
#endif
}

static void display_configuration_changed(ANativeActivity *activity) {
    Runtime *rt = activity->instance;
    if (!rt) return;
    rt->graphics.rotation_refresh_polls = 4;
    refresh_display_rotation(activity);
}
#endif

static void window_created(ANativeActivity *activity, ANativeWindow *window) {
    Runtime *rt = activity->instance;
    if (!rt || !window) return;
    rt->native_window = window;
#if GUEST_WIDE_PROJECTION_POINT
    refresh_display_rotation(activity);
#endif
#if GUEST_HAS_EAGL
    if (rt->started && rt->graphics.context != EGL_NO_CONTEXT &&
        rt->graphics.surface == EGL_NO_SURFACE && choose_eagl_surface(rt) &&
        !make_eagl_current(rt, rt->graphics.guest_context))
        destroy_eagl_surface(&rt->graphics);
#endif
    if (rt->started) {
#if GUEST_HAS_FRAME_LIFECYCLE
        sync_frame_timer(rt);
#endif
        return;
    }
    rt->started = true;
    run_startup(rt);
}

static void window_destroyed(ANativeActivity *activity, ANativeWindow *window) {
    Runtime *rt = activity->instance;
    if (rt && rt->native_window == window) {
#if GUEST_HAS_EAGL
        destroy_eagl_surface(&rt->graphics);
#endif
        rt->native_window = NULL;
#if GUEST_HAS_FRAME_LIFECYCLE
        sync_frame_timer(rt);
#endif
    }
}

#if GUEST_HAS_TITLE_RENDER
static void window_resized(ANativeActivity *activity, ANativeWindow *window) {
    Runtime *rt = activity->instance;
    if (rt && rt->native_window == window) {
        rt->graphics.geometry_dirty = true;
#if GUEST_WIDE_PROJECTION_POINT
        refresh_display_rotation(activity);
#endif
    }
}

static void content_rect_changed(ANativeActivity *activity, const ARect *rect) {
    (void)rect;
    Runtime *rt = activity->instance;
    if (rt) window_resized(activity, rt->native_window);
}
#endif

#if GUEST_HAS_SESSION
static void pause_activity(ANativeActivity *activity) {
    Runtime *rt = activity->instance;
    rt->session.foreground = false;
#if GUEST_HAS_FRAME_LIFECYCLE
    sync_frame_timer(rt);
#endif
#if GUEST_HAS_EAGL
    if (rt->accelerometer.enabled) enable_accelerometer(rt, false);
#endif
    if (rt->session.category == AUDIO_AMBIENT) deliver_audio_interruption(rt, true, "activity");
}

static void resume_activity(ANativeActivity *activity) {
    Runtime *rt = activity->instance;
#if GUEST_APPLICATION_EXIT
    if (rt->application_exit_requested) return;
#endif
    rt->session.foreground = true;
#if GUEST_HAS_EAGL
    if (rt->accelerometer.delegate) enable_accelerometer(rt, true);
#endif
    deliver_audio_interruption(rt, false, "activity");
#if GUEST_HAS_FRAME_LIFECYCLE
    sync_frame_timer(rt);
#endif
}
#endif

static void destroy(ANativeActivity *activity) {
#if GUEST_HAS_BUNDLE
    Runtime *rt = activity->instance;
    if (rt) {
#ifdef IFUSE_HD_EXPERIMENT
        if (rt->hd_asset) AAsset_close(rt->hd_asset);
#endif
#if GUEST_HAS_FRAME_LIFECYCLE
        if (rt->frame_looper) {
            ALooper_removeFd(rt->frame_looper, rt->frame_timer_fd);
            ALooper_release(rt->frame_looper);
        }
        if (rt->frame_timer_fd >= 0) close(rt->frame_timer_fd);
#endif
#if GUEST_HAS_EAGL
        destroy_eagl(rt);
#endif
#if GUEST_WIDE_VISIBILITY_RESET
        free(rt->graphics.visibility.entries);
#endif
#if GUEST_HAS_AUDIO
        if (rt->audio.stream) AAudioStream_close(rt->audio.stream);
#endif
#if GUEST_APPLICATION_EXIT
        if (rt->application_exit_requested)
            __android_log_print(ANDROID_LOG_INFO, TAG, "Android game activity released EGL and audio resources");
#endif
#if GUEST_HAS_SESSION
        if (rt->session.looper) {
            ALooper_removeFd(rt->session.looper, rt->session.route_event);
            ALooper_release(rt->session.looper);
        }
        if (rt->session.route_event >= 0) close(rt->session.route_event);
#endif
        if (rt->bundle_fd >= 0) close(rt->bundle_fd);
#if GUEST_HAS_VFS
        if (rt->archive_fd >= 0) close(rt->archive_fd);
#endif
#if GUEST_HAS_VFS_MEMBERS
        if (rt->loose_font_fd >= 0) close(rt->loose_font_fd);
#endif
#if GUEST_HAS_VFS_PREFERENCES
        if (rt->settings_write_fd >= 0) close_settings_write(rt, false);
#endif
        for (size_t i = 0; i < sizeof rt->objects / sizeof *rt->objects; ++i) free(rt->objects[i].string);
    }
#endif
    free(activity->instance);
    activity->instance = NULL;
}

void ANativeActivity_onCreate(ANativeActivity *activity, void *saved_state, size_t saved_state_size) {
    (void)saved_state;
    (void)saved_state_size;
    Runtime *rt = calloc(1, sizeof *rt);
    if (!rt) {
        ANativeActivity_finish(activity);
        return;
    }
    rt->activity = activity;
#if GUEST_HAS_TITLE_RENDER
    rt->graphics.hud_cutout_count = -1;
#endif
#ifdef IFUSE_HD_EXPERIMENT
    rt->hd_last_vfs_seek = -1;
    rt->hd_blend_src = GL_ONE;
    rt->hd_blend_dst = GL_ZERO;
#endif
#if GUEST_HAS_FRAME_LIFECYCLE
    rt->frame_timer_fd = -1;
#if GUEST_HAS_MOVIE
    JNIEnv *env = activity->env;
#ifdef IFUSE_HD_EXPERIMENT
    jmethodID managed = movie_activity_method(rt, "managedGraphicsPacks", "()Z");
    if (managed) {
        const jboolean requested = (*env)->CallBooleanMethod(env, activity->clazz, managed);
        rt->hd_managed_packs = movie_jni_ok(env) && requested;
    }
    if (rt->hd_managed_packs) {
        jmethodID method = movie_activity_method(rt, "graphicsPackRoot", "(Z)Ljava/lang/String;");
        if (method) {
            char *const roots[] = {rt->hd_graphics_root, rt->hd_models_root};
            for (unsigned i = 0; i < sizeof roots / sizeof *roots; ++i) {
                jstring path = (*env)->CallObjectMethod(env, activity->clazz, method, (jboolean)i);
                if (!movie_jni_ok(env) || !path) continue;
                const char *text = (*env)->GetStringUTFChars(env, path, NULL);
                if (movie_jni_ok(env) && text) {
                    const size_t size = strlen(text);
                    if (size < sizeof rt->hd_graphics_root && text[0] == '/') memcpy(roots[i], text, size + 1);
                    (*env)->ReleaseStringUTFChars(env, path, text);
                }
                (*env)->DeleteLocalRef(env, path);
            }
        }
    }
    jmethodID hd = movie_activity_method(rt, "wantsHdPack", "()Z");
    if (hd) {
        jboolean requested = (*env)->CallBooleanMethod(env, activity->clazz, hd);
        rt->hd_enabled = movie_jni_ok(env) && requested &&
            (!rt->hd_managed_packs || hd_pack_root(rt, false) || hd_pack_root(rt, true));
    }
    rt->hd_visibility = rt->hd_mipmaps = rt->hd_enabled;
    rt->hd_anisotropy = rt->hd_enabled ? IFUSE_HD_ANISOTROPY_DEFAULT : 1;
    rt->graphics.raster_scale = rt->hd_enabled ?
#ifdef IFUSE_HYBRID_CANDIDATE
        2 : 1;
#else
        3 : 1;
#endif
#ifdef IFUSE_HD_STABILISATION
    rt->graphics.hd_depth24_requested = rt->hd_enabled;
#endif
#ifdef IFUSE_HD_MODERN
#ifdef IFUSE_HD_MODEL_DIAGNOSTICS
    rt->hd_diagnostic_mask = HD_DIAG_ALL;
    char diagnostic_path[512], diagnostic_name[32], extra;
    const int diagnostic_size = snprintf(diagnostic_path, sizeof diagnostic_path, "%s/hd-diagnostic-mode",
                                         activity->internalDataPath);
    if (diagnostic_size > 0 && (size_t)diagnostic_size < sizeof diagnostic_path) {
        FILE *mode = fopen(diagnostic_path, "r");
        if (mode) {
            rt->hd_diagnostic_fixed_workload = fscanf(mode, "%31s %c", diagnostic_name, &extra) == 1 &&
                hd_diagnostic_mode(diagnostic_name, &rt->hd_diagnostic_mask);
            fclose(mode);
            if (rt->hd_diagnostic_fixed_workload) {
                __android_log_print(ANDROID_LOG_INFO, TAG, "HD model diagnostic mode=%s mask=%u enabled=%d",
                                    diagnostic_name, rt->hd_diagnostic_mask, rt->hd_enabled);
            } else {
                __android_log_print(ANDROID_LOG_ERROR, TAG, "Invalid HD model diagnostic mode; using normal rendering");
            }
        }
    }
#endif
    char hud_path[512];
    const char *models_root = hd_pack_root(rt, true);
    int model_size = models_root ? snprintf(hud_path, sizeof hud_path, "%s/hd-models", models_root) : -1;
    if (rt->hd_enabled && model_size > 0 && (size_t)model_size < sizeof hud_path)
        rt->graphics.hd_models = hd_models_open(hud_path);
#ifdef IFUSE_HD_MODEL_DIAGNOSTICS
    bool pose_cache = true, pose_cache_valid = true;
    const int cache_size = snprintf(diagnostic_path, sizeof diagnostic_path, "%s/hd-diagnostic-pose-cache",
                                    activity->internalDataPath);
    if (cache_size > 0 && (size_t)cache_size < sizeof diagnostic_path) {
        FILE *setting = fopen(diagnostic_path, "r");
        if (setting) {
            pose_cache_valid = fscanf(setting, "%31s %c", diagnostic_name, &extra) == 1 &&
                (!strcmp(diagnostic_name, "on") || !strcmp(diagnostic_name, "off"));
            if (pose_cache_valid) pose_cache = !strcmp(diagnostic_name, "on");
            fclose(setting);
        }
    }
    hd_models_set_pose_cache(rt->graphics.hd_models, pose_cache);
    __android_log_print(pose_cache_valid ? ANDROID_LOG_INFO : ANDROID_LOG_ERROR, TAG,
                        "HD pose cache=%s config_valid=%d registry=%d", pose_cache ? "on" : "off",
                        pose_cache_valid, rt->graphics.hd_models != NULL);
#ifdef IFUSE_HD_SKIN_VBO
    const int vbo_size = snprintf(diagnostic_path, sizeof diagnostic_path, "%s/hd-diagnostic-skin-vbo.request",
                                  activity->internalDataPath);
    rt->graphics.hd_diagnostic_skin_vbo = rt->graphics.hd_models && vbo_size > 0 &&
        (size_t)vbo_size < sizeof diagnostic_path && access(diagnostic_path, F_OK) == 0;
    __android_log_print(ANDROID_LOG_INFO, TAG, "HD skin VBO=%s",
                        rt->graphics.hd_diagnostic_skin_vbo ? "on" : "off");
#endif
#endif
    model_size = snprintf(hud_path, sizeof hud_path, "%s/hd-lod1-baseline.request", activity->internalDataPath);
    rt->graphics.hd_lod_baseline = model_size > 0 && (size_t)model_size < sizeof hud_path && access(hud_path, F_OK) == 0;
#ifdef IFUSE_HYBRID_CANDIDATE
    rt->graphics.hd_lod_baseline = false;
#endif
    model_size = snprintf(hud_path, sizeof hud_path, "%s/hd-copy-present.request", activity->internalDataPath);
    rt->graphics.hd_copy_present = model_size > 0 && (size_t)model_size < sizeof hud_path && access(hud_path, F_OK) == 0;
    model_size = snprintf(hud_path, sizeof hud_path, "%s/hd-model-capture.request", activity->internalDataPath);
    if (rt->hd_enabled && model_size > 0 && (size_t)model_size < sizeof hud_path && access(hud_path, F_OK) == 0) {
        rt->graphics.hd_model_capture_requested = true;
        rt->graphics.hd_model_capture_budget = HD_MODEL_CAPTURE_LIMIT;
    }
    model_size = snprintf(hud_path, sizeof hud_path, "%s/hd-scene-capture.request", activity->internalDataPath);
    rt->graphics.hd_capture_scene_models = model_size > 0 && (size_t)model_size < sizeof hud_path && access(hud_path, F_OK) == 0;
#ifdef IFUSE_GRAPHICS_PROBE
    model_size = snprintf(hud_path, sizeof hud_path, "%s/hd-vehicle-trace.request", activity->internalDataPath);
    if (rt->hd_enabled && model_size > 0 && (size_t)model_size < sizeof hud_path && unlink(hud_path) == 0) {
        model_size = snprintf(hud_path, sizeof hud_path, "%s/hd-vehicle-trace.tsv", activity->internalDataPath);
        if (model_size > 0 && (size_t)model_size < sizeof hud_path) {
            rt->graphics.hd_vehicle_trace = fopen(hud_path, "w");
            if (rt->graphics.hd_vehicle_trace) {
                setvbuf(rt->graphics.hd_vehicle_trace, NULL, _IOLBF, 0);
                fputs("frame\ttick\tcart\tslot\tindices\tbones\tcenter_valid\tx_q16\ty_q16\tz_q16\tspin_q16\tsteer_q16\tscale_q16\tspeed_q16\tforce_brake\tstate_before\tstate_after\tposed_hash\n",
                      rt->graphics.hd_vehicle_trace);
            }
        }
    }
#endif
    int hud_size = snprintf(hud_path, sizeof hud_path, "%s/hd-upload-trace.request", activity->internalDataPath);
    rt->hd_upload_trace = hud_size > 0 && (size_t)hud_size < sizeof hud_path && access(hud_path, F_OK) == 0;
    hud_size = snprintf(hud_path, sizeof hud_path, "%s/hd-hud-baseline", activity->internalDataPath);
    rt->graphics.hd_hud_baseline = hud_size > 0 && (size_t)hud_size < sizeof hud_path && access(hud_path, F_OK) == 0;
    hud_size = snprintf(hud_path, sizeof hud_path, "%s/hd-hud-motion.request", activity->internalDataPath);
    if (hud_size > 0 && (size_t)hud_size < sizeof hud_path && access(hud_path, F_OK) == 0) {
        hud_size = snprintf(hud_path, sizeof hud_path, "%s/hd-hud-motion.tsv", activity->internalDataPath);
        if (hud_size > 0 && (size_t)hud_size < sizeof hud_path) {
            FILE *trace = fopen(hud_path, "w");
            if (trace) {
                setvbuf(trace, NULL, _IOLBF, 0);
                fputs("frame\tns\tkind\tx_original\ty_original\tx_render\ty_render\tfraction_q16\tguest_updates\n", trace);
                rt->graphics.hd_hud_trace = trace;
            }
        }
    }
#endif
#ifdef IFUSE_VISIBILITY_TEST
    char test_path[1024];
    int test_len = snprintf(test_path, sizeof test_path, "%s/visibility-depth.txt", activity->internalDataPath);
    if (rt->hd_enabled && test_len > 0 && (size_t)test_len < sizeof test_path) {
        FILE *test = fopen(test_path, "r");
        unsigned value = 0;
        if (test) {
            if (fscanf(test, "%u", &value) == 1 &&
                (value == 245 || value == 350 || value == 525 || value == 700 || value == 1050 || value == 1400)) {
                rt->test_view_depth = value;
                rt->hd_visibility = value > 245;
            }
            fclose(test);
        }
    }
    int options_len = snprintf(test_path, sizeof test_path, "%s/hd-render-test.txt", activity->internalDataPath);
    if (rt->hd_enabled && options_len > 0 && (size_t)options_len < sizeof test_path) {
        FILE *options = fopen(test_path, "r");
        if (options) {
            unsigned textures, far, mipmaps, aniso, scale, samples, depth = 16;
            char trailing;
            const int fields = fscanf(options, "%u %u %u %u %u %u %u %c",
                &textures, &far, &mipmaps, &aniso, &scale, &samples, &depth, &trailing);
            if ((fields == 7 || (fields == 6 && feof(options))) &&
                (depth == 16 || depth == 24) &&
                textures <= 1 && mipmaps <= 1 &&
                (aniso == 0 || aniso == 1 || aniso == 4 || aniso == 8 || aniso == 16) &&
                scale >= 1 && scale <= 4 &&
                (samples == 0 || samples == 2 || samples == 4) &&
                (far == 245 || far == 350 || far == 525 || far == 700 || far == 1050 || far == 1400)) {
                rt->test_view_depth = far;
                rt->hd_visibility = far > 245;
                rt->hd_mipmaps = mipmaps;
                rt->hd_anisotropy = aniso;
                rt->graphics.raster_scale = (int)scale;
                rt->graphics.hd_samples_requested = samples;
                rt->graphics.hd_depth24_requested = depth == 24;
                __android_log_print(ANDROID_LOG_INFO, TAG, "HD render diagnostic legacy_texture_field=%u far=%u mipmaps=%u aniso=%u scale=%u msaa_requested=%u depth_requested=%u",
                                    textures, far, mipmaps, aniso, scale, samples, depth);
            } else {
                __android_log_print(ANDROID_LOG_WARN, TAG, "HD render diagnostic rejected invalid options");
            }
            fclose(options);
        }
    }
#endif
#if defined(IFUSE_HD_MODEL_DIAGNOSTICS) && defined(IFUSE_HD_SKIN_VBO)
    const int raster_size = snprintf(diagnostic_path, sizeof diagnostic_path, "%s/hd-diagnostic-raster",
                                     activity->internalDataPath);
    if (rt->hd_enabled && raster_size > 0 && (size_t)raster_size < sizeof diagnostic_path) {
        FILE *raster = fopen(diagnostic_path, "r");
        if (raster) {
            unsigned scale;
            bool valid = fscanf(raster, "%u %c", &scale, &extra) == 1 && (scale == 2 || scale == 3);
            fclose(raster);
            if (valid) rt->graphics.raster_scale = (int)scale;
            __android_log_print(valid ? ANDROID_LOG_INFO : ANDROID_LOG_ERROR, TAG,
                                "HD diagnostic raster=%d config_valid=%d", rt->graphics.raster_scale, valid);
        }
    }
#endif
    __android_log_print(ANDROID_LOG_INFO, TAG, "HD launcher enabled=%d raster=%d mipmaps=%d aniso=%u msaa=%u assets=%s",
        rt->hd_enabled, rt->graphics.raster_scale, rt->hd_mipmaps, rt->hd_anisotropy,
        rt->graphics.hd_samples_requested, rt->hd_enabled ? "lazy" : "disabled");
#endif
    jmethodID frame_rate = movie_activity_method(rt, "wantsHighFrameRate", "()Z");
    if (frame_rate) {
        jboolean requested = (*env)->CallBooleanMethod(env, activity->clazz, frame_rate);
        rt->high_frame_rate = movie_jni_ok(env) && requested;
    }
#if GUEST_WIDE_PROJECTION_POINT
    jmethodID widescreen = movie_activity_method(rt, "wantsWidescreen", "()Z");
    if (widescreen) {
        jboolean requested = (*env)->CallBooleanMethod(env, activity->clazz, widescreen);
        rt->graphics.expand_view = movie_jni_ok(env) && requested;
    }
    activity->callbacks->onConfigurationChanged = display_configuration_changed;
#endif
#endif
#endif
#if GUEST_HAS_BUNDLE
    rt->bundle_fd = -1;
#endif
#if GUEST_HAS_VFS
    rt->archive_fd = -1;
#endif
#if GUEST_HAS_VFS_MEMBERS
    rt->loose_font_fd = -1;
#endif
#if GUEST_HAS_VFS_PREFERENCES
    rt->settings_directory = -1;
    rt->settings_write_fd = -1;
#endif
    activity->instance = rt;
#if GUEST_HAS_SESSION
    rt->session.route_event = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    activity->callbacks->onPause = pause_activity;
    activity->callbacks->onResume = resume_activity;
#endif
    activity->callbacks->onNativeWindowCreated = window_created;
    activity->callbacks->onNativeWindowDestroyed = window_destroyed;
#if GUEST_HAS_TITLE_RENDER
    activity->callbacks->onNativeWindowResized = window_resized;
    activity->callbacks->onContentRectChanged = content_rect_changed;
#endif
#if GUEST_HAS_TOUCH
    activity->callbacks->onInputQueueCreated = attach_touch_queue;
    activity->callbacks->onInputQueueDestroyed = detach_touch_queue;
#endif
    activity->callbacks->onDestroy = destroy;
}
