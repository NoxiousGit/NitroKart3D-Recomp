/*
 * Android input bridge for the original EAGLView touch callbacks.
 * The guest receives UIKit coordinates and enumerates UITouch objects itself.
 */

static bool dispatch_touch_message(Runtime *rt, uint32_t receiver, uint32_t selector, bool structure_return) {
    uint32_t *r = rt->guest.r;
    if (structure_return && selector == GUEST_SEL_TOUCH_LOCATION && r[3] == rt->graphics.view) {
        float *point = guest_memory(rt, r[0], 2 * sizeof *point);
        if (!point) return false;
        for (unsigned i = 0; i < MAX_TOUCHES; ++i) {
            const TouchPoint *touch = &rt->touch_points[i];
            if (!touch->active || touch->address != receiver) continue;
            memcpy(point, touch->point, sizeof touch->point);
            enter(&rt->guest, r[14]);
            return true;
        }
        return false;
    }
    if (structure_return) return false;
    if (receiver == rt->graphics.view && selector == GUEST_SEL_TOUCH_END && r[2] == rt->touch_set) {
        enter(&rt->guest, GUEST_TOUCH_END_ENTRY);
        return true;
    }
    if (!rt->touch_set || receiver != rt->touch_set || selector != GUEST_SEL_TOUCH_ENUMERATE) return false;
    uint32_t *state = guest_memory(rt, r[2], 8 * sizeof *state);
    const uint32_t *capacity = guest_memory(rt, r[13], sizeof *capacity);
    if (!state || !capacity || *capacity > MAX_TOUCHES) return false;
    unsigned first = state[0];
    unsigned count = first < rt->touch_count ? rt->touch_count - first : 0;
    if (count > *capacity) count = *capacity;
    if (count) {
        void *destination = guest_memory(rt, r[3], count * sizeof(uint32_t));
        if (!destination) return false;
        memcpy(destination, rt->touch_items + first, count * sizeof(uint32_t));
        state[0] = first + count;
        state[1] = r[3];
        state[2] = rt->touch_set + sizeof(uint32_t);
    }
    r[0] = count;
    enter(&rt->guest, r[14]);
    return true;
}

static bool dispatch_touch_import(Runtime *rt, uint32_t pc) {
    uint32_t *r = rt->guest.r;
    float value;
    if (pc == GUEST_TOUCH_INT_TO_FLOAT) {
        value = (float)(int32_t)r[0];
        memcpy(r, &value, sizeof value);
    } else if (pc == GUEST_TOUCH_FLOAT_SUB) {
        float args[2];
        memcpy(args, r, sizeof args);
        value = args[0] - args[1];
        memcpy(r, &value, sizeof value);
    } else if (pc == GUEST_TOUCH_FLOAT_TO_INT) {
        memcpy(&value, r, sizeof value);
        if (!isfinite(value) || value >= 2147483648.0f || value < -2147483648.0f) return false;
        r[0] = (uint32_t)(int32_t)value;
    } else {
        return false;
    }
    enter(&rt->guest, r[14]);
    return true;
}

static TouchPoint *touch_point(Runtime *rt, int32_t pointer, bool begin) {
    TouchPoint *available = NULL;
    for (unsigned i = 0; i < MAX_TOUCHES; ++i) {
        TouchPoint *point = &rt->touch_points[i];
        if (point->active && point->pointer == pointer) return point;
        if (!point->active && !available) available = point;
    }
    if (!begin || !available) return NULL;
    if (!available->address) available->address = allocate(rt, find_class(GUEST_TOUCH_CLASS));
    if (!available->address) return NULL;
    available->pointer = pointer;
    available->active = true;
    return available;
}

static bool handle_motion(Runtime *rt, const AInputEvent *event) {
    if (AInputEvent_getType(event) != AINPUT_EVENT_TYPE_MOTION ||
        (AInputEvent_getSource(event) & AINPUT_SOURCE_TOUCHSCREEN) != AINPUT_SOURCE_TOUCHSCREEN ||
        !rt->session.foreground || !rt->window_is_key) return false;
    int action = AMotionEvent_getAction(event);
    unsigned masked = action & AMOTION_EVENT_ACTION_MASK;
#if GUEST_HAS_MOVIE
    if (masked == AMOTION_EVENT_ACTION_DOWN) rt->movie.consume_touch = rt->movie.active;
    if (rt->movie.active || rt->movie.consume_touch) {
        if (masked == AMOTION_EVENT_ACTION_DOWN) {
            for (unsigned i = 0; i < MAX_TOUCHES; ++i) rt->touch_points[i].active = false;
            skip_movie_on_touch(rt);
        }
        if (masked == AMOTION_EVENT_ACTION_UP || masked == AMOTION_EVENT_ACTION_CANCEL)
            rt->movie.consume_touch = false;
        return true;
    }
#endif
    if (!rt->graphics.presentation_count) return false;
    bool begin = masked == AMOTION_EVENT_ACTION_DOWN || masked == AMOTION_EVENT_ACTION_POINTER_DOWN;
    bool end = masked == AMOTION_EVENT_ACTION_UP || masked == AMOTION_EVENT_ACTION_POINTER_UP;
    bool cancel = masked == AMOTION_EVENT_ACTION_CANCEL;
    if (!begin && !end && !cancel && masked != AMOTION_EVENT_ACTION_MOVE) return false;

    size_t limit = AMotionEvent_getPointerCount(event), first = 0;
    if (begin || end) {
        first = (unsigned)(action & AMOTION_EVENT_ACTION_POINTER_INDEX_MASK) >> AMOTION_EVENT_ACTION_POINTER_INDEX_SHIFT;
        if (first >= limit) return false;
        limit = first + 1;
    }
    if (!rt->touch_set) rt->touch_set = allocate(rt, find_class(GUEST_TOUCH_SET_CLASS));
    if (!rt->touch_set) return false;
    const Graphics *g = &rt->graphics;
    PresentationViewport viewport = presentation_viewport(g);
    if (viewport.width <= 0 || viewport.height <= 0) return false;
    rt->touch_count = 0;
    for (size_t i = first; i < limit && rt->touch_count < MAX_TOUCHES; ++i) {
        float point_position[2], normalized[2];
        display_touch_point(viewport, g->surface_height, g->width, g->height, g->drawable_height,
                            AMotionEvent_getX(event, i), AMotionEvent_getY(event, i), point_position, normalized);
        if (!isfinite(normalized[0]) || !isfinite(normalized[1])) continue;
        if (begin && (normalized[0] < 0 || normalized[0] > 1 || normalized[1] < 0 || normalized[1] > 1))
            continue;
#if GUEST_WIDE_HUD_RIGHT && defined(IFUSE_SCENE_CADENCE) && defined(IFUSE_ADAPTIVE_CONTROLS)
        int podium_offset = 0;
        if (begin && g->podium_confirm_offset && g->drawable_height > g->height) {
            const DisplayControlBounds box = g->podium_confirm_bounds;
            const float x = point_position[1], y = g->width - point_position[0];
            if (x >= box.left && x <= box.right && y >= box.top && y <= box.bottom) {
                podium_offset = g->podium_confirm_offset;
                point_position[1] -= podium_offset;
                __android_log_print(ANDROID_LOG_INFO, TAG, "podium OK touch from=%d to=%d y=%d",
                                    (int)x, (int)point_position[1], (int)y);
            }
        }
#endif
        if (begin && (point_position[1] < 0 || point_position[1] > g->height)) {
#ifdef IFUSE_ADAPTIVE_CONTROLS
            if (!adaptive_touch_in_wide_control(rt, point_position)) continue;
#else
            continue;
#endif
        }
        TouchPoint *point = touch_point(rt, AMotionEvent_getPointerId(event, i), begin);
        if (!point) continue;
#if GUEST_WIDE_HUD_RIGHT && defined(IFUSE_SCENE_CADENCE) && defined(IFUSE_ADAPTIVE_CONTROLS)
        if (begin) point->podium_offset = podium_offset;
        else point_position[1] -= point->podium_offset;
#endif
        memcpy(point->point, point_position, sizeof point->point);
        rt->touch_items[rt->touch_count++] = point->address;
    }
    if (!rt->touch_count) return false;
    word(rt, rt->touch_set + sizeof(uint32_t), ++rt->touch_mutation);
    uint32_t selector = begin ? GUEST_SEL_TOUCH_BEGIN : end ? GUEST_SEL_TOUCH_END :
        cancel ? GUEST_SEL_TOUCH_CANCEL : GUEST_SEL_TOUCH_MOVE;
    uint32_t entry = begin ? GUEST_TOUCH_BEGIN_ENTRY : end ? GUEST_TOUCH_END_ENTRY :
        cancel ? GUEST_TOUCH_CANCEL_ENTRY : GUEST_TOUCH_MOVE_ENTRY;
    const uint32_t args[4] = {g->view, selector, rt->touch_set, 0};
    bool returned = invoke_guest_event(rt, entry, args);
    if (end || cancel) {
        for (unsigned i = 0; i < MAX_TOUCHES; ++i) {
            TouchPoint *point = &rt->touch_points[i];
            if (cancel || point->pointer == AMotionEvent_getPointerId(event, first)) point->active = false;
        }
    }
    if (returned && (begin || end))
        __android_log_print(ANDROID_LOG_INFO, TAG, "Android touch returned from original IMP=%08x count=%u",
                            entry, rt->touch_count);
    return returned;
}

static int read_touch_queue(int fd, int events, void *data) {
    (void)fd;
    Runtime *rt = data;
    if (!(events & ALOOPER_EVENT_INPUT) || !rt->input_queue) return 1;
    AInputEvent *event;
    while (AInputQueue_getEvent(rt->input_queue, &event) >= 0) {
        if (AInputQueue_preDispatchEvent(rt->input_queue, event)) continue;
        AInputQueue_finishEvent(rt->input_queue, event, handle_motion(rt, event));
    }
    return 1;
}

static void attach_touch_queue(ANativeActivity *activity, AInputQueue *queue) {
    Runtime *rt = activity->instance;
    ALooper *looper = ALooper_forThread();
    if (!rt || !queue || !looper) return;
    rt->input_queue = queue;
    AInputQueue_attachLooper(queue, looper, ALOOPER_POLL_CALLBACK, read_touch_queue, rt);
}

static void detach_touch_queue(ANativeActivity *activity, AInputQueue *queue) {
    Runtime *rt = activity->instance;
    if (!rt || queue != rt->input_queue) return;
    AInputQueue_detachLooper(queue);
    rt->input_queue = NULL;
#if GUEST_HAS_MOVIE
    rt->movie.consume_touch = false;
#endif
    for (unsigned i = 0; i < MAX_TOUCHES; ++i) rt->touch_points[i].active = false;
}
