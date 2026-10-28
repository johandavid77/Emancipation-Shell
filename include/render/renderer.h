#ifndef EMANCIPATION_RENDERER_H
#define EMANCIPATION_RENDERER_H

#include <stdbool.h>
#include <stdint.h>

struct renderer;
struct wayland_ctx;
struct wl_surface;
struct wl_egl_window;

struct renderer *renderer_create(struct wayland_ctx *ctx);
void renderer_destroy(struct renderer *r);
bool renderer_init_gl(struct renderer *r);
void renderer_begin_frame(struct renderer *r);
void renderer_end_frame(struct renderer *r);
void renderer_set_scale(struct renderer *r, double scale);
double renderer_get_scale(struct renderer *r);
void renderer_clear(struct renderer *r, float r_col, float g, float b, float a);
bool renderer_make_current(struct renderer *r, struct wl_surface *surface, int width, int height);
void renderer_swap_buffers(struct renderer *r);
bool renderer_has_gl(const struct renderer *r);
struct wl_egl_window *renderer_get_egl_window(struct renderer *r);

#endif /* EMANCIPATION_RENDERER_H */
