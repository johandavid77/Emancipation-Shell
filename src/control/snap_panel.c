#define _GNU_SOURCE
#include "control/snap_panel.h"
#include "core/output.h"
#include "core/panel.h"
#include "config/config.h"
#include "compositors/niri_ipc.h"
#include "util/log.h"

#include <cairo.h>
#include <math.h>
#include <pango/pangocairo.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>
#include <xkbcommon/xkbcommon-keysyms.h>

#define SP_COLS 4
#define SP_ROWS 2
#define SP_ZONES (SP_COLS * SP_ROWS)
#define SP_CELL_W 54.0
#define SP_CELL_H 40.0
#define SP_GAP 8.0
#define SP_PAD 12.0
#define SP_TITLE 26.0

struct snap_panel {
    struct panel panel;
    const struct config *cfg;
    struct output *fallback_out;
    struct niri_ipc *niri;
    int selected;
    int hover;
    PangoLayout *l_title;
    PangoLayout *l_hint;
};

static const char *sp_hint(int zone)
{
    switch (zone) {
        case 0: return "Izquierda";
        case 1: return "Derecha";
        case 2: return "Arriba";
        case 3: return "Abajo";
        case 4: return "Sup. izq.";
        case 5: return "Sup. der.";
        case 6: return "Inf. izq.";
        default: return "Inf. der.";
    }
}

static void sp_round(cairo_t *cr, double x, double y, double w, double h, double r)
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

static void sp_font(PangoLayout *l, const char *family, double px, PangoWeight weight)
{
    PangoFontDescription *d = pango_font_description_new();
    pango_font_description_set_family(d, (family && family[0]) ? family : "sans-serif");
    pango_font_description_set_absolute_size(d, px * PANGO_SCALE);
    pango_font_description_set_weight(d, weight);
    pango_layout_set_font_description(l, d);
    pango_font_description_free(d);
}

static void sp_cell_rect(const struct snap_panel *sp, int idx,
                         double *x, double *y, double *w, double *h)
{
    double scale = (sp->cfg && sp->cfg->bar.scale > 0) ? sp->cfg->bar.scale / 100.0 : 1.0;
    double pad = SP_PAD * scale, gap = SP_GAP * scale;
    double cw = SP_CELL_W * scale, ch = SP_CELL_H * scale;
    double top = pad + SP_TITLE * scale;
    int col = idx % SP_COLS, row = idx / SP_COLS;
    *x = pad + col * (cw + gap);
    *y = top + row * (ch + gap);
    *w = cw;
    *h = ch;
}

static int sp_item_at(struct snap_panel *sp, double x, double y)
{
    for (int i = 0; i < SP_ZONES; i++) {
        double cx, cy, cw, ch;
        sp_cell_rect(sp, i, &cx, &cy, &cw, &ch);
        if (x >= cx && x < cx + cw && y >= cy && y < cy + ch) return i;
    }
    return -1;
}

static void sp_spawn(const char *cmd)
{
    if (!cmd || !*cmd) return;
    pid_t pid = fork();
    if (pid == 0) {
        setsid();
        execl("/bin/sh", "sh", "-c", cmd, (char *)NULL);
        _exit(1);
    } else if (pid > 0) {
        waitpid(pid, NULL, WNOHANG);
    }
}

static bool sp_apply_niri(struct niri_ipc *niri, int zone)
{
    if (!niri_ipc_available(niri)) return false;
    if (zone < 0 || zone >= SP_ZONES) return false;

    /* niri is column based: size the window to the requested proportion first,
     * then move it to the matching edge. Halves use 1.0 on the other axis. */
    bool half_w = (zone == 0 || zone == 1 || zone >= 4);
    bool half_h = (zone >= 2);
    bool ok = niri_ipc_action_args(niri, "SetWindowWidth",
                         half_w ? "{\"width\":{\"SetProportion\":0.5}}"
                                : "{\"width\":{\"SetProportion\":1.0}}");
    ok = niri_ipc_action_args(niri, "SetWindowHeight",
                         half_h ? "{\"height\":{\"SetProportion\":0.5}}"
                                : "{\"height\":{\"SetProportion\":1.0}}") || ok;
    switch (zone) {
        case 0: case 4: case 6:
            ok = niri_ipc_action(niri, "MoveWindowToLeft") || ok;
            break;
        case 1: case 5: case 7:
            ok = niri_ipc_action(niri, "MoveWindowToRight") || ok;
            break;
        default:
            break;
    }
    if (zone == 2 || zone == 4 || zone == 5)
        ok = niri_ipc_action(niri, "MoveWindowUp") || ok;
    if (zone == 3 || zone == 6 || zone == 7)
        ok = niri_ipc_action(niri, "MoveWindowDown") || ok;
    /* Si niri estaba "disponible" pero no respondió, dejamos caer a sway. */
    return ok;
}

static void sp_apply_sway(int zone)
{
    static const char *cmd[SP_ZONES] = {
        "move left; resize set 50 ppt 100 ppt",
        "move right; resize set 50 ppt 100 ppt",
        "move up; resize set 100 ppt 50 ppt",
        "move down; resize set 100 ppt 50 ppt",
        "move left; move up; resize set 50 ppt 50 ppt",
        "move right; move up; resize set 50 ppt 50 ppt",
        "move left; move down; resize set 50 ppt 50 ppt",
        "move right; move down; resize set 50 ppt 50 ppt",
    };
    if (zone < 0 || zone >= SP_ZONES) return;
    char line[256];
    snprintf(line, sizeof(line), "swaymsg '%s'", cmd[zone]);
    sp_spawn(line);
}

static void sp_apply(struct snap_panel *sp, int zone)
{
    if (zone < 0 || zone >= SP_ZONES) return;
    if (!sp_apply_niri(sp->niri, zone)) sp_apply_sway(zone);
    log_info("snap: zone %d (%s)", zone, sp_hint(zone));
}

static void sp_activate(struct snap_panel *sp, int idx)
{
    if (idx < 0 || idx >= SP_ZONES) return;
    panel_hide(&sp->panel);
    sp_apply(sp, idx);
}

static bool sp_click(struct panel *p, double x, double y)
{
    struct snap_panel *sp = p->userdata;
    if (!sp) return true;
    int idx = sp_item_at(sp, x, y);
    if (idx >= 0) {
        sp->selected = idx;
        sp_activate(sp, idx);
    }
    return true;
}

static void sp_motion(struct panel *p, double x, double y)
{
    struct snap_panel *sp = p->userdata;
    if (!sp) return;
    int idx = sp_item_at(sp, x, y);
    if (idx != sp->hover) {
        sp->hover = idx;
        panel_mark_dirty(p);
    }
}

static bool sp_key(struct panel *p, uint32_t keysym, uint32_t mods)
{
    (void)mods;
    struct snap_panel *sp = p->userdata;
    if (!sp) return false;
    if (keysym == XKB_KEY_Escape) {
        panel_hide(p);
        return true;
    }
    if (keysym == XKB_KEY_Left) {
        if (sp->selected % SP_COLS > 0) sp->selected--;
        panel_mark_dirty(p);
        return true;
    }
    if (keysym == XKB_KEY_Right) {
        if (sp->selected % SP_COLS < SP_COLS - 1 && sp->selected + 1 < SP_ZONES) sp->selected++;
        panel_mark_dirty(p);
        return true;
    }
    if (keysym == XKB_KEY_Up) {
        if (sp->selected >= SP_COLS) sp->selected -= SP_COLS;
        panel_mark_dirty(p);
        return true;
    }
    if (keysym == XKB_KEY_Down) {
        if (sp->selected + SP_COLS < SP_ZONES) sp->selected += SP_COLS;
        panel_mark_dirty(p);
        return true;
    }
    if (keysym == XKB_KEY_Return || keysym == XKB_KEY_KP_Enter) {
        sp_activate(sp, sp->selected);
        return true;
    }
    return false;
}

/* Draw the window-zone mini map: a rounded rect with the snapped half or
 * quadrant filled with the accent colour. */
static void sp_draw_zone(cairo_t *cr, const struct theme_config *th, int idx,
                         double x, double y, double w, double h, bool on)
{
    double inset = 4.0;
    double ix = x + inset, iy = y + inset;
    double iw = w - 2 * inset, ih = h - 2 * inset;
    if (on) {
        cairo_set_source_rgba(cr, th->surface_variant.r, th->surface_variant.g,
                              th->surface_variant.b, 0.65);
        sp_round(cr, x, y, w, h, 6.0);
        cairo_fill(cr);
    }
    cairo_set_source_rgba(cr, th->on_surface_variant.r, th->on_surface_variant.g,
                          th->on_surface_variant.b, 0.7);
    cairo_set_line_width(cr, 1.2);
    sp_round(cr, ix, iy, iw, ih, 3.0);
    cairo_stroke(cr);

    double fw = (idx == 0 || idx == 1 || idx >= 4) ? iw / 2.0 : iw;
    double fh;
    if (idx >= 4) fh = ih / 2.0;
    else if (idx == 2 || idx == 3) fh = ih / 2.0;
    else fh = ih;
    double fx = ix;
    double fy = iy;
    if (idx == 1 || idx == 5 || idx == 7) fx = ix + iw / 2.0;
    if (idx == 2) fy = iy;
    if (idx == 3) fy = iy + ih / 2.0;
    if (idx == 6 || idx == 7) fy = iy + ih / 2.0;

    cairo_set_source_rgba(cr, th->primary.r, th->primary.g, th->primary.b, 0.9);
    sp_round(cr, fx, fy, fw, fh, 2.5);
    cairo_fill(cr);
}

static void sp_draw(struct panel *p, cairo_t *cr, int w, int h)
{
    struct snap_panel *sp = p->userdata;
    if (!sp) return;
    struct config def;
    const struct config *cfg = sp->cfg ? sp->cfg : (config_defaults(&def), &def);
    const struct theme_config *th = &cfg->theme;
    double scale = cfg->bar.scale > 0 ? cfg->bar.scale / 100.0 : 1.0;
    const char *family = cfg->font.family[0] ? cfg->font.family : "sans-serif";

    if (!sp->l_title) sp->l_title = pango_cairo_create_layout(cr);

    cairo_save(cr);
    cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
    cairo_set_source_rgba(cr, 0, 0, 0, 0);
    cairo_paint(cr);
    cairo_restore(cr);

    double bg_a = cfg->bar.glass / 100.0;
    if (bg_a < 0.9) bg_a = 0.9;
    cairo_set_source_rgba(cr, th->panel_background.r, th->panel_background.g,
                          th->panel_background.b, bg_a);
    sp_round(cr, 0.5, 0.5, w - 1, h - 1, 12.0 * scale);
    cairo_fill(cr);

    sp_font(sp->l_title, family, 12 * scale, PANGO_WEIGHT_BOLD);
    pango_layout_set_text(sp->l_title, "Distribuir ventana", -1);
    cairo_set_source_rgba(cr, th->foreground.r, th->foreground.g, th->foreground.b, 1.0);
    cairo_move_to(cr, SP_PAD * scale, SP_PAD * scale);
    pango_cairo_show_layout(cr, sp->l_title);

    for (int i = 0; i < SP_ZONES; i++) {
        double cx, cy, cw, ch;
        sp_cell_rect(sp, i, &cx, &cy, &cw, &ch);
        bool on = (i == sp->selected || i == sp->hover);
        sp_draw_zone(cr, th, i, cx, cy, cw, ch, on);
    }
    (void)h;
}

struct snap_panel *snap_panel_create(struct wayland_ctx *ctx, const struct config **cfg,
                                     struct output *out)
{
    struct snap_panel *sp = calloc(1, sizeof(*sp));
    if (!sp) return NULL;
    sp->cfg = cfg ? *cfg : NULL;
    sp->fallback_out = out;
    sp->hover = -1;
    panel_init(&sp->panel, ctx);
    panel_set_callbacks(&sp->panel, sp_draw, sp_key, sp_click, sp_motion, sp);
    log_info("snap panel created");
    return sp;
}

void snap_panel_destroy(struct snap_panel *sp)
{
    if (!sp) return;
    if (sp->l_title) g_object_unref(sp->l_title);
    if (sp->l_hint) g_object_unref(sp->l_hint);
    panel_fini(&sp->panel);
    free(sp);
}

struct panel *snap_panel_surface(struct snap_panel *sp)
{
    return sp ? &sp->panel : NULL;
}

void snap_panel_set_niri(struct snap_panel *sp, struct niri_ipc *niri)
{
    if (sp) sp->niri = niri;
}

void snap_panel_show(struct snap_panel *sp, struct output *out)
{
    if (!sp) return;
    if (!out) out = sp->fallback_out;
    double scale = (sp->cfg && sp->cfg->bar.scale > 0) ? sp->cfg->bar.scale / 100.0 : 1.0;
    int w = (int)lround(SP_PAD * 2 + SP_COLS * SP_CELL_W * scale + (SP_COLS - 1) * SP_GAP * scale);
    int h = (int)lround(SP_PAD * 2 + SP_TITLE * scale + SP_ROWS * SP_CELL_H * scale +
                        (SP_ROWS - 1) * SP_GAP * scale);
    if (out && out->w > 0 && w > out->w - 40) w = out->w - 40;
    if (w < 200) w = 200;
    sp->selected = 0;
    sp->hover = -1;
    if (!panel_show_at(&sp->panel, out, w, h, PANEL_ANCHOR_CENTER))
        log_warn("snap panel: show failed");
}

void snap_panel_hide(struct snap_panel *sp)
{
    if (sp) panel_hide(&sp->panel);
}

void snap_panel_toggle_proxy(void *userdata)
{
    struct snap_panel *sp = userdata;
    if (!sp) return;
    if (panel_is_visible(&sp->panel)) {
        panel_hide(&sp->panel);
        return;
    }
    snap_panel_show(sp, sp->panel.out ? sp->panel.out : sp->fallback_out);
}
