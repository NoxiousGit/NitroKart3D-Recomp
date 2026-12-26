#pragma once

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct HdModels HdModels;
typedef struct HdStaticModel HdStaticModel;
enum { HD_MODEL_MISSING, HD_MODEL_REPLACED, HD_MODEL_SUPPRESSED };
enum { HD_MODEL_LOD_ECONOMY = 0x100 };
typedef struct {
    int32_t position[3]; // Cart-local Q16.16.
    int32_t smoke_pitch, cone_pitch, cone_yaw; // Degrees, Q16.16.
    int32_t boost_position[3];
    int32_t boost_width, boost_length; // Q16.16 multipliers.
} HdExhaustOutlet;
typedef struct {
    uint32_t bones, vertices, indices, index_width, material;
    const void *bind_positions, *uv, *index_data;
} HdSourceDraw;

typedef struct HdReplacementDraw {
    const void *vertices, *indices;
    uint32_t index_count, stride, vertex_count;
    const void *rgba;
    uint32_t texture_width, texture_height;
    const HdExhaustOutlet *exhaust;
    unsigned alpha_cutout;
    const struct HdReplacementDraw *distant_wheels;
    unsigned lod;
    const void *index_key, *vertex_key;
    uint64_t vertex_revision;
    const void *atc_blocks;
    unsigned atc_format;
} HdReplacementDraw;

HdModels *hd_models_open(const char *directory);
void hd_models_close(HdModels *models);
void hd_models_begin_frame(HdModels *models);
#ifdef IFUSE_HD_MODEL_DIAGNOSTICS
void hd_models_set_pose_cache(HdModels *models, int enabled);
#endif
void hd_models_forget(HdModels *models, uint32_t guest_address, const void *address, size_t length);
unsigned hd_models_last_failure(const HdModels *models);
int hd_models_last_podium_pose_repaired(const HdModels *models);
void hd_models_pose(HdModels *models, uint32_t mesh, const int32_t *matrices, uint32_t count);
int hd_models_draw(HdModels *models, uint32_t mesh, const HdSourceDraw *source,
                   const int32_t *posed, HdReplacementDraw *output);
int hd_models_draw_for_vehicle(HdModels *models, uint32_t mesh, const HdSourceDraw *source,
                               const int32_t *posed, const uint8_t *chassis, unsigned wheel,
                               HdReplacementDraw *output);
int hd_models_draw_at_lod(HdModels *models, uint32_t mesh, const HdSourceDraw *source,
                          const int32_t *posed, const uint8_t *chassis, unsigned wheel,
                          unsigned lod, int use_normals, HdReplacementDraw *output);
int hd_models_draw_podium_pilot(HdModels *models, uint32_t mesh, const HdSourceDraw *source,
                               const int32_t *posed, int use_normals, unsigned place, HdReplacementDraw *output);
int hd_models_rigid(const HdModels *, const char *, HdReplacementDraw *);
int hd_models_preload_at(const HdModels *models, unsigned index, HdReplacementDraw *output);
int hd_models_preload_pilot_at(const HdModels *models, unsigned index, HdReplacementDraw *output);
int hd_models_preload_default_pilot(const HdModels *models, HdReplacementDraw *output);
enum { HD_AXLE_ORIGINAL, HD_AXLE_POLAR_RC10, HD_AXLE_POLAR_CENTERED, HD_AXLE_CORTEX_CENTERED };
unsigned hd_models_last_axle_layout(const HdModels *models);
int hd_models_polar_crash_shadow(const HdModels *models);
const uint8_t *hd_models_last_rigid(const HdModels *models);
const uint8_t *hd_models_last_chassis(const HdModels *models);
uint32_t hd_models_capture(const char *directory, const HdSourceDraw *source);
HdStaticModel *hd_static_model_load(const void *data, size_t size, const uint8_t identity[32],
                                    const float bounds[6], HdReplacementDraw *draw);
void hd_static_model_close(HdStaticModel *model);

#ifdef __cplusplus
}
#endif
