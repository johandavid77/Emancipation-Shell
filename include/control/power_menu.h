#ifndef EMANCIPATION_POWER_MENU_H
#define EMANCIPATION_POWER_MENU_H

#include <stdbool.h>

struct power_menu;
struct wayland_ctx;
struct output;
struct session_actions;
struct lock_screen;
struct panel;

struct power_menu *power_menu_create(struct wayland_ctx *ctx);
void power_menu_destroy(struct power_menu *pm);
void power_menu_set_actions(struct power_menu *pm, struct session_actions *sa,
                            struct lock_screen *lock);
void power_menu_show(struct power_menu *pm, struct output *out);
void power_menu_hide(struct power_menu *pm);
bool power_menu_toggle(struct power_menu *pm, struct output *out);
struct panel *power_menu_surface(struct power_menu *pm);

#endif /* EMANCIPATION_POWER_MENU_H */
