#define _GNU_SOURCE
#include "widgets/desktop_widgets.h"
#include "core/panel.h"
#include "core/output.h"
#include "core/wayland.h"
#include "config/config.h"
#include "bar/sysinfo.h"
#include "bar/backends.h"
#include "util/log.h"

#include <cairo.h>
#include <pango/pangocairo.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define DW_PAD 18.0
#define DW_GAP 14.0
#define DW_RADIUS 16.0
#define DW_CLOCK_H 132.0
#define DW_SYSMON_H 170.0
#define DW_MEDIA_H 88.0

struct desktop_widgets {
    struct wayland_ctx *ctx;
    struct output *out;
    struct panel panel;
    const struct config *cfg;
    const struct sysinfo_state *sys;
    const struct backends_state *bk;
    int width, height;
};

static void dw_round(cairo_t *cr, double x, double y, double w, double h, double r)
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

static PangoLayout *dw_layout(cairo_t *cr, const char *family, double px, bool bold, const char *text)
{
    PangoLayout *l = pango_cairo_create_layout(cr);
    PangoFontDescription *fd = pango_font_description_new();
    pango_font_description_set_family(fd, family);
    pango_font_description_set_weight(fd, bold ? PANGO_WEIGHT_BOLD : PANGO_WEIGHT_NORMAL);
    pango_font_description_set_absolute_size(fd, px * PANGO_SCALE);
    pango_layout_set_font_description(l, fd);
    pango_layout_set_text(l, text, -1);
    pango_font_description_free(fd);
    return l;
}

static void dw_card(cairo_t *cr, const struct theme_config *th, double x, double y, double w, double h)
{
    cairo_set_source_rgba(cr, th->panel_background.r, th->panel_background.g,
                          th->panel_background.b, 0.72);
    dw_round(cr, x, y, w, h, DW_RADIUS);
    cairo_fill(cr);
}

static double dw_draw_clock(struct desktop_widgets *dw, cairo_t *cr, const struct theme_config *th,
                            double x, double y, double w)
{
    double h = DW_CLOCK_H;
    dw_card(cr, th, x, y, w, h);

    time_t t = time(NULL);
    struct tm tm;
    localtime_r(&t, &tm);
    char timebuf[64], datebuf[64];
    strftime(timebuf, sizeof(timebuf), dw->cfg->bar.clock_format, &tm);
    strftime(datebuf, sizeof(datebuf), dw->cfg->bar.date_format, &tm);

    double cx = x + w / 2.0;
    PangoLayout *lk = dw_layout(cr, dw->cfg->font.family, 11, false, "Emancipation");
    int kw, kh;
    pango_layout_get_pixel_size(lk, &kw, &kh);
    cairo_set_source_rgba(cr, th->primary.r, th->primary.g, th->primary.b, 0.95);
    cairo_move_to(cr, cx - kw / 2.0, y + 14);
    pango_cairo_show_layout(cr, lk);
    g_object_unref(lk);

    PangoLayout *lt = dw_layout(cr, dw->cfg->font.family, 44, true, timebuf);
    int twin, tht;
    pango_layout_get_pixel_size(lt, &twin, &tht);
    cairo_set_source_rgba(cr, th->foreground.r, th->foreground.g, th->foreground.b, 1.0);
    cairo_move_to(cr, cx - twin / 2.0, y + 30);
    pango_cairo_show_layout(cr, lt);
    g_object_unref(lt);

    PangoLayout *ld = dw_layout(cr, dw->cfg->font.family, 14, false, datebuf);
    int dwin, dht;
    pango_layout_get_pixel_size(ld, &dwin, &dht);
    cairo_set_source_rgba(cr, th->on_surface_variant.r, th->on_surface_variant.g,
                          th->on_surface_variant.b, 1.0);
    cairo_move_to(cr, cx - dwin / 2.0, y + 30 + tht + 6);
    pango_cairo_show_layout(cr, ld);
    g_object_unref(ld);
    return h;
}

/* Kanso-style resource ring: track circle, filled arc for the value and the
 * percentage/label stacked in the middle. */
static void dw_ring(struct desktop_widgets *dw, cairo_t *cr, const struct theme_config *th,
                    double cx, double cy, double r, double thick,
                    const char *label, const char *value, int pct)
{
    cairo_set_line_width(cr, thick);
    cairo_set_source_rgba(cr, th->surface_variant.r, th->surface_variant.g,
                          th->surface_variant.b, 0.55);
    cairo_arc(cr, cx, cy, r, 0, 2 * G_PI);
    cairo_stroke(cr);

    if (pct >= 0) {
        double frac = pct > 100 ? 1.0 : pct / 100.0;
        cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
        cairo_set_source_rgba(cr, th->primary.r, th->primary.g, th->primary.b, 1.0);
        cairo_arc(cr, cx, cy, r, -G_PI / 2, -G_PI / 2 + 2 * G_PI * frac);
        cairo_stroke(cr);
        cairo_set_line_cap(cr, CAIRO_LINE_CAP_BUTT);
    }

    PangoLayout *lv = dw_layout(cr, dw->cfg->font.family, 16, true, value);
    int vw, vh;
    pango_layout_get_pixel_size(lv, &vw, &vh);
    cairo_set_source_rgba(cr, th->foreground.r, th->foreground.g, th->foreground.b, 1.0);
    cairo_move_to(cr, cx - vw / 2.0, cy - vh / 2.0 - 9);
    pango_cairo_show_layout(cr, lv);
    g_object_unref(lv);

    PangoLayout *ll = dw_layout(cr, dw->cfg->font.family, 10.5, false, label);
    int lw, lh;
    pango_layout_get_pixel_size(ll, &lw, &lh);
    cairo_set_source_rgba(cr, th->on_surface_variant.r, th->on_surface_variant.g,
                          th->on_surface_variant.b, 1.0);
    cairo_move_to(cr, cx - lw / 2.0, cy + 10);
    pango_cairo_show_layout(cr, ll);
    g_object_unref(ll);
}

static double dw_draw_sysmon(struct desktop_widgets *dw, cairo_t *cr, const struct theme_config *th,
                             double x, double y, double w)
{
    double h = DW_SYSMON_H;
    dw_card(cr, th, x, y, w, h);

    /* Header estilo Kanso: título + resumen rápido */
    PangoLayout *lh = dw_layout(cr, dw->cfg->font.family, 13, true, "Sistema");
    cairo_set_source_rgba(cr, th->foreground.r, th->foreground.g, th->foreground.b, 0.96);
    cairo_move_to(cr, x + DW_PAD, y + 12);
    pango_cairo_show_layout(cr, lh);
    g_object_unref(lh);

    int cpu = dw->sys ? dw->sys->cpu_pct : -1;
    int ram = dw->sys ? dw->sys->ram_pct : -1;
    int bat = dw->sys ? dw->sys->bat_pct : -1;
    char sub[64];
    snprintf(sub, sizeof(sub), "CPU %s%d%% · RAM %s%d%%",
             cpu < 0 ? "" : "", cpu < 0 ? 0 : cpu,
             ram < 0 ? "" : "", ram < 0 ? 0 : ram);
    if (cpu < 0 && ram < 0) snprintf(sub, sizeof(sub), "Métricas del sistema");
    PangoLayout *ls = dw_layout(cr, dw->cfg->font.family, 10, false, sub);
    cairo_set_source_rgba(cr, th->on_surface_variant.r, th->on_surface_variant.g,
                          th->on_surface_variant.b, 0.95);
    cairo_move_to(cr, x + DW_PAD, y + 30);
    pango_cairo_show_layout(cr, ls);
    g_object_unref(ls);

    char vc[16], vr[16], vb[16];
    if (cpu < 0) snprintf(vc, sizeof(vc), "--"); else snprintf(vc, sizeof(vc), "%d%%", cpu);
    if (ram < 0) snprintf(vr, sizeof(vr), "--"); else snprintf(vr, sizeof(vr), "%d%%", ram);
    if (bat < 0) snprintf(vb, sizeof(vb), "--"); else snprintf(vb, sizeof(vb), "%d%%", bat);

    const char *lbl[3] = { "CPU", "RAM", "Batería" };
    const char *val[3] = { vc, vr, vb };
    int pct[3] = { cpu, ram, bat };

    double inner = w - 2 * DW_PAD;
    double third = inner / 3.0;
    double cy = y + 84;
    double r = 30;
    for (int i = 0; i < 3; i++) {
        double cx = x + DW_PAD + third * (i + 0.5);
        dw_ring(dw, cr, th, cx, cy, r, 6.5, lbl[i], val[i], pct[i]);
    }

    if (dw->sys && dw->sys->temp_c >= 0) {
        char tbuf[32];
        snprintf(tbuf, sizeof(tbuf), "Temp %d °C", dw->sys->temp_c);
        PangoLayout *lt = dw_layout(cr, dw->cfg->font.family, 10, false, tbuf);
        int tw2, th2;
        pango_layout_get_pixel_size(lt, &tw2, &th2);
        cairo_set_source_rgba(cr, th->on_surface_variant.r, th->on_surface_variant.g,
                              th->on_surface_variant.b, 0.95);
        cairo_move_to(cr, x + (w - tw2) / 2.0, y + h - 18);
        pango_cairo_show_layout(cr, lt);
        g_object_unref(lt);
    }
    return h;
}

static double dw_draw_media(struct desktop_widgets *dw, cairo_t *cr, const struct theme_config *th,
                            double x, double y, double w)
{
    double h = DW_MEDIA_H;
    dw_card(cr, th, x, y, w, h);

    const char *title = "Sin reproducción";
    const char *artist = "Abre tu reproductor";
    const char *glyph = "\xE2\x96\xB6"; /* ▶ */
    bool playing = false;
    if (dw->bk && dw->bk->media_present) {
        title = dw->bk->media_title[0] ? dw->bk->media_title : "Reproduciendo";
        artist = dw->bk->media_artist[0] ? dw->bk->media_artist
                                         : (dw->bk->media_player[0] ? dw->bk->media_player : "");
        playing = dw->bk->media_playing;
        glyph = playing ? "\xE2\x8F\xB8" : "\xE2\x96\xB6"; /* ⏸ / ▶ */
    }

    /* round album placeholder with the state glyph */
    double art = 52;
    double ax = x + DW_PAD, ay = y + (h - art) / 2.0;
    cairo_set_source_rgba(cr, th->primary.r, th->primary.g, th->primary.b, playing ? 0.9 : 0.4);
    dw_round(cr, ax, ay, art, art, 12);
    cairo_fill(cr);
    PangoLayout *lg = dw_layout(cr, dw->cfg->font.family, 20, true, glyph);
    int gw, gh;
    pango_layout_get_pixel_size(lg, &gw, &gh);
    cairo_set_source_rgba(cr, th->on_primary.r, th->on_primary.g, th->on_primary.b, 1.0);
    cairo_move_to(cr, ax + (art - gw) / 2.0, ay + (art - gh) / 2.0);
    pango_cairo_show_layout(cr, lg);
    g_object_unref(lg);

    double tx = ax + art + 14;
    double maxw = w - (tx - x) - DW_PAD;
    PangoLayout *lt = dw_layout(cr, dw->cfg->font.family, 14, true, title);
    pango_layout_set_width(lt, (int)(maxw * PANGO_SCALE));
    pango_layout_set_ellipsize(lt, PANGO_ELLIPSIZE_END);
    int tw2, th2;
    pango_layout_get_pixel_size(lt, &tw2, &th2);
    cairo_set_source_rgba(cr, th->foreground.r, th->foreground.g, th->foreground.b, 1.0);
    cairo_move_to(cr, tx, y + h / 2.0 - th2 - 2);
    pango_cairo_show_layout(cr, lt);
    g_object_unref(lt);

    PangoLayout *la = dw_layout(cr, dw->cfg->font.family, 12, false, artist);
    pango_layout_set_width(la, (int)(maxw * PANGO_SCALE));
    pango_layout_set_ellipsize(la, PANGO_ELLIPSIZE_END);
    int aw, ah;
    pango_layout_get_pixel_size(la, &aw, &ah);
    cairo_set_source_rgba(cr, th->on_surface_variant.r, th->on_surface_variant.g,
                          th->on_surface_variant.b, 1.0);
    cairo_move_to(cr, tx, y + h / 2.0 + 2);
    pango_cairo_show_layout(cr, la);
    g_object_unref(la);
    return h;
}

static void dw_draw_cb(struct panel *p, cairo_t *cr, int w, int h)
{
    struct desktop_widgets *dw = p->userdata;
    struct config def;
    const struct theme_config *th = dw->cfg ? &dw->cfg->theme : (config_defaults(&def), &def.theme);
    (void)h;

    double y = DW_PAD;
    if (dw->cfg->widgets.clock) {
        y += dw_draw_clock(dw, cr, th, DW_PAD, y, w - 2 * DW_PAD);
        y += DW_GAP;
    }
    if (dw->cfg->widgets.sysmon) {
        y += dw_draw_sysmon(dw, cr, th, DW_PAD, y, w - 2 * DW_PAD);
        y += DW_GAP;
        y += dw_draw_media(dw, cr, th, DW_PAD, y, w - 2 * DW_PAD);
        y += DW_GAP;
    }
}

static int dw_total_height(const struct config *cfg)
{
    double h = DW_PAD * 2;
    int cards = 0;
    if (cfg->widgets.clock) { h += DW_CLOCK_H; cards++; }
    if (cfg->widgets.sysmon) { h += DW_SYSMON_H + DW_MEDIA_H; cards++; }
    if (cards > 1) h += DW_GAP * (cards - 1);
    return (int)h;
}

static void dw_relayout(struct desktop_widgets *dw)
{
    if (!dw->cfg->widgets.enabled) return;
    int w = dw->cfg->widgets.width;
    int h = dw_total_height(dw->cfg);
    if (w == dw->width && h == dw->height && panel_is_visible(&dw->panel)) {
        panel_mark_dirty(&dw->panel);
        return;
    }
    if (panel_is_visible(&dw->panel)) panel_hide(&dw->panel);
    dw->width = w;
    dw->height = h;
    panel_show_at(&dw->panel, dw->out, w, h,
                  dw->cfg->widgets.position == 1 ? PANEL_ANCHOR_TOP_RIGHT : PANEL_ANCHOR_TOP_LEFT);
}

struct desktop_widgets *desktop_widgets_create(struct wayland_ctx *ctx, struct output *out,
                                               const struct config *cfg)
{
    if (!ctx || !out || !cfg) return NULL;
    struct desktop_widgets *dw = calloc(1, sizeof(*dw));
    if (!dw) return NULL;
    dw->ctx = ctx;
    dw->out = out;
    dw->cfg = cfg;
    panel_init(&dw->panel, ctx);
    panel_set_callbacks(&dw->panel, dw_draw_cb, NULL, NULL, NULL, dw);
    panel_set_persistent(&dw->panel, true);
    panel_set_layer(&dw->panel, PANEL_LAYER_BOTTOM);
    if (cfg->widgets.enabled) dw_relayout(dw);
    log_debug("desktop widgets created");
    return dw;
}

void desktop_widgets_destroy(struct desktop_widgets *dw)
{
    if (!dw) return;
    panel_fini(&dw->panel);
    free(dw);
}

void desktop_widgets_update_config(struct desktop_widgets *dw, const struct config *cfg)
{
    if (!dw || !cfg) return;
    dw->cfg = cfg;
    if (cfg->widgets.enabled) {
        dw_relayout(dw);
    } else if (panel_is_visible(&dw->panel)) {
        panel_hide(&dw->panel);
    }
}

struct panel *desktop_widgets_surface(struct desktop_widgets *dw)
{
    return dw ? &dw->panel : NULL;
}

void desktop_widgets_mark_dirty(struct desktop_widgets *dw)
{
    if (!dw || !dw->cfg->widgets.enabled) return;
    panel_mark_dirty(&dw->panel);
}

void desktop_widgets_set_sysinfo(struct desktop_widgets *dw, const struct sysinfo_state *sys)
{
    if (dw) dw->sys = sys;
}

void desktop_widgets_set_backends(struct desktop_widgets *dw, const struct backends_state *bk)
{
    if (dw) dw->bk = bk;
}

bool desktop_widgets_is_visible(struct desktop_widgets *dw)
{
    return dw && panel_is_visible(&dw->panel);
}
