/* Propagate the shell dark/light mode to external GTK applications.
 *
 * Emancipation-OS ships GTK 3 apps (Firefox, Thunar) but no dconf daemon,
 * xdg-desktop-portal-gtk or GNOME settings daemon. GTK still reads the
 * user's settings.ini directly, so writing gtk-application-prefer-dark-theme
 * there switches the builtin Adwaita light/dark variant. When a full GNOME
 * schema happens to be installed we also poke gsettings color-scheme for
 * parity with Kanso Shell. */
#include "theme/app_theme.h"
#include "util/log.h"

#include <errno.h>
#include <fcntl.h>
#include <pwd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

static const char *const DARK_KEY = "gtk-application-prefer-dark-theme";

static bool mkdir_parents(const char *path)
{
    char dir[1024];
    size_t n = strlen(path);
    if (n == 0 || n >= sizeof(dir)) return false;
    memcpy(dir, path, n + 1);
    char *slash = strrchr(dir, '/');
    if (!slash || slash == dir) return true; /* current dir or "/file" */
    *slash = '\0';

    for (char *p = dir + 1; *p; p++) {
        if (*p != '/') continue;
        *p = '\0';
        if (mkdir(dir, 0755) != 0 && errno != EEXIST) return false;
        *p = '/';
    }
    if (mkdir(dir, 0755) != 0 && errno != EEXIST) return false;
    return true;
}

static bool write_atomic(const char *path, const char *data, size_t len)
{
    if (!mkdir_parents(path)) return false;
    char tmp[1100];
    int n = snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    if (n < 0 || (size_t)n >= sizeof(tmp)) return false;
    FILE *f = fopen(tmp, "w");
    if (!f) return false;
    bool ok = fwrite(data, 1, len, f) == len;
    if (fclose(f) != 0) ok = false;
    if (!ok) {
        remove(tmp);
        return false;
    }
    if (rename(tmp, path) != 0) {
        remove(tmp);
        return false;
    }
    return true;
}

static bool key_matches(const char *s, size_t len, const char *key)
{
    size_t klen = strlen(key);
    if (len < klen || strncmp(s, key, klen) != 0) return false;
    if (len == klen) return true;
    char c = s[klen];
    return c == '=' || c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

bool app_theme_write_gtk_settings(const char *path, bool dark)
{
    if (!path || !path[0]) return false;

    FILE *f = fopen(path, "r");
    char *data = NULL;
    size_t len = 0;
    if (f) {
        if (fseek(f, 0, SEEK_END) == 0) {
            long sz = ftell(f);
            if (sz >= 0 && fseek(f, 0, SEEK_SET) == 0) {
                data = malloc((size_t)sz + 1);
                if (data) {
                    len = fread(data, 1, (size_t)sz, f);
                    data[len] = '\0';
                }
            }
        }
        fclose(f);
    }

    char line[96];
    int ln = snprintf(line, sizeof(line), "%s=%d\n", DARK_KEY, dark ? 1 : 0);
    if (ln < 0) { free(data); return false; }
    size_t llen = (size_t)ln;

    size_t cap = len + llen + 64;
    char *out = malloc(cap);
    if (!out) { free(data); return false; }
    size_t o = 0;

    bool saw_settings = false;
    bool in_settings = false;
    bool wrote = false;
    const char *p = data ? data : "";
    size_t pos = 0;
    while (pos < len) {
        const char *cur = p + pos;
        const char *nl = memchr(cur, '\n', len - pos);
        size_t clen = nl ? (size_t)(nl - cur) + 1 : len - pos;

        size_t lead = 0;
        while (lead < clen && (cur[lead] == ' ' || cur[lead] == '\t')) lead++;
        const char *t = cur + lead;
        size_t tl = clen - lead;

        if (tl > 0 && t[0] == '[') {
            const char *rb = memchr(t, ']', tl);
            if (rb) {
                size_t glen = (size_t)(rb - (t + 1));
                bool is_settings = glen == 8 && memcmp(t + 1, "Settings", 8) == 0;
                if (in_settings && !wrote) {
                    if (o > 0 && out[o - 1] != '\n') out[o++] = '\n';
                    memcpy(out + o, line, llen);
                    o += llen;
                    wrote = true;
                }
                in_settings = is_settings;
                if (in_settings) saw_settings = true;
            }
            memcpy(out + o, cur, clen);
            o += clen;
        } else if (in_settings && key_matches(t, tl, DARK_KEY)) {
            if (!wrote) {
                memcpy(out + o, line, llen);
                o += llen;
                wrote = true;
            }
            /* drop duplicate occurrences */
        } else {
            memcpy(out + o, cur, clen);
            o += clen;
        }
        pos += clen;
    }
    if (in_settings && !wrote) {
        if (o > 0 && out[o - 1] != '\n') out[o++] = '\n';
        memcpy(out + o, line, llen);
        o += llen;
        wrote = true;
    }
    if (!saw_settings) {
        if (o > 0 && out[o - 1] != '\n') out[o++] = '\n';
        static const char hdr[] = "[Settings]\n";
        memcpy(out + o, hdr, sizeof(hdr) - 1);
        o += sizeof(hdr) - 1;
        memcpy(out + o, line, llen);
        o += llen;
        wrote = true;
    }

    bool ok = true;
    if (!(len == o && memcmp(out, data ? data : "", len) == 0))
        ok = write_atomic(path, out, o);
    free(out);
    free(data);
    return ok;
}

static void sync_gsettings(bool dark)
{
    static const char schema_xml[] =
        "/usr/share/glib-2.0/schemas/org.gnome.desktop.interface.gschema.xml";
    struct stat st;
    if (stat(schema_xml, &st) != 0) return;

    pid_t pid = fork();
    if (pid < 0) return;
    if (pid == 0) {
        /* Reach a grandchild so the shell never has to reap it. */
        pid_t p2 = fork();
        if (p2 != 0) _exit(0);
        int dn = open("/dev/null", O_RDWR);
        if (dn >= 0) {
            dup2(dn, STDIN_FILENO);
            dup2(dn, STDOUT_FILENO);
            dup2(dn, STDERR_FILENO);
            if (dn > STDERR_FILENO) close(dn);
        }
        execlp("gsettings", "gsettings", "set", "org.gnome.desktop.interface",
               "color-scheme", dark ? "prefer-dark" : "default", (char *)NULL);
        _exit(127);
    }
    waitpid(pid, NULL, 0);
}

void app_theme_sync(const struct config *cfg)
{
    if (!cfg) return;
    bool dark = cfg->theme.dark;
    const char *home = getenv("HOME");
    if (!home || !home[0]) {
        struct passwd *pw = getpwuid(getuid());
        home = pw ? pw->pw_dir : NULL;
    }
    if (!home || !home[0]) return;

    char path[1024];
    int n = snprintf(path, sizeof(path), "%s/.config/gtk-3.0/settings.ini", home);
    bool ok3 = n > 0 && (size_t)n < sizeof(path) &&
               app_theme_write_gtk_settings(path, dark);
    n = snprintf(path, sizeof(path), "%s/.config/gtk-4.0/settings.ini", home);
    bool ok4 = n > 0 && (size_t)n < sizeof(path) &&
               app_theme_write_gtk_settings(path, dark);
    if (!ok3 || !ok4)
        log_warn("app theme: could not write GTK settings under %s", home);
    sync_gsettings(dark);
}
