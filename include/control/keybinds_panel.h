#ifndef EMANCIPATION_KEYBINDS_PANEL_H
#define EMANCIPATION_KEYBINDS_PANEL_H

struct keybinds_panel;
struct wayland_ctx;
struct output;
struct config;
struct panel;

/* Kanso's KeybindsPopup port: reads the niri config.kdl "binds" block and
 * shows the annotated (or, as a fallback, every) shortcut in a searchable,
 * scrollable list. */
struct keybinds_panel *keybinds_panel_create(struct wayland_ctx *ctx, const struct config **cfg,
                                             struct output *out);
void keybinds_panel_destroy(struct keybinds_panel *kp);
struct panel *keybinds_panel_surface(struct keybinds_panel *kp);
void keybinds_panel_show(struct keybinds_panel *kp, struct output *out);
void keybinds_panel_hide(struct keybinds_panel *kp);
void keybinds_panel_toggle_proxy(void *userdata);

#endif /* EMANCIPATION_KEYBINDS_PANEL_H */
