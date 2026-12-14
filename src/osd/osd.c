#include "osd/osd.h"
#include "config/config.h"
#include "core/output.h"
#include "core/panel.h"
#include "util/log.h"
#include <cairo.h>
#include <math.h>
#include <pango/pangocairo.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define OSD_W 300
#define OSD_H 64

struct osd {
    struct panel panel;
    struct output *fallback_out;
    const struct config *cfg;
    enum osd_type type;
    int value;
    struct timespec hide_at;
};

static void ts_now(struct timespec *ts)
{
    clock_gettime(CLOCK_MONOTONIC, ts);
}

static void osd_round(cairo_t *cr, double x, double y, double w, double h, double r)
{
    if (r > h / 2) r = h / 2;
    if (r > w / 2) r = w / 2;
    cairo_new_sub_path(cr);
    cairo_arc(cr, x + w - r, y + r, r, -G_PI / 2, 0);
    cairo_arc(cr, x + w - r, y + h - r, r, 0, G_PI / 2);
    cairo_arc(cr, x + r, y + h - r, r, G_PI / 2, G_PI);
    cairo_arc(cr, x + r, y + r, r, G_PI, 3 * G_PI / 2);
    cairo_close_path(cr);
}

static PangoLayout *osd_layout(cairo_t *cr, const char *family, double px, bool bold,
                               const char *text)
{
    PangoLayout *l = pango_cairo_create_layout(cr);
    PangoFontDescription *fd = pango_font_description_new();
    pango_font_description_set_family(fd, family && *family ? family : "sans-serif");
    pango_font_description_set_weight(fd, bold ? PANGO_WEIGHT_BOLD : PANGO_WEIGHT_NORMAL);
    pango_font_description_set_absolute_size(fd, px * PANGO_SCALE);
    pango_layout_set_font_description(l, fd);
    pango_layout_set_text(l, text, -1);
    pango_font_description_free(fd);
    return l;
}

static void osd_draw(struct panel *p, cairo_t *cr, int w, int h)
{
    struct osd *o = p->userdata;
    struct config def;
    const struct config *cfg = o->cfg;
    if (!cfg) {
        config_defaults(&def);
        cfg = &def;
    }
    const struct theme_config *th = &cfg->theme;
    const char *family = cfg->font.family[0] ? cfg->font.family : "sans-serif";

    /* Transparent canvas so the pill keeps rounded corners on the compositor. */
    cairo_save(cr);
    cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
    cairo_set_source_rgba(cr, 0, 0, 0, 0);
    cairo_paint(cr);
    cairo_restore(cr);

    double radius = (h - 4) / 2.0;
    cairo_set_source_rgba(cr, th->panel_background.r, th->panel_background.g,
                          th->panel_background.b, 0.94);
    osd_round(cr, 2, 2, w - 4, h - 4, radius);
    cairo_fill_preserve(cr);
    cairo_set_source_rgba(cr, th->surface_variant.r, th->surface_variant.g,
                          th->surface_variant.b, 0.55);
    cairo_set_line_width(cr, 1);
    cairo_stroke(cr);

    const char *label = o->type == OSD_VOLUME ? "Volumen" : "Brillo";
    char pct[16];
    snprintf(pct, sizeof(pct), "%d%%", o->value);

    double pad = 18;
    double py = 9;
    PangoLayout *ll = osd_layout(cr, family, 13, true, label);
    cairo_set_source_rgba(cr, th->foreground.r, th->foreground.g, th->foreground.b, 0.95);
    cairo_move_to(cr, pad, py);
    pango_cairo_show_layout(cr, ll);
    g_object_unref(ll);

    PangoLayout *lp = osd_layout(cr, family, 13, false, pct);
    int pw, ph;
    pango_layout_get_pixel_size(lp, &pw, &ph);
    cairo_set_source_rgba(cr, th->on_surface_variant.r, th->on_surface_variant.g,
                          th->on_surface_variant.b, 0.95);
    cairo_move_to(cr, w - pad - pw, py);
    pango_cairo_show_layout(cr, lp);
    g_object_unref(lp);

    /* Kanso-style progress track under the label. */
    double bx = pad, bw = w - pad * 2, by = h - 18, bh = 5;
    cairo_set_source_rgba(cr, th->surface_variant.r, th->surface_variant.g,
                          th->surface_variant.b, 0.5);
    osd_round(cr, bx, by, bw, bh, bh / 2);
    cairo_fill(cr);
    double frac = o->value / 100.0;
    if (frac < 0) frac = 0;
    if (frac > 1) frac = 1;
    if (frac > 0.02) {
        cairo_set_source_rgba(cr, th->primary.r, th->primary.g, th->primary.b, 1.0);
        osd_round(cr, bx, by, bw * frac, bh, bh / 2);
        cairo_fill(cr);
    }
}

static bool osd_key(struct panel *p, uint32_t keysym, uint32_t mods)
{
    (void)p; (void)keysym; (void)mods;
    return true;
}

static bool osd_click(struct panel *p, double x, double y)
{
    (void)p; (void)x; (void)y;
    panel_hide(p);
    return true;
}

static void osd_motion(struct panel *p, double x, double y)
{
    (void)p; (void)x; (void)y;
}

struct osd *osd_create(struct wayland_ctx *ctx, struct output *out, const struct config *cfg)
{
    if (!ctx || !out) return NULL;
    struct osd *o = calloc(1, sizeof(*o));
    if (!o) return NULL;
    panel_init(&o->panel, ctx);
    o->fallback_out = out;
    o->cfg = cfg;
    o->type = OSD_NONE;
    panel_set_callbacks(&o->panel, osd_draw, osd_key, osd_click, osd_motion, o);
    log_info("osd created");
    return o;
}

void osd_set_config(struct osd *o, const struct config *cfg)
{
    if (!o) return;
    o->cfg = cfg;
    if (panel_is_visible(&o->panel)) panel_mark_dirty(&o->panel);
}

void osd_destroy(struct osd *o)
{
    if (!o) return;
    panel_fini(&o->panel);
    free(o);
}

void osd_show(struct osd *o, enum osd_type t, int value)
{
    if (!o) return;
    o->type = t;
    o->value = value > 100 ? 100 : (value < 0 ? 0 : value);
    ts_now(&o->hide_at);
    o->hide_at.tv_sec += 2;
    struct output *out = o->panel.out ? o->panel.out : o->fallback_out;
    if (!panel_show(&o->panel, out, OSD_W, OSD_H)) {
        log_warn("osd: show failed");
        return;
    }
    /* panel_show() is a no-op when the surface is already up, so refresh it. */
    panel_mark_dirty(&o->panel);
    log_info("osd %s: %d%% (auto-hide ~2s)", t == OSD_VOLUME ? "volume" : "brightness", o->value);
}

void osd_hide(struct osd *o)
{
    if (!o) return;
    panel_hide(&o->panel);
    o->type = OSD_NONE;
}

bool osd_is_visible(struct osd *o)
{
    if (!o) return false;
    return panel_is_visible(&o->panel);
}

void osd_tick(struct osd *o)
{
    if (!o || !panel_is_visible(&o->panel)) return;
    struct timespec now;
    ts_now(&now);
    if ((now.tv_sec > o->hide_at.tv_sec) ||
        (now.tv_sec == o->hide_at.tv_sec && now.tv_nsec >= o->hide_at.tv_nsec)) {
        panel_hide(&o->panel);
        o->type = OSD_NONE;
    }
}
