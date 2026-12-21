#define _GNU_SOURCE
#include "control/keybinds_panel.h"
#include "core/output.h"
#include "core/panel.h"
#include "config/config.h"
#include "util/log.h"

#include <cairo.h>
#include <ctype.h>
#include <math.h>
#include <pango/pangocairo.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <xkbcommon/xkbcommon-keysyms.h>

/* Simple keybinds viewer inspired by Kanso's KeybindsPopup. It reads the
 * niri config.kdl binds block and lists combos + actions. Typing filters. */

#define KP_W 560
#define KP_H 620
#define KP_PAD 14.0
#define KP_ROW_H 28.0
#define KP_HDR_H 24.0
#define KP_MAX 256
#define KP_MAX_LINE 256

struct kb_entry {
    char combo[96];
    char desc[192];
    char category[96];
    bool header;
    bool annotated;
};

struct keybinds_panel {
    struct panel panel;
    const struct config *cfg;
    struct output *fallback_out;
    PangoLayout *l_title;
    PangoLayout *l_text;
    PangoLayout *l_small;
    struct kb_entry all[KP_MAX];
    int n_all;
    int idx[KP_MAX]; /* filtered view -> all[] */
    int n_view;
    char query[128];
    int scroll; /* rows */
    char path[512];
};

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
    if (!s) return 0;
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

static void rounded_rect(cairo_t *cr, double x, double y, double w, double h, double r)
{
    if (r > h / 2) r = h / 2;
    if (r > w / 2) r = w / 2;
    cairo_new_sub_path(cr);
    cairo_arc(cr, x + w - r, y + r, r, -M_PI / 2, 0);
    cairo_arc(cr, x + w - r, y + h - r, r, 0, M_PI / 2);
    cairo_arc(cr, x + r, y + h - r, r, M_PI / 2, M_PI);
    cairo_arc(cr, x + r, y + r, r, M_PI, 3 * M_PI / 2);
    cairo_close_path(cr);
}

static void trim(char *s)
{
    char *p = s;
    while (*p && isspace((unsigned char)*p)) p++;
    if (p != s) memmove(s, p, strlen(p) + 1);
    size_t n = strlen(s);
    while (n > 0 && isspace((unsigned char)s[n - 1])) s[--n] = '\0';
}

static void nice_combo(const char *in, char *out, size_t n)
{
    /* replace "Mod" with "Super" */
    size_t j = 0;
    for (size_t i = 0; in[i] && j + 1 < n; ) {
        if (strncmp(in + i, "Mod", 3) == 0) {
            const char *rep = "Super";
            for (size_t k = 0; rep[k] && j + 1 < n; k++) out[j++] = rep[k];
            i += 3;
        } else {
            out[j++] = in[i++];
        }
    }
    out[j] = '\0';
}

static void humanize_action(const char *action, char *out, size_t n)
{
    /* spawn -> "Ejecutar: ...", else capitalize first word */
    const char *a = action;
    while (*a && isspace((unsigned char)*a)) a++;
    if (strncmp(a, "spawn-sh", 8) == 0) a += 8;
    else if (strncmp(a, "spawn", 5) == 0) a += 5;
    else {
        /* plain action name */
        size_t j = 0;
        for (size_t i = 0; a[i] && a[i] != ';' && !isspace((unsigned char)a[i]) && j + 1 < n; i++) {
            char c = a[i];
            if (c == '-') c = ' ';
            if (j == 0) c = (char)toupper((unsigned char)c);
            out[j++] = c;
        }
        out[j] = '\0';
        if (j == 0) snprintf(out, n, "(acción)");
        return;
    }
    while (*a && isspace((unsigned char)*a)) a++;
    /* strip quotes crudely */
    char tmp[192]; size_t j = 0;
    for (size_t i = 0; a[i] && a[i] != ';' && j + 1 < sizeof(tmp); i++) {
        if (a[i] == '"') continue;
        tmp[j++] = a[i];
    }
    tmp[j] = '\0';
    trim(tmp);
    snprintf(out, n, "Ejecutar: %s", tmp[0] ? tmp : "(comando)");
}

static bool contains_ci(const char *hay, const char *needle)
{
    if (!needle || !needle[0]) return true;
    size_t nl = strlen(needle);
    for (const char *p = hay; *p; p++) {
        size_t i = 0;
        while (i < nl && p[i] && tolower((unsigned char)p[i]) == tolower((unsigned char)needle[i])) i++;
        if (i == nl) return true;
    }
    return false;
}

static void kp_add(struct keybinds_panel *kp, const char *combo, const char *desc, const char *cat, bool header)
{
    if (kp->n_all >= KP_MAX) return;
    struct kb_entry *e = &kp->all[kp->n_all++];
    memset(e, 0, sizeof(*e));
    snprintf(e->combo, sizeof(e->combo), "%s", combo ? combo : "");
    snprintf(e->desc, sizeof(e->desc), "%s", desc ? desc : "");
    snprintf(e->category, sizeof(e->category), "%s", cat ? cat : "");
    e->header = header;
}

/* Flat filtered view (headers + rows). */
static struct kb_entry g_view[KP_MAX];
static int g_view_n = 0;

static void kp_build_view(struct keybinds_panel *kp)
{
    g_view_n = 0;
    char cur_cat[96] = "";
    for (int i = 0; i < kp->n_all && g_view_n < KP_MAX; i++) {
        struct kb_entry *e = &kp->all[i];
        if (e->header) continue;
        bool match = contains_ci(e->combo, kp->query) || contains_ci(e->desc, kp->query) ||
                     contains_ci(e->category, kp->query);
        if (!match) continue;
        const char *cat = e->category[0] ? e->category : "Otros atajos";
        if (strcmp(cur_cat, cat) != 0) {
            snprintf(cur_cat, sizeof(cur_cat), "%s", cat);
            struct kb_entry *h = &g_view[g_view_n++];
            memset(h, 0, sizeof(*h));
            snprintf(h->category, sizeof(h->category), "%s", cur_cat);
            h->header = true;
            if (g_view_n >= KP_MAX) break;
        }
        g_view[g_view_n++] = *e;
        g_view[g_view_n - 1].header = false;
    }
    kp->n_view = g_view_n;
    if (kp->scroll > kp->n_view - 1) kp->scroll = kp->n_view > 0 ? kp->n_view - 1 : 0;
    if (kp->scroll < 0) kp->scroll = 0;
}

static char *read_file(const char *path, size_t *out_n)
{
    FILE *f = fopen(path, "r");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    if (sz < 0) { fclose(f); return NULL; }
    fseek(f, 0, SEEK_SET);
    char *buf = malloc((size_t)sz + 1);
    if (!buf) { fclose(f); return NULL; }
    size_t n = fread(buf, 1, (size_t)sz, f);
    buf[n] = '\0';
    fclose(f);
    if (out_n) *out_n = n;
    return buf;
}

static void kp_parse_niri(struct keybinds_panel *kp, const char *text)
{
    kp->n_all = 0;
    const char *open = NULL;
    /* Find a top-level "binds { ... }" line, skipping comments. */
    for (const char *line = text; line && *line; ) {
        const char *end = strchr(line, '\n');
        const char *p = line;
        while (*p == ' ' || *p == '\t' || *p == '\r') p++;
        if (strncmp(p, "binds", 5) == 0 && !(p[5] && !isspace((unsigned char)p[5]) && p[5] != '{')) {
            const char *q = p + 5;
            while (*q == ' ' || *q == '\t') q++;
            if (*q == '{') { open = q; break; }
        }
        line = end ? end + 1 : NULL;
    }
    if (!open) return;
    const char *p = open + 1;
    /* extract binds body respecting nesting */
    int depth = 1;
    const char *body_start = p;
    while (*p && depth > 0) {
        if (*p == '{') depth++;
        else if (*p == '}') depth--;
        if (depth > 0) p++;
    }
    size_t blen = (size_t)(p - body_start);
    char *body = malloc(blen + 1);
    if (!body) return;
    memcpy(body, body_start, blen);
    body[blen] = '\0';

    char ann_cat[96] = "";
    char fb_cat[96] = "";
    char pending_title[192] = "";
    bool has_title = false;
    bool have_annotated = false;
    /* We'll scan line by line but also handle multi-line blocks by accumulating */
    char accum[1024] = ""; int brace = 0; bool in_entry = false;

    char *line_ctx = NULL;
    for (char *line = strtok_r(body, "\n", &line_ctx); line; line = strtok_r(NULL, "\n", &line_ctx)) {
        char raw[512];
        snprintf(raw, sizeof(raw), "%s", line);
        char *t = raw; trim(t);
        if (!in_entry) {
            if (t[0] == '\0') continue;
            if (strncmp(t, "//", 2) == 0) {
                const char *c = t + 2; while (*c == ' ') c++;
                if (strncmp(c, "@category ", 10) == 0) { snprintf(ann_cat, sizeof(ann_cat), "%s", c + 10); trim(ann_cat); has_title = false; continue; }
                if (strncmp(c, "@title ", 7) == 0) { snprintf(pending_title, sizeof(pending_title), "%s", c + 7); trim(pending_title); has_title = true; continue; }
                if (strncmp(c, "@category-id", 12) == 0) continue;
                if (strncmp(c, "@title-id", 9) == 0) { has_title = true; continue; }
                /* normal comment as fallback category hint */
                if (!has_title) { snprintf(fb_cat, sizeof(fb_cat), "%s", c); trim(fb_cat); }
                continue;
            }
            /* start of a bind entry: Combo ... { */
            snprintf(accum, sizeof(accum), "%s", t);
            brace = 0;
            for (char *q = t; *q; q++) { if (*q == '{') brace++; else if (*q == '}') brace--; }
            in_entry = (brace > 0);
            if (!in_entry) {
                /* single-line entry */
                /* parse it below */
            } else {
                continue;
            }
        } else {
            size_t cur = strlen(accum);
            snprintf(accum + cur, sizeof(accum) - cur, " %s", t);
            for (char *q = t; *q; q++) { if (*q == '{') brace++; else if (*q == '}') brace--; }
            if (brace > 0) continue;
            in_entry = false;
        }

        /* parse accum like: Mod+T hotkey-overlay-title="..." { spawn "foot"; } */
        char combo_raw[96] = "";
        /* first token */
        size_t k = 0; const char *r = accum;
        while (*r && isspace((unsigned char)*r)) r++;
        while (*r && !isspace((unsigned char)*r) && *r != '{' && k + 1 < sizeof(combo_raw)) combo_raw[k++] = *r++;
        combo_raw[k] = '\0';
        if (!combo_raw[0]) { accum[0]='\0'; has_title=false; pending_title[0]='\0'; continue; }

        char *ob = strchr(accum, '{');
        char *cb = strrchr(accum, '}');
        if (!ob || !cb || cb <= ob) { accum[0]='\0'; has_title=false; pending_title[0]='\0'; continue; }
        char action[256]; size_t al = (size_t)(cb - ob - 1);
        if (al >= sizeof(action)) al = sizeof(action) - 1;
        memcpy(action, ob + 1, al); action[al] = '\0'; trim(action);

        /* hotkey-overlay-title attr */
        char desc[192] = "";
        char *hot = strstr(accum, "hotkey-overlay-title=");
        if (hot) {
            char *q1 = strchr(hot, '"');
            if (q1) { char *q2 = strchr(q1 + 1, '"'); if (q2) { size_t dl=(size_t)(q2-q1-1); if (dl>=sizeof(desc)) dl=sizeof(desc)-1; memcpy(desc,q1+1,dl); desc[dl]='\0'; } }
        }
        if (has_title && pending_title[0]) snprintf(desc, sizeof(desc), "%s", pending_title);

        char combo[96]; nice_combo(combo_raw, combo, sizeof(combo));
        if (!desc[0]) humanize_action(action, desc, sizeof(desc));

        const char *cat = has_title ? ann_cat : (fb_cat[0] ? fb_cat : "Atajos");
        kp_add(kp, combo, desc, cat, false);
        if (has_title) {
            kp->all[kp->n_all - 1].annotated = true;
            have_annotated = true;
        }
        has_title = false;
        pending_title[0] = '\0';
        accum[0] = '\0';
    }

    /* Curated mode: when any bind is annotated with @title, hide the rest. */
    if (have_annotated) {
        int w = 0;
        for (int i = 0; i < kp->n_all; i++)
            if (kp->all[i].annotated) kp->all[w++] = kp->all[i];
        kp->n_all = w;
    }

    free(body);
}

static void kp_load(struct keybinds_panel *kp)
{
    kp->n_all = 0;
    const char *home = getenv("HOME");
    const char *cands[4] = { NULL, NULL, NULL, NULL };
    char p1[512] = "", p2[512] = "", p3[512] = "";
    if (home) {
        snprintf(p1, sizeof(p1), "%s/.config/niri/config.kdl", home);
        snprintf(p2, sizeof(p2), "%s/.config/kanshi/config.kdl", home); /* unlikely */
        snprintf(p3, sizeof(p3), "%s/.config/niri/config.kdl", home);
    }
    cands[0] = p1[0] ? p1 : NULL;
    cands[1] = "/etc/niri/config.kdl";

    const char *used = NULL;
    for (int i = 0; i < 2; i++) {
        if (!cands[i]) continue;
        if (access(cands[i], R_OK) == 0) { used = cands[i]; break; }
    }
    if (!used) {
        kp_add(kp, "Super+D", "Abrir launcher", "General", false);
        kp_add(kp, "Super+Q", "Cerrar ventana", "General", false);
        snprintf(kp->path, sizeof(kp->path), "(sin config niri)");
        kp_build_view(kp);
        return;
    }
    snprintf(kp->path, sizeof(kp->path), "%s", used);
    size_t n = 0;
    char *txt = read_file(used, &n);
    if (!txt) {
        kp_add(kp, "", "No se pudo leer la configuración", "Error", false);
        kp_build_view(kp);
        return;
    }
    kp_parse_niri(kp, txt);
    free(txt);
    if (kp->n_all == 0) kp_add(kp, "", "No se encontraron atajos en binds {}", "Info", false);
    kp_build_view(kp);
}

static void kp_draw(struct panel *p, cairo_t *cr, int w, int h)
{
    struct keybinds_panel *kp = p->userdata;
    const struct config *cfg = kp->cfg;
    double scale = (cfg && cfg->bar.scale > 0) ? cfg->bar.scale / 100.0 : 1.0;
    const struct theme_config *th = cfg ? &cfg->theme : NULL;
    const char *family = (cfg && cfg->font.family[0]) ? cfg->font.family : "sans-serif";

    if (!kp->l_title) {
        kp->l_title = pango_cairo_create_layout(cr);
        kp->l_text = pango_cairo_create_layout(cr);
        kp->l_small = pango_cairo_create_layout(cr);
    }
    set_font(kp->l_title, family, 14 * scale, PANGO_WEIGHT_BOLD);
    set_font(kp->l_text, family, 12 * scale, PANGO_WEIGHT_NORMAL);
    set_font(kp->l_small, family, 11 * scale, PANGO_WEIGHT_NORMAL);

    cairo_save(cr);
    cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
    cairo_set_source_rgba(cr, 0, 0, 0, 0);
    cairo_paint(cr);
    cairo_restore(cr);

    double bg_a = cfg ? (cfg->bar.glass / 100.0) : 0.85;
    if (bg_a < 0.80) bg_a = 0.80;
    if (th) cairo_set_source_rgba(cr, th->panel_background.r, th->panel_background.g, th->panel_background.b, bg_a);
    else cairo_set_source_rgba(cr, 0.09, 0.10, 0.12, bg_a);
    rounded_rect(cr, 0.5, 0.5, w - 1, h - 1, 10 * scale);
    cairo_fill_preserve(cr);
    if (th) cairo_set_source_rgba(cr, th->surface_variant.r, th->surface_variant.g, th->surface_variant.b, 0.35);
    else cairo_set_source_rgba(cr, 1, 1, 1, 0.12);
    cairo_set_line_width(cr, 1);
    cairo_stroke(cr);

    double pad = KP_PAD * scale;
    double y = pad;
    if (th) cairo_set_source_rgba(cr, th->primary.r, th->primary.g, th->primary.b, 1.0);
    else cairo_set_source_rgba(cr, 0.55, 0.78, 0.95, 1.0);
    draw_text(cr, kp->l_title, "Atajos de teclado", pad, y);
    y += 24 * scale;

    /* search box */
    double sb_h = 30 * scale;
    if (th) cairo_set_source_rgba(cr, th->surface_variant.r, th->surface_variant.g, th->surface_variant.b, 0.35);
    else cairo_set_source_rgba(cr, 1, 1, 1, 0.08);
    rounded_rect(cr, pad, y, w - 2 * pad, sb_h, 6 * scale);
    cairo_fill(cr);
    if (th) cairo_set_source_rgba(cr, th->foreground.r, th->foreground.g, th->foreground.b, kp->query[0] ? 1.0 : 0.55);
    else cairo_set_source_rgba(cr, 1, 1, 1, kp->query[0] ? 1.0 : 0.55);
    char hint[160];
    if (kp->query[0]) snprintf(hint, sizeof(hint), "%s", kp->query);
    else snprintf(hint, sizeof(hint), "Buscar atajo...");
    draw_text(cr, kp->l_text, hint, pad + 10 * scale, y + 5 * scale);
    y += sb_h + 10 * scale;

    /* list */
    double list_top = y;
    double list_h = h - pad - list_top - 20 * scale;
    if (list_h < 0) list_h = 0;
    int max_rows = (int)(list_h / (KP_ROW_H * scale));
    if (max_rows < 1) max_rows = 1;
    if (kp->scroll > kp->n_view - max_rows) kp->scroll = kp->n_view - max_rows;
    if (kp->scroll < 0) kp->scroll = 0;

    int shown = 0;
    cairo_save(cr);
    cairo_rectangle(cr, pad, list_top, w - 2 * pad, list_h);
    cairo_clip(cr);
    for (int i = kp->scroll; i < kp->n_view && shown < max_rows; i++, shown++) {
        struct kb_entry *e = &g_view[i];
        double ry = list_top + shown * KP_ROW_H * scale;
        if (e->header) {
            if (th) cairo_set_source_rgba(cr, th->primary.r, th->primary.g, th->primary.b, 0.9);
            else cairo_set_source_rgba(cr, 0.55, 0.78, 0.95, 0.9);
            draw_text(cr, kp->l_small, e->category, pad, ry + 4 * scale);
            continue;
        }
        /* combo pill */
        double cw = text_w(kp->l_small, e->combo) + 14 * scale;
        if (cw < 80 * scale) cw = 80 * scale;
        if (th) cairo_set_source_rgba(cr, th->surface_variant.r, th->surface_variant.g, th->surface_variant.b, 0.35);
        else cairo_set_source_rgba(cr, 1, 1, 1, 0.08);
        rounded_rect(cr, pad, ry + 2 * scale, cw, KP_ROW_H * scale - 6 * scale, 4 * scale);
        cairo_fill(cr);
        if (th) cairo_set_source_rgba(cr, th->foreground.r, th->foreground.g, th->foreground.b, 0.95);
        else cairo_set_source_rgba(cr, 1, 1, 1, 0.95);
        draw_text(cr, kp->l_small, e->combo, pad + 7 * scale, ry + 5 * scale);

        if (th) cairo_set_source_rgba(cr, th->foreground.r, th->foreground.g, th->foreground.b, 0.88);
        else cairo_set_source_rgba(cr, 1, 1, 1, 0.88);
        pango_layout_set_width(kp->l_text, (int)((w - 2 * pad - cw - 16 * scale) * PANGO_SCALE));
        pango_layout_set_ellipsize(kp->l_text, PANGO_ELLIPSIZE_END);
        draw_text(cr, kp->l_text, e->desc, pad + cw + 12 * scale, ry + 4 * scale);
        pango_layout_set_width(kp->l_text, -1);
    }
    cairo_restore(cr);

    /* footer */
    if (th) cairo_set_source_rgba(cr, th->on_surface_variant.r, th->on_surface_variant.g, th->on_surface_variant.b, 0.7);
    else cairo_set_source_rgba(cr, 1, 1, 1, 0.45);
    char foot[160];
    snprintf(foot, sizeof(foot), "%d atajos  ·  %.96s", kp->n_all, kp->path);
    draw_text(cr, kp->l_small, foot, pad, h - pad - 10 * scale);
}

static bool kp_key(struct panel *p, uint32_t keysym, uint32_t mods)
{
    (void)mods;
    struct keybinds_panel *kp = p->userdata;
    if (!kp) return false;
    if (keysym == XKB_KEY_Escape) { panel_hide(p); return true; }
    if (keysym == XKB_KEY_Down) { kp->scroll++; if (kp->scroll >= kp->n_view) kp->scroll = kp->n_view - 1; panel_mark_dirty(p); return true; }
    if (keysym == XKB_KEY_Up) { if (kp->scroll > 0) kp->scroll--; panel_mark_dirty(p); return true; }
    if (keysym == XKB_KEY_Page_Down) { kp->scroll += 10; panel_mark_dirty(p); return true; }
    if (keysym == XKB_KEY_Page_Up) { kp->scroll -= 10; if (kp->scroll < 0) kp->scroll = 0; panel_mark_dirty(p); return true; }
    if (keysym == XKB_KEY_BackSpace) {
        size_t n = strlen(kp->query);
        if (n > 0) { kp->query[n - 1] = '\0'; kp->scroll = 0; kp_build_view(kp); panel_mark_dirty(p); }
        return true;
    }
    /* printable ascii */
    char c = 0;
    if (keysym >= XKB_KEY_space && keysym <= XKB_KEY_asciitilde) c = (char)keysym;
    if (c) {
        size_t n = strlen(kp->query);
        if (n + 1 < sizeof(kp->query)) { kp->query[n] = c; kp->query[n + 1] = '\0'; kp->scroll = 0; kp_build_view(kp); panel_mark_dirty(p); }
        return true;
    }
    return false;
}

static void kp_scroll(struct panel *p, double x, double y, int dir)
{
    (void)x; (void)y;
    struct keybinds_panel *kp = p->userdata;
    if (!kp) return;
    kp->scroll += (dir > 0 ? 3 : -3);
    if (kp->scroll < 0) kp->scroll = 0;
    panel_mark_dirty(p);
}

struct keybinds_panel *keybinds_panel_create(struct wayland_ctx *ctx, const struct config **cfg,
                                             struct output *out)
{
    struct keybinds_panel *kp = calloc(1, sizeof(*kp));
    if (!kp) return NULL;
    panel_init(&kp->panel, ctx);
    kp->cfg = cfg ? *cfg : NULL;
    kp->fallback_out = out;
    panel_set_callbacks(&kp->panel, kp_draw, kp_key, NULL, NULL, kp);
    kp->panel.scroll = kp_scroll;
    panel_set_no_bar_anchor(&kp->panel, true);
    log_info("keybinds panel created");
    return kp;
}

void keybinds_panel_destroy(struct keybinds_panel *kp)
{
    if (!kp) return;
    if (kp->l_title) g_object_unref(kp->l_title);
    if (kp->l_text) g_object_unref(kp->l_text);
    if (kp->l_small) g_object_unref(kp->l_small);
    panel_fini(&kp->panel);
    free(kp);
}

struct panel *keybinds_panel_surface(struct keybinds_panel *kp)
{
    return kp ? &kp->panel : NULL;
}

void keybinds_panel_show(struct keybinds_panel *kp, struct output *out)
{
    if (!kp) return;
    if (!out) out = kp->fallback_out;
    kp->query[0] = '\0';
    kp->scroll = 0;
    kp_load(kp);
    double scale = (kp->cfg && kp->cfg->bar.scale > 0) ? kp->cfg->bar.scale / 100.0 : 1.0;
    int w = (int)(KP_W * scale);
    int h = (int)(KP_H * scale);
    if (out) {
        if (out->w > 0 && w > out->w - 40) w = out->w - 40;
        if (out->h > 0 && h > out->h - 40) h = out->h - 40;
    }
    if (w < 320) w = 320;
    if (h < 320) h = 320;
    if (!panel_show(&kp->panel, out, w, h)) log_warn("keybinds panel: show failed");
}

void keybinds_panel_hide(struct keybinds_panel *kp)
{
    if (!kp) return;
    panel_hide(&kp->panel);
}

void keybinds_panel_toggle_proxy(void *userdata)
{
    struct keybinds_panel *kp = userdata;
    if (!kp) return;
    if (panel_is_visible(&kp->panel)) { panel_hide(&kp->panel); return; }
    struct output *out = kp->panel.out ? kp->panel.out : kp->fallback_out;
    keybinds_panel_show(kp, out);
}
