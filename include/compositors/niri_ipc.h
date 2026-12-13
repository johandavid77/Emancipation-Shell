#ifndef EMANCIPATION_NIRI_IPC_H
#define EMANCIPATION_NIRI_IPC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* niri IPC client, mirroring Noctalia's NiriRuntime (compositors/niri/):
 * a newline-delimited JSON protocol over the compositor's unix socket. The
 * event stream gives us window titles, app ids, focus and urgency, which is
 * what a taskbar needs; activate/close go back as Action requests. */

#define NIRI_MAX_WINDOWS 64

struct niri_window {
    uint64_t id;
    char title[256];
    char app_id[128];
    int workspace_id;
    bool focused;
    bool urgent;
};

struct niri_ipc {
    int fd;             /* event stream socket, -1 when disconnected */
    char socket_path[256];
    char rbuf[262144];
    size_t rlen;
    struct niri_window windows[NIRI_MAX_WINDOWS];
    int n_windows;
    void (*on_change)(void *userdata);
    void *userdata;
};

struct niri_ipc *niri_ipc_create(void (*on_change)(void *userdata), void *userdata);
void niri_ipc_destroy(struct niri_ipc *c);
int niri_ipc_fd(struct niri_ipc *c);
/* Call after POLLIN. Returns true when the window list changed. */
bool niri_ipc_dispatch(struct niri_ipc *c);
/* Re-resolve and reconnect; safe to call when fd was -1. */
void niri_ipc_reconnect(struct niri_ipc *c);
int niri_ipc_window_count(const struct niri_ipc *c);
const struct niri_window *niri_ipc_window(const struct niri_ipc *c, int idx);
bool niri_ipc_focus(struct niri_ipc *c, uint64_t id);
bool niri_ipc_close(struct niri_ipc *c, uint64_t id);
/* Generic action passthrough, e.g. niri_ipc_action(c, "ToggleOverview").
 * niri's action set has no volume or brightness entries, so those backends
 * have to come from pipewire / sysfs instead. */
bool niri_ipc_action(struct niri_ipc *c, const char *action);
/* Send an action with a JSON argument body. `args_json` may be NULL for the
 * empty `{}` form, e.g. action "SetWindowWidth" with
 * `{"width":{"SetProportion":0.5}}`. */
bool niri_ipc_action_args(struct niri_ipc *c, const char *action, const char *args_json);
/* True when the niri event socket is connected, i.e. niri is the compositor.
 * Callers use this to prefer niri over the sway fallback. */
bool niri_ipc_available(const struct niri_ipc *c);
bool niri_ipc_toggle_overview(struct niri_ipc *c);
bool niri_ipc_screenshot(struct niri_ipc *c);
bool niri_ipc_power_off_monitors(struct niri_ipc *c);
bool niri_ipc_load_config(struct niri_ipc *c);

#endif /* EMANCIPATION_NIRI_IPC_H */