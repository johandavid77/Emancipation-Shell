#define _GNU_SOURCE
#include "wallpaper/wallpaper.h"
#include "core/output.h"
#include "core/wayland.h"
#include "zwlr-layer-shell-v1-client-protocol.h"
#include "util/log.h"
#include "third_party/stb/stb_image.h"

#include <cairo.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <time.h>
#include <ctype.h>
#include <stdint.h>
/* Natural, case-insensitive comparison so "fondo-2.png" sorts before
 * "fondo-10.png" instead of relying on plain ASCII order. */
static int strnatcasecmp_ci(const char *a, const char *b) {
    while (*a && *b) {
        unsigned char ca = (unsigned char)*a, cb = (unsigned char)*b;
        if (isdigit(ca) && isdigit(cb)) {
            while (*a == '0') a++;
            while (*b == '0') b++;
            const char *sa = a, *sb = b;
            while (isdigit((unsigned char)*a)) a++;
            while (isdigit((unsigned char)*b)) b++;
            size_t la = (size_t)(a - sa), lb = (size_t)(b - sb);
            if (la != lb) return la < lb ? -1 : 1;
            for (size_t i = 0; i < la; i++)
                if (sa[i] != sb[i]) return sa[i] - sb[i];
            continue;
        }
        ca = (unsigned char)tolower(ca);
        cb = (unsigned char)tolower(cb);
        if (ca != cb) return ca - cb;
        a++; b++;
    }
    return tolower((unsigned char)*a) - tolower((unsigned char)*b);
}

/* Only list formats this shell can actually decode (stb_image + cairo PNG
 * fallback). Listing .webp/.svg would produce dead entries that blank out the
 * desktop when reached by rotation. */
static bool is_image_ext(const char *name) {
    const char *p = strrchr(name, '.');
    if (!p) return false;
    const char *ext = p + 1;
    char e[16];
    int i = 0;
    for (; i < 15 && ext[i]; i++) e[i] = tolower((unsigned char)ext[i]);
    e[i] = '\0';
    return strcmp(e, "png") == 0 || strcmp(e, "jpg") == 0 || strcmp(e, "jpeg") == 0 ||
           strcmp(e, "bmp") == 0 || strcmp(e, "tga") == 0 || strcmp(e, "gif") == 0;
}

static int cmp_img(const void *a, const void *b) {
    const char *sa = *(const char **)a;
    const char *sb = *(const char **)b;
    return strnatcasecmp_ci(sa, sb);
}

#include <sys/mman.h>
#include <dirent.h>
#include <sys/stat.h>
#include <ctype.h>

struct wp_buf {
    struct wl_buffer *wl;
    void *data;
    size_t size;
    int width;
    int height;
    bool busy;
};

struct wallpaper {
    struct wayland_ctx *ctx;
    struct output *out;
    char path[512];
    char dir[512];
    enum wp_fill_mode fill;
    bool enabled;

    struct wl_surface *surf;
    struct zwlr_layer_surface_v1 *ls;
    struct wp_buf bufs[2];
    int w, h;             /* logical size */
    bool configured;
    bool visible;

    cairo_surface_t *image; /* decoded source, cached */
    char image_path[512];

    /* Crossfade between wallpapers. The scaled surfaces are cached for the
     * current output size so each fade frame is a plain composite, not a
     * full-image rescale of a 2K/4K wallpaper. */
    cairo_surface_t *scaled;      /* current image pre-scaled to the output */
    cairo_surface_t *scaled_src;  /* source surface the cache was built from */
    int scaled_w, scaled_h;
    enum wp_fill_mode scaled_fill;
    cairo_surface_t *prev;        /* outgoing image, freed when the fade ends */
    cairo_surface_t *prev_scaled; /* outgoing image pre-scaled */
    bool animating;
    long long anim_start_ms;
    int transition_ms;
    struct wl_callback *frame_cb;

    /* Solid color painted behind/without an image. */
    double fb_r, fb_g, fb_b;

    /* Notify the dynamic theme once per decoded image. */
    wallpaper_image_fn image_fn;
    void *image_ud;
    char notified_path[512];
};

static void wp_buf_release(void *data, struct wl_buffer *wl)
{
    (void)wl;
    struct wp_buf *b = data;
    b->busy = false;
}

static const struct wl_buffer_listener wp_buf_listener = {
    .release = wp_buf_release,
};

static void wp_buf_destroy(struct wp_buf *b)
{
    if (b->wl) wl_buffer_destroy(b->wl);
    if (b->data) munmap(b->data, b->size);
    memset(b, 0, sizeof(*b));
}

static bool wp_buf_create(struct wl_shm *shm, struct wp_buf *b, int w, int h)
{
    int stride = cairo_format_stride_for_width(CAIRO_FORMAT_ARGB32, w);
    size_t size = (size_t)stride * (size_t)h;
    int fd = memfd_create("emancipation-wallpaper", MFD_CLOEXEC);
    if (fd < 0) return false;
    if (ftruncate(fd, (off_t)size) < 0) { close(fd); return false; }
    void *data = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (data == MAP_FAILED) { close(fd); return false; }
    struct wl_shm_pool *pool = wl_shm_create_pool(shm, fd, (int32_t)size);
    b->wl = wl_shm_pool_create_buffer(pool, 0, w, h, stride, WL_SHM_FORMAT_ARGB8888);
    wl_shm_pool_destroy(pool);
    close(fd);
    if (!b->wl) { munmap(data, size); close(fd); return false; }
    b->data = data;
    b->size = size;
    b->width = w;
    b->height = h;
    b->busy = false;
    wl_buffer_add_listener(b->wl, &wp_buf_listener, b);
    return true;
}

static struct wp_buf *wp_free_buf(struct wallpaper *wp, int w, int h)
{
    for (int i = 0; i < 2; i++) {
        struct wp_buf *b = &wp->bufs[i];
        if (b->busy) continue;
        if (b->wl && (b->width != w || b->height != h)) wp_buf_destroy(b);
        if (!b->wl && !wp_buf_create(wp->ctx->shm, b, w, h)) return NULL;
        return b;
    }
    return NULL;
}

static long long wp_now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

/* Decode any raster format stb_image understands (png/jpg/bmp/tga/gif/psd/
 * hdr/pnm) into a cairo ARGB32 surface. Returns NULL on failure. */
static cairo_surface_t *wp_decode_stb(const char *path)
{
    int iw = 0, ih = 0, n = 0;
    stbi_uc *pix = stbi_load(path, &iw, &ih, &n, 4);
    if (!pix) return NULL;
    if (iw <= 0 || ih <= 0) { stbi_image_free(pix); return NULL; }
    cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, iw, ih);
    if (cairo_surface_status(s) != CAIRO_STATUS_SUCCESS) {
        cairo_surface_destroy(s);
        stbi_image_free(pix);
        return NULL;
    }
    unsigned char *data = cairo_image_surface_get_data(s);
    int stride = cairo_image_surface_get_stride(s);
    for (int y = 0; y < ih; y++) {
        uint32_t *dst = (uint32_t *)(data + (size_t)y * stride);
        stbi_uc *src = pix + (size_t)y * iw * 4;
        for (int x = 0; x < iw; x++) {
            uint32_t a = src[x * 4 + 3];
            /* cairo ARGB32 is premultiplied. */
            uint32_t r = (uint32_t)src[x * 4 + 0] * a / 255u;
            uint32_t g = (uint32_t)src[x * 4 + 1] * a / 255u;
            uint32_t b = (uint32_t)src[x * 4 + 2] * a / 255u;
            dst[x] = (a << 24) | (r << 16) | (g << 8) | b;
        }
    }
    cairo_surface_mark_dirty(s);
    stbi_image_free(pix);
    return s;
}

static void wp_invalidate_scaled(struct wallpaper *wp, bool include_prev)
{
    if (wp->scaled) { cairo_surface_destroy(wp->scaled); wp->scaled = NULL; }
    wp->scaled_src = NULL;
    if (include_prev && wp->prev_scaled) {
        cairo_surface_destroy(wp->prev_scaled);
        wp->prev_scaled = NULL;
    }
}

static cairo_surface_t *wp_load_image(struct wallpaper *wp)
{
    if (wp->image && strcmp(wp->image_path, wp->path) == 0) return wp->image;
    if (wp->image) { cairo_surface_destroy(wp->image); wp->image = NULL; }
    wp_invalidate_scaled(wp, false);
    wp->image_path[0] = '\0';
    if (!wp->path[0]) return NULL;

    cairo_surface_t *s = wp_decode_stb(wp->path);
    if (!s) {
        /* Fall back to cairo's built-in PNG reader. */
        cairo_surface_t *png = cairo_image_surface_create_from_png(wp->path);
        if (cairo_surface_status(png) == CAIRO_STATUS_SUCCESS) {
            s = png;
        } else {
            cairo_surface_destroy(png);
        }
    }
    if (!s) {
        log_warn("wallpaper: cannot load %s", wp->path);
        return NULL;
    }
    wp->image = s;
    snprintf(wp->image_path, sizeof(wp->image_path), "%s", wp->path);
    log_info("wallpaper loaded %s (%dx%d)", wp->path,
             cairo_image_surface_get_width(s), cairo_image_surface_get_height(s));
    if (wp->image_fn && strcmp(wp->notified_path, wp->path) != 0) {
        snprintf(wp->notified_path, sizeof(wp->notified_path), "%s", wp->path);
        wp->image_fn(wp->image_ud, wp->path);
    }
    return wp->image;
}

static void wp_blit(cairo_t *cr, int w, int h, cairo_surface_t *img, enum wp_fill_mode fill)
{
    if (!img) return;

    double iw = cairo_image_surface_get_width(img);
    double ih = cairo_image_surface_get_height(img);
    if (iw <= 0 || ih <= 0) return;

    double sx = w / iw, sy = h / ih;
    double scale;
    switch (fill) {
    case WP_FILL_STRETCH:
        cairo_save(cr);
        cairo_scale(cr, sx, sy);
        cairo_set_source_surface(cr, img, 0, 0);
        cairo_paint(cr);
        cairo_restore(cr);
        return;
    case WP_FILL_FIT:
        scale = sx < sy ? sx : sy;
        break;
    case WP_FILL_CENTER:
        scale = 1.0;
        break;
    case WP_FILL_REPEAT: {
        cairo_pattern_t *pat = cairo_pattern_create_for_surface(img);
        cairo_pattern_set_extend(pat, CAIRO_EXTEND_REPEAT);
        cairo_set_source(cr, pat);
        cairo_paint(cr);
        cairo_pattern_destroy(pat);
        return;
    }
    case WP_FILL_SPAN:
    case WP_FILL_CROP:
    default:
        scale = sx > sy ? sx : sy;
        break;
    }
    cairo_save(cr);
    cairo_translate(cr, (w - iw * scale) / 2.0, (h - ih * scale) / 2.0);
    cairo_scale(cr, scale, scale);
    cairo_set_source_surface(cr, img, 0, 0);
    cairo_paint(cr);
    cairo_restore(cr);
}

/* Render one source image into an output-sized ARGB32 surface exactly once.
 * During a crossfade each frame then only composites two equally sized
 * surfaces, with no image resampling or full-screen push_group allocation. */
static cairo_surface_t *wp_scale_surface(cairo_surface_t *img, int w, int h,
                                         int scale, enum wp_fill_mode fill)
{
    if (!img) return NULL;
    int pw = w * scale, ph = h * scale;
    if (pw <= 0 || ph <= 0) return NULL;
    cairo_surface_t *dst = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, pw, ph);
    if (cairo_surface_status(dst) != CAIRO_STATUS_SUCCESS) {
        cairo_surface_destroy(dst);
        return NULL;
    }
    cairo_t *cr = cairo_create(dst);
    cairo_scale(cr, scale, scale);
    wp_blit(cr, w, h, img, fill);
    cairo_destroy(cr);
    cairo_surface_flush(dst);
    return dst;
}

static cairo_surface_t *wp_current_scaled(struct wallpaper *wp, cairo_surface_t *cur,
                                          int scale, int pw, int ph)
{
    if (!cur) return NULL;
    if (wp->scaled && wp->scaled_src == cur && wp->scaled_w == pw &&
        wp->scaled_h == ph && wp->scaled_fill == wp->fill)
        return wp->scaled;
    if (wp->scaled) cairo_surface_destroy(wp->scaled);
    wp->scaled = wp_scale_surface(cur, wp->w, wp->h, scale, wp->fill);
    wp->scaled_src = wp->scaled ? cur : NULL;
    wp->scaled_w = pw;
    wp->scaled_h = ph;
    wp->scaled_fill = wp->fill;
    return wp->scaled;
}

static void wp_frame_done(void *data, struct wl_callback *cb, uint32_t time);

static const struct wl_callback_listener wp_frame_listener = {
    .done = wp_frame_done,
};

static void wp_draw(struct wallpaper *wp)
{
    if (!wp->configured || !wp->surf || !wp->ctx->shm) return;
    int scale = (wp->out && wp->out->scale > 0) ? wp->out->scale : 1;
    int pw = wp->w * scale;
    int ph = wp->h * scale;
    if (pw <= 0 || ph <= 0) return;

    struct wp_buf *b = wp_free_buf(wp, pw, ph);
    if (!b) return;

    cairo_surface_t *cs = cairo_image_surface_create_for_data(
        b->data, CAIRO_FORMAT_ARGB32, pw, ph,
        cairo_format_stride_for_width(CAIRO_FORMAT_ARGB32, pw));
    cairo_t *cr = cairo_create(cs);
    cairo_set_operator(cr, CAIRO_OPERATOR_OVER);

    cairo_set_source_rgb(cr, wp->fb_r, wp->fb_g, wp->fb_b);
    cairo_paint(cr);

    cairo_surface_t *cur = wp_load_image(wp);
    cairo_surface_t *cur_s = wp_current_scaled(wp, cur, scale, pw, ph);

    double t = 1.0;
    if (wp->animating && wp->transition_ms > 0) {
        long long el = wp_now_ms() - wp->anim_start_ms;
        t = (double)el / (double)wp->transition_ms;
        if (t > 1.0) t = 1.0;
        if (t < 0.0) t = 0.0;
    }

    if (wp->animating && wp->prev) {
        if (!wp->prev_scaled)
            wp->prev_scaled = wp_scale_surface(wp->prev, wp->w, wp->h, scale, wp->fill);
        if (wp->prev_scaled) {
            cairo_set_source_surface(cr, wp->prev_scaled, 0, 0);
            cairo_paint(cr);
        }
        if (cur_s && t > 0.0) {
            cairo_set_source_surface(cr, cur_s, 0, 0);
            cairo_paint_with_alpha(cr, t);
        }
    } else if (cur_s) {
        cairo_set_source_surface(cr, cur_s, 0, 0);
        cairo_paint(cr);
    }

    if (wp->animating && t >= 1.0) {
        wp->animating = false;
        if (wp->prev) { cairo_surface_destroy(wp->prev); wp->prev = NULL; }
        if (wp->prev_scaled) { cairo_surface_destroy(wp->prev_scaled); wp->prev_scaled = NULL; }
    }
    cairo_destroy(cr);
    cairo_surface_flush(cs);
    cairo_surface_destroy(cs);

    wl_surface_set_buffer_scale(wp->surf, scale);
    if (wp->animating) {
        wp->frame_cb = wl_surface_frame(wp->surf);
        wl_callback_add_listener(wp->frame_cb, &wp_frame_listener, wp);
    }
    wl_surface_attach(wp->surf, b->wl, 0, 0);
    wl_surface_damage_buffer(wp->surf, 0, 0, pw, ph);
    wl_surface_commit(wp->surf);
    b->busy = true;
}

static void wp_frame_done(void *data, struct wl_callback *cb, uint32_t time)
{
    (void)time;
    struct wallpaper *wp = data;
    if (wp->frame_cb == cb) wp->frame_cb = NULL;
    wl_callback_destroy(cb);
    if (wp->animating && wp->visible) wp_draw(wp);
}

static void wp_configure(void *data, struct zwlr_layer_surface_v1 *ls, uint32_t serial,
                         uint32_t w, uint32_t h)
{
    struct wallpaper *wp = data;
    zwlr_layer_surface_v1_ack_configure(ls, serial);
    if (w > 0) wp->w = (int)w;
    if (h > 0) wp->h = (int)h;
    wp_invalidate_scaled(wp, true);
    wp->configured = true;
    wp->visible = true;
    wp_draw(wp);
}

static void wp_closed(void *data, struct zwlr_layer_surface_v1 *ls)
{
    (void)ls;
    struct wallpaper *wp = data;
    log_info("wallpaper closed by compositor");
    wp->configured = false;
    wp->visible = false;
}

static const struct zwlr_layer_surface_v1_listener wp_ls_listener = {
    .configure = wp_configure,
    .closed = wp_closed,
};

static void wp_teardown(struct wallpaper *wp)
{
    if (wp->frame_cb) { wl_callback_destroy(wp->frame_cb); wp->frame_cb = NULL; }
    if (wp->ls) { zwlr_layer_surface_v1_destroy(wp->ls); wp->ls = NULL; }
    if (wp->surf) { wl_surface_destroy(wp->surf); wp->surf = NULL; }
    wp_buf_destroy(&wp->bufs[0]);
    wp_buf_destroy(&wp->bufs[1]);
    wp_invalidate_scaled(wp, true);
    if (wp->prev) { cairo_surface_destroy(wp->prev); wp->prev = NULL; }
    wp->animating = false;
    wp->configured = false;
    wp->visible = false;
}

static bool wp_create_surface(struct wallpaper *wp)
{
    if (!wp->ctx || !wp->ctx->layer_shell || !wp->ctx->compositor || !wp->ctx->shm) return false;
    if (wp->surf) return true;
    if (!wp->out) return false;
    wp->surf = wl_compositor_create_surface(wp->ctx->compositor);
    if (!wp->surf) return false;
    wp->ls = zwlr_layer_shell_v1_get_layer_surface(wp->ctx->layer_shell, wp->surf, wp->out->wl,
                                                   ZWLR_LAYER_SHELL_V1_LAYER_BACKGROUND,
                                                   "emancipation-wallpaper");
    zwlr_layer_surface_v1_add_listener(wp->ls, &wp_ls_listener, wp);
    zwlr_layer_surface_v1_set_anchor(wp->ls, ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP |
                                             ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM |
                                             ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT |
                                             ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT);
    zwlr_layer_surface_v1_set_exclusive_zone(wp->ls, -1);
    zwlr_layer_surface_v1_set_size(wp->ls, 0, 0);
    wl_surface_commit(wp->surf);
    return true;
}

struct wallpaper *wallpaper_create(struct wayland_ctx *ctx, struct output *out)
{
    if (!ctx || !out) return NULL;
    struct wallpaper *wp = calloc(1, sizeof(*wp));
    if (!wp) return NULL;
    wp->ctx = ctx;
    wp->out = out;
    wp->path[0] = '\0';
    wp->fill = WP_FILL_CROP;
    wp->transition_ms = 700;
    wp->fb_r = 0.0; wp->fb_g = 0.0; wp->fb_b = 0.0;
    log_debug("wallpaper created");
    return wp;
}

void wallpaper_destroy(struct wallpaper *wp)
{
    if (!wp) return;
    wp_teardown(wp);
    if (wp->frame_cb) { wl_callback_destroy(wp->frame_cb); wp->frame_cb = NULL; }
    if (wp->image) cairo_surface_destroy(wp->image);
    if (wp->prev) cairo_surface_destroy(wp->prev);
    wp_invalidate_scaled(wp, true);
    free(wp);
}

void wallpaper_set_image_handler(struct wallpaper *wp, wallpaper_image_fn fn, void *userdata)
{
    if (!wp) return;
    wp->image_fn = fn;
    wp->image_ud = userdata;
    wp->notified_path[0] = '\0';
}

void wallpaper_set_path(struct wallpaper *wp, const char *path)
{
    if (!wp || !path) return;
    if (strcmp(wp->path, path) == 0) return;

    char old_path[512];
    snprintf(old_path, sizeof(old_path), "%s", wp->path);
    cairo_surface_t *old_img = wp->image;
    wp->image = NULL;
    wp->image_path[0] = '\0';

    strncpy(wp->path, path, sizeof(wp->path) - 1);
    wp->path[sizeof(wp->path) - 1] = '\0';
    const char *slash = strrchr(wp->path, '/');
    if (slash && slash != wp->path) {
        size_t n = (size_t)(slash - wp->path);
        if (n >= sizeof(wp->dir)) n = sizeof(wp->dir) - 1;
        memcpy(wp->dir, wp->path, n);
        wp->dir[n] = '\0';
    } else if (slash == wp->path) {
        snprintf(wp->dir, sizeof(wp->dir), "/");
    } else {
        wp->dir[0] = '\0';
    }

    /* Decode before committing: a corrupt or missing file must leave the
     * current wallpaper visible instead of flashing the solid fallback. */
    cairo_surface_t *loaded = wp->path[0] ? wp_load_image(wp) : NULL;
    if (wp->path[0] && !loaded) {
        log_warn("wallpaper: keeping previous image after failure: %s", wp->path);
        snprintf(wp->path, sizeof(wp->path), "%s", old_path);
        wp->image = old_img;
        if (old_img) snprintf(wp->image_path, sizeof(wp->image_path), "%s", old_path);
        return;
    }
    log_info("wallpaper set: %s", wp->path);

    /* Setting a wallpaper is an explicit request to show it, even if the
     * layer was disabled (e.g. config had [wallpaper] enabled = false). */
    if (wp->path[0] && !wp->enabled) wallpaper_set_enabled(wp, true);

    if (wp->prev) { cairo_surface_destroy(wp->prev); wp->prev = NULL; }
    if (wp->prev_scaled) { cairo_surface_destroy(wp->prev_scaled); wp->prev_scaled = NULL; }
    if (wp->visible && old_img && wp->transition_ms > 0) {
        /* Crossfade: keep the current image as the outgoing layer. */
        wp->prev = old_img;
        wp->animating = true;
        wp->anim_start_ms = wp_now_ms();
    } else {
        if (old_img) cairo_surface_destroy(old_img);
        wp->animating = false;
    }
    if (wp->visible) wp_draw(wp);
}

void wallpaper_set_fill(struct wallpaper *wp, enum wp_fill_mode fill)
{
    if (!wp || wp->fill == fill) return;
    wp->fill = fill;
    wp_invalidate_scaled(wp, true);
    log_info("wallpaper fill: %s", wp_fill_to_str(fill));
    if (wp->visible) wp_draw(wp);
}

/* Point the wallpaper browser at a directory: either a directory itself, or
 * the parent of a given file path. Requires gate on the filesystem. */
void wallpaper_set_dir(struct wallpaper *wp, const char *dir)
{
    if (!wp) return;
    if (!dir || !dir[0]) { wp->dir[0] = '\0'; return; }
    char tmp[512];
    struct stat st;
    if (stat(dir, &st) == 0 && S_ISDIR(st.st_mode)) {
        snprintf(tmp, sizeof(tmp), "%s", dir);
    } else {
        const char *slash = strrchr(dir, '/');
        if (!slash || slash == dir) return;
        snprintf(tmp, sizeof(tmp), "%.*s", (int)(slash - dir), dir);
    }
    snprintf(wp->dir, sizeof(wp->dir), "%s", tmp);
}

/* The directory used by next/prev/random: explicit dir if set, else the
 * directory that contains the current wallpaper path. */
static char *dirname_of(const char *path);
static const char *wp_effective_dir(struct wallpaper *wp, char *buf, size_t n)
{
    if (wp->dir[0]) {
        snprintf(buf, n, "%s", wp->dir);
    } else {
        const char *cur = wp->path[0] ? wp->path : NULL;
        char *d = dirname_of(cur);
        if (!d) return NULL;
        snprintf(buf, n, "%s", d);
        free(d);
    }
    return buf;
}


#define WP_SCAN_MAX_DEPTH 4

/* lstat avoids symlink loops, and the depth cap keeps a badly nested
 * wallpaper tree from blocking the compositor's main loop. */
static void collect_images(const char *base, char ***out_list, int *out_n, int *out_cap, int depth) {
    if (depth > WP_SCAN_MAX_DEPTH || *out_n >= 4096) return;
    DIR *d = opendir(base);
    if (!d) return;
    struct dirent *de;
    int n_sub = 0;
    char subdirs[32][4096];
    while ((de = readdir(d))) {
        if (de->d_name[0] == '.') continue;
        char full[4096];
        int flen = snprintf(full, sizeof(full), "%s/%s", base, de->d_name);
        if (flen < 0 || (size_t)flen >= sizeof(full)) continue;
        struct stat st;
        if (lstat(full, &st) != 0) continue;
        if (S_ISDIR(st.st_mode)) {
            if (n_sub < 32) snprintf(subdirs[n_sub++], sizeof(subdirs[0]), "%s", full);
        } else if (S_ISREG(st.st_mode) && is_image_ext(de->d_name)) {
            if (*out_n >= *out_cap) {
                int ncap = (*out_cap) * 2 + 64;
                char **nl = realloc(*out_list, (size_t)ncap * sizeof(char *));
                if (!nl) break;
                *out_list = nl;
                *out_cap = ncap;
            }
            char *dup = strdup(full);
            if (dup) (*out_list)[(*out_n)++] = dup;
        }
    }
    closedir(d);
    for (int i = 0; i < n_sub; i++)
        collect_images(subdirs[i], out_list, out_n, out_cap, depth + 1);
}

/* Collect, natural-sort and deduplicate images from a root directory. */
static int collect_wallpapers(const char *base, char ***out_list)
{
    int n = 0, cap = 0;
    *out_list = NULL;
    collect_images(base, out_list, &n, &cap, 0);
    if (n > 1) qsort(*out_list, (size_t)n, sizeof(char *), cmp_img);
    int k = 0;
    for (int i = 0; i < n; i++) {
        if (k > 0 && strcmp((*out_list)[k - 1], (*out_list)[i]) == 0) {
            free((*out_list)[i]);
            continue;
        }
        (*out_list)[k++] = (*out_list)[i];
    }
    return k;
}

static void free_images(char **list, int n) {
    for (int i = 0; i < n; i++) free(list[i]);
    free(list);
}

static char *dirname_of(const char *path) {
    if (!path || path[0] == '\0') return NULL;
    char *cpy = strdup(path);
    char *p = strrchr(cpy, '/');
    if (!p) { free(cpy); return NULL; }
    if (p == cpy) { free(cpy); return strdup("/"); }
    *p = '\0';
    char *d = strdup(cpy);
    free(cpy);
    return d;
}

void wallpaper_set_enabled(struct wallpaper *wp, bool on)
{
    if (!wp) return;
    if (on == wp->enabled) return;
    wp->enabled = on;
    if (on) {
        if (wp_create_surface(wp)) log_info("wallpaper enabled");
    } else {
        wp_teardown(wp);
        log_info("wallpaper disabled");
    }
}

const char *wallpaper_get_path(const struct wallpaper *wp)
{
    return wp ? wp->path : "";
}

const char *wallpaper_get_dir(const struct wallpaper *wp)
{
    return wp ? wp->dir : "";
}

/* When no wallpaper path is configured, pick the first image found in the
 * explicit dir (if any) or in the standard system directories. */
void wallpaper_autodetect(struct wallpaper *wp)
{
    if (!wp || wp->path[0]) return;
    const char *dirs[3];
    int nd = 0;
    if (wp->dir[0]) dirs[nd++] = wp->dir;
    dirs[nd++] = "/usr/share/wallpapers";
    dirs[nd++] = "/usr/share/backgrounds";
    for (int i = 0; i < nd; i++) {
        char **list = NULL;
        int n = collect_wallpapers(dirs[i], &list);
        if (n > 0) {
            wallpaper_set_path(wp, list[0]);
            free_images(list, n);
            return;
        }
        free_images(list, n);
    }
}

enum wp_fill_mode wallpaper_get_fill(const struct wallpaper *wp)
{
    return wp ? wp->fill : WP_FILL_CROP;
}

void wallpaper_reload(struct wallpaper *wp)
{
    if (!wp) return;
    if (wp->image) { cairo_surface_destroy(wp->image); wp->image = NULL; }
    if (wp->prev) { cairo_surface_destroy(wp->prev); wp->prev = NULL; }
    wp_invalidate_scaled(wp, true);
    wp->image_path[0] = '\0';
    wp->animating = false;
    if (wp->visible) wp_draw(wp);
    log_info("wallpaper reload");
}

void wallpaper_set_fallback(struct wallpaper *wp, double r, double g, double b)
{
    if (!wp) return;
    wp->fb_r = r; wp->fb_g = g; wp->fb_b = b;
    if (wp->visible) wp_draw(wp);
}

void wallpaper_set_transition(struct wallpaper *wp, int ms)
{
    if (!wp) return;
    if (ms < 0) ms = 0;
    wp->transition_ms = ms;
}


static int wp_current_index(char **list, int n, const char *cur)
{
    if (!cur) return -1;
    for (int i = 0; i < n; i++)
        if (strcmp(list[i], cur) == 0) return i;
    return -1;
}

/* Load the sorted, deduplicated image list of the effective wallpaper dir. */
static int wp_list(struct wallpaper *wp, char ***out_list)
{
    char dirstr[512];
    const char *dir = wp_effective_dir(wp, dirstr, sizeof(dirstr));
    if (!dir) return 0;
    return collect_wallpapers(dir, out_list);
}

void wallpaper_next(struct wallpaper *wp)
{
    if (!wp) return;
    char **list = NULL;
    int n = wp_list(wp, &list);
    if (n == 0) return;
    int idx = wp_current_index(list, n, wp->path[0] ? wp->path : NULL);
    int next_idx = (idx == -1 || idx + 1 >= n) ? 0 : idx + 1;
    wallpaper_set_path(wp, list[next_idx]);
    free_images(list, n);
}

void wallpaper_prev(struct wallpaper *wp)
{
    if (!wp) return;
    char **list = NULL;
    int n = wp_list(wp, &list);
    if (n == 0) return;
    int idx = wp_current_index(list, n, wp->path[0] ? wp->path : NULL);
    int prev_idx = (idx <= 0) ? n - 1 : idx - 1;
    wallpaper_set_path(wp, list[prev_idx]);
    free_images(list, n);
}

void wallpaper_random(struct wallpaper *wp)
{
    if (!wp) return;
    char **list = NULL;
    int n = wp_list(wp, &list);
    if (n == 0) return;
    if (n == 1) {
        wallpaper_set_path(wp, list[0]);
        free_images(list, n);
        return;
    }
    int idx = wp_current_index(list, n, wp->path[0] ? wp->path : NULL);
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    unsigned int seed = (unsigned int)(ts.tv_nsec ^ (ts.tv_sec * 2654435761u) ^
                                      (uintptr_t)wp ^ (unsigned int)getpid());
    int cand = idx;
    while (cand == idx) cand = rand_r(&seed) % n;
    wallpaper_set_path(wp, list[cand]);
    free_images(list, n);
}
