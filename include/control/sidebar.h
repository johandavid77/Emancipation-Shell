#ifndef EMANCIPATION_SIDEBAR_H
#define EMANCIPATION_SIDEBAR_H

#include <stdbool.h>

struct sidebar;
struct wayland_ctx;
struct output;
struct config;
struct panel;
struct sysinfo_state;
struct backends_state;
struct niri_ipc;

/* Kanso's left sidebar (SidebarLeftContent + KansoAppsTab + DockCustomizer in
 * one native panel): an application drawer, a live system overview and the
 * dock customizer. It hugs the left edge and takes keyboard focus so the app
 * search works. */
struct sidebar *sidebar_create(struct wayland_ctx *ctx, const struct config **cfg,
                               struct output *out);
void sidebar_destroy(struct sidebar *sb);
struct panel *sidebar_surface(struct sidebar *sb);
void sidebar_update_config(struct sidebar *sb, const struct config *cfg);
void sidebar_set_sysinfo(struct sidebar *sb, const struct sysinfo_state *sys);
void sidebar_set_backends(struct sidebar *sb, const struct backends_state *bk);
void sidebar_set_niri(struct sidebar *sb, struct niri_ipc *niri);

/* `id` is one of "settings", "network", "bluetooth", "power", "keybinds",
 * "overview", "launcher". */
typedef void (*sidebar_action_fn)(void *userdata, const char *id);
void sidebar_set_action(struct sidebar *sb, sidebar_action_fn fn, void *userdata);

void sidebar_show(struct sidebar *sb, struct output *out);
void sidebar_hide(struct sidebar *sb);
void sidebar_toggle_proxy(void *userdata);
/* 0 = Apps, 1 = Sistema, 2 = Dock. */
void sidebar_open_tab(struct sidebar *sb, int tab);

#endif /* EMANCIPATION_SIDEBAR_H */
