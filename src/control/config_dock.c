#define _GNU_SOURCE
#include "control/config_dock.h"
#include "core/output.h"
#include "core/panel.h"
#include "config/config.h"
#include "util/log.h"

#include <cairo.h>
#include <math.h>
#include <pango/pangocairo.h>
#include <stdlib.h>
#include <string.h>
#include <xkbcommon/xkbcommon-keysyms.h>

/* Horizontal quick dock, mirroring Kanso's ConfigDockPopup.qml: three equal
 * tiles laid out in a row, keyboard selectable with Left/Right/Return and
 * activable with the pointer. */

#define CD_W 320
#define CD_H 100
#define CD_ITEMS 3

struct config_dock {
    struct panel panel;
    const struct config *cfg;
    struct output *fallback_out;
    PangoLayout *l_icon;
    PangoLayout *l_label;
    int selected;
    int hover;
    config_dock_action_fn act[CD_ITEMS];
    void *act_ud[CD_ITEMS];
};

static const char *cd_icon(int idx)
{
    switch (idx) {
        case 0: return "\xEF\x84\x9C"; /* nf-fa-keyboard */
        case 1: return "\xEF\x80\x93"; /* nf-fa-cog */
        default: return "\xEF\x80\xBE"; /* nf-fa-picture_o */
    }
}

static const char *cd_label(int idx)
{
    switch (idx) {
        case 0: return "Atajos";
        case 1: return "Ajustes";
        default: return "Fondo";
    }
}

static void rounded_rect(cairo_t *cr, double x, double y, double w, double h, double r)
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

static void set_font(PangoLayout *l, const char *family, double size, PangoWeight weight)
{
    PangoFontDescription *d = pango_font_description_new();
    pango_font_description_set_family(d, family ? family : "sans-serif");
    pango_font_description_set_size(d, (int)(size * PANGO_SCALE));
    pango_font_description_set_weight(d, weight);
    pango_layout_set_font_description(l, d);
    pango_font_description_free(d);
}

static double text_w(PangoLayout *l, const char *s)
{
    if (!s) return 0.0;
    pango_layout_set_text(l, s, -1);
    int w = 0, h = 0;
    pango_layout_get_pixel_size(l, &w, &h);
    (void)h;
    return w;
}

static void draw_text_at(cairo_t *cr, PangoLayout *l, const char *s, double x, double y)
{
    if (!s) return;
    pango_layout_set_text(l, s, -1);
    cairo_move_to(cr, x, y);
    pango_cairo_show_layout(cr, l);
}

/* Geometry of the three tiles, in panel-logical coordinates. */
static void cd_geom(const struct config_dock *cd, double *pad, double *gap, double *tile_w,
                    double *tile_y, double *tile_h)
{
    double scale = (cd->cfg && cd->cfg->bar.scale > 0) ? cd->cfg->bar.scale / 100.0 : 1.0;
    *pad = 10.0 * scale;
    *gap = 8.0 * scale;
    *tile_w = (cd->panel.logical_w - 2 * (*pad) - 2 * (*gap)) / CD_ITEMS;
    *tile_y = *pad;
    *tile_h = cd->panel.logical_h - 2 * (*pad);
}

static int cd_item_at(const struct config_dock *cd, double x, double y)
{
    double pad, gap, tw, ty, th;
    cd_geom(cd, &pad, &gap, &tw, &ty, &th);
    if (y < ty || y >= ty + th) return -1;
    for (int i = 0; i < CD_ITEMS; i++) {
        double tx = pad + i * (tw + gap);
        if (x >= tx && x < tx + tw) return i;
    }
    return -1;
}

static void cd_activate(struct config_dock *cd, int idx)
{
    if (idx < 0 || idx >= CD_ITEMS) return;
    config_dock_action_fn fn = cd->act[idx];
    void *ud = cd->act_ud[idx];
    panel_hide(&cd->panel);
    if (fn) fn(ud);
}

static bool cd_click(struct panel *p, double x, double y)
{
    struct config_dock *cd = p->userdata;
    if (!cd) return true;
    int idx = cd_item_at(cd, x, y);
    if (idx >= 0) {
        cd->selected = idx;
        cd_activate(cd, idx);
    }
    return true;
}

static void cd_motion(struct panel *p, double x, double y)
{
    struct config_dock *cd = p->userdata;
    if (!cd) return;
    int idx = cd_item_at(cd, x, y);
    if (idx != cd->hover) {
        cd->hover = idx;
        panel_mark_dirty(p);
    }
}

static bool cd_key(struct panel *p, uint32_t keysym, uint32_t mods)
{
    (void)mods;
    struct config_dock *cd = p->userdata;
    if (!cd) return false;
    if (keysym == XKB_KEY_Escape) {
        panel_hide(p);
        return true;
    }
    if (keysym == XKB_KEY_Left) {
        if (cd->selected > 0) cd->selected--;
        panel_mark_dirty(p);
        return true;
    }
    if (keysym == XKB_KEY_Right) {
        if (cd->selected < CD_ITEMS - 1) cd->selected++;
        panel_mark_dirty(p);
        return true;
    }
    if (keysym == XKB_KEY_Return || keysym == XKB_KEY_KP_Enter) {
        cd_activate(cd, cd->selected);
        return true;
    }
    return false;
}

static void cd_draw(struct panel *p, cairo_t *cr, int w, int h)
{
    struct config_dock *cd = p->userdata;
    const struct config *cfg = cd->cfg;
    double scale = (cfg && cfg->bar.scale > 0) ? cfg->bar.scale / 100.0 : 1.0;
    double radius = 8.0 * scale;
    const struct theme_config *th = cfg ? &cfg->theme : NULL;

    if (!cd->l_icon) {
        cd->l_icon = pango_cairo_create_layout(cr);
        cd->l_label = pango_cairo_create_layout(cr);
    }
    const char *family = (cfg && cfg->font.family[0]) ? cfg->font.family : "sans-serif";
    set_font(cd->l_icon, "JetBrainsMono Nerd Font", 22 * scale, PANGO_WEIGHT_NORMAL);
    set_font(cd->l_label, family, 11 * scale, PANGO_WEIGHT_NORMAL);

    /* transparent base: the layer surface is ARGB */
    cairo_save(cr);
    cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
    cairo_set_source_rgba(cr, 0, 0, 0, 0);
    cairo_paint(cr);
    cairo_restore(cr);

    double bg_a = cfg ? cfg->bar.glass / 100.0 : 0.85;
    if (bg_a < 0.75) bg_a = 0.75;
    if (th) {
        cairo_set_source_rgba(cr, th->panel_background.r, th->panel_background.g,
                              th->panel_background.b, bg_a);
    } else {
        cairo_set_source_rgba(cr, 0.09, 0.10, 0.12, bg_a);
    }
    rounded_rect(cr, 0.5, 0.5, w - 1, h - 1, radius);
    cairo_fill(cr);

    if (th) {
        cairo_set_source_rgba(cr, th->surface_variant.r, th->surface_variant.g,
                              th->surface_variant.b, 0.35);
    } else {
        cairo_set_source_rgba(cr, 1, 1, 1, 0.12);
    }
    cairo_set_line_width(cr, 1);
    rounded_rect(cr, 0.5, 0.5, w - 1, h - 1, radius);
    cairo_stroke(cr);

    double pad = 10.0 * scale, gap = 8.0 * scale;
    double tw = (w - 2 * pad - 2 * gap) / CD_ITEMS;
    double ty = pad, thh = h - 2 * pad;
    for (int i = 0; i < CD_ITEMS; i++) {
        double tx = pad + i * (tw + gap);
        bool on = (i == cd->selected || i == cd->hover);
        if (on) {
            if (th) {
                cairo_set_source_rgba(cr, th->surface_variant.r, th->surface_variant.g,
                                      th->surface_variant.b, 0.6);
            } else {
                cairo_set_source_rgba(cr, 1, 1, 1, 0.14);
            }
            rounded_rect(cr, tx, ty, tw, thh, 6.0 * scale);
            cairo_fill(cr);
        }

        double iw = text_w(cd->l_icon, cd_icon(i));
        double lw = text_w(cd->l_label, cd_label(i));
        double icon_h = 0, label_h = 0;
        int pw = 0, ph = 0;
        pango_layout_set_text(cd->l_icon, cd_icon(i), -1);
        pango_layout_get_pixel_size(cd->l_icon, &pw, &ph);
        icon_h = ph;
        pango_layout_set_text(cd->l_label, cd_label(i), -1);
        pango_layout_get_pixel_size(cd->l_label, &pw, &ph);
        label_h = ph;

        double block = icon_h + 4 * scale + label_h;
        double bx = tx + (tw - iw) / 2.0;
        double by = ty + (thh - block) / 2.0;
        if (th) {
            cairo_set_source_rgba(cr, th->primary.r, th->primary.g, th->primary.b, 1.0);
        } else {
            cairo_set_source_rgba(cr, 0.55, 0.75, 0.95, 1.0);
        }
        draw_text_at(cr, cd->l_icon, cd_icon(i), bx, by);

        if (th) {
            cairo_set_source_rgba(cr, th->foreground.r, th->foreground.g,
                                  th->foreground.b, 1.0);
        } else {
            cairo_set_source_rgba(cr, 0.95, 0.95, 0.95, 1.0);
        }
        draw_text_at(cr, cd->l_label, cd_label(i), tx + (tw - lw) / 2.0,
                     by + icon_h + 4 * scale);
        (void)icon_h;
    }
}

struct config_dock *config_dock_create(struct wayland_ctx *ctx, const struct config **cfg,
                                       struct output *out)
{
    struct config_dock *cd = calloc(1, sizeof(*cd));
    if (!cd) return NULL;
    panel_init(&cd->panel, ctx);
    cd->cfg = cfg ? *cfg : NULL;
    cd->fallback_out = out;
    cd->selected = 0;
    cd->hover = -1;
    panel_set_callbacks(&cd->panel, cd_draw, cd_key, cd_click, cd_motion, cd);
    log_info("config dock created");
    return cd;
}

void config_dock_destroy(struct config_dock *cd)
{
    if (!cd) return;
    if (cd->l_icon) g_object_unref(cd->l_icon);
    if (cd->l_label) g_object_unref(cd->l_label);
    panel_fini(&cd->panel);
    free(cd);
}

struct panel *config_dock_surface(struct config_dock *cd)
{
    return cd ? &cd->panel : NULL;
}

void config_dock_set_actions(struct config_dock *cd,
                             config_dock_action_fn keybinds, void *keybinds_ud,
                             config_dock_action_fn settings, void *settings_ud,
                             config_dock_action_fn wallpaper, void *wallpaper_ud)
{
    if (!cd) return;
    cd->act[0] = keybinds;
    cd->act_ud[0] = keybinds_ud;
    cd->act[1] = settings;
    cd->act_ud[1] = settings_ud;
    cd->act[2] = wallpaper;
    cd->act_ud[2] = wallpaper_ud;
}

void config_dock_show(struct config_dock *cd, struct output *out)
{
    if (!cd) return;
    if (!out) out = cd->fallback_out;
    double scale = (cd->cfg && cd->cfg->bar.scale > 0) ? cd->cfg->bar.scale / 100.0 : 1.0;
    int w = (int)(CD_W * scale);
    int h = (int)(CD_H * scale);
    if (out) {
        if (out->w > 0 && w > out->w - 40) w = out->w - 40;
    }
    if (w < 240) w = 240;
    cd->selected = 0;
    cd->hover = -1;
    if (!panel_show(&cd->panel, out, w, h)) log_warn("config dock: show failed");
}

void config_dock_hide(struct config_dock *cd)
{
    if (!cd) return;
    panel_hide(&cd->panel);
}

void config_dock_toggle_proxy(void *userdata)
{
    struct config_dock *cd = userdata;
    if (!cd) return;
    if (panel_is_visible(&cd->panel)) {
        panel_hide(&cd->panel);
        return;
    }
    struct output *out = cd->panel.out ? cd->panel.out : cd->fallback_out;
    config_dock_show(cd, out);
}
