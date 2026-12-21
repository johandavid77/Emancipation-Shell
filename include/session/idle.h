#ifndef EMANCIPATION_IDLE_H
#define EMANCIPATION_IDLE_H

#include <stdbool.h>

struct idle_manager;
struct wayland_ctx;
struct lock_screen;
struct config;
struct wl_surface;

typedef void (*idle_screen_off_fn)(void *userdata);

struct idle_manager *idle_manager_create(struct wayland_ctx *ctx, struct lock_screen *lock);
void idle_manager_destroy(struct idle_manager *im);
void idle_manager_set_screen_off(struct idle_manager *im, idle_screen_off_fn fn, void *userdata);
void idle_manager_apply(struct idle_manager *im, const struct config *cfg);
/* Surface used as the anchor for zwp_idle_inhibitor_v1 ("mantener activo").
 * Must stay mapped for the inhibitor to be honoured. */
void idle_manager_set_surface(struct idle_manager *im, struct wl_surface *surface);
/* Toggle the idle inhibitor. Suppresses both compositor idle notifications
 * handled here and any external idle daemon. */
void idle_manager_set_inhibit(struct idle_manager *im, bool on);
bool idle_manager_is_inhibited(const struct idle_manager *im);

#endif /* EMANCIPATION_IDLE_H */
