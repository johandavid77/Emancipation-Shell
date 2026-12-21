#define _GNU_SOURCE
#include "core/surface_mgr.h"
#include "core/wayland.h"
#include "core/panel.h"
#include "compositors/niri_ipc.h"
#include "core/output.h"
#include "bar/bar.h"
#include "config/config.h"
#include "bar/workspaces.h"
#include "bar/backends.h"
#include "launcher/launcher.h"
#include "osd/osd.h"
#include "util/log.h"
#include "control/control_center.h"
#include "zwlr-layer-shell-v1-client-protocol.h"

#include <cairo.h>
#include <linux/input-event-codes.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/mman.h>

#define DEFAULT_BAR_HEIGHT 32
#define NAMESPACE "emancipation-shell"

/* ---- shm buffers --------------------------------------------------------- */

static void buf_release(void *data, struct wl_buffer *wl)
{
    (void)wl;
    struct shm_buf *b = data;
    b->busy = false;
}

static const struct wl_buffer_listener buf_listener = {
    .release = buf_release,
};

static void buf_destroy(struct shm_buf *b)
{
    if (b->wl) wl_buffer_destroy(b->wl);
    if (b->data) munmap(b->data, b->size);
    memset(b, 0, sizeof(*b));
}

static bool buf_create(struct wl_shm *shm, struct shm_buf *b, int w, int h)
{
    int stride = cairo_format_stride_for_width(CAIRO_FORMAT_ARGB32, w);
    size_t size = (size_t)stride * (size_t)h;
    int fd = memfd_create("emancipation-shm", MFD_CLOEXEC | MFD_ALLOW_SEALING);
    if (fd < 0) {
        log_err("memfd_create failed");
        return false;
    }
    if (ftruncate(fd, (off_t)size) < 0) {
        close(fd);
        return false;
    }
    void *data = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (data == MAP_FAILED) {
        close(fd);
        return false;
    }
    struct wl_shm_pool *pool = wl_shm_create_pool(shm, fd, (int32_t)size);
    b->wl = wl_shm_pool_create_buffer(pool, 0, w, h, stride, WL_SHM_FORMAT_ARGB8888);
    wl_shm_pool_destroy(pool);
    close(fd);
    b->data = data;
    b->size = size;
    b->width = w;
    b->height = h;
    b->busy = false;
    wl_buffer_add_listener(b->wl, &buf_listener, b);
    return true;
}

static struct shm_buf *get_free_buf(struct layer_surface *l, int w, int h)
{
    for (int i = 0; i < 2; i++) {
        struct shm_buf *b = &l->bufs[i];
        if (b->busy) continue;
        if (b->wl && (b->width != w || b->height != h)) buf_destroy(b);
        if (!b->wl && !buf_create(l->mgr->ctx->shm, b, w, h)) return NULL;
        return b;
    }
    return NULL; /* both in flight: draw again on release/frame */
}

/* ---- drawing ------------------------------------------------------------- */

static void layer_draw(struct layer_surface *l);

static void frame_done(void *data, struct wl_callback *cb, uint32_t t)
{
    (void)t;
    struct layer_surface *l = data;
    wl_callback_destroy(cb);
    l->frame_cb = NULL;
    if (l->dirty) layer_draw(l);
}

static const struct wl_callback_listener frame_listener = {
    .done = frame_done,
};

static void layer_draw(struct layer_surface *l)
{
    if (!l->configured || !l->surf || l->frame_cb) return;
    int scale = (l->out && l->out->scale > 0) ? l->out->scale : 1;
    int pw = l->width * scale;
    int ph = l->height * scale;
    if (pw <= 0 || ph <= 0) return;

    struct shm_buf *b = get_free_buf(l, pw, ph);
    if (!b) return; /* keep dirty, retried on next frame */

    cairo_surface_t *cs = cairo_image_surface_create_for_data(
        b->data, CAIRO_FORMAT_ARGB32, pw, ph,
        cairo_format_stride_for_width(CAIRO_FORMAT_ARGB32, pw));
    cairo_t *cr = cairo_create(cs);
    cairo_scale(cr, scale, scale);
    struct bar_ctx bctx = {
        .cfg = l->mgr->cfg,
        .wm = l->mgr->wm,
        .sys = l->mgr->sys,
        .bk = l->mgr->backends,
        .niri = l->mgr->niri,
        .systray = l->mgr->systray,
        .launcher = l->mgr->launcher,
        .notify = l->mgr->notify,
        .output = l->out ? l->out->wl : NULL,
        .hover_x = l->hover_x,
    };
    bar_draw(cr, l->width, l->height, &bctx, &l->hits);
    cairo_destroy(cr);
    cairo_surface_flush(cs);
    cairo_surface_destroy(cs);

    wl_surface_set_buffer_scale(l->surf, scale);
    wl_surface_attach(l->surf, b->wl, 0, 0);
    wl_surface_damage_buffer(l->surf, 0, 0, pw, ph);
    l->frame_cb = wl_surface_frame(l->surf);
    wl_callback_add_listener(l->frame_cb, &frame_listener, l);
    wl_surface_commit(l->surf);
    b->busy = true;
    l->dirty = false;
}

/* ---- layer surface ------------------------------------------------------- */

static void layer_destroy(struct layer_surface *l)
{
    if (l->frame_cb) wl_callback_destroy(l->frame_cb);
    if (l->ls) zwlr_layer_surface_v1_destroy(l->ls);
    if (l->surf) wl_surface_destroy(l->surf);
    buf_destroy(&l->bufs[0]);
    buf_destroy(&l->bufs[1]);
    wl_list_remove(&l->link);
    free(l);
}

static void ls_configure(void *data, struct zwlr_layer_surface_v1 *ls,
                         uint32_t serial, uint32_t w, uint32_t h)
{
    struct layer_surface *l = data;
    zwlr_layer_surface_v1_ack_configure(ls, serial);
    l->width = w > 0 ? (int)w : (l->out && l->out->w > 0 ? l->out->w : 1);
    l->height = h > 0 ? (int)h : l->mgr->bar_height;
    l->configured = true;
    l->dirty = true;
    layer_draw(l);
}

static void ls_closed(void *data, struct zwlr_layer_surface_v1 *ls)
{
    (void)ls;
    struct layer_surface *l = data;
    log_info("layer surface closed by compositor");
    layer_destroy(l);
}

static const struct zwlr_layer_surface_v1_listener ls_listener = {
    .configure = ls_configure,
    .closed = ls_closed,
};

static struct layer_surface *find_layer(struct surface_mgr *mgr, struct output *out)
{
    struct layer_surface *l;
    wl_list_for_each(l, &mgr->layers, link) {
        if (l->out == out) return l;
    }
    return NULL;
}

static void layer_apply_geometry(struct surface_mgr *mgr, struct layer_surface *l)
{
    const struct bar_config *bc = mgr->cfg ? &mgr->cfg->bar : NULL;
    int mg = 0;
    if (bc && bc->design != BAR_DESIGN_CLASSIC && bc->margin > 0) mg = bc->margin;
    bool collapsed = bc && bc->autohide && !l->revealed;
    int h = collapsed ? 4 : mgr->bar_height + 2 * mg;

    uint32_t anchor = ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT | ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT;
    if (bc && bc->position == BAR_POS_BOTTOM)
        anchor |= ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM;
    else
        anchor |= ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP;

    zwlr_layer_surface_v1_set_anchor(l->ls, anchor);
    zwlr_layer_surface_v1_set_size(l->ls, 0, (uint32_t)h);
    zwlr_layer_surface_v1_set_exclusive_zone(l->ls, collapsed ? 0 : h);
}

/* ---- public -------------------------------------------------------------- */

void surface_mgr_init(struct surface_mgr *mgr, struct wayland_ctx *ctx, struct wl_list *outputs)
{
    memset(mgr, 0, sizeof(*mgr));
    mgr->ctx = ctx;
    mgr->outputs = outputs;
    mgr->bar_height = DEFAULT_BAR_HEIGHT;
    wl_list_init(&mgr->layers);
}

void surface_mgr_fini(struct surface_mgr *mgr)
{
    struct layer_surface *l, *tmp;
    wl_list_for_each_safe(l, tmp, &mgr->layers, link) {
        layer_destroy(l);
    }
}

void surface_mgr_set_sources(struct surface_mgr *mgr, const struct config *cfg, struct workspace_manager *wm)
{
    mgr->cfg = cfg;
    mgr->wm = wm;
    if (cfg && cfg->bar.height > 0) mgr->bar_height = cfg->bar.height;
}

void surface_mgr_on_output_added(struct surface_mgr *mgr, struct output *out)
{
    if (!mgr || !out) return;
    /* globals may be announced before layer_shell/shm; main retries after
     * the initial roundtrip */
    if (!mgr->ctx->layer_shell || !mgr->ctx->compositor || !mgr->ctx->shm) return;
    if (mgr->cfg && !mgr->cfg->bar.visible) return;
    if (find_layer(mgr, out)) return;

    struct layer_surface *l = calloc(1, sizeof(*l));
    if (!l) return;
    l->mgr = mgr;
    l->out = out;
    l->hover_x = -1;
    l->revealed = !(mgr->cfg && mgr->cfg->bar.autohide); /* autohide starts collapsed */
    l->surf = wl_compositor_create_surface(mgr->ctx->compositor);
    l->ls = zwlr_layer_shell_v1_get_layer_surface(mgr->ctx->layer_shell, l->surf, out->wl,
                                                  ZWLR_LAYER_SHELL_V1_LAYER_TOP, NAMESPACE);
    zwlr_layer_surface_v1_add_listener(l->ls, &ls_listener, l);
    layer_apply_geometry(mgr, l);
    /* the bar never takes keyboard focus */
    zwlr_layer_surface_v1_set_keyboard_interactivity(l->ls, 0);
    wl_surface_commit(l->surf); /* initial commit without buffer -> configure */
    wl_list_insert(&mgr->layers, &l->link);
    log_info("bar surface created (output global %u, height %d)", out->global_name, mgr->bar_height);
}

void surface_mgr_on_output_removed(struct surface_mgr *mgr, struct output *out)
{
    if (!mgr || !out) return;
    struct layer_surface *l = find_layer(mgr, out);
    if (l) {
        layer_destroy(l);
        log_info("bar surface removed (output global %u)", out->global_name);
    }
}

void surface_mgr_apply_config(struct surface_mgr *mgr, const struct config *cfg)
{
    if (!mgr || !cfg) return;
    mgr->cfg = cfg;
    if (!cfg->bar.visible) {
        surface_mgr_fini(mgr);
        return;
    }
    int new_h = cfg->bar.height > 0 ? cfg->bar.height : DEFAULT_BAR_HEIGHT;
    mgr->bar_height = new_h;

    struct output *out;
    wl_list_for_each(out, mgr->outputs, link) {
        surface_mgr_on_output_added(mgr, out); /* no-op if it exists */
    }
    struct layer_surface *l;
    wl_list_for_each(l, &mgr->layers, link) {
        /* design/position/margin may have changed even if the height did not */
        l->revealed = !cfg->bar.autohide;
        layer_apply_geometry(mgr, l);
        wl_surface_commit(l->surf); /* compositor answers with configure */
        l->dirty = true;
        layer_draw(l);
    }
}

void surface_mgr_request_redraw(struct surface_mgr *mgr)
{
    if (!mgr) return;
    struct layer_surface *l;
    wl_list_for_each(l, &mgr->layers, link) {
        l->dirty = true;
        layer_draw(l);
    }
}

void surface_mgr_set_sysinfo(struct surface_mgr *mgr, const struct sysinfo_state *sys)
{
    if (mgr) mgr->sys = sys;
}

struct wl_surface *surface_mgr_primary_surface(struct surface_mgr *mgr)
{
    if (!mgr) return NULL;
    struct layer_surface *l;
    wl_list_for_each(l, &mgr->layers, link) {
        if (l->surf) return l->surf;
    }
    return NULL;
}

void surface_mgr_set_backends(struct surface_mgr *mgr, const struct backends_state *bk)
{
    if (mgr) mgr->backends = bk;
}

void surface_mgr_set_systray(struct surface_mgr *mgr, struct systray *st)
{
    if (mgr) mgr->systray = st;
}

static struct panel *find_panel(struct surface_mgr *mgr, struct wl_surface *surf)
{
    for (int i = 0; i < mgr->n_panels; i++) {
        if (mgr->panels[i] && mgr->panels[i]->surf == surf && panel_is_visible(mgr->panels[i]))
            return mgr->panels[i];
    }
    return NULL;
}

static struct layer_surface *find_by_surface(struct surface_mgr *mgr, struct wl_surface *surf)
{
    struct layer_surface *l;
    wl_list_for_each(l, &mgr->layers, link) {
        if (l->surf == surf) return l;
    }
    return NULL;
}

bool surface_mgr_pointer_motion(struct surface_mgr *mgr, struct wl_surface *surf, double x, double y)
{
    struct panel *pn = find_panel(mgr, surf);
    if (pn) {
        pn->hover_x = x;
        pn->hover_y = y;
        if (pn->motion) pn->motion(pn, x, y);
        return true;
    }
    struct layer_surface *l = find_by_surface(mgr, surf);
    if (!l) return false;
    if (mgr->cfg && mgr->cfg->bar.autohide && !l->revealed) {
        l->revealed = true;
        layer_apply_geometry(mgr, l);
        wl_surface_commit(l->surf);
    }
    const struct bar_hit *before = bar_hit_at(&l->hits, l->hover_x);
    const struct bar_hit *now = bar_hit_at(&l->hits, x);
    l->hover_x = x;
    if (before != now) { /* only repaint when the hovered item changes */
        l->dirty = true;
        layer_draw(l);
    }
    return now != NULL;
}

void surface_mgr_pointer_leave(struct surface_mgr *mgr, struct wl_surface *surf)
{
    if (find_panel(mgr, surf)) return;
    struct layer_surface *l = find_by_surface(mgr, surf);
    if (!l) return;
    bool had = bar_hit_at(&l->hits, l->hover_x) != NULL;
    l->hover_x = -1;
    if (had) {
        l->dirty = true;
        layer_draw(l);
    }
    /* Autohide collapse is handled by surface_mgr_sync_bar_reveal(): it keeps
     * the bar up while a popup is open and drops it once the pointer is gone. */
}

void surface_mgr_pointer_click(struct surface_mgr *mgr, struct wl_surface *surf, double x, double y,
                               uint32_t button)
{
    struct panel *pn = find_panel(mgr, surf);
    if (pn) {
        if (pn->click) pn->click(pn, x, y);
        return;
    }

    /* Right click: workspaces toggles overview (Kanso behavior), otherwise
     * the quick settings (control center). */
    if (button == BTN_RIGHT) {
        struct layer_surface *lrc = find_by_surface(mgr, surf);
        const struct bar_hit *hrc = lrc ? bar_hit_at(&lrc->hits, x) : NULL;
        surface_mgr_hide_all_panels(mgr);
        if (hrc && hrc->kind == BAR_HIT_WORKSPACE && mgr->on_overview)
            mgr->on_overview(mgr->on_overview_userdata);
        else if (mgr->on_control_center)
            mgr->on_control_center(mgr->on_control_center_userdata);
        return;
    }

    struct layer_surface *l = find_by_surface(mgr, surf);
    const struct bar_hit *hit = l ? bar_hit_at(&l->hits, x) : NULL;

    /* Close popups before acting. Clicking another bar module continues so it
     * opens in a single click; clicking the same module (or empty space) just
     * closes the current popup. */
    bool had_visible = false;
    bool same_module = false;
    for (int i = 0; i < mgr->n_panels; i++) {
        struct panel *p = mgr->panels[i];
        if (!p || p->persistent || !panel_is_visible(p)) continue;
        had_visible = true;
        if (hit && p->origin_hit == (int)hit->kind) same_module = true;
    }
    if (had_visible) {
        surface_mgr_hide_all_panels(mgr);
        if (same_module) return;
    }
    if (!l) return;
    if (!hit) {
        /* Empty stretch of bar: the left click toggles the Kanso sidebar. */
        if (mgr->on_sidebar) mgr->on_sidebar(mgr->on_sidebar_userdata);
        return;
    }

    {
        bool was_visible[SURFACE_MGR_MAX_PANELS];
        for (int i = 0; i < mgr->n_panels; i++)
            was_visible[i] = mgr->panels[i] && panel_is_visible(mgr->panels[i]);

        if (hit->kind == BAR_HIT_WORKSPACE) workspaces_activate(mgr->wm, hit->ref);
        if (hit->kind == BAR_HIT_LAUNCHER) {
            if (mgr->on_launcher) mgr->on_launcher(mgr->on_launcher_userdata);
            log_info("launcher toggled");
        }
        if ((hit->kind == BAR_HIT_CLOCK || hit->kind == BAR_HIT_DATE) && mgr->on_calendar) {
            mgr->on_calendar(mgr->on_calendar_userdata);
            log_info("calendar toggled");
        }
        if (hit->kind == BAR_HIT_CONTROL_CENTER && mgr->on_control_center) {
            mgr->on_control_center(mgr->on_control_center_userdata);
            log_info("control center toggled");
        }
        if (hit->kind == BAR_HIT_NETWORK && mgr->on_network) {
            mgr->on_network(mgr->on_network_userdata);
            log_info("network popup toggled");
        }
        if (hit->kind == BAR_HIT_BLUETOOTH && mgr->on_bluetooth) {
            mgr->on_bluetooth(mgr->on_bluetooth_userdata);
            log_info("bluetooth popup toggled");
        }
        if (hit->kind == BAR_HIT_POWER && mgr->on_power) {
            mgr->on_power(mgr->on_power_userdata);
            log_info("power menu toggled");
        }
        if (hit->kind == BAR_HIT_NOTIFICATIONS && mgr->on_notifications) {
            mgr->on_notifications(mgr->on_notifications_userdata);
            log_info("notifications toggled");
        }
        if (hit->kind == BAR_HIT_WINDOWLIST && mgr->on_windowlist) {
            mgr->on_windowlist(mgr->on_windowlist_userdata);
            log_info("window list toggled");
        }
        if (hit->kind == BAR_HIT_CONFIG_DOCK && mgr->on_config_dock) {
            mgr->on_config_dock(mgr->on_config_dock_userdata);
            log_info("config dock toggled");
        }
        if (hit->kind == BAR_HIT_CONFIG_SETTINGS && mgr->on_config_settings) {
            mgr->on_config_settings(mgr->on_config_settings_userdata);
            log_info("settings opened from bar");
        }
        if (hit->kind == BAR_HIT_SIDEBAR && mgr->on_sidebar) {
            mgr->on_sidebar(mgr->on_sidebar_userdata);
            log_info("sidebar toggled");
        }
        if (hit->kind == BAR_HIT_OVERVIEW && mgr->on_overview) {
            mgr->on_overview(mgr->on_overview_userdata);
            log_info("overview toggled");
        }
        if (hit->kind == BAR_HIT_SNAP && mgr->on_snap) {
            mgr->on_snap(mgr->on_snap_userdata);
            log_info("snap layouts toggled");
        }
        if (hit->kind == BAR_HIT_TASKBAR && mgr->niri) {
            const struct niri_window *w = niri_ipc_window(mgr->niri, (int)(intptr_t)hit->ref);
            if (w) {
                if (!w->focused) {
                    niri_ipc_focus(mgr->niri, w->id);
                } else {
                    /* focused window: toggle maximize/restore, never close */
                    niri_ipc_action(mgr->niri, "MaximizeColumn");
                }
            }
            log_info("taskbar clicked");
        }
        if (hit->kind == BAR_HIT_KBD) { 
            pid_t pid = fork(); if (pid==0){ setsid(); execl("/bin/sh","sh","-c","echo 'KBD'",NULL); _exit(0);} 
        }

        /* Panels opened by a module should drop down under that module, the
         * way Kanso anchors its popups to the measured bar item. */
        bool anchor_kind = hit->kind == BAR_HIT_CONTROL_CENTER ||
                           hit->kind == BAR_HIT_NETWORK ||
                           hit->kind == BAR_HIT_BLUETOOTH ||
                           hit->kind == BAR_HIT_CLOCK ||
                           hit->kind == BAR_HIT_DATE ||
                           hit->kind == BAR_HIT_CONFIG_DOCK ||
                           hit->kind == BAR_HIT_NOTIFICATIONS;
        if (anchor_kind) {
            double cx = (hit->x0 + hit->x1) / 2.0;
            bool bottom = mgr->cfg && mgr->cfg->bar.position == BAR_POS_BOTTOM;
            int boff = mgr->bar_height;
            if (mgr->cfg && mgr->cfg->bar.design != BAR_DESIGN_CLASSIC)
                boff += 2 * mgr->cfg->bar.margin;
            for (int i = 0; i < mgr->n_panels; i++) {
                struct panel *p = mgr->panels[i];
                if (p && !p->no_bar_anchor && !was_visible[i] && panel_is_visible(p))
                    panel_set_bar_anchor(p, cx, bottom, boff);
            }
        }
        /* Remember which module opened each new popup so a second click on the
         * same module toggles it off without reopening. */
        for (int i = 0; i < mgr->n_panels; i++) {
            struct panel *p = mgr->panels[i];
            if (p && !was_visible[i] && panel_is_visible(p))
                p->origin_hit = (int)hit->kind;
        }
    }
}

void surface_mgr_pointer_scroll(struct surface_mgr *mgr, struct wl_surface *surf, double x, int dir)
{
    struct panel *pn = find_panel(mgr, surf);
    if (pn) {
        if (pn->scroll) pn->scroll(pn, pn->hover_x, pn->hover_y, dir);
        return;
    }
    struct layer_surface *l = find_by_surface(mgr, surf);
    if (!l) return;
    /* Kanso splits the bar in thirds for the wheel: brightness on the left,
     * workspaces in the middle and volume on the right. */
    double w = l->width > 0 ? (double)l->width : (l->out ? (double)l->out->w : 0.0);
    double third = w / 3.0;
    if (w > 0 && x < third) {
        if (mgr->backends) {
            struct backends_state *bk = (struct backends_state *)mgr->backends;
            backends_brightness_step(bk, dir * 5);
            if (mgr->osd) osd_show(mgr->osd, OSD_BRIGHTNESS, bk->br_pct >= 0 ? bk->br_pct : 50);
            surface_mgr_request_redraw(mgr);
            return;
        }
    } else if (w > 0 && x > 2.0 * third) {
        if (mgr->backends) {
            struct backends_state *bk = (struct backends_state *)mgr->backends;
            backends_volume_step(bk, dir * 5);
            if (mgr->osd) osd_show(mgr->osd, OSD_VOLUME, bk->vol_pct >= 0 ? bk->vol_pct : 50);
            surface_mgr_request_redraw(mgr);
            return;
        }
    }
    workspaces_step(mgr->wm, l->out ? l->out->wl : NULL, dir);
}

void surface_mgr_mark_dirty_all(struct surface_mgr *mgr)
{
    struct layer_surface *l;
    if (!mgr) return;
    wl_list_for_each(l, &mgr->layers, link) {
        l->dirty = true;
        layer_draw(l);
    }
    for (int i = 0; i < mgr->n_panels; i++) {
        if (mgr->panels[i]) panel_mark_dirty(mgr->panels[i]);
    }
}

static bool mgr_any_panel_visible(struct surface_mgr *mgr)
{
    for (int i = 0; i < mgr->n_panels; i++) {
        struct panel *p = mgr->panels[i];
        if (p && !p->persistent && panel_is_visible(p)) return true;
    }
    return false;
}

void surface_mgr_sync_bar_reveal(struct surface_mgr *mgr)
{
    if (!mgr || !mgr->cfg || !mgr->cfg->bar.autohide) return;
    bool occupied = mgr_any_panel_visible(mgr);
    struct layer_surface *l;
    wl_list_for_each(l, &mgr->layers, link) {
        bool want = occupied || l->hover_x >= 0;
        if (want == l->revealed) continue;
        l->revealed = want;
        layer_apply_geometry(mgr, l);
        wl_surface_commit(l->surf);
    }
}
void surface_mgr_set_niri(struct surface_mgr *mgr, struct niri_ipc *n)
{
    if (mgr) mgr->niri = n;
}

void surface_mgr_set_osd(struct surface_mgr *mgr, struct osd *o)
{
    if (mgr) mgr->osd = o;
}

void surface_mgr_set_launcher(struct surface_mgr *mgr, struct launcher *launcher)
{
    if (mgr) mgr->launcher = launcher;
}

void surface_mgr_add_panel(struct surface_mgr *mgr, struct panel *p)
{
    if (!mgr || !p || mgr->n_panels >= SURFACE_MGR_MAX_PANELS) return;
    mgr->panels[mgr->n_panels++] = p;
}

bool surface_mgr_handle_key(struct surface_mgr *mgr, uint32_t keysym, uint32_t mods)
{
    for (int i = 0; i < mgr->n_panels; i++) {
        struct panel *p = mgr->panels[i];
        if (!p || !panel_is_visible(p)) continue;
        if (p->key) return p->key(p, keysym, mods);
        return false;
    }
    return false;
}

struct output *surface_mgr_first_output(struct surface_mgr *mgr)
{
    if (!mgr || !mgr->outputs || wl_list_empty(mgr->outputs)) return NULL;
    return wl_container_of(mgr->outputs->next, (struct output *)mgr->outputs->next, link);
}

void surface_mgr_set_calendar_toggle(struct surface_mgr *mgr, surface_mgr_launcher_fn fn, void *userdata)
{
    if (!mgr) return;
    mgr->on_calendar = fn;
    mgr->on_calendar_userdata = userdata;
}

void surface_mgr_set_launcher_toggle(struct surface_mgr *mgr, surface_mgr_launcher_fn fn, void *userdata)
{
    if (!mgr) return;
    mgr->on_launcher = fn;
    mgr->on_launcher_userdata = userdata;
}

void surface_mgr_set_control_center_toggle(struct surface_mgr *mgr, surface_mgr_launcher_fn fn, void *userdata)
{
    if (!mgr) return;
    mgr->on_control_center = fn;
    mgr->on_control_center_userdata = userdata;
}

void surface_mgr_set_network_toggle(struct surface_mgr *mgr, surface_mgr_launcher_fn fn, void *userdata)
{
    if (!mgr) return;
    mgr->on_network = fn;
    mgr->on_network_userdata = userdata;
}

void surface_mgr_set_bluetooth_toggle(struct surface_mgr *mgr, surface_mgr_launcher_fn fn, void *userdata)
{
    if (!mgr) return;
    mgr->on_bluetooth = fn;
    mgr->on_bluetooth_userdata = userdata;
}

void surface_mgr_set_power_toggle(struct surface_mgr *mgr, surface_mgr_launcher_fn fn, void *userdata)
{
    if (!mgr) return;
    mgr->on_power = fn;
    mgr->on_power_userdata = userdata;
}

void surface_mgr_set_notifications_toggle(struct surface_mgr *mgr, surface_mgr_launcher_fn fn, void *userdata)
{
    if (!mgr) return;
    mgr->on_notifications = fn;
    mgr->on_notifications_userdata = userdata;
}

void surface_mgr_set_windowlist_toggle(struct surface_mgr *mgr, surface_mgr_launcher_fn fn, void *userdata)
{
    if (!mgr) return;
    mgr->on_windowlist = fn;
    mgr->on_windowlist_userdata = userdata;
}

void surface_mgr_set_config_dock_toggle(struct surface_mgr *mgr, surface_mgr_launcher_fn fn, void *userdata)
{
    if (!mgr) return;
    mgr->on_config_dock = fn;
    mgr->on_config_dock_userdata = userdata;
}

void surface_mgr_set_config_settings_open(struct surface_mgr *mgr, surface_mgr_launcher_fn fn, void *userdata)
{
    if (!mgr) return;
    mgr->on_config_settings = fn;
    mgr->on_config_settings_userdata = userdata;
}

void surface_mgr_set_sidebar_toggle(struct surface_mgr *mgr, surface_mgr_launcher_fn fn, void *userdata)
{
    if (!mgr) return;
    mgr->on_sidebar = fn;
    mgr->on_sidebar_userdata = userdata;
}

void surface_mgr_set_overview_toggle(struct surface_mgr *mgr, surface_mgr_launcher_fn fn, void *userdata)
{
    if (!mgr) return;
    mgr->on_overview = fn;
    mgr->on_overview_userdata = userdata;
}

void surface_mgr_set_snap_toggle(struct surface_mgr *mgr, surface_mgr_launcher_fn fn, void *userdata)
{
    if (!mgr) return;
    mgr->on_snap = fn;
    mgr->on_snap_userdata = userdata;
}

void surface_mgr_set_notifications(struct surface_mgr *mgr, const struct notification_store *store)
{
    if (!mgr) return;
    mgr->notify = store;
    surface_mgr_request_redraw(mgr);
}


void surface_mgr_hide_all_panels(struct surface_mgr *mgr)
{
    if (!mgr) return;
    for (int i = 0; i < mgr->n_panels; i++) {
        struct panel *p = mgr->panels[i];
        if (p && !p->persistent && panel_is_visible(p)) {
            panel_hide(p);
        }
    }
}
