#ifndef EMANCIPATION_CONFIG_DOCK_H
#define EMANCIPATION_CONFIG_DOCK_H

#include <stdbool.h>

struct config_dock;
struct wayland_ctx;
struct output;
struct config;
struct panel;

/* Kanso's "ConfigDockPopup": a small horizontal dock with three shortcuts
 * (keybinds, settings, wallpaper). Each action is dispatched through the
 * callbacks registered with config_dock_set_actions(). */
struct config_dock *config_dock_create(struct wayland_ctx *ctx, const struct config **cfg,
                                       struct output *out);
void config_dock_destroy(struct config_dock *cd);
struct panel *config_dock_surface(struct config_dock *cd);

typedef void (*config_dock_action_fn)(void *userdata);
void config_dock_set_actions(struct config_dock *cd,
                             config_dock_action_fn keybinds, void *keybinds_ud,
                             config_dock_action_fn settings, void *settings_ud,
                             config_dock_action_fn wallpaper, void *wallpaper_ud);

void config_dock_show(struct config_dock *cd, struct output *out);
void config_dock_hide(struct config_dock *cd);
void config_dock_toggle_proxy(void *userdata);

#endif /* EMANCIPATION_CONFIG_DOCK_H */
