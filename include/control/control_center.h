#ifndef EMANCIPATION_CONTROL_CENTER_H
#define EMANCIPATION_CONTROL_CENTER_H

#include <stdbool.h>
#include <stddef.h>

struct control_center;
struct wayland_ctx;
struct output;
struct config;
struct panel;
struct session_actions;
struct lock_screen;
struct notification_store;
struct niri_ipc;
struct idle_manager;

struct control_center *control_center_create(struct wayland_ctx *ctx, const struct config **cfg,
                                             struct output *out);
void control_center_destroy(struct control_center *cc);
struct panel *control_center_surface(struct control_center *cc);
void control_center_set_actions(struct control_center *cc, struct session_actions *sa,
                                struct lock_screen *lock);
/* Notification history shown by the "Notificaciones" tab. */
void control_center_set_notifications(struct control_center *cc, struct notification_store *store);
/* Compositor window list shown by the "Pantalla" tab. */
void control_center_set_niri(struct control_center *cc, struct niri_ipc *niri);
/* Idle manager used by the "Mantener activo" toggle. */
void control_center_set_idle(struct control_center *cc, struct idle_manager *idle);
/* Sync mirrors (theme, wallpaper, bar weather...) after a config reload. */
void control_center_config_changed(struct control_center *cc);
/* Optional handler for shortcuts that act on the shell itself (launcher, screen
 * off). `id` is the shortcut id without the leading '@'. */
void control_center_set_shortcut_handler(struct control_center *cc,
                                         void (*fn)(void *userdata, const char *id),
                                         void *userdata);
/* Select a tab (0..3) - used by IPC/tests. */
void control_center_set_tab(struct control_center *cc, int tab);
/* Quick Controls home actions: 0=network, 1=dnd, 2=night, 3=screenshot. */
void control_center_quick_action(struct control_center *cc, int idx);
/* Human-readable quick toggle state, used by IPC/tests. */
void control_center_quick_status(struct control_center *cc, char *buf, size_t n);
/* Open the panel on a specific tab (shows it if hidden). */
void control_center_open_tab(struct control_center *cc, struct output *out, int tab);
void control_center_toggle_proxy(void *userdata);
void control_center_open_settings_proxy(void *userdata);
void control_center_tick(struct control_center *cc);

#endif /* EMANCIPATION_CONTROL_CENTER_H */
