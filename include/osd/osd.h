#ifndef EMANCIPATION_OSD_H
#define EMANCIPATION_OSD_H

#include <stdbool.h>

struct osd;
struct wayland_ctx;
struct output;
struct config;

enum osd_type {
    OSD_NONE,
    OSD_VOLUME,
    OSD_BRIGHTNESS
};

struct osd *osd_create(struct wayland_ctx *ctx, struct output *out, const struct config *cfg);
/* Keep the palette in sync when the config hot-reloads. */
void osd_set_config(struct osd *o, const struct config *cfg);
void osd_destroy(struct osd *o);
void osd_show(struct osd *o, enum osd_type t, int value);
void osd_hide(struct osd *o);
bool osd_is_visible(struct osd *o);
void osd_tick(struct osd *o);

#endif /* EMANCIPATION_OSD_H */
