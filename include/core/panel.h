#ifndef EMANCIPATION_PANEL_H
#define EMANCIPATION_PANEL_H

#include <cairo.h>
#include <stdbool.h>
#include <stdint.h>
#include <wayland-client.h>
#include "core/surface_mgr.h"

struct wayland_ctx;
struct output;

/* A panel is an overlay surface independent from the bar: launcher, control
 * center, OSD. Noctalia models the same thing as a `Panel` with its own
 * layer-shell surface (shell/launcher/launcher_panel.h), so we keep panels out
 * of the bar surface instead of painting over it. */

struct panel;

typedef void (*panel_draw_fn)(struct panel *p, cairo_t *cr, int w, int h);
/* Return true when the key was consumed. */
typedef bool (*panel_key_fn)(struct panel *p, uint32_t keysym, uint32_t modifiers);
typedef bool (*panel_click_fn)(struct panel *p, double x, double y);
typedef void (*panel_motion_fn)(struct panel *p, double x, double y);
typedef void (*panel_scroll_fn)(struct panel *p, double x, double y, int dir);

enum panel_anchor {
    PANEL_ANCHOR_CENTER = 0,
    PANEL_ANCHOR_TOP_RIGHT,
    PANEL_ANCHOR_BOTTOM_CENTER,
    PANEL_ANCHOR_TOP_LEFT,
    PANEL_ANCHOR_LEFT, /* full-height panel hugging the left edge (sidebar) */
};

enum panel_layer {
    PANEL_LAYER_TOP = 0,   /* overlay/panels (default) */
    PANEL_LAYER_BOTTOM,    /* desktop widgets, above wallpaper, below windows */
};

struct panel {
    struct wayland_ctx *ctx;
    struct output *out;
    struct wl_surface *surf;
    struct zwlr_layer_surface_v1 *ls;
    struct wl_callback *frame_cb;
    struct shm_buf bufs[2];
    int w, h;   /* logical */
    bool configured;
    bool dirty;
    bool visible;
    bool persistent; /* never hidden by "click outside"; no keyboard focus */
    bool no_bar_anchor; /* center this panel instead of dropping it under a bar module */
    struct wl_list link;

    int logical_w, logical_h;
    double hover_x, hover_y; /* pointer position, logical */
    enum panel_layer layer;
    int origin_hit; /* bar hit kind that opened this panel (0 = none) */

    panel_draw_fn draw;
    panel_key_fn key;
    panel_click_fn click;
    panel_motion_fn motion;
    panel_scroll_fn scroll;
    void *userdata;
};

void panel_init(struct panel *p, struct wayland_ctx *ctx);
void panel_fini(struct panel *p);
void panel_set_callbacks(struct panel *p, panel_draw_fn draw, panel_key_fn key, panel_click_fn click,
                         panel_motion_fn motion, void *userdata);
bool panel_show(struct panel *p, struct output *out, int w, int h);
bool panel_show_at(struct panel *p, struct output *out, int w, int h, enum panel_anchor anchor);
/* Re-anchor an already visible panel under a bar module whose centre is
 * x_center (output-local). `bottom` places it above a bottom bar and
 * `bar_offset` is the bar thickness to clear. */
void panel_set_bar_anchor(struct panel *p, double x_center, bool bottom, int bar_offset);
/* Resize an already visible panel (the compositor acks with a new configure). */
void panel_resize(struct panel *p, int w, int h);
void panel_set_persistent(struct panel *p, bool persistent);
void panel_set_no_bar_anchor(struct panel *p, bool no_anchor);
void panel_set_layer(struct panel *p, enum panel_layer layer);
void panel_hide(struct panel *p);
bool panel_is_visible(const struct panel *p);
void panel_mark_dirty(struct panel *p);
void panel_present(struct panel *p);

#endif /* EMANCIPATION_PANEL_H */