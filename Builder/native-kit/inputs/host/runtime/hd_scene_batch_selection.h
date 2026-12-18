#ifndef HD_SCENE_BATCH_SELECTION_H
#define HD_SCENE_BATCH_SELECTION_H
#include <stdbool.h>
#include <stdint.h>

/* NHR1 resource word: low byte is resource; bit 8 enables a subrange;
 * bits 9..16 are the first relative batch and 17..24 the count minus one. */
static inline bool hd_scene_batch_selection(uint32_t word, unsigned resources, unsigned group_count,
                                            unsigned *resource, unsigned *first, unsigned *count) {
    if (word & 0xfe000000u) return false;
    *resource = word & 0xffu;
    if (*resource >= resources || !group_count || group_count > 256) return false;
    if (!(word & 0x100u)) {
        if (word & ~0xffu) return false;
        *first = 0; *count = group_count;
    } else {
        *first = (word >> 9) & 0xffu;
        *count = ((word >> 17) & 0xffu) + 1u;
        if (*first >= group_count || *count > group_count - *first) return false;
    }
    return true;
}
#endif
