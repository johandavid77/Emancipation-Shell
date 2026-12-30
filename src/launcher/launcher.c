#define _GNU_SOURCE
#include "launcher/launcher.h"
#include "core/wayland.h"
#include "launcher/desktop.h"
#include "launcher/icons.h"
#include "clipboard/clipboard.h"
#include "wallpaper/wallpaper.h"
#include "config/config.h"
#include "util/log.h"

#include <ctype.h>
#include <dirent.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>
#include <sys/wait.h>
#include <sys/stat.h>

#define ICON_CACHE_SLOTS 64
#define LAUNCHER_MAX_PROVIDERS 8
#define LAUNCHER_MAX_RESULTS 256
#define LAUNCHER_MAX_FAVS 128
#define LAUNCHER_MAX_USAGE 512
#define LAUNCHER_FAV_USED_LIMIT 8
#define LAUNCHER_ID_LEN 128

struct launcher_usage {
    char id[LAUNCHER_ID_LEN];
    int count;
};

struct launcher {
    struct wayland_ctx *ctx;
    bool visible;
    char query[256];
    int category;
    struct desktop_db db;

    struct launcher_provider *providers[LAUNCHER_MAX_PROVIDERS];
    int n_providers;

    struct launcher_result results[LAUNCHER_MAX_RESULTS];
    int count;

    struct clipboard *clip;
    struct wallpaper *wp;
    const struct config *cfg;

    /* Favorites and "most used" are persisted like Kanso's AppUsage:
     * ~/.config/emancipation-shell/launcher-favorites.txt holds one pinned
     * desktop id per line; a '!' prefix hides an app from Favoritas for good.
     * Usage counts live in ~/.local/share/emancipation-shell/launcher-usage.tsv. */
    char favorites[LAUNCHER_MAX_FAVS][LAUNCHER_ID_LEN];
    int n_favorites;
    char hidden[LAUNCHER_MAX_FAVS][LAUNCHER_ID_LEN];
    int n_hidden;
    struct launcher_usage usage[LAUNCHER_MAX_USAGE];
    int n_usage;

    /* icon cache: result index -> decoded surface (lazily filled) */
    cairo_surface_t *icons[ICON_CACHE_SLOTS];
    int icon_idx[ICON_CACHE_SLOTS];
    int icon_px[ICON_CACHE_SLOTS];
    int icon_n;
};

/* ---- persistence: favorites and usage ----------------------------------- */

static const char *launcher_home(void)
{
    const char *h = getenv("HOME");
    return (h && *h) ? h : ".";
}

static void launcher_mkdirs(const char *path)
{
    char tmp[1024];
    snprintf(tmp, sizeof(tmp), "%s", path);
    for (char *p = tmp + 1; *p; p++) {
        if (*p != '/') continue;
        *p = '\0';
        mkdir(tmp, 0755);
        *p = '/';
    }
}

static void launcher_fav_path(char *buf, size_t n)
{
    snprintf(buf, n, "%s/.config/emancipation-shell/launcher-favorites.txt", launcher_home());
}

static void launcher_usage_path(char *buf, size_t n)
{
    snprintf(buf, n, "%s/.local/share/emancipation-shell/launcher-usage.tsv", launcher_home());
}

static char *launcher_trim(char *s)
{
    while (*s == ' ' || *s == '\t' || *s == '\n' || *s == '\r') s++;
    size_t n = strlen(s);
    while (n > 0 && (s[n - 1] == ' ' || s[n - 1] == '\t' || s[n - 1] == '\n' || s[n - 1] == '\r'))
        s[--n] = '\0';
    return s;
}

static bool id_list_has(char list[][LAUNCHER_ID_LEN], int n, const char *id)
{
    for (int i = 0; i < n; i++)
        if (strcmp(list[i], id) == 0) return true;
    return false;
}

static bool id_list_add(char list[][LAUNCHER_ID_LEN], int *n, int max, const char *id)
{
    if (!id || !id[0] || id_list_has(list, *n, id) || *n >= max) return false;
    snprintf(list[*n], LAUNCHER_ID_LEN, "%s", id);
    (*n)++;
    return true;
}

static bool id_list_remove(char list[][LAUNCHER_ID_LEN], int *n, const char *id)
{
    for (int i = 0; i < *n; i++) {
        if (strcmp(list[i], id) != 0) continue;
        memmove(list[i], list[i + 1], (size_t)(*n - i - 1) * sizeof(list[0]));
        (*n)--;
        return true;
    }
    return false;
}

static void launcher_load_persistence(struct launcher *l)
{
    char path[1024], line[256];
    launcher_fav_path(path, sizeof(path));
    FILE *f = fopen(path, "r");
    if (f) {
        while (fgets(line, sizeof(line), f)) {
            char *s = launcher_trim(line);
            if (!s[0] || s[0] == '#') continue;
            if (s[0] == '!') id_list_add(l->hidden, &l->n_hidden, LAUNCHER_MAX_FAVS, s + 1);
            else id_list_add(l->favorites, &l->n_favorites, LAUNCHER_MAX_FAVS, s);
        }
        fclose(f);
    }
    launcher_usage_path(path, sizeof(path));
    f = fopen(path, "r");
    if (f) {
        while (fgets(line, sizeof(line), f)) {
            char *s = launcher_trim(line);
            char *tab = strchr(s, '\t');
            if (!tab) continue;
            *tab = '\0';
            int c = atoi(tab + 1);
            if (!s[0] || c <= 0) continue;
            int found = -1;
            for (int i = 0; i < l->n_usage; i++)
                if (strcmp(l->usage[i].id, s) == 0) { found = i; break; }
            if (found >= 0) l->usage[found].count = c;
            else if (l->n_usage < LAUNCHER_MAX_USAGE) {
                snprintf(l->usage[l->n_usage].id, LAUNCHER_ID_LEN, "%s", s);
                l->usage[l->n_usage].count = c;
                l->n_usage++;
            }
        }
        fclose(f);
    }
}

static void launcher_save_favorites(struct launcher *l)
{
    char path[1024];
    launcher_fav_path(path, sizeof(path));
    launcher_mkdirs(path);
    FILE *f = fopen(path, "w");
    if (!f) return;
    for (int i = 0; i < l->n_favorites; i++) fprintf(f, "%s\n", l->favorites[i]);
    for (int i = 0; i < l->n_hidden; i++) fprintf(f, "!%s\n", l->hidden[i]);
    fclose(f);
}

static void launcher_save_usage(struct launcher *l)
{
    char path[1024];
    launcher_usage_path(path, sizeof(path));
    launcher_mkdirs(path);
    FILE *f = fopen(path, "w");
    if (!f) return;
    for (int i = 0; i < l->n_usage; i++)
        fprintf(f, "%s\t%d\n", l->usage[i].id, l->usage[i].count);
    fclose(f);
}

static int launcher_usage_get(const struct launcher *l, const char *id)
{
    for (int i = 0; i < l->n_usage; i++)
        if (strcmp(l->usage[i].id, id) == 0) return l->usage[i].count;
    return 0;
}

static void launcher_usage_inc(struct launcher *l, const char *id)
{
    if (!l || !id || !id[0]) return;
    for (int i = 0; i < l->n_usage; i++) {
        if (strcmp(l->usage[i].id, id) == 0) {
            l->usage[i].count++;
            launcher_save_usage(l);
            return;
        }
    }
    if (l->n_usage < LAUNCHER_MAX_USAGE) {
        snprintf(l->usage[l->n_usage].id, LAUNCHER_ID_LEN, "%s", id);
        l->usage[l->n_usage].count = 1;
        l->n_usage++;
        launcher_save_usage(l);
    }
}

/* ---- categories --------------------------------------------------------- */

static bool cat_has_token(const char *cats, const char *tok)
{
    if (!cats || !tok) return false;
    size_t tn = strlen(tok);
    const char *p = cats;
    while (*p) {
        while (*p == ';' || *p == ' ') p++;
        const char *s = p;
        while (*p && *p != ';') p++;
        size_t len = (size_t)(p - s);
        while (len > 0 && s[len - 1] == ' ') len--;
        if (len == tn && strncasecmp(s, tok, tn) == 0) return true;
    }
    return false;
}

static bool cat_has_any(const char *cats, const char *const *tokens)
{
    for (int i = 0; tokens[i]; i++)
        if (cat_has_token(cats, tokens[i])) return true;
    return false;
}

/* A desktop entry can belong to several launcher categories (e.g. Thunar is
 * listed in System and Utilities), mirroring Kanso's AppList.classify(). */
static unsigned int classify_entry(const struct desktop_entry *e)
{
    static const char *const dev[] = {
        "Development", "IDE", "Debugger", "Profiling", "RevisionControl",
        "GUIDesigner", "Building", "WebDevelopment", "Translation", NULL
    };
    static const char *const games[] = {
        "Game", "ActionGame", "AdventureGame", "ArcadeGame", "BoardGame",
        "BlocksGame", "CardGame", "KidsGame", "LogicGame", "RolePlaying",
        "Shooter", "Simulation", "SportsGame", "StrategyGame", "Amusement", NULL
    };
    static const char *const graphics[] = {
        "Graphics", "2DGraphics", "3DGraphics", "VectorGraphics",
        "RasterGraphics", "Photography", "Scanning", "OCR", NULL
    };
    static const char *const help[] = { "Documentation", "Help", NULL };
    static const char *const internet[] = {
        "Network", "WebBrowser", "Email", "Chat", "InstantMessaging",
        "IRCClient", "FileTransfer", "P2P", "News", "RemoteAccess",
        "Telephony", "TelephonyTools", "VideoConference", "Feed", NULL
    };
    static const char *const multimedia[] = {
        "AudioVideo", "Audio", "Video", "Player", "Recorder", "Music",
        "Midi", "Mixer", "Sequencer", "Tuner", "TV", "AudioVideoEditing",
        "DiscBurning", NULL
    };
    static const char *const office[] = {
        "Office", "WordProcessor", "Spreadsheet", "Presentation", "Calendar",
        "ContactManagement", "Database", "Dictionary", "Chart", "Finance",
        "FlowChart", "PDFTools", "ProjectManagement", "Publishing", NULL
    };
    static const char *const system[] = {
        "System", "Settings", "DesktopSettings", "HardwareSettings",
        "Printing", "PackageManager", "Monitor", "Security",
        "TerminalEmulator", "FileManager", "FileSystem", "Filesystem", NULL
    };
    static const char *const utilities[] = {
        "Utility", "Accessibility", "Archiving", "Compression", "Calculator",
        "Clock", "TextEditor", "TextTools", "FileTools", "Maps", "Education",
        "Science", "Math", "Art", "Languages", "Literature", "Astronomy",
        "Biology", "Chemistry", "Geography", "Geology", "History", "Physics",
        "ComputerScience", "ArtificialIntelligence", "NumericalAnalysis",
        "DataVisualization", "Electronics", "Engineering", NULL
    };

    const char *c = e ? e->categories : "";
    unsigned int mask = 0;
    if (cat_has_any(c, dev)) mask |= 1u << LCAT_DEVELOPMENT;
    if (cat_has_any(c, games)) mask |= 1u << LCAT_GAMES;
    if (cat_has_any(c, graphics)) mask |= 1u << LCAT_GRAPHICS;
    if (cat_has_any(c, help)) mask |= 1u << LCAT_HELP;
    if (cat_has_any(c, internet)) mask |= 1u << LCAT_INTERNET;
    if (cat_has_any(c, multimedia)) mask |= 1u << LCAT_MULTIMEDIA;
    if (cat_has_any(c, office)) mask |= 1u << LCAT_OFFICE;
    if (cat_has_any(c, system)) mask |= 1u << LCAT_SYSTEM;
    if (cat_has_any(c, utilities)) mask |= 1u << LCAT_UTILITIES;

    if (e && e->exec[0]) {
        static const char *const help_cmds[] = {
            "yelp", "khelpcenter", "devhelp", "gnome-help", "man", "info",
            "tldr", NULL
        };
        char cmd[sizeof(e->exec)];
        snprintf(cmd, sizeof(cmd), "%s", e->exec);
        char *sp = cmd;
        while (*sp == ' ') sp++;
        char *end = sp;
        while (*end && *end != ' ' && *end != '\t') end++;
        *end = '\0';
        char *base = strrchr(sp, '/');
        base = base ? base + 1 : sp;
        for (int i = 0; help_cmds[i]; i++) {
            if (strcmp(base, help_cmds[i]) == 0) {
                mask |= 1u << LCAT_HELP;
                break;
            }
        }
    }

    bool has_viewer = cat_has_token(c, "Viewer");
    if (mask & (1u << LCAT_GAMES))
        mask &= ~((1u << LCAT_INTERNET) | (1u << LCAT_UTILITIES) | (1u << LCAT_SYSTEM));
    if (mask & (1u << LCAT_DEVELOPMENT))
        mask &= ~(1u << LCAT_UTILITIES);
    if (mask & (1u << LCAT_HELP))
        mask &= ~(1u << LCAT_UTILITIES);
    if ((mask & (1u << LCAT_OFFICE)) && has_viewer)
        mask &= ~(1u << LCAT_GRAPHICS);

    if (!mask) mask = 1u << LCAT_UTILITIES;
    return mask;
}

struct app_pick {
    int idx;
    int count;
    const char *name;
};

static int pick_cmp_name(const void *a, const void *b)
{
    const struct app_pick *pa = a, *pb = b;
    int c = strcasecmp(pa->name, pb->name);
    if (c != 0) return c;
    return strcmp(pa->name, pb->name);
}

static int pick_cmp_usage(const void *a, const void *b)
{
    const struct app_pick *pa = a, *pb = b;
    if (pa->count != pb->count) return pb->count - pa->count;
    return pick_cmp_name(a, b);
}

static int collect_pinned(struct launcher *l, struct app_pick *out, int max)
{
    int n = 0;
    for (int i = 0; i < l->db.count && n < max; i++) {
        if (!id_list_has(l->favorites, l->n_favorites, l->db.entries[i].id)) continue;
        out[n].idx = i;
        out[n].count = launcher_usage_get(l, l->db.entries[i].id);
        out[n].name = l->db.entries[i].name;
        n++;
    }
    if (n > 1) qsort(out, (size_t)n, sizeof(*out), pick_cmp_name);
    return n;
}

static int collect_used(struct launcher *l, struct app_pick *out, int max)
{
    int n = 0;
    for (int i = 0; i < l->db.count && n < max; i++) {
        const struct desktop_entry *e = &l->db.entries[i];
        if (id_list_has(l->favorites, l->n_favorites, e->id)) continue;
        if (id_list_has(l->hidden, l->n_hidden, e->id)) continue;
        int c = launcher_usage_get(l, e->id);
        if (c <= 0) continue;
        out[n].idx = i;
        out[n].count = c;
        out[n].name = e->name;
        n++;
    }
    if (n > 1) qsort(out, (size_t)n, sizeof(*out), pick_cmp_usage);
    return n;
}

static int collect_category(struct launcher *l, int cat, struct app_pick *out, int max)
{
    int n = 0;
    for (int i = 0; i < l->db.count && n < max; i++) {
        if (cat != LCAT_ALL && !(classify_entry(&l->db.entries[i]) & (1u << cat))) continue;
        out[n].idx = i;
        out[n].count = 0;
        out[n].name = l->db.entries[i].name;
        n++;
    }
    if (n > 1) qsort(out, (size_t)n, sizeof(*out), pick_cmp_name);
    return n;
}

/* ---- spawning ----------------------------------------------------------- */

static void launcher_spawn(const char *cmd)
{
    if (!cmd) return;
    char buf[512];
    strncpy(buf, cmd, sizeof(buf) - 1);
    buf[sizeof(buf) - 1] = '\0';
    /* strip %U %u %F %f %i %c %k */
    char *p = buf;
    while ((p = strchr(p, '%'))) {
        if (p[1] && strchr("UuFficKk", p[1])) memmove(p, p + 2, strlen(p + 2) + 1);
        else p++;
    }
    pid_t pid = fork();
    if (pid == 0) {
        setsid();
        execl("/bin/sh", "sh", "-c", buf, (char *)NULL);
        _exit(1);
    } else if (pid > 0) {
        waitpid(pid, NULL, WNOHANG);
    }
}

/* ---- calculator --------------------------------------------------------- */

struct calc_parser {
    const char *p;
    bool ok;
};

static double calc_expr(struct calc_parser *c);

static void calc_ws(struct calc_parser *c) { while (*c->p == ' ') c->p++; }

static double calc_factor(struct calc_parser *c)
{
    calc_ws(c);
    if (*c->p == '-') { c->p++; return -calc_factor(c); }
    if (*c->p == '+') { c->p++; return calc_factor(c); }
    if (*c->p == '(') {
        c->p++;
        double v = calc_expr(c);
        calc_ws(c);
        if (*c->p == ')') c->p++; else c->ok = false;
        return v;
    }
    char *end = NULL;
    double v = strtod(c->p, &end);
    if (end == c->p) { c->ok = false; return 0; }
    c->p = end;
    return v;
}

static double calc_term(struct calc_parser *c)
{
    double v = calc_factor(c);
    for (;;) {
        calc_ws(c);
        char op = *c->p;
        if (op != '*' && op != '/' && op != '%' && op != 'x' && op != 'X') break;
        if ((op == 'x' || op == 'X') && (isalpha((unsigned char)c->p[1]) && c->p[1] != ' ')) break;
        c->p++;
        double r = calc_factor(c);
        if (op == '*') v *= r;
        else if (op == '/') { if (r == 0) { c->ok = false; return 0; } v /= r; }
        else if (op == '%') { if (r == 0) { c->ok = false; return 0; } v = fmod(v, r); }
        else v *= r; /* x/X as multiply only when isolated */
    }
    return v;
}

static double calc_expr(struct calc_parser *c)
{
    double v = calc_term(c);
    for (;;) {
        calc_ws(c);
        char op = *c->p;
        if (op != '+' && op != '-') break;
        c->p++;
        double r = calc_term(c);
        v = (op == '+') ? v + r : v - r;
    }
    return v;
}

/* Evaluate `q` if it looks like an arithmetic expression. Returns true and
 * writes the formatted answer to `out`. */
static bool calc_eval(const char *q, char *out, size_t outsz)
{
    if (!q || !q[0]) return false;
    bool has_digit = false, has_op = false;
    for (const char *p = q; *p; p++) {
        if (isdigit((unsigned char)*p)) has_digit = true;
        else if (strchr("+-*/%()", *p)) has_op = true;
        else if (*p == ' ' || *p == '.' || *p == 'x' || *p == 'X') continue;
        else return false;
    }
    if (!has_digit || !has_op) return false;
    struct calc_parser c = { .p = q, .ok = true };
    double v = calc_expr(&c);
    calc_ws(&c);
    if (!c.ok || *c.p != '\0' || !isfinite(v)) return false;
    if (v == (long long)v) snprintf(out, outsz, "%lld", (long long)v);
    else snprintf(out, outsz, "%.6g", v);
    return true;
}

/* ---- emoji table -------------------------------------------------------- */

struct emoji_entry { const char *glyph; const char *name; };

static const struct emoji_entry emojis[] = {
    { "\xF0\x9F\x98\x80", "smile grin happy cara sonrisa" },
    { "\xF0\x9F\x98\x83", "smile open cara" },
    { "\xF0\x9F\x98\x82", "joy tears risa" },
    { "\xF0\x9F\x98\x85", "sweat sonrisa" },
    { "\xF0\x9F\x98\x86", "sweat grin" },
    { "\xF0\x9F\x98\x89", "wink guino" },
    { "\xF0\x9F\x98\x8A", "blush sonrojo" },
    { "\xF0\x9F\x98\x8D", "heart eyes amor" },
    { "\xF0\x9F\x98\x8E", "sunglasses gafas" },
    { "\xF0\x9F\x98\x98", "kiss beso" },
    { "\xF0\x9F\x98\xAD", "cry llorar" },
    { "\xF0\x9F\x98\xA1", "angry enojado" },
    { "\xF0\x9F\x98\xA2", "sad triste" },
    { "\xF0\x9F\x98\xAE", "neutral" },
    { "\xF0\x9F\x98\xB4", "sleep dormir" },
    { "\xF0\x9F\xA4\x94", "thinking pensar" },
    { "\xF0\x9F\xA4\xA9", "shush silencio" },
    { "\xF0\x9F\x91\x8D", "thumbsup ok pulgar" },
    { "\xF0\x9F\x91\x8E", "thumbsdown pulgar" },
    { "\xF0\x9F\x91\x8F", "clap aplauso" },
    { "\xF0\x9F\x91\x8B", "wave hola saludo" },
    { "\xF0\x9F\x99\x8C", "pray gracias" },
    { "\xF0\x9F\x91\x80", "eyes ojos" },
    { "\xE2\x9D\xA4", "heart corazon amor" },
    { "\xF0\x9F\x94\xA5", "fire fuego" },
    { "\xE2\xAD\x90", "star estrella" },
    { "\xE2\x9C\x85", "check ok" },
    { "\xE2\x9D\x8C", "cross no" },
    { "\xF0\x9F\x93\x8C", "clipboard portapapeles" },
    { "\xF0\x9F\x93\x8E", "pin chincheta" },
    { "\xF0\x9F\x92\xA1", "idea bombilla" },
    { "\xE2\x9A\xA0", "warning alerta" },
    { "\xF0\x9F\x8E\x89", "party fiesta" },
    { "\xF0\x9F\x9A\x80", "rocket cohete" },
    { "\xF0\x9F\x8C\x9F", "globe mundo" },
    { "\xE2\x98\x80", "sun sol" },
    { "\xF0\x9F\x8C\x99", "moon luna" },
    { "\xE2\x9B\x85", "cloud nube" },
    { "\xF0\x9F\x8C\xA7", "rain lluvia" },
    { "\xE2\x9D\x84", "snow nieve" },
};

/* ---- providers ---------------------------------------------------------- */

static int app_match(struct launcher *l, const char *q, struct launcher_result *out, int max)
{
    int idx[256];
    int n = desktop_db_search_fuzzy(&l->db, q, idx, max < 256 ? max : 256);
    int k = 0;
    for (int i = 0; i < n && k < max; i++) {
        struct launcher_result *r = &out[k++];
        memset(r, 0, sizeof(*r));
        snprintf(r->name, sizeof(r->name), "%s", l->db.entries[idx[i]].name);
        snprintf(r->desc, sizeof(r->desc), "%s", l->db.entries[idx[i]].generic_name);
        snprintf(r->icon, sizeof(r->icon), "%s", l->db.entries[idx[i]].icon);
        r->type = LR_APP;
        r->app_index = idx[i];
        r->data = NULL;
    }
    return k;
}

static void app_activate(struct launcher *l, struct launcher_result *r)
{
    if (r->app_index < 0 || r->app_index >= l->db.count) return;
    const struct desktop_entry *e = &l->db.entries[r->app_index];
    launcher_usage_inc(l, e->id);
    launcher_spawn(e->exec);
}

static int calc_match(struct launcher *l, const char *q, struct launcher_result *out, int max)
{
    (void)l;
    if (max < 1) return 0;
    char ans[64];
    if (!calc_eval(q, ans, sizeof(ans))) return 0;
    struct launcher_result *r = &out[0];
    memset(r, 0, sizeof(*r));
    snprintf(r->name, sizeof(r->name), "%s", ans);
    snprintf(r->desc, sizeof(r->desc), "= %s", q);
    snprintf(r->icon, sizeof(r->icon), "%s", "=");
    r->type = LR_CALC;
    r->app_index = -1;
    r->data = strdup(ans);
    return 1;
}

static void calc_activate(struct launcher *l, struct launcher_result *r)
{
    const char *v = r->data ? (const char *)r->data : r->name;
    if (l->clip) { clipboard_add_text(l->clip, v); clipboard_set_text(l->clip, v); }
    log_info("calculator result copied: %s", v);
}

static int emoji_match(struct launcher *l, const char *q, struct launcher_result *out, int max)
{
    (void)l;
    if (!q || strlen(q) < 2) return 0;
    /* allow a leading ':' trigger */
    const char *needle = (q[0] == ':') ? q + 1 : q;
    if (!needle[0]) return 0;
    int k = 0;
    int total = (int)(sizeof(emojis) / sizeof(emojis[0]));
    for (int i = 0; i < total && k < max; i++) {
        if (!strcasestr(emojis[i].name, needle)) continue;
        struct launcher_result *r = &out[k++];
        memset(r, 0, sizeof(*r));
        snprintf(r->name, sizeof(r->name), "%s", emojis[i].glyph);
        snprintf(r->desc, sizeof(r->desc), "%s", emojis[i].name);
        snprintf(r->icon, sizeof(r->icon), "%s", emojis[i].glyph);
        r->type = LR_EMOJI;
        r->app_index = -1;
        r->data = strdup(emojis[i].glyph);
    }
    return k;
}

static void emoji_activate(struct launcher *l, struct launcher_result *r)
{
    const char *g = r->data ? (const char *)r->data : r->name;
    if (l->clip) { clipboard_add_text(l->clip, g); clipboard_set_text(l->clip, g); }
    log_info("emoji copied: %s", g);
}

static bool is_image_name(const char *n)
{
    const char *dot = strrchr(n, '.');
    if (!dot) return false;
    static const char *exts[] = { ".png", ".jpg", ".jpeg", ".bmp", ".tga", ".gif", NULL };
    for (int i = 0; exts[i]; i++)
        if (strcasecmp(dot, exts[i]) == 0) return true;
    return false;
}

/* Wallpaper browser trigger words. Returns the filter remainder (may be empty)
 * when `q` starts with one of them ("wall", "wp:city", "fondo sol", ...). */
static bool wp_query_prefix(const char *q, const char **rest)
{
    static const char *kw[] = { "wallpapers", "wallpaper", "walls", "wall", "wp",
                                "fondos", "fondo", NULL };
    if (!q) return false;
    for (int i = 0; kw[i]; i++) {
        size_t n = strlen(kw[i]);
        if (strncasecmp(q, kw[i], n) != 0) continue;
        const char *r = q + n;
        if (*r != '\0' && *r != ':' && *r != ' ') continue;
        if (*r == ':' || *r == ' ') r++;
        while (*r == ' ') r++;
        *rest = r;
        return true;
    }
    return false;
}

bool launcher_is_wallpaper_query(const char *q)
{
    const char *rest = NULL;
    return wp_query_prefix(q, &rest);
}

static int wp_name_cmp(const void *a, const void *b)
{
    const struct launcher_result *ra = a, *rb = b;
    return strcasecmp(ra->name, rb->name);
}

static int wallpaper_scan_dir(const char *dir, const char *q, struct launcher_result *out, int max, int depth)
{
    DIR *d = opendir(dir);
    if (!d) return 0;
    struct dirent *e;
    int k = 0;
    char subdirs[16][1024];
    int n_sub = 0;
    while ((e = readdir(d)) && k < max) {
        if (e->d_name[0] == '.') continue;
        char full[1024];
        snprintf(full, sizeof(full), "%s/%s", dir, e->d_name);
        if (!is_image_name(e->d_name)) {
            if (depth > 0 && n_sub < 16) {
                struct stat st;
                if (lstat(full, &st) == 0 && S_ISDIR(st.st_mode))
                    snprintf(subdirs[n_sub++], sizeof(subdirs[0]), "%s", full);
            }
            continue;
        }
        if (q[0] && !strcasestr(e->d_name, q)) continue;
        struct launcher_result *r = &out[k++];
        memset(r, 0, sizeof(*r));
        snprintf(r->name, sizeof(r->name), "%s", e->d_name);
        snprintf(r->desc, sizeof(r->desc), "%s", dir);
        snprintf(r->icon, sizeof(r->icon), "%s", "\xF0\x9F\x96\xBC"); /* 🖼 */
        r->type = LR_WALLPAPER;
        r->app_index = -1;
        r->data = strdup(full);
    }
    closedir(d);
    for (int i = 0; i < n_sub && k < max; i++)
        k += wallpaper_scan_dir(subdirs[i], q, &out[k], max - k, depth - 1);
    return k;
}

static int wallpaper_match(struct launcher *l, const char *q, struct launcher_result *out, int max)
{
    if (!l->wp || !q) return 0;
    const char *filter = NULL;
    bool browse = wp_query_prefix(q, &filter);
    if (!browse) {
        if (strlen(q) < 2) return 0;
        filter = q;
    }

    char dirs[8][1024];
    int nd = 0;
    const char *home = getenv("HOME");
    const char *own = wallpaper_get_dir(l->wp);
    if (own && own[0]) snprintf(dirs[nd++], sizeof(dirs[0]), "%s", own);
    if (home) {
        const char *subs[] = { "Pictures/Wallpapers", "Pictures/wallpapers",
                               "Pictures", "Wallpapers", "wallpapers" };
        for (size_t i = 0; i < sizeof(subs) / sizeof(subs[0]) && nd < 8; i++)
            snprintf(dirs[nd++], sizeof(dirs[0]), "%s/%s", home, subs[i]);
    }
    const char *sys[] = { "/usr/share/wallpapers", "/usr/share/backgrounds" };
    for (size_t i = 0; i < sizeof(sys) / sizeof(sys[0]) && nd < 8; i++)
        snprintf(dirs[nd++], sizeof(dirs[0]), "%s", sys[i]);

    int k = 0;
    for (int i = 0; i < nd && k < max; i++) {
        bool dup = false;
        for (int j = 0; j < i; j++) if (strcmp(dirs[j], dirs[i]) == 0) dup = true;
        if (dup) continue;

        int room = max - k;
        struct launcher_result *tmp = calloc((size_t)room, sizeof(*tmp));
        if (!tmp) break;
        int n = wallpaper_scan_dir(dirs[i], filter, tmp, room, 1);
        for (int a = 0; a < n && k < max; a++) {
            bool seen = false;
            for (int b = 0; b < k; b++) {
                if (out[b].data && tmp[a].data &&
                    strcmp((const char *)out[b].data, (const char *)tmp[a].data) == 0) {
                    seen = true;
                    break;
                }
            }
            if (seen) {
                free(tmp[a].data);
                continue;
            }
            out[k++] = tmp[a];
        }
        free(tmp);
    }
    /* sort alphabetically so the browser groups nicely */
    if (k > 1) qsort(out, k, sizeof(*out), wp_name_cmp);
    return k;
}

static void wallpaper_activate(struct launcher *l, struct launcher_result *r)
{
    if (l->wp && r->data) {
        const char *p = (const char *)r->data;
        wallpaper_set_enabled(l->wp, true);
        wallpaper_set_path(l->wp, p);
        /* wallpaper_set_path keeps the previous image when decoding fails. */
        if (strcmp(wallpaper_get_path(l->wp), p) != 0) {
            log_warn("wallpaper from launcher failed to load: %s", p);
            return;
        }
        config_write_wallpaper_enabled(true);
        config_write_wallpaper_path(p);
        log_info("wallpaper set from launcher: %s", p);
    }
}

static int run_match(struct launcher *l, const char *q, struct launcher_result *out, int max)
{
    (void)l;
    if (!q || q[0] != '>' || max < 1) return 0;
    const char *cmd = q + 1;
    while (*cmd == ' ') cmd++;
    if (!cmd[0]) return 0;
    struct launcher_result *r = &out[0];
    memset(r, 0, sizeof(*r));
    snprintf(r->name, sizeof(r->name), "%s", cmd);
    snprintf(r->desc, sizeof(r->desc), "%s", "Ejecutar comando");
    snprintf(r->icon, sizeof(r->icon), "%s", ">");
    r->type = LR_GENERIC;
    r->app_index = -1;
    r->data = strdup(cmd);
    return 1;
}

static void run_activate(struct launcher *l, struct launcher_result *r)
{
    (void)l;
    if (r->data) launcher_spawn((const char *)r->data);
}

static struct launcher_provider prov_app = { .name = "apps", .match = app_match, .activate = app_activate };
static struct launcher_provider prov_calc = { .name = "calc", .match = calc_match, .activate = calc_activate };
static struct launcher_provider prov_emoji = { .name = "emoji", .match = emoji_match, .activate = emoji_activate };
static struct launcher_provider prov_wp = { .name = "wallpapers", .match = wallpaper_match, .activate = wallpaper_activate };
static struct launcher_provider prov_run = { .name = "run", .match = run_match, .activate = run_activate };

void launcher_register_default_providers(struct launcher *l)
{
    /* order matters: calc first, then apps, then the optional sources */
    launcher_register_provider(l, &prov_calc);
    launcher_register_provider(l, &prov_app);
    launcher_register_provider(l, &prov_emoji);
    launcher_register_provider(l, &prov_wp);
    launcher_register_provider(l, &prov_run);
}

static void launcher_clear_icons(struct launcher *l)
{
    for (int i = 0; i < l->icon_n; i++)
        if (l->icons[i]) cairo_surface_destroy(l->icons[i]);
    l->icon_n = 0;
}

/* ---- icon cache --------------------------------------------------------- */

cairo_surface_t *launcher_icon_for(struct launcher *l, int idx, int px)
{
    if (!l || idx < 0 || idx >= l->count) return NULL;
    if (l->results[idx].type != LR_APP) return NULL;
    int ai = l->results[idx].app_index;
    if (ai < 0 || ai >= l->db.count) return NULL;
    if (px <= 0) px = 22;
    for (int i = 0; i < l->icon_n; i++)
        if (l->icon_idx[i] == ai && l->icon_px[i] == px) return l->icons[i];
    if (l->icon_n >= ICON_CACHE_SLOTS) return NULL;
    const char *name = l->db.entries[ai].icon;
    cairo_surface_t *s = name[0] ? icon_load_surface(name, px) : NULL;
    l->icon_idx[l->icon_n] = ai;
    l->icon_px[l->icon_n] = px;
    l->icons[l->icon_n] = s;
    l->icon_n++;
    return s;
}

static void launcher_clear_results(struct launcher *l);
static void launcher_rebuild(struct launcher *l);

/* ---- lifecycle ---------------------------------------------------------- */

void launcher_register_provider(struct launcher *l, struct launcher_provider *p)
{
    if (!l || !p || l->n_providers >= LAUNCHER_MAX_PROVIDERS) return;
    l->providers[l->n_providers++] = p;
}

struct launcher *launcher_create(struct wayland_ctx *ctx)
{
    if (!ctx) return NULL;
    struct launcher *l = calloc(1, sizeof(*l));
    if (!l) return NULL;
    l->ctx = ctx;
    l->visible = false;
    l->query[0] = '\0';
    l->category = LCAT_FAVORITES;
    desktop_db_init(&l->db);
    desktop_db_load_system(&l->db);
    launcher_load_persistence(l);
    launcher_register_default_providers(l);
    launcher_rebuild(l);
    log_info("launcher loaded %d desktop entries (%d providers, %d favorites, %d usage entries)",
             l->db.count, l->n_providers, l->n_favorites, l->n_usage);
    return l;
}

void launcher_destroy(struct launcher *l)
{
    if (!l) return;
    launcher_clear_results(l);
    launcher_clear_icons(l);
    desktop_db_free(&l->db);
    free(l);
}

void launcher_set_clipboard(struct launcher *l, struct clipboard *clip) { if (l) l->clip = clip; }
void launcher_set_wallpaper(struct launcher *l, struct wallpaper *wp) { if (l) l->wp = wp; }
void launcher_set_config(struct launcher *l, const struct config *cfg) { if (l) l->cfg = cfg; }

void launcher_show(struct launcher *l)
{
    if (!l) return;
    l->visible = true;
    l->query[0] = '\0';
    launcher_set_query(l, "");
}

void launcher_hide(struct launcher *l)
{
    if (!l) return;
    l->visible = false;
}

void launcher_toggle(struct launcher *l)
{
    if (!l) return;
    if (l->visible) launcher_hide(l);
    else launcher_show(l);
}

bool launcher_is_visible(struct launcher *l)
{
    return l && l->visible;
}

static void launcher_clear_results(struct launcher *l)
{
    for (int i = 0; i < l->count; i++)
        if (l->results[i].data) { free(l->results[i].data); l->results[i].data = NULL; }
    l->count = 0;
}

static void launcher_add_app_result(struct launcher *l, int app_index)
{
    if (!l || app_index < 0 || app_index >= l->db.count || l->count >= LAUNCHER_MAX_RESULTS) return;
    const struct desktop_entry *e = &l->db.entries[app_index];
    struct launcher_result *r = &l->results[l->count++];
    memset(r, 0, sizeof(*r));
    snprintf(r->name, sizeof(r->name), "%s", e->name);
    snprintf(r->desc, sizeof(r->desc), "%s", e->generic_name);
    snprintf(r->icon, sizeof(r->icon), "%s", e->icon);
    r->type = LR_APP;
    r->app_index = app_index;
    r->data = NULL;
}

/* Recompute the result list from the current query and category. */
static void launcher_rebuild(struct launcher *l)
{
    if (!l) return;
    launcher_clear_results(l);
    launcher_clear_icons(l);

    if (l->query[0] == '\0') {
        struct app_pick picks[LAUNCHER_MAX_RESULTS];
        int n = 0;
        if (l->category == LCAT_FAVORITES) {
            n = collect_pinned(l, picks, LAUNCHER_MAX_RESULTS);
            int used = collect_used(l, picks + n, LAUNCHER_MAX_RESULTS - n);
            if (used > LAUNCHER_FAV_USED_LIMIT) used = LAUNCHER_FAV_USED_LIMIT;
            n += used;
        } else {
            n = collect_category(l, l->category, picks, LAUNCHER_MAX_RESULTS);
        }
        for (int i = 0; i < n; i++) launcher_add_app_result(l, picks[i].idx);
        return;
    }

    bool wp_browse = launcher_is_wallpaper_query(l->query);
    int cap = wp_browse ? 12 : LAUNCHER_MAX_RESULTS;
    for (int i = 0; i < l->n_providers && l->count < cap; i++) {
        struct launcher_provider *p = l->providers[i];
        if (!p || !p->match) continue;
        if (wp_browse && p != &prov_wp) continue;
        int n = p->match(l, l->query, &l->results[l->count], cap - l->count);
        if (n < 0) n = 0;
        l->count += n;
    }
}

void launcher_set_query(struct launcher *l, const char *q)
{
    if (!l || !q) return;
    strncpy(l->query, q, sizeof(l->query) - 1);
    l->query[sizeof(l->query) - 1] = '\0';
    launcher_rebuild(l);
}

/* ---- categories / favorites API ----------------------------------------- */

const char *launcher_category_label(int cat)
{
    switch (cat) {
        case LCAT_FAVORITES: return "Favoritas";
        case LCAT_ALL: return "Todas";
        case LCAT_DEVELOPMENT: return "Desarrollo";
        case LCAT_GAMES: return "Juegos";
        case LCAT_GRAPHICS: return "Gráficos";
        case LCAT_HELP: return "Ayuda";
        case LCAT_INTERNET: return "Internet";
        case LCAT_MULTIMEDIA: return "Multimedia";
        case LCAT_OFFICE: return "Oficina";
        case LCAT_SYSTEM: return "Sistema";
        case LCAT_UTILITIES: return "Utilidades";
        default: return "";
    }
}

int launcher_category_count(struct launcher *l, int cat)
{
    if (!l || cat < 0 || cat >= LCAT_MAX) return 0;
    if (cat == LCAT_ALL) return l->db.count;
    if (cat == LCAT_FAVORITES) {
        struct app_pick p[LAUNCHER_MAX_RESULTS];
        int total = 0;
        int pn = collect_pinned(l, p, LAUNCHER_MAX_RESULTS);
        total += pn;
        int room = LAUNCHER_MAX_RESULTS - total;
        if (room > 0) {
            int un = collect_used(l, p, room);
            if (un > LAUNCHER_FAV_USED_LIMIT) un = LAUNCHER_FAV_USED_LIMIT;
            total += un;
        }
        return total > LAUNCHER_MAX_RESULTS ? LAUNCHER_MAX_RESULTS : total;
    }
    int n = 0;
    for (int i = 0; i < l->db.count; i++)
        if (classify_entry(&l->db.entries[i]) & (1u << cat)) n++;
    return n;
}

int launcher_get_category(struct launcher *l)
{
    return l ? l->category : LCAT_ALL;
}

int launcher_effective_category(struct launcher *l)
{
    if (!l) return LCAT_ALL;
    return l->query[0] ? LCAT_ALL : l->category;
}

void launcher_set_category(struct launcher *l, int cat)
{
    if (!l) return;
    if (cat < 0 || cat >= LCAT_MAX) cat = LCAT_ALL;
    l->category = cat;
    l->query[0] = '\0';
    launcher_rebuild(l);
}

bool launcher_is_favorite(struct launcher *l, int app_index)
{
    if (!l || app_index < 0 || app_index >= l->db.count) return false;
    return id_list_has(l->favorites, l->n_favorites, l->db.entries[app_index].id);
}

void launcher_toggle_favorite(struct launcher *l, int app_index)
{
    if (!l || app_index < 0 || app_index >= l->db.count) return;
    const char *id = l->db.entries[app_index].id;
    if (id_list_has(l->favorites, l->n_favorites, id)) {
        id_list_remove(l->favorites, &l->n_favorites, id);
        id_list_add(l->hidden, &l->n_hidden, LAUNCHER_MAX_FAVS, id);
    } else {
        id_list_remove(l->hidden, &l->n_hidden, id);
        id_list_add(l->favorites, &l->n_favorites, LAUNCHER_MAX_FAVS, id);
    }
    launcher_save_favorites(l);
    launcher_rebuild(l);
}

void launcher_remove_from_favorites(struct launcher *l, int app_index)
{
    if (!l || app_index < 0 || app_index >= l->db.count) return;
    const char *id = l->db.entries[app_index].id;
    id_list_remove(l->favorites, &l->n_favorites, id);
    id_list_add(l->hidden, &l->n_hidden, LAUNCHER_MAX_FAVS, id);
    launcher_save_favorites(l);
    launcher_rebuild(l);
}

void launcher_get_query(struct launcher *l, char *out, size_t outsz)
{
    if (!l || !out || outsz == 0) return;
    strncpy(out, l->query, outsz - 1);
    out[outsz - 1] = '\0';
}

void launcher_get_results_list(struct launcher *l, struct launcher_result *out, int *count_out, int maxn)
{
    if (!l || !out || !count_out || maxn <= 0) return;
    int n = l->count < maxn ? l->count : maxn;
    memcpy(out, l->results, n * sizeof(struct launcher_result));
    *count_out = n;
}

void launcher_activate_result(struct launcher *l, struct launcher_result *r)
{
    if (!l || !r) return;
    for (int i = 0; i < l->n_providers; i++) {
        struct launcher_provider *p = l->providers[i];
        if (!p || !p->activate) continue;
        if ((r->type == LR_APP && p == &prov_app) ||
            (r->type == LR_CALC && p == &prov_calc) ||
            (r->type == LR_EMOJI && p == &prov_emoji) ||
            (r->type == LR_WALLPAPER && p == &prov_wp) ||
            (r->type == LR_GENERIC && p == &prov_run)) {
            p->activate(l, r);
            l->visible = false;
            return;
        }
    }
}

void launcher_exec_selected(struct launcher *l)
{
    if (!l || l->count <= 0) return;
    launcher_activate_result(l, &l->results[0]);
}
