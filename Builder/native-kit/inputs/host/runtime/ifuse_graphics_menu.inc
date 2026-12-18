/* Extensions of Menu::Options' normal UIDataList. All guest-visible pointers
 * are ARM32 guest addresses. The original game font reads UTF-16 strings. */
#include <stddef.h>

enum { GRAPHICS_RATE, GRAPHICS_ASPECT, GRAPHICS_ROWS, GRAPHICS_LABEL_CAPACITY = 24 };

typedef struct {
    uint16_t id, text_id;
    uint32_t data[2];
} GraphicsMenuDescriptor;

typedef struct {
    uint32_t enabled, descriptor, text;
} GraphicsMenuRow;

typedef struct {
    GraphicsMenuDescriptor descriptors[GRAPHICS_ROWS];
    uint16_t labels[GRAPHICS_ROWS][GRAPHICS_LABEL_CAPACITY];
    uint32_t language;
} GraphicsMenuStorage;

_Static_assert(sizeof(GraphicsMenuDescriptor) == 12 && sizeof(GraphicsMenuRow) == 12,
               "MenuBase uses 12-byte ARM32 descriptors and rows");

static void graphics_menu_labels(Runtime *rt, GraphicsMenuStorage *storage) {
    // The game's menu font includes the full uppercase alphabet. Its lowercase
    // atlas omits a, g, i and l, all required by the original-format label.
    static const uint16_t labels[][GRAPHICS_ROWS][2][GRAPHICS_LABEL_CAPACITY] = {
        {{u"FRAME RATE  60 FPS", u"FRAME RATE  120 FPS"}, {u"DISPLAY 3:2 (ORIGINAL)", u"DISPLAY  WIDE"}},
        {{u"CADENCE  60 FPS", u"CADENCE  120 FPS"}, {u"FORMAT 3:2 (ORIGINAL)", u"FORMAT  ÉLARGI"}},
        {{u"FREQUENZA  60 FPS", u"FREQUENZA  120 FPS"}, {u"FORMATO 3:2 (ORIGINALE)", u"FORMATO  AMPIO"}},
        {{u"BILDRATE  60 FPS", u"BILDRATE  120 FPS"}, {u"FORMAT 3:2 (ORIGINAL)", u"FORMAT  BREIT"}},
        {{u"IMÁGENES  60 FPS", u"IMÁGENES  120 FPS"}, {u"FORMATO 3:2 (ORIGINAL)", u"FORMATO  AMPLIO"}}
    };
    uint32_t lang = storage->language < sizeof labels / sizeof *labels ? storage->language : 0;
    memcpy(storage->labels[GRAPHICS_RATE], labels[lang][GRAPHICS_RATE][rt->high_frame_rate],
           sizeof storage->labels[GRAPHICS_RATE]);
    memcpy(storage->labels[GRAPHICS_ASPECT], labels[lang][GRAPHICS_ASPECT][rt->graphics.expand_view],
           sizeof storage->labels[GRAPHICS_ASPECT]);
}

static void graphics_menu_prepare(Runtime *rt, uint32_t menu) {
    const uint32_t *state = guest_memory(rt, menu + 0x334, 4);
    uint32_t *count = guest_memory(rt, menu + 0x304, 4);
    GraphicsMenuRow *rows = guest_memory(rt, menu + 0x184, 32 * sizeof *rows);
    const uint32_t *language = guest_memory(rt, menu + 0x644, 4);
    if (!state || *state || !count || !*count || *count > 32 || !rows || !language) return;
    if (!rt->graphics_menu_storage) {
        // Use the runtime allocator once for this game instance. Reloading Options
        // can rebuild its row table and must keep every published label valid.
        uint32_t old_r0 = rt->guest.r[0], old_pc = rt->guest.r[15], old_cpsr = rt->guest.cpsr;
        rt->guest.r[0] = sizeof(GraphicsMenuStorage);
        if (dispatch_cpp_allocator(rt, true)) rt->graphics_menu_storage = rt->guest.r[0];
        rt->guest.r[0] = old_r0;
        rt->guest.r[15] = old_pc;
        rt->guest.cpsr = old_cpsr;
    }
    uint32_t base = rt->graphics_menu_storage;
    GraphicsMenuStorage *storage = guest_memory(rt, base, sizeof *storage);
    if (!storage) return;
    storage->language = *language;
    graphics_menu_labels(rt, storage);
    for (uint32_t i = 0; i < *count; ++i)
        if (rows[i].descriptor == base) return;
    if (*count > 32 - GRAPHICS_ROWS) return;
    const GraphicsMenuDescriptor *original = guest_readable_memory(rt, rows[0].descriptor,
                                                                   sizeof *original);
    if (!original) return;
    // Keep the original entries' relative ordering, including its trailing
    // reset actions. Both graphics settings fit on the first four-row page.
    uint32_t at = *count < 2 ? *count : 2;
    memmove(rows + at + GRAPHICS_ROWS, rows + at, (*count - at) * sizeof *rows);
    for (unsigned i = 0; i < GRAPHICS_ROWS; ++i) {
        uint32_t descriptor = base + i * sizeof *original;
        uint32_t text = base + offsetof(GraphicsMenuStorage, labels) + i * sizeof storage->labels[0];
        memcpy(storage->descriptors + i, original, sizeof *original);
        storage->descriptors[i].id = (uint16_t)(0x7f10 + i);
        rows[at + i] = (GraphicsMenuRow){1, descriptor, text};
    }
    *count += GRAPHICS_ROWS;
    __android_log_print(ANDROID_LOG_INFO, TAG, "Options graphics rows index=%u count=%u language=%u",
                        at, *count, *language);
}

static bool graphics_menu_select(Runtime *rt, uint32_t menu, uint32_t address) {
    const uint32_t *count = guest_memory(rt, menu + 0x304, 4);
    const GraphicsMenuRow *row = guest_memory(rt, address, sizeof *row);
    uint32_t offset = address - (menu + 0x184);
    uint32_t base = rt->graphics_menu_storage;
    if (!base || !row || !count || *count > 32 || offset % sizeof *row || offset / sizeof *row >= *count)
        return false;
    unsigned option;
    if (row->descriptor == base) option = GRAPHICS_RATE;
    else if (row->descriptor == base + sizeof(GraphicsMenuDescriptor)) option = GRAPHICS_ASPECT;
    else return false;
    // Events can arrive before the next timer callback. Two presses cancel
    // and pressing both rows requests both changes together.
    rt->graphics_menu_pending ^= 1u << option;
    return true;
}

static void graphics_menu_apply_pending(Runtime *rt) {
    unsigned pending = rt->graphics_menu_pending;
    if (!pending) return;
#if GUEST_HAS_TOUCH
    // A pressed row keeps its original touch mapping until release or cancel.
    for (unsigned i = 0; i < MAX_TOUCHES; ++i)
        if (rt->touch_points[i].active) return;
#endif
    rt->graphics_menu_pending = 0;
    bool wide = rt->graphics.expand_view ^ ((pending & (1u << GRAPHICS_ASPECT)) != 0);
    bool high_rate = rt->high_frame_rate ^ ((pending & (1u << GRAPHICS_RATE)) != 0);
    if (!apply_graphics_settings(rt, wide, high_rate)) {
        __android_log_print(ANDROID_LOG_WARN, TAG, "Options graphics selection failed");
        return;
    }
    GraphicsMenuStorage *storage = guest_memory(rt, rt->graphics_menu_storage, sizeof *storage);
    if (storage) graphics_menu_labels(rt, storage);
}
