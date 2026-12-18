#ifndef IFUSE_HEAP_H
#define IFUSE_HEAP_H

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

enum { GUEST_HEAP_ALLOCATION_SLOTS = 4096, GUEST_HEAP_UPPER_START = 0x20000 };

typedef struct {
    uint32_t offset, length;
} GuestFreeSpan;

typedef struct {
    size_t count;
    GuestFreeSpan spans[GUEST_HEAP_ALLOCATION_SLOTS + 1];
} GuestFreeList;

static bool guest_heap_release(GuestFreeList *list, uint32_t *top, uint32_t offset, uint32_t length) {
    uint32_t end = offset + length;
    if (!length || end < offset || end > *top) return false;
    if (offset < GUEST_HEAP_UPPER_START) {
        if (end == *top) *top = offset;
        return true;
    }

    size_t i = 0;
    while (i < list->count && list->spans[i].offset < offset) ++i;
    size_t first = i, last = i;
    if (i && list->spans[i - 1].offset + list->spans[i - 1].length == offset) {
        first = i - 1;
        offset = list->spans[first].offset;
    }
    if (i < list->count && list->spans[i].offset == end) {
        end += list->spans[i].length;
        last = i + 1;
    }
    size_t keep = end < *top;
    if (list->count - (last - first) + keep > GUEST_HEAP_ALLOCATION_SLOTS + 1) return false;
    memmove(list->spans + first + keep, list->spans + last,
            (list->count - last) * sizeof *list->spans);
    list->count = list->count - (last - first) + keep;
    if (keep) list->spans[first] = (GuestFreeSpan){offset, end - offset};
    else *top = offset;
    return true;
}

static bool guest_heap_reuse(GuestFreeList *list, uint32_t length, uint32_t *offset) {
    size_t best = list->count;
    uint32_t best_length = UINT32_MAX;
    for (size_t i = 0; i < list->count; ++i) {
        uint32_t available = list->spans[i].length;
        if (available < length || available >= best_length) continue;
        best = i;
        best_length = available;
        if (available == length) break;
    }
    if (best == list->count) return false;
    GuestFreeSpan *span = &list->spans[best];
    *offset = span->offset;
    if (best_length == length) {
        --list->count;
        memmove(span, span + 1, (list->count - best) * sizeof *span);
    } else {
        span->offset += length;
        span->length -= length;
    }
    return true;
}

#endif
