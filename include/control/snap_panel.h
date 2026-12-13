#ifndef EMANCIPATION_SNAP_PANEL_H
#define EMANCIPATION_SNAP_PANEL_H

#include <stdbool.h>

struct snap_panel;
struct wayland_ctx;
struct output;
struct config;
struct panel;
struct niri_ipc;

/* Kanso's SnapLayoutsPopup: a small grid of window zones (halves and quarters)
 * that tiles the focused window. Uses niri IPC when available and falls back to
 * `swaymsg` otherwise. */
struct snap_panel *snap_panel_create(struct wayland_ctx *ctx, const struct config **cfg,
                                     struct output *out);
void snap_panel_destroy(struct snap_panel *sp);
struct panel *snap_panel_surface(struct snap_panel *sp);
void snap_panel_set_niri(struct snap_panel *sp, struct niri_ipc *niri);
void snap_panel_show(struct snap_panel *sp, struct output *out);
void snap_panel_hide(struct snap_panel *sp);
void snap_panel_toggle_proxy(void *userdata);

#endif /* EMANCIPATION_SNAP_PANEL_H */
