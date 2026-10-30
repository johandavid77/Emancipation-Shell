#define _GNU_SOURCE
#include "control/power_menu.h"
#include "core/output.h"
#include "core/panel.h"
#include "session/session_actions.h"
#include "session/lock_screen.h"
#include "util/log.h"

#include <cairo.h>
#include <math.h>
#include <pango/pangocairo.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <xkbcommon/xkbcommon-keysyms.h>

#define PM_W 380
#define PM_H 164
#define PM_PAD 18.0
#define PM_GAP 10.0

enum pm_hover {
    PM_HOVER_NONE = -1,
    PM_HOVER_LOCK = 0,
    PM_HOVER_SUSPEND = 1,
    PM_HOVER_LOGOUT = 2,
    PM_HOVER_REBOOT = 3,
    PM_HOVER_POWEROFF = 4,
};

struct power_menu {
    struct panel panel;
    struct session_actions *sa;
    struct lock_screen *lock;
    PangoLayout *l_title;
    PangoLayout *l_label;
    int hover;
};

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

static void set_font(PangoLayout *l, const char *family, double size, PangoWeight w)
{
    PangoFontDescription *d = pango_font_description_new();
    pango_font_description_set_family(d, family ? family : "sans-serif");
    pango_font_description_set_size(d, (int)(size * PANGO_SCALE));
    pango_font_description_set_weight(d, w);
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

static void draw_text(cairo_t *cr, PangoLayout *l, const char *s, double x, double y)
{
    if (!s) return;
    pango_layout_set_text(l, s, -1);
    cairo_move_to(cr, x, y);
    pango_cairo_show_layout(cr, l);
}

static bool pm_click(struct panel *p, double x, double y)
{
    struct power_menu *pm = p->userdata;
    if (!pm) return true;

    double cw = PM_W - 2 * PM_PAD;
    double tile_w = (cw - PM_GAP * 4) / 5.0;
    double ty = PM_PAD + 34 + 14;
    for (int i = 0; i < 5; i++) {
        double bx = PM_PAD + i * (tile_w + PM_GAP);
        if (x >= bx && x < bx + tile_w && y >= ty && y < ty + 72) {
            switch (i) {
                case 0:
                    if (pm->lock) lock_screen_lock(pm->lock);
                    panel_hide(p);
                    return true;
                case 1:
                    if (pm->sa) session_actions_suspend(pm->sa);
                    panel_hide(p);
                    return true;
                case 2:
                    if (pm->sa) session_actions_logout(pm->sa);
                    panel_hide(p);
                    return true;
                case 3:
                    if (pm->sa) session_actions_reboot(pm->sa);
                    panel_hide(p);
                    return true;
                case 4:
                    if (pm->sa) session_actions_poweroff(pm->sa);
                    panel_hide(p);
                    return true;
            }
        }
    }
    /* click outside -> close */
    panel_hide(p);
    return true;
}

static void pm_motion(struct panel *p, double x, double y)
{
    struct power_menu *pm = p->userdata;
    int h = PM_HOVER_NONE;
    double cw = PM_W - 2 * PM_PAD;
    double tile_w = (cw - PM_GAP * 4) / 5.0;
    double ty = PM_PAD + 34 + 14;
    for (int i = 0; i < 5; i++) {
        double bx = PM_PAD + i * (tile_w + PM_GAP);
        if (x >= bx && x < bx + tile_w && y >= ty && y < ty + 72) {
            h = i;
            break;
        }
    }
    if (h != pm->hover) {
        pm->hover = h;
        panel_mark_dirty(p);
    }
}

static bool pm_key(struct panel *p, uint32_t keysym, uint32_t mods)
{
    (void)mods;
    if (keysym == XKB_KEY_Escape) {
        panel_hide(p);
        return true;
    }
    return false;
}

static void pm_draw(struct panel *p, cairo_t *cr, int w, int h)
{
    (void)h;
    struct power_menu *pm = p->userdata;

    if (!pm->l_title) {
        pm->l_title = pango_cairo_create_layout(cr);
        pm->l_label = pango_cairo_create_layout(cr);
    }
    set_font(pm->l_title, "sans-serif", 13, PANGO_WEIGHT_MEDIUM);
    set_font(pm->l_label, "sans-serif", 10, PANGO_WEIGHT_NORMAL);

    /* background */
    cairo_set_source_rgba(cr, 0.09, 0.10, 0.12, 0.98);
    cairo_paint(cr);

    /* subtle border */
    cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, 0.08);
    cairo_rectangle(cr, 0.5, 0.5, w - 1, PM_H - 1);
    cairo_set_line_width(cr, 1);
    cairo_stroke(cr);

    cairo_set_source_rgba(cr, 0.95, 0.96, 0.98, 1.0);
    draw_text(cr, pm->l_title, "Salir de sesión", PM_PAD, PM_PAD);

    struct { const char *g; const char *t; } items[5] = {
        {"🔒", "Bloquear"},
        {"⏾", "Suspender"},
        {"↪", "Cerrar"},
        {"↻", "Reiniciar"},
        {"⏻", "Apagar"},
    };

    double cw = w - 2 * PM_PAD;
    double tile_w = (cw - PM_GAP * 4) / 5.0;
    double ty = PM_PAD + 34;
    for (int i = 0; i < 5; i++) {
        double bx = PM_PAD + i * (tile_w + PM_GAP);
        bool hov = (pm->hover == i);
        rounded_rect(cr, bx, ty, tile_w, 72, 12);
        if (hov)
            cairo_set_source_rgba(cr, 0.40, 0.55, 1.0, 0.95);
        else
            cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, 0.08);
        cairo_fill(cr);
        double d = 34.0;
        double cx = bx + tile_w / 2;
        double cy = ty + 28;
        cairo_arc(cr, cx, cy, d / 2, 0, 2 * G_PI);
        cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, hov ? 1.0 : 0.9);
        cairo_fill(cr);
        cairo_set_source_rgba(cr, 0.12, 0.14, 0.18, 1.0);
        {
            PangoLayout *lg = pango_cairo_create_layout(cr);
            set_font(lg, "sans-serif", 14, PANGO_WEIGHT_MEDIUM);
            double gw = text_w(lg, items[i].g);
            draw_text(cr, lg, items[i].g, cx - gw / 2, cy - 9);
            g_object_unref(lg);
        }
        cairo_set_source_rgba(cr, 0.92, 0.94, 0.98, hov ? 1.0 : 0.9);
        double lw = text_w(pm->l_label, items[i].t);
        draw_text(cr, pm->l_label, items[i].t, cx - lw / 2, ty + 54);
    }
}

struct power_menu *power_menu_create(struct wayland_ctx *ctx)
{
    struct power_menu *pm = calloc(1, sizeof(*pm));
    if (!pm) return NULL;
    panel_init(&pm->panel, ctx);
    pm->hover = PM_HOVER_NONE;
    panel_set_callbacks(&pm->panel, pm_draw, pm_key, pm_click, pm_motion, pm);
    log_info("power menu created");
    return pm;
}

void power_menu_destroy(struct power_menu *pm)
{
    if (!pm) return;
    if (pm->l_title) g_object_unref(pm->l_title);
    if (pm->l_label) g_object_unref(pm->l_label);
    panel_fini(&pm->panel);
    free(pm);
}

void power_menu_set_actions(struct power_menu *pm, struct session_actions *sa,
                            struct lock_screen *lock)
{
    if (!pm) return;
    pm->sa = sa;
    pm->lock = lock;
}

void power_menu_show(struct power_menu *pm, struct output *out)
{
    if (!pm) return;
    if (panel_is_visible(&pm->panel)) {
        panel_hide(&pm->panel);
        return;
    }
    pm->hover = PM_HOVER_NONE;
    if (!panel_show_at(&pm->panel, out, PM_W, PM_H, PANEL_ANCHOR_CENTER))
        log_warn("power menu: show failed");
}

void power_menu_hide(struct power_menu *pm)
{
    if (!pm) return;
    panel_hide(&pm->panel);
}

bool power_menu_toggle(struct power_menu *pm, struct output *out)
{
    if (!pm) return false;
    if (panel_is_visible(&pm->panel)) {
        panel_hide(&pm->panel);
        return false;
    }
    pm->hover = PM_HOVER_NONE;
    if (!out) return panel_show(&pm->panel, NULL, PM_W, PM_H);
    return panel_show_at(&pm->panel, out, PM_W, PM_H, PANEL_ANCHOR_CENTER);
}

struct panel *power_menu_surface(struct power_menu *pm)
{
    return pm ? &pm->panel : NULL;
}
