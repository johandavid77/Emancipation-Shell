#define _GNU_SOURCE
#include "control/sidebar.h"
#include "core/output.h"
#include "core/panel.h"
#include "config/config.h"
#include "bar/sysinfo.h"
#include "bar/backends.h"
#include "launcher/desktop.h"
#include "launcher/icons.h"
#include "compositors/niri_ipc.h"
#include "util/log.h"

#include <cairo.h>
#include <math.h>
#include <pango/pangocairo.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>
#include <sys/wait.h>
#include <xkbcommon/xkbcommon-keysyms.h>

#define SB_W 420.0
#define SB_PAD 12.0
#define SB_HEADER 32.0
#define SB_TABS 30.0
#define SB_SEARCH 32.0
#define SB_ROW 40.0
#define SB_SMALL_ROW 34.0
#define SB_ICON_CACHE 128
#define SB_MAX_ZONES 320
#define SB_MAX_ROWS 1024

enum sb_tab { SB_TAB_APPS = 0, SB_TAB_SYSTEM, SB_TAB_DOCK, SB_TAB_MAX };

enum sb_zone_kind {
    ZONE_NONE = 0,
    ZONE_TAB,
    ZONE_SEARCH,
    ZONE_APP,
    ZONE_APP_PIN,
    ZONE_ACTION,
    ZONE_TOGGLE,
    ZONE_STEP,
    ZONE_PIN_REMOVE,
    ZONE_PIN_MOVE,
    ZONE_ADD,
};

struct sb_zone {
    double x0, y0, x1, y1;
    int kind;
    int id;
    int arg;
    char s[96];
};

struct sb_icon {
    char name[96];
    int px;
    cairo_surface_t *surf;
};

struct sidebar {
    struct panel panel;
    const struct config *cfg;
    struct output *fallback_out;
    struct desktop_db db;
    const struct sysinfo_state *sys;
    const struct backends_state *bk;
    struct niri_ipc *niri;
    sidebar_action_fn action;
    void *action_ud;

    int tab;
    char query[160];
    int scroll;
    int hover_kind;
    int hover_id;

    char pinned[DOCK_MAX_PINNED][DOCK_PINNED_NAME];
    int n_pinned;

    int rows[SB_MAX_ROWS];
    int n_rows;

    struct sb_zone zones[SB_MAX_ZONES];
    int n_zones;

    struct sb_icon icons[SB_ICON_CACHE];
    int n_icons;
};

static const char *sb_tab_name(int t)
{
    switch (t) {
        case SB_TAB_APPS: return "Apps";
        case SB_TAB_SYSTEM: return "Sistema";
        default: return "Dock";
    }
}

static const char *SB_ACTION_IDS[] = {
    "overview", "settings", "network", "bluetooth", "power", "keybinds", "launcher",
};
static const char *SB_ACTION_LABELS[] = {
    "Ventanas", "Ajustes", "Red", "Bluetooth", "Energía", "Atajos", "Lanzador",
};
static const char *SB_ACTION_GLYPHS[] = {
    "\xE2\x96\xA6", "\xE2\x9A\x99", "\xE2\x87\x84", "\xE2\x9C\xB5",
    "\xE2\x8F\xBB", "\xE2\x8C\xA8", ">",
};
#define SB_N_ACTIONS ((int)(sizeof(SB_ACTION_IDS) / sizeof(SB_ACTION_IDS[0])))

/* ---- small helpers ------------------------------------------------------ */

static void sb_round(cairo_t *cr, double x, double y, double w, double h, double r)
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

static void sb_font(PangoLayout *l, const char *family, double px, PangoWeight weight)
{
    PangoFontDescription *d = pango_font_description_new();
    pango_font_description_set_family(d, (family && family[0]) ? family : "sans-serif");
    pango_font_description_set_absolute_size(d, px * PANGO_SCALE);
    pango_font_description_set_weight(d, weight);
    pango_layout_set_font_description(l, d);
    pango_font_description_free(d);
}

static double sb_measure(PangoLayout *l, const char *family, double px, PangoWeight weight,
                         const char *s)
{
    sb_font(l, family, px, weight);
    pango_layout_set_text(l, s ? s : "", -1);
    int w = 0, h = 0;
    pango_layout_get_pixel_size(l, &w, &h);
    (void)h;
    return w;
}

static void sb_text(cairo_t *cr, PangoLayout *l, const char *family, double px,
                    PangoWeight weight, const char *s, double x, double y,
                    struct color_rgba col, double maxw)
{
    if (!s) s = "";
    sb_font(l, family, px, weight);
    pango_layout_set_text(l, s, -1);
    pango_layout_set_single_paragraph_mode(l, TRUE);
    if (maxw > 0) {
        pango_layout_set_width(l, (int)(maxw * PANGO_SCALE));
        pango_layout_set_ellipsize(l, PANGO_ELLIPSIZE_END);
    } else {
        pango_layout_set_width(l, -1);
        pango_layout_set_ellipsize(l, PANGO_ELLIPSIZE_NONE);
    }
    cairo_set_source_rgba(cr, col.r, col.g, col.b, col.a);
    cairo_move_to(cr, x, y);
    pango_cairo_show_layout(cr, l);
}

static double sb_text_height(PangoLayout *l, const char *family, double px, PangoWeight weight,
                             const char *s)
{
    sb_font(l, family, px, weight);
    pango_layout_set_text(l, s ? s : "", -1);
    int w = 0, h = 0;
    pango_layout_get_pixel_size(l, &w, &h);
    (void)w;
    return h;
}

/* Draw text vertically centred inside [y, y+h]. */
static void sb_text_row(cairo_t *cr, PangoLayout *l, const char *family, double px,
                        PangoWeight weight, const char *s, double x, double y, double h,
                        struct color_rgba col, double maxw)
{
    double th = sb_text_height(l, family, px, weight, s);
    sb_text(cr, l, family, px, weight, s, x, y + (h - th) / 2.0, col, maxw);
}

static void sb_zone(struct sidebar *sb, double x, double y, double w, double h,
                    int kind, int id, int arg, const char *s)
{
    if (sb->n_zones >= SB_MAX_ZONES) return;
    struct sb_zone *z = &sb->zones[sb->n_zones++];
    z->x0 = x;
    z->y0 = y;
    z->x1 = x + w;
    z->y1 = y + h;
    z->kind = kind;
    z->id = id;
    z->arg = arg;
    z->s[0] = '\0';
    if (s) snprintf(z->s, sizeof(z->s), "%s", s);
}

static struct sb_zone *sb_zone_at(struct sidebar *sb, double x, double y)
{
    for (int i = sb->n_zones - 1; i >= 0; i--) {
        struct sb_zone *z = &sb->zones[i];
        if (x >= z->x0 && x < z->x1 && y >= z->y0 && y < z->y1) return z;
    }
    return NULL;
}

static void sb_spawn(const char *cmd)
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

/* ---- pinned list -------------------------------------------------------- */

static void sb_pin_copy(char *dst, const char *src)
{
    size_t n = src ? strlen(src) : 0;
    if (n >= DOCK_PINNED_NAME) n = DOCK_PINNED_NAME - 1;
    if (n) memcpy(dst, src, n);
    dst[n] = '\0';
}

static int sb_pinned_index(struct sidebar *sb, const char *id)
{
    if (!id) return -1;
    char base[128];
    snprintf(base, sizeof(base), "%s", id);
    char *dot = strrchr(base, '.');
    if (dot && strcmp(dot, ".desktop") == 0) *dot = '\0';
    for (int i = 0; i < sb->n_pinned; i++) {
        char pb[128];
        snprintf(pb, sizeof(pb), "%s", sb->pinned[i]);
        char *pd = strrchr(pb, '.');
        if (pd && strcmp(pd, ".desktop") == 0) *pd = '\0';
        if (strcasecmp(pb, base) == 0) return i;
    }
    return -1;
}

static void sb_write_pinned(struct sidebar *sb)
{
    const char *ptrs[DOCK_MAX_PINNED];
    for (int i = 0; i < sb->n_pinned; i++) ptrs[i] = sb->pinned[i];
    if (!config_write_dock_pinned(ptrs, sb->n_pinned))
        log_warn("sidebar: could not persist dock pins");
}

static void sb_sync_pinned(struct sidebar *sb)
{
    sb->n_pinned = 0;
    if (!sb->cfg) return;
    sb->n_pinned = sb->cfg->dock.n_pinned;
    if (sb->n_pinned > DOCK_MAX_PINNED) sb->n_pinned = DOCK_MAX_PINNED;
    for (int i = 0; i < sb->n_pinned; i++)
        sb_pin_copy(sb->pinned[i], sb->cfg->dock.pinned[i]);
}

static void sb_toggle_pin(struct sidebar *sb, const char *id)
{
    if (!id || !*id) return;
    int idx = sb_pinned_index(sb, id);
    if (idx >= 0) {
        for (int i = idx; i < sb->n_pinned - 1; i++)
            sb_pin_copy(sb->pinned[i], sb->pinned[i + 1]);
        sb->n_pinned--;
    } else if (sb->n_pinned < DOCK_MAX_PINNED) {
        sb_pin_copy(sb->pinned[sb->n_pinned], id);
        sb->n_pinned++;
    }
    sb_write_pinned(sb);
}

static void sb_remove_pin(struct sidebar *sb, int idx)
{
    if (idx < 0 || idx >= sb->n_pinned) return;
    for (int i = idx; i < sb->n_pinned - 1; i++)
        sb_pin_copy(sb->pinned[i], sb->pinned[i + 1]);
    sb->n_pinned--;
    sb_write_pinned(sb);
}

static void sb_move_pin(struct sidebar *sb, int idx, int delta)
{
    int j = idx + delta;
    if (idx < 0 || idx >= sb->n_pinned || j < 0 || j >= sb->n_pinned) return;
    char tmp[DOCK_PINNED_NAME];
    sb_pin_copy(tmp, sb->pinned[idx]);
    sb_pin_copy(sb->pinned[idx], sb->pinned[j]);
    sb_pin_copy(sb->pinned[j], tmp);
    sb_write_pinned(sb);
}

/* ---- application list --------------------------------------------------- */

static const struct desktop_db *g_sb_sort_db;
static int sb_cmp_rows(const void *a, const void *b)
{
    int ia = *(const int *)a, ib = *(const int *)b;
    if (!g_sb_sort_db) return 0;
    return strcasecmp(g_sb_sort_db->entries[ia].name, g_sb_sort_db->entries[ib].name);
}

static bool sb_entry_matches(const struct desktop_entry *e, const char *q)
{
    if (!q || !q[0]) return true;
    if (strcasestr(e->name, q)) return true;
    if (e->generic_name[0] && strcasestr(e->generic_name, q)) return true;
    if (e->id[0] && strcasestr(e->id, q)) return true;
    return false;
}

static void sb_refresh_rows(struct sidebar *sb)
{
    sb->n_rows = 0;
    for (int i = 0; i < sb->db.count && sb->n_rows < SB_MAX_ROWS; i++) {
        const struct desktop_entry *e = &sb->db.entries[i];
        if (e->no_display || e->hidden || !e->name[0]) continue;
        if (!sb_entry_matches(e, sb->query)) continue;
        sb->rows[sb->n_rows++] = i;
    }
    g_sb_sort_db = &sb->db;
    qsort(sb->rows, (size_t)sb->n_rows, sizeof(int), sb_cmp_rows);
    g_sb_sort_db = NULL;
    int max_scroll = sb->n_rows > 0 ? sb->n_rows - 1 : 0;
    if (sb->scroll > max_scroll) sb->scroll = max_scroll;
    if (sb->scroll < 0) sb->scroll = 0;
}

/* ---- icon cache --------------------------------------------------------- */

static cairo_surface_t *sb_icon(struct sidebar *sb, const char *name, int px)
{
    if (!name || !name[0] || px <= 0) return NULL;
    for (int i = 0; i < sb->n_icons; i++) {
        if (sb->icons[i].px == px && strcmp(sb->icons[i].name, name) == 0)
            return sb->icons[i].surf;
    }
    cairo_surface_t *s = icon_load_surface(name, px);
    if (!s) return NULL;
    if (sb->n_icons < SB_ICON_CACHE) {
        struct sb_icon *ic = &sb->icons[sb->n_icons++];
        snprintf(ic->name, sizeof(ic->name), "%s", name);
        ic->px = px;
        ic->surf = s;
    }
    return s;
}

/* ---- configuration actions --------------------------------------------- */

static void sb_dock_toggle(struct sidebar *sb, int id)
{
    if (!sb->cfg) return;
    if (id == 0) config_write_dock_enabled(!sb->cfg->dock.enabled);
    else if (id == 1) config_write_dock_autohide(!sb->cfg->dock.autohide);
}

static void sb_dock_step(struct sidebar *sb, int id, int delta)
{
    if (!sb->cfg) return;
    if (id == 0) config_write_dock_height(sb->cfg->dock.height + delta * 4);
    else if (id == 1) config_write_dock_icon_size(sb->cfg->dock.icon_size + delta * 4);
}

static void sb_activate(struct sidebar *sb, struct sb_zone *z)
{
    if (!z) return;
    switch (z->kind) {
        case ZONE_TAB:
            sb->tab = z->id;
            sb->scroll = 0;
            panel_mark_dirty(&sb->panel);
            break;
        case ZONE_SEARCH:
            break;
        case ZONE_APP:
            if (z->id >= 0 && z->id < sb->db.count) {
                const struct desktop_entry *e = &sb->db.entries[z->id];
                sb_spawn(e->exec);
                log_info("sidebar: launch %s", e->id);
                sidebar_hide(sb);
            }
            break;
        case ZONE_APP_PIN:
            if (z->id >= 0 && z->id < sb->db.count)
                sb_toggle_pin(sb, sb->db.entries[z->id].id);
            panel_mark_dirty(&sb->panel);
            break;
        case ZONE_ADD:
            if (z->id >= 0 && z->id < sb->db.count)
                sb_toggle_pin(sb, sb->db.entries[z->id].id);
            panel_mark_dirty(&sb->panel);
            break;
        case ZONE_ACTION:
            sidebar_hide(sb);
            if (sb->action) sb->action(sb->action_ud, z->s);
            break;
        case ZONE_TOGGLE:
            sb_dock_toggle(sb, z->id);
            panel_mark_dirty(&sb->panel);
            break;
        case ZONE_STEP:
            sb_dock_step(sb, z->id, z->arg);
            panel_mark_dirty(&sb->panel);
            break;
        case ZONE_PIN_REMOVE:
            sb_remove_pin(sb, z->id);
            panel_mark_dirty(&sb->panel);
            break;
        case ZONE_PIN_MOVE:
            sb_move_pin(sb, z->id, z->arg);
            panel_mark_dirty(&sb->panel);
            break;
        default:
            break;
    }
}

/* ---- panel callbacks ---------------------------------------------------- */

static bool sb_click(struct panel *p, double x, double y)
{
    struct sidebar *sb = p->userdata;
    if (!sb) return true;
    struct sb_zone *z = sb_zone_at(sb, x, y);
    if (z) sb_activate(sb, z);
    return true;
}

static void sb_motion(struct panel *p, double x, double y)
{
    struct sidebar *sb = p->userdata;
    if (!sb) return;
    struct sb_zone *z = sb_zone_at(sb, x, y);
    int k = z ? z->kind : ZONE_NONE;
    int id = z ? z->id : -1;
    if (k != sb->hover_kind || id != sb->hover_id) {
        sb->hover_kind = k;
        sb->hover_id = id;
        panel_mark_dirty(p);
    }
}

static void sb_scroll_cb(struct panel *p, double x, double y, int dir)
{
    (void)x; (void)y;
    struct sidebar *sb = p->userdata;
    if (!sb) return;
    if (sb->tab == SB_TAB_APPS) {
        sb->scroll -= dir * 2;
        if (sb->scroll < 0) sb->scroll = 0;
        if (sb->n_rows > 0 && sb->scroll > sb->n_rows - 1) sb->scroll = sb->n_rows - 1;
        panel_mark_dirty(p);
    }
}

static bool sb_key(struct panel *p, uint32_t keysym, uint32_t mods)
{
    (void)mods;
    struct sidebar *sb = p->userdata;
    if (!sb) return false;
    switch (keysym) {
        case XKB_KEY_Escape:
            sidebar_hide(sb);
            return true;
        case XKB_KEY_Tab:
            sb->tab = (sb->tab + 1) % SB_TAB_MAX;
            sb->scroll = 0;
            panel_mark_dirty(p);
            return true;
        case XKB_KEY_BackSpace: {
            size_t n = strlen(sb->query);
            if (n) {
                sb->query[n - 1] = '\0';
                sb_refresh_rows(sb);
                panel_mark_dirty(p);
            }
            return true;
        }
        case XKB_KEY_Delete:
            sb->query[0] = '\0';
            sb_refresh_rows(sb);
            panel_mark_dirty(p);
            return true;
        case XKB_KEY_Return:
        case XKB_KEY_KP_Enter:
            if (sb->tab == SB_TAB_APPS && sb->n_rows > 0 && sb->rows[sb->scroll] < sb->db.count) {
                const struct desktop_entry *e = &sb->db.entries[sb->rows[sb->scroll]];
                sb_spawn(e->exec);
                sidebar_hide(sb);
            }
            return true;
        default:
            break;
    }
    if (keysym >= 0x20 && keysym <= 0x7e) {
        size_t n = strlen(sb->query);
        if (n + 2 < sizeof(sb->query)) {
            sb->query[n] = (char)keysym;
            sb->query[n + 1] = '\0';
            sb_refresh_rows(sb);
            panel_mark_dirty(p);
        }
        return true;
    }
    return false;
}

/* ---- drawing ------------------------------------------------------------ */

static void sb_switch(cairo_t *cr, const struct theme_config *th, double x, double y,
                      bool on, double sc)
{
    double w = 34 * sc, h = 18 * sc, r = h / 2;
    if (on) cairo_set_source_rgba(cr, th->primary.r, th->primary.g, th->primary.b, 1.0);
    else cairo_set_source_rgba(cr, th->surface_variant.r, th->surface_variant.g,
                               th->surface_variant.b, 0.9);
    sb_round(cr, x, y, w, h, r);
    cairo_fill(cr);
    double knob = h - 4 * sc;
    double kx = on ? x + w - knob - 2 * sc : x + 2 * sc;
    cairo_set_source_rgba(cr, th->foreground.r, th->foreground.g, th->foreground.b, 1.0);
    cairo_arc(cr, kx + knob / 2, y + h / 2, knob / 2, 0, 2 * G_PI);
    cairo_fill(cr);
}

static void sb_bar(cairo_t *cr, const struct theme_config *th, double x, double y,
                   double w, double h, int pct)
{
    cairo_set_source_rgba(cr, th->surface_variant.r, th->surface_variant.g,
                          th->surface_variant.b, 0.9);
    sb_round(cr, x, y, w, h, h / 2);
    cairo_fill(cr);
    if (pct >= 0) {
        double fill = w * (pct > 100 ? 100 : pct) / 100.0;
        if (fill < h) fill = h;
        cairo_set_source_rgba(cr, th->primary.r, th->primary.g, th->primary.b, 1.0);
        sb_round(cr, x, y, fill, h, h / 2);
        cairo_fill(cr);
    }
}

static void sb_draw_apps(struct sidebar *sb, cairo_t *cr, PangoLayout *body, PangoLayout *small,
                         const struct theme_config *th, const char *family, double sc,
                         int w, int h, double cy)
{
    double pad = SB_PAD * sc;
    double sx = pad, sy = cy, sw = w - 2 * pad, sh = SB_SEARCH * sc;
    cairo_set_source_rgba(cr, th->surface_variant.r, th->surface_variant.g,
                          th->surface_variant.b, 0.35);
    sb_round(cr, sx, sy, sw, sh, 6 * sc);
    cairo_fill(cr);
    const char *shown = sb->query[0] ? sb->query : "Buscar aplicaciones…";
    struct color_rgba qc = sb->query[0] ? th->foreground : th->on_surface_variant;
    sb_text_row(cr, small, family, 12 * sc, PANGO_WEIGHT_NORMAL, shown,
                sx + 10 * sc, sy, sh, qc, sw - 20 * sc);
    sb_zone(sb, sx, sy, sw, sh, ZONE_SEARCH, 0, 0, NULL);

    double list_y = sy + sh + 8 * sc;
    double row_h = SB_ROW * sc;
    int fit = (int)((h - list_y - pad) / row_h);
    if (fit < 1) fit = 1;
    if (sb->n_rows > fit && sb->scroll > sb->n_rows - fit) sb->scroll = sb->n_rows - fit;
    if (sb->scroll < 0) sb->scroll = 0;

    if (sb->n_rows == 0) {
        sb_text_row(cr, small, family, 12 * sc, PANGO_WEIGHT_NORMAL, "Sin resultados",
                    sx + 4, list_y, row_h, th->on_surface_variant, sw);
        return;
    }

    double icon_px = 24 * sc;
    for (int i = 0; i < fit; i++) {
        int ridx = sb->scroll + i;
        if (ridx >= sb->n_rows) break;
        int ei = sb->rows[ridx];
        if (ei < 0 || ei >= sb->db.count) continue;
        const struct desktop_entry *e = &sb->db.entries[ei];
        double ry = list_y + i * row_h;
        bool hov = (sb->hover_kind == ZONE_APP && sb->hover_id == ei) ||
                   (sb->hover_kind == ZONE_APP_PIN && sb->hover_id == ei);
        if (hov) {
            cairo_set_source_rgba(cr, th->surface_variant.r, th->surface_variant.g,
                                  th->surface_variant.b, 0.4);
            sb_round(cr, pad, ry, w - 2 * pad, row_h - 2 * sc, 8 * sc);
            cairo_fill(cr);
        }
        double ix = pad + 6 * sc, iy = ry + (row_h - icon_px) / 2.0;
        cairo_surface_t *icon = sb_icon(sb, e->icon, (int)lround(icon_px));
        if (icon) {
            cairo_set_source_surface(cr, icon, ix, iy);
            cairo_paint(cr);
        } else {
            cairo_set_source_rgba(cr, th->surface_variant.r, th->surface_variant.g,
                                  th->surface_variant.b, 0.9);
            sb_round(cr, ix, iy, icon_px, icon_px, 6 * sc);
            cairo_fill(cr);
            char letter[2] = { e->name[0] ? e->name[0] : '?', 0 };
            struct color_rgba fc = th->foreground;
            sb_text_row(cr, small, family, 12 * sc, PANGO_WEIGHT_BOLD, letter,
                        ix, iy, icon_px, fc, icon_px);
        }
        double tx = ix + icon_px + 10 * sc;
        double maxw = w - tx - pad - 44 * sc;
        sb_text_row(cr, body, family, 12.5 * sc, PANGO_WEIGHT_NORMAL, e->name,
                    tx, ry, row_h, th->foreground, maxw);
        bool pinned = sb_pinned_index(sb, e->id) >= 0;
        const char *star = pinned ? "\xE2\x98\x85" : "\xE2\x98\x86"; /* ★ / ☆ */
        struct color_rgba sc_col = pinned ? th->primary : th->on_surface_variant;
        sb_text_row(cr, body, family, 14 * sc, PANGO_WEIGHT_NORMAL, star,
                    w - pad - 30 * sc, ry, row_h, sc_col, 0);
        sb_zone(sb, pad, ry, w - 2 * pad, row_h - 2 * sc, ZONE_APP, ei, 0, NULL);
        sb_zone(sb, w - pad - 34 * sc, ry, 34 * sc, row_h - 2 * sc, ZONE_APP_PIN, ei, 0, NULL);
    }
}

static void sb_draw_system(struct sidebar *sb, cairo_t *cr, PangoLayout *body, PangoLayout *small,
                           const struct theme_config *th, const char *family, double sc,
                           int w, int h, double cy)
{
    double pad = SB_PAD * sc;
    double iw = w - 2 * pad;
    double y = cy;
    double row_h = 34 * sc;

    struct { const char *label; int pct; char val[24]; } m[4];
    m[0].label = "CPU";
    m[0].pct = sb->sys ? sb->sys->cpu_pct : -1;
    if (m[0].pct < 0) snprintf(m[0].val, sizeof(m[0].val), "--");
    else snprintf(m[0].val, sizeof(m[0].val), "%d %%", m[0].pct);
    m[1].label = "RAM";
    m[1].pct = sb->sys ? sb->sys->ram_pct : -1;
    if (m[1].pct < 0) snprintf(m[1].val, sizeof(m[1].val), "--");
    else snprintf(m[1].val, sizeof(m[1].val), "%d %%", m[1].pct);
    m[2].label = "Temperatura";
    m[2].pct = -1;
    if (sb->sys && sb->sys->temp_c >= 0)
        snprintf(m[2].val, sizeof(m[2].val), "%d °C", sb->sys->temp_c);
    else snprintf(m[2].val, sizeof(m[2].val), "--");
    m[3].label = "Batería";
    m[3].pct = sb->sys ? sb->sys->bat_pct : -1;
    if (m[3].pct < 0) snprintf(m[3].val, sizeof(m[3].val), "--");
    else snprintf(m[3].val, sizeof(m[3].val), "%d %%", m[3].pct);

    for (int i = 0; i < 4; i++) {
        sb_text_row(cr, body, family, 12 * sc, PANGO_WEIGHT_NORMAL, m[i].label,
                    pad, y, row_h, th->foreground, iw * 0.6);
        double vw = sb_measure(small, family, 12 * sc, PANGO_WEIGHT_BOLD, m[i].val);
        sb_text_row(cr, small, family, 12 * sc, PANGO_WEIGHT_BOLD, m[i].val,
                    w - pad - vw, y, row_h, th->foreground, 0);
        sb_bar(cr, th, pad, y + row_h - 8 * sc, iw, 5 * sc, m[i].pct);
        y += row_h;
    }

    y += 10 * sc;
    cairo_set_source_rgba(cr, th->surface_variant.r, th->surface_variant.g,
                          th->surface_variant.b, 0.5);
    cairo_set_line_width(cr, 1);
    cairo_move_to(cr, pad, y);
    cairo_line_to(cr, w - pad, y);
    cairo_stroke(cr);
    y += 8 * sc;

    double arow = 38 * sc;
    for (int i = 0; i < SB_N_ACTIONS; i++) {
        if (y + arow > h - pad) break;
        bool hov = (sb->hover_kind == ZONE_ACTION && sb->hover_id == i);
        if (hov) {
            cairo_set_source_rgba(cr, th->surface_variant.r, th->surface_variant.g,
                                  th->surface_variant.b, 0.4);
            sb_round(cr, pad, y, iw, arow - 2 * sc, 8 * sc);
            cairo_fill(cr);
        }
        sb_text_row(cr, body, family, 15 * sc, PANGO_WEIGHT_NORMAL, SB_ACTION_GLYPHS[i],
                    pad + 8 * sc, y, arow, th->primary, 22 * sc);
        sb_text_row(cr, body, family, 12.5 * sc, PANGO_WEIGHT_NORMAL, SB_ACTION_LABELS[i],
                    pad + 36 * sc, y, arow, th->foreground, iw - 44 * sc);
        sb_zone(sb, pad, y, iw, arow - 2 * sc, ZONE_ACTION, i, 0, SB_ACTION_IDS[i]);
        y += arow;
    }
}

static void sb_draw_dock(struct sidebar *sb, cairo_t *cr, PangoLayout *body, PangoLayout *small,
                         const struct theme_config *th, const char *family, double sc,
                         int w, int h, double cy)
{
    if (!sb->cfg) return;
    double pad = SB_PAD * sc;
    double iw = w - 2 * pad;
    double y = cy;
    double row = SB_SMALL_ROW * sc;

    /* toggles */
    const char *labels[2] = { "Mostrar dock", "Ocultar automáticamente" };
    bool vals[2] = { sb->cfg->dock.enabled, sb->cfg->dock.autohide };
    for (int i = 0; i < 2; i++) {
        sb_text_row(cr, body, family, 12 * sc, PANGO_WEIGHT_NORMAL, labels[i],
                    pad, y, row, th->foreground, iw - 80 * sc);
        sb_switch(cr, th, w - pad - 34 * sc, y + (row - 18 * sc) / 2.0, vals[i], sc);
        sb_zone(sb, pad, y, iw, row, ZONE_TOGGLE, i, 0, NULL);
        y += row;
    }

    /* height / icon size steppers */
    char hbuf[48];
    snprintf(hbuf, sizeof(hbuf), "Alto  %d px", sb->cfg->dock.height);
    sb_text_row(cr, body, family, 12 * sc, PANGO_WEIGHT_NORMAL, hbuf,
                pad, y, row, th->foreground, iw - 80 * sc);
    for (int s = 0; s < 2; s++) {
        double bx = w - pad - (2 - s) * 30 * sc;
        const char *g = s == 0 ? "-" : "+";
        cairo_set_source_rgba(cr, th->surface_variant.r, th->surface_variant.g,
                              th->surface_variant.b, 0.6);
        sb_round(cr, bx, y + (row - 24 * sc) / 2.0, 24 * sc, 24 * sc, 6 * sc);
        cairo_fill(cr);
        double gw = sb_measure(body, family, 14 * sc, PANGO_WEIGHT_BOLD, g);
        sb_text_row(cr, body, family, 14 * sc, PANGO_WEIGHT_BOLD, g,
                    bx + (24 * sc - gw) / 2.0, y, row, th->foreground, 0);
        sb_zone(sb, bx, y + (row - 24 * sc) / 2.0, 24 * sc, 24 * sc, ZONE_STEP, 0,
                s == 0 ? -1 : 1, NULL);
    }
    y += row;

    snprintf(hbuf, sizeof(hbuf), "Icono  %d px", sb->cfg->dock.icon_size);
    sb_text_row(cr, body, family, 12 * sc, PANGO_WEIGHT_NORMAL, hbuf,
                pad, y, row, th->foreground, iw - 80 * sc);
    for (int s = 0; s < 2; s++) {
        double bx = w - pad - (2 - s) * 30 * sc;
        const char *g = s == 0 ? "-" : "+";
        cairo_set_source_rgba(cr, th->surface_variant.r, th->surface_variant.g,
                              th->surface_variant.b, 0.6);
        sb_round(cr, bx, y + (row - 24 * sc) / 2.0, 24 * sc, 24 * sc, 6 * sc);
        cairo_fill(cr);
        double gw = sb_measure(body, family, 14 * sc, PANGO_WEIGHT_BOLD, g);
        sb_text_row(cr, body, family, 14 * sc, PANGO_WEIGHT_BOLD, g,
                    bx + (24 * sc - gw) / 2.0, y, row, th->foreground, 0);
        sb_zone(sb, bx, y + (row - 24 * sc) / 2.0, 24 * sc, 24 * sc, ZONE_STEP, 1,
                s == 0 ? -1 : 1, NULL);
    }
    y += row + 6 * sc;

    /* pinned list */
    sb_text_row(cr, body, family, 11 * sc, PANGO_WEIGHT_BOLD, "FIJADOS EN EL DOCK",
                pad, y, 22 * sc, th->on_surface_variant, iw);
    y += 22 * sc;
    for (int i = 0; i < sb->n_pinned; i++) {
        if (y + row > h - pad) break;
        int ei = desktop_db_find_by_id(&sb->db, sb->pinned[i]);
        const char *name = ei >= 0 ? sb->db.entries[ei].name : sb->pinned[i];
        sb_text_row(cr, body, family, 12 * sc, PANGO_WEIGHT_NORMAL, name,
                    pad, y, row, th->foreground, iw - 90 * sc);
        for (int b = 0; b < 3; b++) {
            double bx = w - pad - (3 - b) * 28 * sc;
            const char *g = b == 0 ? "\xE2\x86\x91" : b == 1 ? "\xE2\x86\x93" : "\xC3\x97";
            cairo_set_source_rgba(cr, th->surface_variant.r, th->surface_variant.g,
                                  th->surface_variant.b, 0.5);
            sb_round(cr, bx, y + (row - 22 * sc) / 2.0, 22 * sc, 22 * sc, 5 * sc);
            cairo_fill(cr);
            double gw = sb_measure(small, family, 12 * sc, PANGO_WEIGHT_BOLD, g);
            sb_text_row(cr, small, family, 12 * sc, PANGO_WEIGHT_BOLD, g,
                        bx + (22 * sc - gw) / 2.0, y, row, th->foreground, 0);
            if (b < 2)
                sb_zone(sb, bx, y + (row - 22 * sc) / 2.0, 22 * sc, 22 * sc,
                        ZONE_PIN_MOVE, i, b == 0 ? -1 : 1, NULL);
            else
                sb_zone(sb, bx, y + (row - 22 * sc) / 2.0, 22 * sc, 22 * sc,
                        ZONE_PIN_REMOVE, i, 0, NULL);
        }
        y += row;
    }

    y += 6 * sc;
    if (y + row + 22 * sc < h - pad) {
        sb_text_row(cr, body, family, 11 * sc, PANGO_WEIGHT_BOLD, "AÑADIR APLICACIONES",
                    pad, y, 22 * sc, th->on_surface_variant, iw);
        y += 22 * sc;
        int shown = 0;
        for (int i = 0; i < sb->n_rows && y + row <= h - pad; i++) {
            int ei = sb->rows[i];
            if (ei < 0 || ei >= sb->db.count) continue;
            const struct desktop_entry *e = &sb->db.entries[ei];
            if (sb_pinned_index(sb, e->id) >= 0) continue;
            if (shown >= 8) break;
            sb_text_row(cr, body, family, 12 * sc, PANGO_WEIGHT_NORMAL, e->name,
                        pad, y, row, th->foreground, iw - 40 * sc);
            double bx = w - pad - 26 * sc;
            cairo_set_source_rgba(cr, th->primary.r, th->primary.g, th->primary.b, 0.85);
            sb_round(cr, bx, y + (row - 22 * sc) / 2.0, 22 * sc, 22 * sc, 5 * sc);
            cairo_fill(cr);
            double gw = sb_measure(small, family, 14 * sc, PANGO_WEIGHT_BOLD, "+");
            sb_text_row(cr, small, family, 14 * sc, PANGO_WEIGHT_BOLD, "+",
                        bx + (22 * sc - gw) / 2.0, y, row, th->on_primary, 0);
            sb_zone(sb, bx, y + (row - 22 * sc) / 2.0, 22 * sc, 22 * sc, ZONE_ADD, ei, 0, NULL);
            y += row;
            shown++;
        }
    }
}

static void sb_draw(struct panel *p, cairo_t *cr, int w, int h)
{
    struct sidebar *sb = p->userdata;
    if (!sb) return;
    struct config def;
    const struct config *cfg = sb->cfg ? sb->cfg : (config_defaults(&def), &def);
    const struct theme_config *th = &cfg->theme;
    double sc = cfg->bar.scale > 0 ? cfg->bar.scale / 100.0 : 1.0;
    const char *family = cfg->font.family[0] ? cfg->font.family : "sans-serif";
    sb->n_zones = 0;

    PangoLayout *body = pango_cairo_create_layout(cr);
    PangoLayout *small = pango_cairo_create_layout(cr);
    PangoLayout *title = pango_cairo_create_layout(cr);

    cairo_save(cr);
    cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
    cairo_set_source_rgba(cr, 0, 0, 0, 0);
    cairo_paint(cr);
    cairo_restore(cr);

    double radius = 20 * sc;
    double bg_a = cfg->bar.glass / 100.0;
    if (bg_a < 0.9) bg_a = 0.9;
    cairo_set_source_rgba(cr, th->panel_background.r, th->panel_background.g,
                          th->panel_background.b, bg_a);
    sb_round(cr, 0.5, 0.5, w - 1, h - 1, radius);
    cairo_fill(cr);
    cairo_set_source_rgba(cr, th->surface_variant.r, th->surface_variant.g,
                          th->surface_variant.b, 0.45);
    cairo_set_line_width(cr, 1);
    sb_round(cr, 0.5, 0.5, w - 1, h - 1, radius);
    cairo_stroke(cr);

    double pad = SB_PAD * sc;
    double y = pad;
    sb_text(cr, title, family, 17 * sc, PANGO_WEIGHT_BOLD, "Emancipation",
            pad, y, th->primary, w - 2 * pad);
    y += SB_HEADER * sc;

    /* tabs */
    double gap = 6 * sc;
    double tw = (w - 2 * pad - 2 * gap) / SB_TAB_MAX;
    for (int i = 0; i < SB_TAB_MAX; i++) {
        double tx = pad + i * (tw + gap);
        bool sel = sb->tab == i;
        bool hov = sb->hover_kind == ZONE_TAB && sb->hover_id == i;
        cairo_set_source_rgba(cr, th->surface_variant.r, th->surface_variant.g,
                              th->surface_variant.b, sel ? 0.9 : (hov ? 0.5 : 0.28));
        sb_round(cr, tx, y, tw, SB_TABS * sc, 6 * sc);
        cairo_fill(cr);
        struct color_rgba tc = sel ? th->foreground : th->on_surface_variant;
        sb_text_row(cr, small, family, 12 * sc, sel ? PANGO_WEIGHT_BOLD : PANGO_WEIGHT_NORMAL,
                    sb_tab_name(i), tx, y, SB_TABS * sc, tc, tw);
        sb_zone(sb, tx, y, tw, SB_TABS * sc, ZONE_TAB, i, 0, NULL);
    }
    y += SB_TABS * sc + 10 * sc;

    if (sb->tab == SB_TAB_APPS)
        sb_draw_apps(sb, cr, body, small, th, family, sc, w, h, y);
    else if (sb->tab == SB_TAB_SYSTEM)
        sb_draw_system(sb, cr, body, small, th, family, sc, w, h, y);
    else
        sb_draw_dock(sb, cr, body, small, th, family, sc, w, h, y);

    g_object_unref(body);
    g_object_unref(small);
    g_object_unref(title);
}

/* ---- lifecycle ---------------------------------------------------------- */

struct sidebar *sidebar_create(struct wayland_ctx *ctx, const struct config **cfg,
                               struct output *out)
{
    struct sidebar *sb = calloc(1, sizeof(*sb));
    if (!sb) return NULL;
    sb->cfg = cfg ? *cfg : NULL;
    sb->fallback_out = out;
    sb->tab = SB_TAB_APPS;
    sb->hover_kind = ZONE_NONE;
    sb->hover_id = -1;
    desktop_db_init(&sb->db);
    desktop_db_load_system(&sb->db);
    sb_sync_pinned(sb);
    sb_refresh_rows(sb);
    log_info("sidebar: %d desktop entries", sb->db.count);

    panel_init(&sb->panel, ctx);
    panel_set_callbacks(&sb->panel, sb_draw, sb_key, sb_click, sb_motion, sb);
    sb->panel.scroll = sb_scroll_cb;
    panel_set_no_bar_anchor(&sb->panel, true);
    return sb;
}

void sidebar_destroy(struct sidebar *sb)
{
    if (!sb) return;
    for (int i = 0; i < sb->n_icons; i++) {
        if (sb->icons[i].surf) cairo_surface_destroy(sb->icons[i].surf);
    }
    panel_fini(&sb->panel);
    desktop_db_free(&sb->db);
    free(sb);
}

struct panel *sidebar_surface(struct sidebar *sb)
{
    return sb ? &sb->panel : NULL;
}

void sidebar_update_config(struct sidebar *sb, const struct config *cfg)
{
    if (!sb || !cfg) return;
    sb->cfg = cfg;
    sb_sync_pinned(sb);
    panel_mark_dirty(&sb->panel);
}

void sidebar_set_sysinfo(struct sidebar *sb, const struct sysinfo_state *sys)
{
    if (sb) sb->sys = sys;
}

void sidebar_set_backends(struct sidebar *sb, const struct backends_state *bk)
{
    if (sb) sb->bk = bk;
}

void sidebar_set_niri(struct sidebar *sb, struct niri_ipc *niri)
{
    if (sb) sb->niri = niri;
}

void sidebar_set_action(struct sidebar *sb, sidebar_action_fn fn, void *userdata)
{
    if (!sb) return;
    sb->action = fn;
    sb->action_ud = userdata;
}

void sidebar_show(struct sidebar *sb, struct output *out)
{
    if (!sb) return;
    if (!out) out = sb->fallback_out;
    if (!out) return;
    double sc = (sb->cfg && sb->cfg->bar.scale > 0) ? sb->cfg->bar.scale / 100.0 : 1.0;
    int w = (int)lround(SB_W * sc);
    int maxw = out->w - 24;
    if (maxw > 0 && w > maxw) w = maxw;
    if (w < 260) w = 260;
    int h = out->h - 16;
    if (h < 200) h = 200;
    sb_refresh_rows(sb);
    if (!panel_show_at(&sb->panel, out, w, h, PANEL_ANCHOR_LEFT))
        log_warn("sidebar: show failed");
}

void sidebar_hide(struct sidebar *sb)
{
    if (sb) panel_hide(&sb->panel);
}

void sidebar_toggle_proxy(void *userdata)
{
    struct sidebar *sb = userdata;
    if (!sb) return;
    if (panel_is_visible(&sb->panel)) {
        sidebar_hide(sb);
        return;
    }
    sidebar_show(sb, sb->panel.out ? sb->panel.out : sb->fallback_out);
}

void sidebar_open_tab(struct sidebar *sb, int tab)
{
    if (!sb) return;
    if (tab < 0 || tab >= SB_TAB_MAX) tab = SB_TAB_APPS;
    sb->tab = tab;
    sidebar_show(sb, sb->panel.out ? sb->panel.out : sb->fallback_out);
    panel_mark_dirty(&sb->panel);
}
