#include "render/renderer.h"
#include "core/wayland.h"
#include "util/log.h"
#include <stdlib.h>
#include <string.h>
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES2/gl2.h>
#include <wayland-egl.h>

struct renderer {
    struct wayland_ctx *ctx;
    double scale;
    bool shared_gl;

    EGLDisplay dpy;
    EGLConfig config;
    EGLContext ctx_gl;
    EGLSurface surface;
    struct wl_egl_window *egl_win;
    struct wl_surface *wl_surf;
    int width;
    int height;
    bool gl_ready;
};

static const EGLint config_attribs[] = {
    EGL_SURFACE_TYPE, EGL_WINDOW_BIT,
    EGL_RED_SIZE, 8,
    EGL_GREEN_SIZE, 8,
    EGL_BLUE_SIZE, 8,
    EGL_ALPHA_SIZE, 8,
    EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT,
    EGL_NONE
};

static const EGLint context_attribs[] = {
    EGL_CONTEXT_CLIENT_VERSION, 2,
    EGL_NONE
};

struct renderer *renderer_create(struct wayland_ctx *ctx)
{
    if (!ctx) return NULL;
    struct renderer *r = calloc(1, sizeof(*r));
    if (!r) return NULL;
    r->ctx = ctx;
    r->scale = 1.0;
    r->shared_gl = true;
    r->dpy = EGL_NO_DISPLAY;
    r->ctx_gl = EGL_NO_CONTEXT;
    r->surface = EGL_NO_SURFACE;
    log_info("renderer created");
    return r;
}

bool renderer_init_gl(struct renderer *r)
{
    if (!r) return false;
    if (r->gl_ready) return true;
    r->dpy = eglGetDisplay((EGLNativeDisplayType)r->ctx->display);
    if (r->dpy == EGL_NO_DISPLAY) {
        log_err("eglGetDisplay failed");
        return false;
    }
    EGLint major = 0, minor = 0;
    if (!eglInitialize(r->dpy, &major, &minor)) {
        log_err("eglInitialize failed");
        return false;
    }
    log_info("EGL %d.%d", major, minor);
    EGLint num_config = 0;
    if (!eglChooseConfig(r->dpy, config_attribs, &r->config, 1, &num_config) || num_config < 1) {
        log_err("eglChooseConfig failed");
        return false;
    }
    eglBindAPI(EGL_OPENGL_ES_API);
    r->ctx_gl = eglCreateContext(r->dpy, r->config, EGL_NO_CONTEXT, context_attribs);
    if (r->ctx_gl == EGL_NO_CONTEXT) {
        log_err("eglCreateContext failed");
        return false;
    }
    r->gl_ready = true;
    return true;
}

bool renderer_make_current(struct renderer *r, struct wl_surface *surface, int width, int height)
{
    if (!r || !surface || !r->gl_ready) return false;
    if (width <= 0) width = 1;
    if (height <= 0) height = 1;
    if (r->surface != EGL_NO_SURFACE) {
        eglMakeCurrent(r->dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        if (r->surface) eglDestroySurface(r->dpy, r->surface);
        r->surface = EGL_NO_SURFACE;
    }
    if (r->egl_win) {
        wl_egl_window_destroy(r->egl_win);
        r->egl_win = NULL;
    }
    r->egl_win = wl_egl_window_create(surface, width, height);
    if (!r->egl_win) {
        log_err("wl_egl_window_create failed");
        return false;
    }
    r->surface = eglCreateWindowSurface(r->dpy, r->config, (EGLNativeWindowType)r->egl_win, NULL);
    if (r->surface == EGL_NO_SURFACE) {
        log_err("eglCreateWindowSurface failed");
        return false;
    }
    if (!eglMakeCurrent(r->dpy, r->surface, r->surface, r->ctx_gl)) {
        log_err("eglMakeCurrent failed");
        return false;
    }
    r->wl_surf = surface;
    r->width = width;
    r->height = height;
    glViewport(0, 0, width, height);
    return true;
}

void renderer_swap_buffers(struct renderer *r)
{
    if (!r || r->surface == EGL_NO_SURFACE) return;
    eglSwapBuffers(r->dpy, r->surface);
}

void renderer_clear(struct renderer *r, float rr, float g, float b, float a)
{
    (void)r;
    glClearColor(rr, g, b, a);
    glClear(GL_COLOR_BUFFER_BIT);
}

bool renderer_has_gl(const struct renderer *r)
{
    return r && r->gl_ready;
}

struct wl_egl_window *renderer_get_egl_window(struct renderer *r)
{
    return r ? r->egl_win : NULL;
}

void renderer_begin_frame(struct renderer *r)
{
    (void)r;
}

void renderer_end_frame(struct renderer *r)
{
    (void)r;
}

void renderer_set_scale(struct renderer *r, double scale)
{
    if (!r) return;
    if (scale < 0.5) scale = 0.5;
    if (scale > 3.0) scale = 3.0;
    r->scale = scale;
}

double renderer_get_scale(struct renderer *r)
{
    if (!r) return 1.0;
    return r->scale;
}

void renderer_destroy(struct renderer *r)
{
    if (!r) return;
    if (r->surface != EGL_NO_SURFACE) {
        eglMakeCurrent(r->dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        eglDestroySurface(r->dpy, r->surface);
    }
    if (r->egl_win) wl_egl_window_destroy(r->egl_win);
    if (r->ctx_gl != EGL_NO_CONTEXT) eglDestroyContext(r->dpy, r->ctx_gl);
    if (r->dpy != EGL_NO_DISPLAY) eglTerminate(r->dpy);
    free(r);
}
