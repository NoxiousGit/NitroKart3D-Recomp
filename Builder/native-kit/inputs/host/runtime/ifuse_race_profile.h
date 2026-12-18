#pragma once

#include <stdint.h>

typedef enum {
    RACE_PROFILE_CALLBACK,
    RACE_PROFILE_UPDATE,
    RACE_PROFILE_RENDER,
    RACE_PROFILE_MESH,
    RACE_PROFILE_REGISTRY,
    RACE_PROFILE_SKIN,
    RACE_PROFILE_SCEN_LOOKUP,
    RACE_PROFILE_SCEN_DRAW,
    RACE_PROFILE_PARTICLES,
    RACE_PROFILE_HUD_SUBMIT,
    RACE_PROFILE_DRAW,
    RACE_PROFILE_BUFFER_UPLOAD,
    RACE_PROFILE_PRESENT,
    RACE_PROFILE_SWAP,
    RACE_PROFILE_PHASES
} RaceProfilePhase;

#ifdef IFUSE_RACE_PROFILE
#ifdef __cplusplus
extern "C" {
#endif
#ifdef IFUSE_HD_MODEL_DIAGNOSTICS
typedef enum {
    MODEL_POSE_CONVERSIONS, MODEL_POSE_BYTES, MODEL_SKIN_RUNS, MODEL_SKIN_VERTICES,
    MODEL_SKIN_HITS, MODEL_POSE_GROWTHS, MODEL_HD_DRAWS, MODEL_GL_BINDS, MODEL_GL_STATE_CHANGES,
    MODEL_PROFILE_COUNTERS
} ModelProfileCounter;
void race_profile_model_count(ModelProfileCounter counter, uint32_t amount);
#define PROFILE_MODEL_COUNT(counter, amount) race_profile_model_count(counter, amount)
#endif
uint64_t race_profile_cpu_start(void);
void race_profile_cpu_end(RaceProfilePhase phase, uint64_t begin);
#ifdef __cplusplus
}

struct RaceProfileScope {
    RaceProfilePhase phase;
    uint64_t start = race_profile_cpu_start();
    ~RaceProfileScope() { race_profile_cpu_end(phase, start); }
};
#define RACE_PROFILE_SCOPE(phase) RaceProfileScope scope{phase}
#else
typedef struct { RaceProfilePhase phase; uint64_t start; } RaceProfileScope;
static inline void race_profile_end_scope(RaceProfileScope *scope) {
    race_profile_cpu_end(scope->phase, scope->start);
}
#define RACE_PROFILE_SCOPE(phase) \
    RaceProfileScope scope __attribute__((cleanup(race_profile_end_scope))) = {(phase), race_profile_cpu_start()}
#endif
#else
#define RACE_PROFILE_SCOPE(phase) ((void)0)
#endif

#ifndef PROFILE_MODEL_COUNT
#define PROFILE_MODEL_COUNT(counter, amount) ((void)0)
#endif
