#ifndef NITRO_DISPLAY_GEOMETRY_H
#define NITRO_DISPLAY_GEOMETRY_H

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    int left, top, right, bottom;
} DisplayInsets;

typedef struct {
    int left, bottom, width, height;
} DisplayRect;

typedef struct {
    int left, bottom, width, height;
    bool landscape;
    float sample_offset, sample_height;
} PresentationViewport;

typedef struct {
    int top, right_inset, width, height;
    int padding;
    int32_t scale_q16;
} DisplayMinimap;

enum { DISPLAY_PAUSE, DISPLAY_ITEM, DISPLAY_BOTTOM_ITEM, DISPLAY_MENU_LEFT, DISPLAY_MENU_RIGHT,
       DISPLAY_CONTROL_COUNT };
enum { DISPLAY_MOVED_TRIGGER_LIMIT = DISPLAY_CONTROL_COUNT + 2 };

typedef struct {
    int x, y;
} DisplayControlOffset;

typedef struct {
    int32_t left, top, right, bottom;
} DisplayControlBounds;

// Native landscape footprint measured inward from the right HUD edge.
static inline DisplayControlBounds display_lap_group(void) {
    return (DisplayControlBounds){0, 276, 76, 320};
}

static inline DisplayControlBounds display_control_bounds(int width, int height, unsigned control) {
    if (control == DISPLAY_PAUSE)
        return (DisplayControlBounds){0, height - 46, 48, height};
    const int top = control == DISPLAY_BOTTOM_ITEM ? height - 81 : -6;
    return (DisplayControlBounds){width - 70, top, width + 2, top + 80};
}

static inline DisplayControlOffset display_control_offset(int width, int height, int drawable_width,
                                                           int left_inset, int right_inset, unsigned control) {
    if (drawable_width <= width || height <= 0) return (DisplayControlOffset){0};
    const int margin = (drawable_width - width) / 2;
    const int bottom = (height + 63) / 64;
    if (control == DISPLAY_MENU_LEFT) return (DisplayControlOffset){left_inset - margin, 0};
    if (control == DISPLAY_MENU_RIGHT) return (DisplayControlOffset){margin - right_inset, 0};
    if (control == DISPLAY_PAUSE)
        return (DisplayControlOffset){left_inset - margin, 1 - bottom};
    const int original_y = control == DISPLAY_BOTTOM_ITEM ? height - 73 : 2;
    return (DisplayControlOffset){margin - right_inset, height - 64 - bottom - original_y};
}

static inline DisplayControlBounds display_move_control(DisplayControlBounds box, DisplayControlOffset offset) {
    return (DisplayControlBounds){box.left + offset.x, box.top + offset.y,
                                  box.right + offset.x, box.bottom + offset.y};
}

static inline DisplayControlBounds display_results_bounds(int width, int height, int drawable_width,
                                                          int right_inset) {
    DisplayControlBounds bounds = display_control_bounds(width, height, DISPLAY_PAUSE);
    if (drawable_width <= width) return bounds;
    DisplayControlOffset offset = display_control_offset(width, height, drawable_width, 0, right_inset,
                                                          DISPLAY_MENU_RIGHT);
    offset.x += width - bounds.right;
    return display_move_control(bounds, offset);
}

static inline DisplayRect display_content_rect(int width, int height, DisplayInsets insets,
                                                int logical_width, int logical_height, bool expand) {
    if (width <= 0 || height <= 0 || logical_width <= 0 || logical_height <= 0)
        return (DisplayRect){0};
    if (insets.left < 0 || insets.right < 0 || (int64_t)insets.left + insets.right >= width)
        insets.left = insets.right = 0;
    if (insets.top < 0 || insets.bottom < 0 || (int64_t)insets.top + insets.bottom >= height)
        insets.top = insets.bottom = 0;
    const int usable_height = height - insets.top - insets.bottom;
    const int64_t centered_game_width = ((int64_t)usable_height * logical_height + logical_width - 1) / logical_width;
    const int64_t side_space = (width - centered_game_width) / 2;
    // The world may extend behind a side cutout while the central game area still fits.
    if (expand && side_space >= insets.left && side_space >= insets.right)
        insets.left = insets.right = 0;
    return (DisplayRect){insets.left, insets.bottom, width - insets.left - insets.right, usable_height};
}

static inline int display_drawable_height(DisplayRect content, int logical_width, int logical_height,
                                           int limit, bool expand) {
    if (!expand || content.width <= 0 || content.height <= 0 || limit <= logical_height) return logical_height;
    const int64_t scaled = (int64_t)logical_width * content.width;
    int64_t requested = (scaled + content.height - 1) / content.height;
    if (requested <= logical_height) return logical_height;
    requested += (requested - logical_height) & 1;
    if (requested > limit) return limit - ((limit - logical_height) & 1);
    return (int)requested;
}

static inline PresentationViewport display_viewport(DisplayRect content, int logical_width,
                                                     int drawable_height, int logical_height,
                                                     bool landscape) {
    if (content.width <= 0 || content.height <= 0 || logical_width <= 0 || drawable_height <= 0)
        return (PresentationViewport){0};
    int width = content.width;
    int height = content.height;
    if (landscape && drawable_height > logical_height) {
        const float sampled = (float)((double)logical_width * width / height);
        const float padding = drawable_height - sampled;
        // Round the drawable symmetrically, then sample the exact viewport aspect.
        if (padding >= 0.0f && padding < 2.0f)
            return (PresentationViewport){content.left, content.bottom, width, height, true,
                                          padding * 0.5f, sampled};
    }
    const int input_width = landscape ? drawable_height : logical_width;
    const int input_height = landscape ? logical_width : drawable_height;
    if ((int64_t)width * input_height > (int64_t)height * input_width)
        width = (int)((int64_t)height * input_width / input_height);
    else
        height = (int)((int64_t)width * input_height / input_width);
    return (PresentationViewport){content.left + (content.width - width) / 2,
                                  content.bottom + (content.height - height) / 2,
                                  width, height, landscape, 0.0f, (float)drawable_height};
}

static inline int display_hud_inset(PresentationViewport view, int surface_width, DisplayInsets insets,
                                     int logical_width, bool right) {
    if (view.width <= 0) return 0;
    const int overlap = right ? view.left + view.width - (surface_width - insets.right)
                              : insets.left - view.left;
    // The margin follows the logical height, independent of Android pixel density.
    const int margin = (logical_width + 63) / 64;
    return margin + (overlap > 0 ? (int)(overlap * (double)view.sample_height / view.width + 0.999999) : 0);
}

/* The left corner controls may use the edge only where their entire footprint fits. */
static inline int display_left_hud_margin(PresentationViewport view, int surface_height, int logical_height,
                                         int hard_left, const DisplayControlBounds *cutouts, unsigned count,
                                         DisplayControlBounds footprint) {
    if (view.width <= 0 || view.height <= 0 || view.sample_height <= 0 || logical_height <= 0) return 0;
    const int base = (logical_height + 63) / 64;
    const double px_per_x = view.width / (double)view.sample_height;
    const double px_per_y = view.height / (double)logical_height;
    const int view_top = surface_height - view.bottom - view.height;
    const double top = view_top + footprint.top * px_per_y;
    const double bottom = view_top + footprint.bottom * px_per_y;
    double edge = hard_left > view.left ? hard_left : view.left;
    for (unsigned pass = 0; pass < count; ++pass) {
        bool moved = false;
        for (unsigned i = 0; i < count; ++i) {
            const DisplayControlBounds cut = cutouts[i];
            const double left = edge + (base + footprint.left) * px_per_x;
            const double right = edge + (base + footprint.right) * px_per_x;
            if (cut.right > left && cut.left < right && cut.bottom > top && cut.top < bottom) {
                edge = cut.right;
                moved = true;
            }
        }
        if (!moved) break;
    }
    return base + (int)((edge - view.left) / px_per_x + .999999);
}

static inline int display_hud_edge_margin(PresentationViewport view, int surface_width, int surface_height,
                                          int logical_height, int hard_edge, const DisplayControlBounds *cutouts,
                                          unsigned count, DisplayControlBounds footprint, bool right) {
    if (!right)
        return display_left_hud_margin(view, surface_height, logical_height, hard_edge, cutouts, count, footprint);
    DisplayControlBounds mirrored[4];
    if (count > sizeof mirrored / sizeof *mirrored) count = sizeof mirrored / sizeof *mirrored;
    for (unsigned i = 0; i < count; ++i) {
        const DisplayControlBounds b = cutouts[i];
        mirrored[i] = (DisplayControlBounds){surface_width - b.right, b.top, surface_width - b.left, b.bottom};
    }
    view.left = surface_width - view.left - view.width;
    return display_left_hud_margin(view, surface_height, logical_height, hard_edge, mirrored, count, footprint);
}

static inline DisplayMinimap display_minimap(int logical_width, int logical_height, int drawable_width, int right_inset,
                                             int texture_span, int map_width, int map_height) {
    const int padding = (logical_height + 63) / 64;
    const int top = 2 * logical_height / 5 + 8;
    // Reserve space above the entire lower item trigger, including its invisible edge.
    const DisplayControlBounds item = display_control_bounds(logical_width, logical_height, DISPLAY_BOTTOM_ITEM);
    const DisplayControlOffset offset = display_control_offset(logical_width, logical_height, drawable_width,
                                                                0, 0, DISPLAY_BOTTOM_ITEM);
    const int available_height = item.top + offset.y - top - 2 * padding;
    const int available_width = drawable_width / 4 - right_inset;
    if (drawable_width < logical_width || available_height <= 0 || available_width <= 0 ||
        texture_span <= 0 || map_width <= 0 || map_height <= 0)
        return (DisplayMinimap){0};
    int32_t scale = (int32_t)((int64_t)2 * (logical_height / 4) * 65536 / texture_span);
    const int32_t height_scale = (int32_t)((int64_t)available_height * 65536 / map_height);
    const int32_t width_scale = (int32_t)((int64_t)available_width * 65536 / map_width);
    if (scale > height_scale) scale = height_scale;
    if (scale > width_scale) scale = width_scale;
    return (DisplayMinimap){top, right_inset, (int)(((int64_t)map_width * scale + 65535) / 65536),
                            (int)(((int64_t)map_height * scale + 65535) / 65536), padding, scale};
}

static inline DisplayRect display_minimap_scissor(DisplayMinimap map, int logical_height) {
    // The portrait renderbuffer's X points up, and its Y points left in landscape.
    return (DisplayRect){logical_height - map.top - map.height - map.padding,
                         map.right_inset - map.padding, map.height + 2 * map.padding, map.width + 2 * map.padding};
}

static inline int32_t display_minimap_clip_translation(int source, int target, int bottom, int extent, int32_t scale) {
    const int64_t original = 2 * ((int64_t)source - bottom) - extent;
    const int64_t destination = 2 * ((int64_t)target - bottom) - extent;
    return (int32_t)((destination * 65536 - original * scale) / extent);
}

static inline void display_minimap_project(int32_t matrix[16], int32_t scale, int32_t x, int32_t y) {
    for (unsigned i = 0; i < 16; i += 4) {
        matrix[i] = (int32_t)(((int64_t)matrix[i] * scale + (int64_t)matrix[i + 3] * x) / 65536);
        matrix[i + 1] = (int32_t)(((int64_t)matrix[i + 1] * scale + (int64_t)matrix[i + 3] * y) / 65536);
    }
}

static inline void display_touch_point(PresentationViewport view, int surface_height, int logical_width,
                                       int logical_height, int drawable_height, float screen_x, float screen_y,
                                       float point[2], float position[2]) {
    const int top = surface_height - view.bottom - view.height;
    const float x = (screen_x - view.left) / view.width;
    const float y = (screen_y - top) / view.height;
    position[0] = x;
    position[1] = y;
    point[0] = (view.landscape ? 1 - y : x) * logical_width;
    point[1] = (view.landscape ? x : y) * view.sample_height + view.sample_offset -
               (drawable_height - logical_height) * 0.5f;
}

#endif
