/* PTouchScreen uses 48 36-byte triggers per set. Relocate HUD controls and
 * extend the two race zones only while findTrigger is evaluating the list. */
typedef struct {
    DisplayControlBounds bounds;
    uint32_t id, type, callback, parameters[2];
} AdaptiveTrigger;

_Static_assert(sizeof(AdaptiveTrigger) == 36, "PTouchScreen trigger stride");

static AdaptiveTrigger *adaptive_trigger_list(Runtime *rt, uint32_t screen, unsigned *count);

static int adaptive_menu_trigger_side(const Graphics *g, const AdaptiveTrigger *t) {
    const DisplayControlBounds b = t->bounds;
    if (t->callback || t->type != 1 || (t->id != 0x10u && t->id != 0x40u) ||
        b.right - b.left != 56 || (b.top != 1 && b.bottom != g->width - 1)) return -1;
    if (b.left == 4) return DISPLAY_MENU_LEFT;
    if (b.left == g->height - 60) return DISPLAY_MENU_RIGHT;
    return -1;
}

static int adaptive_menu_bounds_margin(const Graphics *g, unsigned control, DisplayControlBounds bounds) {
    if (g->hud_cutout_count < 0) return control == DISPLAY_MENU_LEFT ? g->hud_margin_left : g->hud_margin_right;
    DisplayControlBounds footprint = {0, bounds.top, bounds.right - bounds.left, bounds.bottom};
    const bool right = control == DISPLAY_MENU_RIGHT;
    return display_hud_edge_margin(g->presentation, g->surface_width, g->surface_height, g->width,
                                   right ? g->surface_insets.right : g->hud_hard_left,
                                   g->hud_cutouts, g->hud_cutout_count, footprint, right);
}

static int adaptive_menu_margin(const Graphics *g, unsigned control) {
    const Runtime *rt = trace_runtime;
    if (!rt) return control == DISPLAY_MENU_LEFT ? g->hud_margin_left : g->hud_margin_right;
    unsigned count;
    AdaptiveTrigger *triggers = adaptive_trigger_list((Runtime *)rt, rt->adaptive_screen, &count);
    const AdaptiveTrigger *found = NULL;
    for (unsigned i = 0; triggers && i < count; ++i) {
        const AdaptiveTrigger *t = &triggers[i];
        if (adaptive_menu_trigger_side(g, t) != (int)control) continue;
        if (found) return control == DISPLAY_MENU_LEFT ? g->hud_margin_left : g->hud_margin_right;
        found = t;
    }
    return found ? adaptive_menu_bounds_margin(g, control, found->bounds) :
                   (control == DISPLAY_MENU_LEFT ? g->hud_margin_left : g->hud_margin_right);
}

static DisplayControlOffset adaptive_offset_for_lap(const Graphics *g, unsigned control, int lap_left) {
    const int left = control == DISPLAY_PAUSE ? g->hud_margin_pause :
                     control == DISPLAY_MENU_LEFT ? adaptive_menu_margin(g, control) : g->hud_margin_left;
    int right = control == DISPLAY_MENU_RIGHT ? adaptive_menu_margin(g, control) : g->hud_margin_right;
    if (g->hud_cutout_count >= 0 && g->drawable_height > g->height &&
        (control == DISPLAY_ITEM || control == DISPLAY_BOTTOM_ITEM)) {
        const int y = g->width - 64 - (g->width + 63) / 64;
        right = display_hud_edge_margin(g->presentation, g->surface_width, g->surface_height, g->width,
                                       g->surface_insets.right, g->hud_cutouts, g->hud_cutout_count,
                                       (DisplayControlBounds){0, y - 8, 72, y + 72}, true);
    }
    if (lap_left && g->drawable_height > g->height &&
        (control == DISPLAY_ITEM || control == DISPLAY_BOTTOM_ITEM)) {
        // Reserve the complete trigger, including its invisible edge, beside the Story lap group.
        const int pad = (g->width + 63) / 64;
        const int margin = (g->drawable_height - g->height) / 2;
        const int hit_right = display_control_bounds(g->height, g->width, control).right;
        const int reserve = margin + hit_right - lap_left + pad;
        if (right < reserve) right = reserve;
    }
    return display_control_offset(g->height, g->width, g->drawable_height, left, right, control);
}

static DisplayControlOffset adaptive_offset(const Graphics *g, unsigned control) {
    return adaptive_offset_for_lap(g, control, g->story_lap_left);
}

#if GUEST_WIDE_HUD_RIGHT
int32_t adaptive_rank_draw_x(int32_t x) {
    if (!trace_runtime) return x;
    const Graphics *g = &trace_runtime->graphics;
    if (g->drawable_height <= g->height) return x;
    return x + g->hud_shift - (g->drawable_height - g->height) / 2 + g->hud_margin_rank;
}
#endif

static DisplayControlBounds adaptive_moved_bounds(const Graphics *g, DisplayControlBounds bounds, unsigned control) {
    bounds = display_move_control(bounds, adaptive_offset_for_lap(g, control, g->presented_story_lap_left));
    if (bounds.bottom > g->width) bounds.bottom = g->width;
    return bounds;
}

int32_t adaptive_control_offset(uint32_t control, uint32_t vertical) {
    Runtime *rt = trace_runtime;
    if (!rt || control >= DISPLAY_CONTROL_COUNT) return 0;
    const DisplayControlOffset offset = adaptive_offset(&rt->graphics, control);
    return vertical ? offset.y : offset.x;
}

int32_t adaptive_item_draw_y(int32_t original_y, int32_t relative_y) {
    const Runtime *rt = trace_runtime;
    if (!rt) return original_y;
    const Graphics *g = &rt->graphics;
    const int32_t icon_y = original_y - relative_y;
    if (icon_y == 2 || icon_y == g->width - 73) {
        const unsigned control = icon_y == 2 ? DISPLAY_ITEM : DISPLAY_BOTTOM_ITEM;
        return original_y + adaptive_offset(g, control).y;
    }
    return original_y;
}

int32_t adaptive_menu_button_x(int32_t original_x) {
    const Runtime *rt = trace_runtime;
    if (!rt) return original_x;
    const Graphics *g = &rt->graphics;
    const unsigned control = original_x < g->height / 2 ? DISPLAY_MENU_LEFT : DISPLAY_MENU_RIGHT;
    return original_x + adaptive_offset(g, control).x;
}

/* The y coordinate distinguishes the two softkeys when both occupy one edge. */
int32_t adaptive_menu_button_xy(int32_t original_x, int32_t original_y) {
    Runtime *rt = trace_runtime;
    if (!rt) return original_x;
    const Graphics *g = &rt->graphics;
    const unsigned control = original_x < g->height / 2 ? DISPLAY_MENU_LEFT : DISPLAY_MENU_RIGHT;
    unsigned count;
    const AdaptiveTrigger *list = adaptive_trigger_list(rt, rt->adaptive_screen, &count), *match = NULL;
    for (unsigned i = 0; list && i < count; ++i) {
        const AdaptiveTrigger *t = &list[i];
        const DisplayControlBounds b = t->bounds;
        if (adaptive_menu_trigger_side(g, t) != (int)control || original_y < b.top || original_y >= b.bottom) continue;
        if (match) return adaptive_menu_button_x(original_x);
        match = t;
    }
    if (!match) return adaptive_menu_button_x(original_x);
    const int margin = adaptive_menu_bounds_margin(g, control, match->bounds);
    const DisplayControlOffset offset = display_control_offset(g->height, g->width, g->drawable_height,
                                                                margin, margin, control);
    return original_x + offset.x;
}

void adaptive_control_screen(uint32_t screen) {
    if (trace_runtime) trace_runtime->adaptive_screen = screen;
}

static AdaptiveTrigger *adaptive_trigger_list(Runtime *rt, uint32_t screen, unsigned *count) {
    if (!screen || screen > UINT32_MAX - 0x6e0u) return NULL;
    const uint32_t *fields = guest_memory(rt, screen + 0x6e0u, 4u * sizeof(uint32_t));
    if (!fields || !fields[0] || fields[0] > 64 || fields[1] >= fields[0]) return NULL;
    const uint64_t count_address = (uint64_t)fields[3] + 4u * fields[1];
    const uint64_t trigger_address = (uint64_t)fields[2] + 48u * sizeof(AdaptiveTrigger) * fields[1];
    if (!fields[2] || !fields[3] || count_address > UINT32_MAX || trigger_address > UINT32_MAX)
        return NULL;
    const uint32_t *entries = guest_memory(rt, (uint32_t)count_address, sizeof(uint32_t));
    if (!entries || !*entries || *entries > 48) return NULL;
    *count = *entries;
    return guest_memory(rt, (uint32_t)trigger_address, *count * sizeof(AdaptiveTrigger));
}

static int adaptive_trigger_control(const Graphics *g, const AdaptiveTrigger *trigger) {
    const bool pause = trigger->id == 0x40u && trigger->type == 1;
    const bool item = trigger->id == 0x20u && trigger->type == 0;
    if (trigger->callback) return -1;
    const int menu = adaptive_menu_trigger_side(g, trigger);
    if (menu >= 0) return menu;
    if (!pause && !item) return -1;
    const unsigned first = pause ? DISPLAY_PAUSE : DISPLAY_ITEM;
    const unsigned last = pause ? DISPLAY_PAUSE : DISPLAY_BOTTOM_ITEM;
    for (unsigned control = first; control <= last; ++control) {
        const DisplayControlBounds expected = display_control_bounds(g->height, g->width, control);
        if (!memcmp(&trigger->bounds, &expected, sizeof expected)) return (int)control;
    }
    return -1;
}

enum { RACE_BRAKE = 0x08, RACE_JUMP = 0x10 };

static unsigned adaptive_race_trigger(const Graphics *g, const AdaptiveTrigger *trigger) {
    const DisplayControlBounds b = trigger->bounds;
    if (trigger->type || trigger->callback || b.left || b.right != g->height || b.bottom != g->width) return 0;
    if (trigger->id == RACE_BRAKE && b.top == g->width - g->width / 4) return RACE_BRAKE;
    if (trigger->id == RACE_JUMP && b.top == 0) return RACE_JUMP;
    return 0;
}

static bool adaptive_race_controls(const Graphics *g, const AdaptiveTrigger *triggers, unsigned count) {
    unsigned mask = 0;
    for (unsigned i = 0; i < count; ++i) mask |= adaptive_race_trigger(g, &triggers[i]);
    // Non-race screens also use 0x10 as a generic tap, without a brake zone.
    return mask == (RACE_BRAKE | RACE_JUMP);
}

#if GUEST_WIDE_HUD_RIGHT && defined(IFUSE_SCENE_CADENCE)
static bool adaptive_results_confirmation(const Runtime *rt, const AdaptiveTrigger *trigger) {
    const Graphics *g = &rt->graphics;
    const DisplayControlBounds full_view = {0, 0, g->height, g->width};
    // GECup installs 0x40 for Pause, then a full-view 0x10 for confirmation.
    return rt->frame_scene == FRAME_SCENE_RESULTS && trigger->id == 0x10u &&
        !trigger->type && !trigger->callback && !memcmp(&trigger->bounds, &full_view, sizeof full_view);
}
#endif

static bool adaptive_wide_bounds(const Runtime *rt, const AdaptiveTrigger *trigger, bool race,
                                 DisplayControlBounds *bounds) {
    const Graphics *g = &rt->graphics;
#if GUEST_WIDE_HUD_RIGHT && defined(IFUSE_SCENE_CADENCE)
    if (adaptive_results_confirmation(rt, trigger)) {
        // Keep the historical tap-anywhere gesture inside 3:2. The Android
        // prefilter admits touches in the extra band only on the button.
        *bounds = trigger->bounds;
        const DisplayControlBounds button = adaptive_results_bounds(g);
        if (bounds->right < button.right) bounds->right = button.right;
        return true;
    }
#endif
    const int control = adaptive_trigger_control(g, trigger);
    if (control >= 0) {
#if defined(IFUSE_ADAPTIVE_CORNER_XY)
        if (control == DISPLAY_MENU_LEFT || control == DISPLAY_MENU_RIGHT) {
            const int margin = adaptive_menu_bounds_margin(g, (unsigned)control, trigger->bounds);
            const DisplayControlOffset offset = display_control_offset(g->height, g->width, g->drawable_height,
                                                                        margin, margin, (unsigned)control);
            *bounds = display_move_control(trigger->bounds, offset);
        } else *bounds = adaptive_moved_bounds(g, trigger->bounds, (unsigned)control);
#else
        *bounds = adaptive_moved_bounds(g, trigger->bounds, (unsigned)control);
#endif
        return true;
    }
    if (!race || !adaptive_race_trigger(g, trigger)) return false;
    const int margin = (g->drawable_height - g->height) / 2;
    *bounds = trigger->bounds;
    bounds->left -= margin;
    bounds->right += margin;
    return true;
}

void adaptive_control_restore(void) {
    Runtime *rt = trace_runtime;
    if (!rt) return;
    while (rt->adaptive_trigger_count) {
        const unsigned i = --rt->adaptive_trigger_count;
        *rt->adaptive_triggers[i].target = rt->adaptive_triggers[i].before;
    }
}

void adaptive_control_triggers(uint32_t screen) {
    Runtime *rt = trace_runtime;
    if (!rt) return;
    adaptive_control_restore();
    const Graphics *g = &rt->graphics;
    if (g->drawable_height <= g->height) return;
    unsigned count;
    AdaptiveTrigger *triggers = adaptive_trigger_list(rt, screen, &count);
    if (!triggers) return;
    const bool race = adaptive_race_controls(g, triggers, count);
    for (unsigned i = 0; i < count && rt->adaptive_trigger_count < DISPLAY_MOVED_TRIGGER_LIMIT; ++i) {
        DisplayControlBounds bounds;
        if (!adaptive_wide_bounds(rt, &triggers[i], race, &bounds)) continue;
        const unsigned slot = rt->adaptive_trigger_count++;
        rt->adaptive_triggers[slot].target = &triggers[i].bounds;
        rt->adaptive_triggers[slot].before = triggers[i].bounds;
        triggers[i].bounds = bounds;
    }
}

static bool adaptive_touch_in_wide_control(Runtime *rt, const float point[2]) {
    const Graphics *g = &rt->graphics;
    if (g->drawable_height <= g->height) return false;
    unsigned count;
    const AdaptiveTrigger *triggers = adaptive_trigger_list(rt, rt->adaptive_screen, &count);
    if (!triggers) return false;
    const int x = (int)point[1], y = (int)(g->width - point[0]);
    const bool race = adaptive_race_controls(g, triggers, count);
    for (unsigned i = 0; i < count; ++i) {
        DisplayControlBounds bounds;
#if GUEST_WIDE_HUD_RIGHT && defined(IFUSE_SCENE_CADENCE)
        const bool confirm = adaptive_results_confirmation(rt, &triggers[i]);
        if (confirm) bounds = adaptive_results_bounds(g);
        else
#endif
        if (!adaptive_wide_bounds(rt, &triggers[i], race, &bounds)) continue;
        if (x >= bounds.left && x <= bounds.right && y >= bounds.top && y <= bounds.bottom) {
#if GUEST_WIDE_HUD_RIGHT && defined(IFUSE_SCENE_CADENCE)
            if (confirm) __android_log_print(ANDROID_LOG_INFO, TAG,
                "results OK touch at=%d,%d bounds=%d,%d,%d,%d trigger=0x10",
                x, y, bounds.left, bounds.top, bounds.right, bounds.bottom);
#endif
            return true;
        }
    }
    return false;
}
