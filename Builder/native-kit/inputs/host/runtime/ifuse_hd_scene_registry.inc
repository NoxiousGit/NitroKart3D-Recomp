#include "hd_scene_batch_selection.h"
enum { HD_SCENE_MODELS = 32, HD_SCENE_INSTANCES = 256, HD_SCENE_CACHE = 2048 };

typedef struct {
    char mesh[64], atlas[64];
    uint32_t width, height;
    uint8_t identity[32];
    float bounds[6], extent[3];
} HdSceneResource;

typedef struct {
    uint64_t fingerprint;
    uint32_t flags, first, count, resource;
    int32_t original[9];
    float translate[3], rotate[3], scale[3];
} HdSceneInstance;

typedef struct {
    HdStaticModel *model;
    HdReplacementDraw draw;
    GLuint texture, vertices, indices;
    bool failed, logged, owns_texture;
} HdSceneVisual;

typedef struct {
    uint32_t object, first;
    uint16_t selected;
} HdSceneCacheEntry;

typedef struct HdSceneRegistry {
    unsigned resources, instances, wood_frame;
    bool external;
    uint32_t owner, frame;
    HdSceneResource resource[HD_SCENE_MODELS];
    HdSceneVisual visual[HD_SCENE_MODELS];
    HdSceneInstance instance[HD_SCENE_INSTANCES];
    uint32_t drawn[HD_SCENE_INSTANCES];
    uint8_t identity[HD_SCENE_INSTANCES];
    HdSceneCacheEntry cache[HD_SCENE_CACHE];
} HdSceneRegistry;

_Static_assert(sizeof(HdSceneResource) == 204 && sizeof(HdSceneInstance) == 96, "NHR1 layout");

typedef struct {
    AAsset *asset;
    void *owned;
    const void *data;
    size_t size;
} HdRegistryFile;

static GLuint hd_model_buffer(GLenum target, const void *data, size_t size) {
    GLuint name = 0;
    glGenBuffers(1, &name);
    if (name) {
        glBindBuffer(target, name);
        glBufferData(target, size, data, GL_STATIC_DRAW);
        glBindBuffer(target, 0);
        if (glGetError()) { glDeleteBuffers(1, &name); name = 0; }
    }
    return name;
}

static HdRegistryFile hd_registry_read(Runtime *rt, const char *name, bool external, size_t maximum) {
    HdRegistryFile file = {0};
    char path[1024];
    if (!external) {
        if (rt->hd_managed_packs) return file;
        snprintf(path, sizeof path, "hd/registry/%s", name);
        file.asset = AAssetManager_open(rt->activity->assetManager, path, AASSET_MODE_BUFFER);
        if (file.asset) {
            const off_t size = AAsset_getLength(file.asset);
            if (size > 0 && (uint64_t)size <= maximum) {
                file.size = (size_t)size;
                file.data = AAsset_getBuffer(file.asset);
            }
        }
        return file;
    }
    const char *root = hd_pack_root(rt, false);
    if (!root) return file;
    const int length = snprintf(path, sizeof path, "%s/hd-registry/%s", root, name);
    if (length < 0 || (size_t)length >= sizeof path) return file;
    FILE *input = fopen(path, "rb");
    if (!input) return file;
    if (!fseek(input, 0, SEEK_END)) {
        const long size = ftell(input);
        if (size > 0 && (unsigned long)size <= maximum && !fseek(input, 0, SEEK_SET)) {
            file.owned = malloc((size_t)size);
            if (file.owned && fread(file.owned, 1, (size_t)size, input) == (size_t)size) {
                file.data = file.owned;
                file.size = (size_t)size;
            }
        }
    }
    fclose(input);
    return file;
}

static void hd_registry_release(HdRegistryFile file) {
    if (file.asset) AAsset_close(file.asset);
    free(file.owned);
}

static bool hd_registry_hex(const char name[64]) {
    for (unsigned i = 0; i < 64; ++i)
        if (!((name[i] >= '0' && name[i] <= '9') || (name[i] >= 'a' && name[i] <= 'f'))) return false;
    return true;
}

/* A zero mesh name denotes a texture-only entry in NHR1. */
static bool hd_scene_material_resource(const HdSceneResource *resource) {
    static const char no_mesh[] = "0000000000000000000000000000000000000000000000000000000000000000";
    return !memcmp(resource->mesh, no_mesh, 64);
}

static bool hd_scene_read_index(HdSceneRegistry *r, HdRegistryFile file) {
    if (!file.data || file.size < 12 || memcmp(file.data, "NHR1", 4)) return false;
    uint32_t counts[2];
    const uint8_t *data = file.data;
    memcpy(counts, data + 4, sizeof counts);
    if (counts[0] > HD_SCENE_MODELS || counts[1] > HD_SCENE_INSTANCES) return false;
    const size_t resource_bytes = counts[0] * sizeof r->resource[0];
    const size_t instance_bytes = counts[1] * sizeof r->instance[0];
    if (file.size != 12 + resource_bytes + instance_bytes) return false;
    memcpy(r->resource, data + 12, resource_bytes);
    memcpy(r->instance, data + 12 + resource_bytes, instance_bytes);
    for (unsigned i = 0; i < counts[0]; ++i) {
        const HdSceneResource *m = &r->resource[i];
        if (!hd_registry_hex(m->mesh) || !hd_registry_hex(m->atlas) ||
            !m->width || m->width > 2048 || (m->width & (m->width - 1)) ||
            !m->height || m->height > 2048 || (m->height & (m->height - 1))) return false;
        for (unsigned j = 0; j < 3; ++j)
            if (!isfinite(m->bounds[j]) || !isfinite(m->bounds[j+3]) || m->bounds[j] >= m->bounds[j+3] ||
                !isfinite(m->extent[j]) || m->extent[j] < 0) return false;
    }
    for (unsigned i = 0; i < counts[1]; ++i) {
        const HdSceneInstance *e = &r->instance[i];
        unsigned resource, first, count;
        if (!e->fingerprint || !hd_scene_batch_selection(e->resource, counts[0], e->count, &resource, &first, &count) || e->flags > 65535 ||
            e->first > 65535 || !e->count || e->count > 256 || e->first + e->count > 65536) return false;
        for (unsigned j = 0; j < 3; ++j)
            if (!isfinite(e->translate[j]) || !isfinite(e->rotate[j]) ||
                !isfinite(e->scale[j]) || e->scale[j] <= 0) return false;
        if (hd_scene_material_resource(&r->resource[resource]))
            for (unsigned j = 0; j < 3; ++j)
                if (e->translate[j] || e->rotate[j] || e->scale[j] != 1) return false;
    }
    r->resources = counts[0];
    r->instances = counts[1];
    r->frame = 1;
    return true;
}

static HdSceneRegistry *hd_scene_registry(Runtime *rt) {
    Graphics *g = &rt->graphics;
    if (g->hd_scene_registry_opened) return g->hd_scene_registry;
    g->hd_scene_registry_opened = true;
    const size_t limit = 12 + HD_SCENE_MODELS * sizeof(HdSceneResource) + HD_SCENE_INSTANCES * sizeof(HdSceneInstance);
    HdRegistryFile file = hd_registry_read(rt, "registry.bin", true, limit);
    const bool external = file.data != NULL;
    if (!external) {
        hd_registry_release(file);
        file = hd_registry_read(rt, "registry.bin", false, limit);
    }
    HdSceneRegistry *r = file.data ? calloc(1, sizeof *r) : NULL;
    if (r && hd_scene_read_index(r, file)) {
        r->external = external;
        g->hd_scene_registry = r;
        __android_log_print(ANDROID_LOG_INFO, TAG, "HD registry SCEN resources=%u instances=%u external=%d",
                            r->resources, r->instances, r->external);
    } else {
        free(r);
    }
    hd_registry_release(file);
    return g->hd_scene_registry;
}

static uint64_t hd_scene_hash(uint64_t hash, const void *data, size_t size) {
    const uint8_t *bytes = data;
    for (size_t i = 0; i < size; ++i) hash = (hash ^ bytes[i]) * UINT64_C(1099511628211);
    return hash;
}

static const void *hd_scene_read_guest(Runtime *rt, uint64_t address, size_t size) {
    return address <= UINT32_MAX ? guest_memory(rt, (uint32_t)address, size) : NULL;
}

static uint64_t hd_scene_fingerprint(Runtime *rt, const uint32_t *scene, uint32_t first, unsigned count) {
    const uint8_t *batches = guest_memory(rt, first, count * 14u);
    if (!batches) return 0;
    uint64_t hash = UINT64_C(14695981039346656037);
    for (unsigned b = 0; b < count; ++b) {
        uint16_t batch[7];
        memcpy(batch, batches + b * 14, sizeof batch);
        const unsigned width = batch[4], length = batch[5];
        if ((width != 1 && width != 2) || !length || length % 3) return 0;
        const uint8_t *indices = hd_scene_read_guest(rt, scene[5] + 2ull * batch[6], width * length);
        if (!indices) return 0;
        hash = hd_scene_hash(hash, batch, sizeof batch);
        for (unsigned i = 0; i < length; ++i) {
            const uint8_t *encoded = indices + i * width;
            const unsigned index = encoded[0] | (width == 2 ? encoded[1] << 8 : 0);
            const void *pos = hd_scene_read_guest(rt, scene[6] + 12ull * (batch[1] + index), 12);
            const void *uv = hd_scene_read_guest(rt, scene[7] + 8ull * (batch[2] + index), 8);
            if (!pos || !uv) return 0;
            hash = hd_scene_hash(hash, encoded, width);
            hash = hd_scene_hash(hash, pos, 12);
            hash = hd_scene_hash(hash, uv, 8);
        }
    }
    return hash;
}

static bool hd_scene_load(Runtime *rt, unsigned index, GLint previous) {
    HdSceneRegistry *r = rt->graphics.hd_scene_registry;
    const HdSceneResource *resource = &r->resource[index];
    const bool material = hd_scene_material_resource(resource);
    HdSceneVisual *v = &r->visual[index];
    if (v->failed) return false;
    if (!material && !v->model) {
        char name[72];
        snprintf(name, sizeof name, "%.64s.nrv", resource->mesh);
        HdRegistryFile mesh = hd_registry_read(rt, name, r->external, 8u << 20);
        if (mesh.data)
            v->model = hd_static_model_load(mesh.data, mesh.size, resource->identity, resource->bounds, &v->draw);
        hd_registry_release(mesh);
        if (!v->model) return !(v->failed = true);
        v->vertices = hd_model_buffer(GL_ARRAY_BUFFER, v->draw.vertices, v->draw.vertex_count * v->draw.stride);
        v->indices = hd_model_buffer(GL_ELEMENT_ARRAY_BUFFER, v->draw.indices, v->draw.index_count * sizeof(uint16_t));
    }
    for (unsigned i = 0; i < r->resources; ++i) {
        if (r->visual[i].texture && !memcmp(resource->atlas, r->resource[i].atlas, 64) &&
            material == hd_scene_material_resource(&r->resource[i]) &&
            resource->width == r->resource[i].width && resource->height == r->resource[i].height) {
            v->texture = r->visual[i].texture;
            return true;
        }
    }
    char name[72];
    snprintf(name, sizeof name, "%.64s.rgba", resource->atlas);
    const size_t bytes = (size_t)resource->width * resource->height * 4;
    glGenTextures(1, &v->texture);
    if (!v->texture) return !(v->failed = true);
    glBindTexture(GL_TEXTURE_2D, v->texture);
    const char *root = r->external ? hd_pack_root(rt, false) : NULL;
    char path[1024];
    const int path_size = root ? snprintf(path, sizeof path, "%s/hd-registry/%.64s.ktx", root, resource->atlas) : -1;
    const bool want_mips = material && rt->hd_mipmaps;
    bool uploaded = path_size > 0 && (size_t)path_size < sizeof path &&
        hd_atc_file(&rt->graphics, path, resource->width, resource->height, want_mips);
    bool has_mips = uploaded && want_mips;
    if (!uploaded) {
        HdRegistryFile atlas = hd_registry_read(rt, name, r->external, bytes);
        if (atlas.data && atlas.size == bytes) {
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, resource->width, resource->height, 0,
                         GL_RGBA, GL_UNSIGNED_BYTE, atlas.data);
            uploaded = glGetError() == GL_NO_ERROR;
            if (uploaded && want_mips) {
                PFNGLGENERATEMIPMAPOESPROC generate =
                    (PFNGLGENERATEMIPMAPOESPROC)eglGetProcAddress("glGenerateMipmapOES");
                if (generate) {
                    generate(GL_TEXTURE_2D);
                    has_mips = glGetError() == GL_NO_ERROR;
                }
            }
        }
        hd_registry_release(atlas);
    }
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, has_mips ? GL_LINEAR_MIPMAP_LINEAR : GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, material ? GL_REPEAT : GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, material ? GL_REPEAT : GL_CLAMP_TO_EDGE);
    glBindTexture(GL_TEXTURE_2D, (GLuint)previous);
    const GLenum error = glGetError();
    if (uploaded && !error) {
        if (material)
            __android_log_print(ANDROID_LOG_INFO, TAG, "HD SCEN material %u %ux%u mip=%d",
                                index, resource->width, resource->height, has_mips);
        return v->owns_texture = true;
    }
    if (v->texture) glDeleteTextures(1, &v->texture);
    v->texture = 0;
    v->failed = true;
    return false;
}

static const GLenum hd_scene_server_states[] = {GL_TEXTURE_2D, GL_CULL_FACE, GL_BLEND, GL_ALPHA_TEST, GL_LIGHTING};

static void hd_scene_server_state(Graphics *g, GLenum cap, bool enabled) {
    if (cap == GL_TEXTURE_2D && g->active_texture > GL_TEXTURE0) return;
    for (unsigned i = 0; i < sizeof hd_scene_server_states / sizeof *hd_scene_server_states; ++i) {
        if (cap == hd_scene_server_states[i]) {
            g->hd_scene_server[i] = enabled;
            break;
        }
    }
}

static bool hd_scene_draw(Runtime *rt, const HdSceneInstance *instance) {
    RACE_PROFILE_SCOPE(RACE_PROFILE_SCEN_DRAW);
    Graphics *g = &rt->graphics;
    HdSceneRegistry *r = g->hd_scene_registry;
    const unsigned resource_index = instance->resource & 0xffu;
    HdSceneVisual *v = &r->visual[resource_index];
    if (v->failed || g->client_texture || g->active_texture > GL_TEXTURE0 || g->texcoords_enabled[1]) return false;
    const GuestVertexArray *vertex = &g->vertices, *uv = &g->texcoords[0];
    const void *original_vertex = guest_readable_memory(rt, vertex->address, vertex->bytes);
    const void *original_uv = guest_readable_memory(rt, uv->address, uv->bytes);
    if (!original_vertex || !original_uv || !g->texcoords_enabled[0]) return false;
    GLint binding = 0;
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &binding);
    if (glGetError()) return false;
    if (!v->texture && !hd_scene_load(rt, resource_index, binding)) {
        __android_log_print(ANDROID_LOG_WARN, TAG, "HD registry SCEN resource=%u unavailable", resource_index);
        return false;
    }

    const bool world_space = instance->flags == 0x10000u; // internal, rejected by NHR1 on disk
    GLfloat modelview[16]={0}, eye[16]={0};
    GLint mode = GL_MODELVIEW;
    if (!world_space) glGetFloatv(GL_MODELVIEW_MATRIX, modelview);
    const bool transform = instance->translate[0] || instance->translate[1] || instance->translate[2] ||
        instance->rotate[0] || instance->rotate[1] || instance->rotate[2] ||
        instance->scale[0] != 1 || instance->scale[1] != 1 || instance->scale[2] != 1;
    if (transform) {
        glGetIntegerv(GL_MATRIX_MODE, &mode);
        if (glGetError()) return false;
        glMatrixMode(GL_MODELVIEW);
        glTranslatef(instance->translate[0], instance->translate[1], instance->translate[2]);
        glRotatef(instance->rotate[2], 0, 0, 1);
        glRotatef(instance->rotate[1], 0, 1, 0);
        glRotatef(instance->rotate[0], 1, 0, 0);
        glScalef(instance->scale[0], instance->scale[1], instance->scale[2]);
        glGetFloatv(GL_MODELVIEW_MATRIX, eye);
    } else memcpy(eye, modelview, sizeof eye);
    const float *extent = r->resource[resource_index].extent;
    const float z = extent[0] * fabsf(eye[2]) + extent[1] * fabsf(eye[6]) + extent[2] * fabsf(eye[10]);
    GLenum error = glGetError();
    const bool visible = !error && (world_space || eye[14] - z < 0);
    bool submitted = false;
    if (visible) {
        for (unsigned i = 1; i < 5; ++i) if (g->hd_scene_server[i]) glDisable(hd_scene_server_states[i]);
        if (!g->hd_scene_server[0]) glEnable(GL_TEXTURE_2D);
        if (g->colors_enabled) glDisableClientState(GL_COLOR_ARRAY);
        if (g->normals_enabled) glDisableClientState(GL_NORMAL_ARRAY);
        glBindTexture(GL_TEXTURE_2D, v->texture);
        const GLfixed original_env = g->hd_scene_env ? g->hd_scene_env : GL_MODULATE;
        const GLfixed replace_env = GL_REPLACE;
        if (original_env != replace_env) glTexEnvxv(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, &replace_env);
        const float *positions = v->draw.vertices;
        if (v->vertices) glBindBuffer(GL_ARRAY_BUFFER, v->vertices);
        glVertexPointer(3, GL_FLOAT, (GLsizei)v->draw.stride, v->vertices ? NULL : positions);
        glTexCoordPointer(2, GL_FLOAT, (GLsizei)v->draw.stride,
                         v->vertices ? (const void *)(6 * sizeof(float)) : positions + 6);
        if (v->indices) glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, v->indices);
        error = glGetError();
        if (!error) {
            COMPARE_DRAW(GL_TRIANGLES, 0, (GLsizei)v->draw.index_count, GL_UNSIGNED_SHORT, v->draw.indices, 0);
            glDrawElements(GL_TRIANGLES, (GLsizei)v->draw.index_count, GL_UNSIGNED_SHORT, v->indices ? NULL : v->draw.indices);
            submitted = true;
            error = glGetError();
        }
        if (v->indices) glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
        if (v->vertices) glBindBuffer(GL_ARRAY_BUFFER, 0);
        glVertexPointer(vertex->components, vertex->type, vertex->stride, original_vertex);
        glTexCoordPointer(uv->components, uv->type, uv->stride, original_uv);
        glBindTexture(GL_TEXTURE_2D, (GLuint)binding);
        if (original_env != replace_env) glTexEnvxv(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, &original_env);
        for (unsigned i = 1; i < 5; ++i) if (g->hd_scene_server[i]) glEnable(hd_scene_server_states[i]);
        if (!g->hd_scene_server[0]) glDisable(GL_TEXTURE_2D);
        if (g->colors_enabled) glEnableClientState(GL_COLOR_ARRAY);
        if (g->normals_enabled) glEnableClientState(GL_NORMAL_ARRAY);
    }
    if (transform) {
        glLoadMatrixf(modelview);
        glMatrixMode((GLenum)mode);
    }
    const GLenum restore = glGetError();
    if (error || restore) {
        v->failed = true;
        __android_log_print(ANDROID_LOG_WARN, TAG, "HD registry SCEN resource=%u submitted=%d error=%04x restore=%04x",
                            resource_index, submitted, error, restore);
        return false;
    }
    return submitted;
}

static void hd_scene_reset(HdSceneRegistry *r, uint32_t owner) {
    r->owner = owner;
    memset(r->cache, 0, sizeof r->cache);
    memset(r->identity, 0, sizeof r->identity);
    memset(r->drawn, 0, sizeof r->drawn);
}

void hd_scene_object(uint32_t owner, uint32_t object, uint32_t first, uint32_t count) {
    Runtime *rt = trace_runtime;
    if (!rt || !rt->hd_enabled || !count || !object ||
        (!rt->graphics.probe.rendering && !rt->hd_menu_track)) return;
#ifdef IFUSE_HD_MODEL_DIAGNOSTICS
    if (!(rt->hd_diagnostic_mask & HD_DIAG_WORLD)) return;
#endif
    RACE_PROFILE_SCOPE(RACE_PROFILE_SCEN_LOOKUP);
    HdSceneRegistry *r = hd_scene_registry(rt);
    if (!r || !r->instances) return;
    if (r->owner != owner) hd_scene_reset(r, owner);
    const unsigned slot = ((object >> 2) ^ (object >> 13)) & (HD_SCENE_CACHE - 1);
    HdSceneCacheEntry *cached = NULL;
    for (unsigned probe = 0; probe < 8; ++probe) {
        HdSceneCacheEntry *candidate = &r->cache[(slot + probe) & (HD_SCENE_CACHE - 1)];
        if (!candidate->object || (candidate->object == object && candidate->first == first)) {
            cached = candidate;
            break;
        }
    }
    unsigned selected = 0;
    if (cached && cached->object) selected = cached->selected;
    else {
        if (!cached) cached = &r->cache[slot];
        const uint8_t *original = guest_memory(rt, object, 0x72);
        const uint32_t *scene = guest_memory(rt, owner, 0x28);
        uint16_t key[3];
        if (!scene || !original) return;
        memcpy(key, original + 0x6c, sizeof key);
        if (key[2] == count && scene[9] + 14ull * key[1] == first) {
            for (unsigned i = 0; i < r->instances; ++i) {
                const HdSceneInstance *e = &r->instance[i];
                if (e->flags != key[0] || e->first != key[1] || e->count != count ||
                    memcmp(e->original, original + 0x48, sizeof e->original)) continue;
                if (!r->identity[i]) {
                    const bool verified = hd_scene_fingerprint(rt, scene, first, count) == e->fingerprint;
                    __android_log_print(ANDROID_LOG_INFO, TAG, "HD registry SCEN identity first=%u count=%u result=%d",
                                        e->first, e->count, verified);
                    for (unsigned j = 0; j < r->instances; ++j) {
                        const HdSceneInstance *same = &r->instance[j];
                        if (same->first == e->first && same->count == e->count && same->fingerprint == e->fingerprint)
                            r->identity[j] = verified ? 1 : 2;
                    }
                }
                if (r->identity[i] == 1) { selected = i + 1; break; }
            }
        }
        *cached = (HdSceneCacheEntry){object, first, (uint16_t)selected};
    }
    if (selected) {
        rt->graphics.hd_scene_first = first;
        rt->graphics.hd_scene_instance = selected - 1;
    }
}

void hd_scene_object_end(void) {
    if (!trace_runtime) return;
    Graphics *g = &trace_runtime->graphics;
    g->hd_scene_first = g->hd_scene_batch = 0;
    g->hd_adven_deck_batch = false;
    g->hd_scene_skip = false;
}

static const HdSceneInstance *hd_scene_current_batch(Runtime *rt, unsigned *resource,
                                                    unsigned *ordinal, unsigned *selected_first) {
    Graphics *g = &rt->graphics;
    const uint32_t first = g->hd_scene_first, batch = g->hd_scene_batch;
    if (!rt->hd_enabled || !first || batch < first || (batch - first) % 14 ||
        (rt->guest.r[14] & ~1u) != 0x67974u) return NULL;
    HdSceneRegistry *r = g->hd_scene_registry;
    const unsigned i = g->hd_scene_instance;
    const HdSceneInstance *e = &r->instance[i];
    unsigned selected_count;
    if (!hd_scene_batch_selection(e->resource, r->resources, e->count,
                                  resource, selected_first, &selected_count)) return NULL;
    *ordinal = (batch - first) / 14;
    if (*ordinal < *selected_first || *ordinal >= *selected_first + selected_count) return NULL;
    return e;
}

static GLuint hd_scene_material_begin(Runtime *rt, GLuint *previous) {
    Graphics *g = &rt->graphics;
    if (g->hd_adven_deck_batch && g->active_texture <= GL_TEXTURE0 &&
        (rt->guest.r[14] & ~1u) == 0x67974u && rt->hd_texture0) {
        for (unsigned i = 0; i < 2; ++i) {
            if (rt->hd_adven_deck_source[i] != rt->hd_texture0 || !rt->hd_adven_deck_texture[i]) continue;
            *previous = rt->hd_texture0;
            glBindTexture(GL_TEXTURE_2D, rt->hd_adven_deck_texture[i]);
            return rt->hd_adven_deck_texture[i];
        }
    }
    if (!g->hd_scene_first || g->active_texture > GL_TEXTURE0 || g->client_texture ||
        !g->hd_scene_server[0] || !g->texcoords_enabled[0] || g->texcoords_enabled[1]) return 0;
    unsigned resource, ordinal, first;
    const HdSceneInstance *e = hd_scene_current_batch(rt, &resource, &ordinal, &first);
    HdSceneRegistry *r = g->hd_scene_registry;
    if (!e || !hd_scene_material_resource(&r->resource[resource])) return 0;
    HdSceneVisual *v = &r->visual[resource];
    *previous = rt->hd_texture0;
    if (!*previous || v->failed || (!v->texture && !hd_scene_load(rt, resource, (GLint)*previous))) return 0;
    glBindTexture(GL_TEXTURE_2D, v->texture);
    if (!v->logged) {
        v->logged = true;
        __android_log_print(ANDROID_LOG_INFO, TAG, "HD SCEN material selected group=%u lot=%u",
                            e->first, e->first + ordinal);
    }
    return v->texture;
}

static bool hd_scene_at_draw(Runtime *rt) {
    unsigned resource, ordinal, selected_first;
    const HdSceneInstance *e = hd_scene_current_batch(rt, &resource, &ordinal, &selected_first);
    HdSceneRegistry *r = rt->graphics.hd_scene_registry;
    if (!e || hd_scene_material_resource(&r->resource[resource])) return false;
    Graphics *g = &rt->graphics;
    const unsigned i = g->hd_scene_instance;
    if (ordinal != selected_first) return g->hd_scene_skip;
    if (r->drawn[i] != r->frame && !hd_scene_draw(rt, e)) return false;
    r->drawn[i] = r->frame;
    g->hd_scene_skip = true;
    HdSceneVisual *v = &r->visual[resource];
    if (!v->logged) {
        v->logged = true;
        __android_log_print(ANDROID_LOG_INFO, TAG, "HD registry SCEN submitted resource=%u first=%u count=%u triangles=%u",
                            resource, e->first, e->count, v->draw.index_count / 3);
    }
    return true;
}

void hd_scene_object_release(uint32_t owner) {
    HdSceneRegistry *r = trace_runtime ? trace_runtime->graphics.hd_scene_registry : NULL;
    if (r && r->owner == owner) hd_scene_reset(r, 0);
}

static void hd_scene_begin_frame(Graphics *g) {
    HdSceneRegistry *r = g->hd_scene_registry;
    if (r && !++r->frame) {
        memset(r->drawn, 0, sizeof r->drawn);
        r->frame = 1;
    }
}

static void hd_scene_close(Graphics *g) {
    HdSceneRegistry *r = g->hd_scene_registry;
    if (!r) return;
    for (unsigned i = 0; i < r->resources; ++i) {
        HdSceneVisual *v = &r->visual[i];
        if (g->context != EGL_NO_CONTEXT && eglGetCurrentContext() == g->context) {
            if (v->owns_texture) glDeleteTextures(1, &v->texture);
            if (v->vertices) glDeleteBuffers(1, &v->vertices);
            if (v->indices) glDeleteBuffers(1, &v->indices);
        }
        hd_static_model_close(v->model);
    }
    free(r);
    g->hd_scene_registry = NULL;
}

// A world-space limb spans two scene partitions. The second batch
// also contains ten unrelated triangles. Keep their native submission.
static uint32_t limb_digest(const uint8_t *p,unsigned n) {
    uint32_t h=2166136261u;
    while(n--) h=(h^*p++)*16777619u;
    return h;
}
static bool hd_fairy_limb(Runtime *rt,const uint8_t *indices,unsigned stride) {
    Graphics *g=&rt->graphics;
    const uint32_t *a=rt->guest.r;
    if (!rt->hd_enabled || rt->hd_scene_vfs_offset!=1280924u || !g->hd_scene_batch ||
        a[0]!=GL_TRIANGLES || stride!=1 || (a[1]!=6 && a[1]!=54 && a[1]!=18)) return false;
    const uint16_t *b=guest_readable_memory(rt,g->hd_scene_batch,14);
    if (!b || b[0]!=6 || b[4]!=1 || b[5]!=a[1]) return false;
    if (!((b[1]==189 && b[6]==187) || (b[1]==230 && b[6]==237) ||
          (b[1]==4743 && b[6]==4911) || (b[1]==4768 && b[6]==4937))) return false;
    if ((b[1]==230 ? 54u : b[1]==4768 ? 18u : 6u)!=a[1]) return false;
    static const uint8_t paired[]={0,1,2,0,2,3};
    if (memcmp(indices,paired,sizeof paired)) return false;
    if (b[1]==230 && limb_digest(indices,54)!=0x3f845ad3u) return false;
    if (b[1]==4768 && limb_digest(indices,18)!=0x7a11c557u) return false;
    HdSceneRegistry *r=hd_scene_registry(rt);
    static const unsigned char allowed[][32]={{216,17,147,177,44,75,237,15,110,33,240,167,61,153,47,180,228,206,54,6,58,230,42,241,136,211,82,227,218,115,163,207}};
    if (!r || !r->external || r->resources!=11) return false;
    bool known=false;
    for(unsigned k=0;k<sizeof allowed/sizeof allowed[0];++k)
        if(!memcmp(allowed[k],r->resource[10].identity,32)) known=true;
    if(!known)return false;
    if(r->wood_frame!=r->frame){
        const HdSceneInstance limb={.resource=10,.flags=0x10000u,.scale={1,1,1}};
        if(!hd_scene_draw(rt,&limb))return false;
        r->wood_frame=r->frame;
    }
    if(b[1]==230){
        COMPARE_DRAW(GL_TRIANGLES,0,30,GL_UNSIGNED_BYTE,indices+24,0);
        glDrawElements(GL_TRIANGLES,30,GL_UNSIGNED_BYTE,indices+24);
    }
    return true;
}
