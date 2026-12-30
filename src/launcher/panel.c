#include "launcher/panel.h"
#include "core/output.h"
#include "core/wayland.h"
#include "config/config.h"
#include "launcher/launcher.h"
#include "third_party/stb/stb_image.h"
#include "util/log.h"

#include <ctype.h>
#include <pango/pangocairo.h>
#include <xkbcommon/xkbcommon-keysyms.h>
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define LP_MAX_RESULTS 128
#define LP_W 700
#define LP_H 500
#define LP_PAD 20.0
#define LP_INPUT_H 40.0
#define LP_ROW_H 28.0
#define LP_SIDEBAR_W 150.0
#define LP_SIDEBAR_GAP 14.0
#define LP_CAT_H 32.0

#define LP_THUMB_W 44
#define LP_THUMB_H 26
#define LP_THUMB_SLOTS 24
#define LP_PREVIEW_W 176.0
#define LP_PREVIEW_H 132.0

struct lp_thumb {
    char path[1024];
    cairo_surface_t *surf;
    unsigned long age;
    bool used;
};

struct launcher_panel {
    struct panel panel;
    struct launcher *launcher;
    struct output *fallback_out; /* output used before the panel has a surface */
    const struct config *cfg;
    char query[128];
    struct launcher_result results[LP_MAX_RESULTS];
    int count;
    int selected;
    int scroll;
    int visible_rows;
    int hover_cat;
    int cats[LCAT_MAX];
    int n_cats;
    /* geometry of the row list, kept for pointer hit testing */
    double row_x0, row_w, row_y0;
    bool wp_mode;
    struct lp_thumb thumbs[LP_THUMB_SLOTS];
    unsigned long thumb_tick;
    char preview_path[1024];
    cairo_surface_t *preview;
    PangoLayout *layout;
    PangoLayout *small;
};

static double lp_content_x0(void)
{
    return LP_PAD + LP_SIDEBAR_W + LP_SIDEBAR_GAP;
}

static double lp_content_w(int w)
{
    double cw = w - LP_PAD - lp_content_x0();
    return cw > 1.0 ? cw : 1.0;
}

static double lp_row_y0(void)
{
    return LP_PAD + LP_INPUT_H + 10.0;
}

static int lp_visible_rows_for(int h)
{
    double avail = h - lp_row_y0() - LP_PAD;
    int n = (int)(avail / LP_ROW_H);
    return n < 1 ? 1 : n;
}

static bool lp_cat_visible(struct launcher_panel *lp, int cat)
{
    if (cat == LCAT_FAVORITES || cat == LCAT_ALL) return true;
    return launcher_category_count(lp->launcher, cat) > 0;
}

static int lp_collect_cats(struct launcher_panel *lp, int *out)
{
    int n = 0;
    for (int cat = 0; cat < LCAT_MAX; cat++)
        if (lp_cat_visible(lp, cat)) out[n++] = cat;
    return n;
}

static double lp_cat_y(int slot)
{
    return LP_PAD + 10.0 + slot * LP_CAT_H;
}

static void lp_clamp_scroll(struct launcher_panel *lp, int h)
{
    if (h <= 0) h = LP_H;
    lp->visible_rows = lp_visible_rows_for(h);
    if (lp->selected < 0) lp->selected = 0;
    if (lp->selected >= lp->count) lp->selected = lp->count > 0 ? lp->count - 1 : 0;
    if (lp->selected < lp->scroll) lp->scroll = lp->selected;
    if (lp->selected >= lp->scroll + lp->visible_rows)
        lp->scroll = lp->selected - lp->visible_rows + 1;
    int max_scroll = lp->count > lp->visible_rows ? lp->count - lp->visible_rows : 0;
    if (lp->scroll > max_scroll) lp->scroll = max_scroll;
    if (lp->scroll < 0) lp->scroll = 0;
}

static void lp_refresh(struct launcher_panel *lp)
{
    launcher_set_query(lp->launcher, lp->query);
    launcher_get_results_list(lp->launcher, lp->results, &lp->count, LP_MAX_RESULTS);
    if (lp->count > LP_MAX_RESULTS) lp->count = LP_MAX_RESULTS;
    lp->selected = 0;
    lp->scroll = 0;
    lp->wp_mode = launcher_is_wallpaper_query(lp->query) && lp->count > 0;
    lp_clamp_scroll(lp, lp->panel.logical_h > 0 ? lp->panel.logical_h : LP_H);
}

/* Opening the launcher starts in Favoritas when there is anything there
 * (pinned or most-used apps), otherwise in Todas, like Kanso. */
static void lp_prepare_open(struct launcher_panel *lp)
{
    lp->query[0] = '\0';
    int cat = launcher_category_count(lp->launcher, LCAT_FAVORITES) > 0
                  ? LCAT_FAVORITES : LCAT_ALL;
    launcher_set_category(lp->launcher, cat);
    lp_refresh(lp);
    lp->hover_cat = -1;
}

/* Refresh keeping the app identified by `want_app` selected when possible. */
static void lp_refresh_keep(struct launcher_panel *lp, int want_app)
{
    launcher_set_query(lp->launcher, lp->query);
    launcher_get_results_list(lp->launcher, lp->results, &lp->count, LP_MAX_RESULTS);
    if (lp->count > LP_MAX_RESULTS) lp->count = LP_MAX_RESULTS;
    lp->wp_mode = launcher_is_wallpaper_query(lp->query) && lp->count > 0;
    if (want_app >= 0) {
        for (int i = 0; i < lp->count; i++) {
            if (lp->results[i].type == LR_APP && lp->results[i].app_index == want_app) {
                lp->selected = i;
                break;
            }
        }
    }
    if (lp->selected >= lp->count) lp->selected = lp->count > 0 ? lp->count - 1 : 0;
    lp_clamp_scroll(lp, lp->panel.logical_h > 0 ? lp->panel.logical_h : LP_H);
}

static void lp_select_category(struct launcher_panel *lp, int cat)
{
    lp->query[0] = '\0';
    launcher_set_category(lp->launcher, cat);
    lp_refresh(lp);
}

static void lp_cycle_category(struct launcher_panel *lp, int dir)
{
    int start = launcher_effective_category(lp->launcher);
    int cat = start;
    for (int i = 0; i < LCAT_MAX; i++) {
        cat = (cat + dir + LCAT_MAX) % LCAT_MAX;
        if (lp_cat_visible(lp, cat)) {
            lp_select_category(lp, cat);
            return;
        }
    }
}

static void lp_activate(struct launcher_panel *lp, int idx)
{
    log_info("launcher activate: %s", lp->results[idx].name);
    launcher_activate_result(lp->launcher, &lp->results[idx]);
    launcher_panel_hide(lp);
}

static void round_rect(cairo_t *cr, double x, double y, double w, double h, double r)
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

/* Decode a raster image with stb and scale it. With `cover` the result is
 * exactly maxw×maxh (center-cropped); otherwise it fits inside preserving the
 * aspect ratio. Returns a new surface or NULL. */
static cairo_surface_t *lp_decode_scaled(const char *path, int maxw, int maxh, bool cover)
{
    if (!path || !path[0] || maxw <= 0 || maxh <= 0) return NULL;
    int iw = 0, ih = 0, n = 0;
    stbi_uc *pix = stbi_load(path, &iw, &ih, &n, 4);
    if (!pix) return NULL;
    if (iw <= 0 || ih <= 0) { stbi_image_free(pix); return NULL; }

    cairo_surface_t *src = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, iw, ih);
    if (cairo_surface_status(src) != CAIRO_STATUS_SUCCESS) {
        cairo_surface_destroy(src);
        stbi_image_free(pix);
        return NULL;
    }
    unsigned char *data = cairo_image_surface_get_data(src);
    int stride = cairo_image_surface_get_stride(src);
    for (int y = 0; y < ih; y++) {
        uint32_t *dst = (uint32_t *)(data + (size_t)y * stride);
        const stbi_uc *sp = pix + (size_t)y * iw * 4;
        for (int x = 0; x < iw; x++) {
            uint32_t a = sp[x * 4 + 3];
            uint32_t r = (uint32_t)sp[x * 4 + 0] * a / 255u;
            uint32_t g = (uint32_t)sp[x * 4 + 1] * a / 255u;
            uint32_t b = (uint32_t)sp[x * 4 + 2] * a / 255u;
            dst[x] = (a << 24) | (r << 16) | (g << 8) | b;
        }
    }
    cairo_surface_mark_dirty(src);
    stbi_image_free(pix);

    double sx = (double)maxw / iw, sy = (double)maxh / ih;
    double sc = cover ? (sx > sy ? sx : sy) : (sx < sy ? sx : sy);
    if (!cover && sc > 1.0) sc = 1.0;
    int ow = (int)(iw * sc + 0.5), oh = (int)(ih * sc + 0.5);
    if (cover) { ow = maxw; oh = maxh; }
    if (ow < 1) ow = 1;
    if (oh < 1) oh = 1;

    cairo_surface_t *dst = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, ow, oh);
    if (cairo_surface_status(dst) != CAIRO_STATUS_SUCCESS) {
        cairo_surface_destroy(dst);
        cairo_surface_destroy(src);
        return NULL;
    }
    cairo_t *cr = cairo_create(dst);
    if (cover) {
        double sw = iw * sc, sh = ih * sc;
        cairo_scale(cr, sc, sc);
        cairo_set_source_surface(cr, src, (ow - sw) / (2.0 * sc), (oh - sh) / (2.0 * sc));
    } else {
        cairo_scale(cr, sc, sc);
        cairo_set_source_surface(cr, src, 0, 0);
    }
    cairo_paint(cr);
    cairo_destroy(cr);
    cairo_surface_destroy(src);
    return dst;
}

static cairo_surface_t *lp_thumb_get(struct launcher_panel *lp, const char *path)
{
    unsigned long oldest_age = ~0UL;
    int oldest = -1, free_slot = -1;
    for (int i = 0; i < LP_THUMB_SLOTS; i++) {
        if (!lp->thumbs[i].used) { if (free_slot < 0) free_slot = i; continue; }
        if (strcmp(lp->thumbs[i].path, path) == 0) {
            lp->thumbs[i].age = ++lp->thumb_tick;
            return lp->thumbs[i].surf;
        }
        if (lp->thumbs[i].age < oldest_age) { oldest_age = lp->thumbs[i].age; oldest = i; }
    }
    int slot = free_slot >= 0 ? free_slot : oldest;
    if (slot < 0) return NULL;
    cairo_surface_t *s = lp_decode_scaled(path, LP_THUMB_W, LP_THUMB_H, true);
    if (!s) {
        lp->thumbs[slot].used = false;
        return NULL;
    }
    if (lp->thumbs[slot].surf) cairo_surface_destroy(lp->thumbs[slot].surf);
    snprintf(lp->thumbs[slot].path, sizeof(lp->thumbs[slot].path), "%s", path);
    lp->thumbs[slot].surf = s;
    lp->thumbs[slot].used = true;
    lp->thumbs[slot].age = ++lp->thumb_tick;
    return s;
}

static cairo_surface_t *lp_preview_get(struct launcher_panel *lp, const char *path)
{
    if (!path || !path[0]) return NULL;
    if (lp->preview && strcmp(lp->preview_path, path) == 0) return lp->preview;
    if (lp->preview) { cairo_surface_destroy(lp->preview); lp->preview = NULL; }
    lp->preview_path[0] = '\0';
    cairo_surface_t *s = lp_decode_scaled(path, (int)LP_PREVIEW_W, (int)LP_PREVIEW_H, false);
    if (!s) return NULL;
    lp->preview = s;
    snprintf(lp->preview_path, sizeof(lp->preview_path), "%s", path);
    return s;
}

static void lp_draw(struct panel *p, cairo_t *cr, int w, int h)
{
    struct launcher_panel *lp = p->userdata;
    struct config defcfg;
    config_defaults(&defcfg);
    const struct theme_config *th = lp->cfg ? &lp->cfg->theme : &defcfg.theme;

    /* the layer surface is opaque, so paint the background over everything */
    cairo_save(cr);
    cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
    cairo_set_source_rgba(cr, th->panel_background.r, th->panel_background.g, th->panel_background.b, 1.0);
    cairo_paint(cr);
    cairo_restore(cr);

    const struct config *cfg = lp->cfg;
    const char *family = (cfg && cfg->font.family[0]) ? cfg->font.family : "sans-serif";
    double fsize = (cfg && cfg->font.size > 0) ? cfg->font.size : 13.0;
    if (!lp->layout) {
        lp->layout = pango_cairo_create_layout(cr);
        lp->small = pango_cairo_create_layout(cr);
    }
    PangoFontDescription *fd = pango_font_description_new();
    pango_font_description_set_family(fd, family);
    pango_font_description_set_size(fd, (int)(fsize * PANGO_SCALE));
    pango_layout_set_font_description(lp->layout, fd);
    pango_font_description_set_size(fd, (int)((fsize - 2.0) * PANGO_SCALE));
    pango_layout_set_font_description(lp->small, fd);
    pango_font_description_free(fd);
    pango_layout_set_width(lp->layout, -1);
    pango_layout_set_width(lp->small, -1);
    pango_layout_set_ellipsize(lp->layout, PANGO_ELLIPSIZE_NONE);
    pango_layout_set_ellipsize(lp->small, PANGO_ELLIPSIZE_NONE);

    double content_x = lp_content_x0();
    double content_w = lp_content_w(w);

    /* ---- category sidebar (Kanso LauncherPopup) ---- */
    lp->n_cats = lp_collect_cats(lp, lp->cats);
    int eff_cat = launcher_effective_category(lp->launcher);
    double side_h = LP_CAT_H - 4.0;
    for (int slot = 0; slot < lp->n_cats; slot++) {
        int cat = lp->cats[slot];
        double cy = lp_cat_y(slot);
        bool active = cat == eff_cat;
        bool hover = cat == lp->hover_cat;
        if (active) {
            cairo_set_source_rgba(cr, th->primary.r, th->primary.g, th->primary.b, 0.22);
            round_rect(cr, LP_PAD, cy, LP_SIDEBAR_W, side_h, 8.0);
            cairo_fill(cr);
            cairo_set_source_rgba(cr, th->primary.r, th->primary.g, th->primary.b, 0.95);
            round_rect(cr, LP_PAD + 1.0, cy + 5.0, 3.0, side_h - 10.0, 1.5);
            cairo_fill(cr);
        } else if (hover) {
            cairo_set_source_rgba(cr, th->surface_variant.r, th->surface_variant.g,
                                  th->surface_variant.b, 0.30);
            round_rect(cr, LP_PAD, cy, LP_SIDEBAR_W, side_h, 8.0);
            cairo_fill(cr);
        }

        const char *label = launcher_category_label(cat);
        char cnt[16];
        snprintf(cnt, sizeof(cnt), "%d", launcher_category_count(lp->launcher, cat));
        pango_layout_set_text(lp->small, cnt, -1);
        int cw = 0, ch = 0;
        pango_layout_get_pixel_size(lp->small, &cw, &ch);
        double count_x = LP_PAD + LP_SIDEBAR_W - 9.0 - cw;
        cairo_set_source_rgba(cr, th->foreground.r, th->foreground.g, th->foreground.b,
                              active ? 0.95 : 0.55);
        cairo_move_to(cr, count_x, cy + (side_h - ch) / 2.0);
        pango_cairo_show_layout(cr, lp->small);

        double label_w = count_x - (LP_PAD + 12.0) - 6.0;
        if (label_w < 10.0) label_w = 10.0;
        pango_layout_set_text(lp->layout, label, -1);
        pango_layout_set_width(lp->layout, (int)(label_w * PANGO_SCALE));
        pango_layout_set_ellipsize(lp->layout, PANGO_ELLIPSIZE_END);
        int lw = 0, lh = 0;
        pango_layout_get_pixel_size(lp->layout, &lw, &lh);
        cairo_set_source_rgba(cr, th->foreground.r, th->foreground.g, th->foreground.b,
                              active ? 1.0 : 0.82);
        cairo_move_to(cr, LP_PAD + 12.0, cy + (side_h - lh) / 2.0);
        pango_cairo_show_layout(cr, lp->layout);
        pango_layout_set_width(lp->layout, -1);
        pango_layout_set_ellipsize(lp->layout, PANGO_ELLIPSIZE_NONE);
    }
    /* vertical divider between sidebar and content */
    cairo_set_source_rgba(cr, th->surface_variant.r, th->surface_variant.g,
                          th->surface_variant.b, 0.35);
    cairo_rectangle(cr, LP_PAD + LP_SIDEBAR_W + LP_SIDEBAR_GAP / 2.0, LP_PAD,
                    1.0, h - 2 * LP_PAD);
    cairo_fill(cr);

    /* ---- search input row ---- */
    double iy = LP_PAD;
    cairo_set_source_rgba(cr, th->surface_variant.r, th->surface_variant.g, th->surface_variant.b, 0.25);
    round_rect(cr, content_x, iy, content_w, LP_INPUT_H, 8.0);
    cairo_fill(cr);

    if (lp->query[0]) {
        char buf[160];
        snprintf(buf, sizeof(buf), "%s|", lp->query);
        pango_layout_set_text(lp->layout, buf, -1);
        cairo_set_source_rgba(cr, th->foreground.r, th->foreground.g, th->foreground.b, 1.0);
    } else {
        pango_layout_set_text(lp->layout, "Buscar aplicaciones\xE2\x80\xA6", -1);
        cairo_set_source_rgba(cr, th->foreground.r, th->foreground.g, th->foreground.b, 0.45);
    }
    int th_hi = 0;
    pango_layout_get_pixel_size(lp->layout, NULL, &th_hi);
    cairo_move_to(cr, content_x + 14.0, iy + (LP_INPUT_H - th_hi) / 2.0);
    pango_cairo_show_layout(cr, lp->layout);

    /* ---- result rows ---- */
    lp->row_x0 = content_x;
    bool wp = lp->wp_mode && lp->count > 0;
    lp->row_w = wp ? content_w - LP_PREVIEW_W - 14.0 : content_w;
    lp->row_y0 = lp_row_y0();
    lp->visible_rows = lp_visible_rows_for(h);
    lp_clamp_scroll(lp, h);

    double rows_h = h - LP_PAD - lp->row_y0;
    if (rows_h > 0) {
        cairo_save(cr);
        cairo_rectangle(cr, lp->row_x0, lp->row_y0, lp->row_w, rows_h);
        cairo_clip(cr);
    }

    int first = lp->scroll;
    int last = first + lp->visible_rows;
    if (last > lp->count) last = lp->count;
    for (int i = first; i < last; i++) {
        double ry = lp->row_y0 + (i - first) * LP_ROW_H;
        const struct launcher_result *r = &lp->results[i];
        const char *name = r->name;
        if (!name[0]) continue;
        bool sel = (i == lp->selected);
        if (sel) {
            cairo_set_source_rgba(cr, th->primary.r, th->primary.g, th->primary.b, 0.22);
            round_rect(cr, lp->row_x0, ry, lp->row_w, LP_ROW_H - 4.0, 6.0);
            cairo_fill(cr);
        }
        double icon_px = 20.0;
        double row_h = LP_ROW_H - 4.0;
        double text_x = lp->row_x0 + 10.0;
        double icon_y = ry + (row_h - icon_px) / 2.0;
        if (r->type == LR_WALLPAPER) {
            cairo_surface_t *thumb = r->data ? lp_thumb_get(lp, (const char *)r->data) : NULL;
            double tw = LP_THUMB_W, th2 = LP_THUMB_H;
            double ty = ry + (row_h - th2) / 2.0;
            if (thumb) {
                cairo_save(cr);
                round_rect(cr, text_x, ty, tw, th2, 5.0);
                cairo_clip(cr);
                cairo_set_source_surface(cr, thumb, text_x, ty);
                cairo_paint(cr);
                cairo_restore(cr);
            } else {
                cairo_set_source_rgba(cr, th->surface_variant.r, th->surface_variant.g,
                                      th->surface_variant.b, 0.55);
                round_rect(cr, text_x, ty, tw, th2, 5.0);
                cairo_fill(cr);
            }
            text_x += tw + 10.0;
        } else if (r->type == LR_APP) {
            cairo_surface_t *icon = launcher_icon_for(lp->launcher, i, (int)icon_px);
            if (icon) {
                cairo_set_source_surface(cr, icon, text_x, icon_y);
                cairo_paint(cr);
            } else {
                /* no raster icon: tidy initial-letter badge instead of
                 * dumping the raw icon name (e.g. "calamares") as text */
                cairo_set_source_rgba(cr, th->surface_variant.r, th->surface_variant.g,
                                      th->surface_variant.b, 0.55);
                round_rect(cr, text_x, icon_y, icon_px, icon_px, 6.0);
                cairo_fill(cr);
                char init[2] = { (char)toupper((unsigned char)name[0]), '\0' };
                pango_layout_set_text(lp->small, init, -1);
                int iw, ih;
                pango_layout_get_pixel_size(lp->small, &iw, &ih);
                cairo_set_source_rgba(cr, th->foreground.r, th->foreground.g,
                                      th->foreground.b, 0.9);
                cairo_move_to(cr, text_x + (icon_px - iw) / 2.0, icon_y + (icon_px - ih) / 2.0);
                pango_cairo_show_layout(cr, lp->small);
            }
            text_x += icon_px + 12.0;
        } else if (r->icon[0]) {
            /* provider glyph (emoji, calculator '=', run command '>') */
            pango_layout_set_text(lp->layout, r->icon, -1);
            cairo_set_source_rgba(cr, th->foreground.r, th->foreground.g, th->foreground.b, 0.95);
            cairo_move_to(cr, text_x, ry + (row_h - 16.0) / 2.0);
            pango_cairo_show_layout(cr, lp->layout);
            text_x += icon_px + 12.0;
        }

        double right = lp->row_x0 + lp->row_w - 8.0;
        if (r->type == LR_APP) {
            /* star: pinned to Favoritas */
            double star_cx = lp->row_x0 + lp->row_w - 22.0;
            double star_cy = ry + row_h / 2.0;
            right = star_cx - 16.0;
            bool fav = launcher_is_favorite(lp->launcher, r->app_index);
            pango_layout_set_text(lp->layout, fav ? "\xE2\x98\x85" : "\xE2\x98\x86", -1);
            int sw = 0, sh = 0;
            pango_layout_get_pixel_size(lp->layout, &sw, &sh);
            if (fav) cairo_set_source_rgba(cr, th->primary.r, th->primary.g, th->primary.b, 0.95);
            else cairo_set_source_rgba(cr, th->foreground.r, th->foreground.g,
                                       th->foreground.b, sel ? 0.75 : 0.40);
            cairo_move_to(cr, star_cx - sw / 2.0, star_cy - sh / 2.0);
            pango_cairo_show_layout(cr, lp->layout);
        }

        int avail = (int)(right - text_x);
        if (avail < 10) avail = 10;
        pango_layout_set_text(lp->layout, name, -1);
        int nw = 0, nh = 0;
        pango_layout_get_pixel_size(lp->layout, &nw, &nh);
        cairo_set_source_rgba(cr, th->foreground.r, th->foreground.g, th->foreground.b,
                              sel ? 1.0 : 0.85);
        if (r->desc[0] && nw + 16 < avail) {
            cairo_move_to(cr, text_x, ry + (row_h - nh) / 2.0);
            pango_cairo_show_layout(cr, lp->layout);
            double dx = text_x + nw + 12.0;
            int davail = (int)(right - dx);
            if (davail > 20) {
                cairo_set_source_rgba(cr, th->foreground.r, th->foreground.g,
                                      th->foreground.b, 0.55);
                pango_layout_set_text(lp->small, r->desc, -1);
                pango_layout_set_width(lp->small, davail * PANGO_SCALE);
                pango_layout_set_ellipsize(lp->small, PANGO_ELLIPSIZE_END);
                int dw = 0, dh = 0;
                pango_layout_get_pixel_size(lp->small, &dw, &dh);
                cairo_move_to(cr, dx, ry + (row_h - dh) / 2.0);
                pango_cairo_show_layout(cr, lp->small);
                pango_layout_set_width(lp->small, -1);
                pango_layout_set_ellipsize(lp->small, PANGO_ELLIPSIZE_NONE);
            }
        } else {
            pango_layout_set_width(lp->layout, avail * PANGO_SCALE);
            pango_layout_set_ellipsize(lp->layout, PANGO_ELLIPSIZE_END);
            pango_layout_get_pixel_size(lp->layout, &nw, &nh);
            cairo_move_to(cr, text_x, ry + (row_h - nh) / 2.0);
            pango_cairo_show_layout(cr, lp->layout);
            pango_layout_set_width(lp->layout, -1);
            pango_layout_set_ellipsize(lp->layout, PANGO_ELLIPSIZE_NONE);
        }
    }

    if (rows_h > 0) cairo_restore(cr);

    /* ---- wallpaper preview pane ---- */
    if (wp) {
        double pv_x = w - LP_PAD - LP_PREVIEW_W;
        double pv_y = lp->row_y0;
        double pv_w = LP_PREVIEW_W, pv_h = LP_PREVIEW_H;
        const char *selp = NULL;
        if (lp->selected >= 0 && lp->selected < lp->count)
            selp = (const char *)lp->results[lp->selected].data;
        cairo_surface_t *pv = selp ? lp_preview_get(lp, selp) : NULL;

        cairo_set_source_rgba(cr, th->surface_variant.r, th->surface_variant.g,
                              th->surface_variant.b, 0.35);
        round_rect(cr, pv_x, pv_y, pv_w, pv_h, 10.0);
        cairo_fill(cr);
        if (pv) {
            int sw = cairo_image_surface_get_width(pv);
            int sh = cairo_image_surface_get_height(pv);
            cairo_save(cr);
            round_rect(cr, pv_x, pv_y, pv_w, pv_h, 10.0);
            cairo_clip(cr);
            cairo_set_source_surface(cr, pv, pv_x + (pv_w - sw) / 2.0,
                                     pv_y + (pv_h - sh) / 2.0);
            cairo_paint(cr);
            cairo_restore(cr);
        }
        cairo_set_source_rgba(cr, th->primary.r, th->primary.g, th->primary.b, 0.5);
        cairo_set_line_width(cr, 1.0);
        round_rect(cr, pv_x + 0.5, pv_y + 0.5, pv_w - 1.0, pv_h - 1.0, 10.0);
        cairo_stroke(cr);

        if (selp) {
            const char *base = strrchr(selp, '/');
            base = base ? base + 1 : selp;
            pango_layout_set_text(lp->small, base, -1);
            pango_layout_set_width(lp->small, (int)(pv_w * PANGO_SCALE));
            pango_layout_set_ellipsize(lp->small, PANGO_ELLIPSIZE_END);
            cairo_set_source_rgba(cr, th->foreground.r, th->foreground.g, th->foreground.b, 0.8);
            cairo_move_to(cr, pv_x, pv_y + pv_h + 8.0);
            pango_cairo_show_layout(cr, lp->small);
            pango_layout_set_width(lp->small, -1);
            pango_layout_set_ellipsize(lp->small, PANGO_ELLIPSIZE_NONE);
        }
    }

    if (lp->count == 0) {
        const char *msg;
        if (lp->query[0]) msg = "Sin resultados";
        else if (eff_cat == LCAT_FAVORITES) msg = "A\xC3\xBAn no hay favoritas";
        else msg = "Sin aplicaciones";
        pango_layout_set_text(lp->small, msg, -1);
        cairo_set_source_rgba(cr, th->foreground.r, th->foreground.g, th->foreground.b, 0.55);
        cairo_move_to(cr, lp->row_x0 + 8.0, lp->row_y0 + 8.0);
        pango_cairo_show_layout(cr, lp->small);
        if (!lp->query[0] && eff_cat == LCAT_FAVORITES) {
            pango_layout_set_text(lp->small,
                                  "Marca apps con la estrella o Ctrl+D desde Todas", -1);
            cairo_set_source_rgba(cr, th->foreground.r, th->foreground.g, th->foreground.b, 0.4);
            cairo_move_to(cr, lp->row_x0 + 8.0, lp->row_y0 + 28.0);
            pango_cairo_show_layout(cr, lp->small);
        }
    }
}

static int lp_selected_app(struct launcher_panel *lp)
{
    if (!lp || lp->selected < 0 || lp->selected >= lp->count) return -1;
    const struct launcher_result *r = &lp->results[lp->selected];
    if (r->type != LR_APP) return -1;
    return r->app_index;
}

static bool lp_key(struct panel *p, uint32_t keysym, uint32_t modifiers)
{
    struct launcher_panel *lp = p->userdata;
    int logical_h = lp->panel.logical_h > 0 ? lp->panel.logical_h : LP_H;

    if ((modifiers & 1) && (keysym == 'd' || keysym == 'D')) {
        int ai = lp_selected_app(lp);
        if (ai >= 0) {
            launcher_toggle_favorite(lp->launcher, ai);
            lp_refresh_keep(lp, ai);
            panel_mark_dirty(p);
        }
        return true;
    }

    switch (keysym) {
        case 0xff1b: /* Escape */
            launcher_panel_hide(lp);
            return true;
        case 0xff8d: /* Return */
            if (lp->count > 0 && lp->selected >= 0 && lp->selected < lp->count)
                lp_activate(lp, lp->selected);
            return true;
        case 0xff09: /* Tab */
        case 0xfe20: /* ISO_Left_Tab */
            lp_cycle_category(lp, (keysym == 0xfe20 || (modifiers & 2)) ? -1 : 1);
            panel_mark_dirty(p);
            return true;
        case 0xff56: /* Page_Down */
        case 0xff55: /* Page_Up */
            if (lp->count > 0) {
                int step = lp->visible_rows > 1 ? lp->visible_rows : 1;
                if (keysym == 0xff55) step = -step;
                lp->selected += step;
                if (lp->selected < 0) lp->selected = 0;
                if (lp->selected >= lp->count) lp->selected = lp->count - 1;
                lp_clamp_scroll(lp, logical_h);
                panel_mark_dirty(p);
            }
            return true;
        case 0xff8a: /* Up */
            if (lp->count > 0) {
                lp->selected = (lp->selected - 1 + lp->count) % lp->count;
                lp_clamp_scroll(lp, logical_h);
            }
            panel_mark_dirty(p);
            return true;
        case 0xff54: /* Down */
            if (lp->count > 0) {
                lp->selected = (lp->selected + 1) % lp->count;
                lp_clamp_scroll(lp, logical_h);
            }
            panel_mark_dirty(p);
            return true;
        case 0xff08: /* Backspace */
            if (lp->query[0]) {
                size_t n = strlen(lp->query);
                lp->query[n - 1] = '\0';
                lp_refresh(lp);
                panel_mark_dirty(p);
            }
            return true;
        case 0xffff: /* Delete */
            if (!lp->query[0] &&
                launcher_effective_category(lp->launcher) == LCAT_FAVORITES) {
                int ai = lp_selected_app(lp);
                if (ai >= 0) {
                    launcher_remove_from_favorites(lp->launcher, ai);
                    lp_refresh_keep(lp, ai);
                    panel_mark_dirty(p);
                    return true;
                }
            }
            if (lp->query[0]) {
                lp->query[0] = '\0';
                lp_refresh(lp);
                panel_mark_dirty(p);
            }
            return true;
        default:
            break;
    }
    if (modifiers & (1 | 4)) return true; /* ignore other Ctrl/Alt chords */
    /* printable characters: ASCII range; shifted symbols arrive as their sym */
    if (keysym >= 0x20 && keysym <= 0x7e) {
        size_t n = strlen(lp->query);
        if (n + 2 < sizeof(lp->query)) {
            lp->query[n] = (char)keysym;
            lp->query[n + 1] = '\0';
            lp_refresh(lp);
            panel_mark_dirty(p);
        }
        return true;
    }
    return false;
}

static bool lp_click(struct panel *p, double x, double y)
{
    struct launcher_panel *lp = p->userdata;
    if (!lp->n_cats) lp->n_cats = lp_collect_cats(lp, lp->cats);

    /* category sidebar */
    if (x >= LP_PAD && x <= LP_PAD + LP_SIDEBAR_W && y >= lp_cat_y(0)) {
        int slot = (int)((y - lp_cat_y(0)) / LP_CAT_H);
        if (slot >= 0 && slot < lp->n_cats) {
            lp_select_category(lp, lp->cats[slot]);
            panel_mark_dirty(p);
            return true;
        }
        return false;
    }

    int logical_h = lp->panel.logical_h > 0 ? lp->panel.logical_h : LP_H;
    if (x < lp->row_x0 || x > lp->row_x0 + lp->row_w) return false;
    if (y < lp->row_y0 || y >= logical_h - LP_PAD) return false;
    int slot = (int)((y - lp->row_y0) / LP_ROW_H);
    if (slot < 0 || slot >= lp->visible_rows) return false;
    int row = lp->scroll + slot;
    if (row < 0 || row >= lp->count) return false;

    const struct launcher_result *r = &lp->results[row];
    if (r->type == LR_APP) {
        double star_cx = lp->row_x0 + lp->row_w - 22.0;
        if (x >= star_cx - 16.0 && x <= star_cx + 16.0) {
            int ai = r->app_index;
            launcher_toggle_favorite(lp->launcher, ai);
            lp_refresh_keep(lp, ai);
            panel_mark_dirty(p);
            return true;
        }
    }
    lp_activate(lp, row);
    return true;
}

static void lp_motion(struct panel *p, double x, double y)
{
    struct launcher_panel *lp = p->userdata;
    if (!lp->n_cats) lp->n_cats = lp_collect_cats(lp, lp->cats);

    int new_hover = -1;
    if (x >= LP_PAD && x <= LP_PAD + LP_SIDEBAR_W && y >= lp_cat_y(0)) {
        int slot = (int)((y - lp_cat_y(0)) / LP_CAT_H);
        if (slot >= 0 && slot < lp->n_cats) new_hover = lp->cats[slot];
    }
    if (new_hover != lp->hover_cat) {
        lp->hover_cat = new_hover;
        panel_mark_dirty(p);
    }
    if (new_hover >= 0) return;

    int logical_h = lp->panel.logical_h > 0 ? lp->panel.logical_h : LP_H;
    if (x < lp->row_x0 || x > lp->row_x0 + lp->row_w) return;
    if (y < lp->row_y0 || y >= logical_h - LP_PAD) return;
    int slot = (int)((y - lp->row_y0) / LP_ROW_H);
    if (slot < 0 || slot >= lp->visible_rows) return;
    int row = lp->scroll + slot;
    if (row >= 0 && row < lp->count && row != lp->selected) {
        lp->selected = row;
        panel_mark_dirty(p);
    }
}

struct launcher_panel *launcher_panel_create(struct wayland_ctx *ctx, struct launcher *l,
                                             const struct config **cfg, struct output *out)
{
    struct launcher_panel *lp = calloc(1, sizeof(*lp));
    if (!lp) return NULL;
    panel_init(&lp->panel, ctx);
    lp->launcher = l;
    lp->fallback_out = out;
    lp->cfg = cfg ? *cfg : NULL;
    lp->selected = 0;
    lp_refresh(lp);
    panel_set_callbacks(&lp->panel, lp_draw, lp_key, lp_click, lp_motion, lp);
    panel_set_no_bar_anchor(&lp->panel, true);
    return lp;
}

void launcher_panel_destroy(struct launcher_panel *lp)
{
    if (!lp) return;
    for (int i = 0; i < LP_THUMB_SLOTS; i++)
        if (lp->thumbs[i].surf) cairo_surface_destroy(lp->thumbs[i].surf);
    if (lp->preview) cairo_surface_destroy(lp->preview);
    panel_fini(&lp->panel);
    free(lp);
}

struct panel *launcher_panel_surface(struct launcher_panel *lp)
{
    return lp ? &lp->panel : NULL;
}

void launcher_panel_show(struct launcher_panel *lp, struct output *out)
{
    if (!lp) return;
    if (!out) out = lp->fallback_out;
    lp_prepare_open(lp);
    if (!panel_show(&lp->panel, out, LP_W, LP_H)) log_warn("launcher panel: show failed");
}

void launcher_panel_hide(struct launcher_panel *lp)
{
    if (!lp) return;
    panel_hide(&lp->panel);
}

void launcher_panel_show_query(struct launcher_panel *lp, struct output *out, const char *q)
{
    if (!lp) return;
    if (!out) out = lp->fallback_out;
    if (!panel_is_visible(&lp->panel)) {
        lp_prepare_open(lp);
        if (!panel_show(&lp->panel, out, LP_W, LP_H)) {
            log_warn("launcher panel: show failed");
            return;
        }
    }
    snprintf(lp->query, sizeof(lp->query), "%s", q ? q : "");
    lp_refresh(lp);
    lp->selected = 0;
    panel_mark_dirty(&lp->panel);
}

void launcher_panel_activate_index(struct launcher_panel *lp, int idx)
{
    if (!lp) return;
    if (idx < 0 || idx >= lp->count) return;
    lp_activate(lp, idx);
}

void launcher_panel_toggle(struct launcher_panel *lp, struct output *out)
{
    if (!lp) return;
    if (panel_is_visible(&lp->panel)) launcher_panel_hide(lp);
    else launcher_panel_show(lp, out);
}

bool launcher_panel_visible(struct launcher_panel *lp)
{
    return lp && panel_is_visible(&lp->panel);
}
bool launcher_panel_key_proxy(uint32_t keysym, uint32_t modifiers, void *userdata)
{
    struct launcher_panel *lp = userdata;
    if (!lp || !panel_is_visible(&lp->panel)) return false;
    return lp->panel.key(&lp->panel, keysym, modifiers);
}

void launcher_panel_toggle_proxy(void *userdata)
{
    struct launcher_panel *lp = userdata;
    if (!lp) return;
    struct output *out = lp->panel.out ? lp->panel.out : lp->fallback_out;
    launcher_panel_toggle(lp, out);
}

void launcher_panel_show_wallpapers_proxy(void *userdata)
{
    struct launcher_panel *lp = userdata;
    if (!lp) return;
    struct output *out = lp->panel.out ? lp->panel.out : lp->fallback_out;
    launcher_panel_show_query(lp, out, "fondos");
}
