#define _GNU_SOURCE
#include "control/control_center.h"
#include "core/output.h"
#include "core/panel.h"
#include "config/config.h"
#include "wallpaper/wallpaper.h"
#include "session/session_actions.h"
#include "session/lock_screen.h"
#include "session/idle.h"
#include "bar/sysinfo.h"
#include "notify/notification.h"
#include "compositors/niri_ipc.h"
#include "util/weather.h"
#include "util/log.h"
#include "util/proc.h"

#include <cairo.h>
#include <math.h>
#include <pango/pangocairo.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <xkbcommon/xkbcommon-keysyms.h>

/* Quick-settings overlay: the Noctalia control center (specs/features/005).
 * A side panel with four tabs (home / notifications / shortcuts / screen) and,
 * on the home tab, Wi-Fi, Bluetooth, dark mode, mute, night light and power
 * profile toggles, volume/brightness sliders, wallpaper controls, session
 * buttons and a weather card. */

#define CC_W 420
#define CC_H 700
#define CC_PAD 16.0
#define CC_TITLE_H 26.0
#define CC_TAB_H 34.0
#define CC_TAB_GAP 6.0
#define CC_GAP 12.0
#define CC_CARD_GAP 10.0
#define CC_BAND_H 44.0
#define CC_SOUND_H 82.0
#define CC_BRI_H 52.0
#define CC_CONN_H 82.0
#define CC_STAT_H 94.0
#define CC_TILE_N 4
#define CC_TILE_GAP 6.0
#define CC_TILE_GAP_X 8.0
#define CC_TILE_H 54.0
#define CC_SESSION_H 68.0
#define CC_SESSION_GAP 8.0
#define CC_SW_W 32.0
#define CC_SW_H 16.0
#define CC_MUTE_B 22.0
#define CC_TRACK_HIT_H 24.0
#define CC_POWER_H 40.0
#define CC_POWER_GAP 8.0
#define CC_PWR_N 5
#define CC_LOCK_H 52.0

enum cc_tab { TAB_HOME = 0, TAB_NOTIF, TAB_SHORTCUTS, TAB_SCREEN, TAB_SETTINGS, TAB_MAX };

static const char *cc_tab_name(int t)
{
    switch (t) {
        case TAB_HOME: return "Inicio";
        case TAB_NOTIF: return "Notif.";
        case TAB_SHORTCUTS: return "Atajos";
        case TAB_SCREEN: return "Pantalla";
        case TAB_SETTINGS: return "⚙";
        default: return "";
    }
}

enum cc_toggle {
    CC_WIFI = 0,
    CC_BT,
    CC_DARK,
    CC_MUTE,
    CC_NIGHT,
    CC_POWER,
    CC_BAR_WEA,
    CC_WP_DIR,
    CC_MIC_MUTE,
    CC_KEEP_AWAKE,
    CC_TOGGLE_MAX
};

enum cc_power_btn { PWR_LOCK = 0, PWR_SUSPEND, PWR_LOGOUT, PWR_REBOOT, PWR_OFF };

enum cc_hover {
    CC_HOVER_NONE = -1,
    CC_HOVER_VOLUME = 100,
    CC_HOVER_BRIGHTNESS = 101,
    CC_HOVER_MIC = 102,
    CC_HOVER_VOL_MUTE = 103,
    CC_HOVER_MIC_MUTE = 104,
    CC_HOVER_POWER_BASE = 200,
    CC_HOVER_TAB_BASE = 300,
    CC_HOVER_SC_BASE = 400,
    CC_HOVER_NF_BASE = 500,
    CC_HOVER_WIN_BASE = 600,
    CC_HOVER_NF_CLEAR = 700,
    CC_HOVER_LOCK = 800,
    CC_HOVER_GEAR = 850,
    CC_HOVER_SET_BASE = 900,
    CC_HOVER_BAND_DARK = 950,
    CC_HOVER_BAND_AWAKE = 951,
    CC_HOVER_TILE_BASE = 960,
    CC_HOVER_CONN_BASE = 970,
    CC_HOVER_WIFI_SW = 975,
    CC_HOVER_BT_SW = 976,
};

enum cc_icon {
    CI_SPEAKER = 0,
    CI_SPEAKER_MUTE,
    CI_MIC,
    CI_MIC_MUTE,
    CI_WIFI,
    CI_BT,
    CI_LAN,
    CI_IMAGE,
    CI_FOLDER,
    CI_WEATHER,
    CI_BOLT,
    CI_LOCK,
    CI_MOON,
    CI_LOGOUT,
    CI_REBOOT,
    CI_POWER,
    CI_SUN,
    CI_EYE
};

struct cc_geom {
    double band_x, band_y, band_w, band_h;
    double dark_sw_x, dark_sw_y, dark_sw_w, dark_sw_h;
    double awake_sw_x, awake_sw_y, awake_sw_w, awake_sw_h;
    double vol_x, vol_y, vol_w, vol_h;
    double mic_x, mic_y, mic_w, mic_h;
    double vol_mute_x, vol_mute_y, vol_mute_w, vol_mute_h;
    double mic_mute_x, mic_mute_y, mic_mute_w, mic_mute_h;
    double vol_bar_x, vol_bar_y, vol_bar_w, vol_bar_h;
    double mic_bar_x, mic_bar_y, mic_bar_w, mic_bar_h;
    double bri_x, bri_y, bri_w, bri_h;
    double bri_bar_x, bri_bar_y, bri_bar_w, bri_bar_h;
    double conn_x, conn_y, conn_w, conn_h;
    double conn_seg_x[3], conn_seg_w;
    double wifi_sw_x, wifi_sw_y, wifi_sw_w, wifi_sw_h;
    double bt_sw_x, bt_sw_y, bt_sw_w, bt_sw_h;
    double stat_x, stat_y, stat_w, stat_h;
    double tile_x[CC_TILE_N], tile_y, tile_w, tile_h;
    double pwr_x[CC_PWR_N], pwr_y, pwr_w, pwr_h;
    double wth_x, wth_y, wth_w, wth_h;
};

struct cc_shortcut {
    const char *label;
    const char *glyph;
    const char *cmd;
};

#define CC_SC_N 10
static const struct cc_shortcut cc_shortcuts[CC_SC_N] = {
    { "Terminal",  "T", "foot || alacritty || kitty || xterm || st" },
    { "Archivos",  "F", "thunar || pcmanfm || nautilus || xdg-open \"$HOME\"" },
    { "Navegador", "W", "firefox || chromium || xdg-open https://duckduckgo.com" },
    { "Editor",    "E", "gnome-text-editor || gedit || kate || xed || mousepad || featherpad" },
    { "Captura",   "C", "mkdir -p \"$HOME/Pictures\"; grim \"$HOME/Pictures/screenshot-$(date +%Y%m%d-%H%M%S).png\"" },
    { "Bloquear",  "L", "@lock" },
    { "Lanzador",  "K", "@launcher" },
    { "Pantalla",  "S", "@screen_off" },
    { "Red",       "N", "@network" },
    { "Bluetooth", "B", "@bluetooth" },
};

/* ---- settings tab model ------------------------------------------------ */

#define CC_SET_ROW_H 44.0
#define CC_SET_HDR_H 30.0
#define CC_SET_STEP_BW 28.0
#define CC_SET_VAL_W 66.0

enum cc_set_id {
    SET_DARK = 0,
    SET_NIGHT,
    SET_DYNAMIC,
    SET_BAR_HEIGHT,
    SET_BAR_PADDING,
    SET_BAR_SPACING,
    SET_BAR_DESIGN,
    SET_BAR_POSITION,
    SET_BAR_SCALE,
    SET_BAR_GLASS,
    SET_BAR_MARGIN,
    SET_BAR_RADIUS,
    SET_BAR_AUTOHIDE,
    SET_FONT_SIZE,
    SET_BAR_VISIBLE,
    SET_WP_ENABLED,
    SET_WP_FILL,
    SET_WP_TRANSITION,
    SET_WP_INTERVAL,
    SET_WP_RANDOM,
    SET_DOCK_ENABLED,
    SET_DOCK_AUTOHIDE,
    SET_WIDGETS_ENABLED,
    SET_WIDGETS_CLOCK,
    SET_WIDGETS_SYSMON,
    SET_IDLE_ENABLED,
    SET_LOCK,
    SET_LOCK_TIMEOUT,
    SET_SCREEN_OFF,
    SET_OPEN_CONFIG,
};

enum cc_set_kind {
    CC_SET_ROW_HEADER = 0,
    CC_SET_ROW_TOGGLE,
    CC_SET_ROW_STEP,
    CC_SET_ROW_ACTION,
};

struct cc_set_row {
    enum cc_set_kind kind;
    const char *label;
    int id;
};

static const struct cc_set_row cc_set_rows[] = {
    { CC_SET_ROW_HEADER, "Apariencia", -1 },
    { CC_SET_ROW_TOGGLE, "Modo oscuro", SET_DARK },
    { CC_SET_ROW_TOGGLE, "Luz nocturna", SET_NIGHT },
    { CC_SET_ROW_TOGGLE, "Tema según el fondo", SET_DYNAMIC },
    { CC_SET_ROW_STEP,   "Altura de la barra", SET_BAR_HEIGHT },
    { CC_SET_ROW_STEP,   "Margen de la barra", SET_BAR_PADDING },
    { CC_SET_ROW_STEP,   "Separación de widgets", SET_BAR_SPACING },
    { CC_SET_ROW_STEP,   "Tamaño de fuente", SET_FONT_SIZE },
    { CC_SET_ROW_HEADER, "Barra", -1 },
    { CC_SET_ROW_STEP,   "Diseño", SET_BAR_DESIGN },
    { CC_SET_ROW_STEP,   "Posición", SET_BAR_POSITION },
    { CC_SET_ROW_STEP,   "Escala", SET_BAR_SCALE },
    { CC_SET_ROW_STEP,   "Opacidad", SET_BAR_GLASS },
    { CC_SET_ROW_STEP,   "Margen flotante", SET_BAR_MARGIN },
    { CC_SET_ROW_STEP,   "Radio de esquina", SET_BAR_RADIUS },
    { CC_SET_ROW_TOGGLE, "Ocultar al salir", SET_BAR_AUTOHIDE },
    { CC_SET_ROW_TOGGLE, "Mostrar barra", SET_BAR_VISIBLE },
    { CC_SET_ROW_HEADER, "Escritorio", -1 },
    { CC_SET_ROW_TOGGLE, "Fondo de pantalla", SET_WP_ENABLED },
    { CC_SET_ROW_STEP,   "Ajuste del fondo", SET_WP_FILL },
    { CC_SET_ROW_STEP,   "Transición del fondo", SET_WP_TRANSITION },
    { CC_SET_ROW_STEP,   "Rotación automática", SET_WP_INTERVAL },
    { CC_SET_ROW_TOGGLE, "Orden aleatorio", SET_WP_RANDOM },
    { CC_SET_ROW_HEADER, "Dock y widgets", -1 },
    { CC_SET_ROW_TOGGLE, "Mostrar dock", SET_DOCK_ENABLED },
    { CC_SET_ROW_TOGGLE, "Ocultar dock al salir", SET_DOCK_AUTOHIDE },
    { CC_SET_ROW_TOGGLE, "Widgets del escritorio", SET_WIDGETS_ENABLED },
    { CC_SET_ROW_TOGGLE, "Reloj grande", SET_WIDGETS_CLOCK },
    { CC_SET_ROW_TOGGLE, "Monitor CPU/RAM", SET_WIDGETS_SYSMON },
    { CC_SET_ROW_HEADER, "Sesión", -1 },
    { CC_SET_ROW_TOGGLE, "Suspender por inactividad", SET_IDLE_ENABLED },
    { CC_SET_ROW_TOGGLE, "Bloqueo de pantalla", SET_LOCK },
    { CC_SET_ROW_STEP,   "Bloquear tras", SET_LOCK_TIMEOUT },
    { CC_SET_ROW_STEP,   "Apagar pantalla tras", SET_SCREEN_OFF },
    { CC_SET_ROW_HEADER, "Sistema", -1 },
    { CC_SET_ROW_ACTION, "Editar config.toml", SET_OPEN_CONFIG },
};

#define CC_SET_N ((int)(sizeof(cc_set_rows) / sizeof(cc_set_rows[0])))

struct cc_set_geom {
    double y[CC_SET_N];
    double h[CC_SET_N];
};

struct control_center {
    struct panel panel;
    struct output *fallback_out;
    const struct config *cfg;
    struct session_actions *sa;
    struct lock_screen *lock;
    const struct notification_store *nstore;
    struct niri_ipc *niri;
    struct idle_manager *idle;
    void (*shortcut_fn)(void *userdata, const char *id);
    void *shortcut_ud;

    PangoLayout *l_title, *l_body, *l_small, *l_bold;

    int tab;
    int hover_tab;

    bool wifi, bt, dark, mute, night;
    bool mic_mute, keep_awake;
    bool lan_on; /* ethernet link state */
    char lan_name[48];
    char wifi_ssid[48];
    char bt_name[48];
    bool lock_enabled; /* mirror of config lock.enabled */
    bool bar_weather; /* mirror of config bar.show_weather */
    char wp_dir[512]; /* mirror of config wallpaper.dir */
    /* settings tab mirrors (kept in sync with the live config) */
    int set_bar_height;
    int set_bar_padding;
    int set_bar_spacing;
    int set_bar_design;
    int set_bar_position;
    int set_bar_scale;
    int set_bar_glass;
    int set_bar_margin;
    int set_bar_radius;
    bool set_bar_autohide;
    int set_font_size;
    int set_lock_timeout;
    int set_screen_off;
    int set_wp_interval;
    int set_wp_transition;
    int set_wp_fill;
    bool set_wp_random;
    bool set_wp_enabled;
    bool set_bar_visible;
    bool set_idle_enabled;
    bool set_dock_enabled;
    bool set_dock_autohide;
    bool set_widgets_enabled;
    bool set_widgets_clock;
    bool set_widgets_sysmon;
    bool set_dynamic;
    double set_scroll; /* settings tab scroll offset, px */
    int power;      /* 0 balanced, 1 performance, 2 power-saver */
    int volume;     /* 0..100 */
    int mic_volume; /* 0..100 */
    int brightness; /* 0..100 */
    struct sysinfo_state sys;
    int hover;
    int last_ncount;
    time_t start_time;
    char w_loc[64];
    char w_temp[24];
    char w_cond[48];
    char w_extra[64];
    char w_icon[16];
    char w_moon[32];
    double w_moon_phase;
    bool w_ok;
    time_t w_mtime;
    time_t w_fetched;
};

static void rounded_rect(cairo_t *cr, double x, double y, double w, double h, double r)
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

#define CC_WEATHER_CACHE "/tmp/emancipation-weather.txt"
#define CC_WEATHER_TTL   1800

static void cc_weather_refresh(void)
{
    pid_t pid = fork();
    if (pid != 0) return;
    setsid();
    int dn = open("/dev/null", O_RDWR);
    if (dn >= 0) { dup2(dn, 0); dup2(dn, 1); dup2(dn, 2); if (dn > 2) close(dn); }
    execl("/bin/sh", "sh", "-c",
          "python3 -c \""
          "import urllib.request,json;"
          "j=lambda u:json.loads(urllib.request.urlopen(u,timeout=12).read().decode());"
          "g=j('https://ipinfo.io/json');"
          "lat,lon=g.get('loc','0,0').split(',');"
           "w=j('https://api.open-meteo.com/v1/forecast?latitude='+lat+'&longitude='+lon"
           "+'&current=temperature_2m,relative_humidity_2m,wind_speed_10m,weather_code,is_day&daily=moon_phase&timezone=auto');"
           "c=w['current'];"
           "m=w.get('daily',{}).get('moon_phase',[0.5])[0] if 'daily' in w else 0.5;"
           "print('%s|%.1f|%d|%d|%.0f|%d|%.3f' % (g.get('city',''),c['temperature_2m'],"
           "int(c['weather_code']),int(c['relative_humidity_2m']),c['wind_speed_10m'],"
           "int(c.get('is_day',1)),m),end='')\""
          " > " CC_WEATHER_CACHE ".tmp"
          " && mv " CC_WEATHER_CACHE ".tmp " CC_WEATHER_CACHE,
          (char *)NULL);
    _exit(127);
}

/* Map WMO weather code to an emoji glyph and a Spanish label. */
static const char *cc_weather_icon(int code, int is_day, double moon_phase)
{
    return weather_glyph(code, is_day, moon_phase);
}

static const char *cc_moon_icon(double phase)
{
    return weather_moon_glyph(phase);
}

static void cc_moon_name(double phase, char *out, size_t n)
{
    if (phase < 0.02 || phase >= 0.98) snprintf(out, n, "Luna nueva");
    else if (phase < 0.23) snprintf(out, n, "Creciente");
    else if (phase < 0.27) snprintf(out, n, "Cuarto creciente");
    else if (phase < 0.48) snprintf(out, n, "Gibosa creciente");
    else if (phase < 0.52) snprintf(out, n, "Llena");
    else if (phase < 0.73) snprintf(out, n, "Gibosa menguante");
    else if (phase < 0.77) snprintf(out, n, "Cuarto menguante");
    else snprintf(out, n, "Menguante");
}

static void cc_weather_load(struct control_center *cc)
{
    struct stat st;
    if (stat(CC_WEATHER_CACHE, &st) != 0) return;
    if (st.st_mtime == cc->w_mtime) return;
    FILE *f = fopen(CC_WEATHER_CACHE, "r");
    if (!f) return;
    char buf[256];
    size_t r = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    buf[r] = '\0';
    char *nl = strchr(buf, '\n');
    if (nl) *nl = '\0';
    cc->w_mtime = st.st_mtime;
    if (!buf[0]) return;

    char *parts[7] = {0};
    int np = 0;
    char *save = buf;
    while (np < 7) {
        parts[np++] = save;
        char *bar = strchr(save, '|');
        if (!bar) break;
        *bar = '\0';
        save = bar + 1;
    }
    if (np < 3) return;
    char *loc = parts[0];
    char *comma = strchr(loc, ',');
    if (comma) *comma = '\0';
    while (*loc == ' ') loc++;
    snprintf(cc->w_loc, sizeof(cc->w_loc), "%.*s", (int)sizeof(cc->w_loc) - 1, loc);
    int code = atoi(parts[2]);
    int is_day = (np >= 6) ? atoi(parts[5]) : 1;
    cc->w_moon_phase = (np >= 7) ? atof(parts[6]) : 0.5;
    cc_moon_name(cc->w_moon_phase, cc->w_moon, sizeof(cc->w_moon));
    double tp = atof(parts[1]);
    snprintf(cc->w_temp, sizeof(cc->w_temp), "%d\xC2\xB0""C", (int)(tp + (tp >= 0 ? 0.5 : -0.5)));
    weather_label_es(code, cc->w_cond, sizeof(cc->w_cond));
    const char *icon = cc_weather_icon(code, is_day, cc->w_moon_phase);
    snprintf(cc->w_icon, sizeof(cc->w_icon), "%s", icon);
    char extra[64] = "";
    if (np >= 5) snprintf(extra, sizeof(extra), "H %s%%   V %s km/h", parts[3], parts[4]);
    else if (np >= 4) snprintf(extra, sizeof(extra), "Humedad %s%%", parts[3]);
    snprintf(cc->w_extra, sizeof(cc->w_extra), "%s", extra);
    cc->w_ok = true;
}

static void cc_exec(const char *cmd)
{
    pid_t pid = fork();
    if (pid == 0) {
        setsid();
        execl("/bin/sh", "sh", "-c", cmd, (char *)NULL);
        _exit(1);
    }
}

static bool cc_run(const char *cmd, char *out, size_t n)
{
    if (out && n) out[0] = '\0';
    return proc_capture(cmd, out, n, 600);
}

static void cc_trim(char *s)
{
    size_t n = strlen(s);
    while (n > 0 && (s[n - 1] == '\n' || s[n - 1] == '\r' || s[n - 1] == ' '))
        s[--n] = '\0';
}

static void cc_query_state(struct control_center *cc)
{
    char buf[256];
    if (cc_run("nmcli -t radio wifi 2>/dev/null", buf, sizeof(buf)))
        cc->wifi = strstr(buf, "enabled") != NULL;

    /* active SSID (best effort; no backends in the live image) */
    cc->wifi_ssid[0] = '\0';
    if (cc->wifi && cc_run("iwgetid -r 2>/dev/null || nmcli -t -f active,ssid dev wifi "
                           "2>/dev/null | sed -n 's/^yes://p' | head -n1",
                           buf, sizeof(buf))) {
        cc_trim(buf);
        snprintf(cc->wifi_ssid, sizeof(cc->wifi_ssid), "%.*s", (int)sizeof(cc->wifi_ssid) - 1, buf);
    }

    if (cc_run("bluetoothctl show 2>/dev/null", buf, sizeof(buf)))
        cc->bt = strstr(buf, "Powered: yes") != NULL;
    cc->bt_name[0] = '\0';
    if (cc->bt && cc_run("bluetoothctl info 2>/dev/null | "
                         "sed -n 's/^[[:space:]]*Name: //p' | head -n1",
                         buf, sizeof(buf))) {
        cc_trim(buf);
        snprintf(cc->bt_name, sizeof(cc->bt_name), "%.*s", (int)sizeof(cc->bt_name) - 1, buf);
    }

    /* Ethernet: NetworkManager first, sysfs fallback. */
    cc->lan_on = false;
    cc->lan_name[0] = '\0';
    bool lan_found = false;
    if (cc_run("nmcli -t -f DEVICE,TYPE,STATE,CONNECTION device 2>/dev/null | "
               "awk -F: '$2==\"ethernet\"{print $3\"|\"$4; exit}'",
               buf, sizeof(buf)) &&
        buf[0]) {
        char *bar = strchr(buf, '|');
        if (bar) {
            *bar = '\0';
            char *conn = bar + 1;
            cc_trim(conn);
            cc->lan_on = strcmp(buf, "connected") == 0;
            lan_found = true;
            if (cc->lan_on && conn[0] && strcmp(conn, "--") != 0)
                snprintf(cc->lan_name, sizeof(cc->lan_name), "%.*s", (int)sizeof(cc->lan_name) - 1, conn);
        }
    }
    if (!lan_found &&
        cc_run("for d in /sys/class/net/*; do n=${d##*/}; [ \"$n\" = lo ] && continue; "
               "[ -d \"$d/wireless\" ] && continue; "
               "read s < \"$d/operstate\" 2>/dev/null || s=unknown; "
               "echo \"$n|$s\"; break; done",
               buf, sizeof(buf)) &&
        buf[0]) {
        char *bar = strchr(buf, '|');
        if (bar) {
            *bar = '\0';
            cc_trim(bar + 1);
            cc->lan_on = strcmp(bar + 1, "up") == 0;
            if (cc->lan_on) snprintf(cc->lan_name, sizeof(cc->lan_name), "%.*s", (int)sizeof(cc->lan_name) - 1, buf);
        }
    }
    if (cc_run("wpctl get-volume @DEFAULT_AUDIO_SINK@ 2>/dev/null", buf, sizeof(buf))) {
        cc->mute = strstr(buf, "MUTED") != NULL;
        double v = 0;
        if (sscanf(buf, "Volume: %lf", &v) == 1) cc->volume = (int)(v * 100 + 0.5);
    }
    if (cc_run("wpctl get-volume @DEFAULT_AUDIO_SOURCE@ 2>/dev/null", buf, sizeof(buf))) {
        cc->mic_mute = strstr(buf, "MUTED") != NULL;
        double v = 0;
        if (sscanf(buf, "Volume: %lf", &v) == 1) cc->mic_volume = (int)(v * 100 + 0.5);
    } else if (cc_run("pactl get-source-volume @DEFAULT_SOURCE@ 2>/dev/null", buf,
                      sizeof(buf))) {
        cc->mic_mute = strstr(buf, "Mute: yes") != NULL;
        const char *pc = strchr(buf, '%');
        if (pc) {
            const char *q = pc;
            while (q > buf && q[-1] >= '0' && q[-1] <= '9') q--;
            if (q < pc) cc->mic_volume = atoi(q);
        }
    }
    if (cc_run("powerprofilesctl get 2>/dev/null", buf, sizeof(buf))) {
        if (strstr(buf, "performance")) cc->power = 1;
        else if (strstr(buf, "power-saver")) cc->power = 2;
        else cc->power = 0;
    }
    char cur[32] = "";
    char maxs[32] = "";
    if (cc_run("brightnessctl -c backlight get 2>/dev/null", cur, sizeof(cur)) &&
        cc_run("brightnessctl -c backlight max 2>/dev/null", maxs, sizeof(maxs))) {
        int c = atoi(cur), m = atoi(maxs);
        if (m > 0) cc->brightness = (int)(100.0 * c / m + 0.5);
    }
}

#define CC_WP_DIRS_MAX 8

static int cc_wallpaper_dirs(char dirs[][512], int max)
{
    const char *home = getenv("HOME");
    if (!home) home = "";
    const char *rel[] = {
        "Pictures/Wallpapers", "Pictures/wallpapers", "Pictures", "Wallpapers",
        ".config/emancipation/wallpapers", ".local/share/wallpapers",
    };
    int n = 0;
    for (size_t i = 0; i < sizeof(rel) / sizeof(rel[0]) && n < max; i++) {
        char p[512];
        snprintf(p, sizeof(p), "%s/%s", home, rel[i]);
        struct stat st;
        if (stat(p, &st) == 0 && S_ISDIR(st.st_mode))
            snprintf(dirs[n++], 512, "%s", p);
    }
    const char *sys[] = { "/usr/share/backgrounds", "/usr/share/wallpapers" };
    for (size_t i = 0; i < sizeof(sys) / sizeof(sys[0]) && n < max; i++) {
        struct stat st;
        if (stat(sys[i], &st) == 0 && S_ISDIR(st.st_mode))
            snprintf(dirs[n++], 512, "%s", sys[i]);
    }
    return n;
}

static const char *cc_dir_label(const struct control_center *cc, char *buf, size_t n)
{
    const char *d = cc->wp_dir;
    struct wallpaper *wp = wallpaper_instance_get();
    if (!d[0] && wp) d = wallpaper_get_dir(wp);
    if (!d[0]) d = "Auto";
    const char *b = strrchr(d, '/');
    if (b && b[1]) d = b + 1;
    size_t len = strlen(d);
    if (len >= n) len = n - 1;
    memcpy(buf, d, len);
    buf[len] = '\0';
    return buf;
}

static void cc_cycle_wallpaper_dir(struct control_center *cc)
{
    char dirs[CC_WP_DIRS_MAX][512];
    int n = cc_wallpaper_dirs(dirs, CC_WP_DIRS_MAX);
    if (n == 0) return;
    struct wallpaper *wp = wallpaper_instance_get();
    const char *cur = wp ? wallpaper_get_dir(wp) : "";
    int idx = -1;
    for (int i = 0; i < n; i++) {
        if (strcmp(dirs[i], cur) == 0) { idx = i; break; }
    }
    int next = (idx + 1) % n;
    snprintf(cc->wp_dir, sizeof(cc->wp_dir), "%.511s", dirs[next]);
    if (wp) {
        wallpaper_set_dir(wp, dirs[next]);
        wallpaper_next(wp);
    }
    config_write_wallpaper_dir(dirs[next]);
}

static void cc_apply_toggle(struct control_center *cc, int idx)
{
    switch (idx) {
        case CC_WIFI:
            cc->wifi = !cc->wifi;
            cc_exec(cc->wifi ? "nmcli radio wifi on" : "nmcli radio wifi off");
            break;
        case CC_BT:
            cc->bt = !cc->bt;
            cc_exec(cc->bt ? "bluetoothctl power on" : "bluetoothctl power off");
            break;
        case CC_DARK:
            cc->dark = !cc->dark;
            config_write_theme_dark(cc->dark);
            break;
        case CC_MUTE:
            cc->mute = !cc->mute;
            cc_exec(cc->mute
                        ? "wpctl set-mute @DEFAULT_AUDIO_SINK@ 1 2>/dev/null || "
                          "pactl set-sink-mute @DEFAULT_SINK@ 1 2>/dev/null || amixer set Master mute"
                        : "wpctl set-mute @DEFAULT_AUDIO_SINK@ 0 2>/dev/null || "
                          "pactl set-sink-mute @DEFAULT_SINK@ 0 2>/dev/null || amixer set Master unmute");
            break;
        case CC_NIGHT:
            cc->night = !cc->night;
            config_write_theme_night(cc->night);
            break;
            case CC_POWER:
            cc->power = (cc->power + 1) % 3;
            cc_exec(cc->power == 1 ? "powerprofilesctl set performance 2>/dev/null"
                    : cc->power == 2 ? "powerprofilesctl set power-saver 2>/dev/null"
                                     : "powerprofilesctl set balanced 2>/dev/null");
            break;
        case CC_BAR_WEA:
            cc->bar_weather = !cc->bar_weather;
            config_write_bar_show_weather(cc->bar_weather);
            break;
        case CC_WP_DIR:
            cc_cycle_wallpaper_dir(cc);
            break;
        case CC_MIC_MUTE:
            cc->mic_mute = !cc->mic_mute;
            cc_exec(cc->mic_mute
                        ? "wpctl set-mute @DEFAULT_AUDIO_SOURCE@ 1 2>/dev/null || "
                          "pactl set-source-mute @DEFAULT_SOURCE@ 1 2>/dev/null || "
                          "amixer set Capture nocap 2>/dev/null || true"
                        : "wpctl set-mute @DEFAULT_AUDIO_SOURCE@ 0 2>/dev/null || "
                          "pactl set-source-mute @DEFAULT_SOURCE@ 0 2>/dev/null || "
                          "amixer set Capture cap 2>/dev/null || true");
            break;
        case CC_KEEP_AWAKE:
            cc->keep_awake = !cc->keep_awake;
            if (cc->idle) idle_manager_set_inhibit(cc->idle, cc->keep_awake);
            break;
        default: break;
    }
}

static void cc_set_mic_volume(struct control_center *cc, int pct)
{
    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;
    cc->mic_volume = pct;
    char cmd[200];
    snprintf(cmd, sizeof(cmd),
             "wpctl set-volume @DEFAULT_AUDIO_SOURCE@ %d%% 2>/dev/null || "
             "pactl set-source-volume @DEFAULT_SOURCE@ %d%% 2>/dev/null || "
             "amixer set Capture %d%% 2>/dev/null || true", pct, pct, pct);
    cc_exec(cmd);
}

static void cc_set_volume(struct control_center *cc, int pct)
{
    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;
    cc->volume = pct;
    char cmd[160];
    snprintf(cmd, sizeof(cmd),
             "wpctl set-volume @DEFAULT_AUDIO_SINK@ %d%% 2>/dev/null || "
             "pactl set-sink-volume @DEFAULT_SINK@ %d%% 2>/dev/null || "
             "amixer set Master %d%%", pct, pct, pct);
    cc_exec(cmd);
}

static void cc_set_brightness(struct control_center *cc, int pct)
{
    if (pct < 1) pct = 1;
    if (pct > 100) pct = 100;
    cc->brightness = pct;
    char cmd[96];
    snprintf(cmd, sizeof(cmd), "brightnessctl -c backlight set %d%% 2>/dev/null", pct);
    cc_exec(cmd);
}

static double cc_content_top(void)
{
    return CC_PAD + CC_TITLE_H + CC_GAP + CC_TAB_H + CC_GAP;
}

/* Panel height can be clamped by the output (small screens). */
static double cc_height(const struct control_center *cc)
{
    return (cc && cc->panel.logical_h > 0) ? cc->panel.logical_h : CC_H;
}

static void cc_tab_geom(int w, double *tx, double *tw)
{
    double avail = w - 2 * CC_PAD - (TAB_MAX - 1) * CC_TAB_GAP;
    *tw = avail / TAB_MAX;
    for (int i = 0; i < TAB_MAX; i++)
        tx[i] = CC_PAD + i * (*tw + CC_TAB_GAP);
}

static void cc_layout(int w, double top, double view_h, struct cc_geom *g)
{
    memset(g, 0, sizeof(*g));
    double y = top;
    double x0 = CC_PAD;
    double grid_w = w - 2 * CC_PAD;

    /* Row 0: dark-mode / keep-awake band */
    g->band_x = x0;
    g->band_y = y;
    g->band_w = grid_w;
    g->band_h = CC_BAND_H;
    g->dark_sw_x = x0 + grid_w / 2.0 - 12.0 - CC_SW_W;
    g->dark_sw_y = y + (CC_BAND_H - CC_SW_H) / 2.0;
    g->dark_sw_w = CC_SW_W;
    g->dark_sw_h = CC_SW_H;
    g->awake_sw_x = x0 + grid_w - 12.0 - CC_SW_W;
    g->awake_sw_y = g->dark_sw_y;
    g->awake_sw_w = CC_SW_W;
    g->awake_sw_h = CC_SW_H;
    y += CC_BAND_H + CC_GAP;

    /* Row 1: sound + microphone cards */
    double half = (grid_w - CC_CARD_GAP) / 2.0;
    g->vol_x = x0;
    g->vol_y = y;
    g->vol_w = half;
    g->vol_h = CC_SOUND_H;
    g->mic_x = x0 + half + CC_CARD_GAP;
    g->mic_y = y;
    g->mic_w = half;
    g->mic_h = CC_SOUND_H;
    g->vol_mute_w = CC_MUTE_B;
    g->vol_mute_h = CC_MUTE_B;
    g->vol_mute_x = g->vol_x + g->vol_w - 12.0 - CC_MUTE_B;
    g->vol_mute_y = y + 9.0;
    g->mic_mute_w = CC_MUTE_B;
    g->mic_mute_h = CC_MUTE_B;
    g->mic_mute_x = g->mic_x + g->mic_w - 12.0 - CC_MUTE_B;
    g->mic_mute_y = y + 9.0;
    g->vol_bar_x = g->vol_x + 12.0;
    g->vol_bar_w = g->vol_w - 24.0;
    g->vol_bar_y = y + 43.0;
    g->vol_bar_h = CC_TRACK_HIT_H;
    g->mic_bar_x = g->mic_x + 12.0;
    g->mic_bar_w = g->mic_w - 24.0;
    g->mic_bar_y = y + 43.0;
    g->mic_bar_h = CC_TRACK_HIT_H;
    y += CC_SOUND_H + CC_GAP;

    /* Row 2: brightness */
    g->bri_x = x0;
    g->bri_y = y;
    g->bri_w = grid_w;
    g->bri_h = CC_BRI_H;
    g->bri_bar_x = x0 + 12.0;
    g->bri_bar_w = grid_w - 24.0;
    g->bri_bar_y = y + 24.0;
    g->bri_bar_h = CC_TRACK_HIT_H;
    y += CC_BRI_H + CC_GAP;

    /* Row 3: connections (LAN | Wi-Fi | Bluetooth) */
    g->conn_x = x0;
    g->conn_y = y;
    g->conn_w = grid_w;
    g->conn_h = CC_CONN_H;
    g->conn_seg_w = grid_w / 3.0;
    for (int i = 0; i < 3; i++) g->conn_seg_x[i] = x0 + i * g->conn_seg_w;
    g->wifi_sw_x = g->conn_seg_x[1] + g->conn_seg_w - 10.0 - CC_SW_W;
    g->wifi_sw_y = y + 13.0;
    g->wifi_sw_w = CC_SW_W;
    g->wifi_sw_h = CC_SW_H;
    g->bt_sw_x = g->conn_seg_x[2] + g->conn_seg_w - 10.0 - CC_SW_W;
    g->bt_sw_y = y + 13.0;
    g->bt_sw_w = CC_SW_W;
    g->bt_sw_h = CC_SW_H;
    y += CC_CONN_H + CC_GAP;

    /* Row 4: resources */
    g->stat_x = x0;
    g->stat_y = y;
    g->stat_w = grid_w;
    g->stat_h = CC_STAT_H;
    y += CC_STAT_H + CC_GAP;

    /* Row 5: config tiles */
    double tw = (grid_w - (CC_TILE_N - 1) * CC_TILE_GAP_X) / CC_TILE_N;
    g->tile_w = tw;
    g->tile_h = CC_TILE_H;
    g->tile_y = y;
    for (int i = 0; i < CC_TILE_N; i++)
        g->tile_x[i] = x0 + i * (tw + CC_TILE_GAP_X);
    y += CC_TILE_H + CC_GAP;

    /* Row 6: session tiles */
    double pw = (grid_w - (CC_PWR_N - 1) * CC_SESSION_GAP) / CC_PWR_N;
    g->pwr_w = pw;
    g->pwr_h = CC_SESSION_H;
    g->pwr_y = y;
    for (int i = 0; i < CC_PWR_N; i++)
        g->pwr_x[i] = x0 + i * (pw + CC_SESSION_GAP);
    y += CC_SESSION_H + CC_GAP;

    /* Row 7: weather card fills the remaining height */
    g->wth_x = x0;
    g->wth_y = y;
    g->wth_w = grid_w;
    g->wth_h = view_h - y - CC_PAD;
    if (g->wth_h < 64) g->wth_h = 64;
}

static void set_layout_font(PangoLayout *l, const char *family, double size, PangoWeight weight)
{
    PangoFontDescription *fd = pango_font_description_new();
    pango_font_description_set_family(fd, family);
    pango_font_description_set_size(fd, (int)(size * PANGO_SCALE));
    pango_font_description_set_weight(fd, weight);
    pango_layout_set_font_description(l, fd);
    pango_font_description_free(fd);
}

static void draw_text(cairo_t *cr, PangoLayout *l, const char *txt, double x, double y)
{
    pango_layout_set_text(l, txt, -1);
    cairo_move_to(cr, x, y);
    pango_cairo_show_layout(cr, l);
}

static double text_w(PangoLayout *l, const char *txt)
{
    int w, h;
    pango_layout_set_text(l, txt, -1);
    pango_layout_get_pixel_size(l, &w, &h);
    return w;
}

static void text_size(PangoLayout *l, const char *txt, double *w, double *h)
{
    int iw, ih;
    pango_layout_set_text(l, txt, -1);
    pango_layout_get_pixel_size(l, &iw, &ih);
    if (w) *w = iw;
    if (h) *h = ih;
}

static void draw_text_elide(cairo_t *cr, PangoLayout *l, const char *txt, double x, double y,
                            double maxw)
{
    if (maxw < 4) maxw = 4;
    pango_layout_set_width(l, (int)(maxw * PANGO_SCALE));
    pango_layout_set_ellipsize(l, PANGO_ELLIPSIZE_END);
    pango_layout_set_text(l, txt, -1);
    cairo_move_to(cr, x, y);
    pango_cairo_show_layout(cr, l);
    pango_layout_set_width(l, -1);
    pango_layout_set_ellipsize(l, PANGO_ELLIPSIZE_NONE);
}

static const char *cc_power_mode_name(const struct control_center *cc)
{
    switch (cc->power) {
        case 1: return "Rendimiento";
        case 2: return "Ahorro";
        default: return "Balanceado";
    }
}

static const char *cc_power_label(int idx)
{
    switch (idx) {
        case PWR_LOCK: return "Bloquear";
        case PWR_SUSPEND: return "Suspender";
        case PWR_LOGOUT: return "Salir";
        case PWR_REBOOT: return "Reiniciar";
        case PWR_OFF: return "Apagar";
        default: return "";
    }
}

/* Small vector icons so the panel does not depend on a Nerd Font. */
static void cc_icon(cairo_t *cr, enum cc_icon kind, double cx, double cy, double s,
                    const struct color_rgba *col)
{
    double h = s * 0.5;
    cairo_save(cr);
    cairo_set_source_rgba(cr, col->r, col->g, col->b, 1.0);
    cairo_set_line_width(cr, s * 0.12 > 1.2 ? s * 0.12 : 1.2);
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);

    switch (kind) {
    case CI_SPEAKER:
    case CI_SPEAKER_MUTE: {
        cairo_move_to(cr, cx - h * 0.72, cy - h * 0.28);
        cairo_line_to(cr, cx - h * 0.30, cy - h * 0.28);
        cairo_line_to(cr, cx + h * 0.10, cy - h * 0.68);
        cairo_line_to(cr, cx + h * 0.10, cy + h * 0.68);
        cairo_line_to(cr, cx - h * 0.30, cy + h * 0.28);
        cairo_line_to(cr, cx - h * 0.72, cy + h * 0.28);
        cairo_close_path(cr);
        cairo_fill(cr);
        if (kind == CI_SPEAKER_MUTE) {
            cairo_move_to(cr, cx + h * 0.35, cy - h * 0.30);
            cairo_line_to(cr, cx + h * 0.95, cy + h * 0.30);
            cairo_move_to(cr, cx + h * 0.95, cy - h * 0.30);
            cairo_line_to(cr, cx + h * 0.35, cy + h * 0.30);
            cairo_stroke(cr);
        } else {
            cairo_arc(cr, cx + h * 0.12, cy, h * 0.42, -0.85, 0.85);
            cairo_stroke(cr);
            cairo_arc(cr, cx + h * 0.12, cy, h * 0.82, -0.85, 0.85);
            cairo_stroke(cr);
        }
        break;
    }
    case CI_MIC:
    case CI_MIC_MUTE: {
        rounded_rect(cr, cx - h * 0.30, cy - h * 0.95, h * 0.60, h * 1.05, h * 0.30);
        cairo_fill(cr);
        cairo_arc(cr, cx, cy - h * 0.25, h * 0.62, 0.12 * G_PI, 0.88 * G_PI);
        cairo_stroke(cr);
        cairo_move_to(cr, cx, cy + h * 0.32);
        cairo_line_to(cr, cx, cy + h * 0.72);
        cairo_move_to(cr, cx - h * 0.38, cy + h * 0.74);
        cairo_line_to(cr, cx + h * 0.38, cy + h * 0.74);
        cairo_stroke(cr);
        if (kind == CI_MIC_MUTE) {
            cairo_set_line_width(cr, s * 0.14 > 1.5 ? s * 0.14 : 1.5);
            cairo_move_to(cr, cx - h * 0.85, cy - h * 0.85);
            cairo_line_to(cr, cx + h * 0.85, cy + h * 0.85);
            cairo_stroke(cr);
        }
        break;
    }
    case CI_WIFI: {
        double by = cy + h * 0.62;
        cairo_arc(cr, cx, by, h * 0.16, 0, 2 * G_PI);
        cairo_fill(cr);
        double rr[3] = { h * 0.55, h * 0.95, h * 1.35 };
        for (int i = 0; i < 3; i++) {
            cairo_arc(cr, cx, by, rr[i], 1.25 * G_PI, 1.75 * G_PI);
            cairo_stroke(cr);
        }
        break;
    }
    case CI_BT: {
        double u = h * 0.95;
        cairo_move_to(cr, cx, cy - u);
        cairo_line_to(cr, cx + u * 0.55, cy - u * 0.48);
        cairo_line_to(cr, cx - u * 0.55, cy + u * 0.48);
        cairo_move_to(cr, cx - u * 0.55, cy - u * 0.48);
        cairo_line_to(cr, cx + u * 0.55, cy + u * 0.48);
        cairo_line_to(cr, cx, cy + u);
        cairo_line_to(cr, cx, cy - u);
        cairo_stroke(cr);
        break;
    }
    case CI_LAN: {
        rounded_rect(cr, cx - h * 0.85, cy - h * 0.70, h * 1.70, h * 1.10, h * 0.18);
        cairo_stroke(cr);
        cairo_move_to(cr, cx, cy + h * 0.40);
        cairo_line_to(cr, cx, cy + h * 0.72);
        cairo_move_to(cr, cx - h * 0.48, cy + h * 0.76);
        cairo_line_to(cr, cx + h * 0.48, cy + h * 0.76);
        cairo_stroke(cr);
        break;
    }
    case CI_IMAGE: {
        rounded_rect(cr, cx - h * 0.85, cy - h * 0.68, h * 1.70, h * 1.36, h * 0.20);
        cairo_stroke(cr);
        cairo_arc(cr, cx + h * 0.38, cy - h * 0.28, h * 0.16, 0, 2 * G_PI);
        cairo_fill(cr);
        cairo_move_to(cr, cx - h * 0.65, cy + h * 0.52);
        cairo_line_to(cr, cx - h * 0.12, cy - h * 0.02);
        cairo_line_to(cr, cx + h * 0.18, cy + h * 0.24);
        cairo_line_to(cr, cx + h * 0.36, cy + h * 0.08);
        cairo_line_to(cr, cx + h * 0.68, cy + h * 0.52);
        cairo_stroke(cr);
        break;
    }
    case CI_FOLDER: {
        cairo_move_to(cr, cx - h * 0.90, cy + h * 0.62);
        cairo_line_to(cr, cx - h * 0.90, cy - h * 0.55);
        cairo_line_to(cr, cx - h * 0.32, cy - h * 0.55);
        cairo_line_to(cr, cx - h * 0.14, cy - h * 0.30);
        cairo_line_to(cr, cx + h * 0.90, cy - h * 0.30);
        cairo_line_to(cr, cx + h * 0.90, cy + h * 0.62);
        cairo_close_path(cr);
        cairo_stroke(cr);
        break;
    }
    case CI_WEATHER: {
        cairo_arc(cr, cx, cy, h * 0.38, 0, 2 * G_PI);
        cairo_stroke(cr);
        for (int i = 0; i < 8; i++) {
            double a = i * G_PI / 4.0;
            cairo_move_to(cr, cx + cos(a) * h * 0.62, cy + sin(a) * h * 0.62);
            cairo_line_to(cr, cx + cos(a) * h * 0.90, cy + sin(a) * h * 0.90);
        }
        cairo_stroke(cr);
        break;
    }
    case CI_BOLT: {
        cairo_move_to(cr, cx + h * 0.20, cy - h * 0.95);
        cairo_line_to(cr, cx - h * 0.55, cy + h * 0.08);
        cairo_line_to(cr, cx - h * 0.08, cy + h * 0.08);
        cairo_line_to(cr, cx - h * 0.22, cy + h * 0.95);
        cairo_line_to(cr, cx + h * 0.55, cy - h * 0.12);
        cairo_line_to(cr, cx + h * 0.08, cy - h * 0.12);
        cairo_close_path(cr);
        cairo_fill(cr);
        break;
    }
    case CI_LOCK: {
        rounded_rect(cr, cx - h * 0.62, cy - h * 0.05, h * 1.24, h * 1.00, h * 0.20);
        cairo_fill(cr);
        cairo_arc(cr, cx, cy - h * 0.08, h * 0.38, G_PI, 2 * G_PI);
        cairo_stroke(cr);
        break;
    }
    case CI_MOON: {
        cairo_arc(cr, cx, cy, h * 0.82, 0.30 * G_PI, 1.70 * G_PI);
        cairo_arc_negative(cr, cx + h * 0.40, cy, h * 0.68, 1.70 * G_PI, 0.30 * G_PI);
        cairo_close_path(cr);
        cairo_fill(cr);
        break;
    }
    case CI_SUN: {
        cairo_arc(cr, cx, cy, h * 0.36, 0, 2 * G_PI);
        cairo_stroke(cr);
        for (int i = 0; i < 8; i++) {
            double a = i * G_PI / 4.0;
            cairo_move_to(cr, cx + cos(a) * h * 0.58, cy + sin(a) * h * 0.58);
            cairo_line_to(cr, cx + cos(a) * h * 0.90, cy + sin(a) * h * 0.90);
        }
        cairo_stroke(cr);
        break;
    }
    case CI_EYE: {
        cairo_move_to(cr, cx - h * 0.90, cy);
        cairo_curve_to(cr, cx - h * 0.45, cy - h * 0.68, cx + h * 0.45, cy - h * 0.68,
                       cx + h * 0.90, cy);
        cairo_curve_to(cr, cx + h * 0.45, cy + h * 0.68, cx - h * 0.45, cy + h * 0.68,
                       cx - h * 0.90, cy);
        cairo_stroke(cr);
        cairo_arc(cr, cx, cy, h * 0.28, 0, 2 * G_PI);
        cairo_fill(cr);
        break;
    }
    case CI_LOGOUT: {
        cairo_move_to(cr, cx - h * 0.05, cy - h * 0.80);
        cairo_line_to(cr, cx - h * 0.72, cy - h * 0.80);
        cairo_line_to(cr, cx - h * 0.72, cy + h * 0.80);
        cairo_line_to(cr, cx - h * 0.05, cy + h * 0.80);
        cairo_stroke(cr);
        cairo_move_to(cr, cx - h * 0.15, cy);
        cairo_line_to(cr, cx + h * 0.80, cy);
        cairo_move_to(cr, cx + h * 0.40, cy - h * 0.36);
        cairo_line_to(cr, cx + h * 0.80, cy);
        cairo_line_to(cr, cx + h * 0.40, cy + h * 0.36);
        cairo_stroke(cr);
        break;
    }
    case CI_REBOOT: {
        double r = h * 0.70;
        cairo_arc(cr, cx, cy, r, 0.72 * G_PI, 1.78 * G_PI);
        cairo_stroke(cr);
        double ax = cx + r * cos(1.78 * G_PI), ay = cy + r * sin(1.78 * G_PI);
        cairo_move_to(cr, ax - h * 0.10, ay - h * 0.40);
        cairo_line_to(cr, ax + h * 0.20, ay + h * 0.16);
        cairo_line_to(cr, ax - h * 0.36, ay + h * 0.04);
        cairo_close_path(cr);
        cairo_fill(cr);
        break;
    }
    case CI_POWER: {
        double r = h * 0.68;
        cairo_arc(cr, cx, cy, r, -0.30 * G_PI, 1.30 * G_PI);
        cairo_stroke(cr);
        cairo_move_to(cr, cx, cy - h * 0.95);
        cairo_line_to(cr, cx, cy - h * 0.12);
        cairo_stroke(cr);
        break;
    }
    default: break;
    }
    cairo_restore(cr);
}

static void cc_card(cairo_t *cr, const struct theme_config *th, double x, double y, double w,
                    double h, double r, bool hov)
{
    rounded_rect(cr, x, y, w, h, r);
    cairo_set_source_rgba(cr, th->surface_variant.r, th->surface_variant.g,
                          th->surface_variant.b, hov ? 1.0 : 0.90);
    cairo_fill_preserve(cr);
    cairo_set_source_rgba(cr, th->foreground.r, th->foreground.g, th->foreground.b,
                          hov ? 0.16 : 0.08);
    cairo_set_line_width(cr, 1.0);
    cairo_stroke(cr);
}

static void cc_draw_sw(cairo_t *cr, const struct theme_config *th, double x, double y,
                       double w, double h, bool on)
{
    rounded_rect(cr, x, y, w, h, h / 2.0);
    if (on)
        cairo_set_source_rgba(cr, th->primary.r, th->primary.g, th->primary.b, 0.95);
    else
        cairo_set_source_rgba(cr, th->foreground.r, th->foreground.g, th->foreground.b, 0.20);
    cairo_fill(cr);
    double kr = h / 2.0 - 2.0;
    double kx = on ? x + w - h / 2.0 : x + h / 2.0;
    cairo_arc(cr, kx, y + h / 2.0, kr, 0, 2 * G_PI);
    if (on)
        cairo_set_source_rgba(cr, th->on_primary.r, th->on_primary.g, th->on_primary.b, 1.0);
    else
        cairo_set_source_rgba(cr, th->foreground.r, th->foreground.g, th->foreground.b, 0.90);
    cairo_fill(cr);
}

static void cc_draw_track(cairo_t *cr, const struct theme_config *th, double x, double cy,
                          double w, double frac, bool hov, bool dim)
{
    if (frac < 0) frac = 0;
    if (frac > 1) frac = 1;
    double thpx = 8.0;
    double ty = cy - thpx / 2.0;
    rounded_rect(cr, x, ty, w, thpx, thpx / 2.0);
    cairo_set_source_rgba(cr, th->foreground.r, th->foreground.g, th->foreground.b, 0.14);
    cairo_fill(cr);
    if (frac > 0) {
        rounded_rect(cr, x, ty, w * frac, thpx, thpx / 2.0);
        cairo_set_source_rgba(cr, th->primary.r, th->primary.g, th->primary.b, dim ? 0.45 : 1.0);
        cairo_fill(cr);
    }
    double kx = x + w * frac;
    double kr = hov ? 8.5 : 7.0;
    cairo_arc(cr, kx, cy, kr, 0, 2 * G_PI);
    cairo_set_source_rgba(cr, th->foreground.r, th->foreground.g, th->foreground.b,
                          hov ? 1.0 : 0.95);
    cairo_fill(cr);
    cairo_arc(cr, kx, cy, kr - 2.2, 0, 2 * G_PI);
    cairo_set_source_rgba(cr, th->primary.r, th->primary.g, th->primary.b, dim ? 0.55 : 1.0);
    cairo_fill(cr);
}

/* ---- tab bar ------------------------------------------------------------ */

static void cc_draw_tabbar(cairo_t *cr, struct control_center *cc, const struct theme_config *th,
                           int w)
{
    double tx[TAB_MAX], tw;
    cc_tab_geom(w, tx, &tw);
    double ty = CC_PAD + CC_TITLE_H + CC_GAP;
    for (int i = 0; i < TAB_MAX; i++) {
        bool active = (cc->tab == i);
        bool hov = (cc->hover == CC_HOVER_TAB_BASE + i);
        rounded_rect(cr, tx[i], ty, tw, CC_TAB_H, 9);
        if (active)
            cairo_set_source_rgba(cr, th->primary.r, th->primary.g, th->primary.b, 1.0);
        else
            cairo_set_source_rgba(cr, th->surface_variant.r, th->surface_variant.g,
                                  th->surface_variant.b, hov ? 1.0 : 0.85);
        cairo_fill(cr);
        struct color_rgba ink = active ? th->on_primary : th->on_surface_variant;
        cairo_set_source_rgba(cr, ink.r, ink.g, ink.b, 0.95);
        const char *name = cc_tab_name(i);
        double nw = text_w(cc->l_small, name);
        draw_text(cr, cc->l_small, name, tx[i] + (tw - nw) / 2, ty + 8);
    }
}

/* ---- home tab ----------------------------------------------------------- */

static void cc_draw_stats(cairo_t *cr, struct control_center *cc,
                          const struct theme_config *th, double x, double y,
                          double w, double h)
{
    cc_card(cr, th, x, y, w, h, 12, false);
    const char *labels[3] = { "CPU", "RAM", "TEMP" };
    char vals[3][24];
    double frac[3] = { 0.0, 0.0, 0.0 };
    bool hot[3] = { false, false, false };

    if (cc->sys.cpu_pct >= 0) {
        snprintf(vals[0], sizeof(vals[0]), "%d%%", cc->sys.cpu_pct);
        frac[0] = cc->sys.cpu_pct / 100.0;
    } else {
        snprintf(vals[0], sizeof(vals[0]), "--");
    }
    if (cc->sys.ram_pct >= 0) {
        snprintf(vals[1], sizeof(vals[1]), "%d%%", cc->sys.ram_pct);
        frac[1] = cc->sys.ram_pct / 100.0;
    } else {
        snprintf(vals[1], sizeof(vals[1]), "--");
    }
    if (cc->sys.temp_c >= 0) {
        snprintf(vals[2], sizeof(vals[2]), "%d\xC2\xB0""C", cc->sys.temp_c);
        frac[2] = (cc->sys.temp_c - 20) / 80.0;
        hot[2] = cc->sys.temp_c >= 80;
    } else {
        snprintf(vals[2], sizeof(vals[2]), "--");
    }

    double padx = 14.0, row_h = 24.0;
    double sy = y + (h - 3.0 * row_h) / 2.0;
    double label_w = 40.0, val_w = 48.0;
    double bx = x + padx + label_w;
    double bw = w - 2.0 * padx - label_w - val_w - 8.0;
    for (int i = 0; i < 3; i++) {
        if (frac[i] < 0) frac[i] = 0;
        if (frac[i] > 1) frac[i] = 1;
        double ry = sy + i * row_h;
        cairo_set_source_rgba(cr, th->on_surface_variant.r, th->on_surface_variant.g,
                              th->on_surface_variant.b, 0.85);
        draw_text(cr, cc->l_bold, labels[i], x + padx, ry + 4);

        double cy = ry + row_h / 2.0;
        double thpx = 6.0;
        rounded_rect(cr, bx, cy - thpx / 2.0, bw, thpx, thpx / 2.0);
        cairo_set_source_rgba(cr, th->foreground.r, th->foreground.g, th->foreground.b, 0.14);
        cairo_fill(cr);
        if (frac[i] > 0) {
            rounded_rect(cr, bx, cy - thpx / 2.0, bw * frac[i], thpx, thpx / 2.0);
            if (hot[i])
                cairo_set_source_rgba(cr, th->error.r, th->error.g, th->error.b, 1.0);
            else
                cairo_set_source_rgba(cr, th->primary.r, th->primary.g, th->primary.b, 1.0);
            cairo_fill(cr);
        }

        cairo_set_source_rgba(cr, th->foreground.r, th->foreground.g, th->foreground.b, 0.95);
        double vw = text_w(cc->l_body, vals[i]);
        draw_text(cr, cc->l_body, vals[i], x + w - padx - vw, ry + 4);
    }
}

static void cc_draw_sound_card(cairo_t *cr, struct control_center *cc,
                               const struct theme_config *th, double x, double y,
                               double w, double h, bool mic)
{
    bool muted = mic ? cc->mic_mute : cc->mute;
    int pct = mic ? cc->mic_volume : cc->volume;
    int hv = mic ? CC_HOVER_MIC : CC_HOVER_VOLUME;
    int hm = mic ? CC_HOVER_MIC_MUTE : CC_HOVER_VOL_MUTE;
    bool hov = (cc->hover == hv || cc->hover == hm);
    cc_card(cr, th, x, y, w, h, 12, hov);

    char title[48];
    snprintf(title, sizeof(title), "%s%s", mic ? "Micrófono" : "Sonido",
             muted ? " (sil.)" : "");
    cairo_set_source_rgba(cr, th->foreground.r, th->foreground.g, th->foreground.b, 0.95);
    draw_text(cr, cc->l_bold, title, x + 12, y + 9);

    double mx = x + w - 12.0 - CC_MUTE_B;
    char pb[16];
    snprintf(pb, sizeof(pb), "%d%%", pct);
    double pw = text_w(cc->l_small, pb);
    cairo_set_source_rgba(cr, th->on_surface_variant.r, th->on_surface_variant.g,
                          th->on_surface_variant.b, 0.85);
    draw_text(cr, cc->l_small, pb, mx - 6.0 - pw, y + 12);

    if (cc->hover == hm) {
        rounded_rect(cr, mx, y + 8.0, CC_MUTE_B, CC_MUTE_B, 7);
        cairo_set_source_rgba(cr, th->foreground.r, th->foreground.g, th->foreground.b, 0.12);
        cairo_fill(cr);
    }
    struct color_rgba ic = muted ? th->error : th->foreground;
    enum cc_icon ik = mic ? (muted ? CI_MIC_MUTE : CI_MIC)
                          : (muted ? CI_SPEAKER_MUTE : CI_SPEAKER);
    cc_icon(cr, ik, mx + CC_MUTE_B / 2.0, y + 8.0 + CC_MUTE_B / 2.0, 15.0, &ic);

    cc_draw_track(cr, th, x + 12.0, y + 55.0, w - 24.0, pct / 100.0,
                  cc->hover == hv, muted);
}

static void cc_draw_band(cairo_t *cr, struct control_center *cc,
                         const struct theme_config *th, const struct cc_geom *g)
{
    cc_card(cr, th, g->band_x, g->band_y, g->band_w, g->band_h, 12, false);
    if (cc->hover == CC_HOVER_BAND_DARK || cc->hover == CC_HOVER_BAND_AWAKE) {
        double hx = (cc->hover == CC_HOVER_BAND_DARK)
                        ? g->band_x + 2.0
                        : g->band_x + g->band_w / 2.0 + 2.0;
        rounded_rect(cr, hx, g->band_y + 2.0, g->band_w / 2.0 - 4.0,
                     g->band_h - 4.0, 9);
        cairo_set_source_rgba(cr, th->foreground.r, th->foreground.g, th->foreground.b, 0.06);
        cairo_fill(cr);
    }
    cairo_rectangle(cr, g->band_x + g->band_w / 2.0 - 0.5, g->band_y + 10.0,
                    1.0, g->band_h - 20.0);
    cairo_set_source_rgba(cr, th->foreground.r, th->foreground.g, th->foreground.b, 0.10);
    cairo_fill(cr);

    double cy = g->band_y + g->band_h / 2.0;
    struct color_rgba ic = cc->dark ? th->primary : th->on_surface_variant;
    cc_icon(cr, cc->dark ? CI_MOON : CI_SUN, g->band_x + 21.0, cy, 15.0, &ic);
    cairo_set_source_rgba(cr, th->foreground.r, th->foreground.g, th->foreground.b, 0.95);
    draw_text(cr, cc->l_bold, "Modo oscuro", g->band_x + 34.0, g->band_y + 14.0);
    cc_draw_sw(cr, th, g->dark_sw_x, g->dark_sw_y, CC_SW_W, CC_SW_H, cc->dark);

    double rx = g->band_x + g->band_w / 2.0;
    ic = cc->keep_awake ? th->primary : th->on_surface_variant;
    cc_icon(cr, CI_EYE, rx + 21.0, cy, 15.0, &ic);
    cairo_set_source_rgba(cr, th->foreground.r, th->foreground.g, th->foreground.b, 0.95);
    draw_text(cr, cc->l_bold, "Mantener activo", rx + 34.0, g->band_y + 14.0);
    cc_draw_sw(cr, th, g->awake_sw_x, g->awake_sw_y, CC_SW_W, CC_SW_H, cc->keep_awake);
}

static void cc_draw_connections(cairo_t *cr, struct control_center *cc,
                                const struct theme_config *th, const struct cc_geom *g)
{
    cc_card(cr, th, g->conn_x, g->conn_y, g->conn_w, g->conn_h, 12, false);
    for (int s = 1; s < 3; s++) {
        cairo_rectangle(cr, g->conn_seg_x[s] - 0.5, g->conn_y + 14.0,
                        1.0, g->conn_h - 28.0);
        cairo_set_source_rgba(cr, th->foreground.r, th->foreground.g, th->foreground.b, 0.09);
        cairo_fill(cr);
    }
    const char *titles[3] = { "LAN", "Wi-Fi", "Bluetooth" };
    const enum cc_icon kinds[3] = { CI_LAN, CI_WIFI, CI_BT };
    bool on[3] = { cc->lan_on, cc->wifi, cc->bt };

    for (int i = 0; i < 3; i++) {
        double sx = g->conn_seg_x[i];
        bool seg_h = (cc->hover == CC_HOVER_CONN_BASE + i);
        if (seg_h && i > 0) {
            rounded_rect(cr, sx + 4.0, g->conn_y + 4.0, g->conn_seg_w - 8.0,
                         g->conn_h - 8.0, 9);
            cairo_set_source_rgba(cr, th->foreground.r, th->foreground.g, th->foreground.b, 0.06);
            cairo_fill(cr);
        }
        struct color_rgba ic = on[i] ? th->primary : th->on_surface_variant;
        cc_icon(cr, kinds[i], sx + 18.0, g->conn_y + 21.0, 15.0, &ic);

        if (i == 0) {
            cairo_arc(cr, sx + g->conn_seg_w - 15.0, g->conn_y + 21.0, 4.0, 0, 2 * G_PI);
            if (cc->lan_on)
                cairo_set_source_rgba(cr, th->primary.r, th->primary.g, th->primary.b, 0.95);
            else
                cairo_set_source_rgba(cr, th->foreground.r, th->foreground.g,
                                      th->foreground.b, 0.22);
            cairo_fill(cr);
        } else {
            double swx = (i == 1) ? g->wifi_sw_x : g->bt_sw_x;
            double swy = (i == 1) ? g->wifi_sw_y : g->bt_sw_y;
            cc_draw_sw(cr, th, swx, swy, CC_SW_W, CC_SW_H, on[i]);
        }

        cairo_set_source_rgba(cr, th->foreground.r, th->foreground.g, th->foreground.b, 0.95);
        draw_text(cr, cc->l_bold, titles[i], sx + 10.0, g->conn_y + 34.0);

        char sub[64];
        if (i == 0)
            snprintf(sub, sizeof(sub), "%s",
                     cc->lan_on ? (cc->lan_name[0] ? cc->lan_name : "Conectado") : "Sin cable");
        else if (i == 1)
            snprintf(sub, sizeof(sub), "%s",
                     cc->wifi ? (cc->wifi_ssid[0] ? cc->wifi_ssid : "Sin red") : "Apagado");
        else
            snprintf(sub, sizeof(sub), "%s",
                     cc->bt ? (cc->bt_name[0] ? cc->bt_name : "Activado") : "Desactivado");
        cairo_set_source_rgba(cr, th->on_surface_variant.r, th->on_surface_variant.g,
                              th->on_surface_variant.b, 0.82);
        draw_text_elide(cr, cc->l_small, sub, sx + 10.0, g->conn_y + 52.0,
                        g->conn_seg_w - 20.0);
    }
}

static void cc_draw_tiles(cairo_t *cr, struct control_center *cc,
                          const struct theme_config *th, const struct cc_geom *g)
{
    static const char *titles[4] = { "Fondo", "Carpeta", "Clima", "Energía" };
    static const enum cc_icon kinds[4] = { CI_IMAGE, CI_FOLDER, CI_WEATHER, CI_BOLT };
    char dirt[64];
    cc_dir_label(cc, dirt, sizeof(dirt));
    const char *subs[4] = { "Cambiar", dirt,
                            cc->bar_weather ? "En barra" : "Oculto",
                            cc_power_mode_name(cc) };
    for (int i = 0; i < CC_TILE_N; i++) {
        double x = g->tile_x[i], y = g->tile_y, w = g->tile_w, h = g->tile_h;
        bool hov = (cc->hover == CC_HOVER_TILE_BASE + i);
        cc_card(cr, th, x, y, w, h, 12, hov);
        struct color_rgba ic = th->primary;
        cc_icon(cr, kinds[i], x + 19.0, y + 18.0, 15.0, &ic);
        cairo_set_source_rgba(cr, th->foreground.r, th->foreground.g, th->foreground.b, 0.95);
        draw_text(cr, cc->l_bold, titles[i], x + 31.0, y + 9.0);
        cairo_set_source_rgba(cr, th->on_surface_variant.r, th->on_surface_variant.g,
                              th->on_surface_variant.b, 0.82);
        draw_text_elide(cr, cc->l_small, subs[i], x + 12.0, y + 33.0, w - 24.0);
    }
}

static void cc_draw_sessions(cairo_t *cr, struct control_center *cc,
                             const struct theme_config *th, const struct cc_geom *g)
{
    static const enum cc_icon kinds[CC_PWR_N] = {
        CI_LOCK, CI_MOON, CI_LOGOUT, CI_REBOOT, CI_POWER
    };
    for (int i = 0; i < CC_PWR_N; i++) {
        double x = g->pwr_x[i], y = g->pwr_y, w = g->pwr_w, h = g->pwr_h;
        bool hov = (cc->hover == CC_HOVER_POWER_BASE + i);
        bool danger = (i == PWR_OFF);
        cc_card(cr, th, x, y, w, h, 12, hov);
        if (hov) {
            rounded_rect(cr, x + 2.0, y + 2.0, w - 4.0, h - 4.0, 10);
            if (danger)
                cairo_set_source_rgba(cr, th->error.r, th->error.g, th->error.b, 0.18);
            else
                cairo_set_source_rgba(cr, th->primary.r, th->primary.g, th->primary.b, 0.12);
            cairo_fill(cr);
        }
        struct color_rgba ic = danger ? th->error : th->primary;
        cc_icon(cr, kinds[i], x + w / 2.0, y + 25.0, 18.0, &ic);
        const char *lab = cc_power_label(i);
        double lw = text_w(cc->l_small, lab);
        cairo_set_source_rgba(cr, th->foreground.r, th->foreground.g, th->foreground.b, 0.92);
        draw_text(cr, cc->l_small, lab, x + (w - lw) / 2.0, y + 44.0);
    }
}

static void cc_draw_home(cairo_t *cr, struct control_center *cc, const struct theme_config *th,
                         const char *family, double fsize, int w)
{
    struct cc_geom g;
    cc_layout(w, cc_content_top(), cc_height(cc), &g);

    cc_draw_band(cr, cc, th, &g);
    cc_draw_sound_card(cr, cc, th, g.vol_x, g.vol_y, g.vol_w, g.vol_h, false);
    cc_draw_sound_card(cr, cc, th, g.mic_x, g.mic_y, g.mic_w, g.mic_h, true);

    /* Brightness card */
    bool bh = (cc->hover == CC_HOVER_BRIGHTNESS);
    cc_card(cr, th, g.bri_x, g.bri_y, g.bri_w, g.bri_h, 12, bh);
    cairo_set_source_rgba(cr, th->foreground.r, th->foreground.g, th->foreground.b, 0.95);
    draw_text(cr, cc->l_bold, "Brillo", g.bri_x + 12.0, g.bri_y + 8.0);
    char bpb[16];
    snprintf(bpb, sizeof(bpb), "%d%%", cc->brightness);
    double bpw = text_w(cc->l_body, bpb);
    cairo_set_source_rgba(cr, th->on_surface_variant.r, th->on_surface_variant.g,
                          th->on_surface_variant.b, 0.85);
    draw_text(cr, cc->l_body, bpb, g.bri_x + g.bri_w - 12.0 - bpw, g.bri_y + 7.0);
    cc_draw_track(cr, th, g.bri_bar_x, g.bri_bar_y + g.bri_bar_h / 2.0, g.bri_bar_w,
                  cc->brightness / 100.0, bh, false);

    cc_draw_connections(cr, cc, th, &g);
    cc_draw_stats(cr, cc, th, g.stat_x, g.stat_y, g.stat_w, g.stat_h);
    cc_draw_tiles(cr, cc, th, &g);
    cc_draw_sessions(cr, cc, th, &g);

    if (cc->w_ok) {
        double wx = g.wth_x, wy = g.wth_y, ww = g.wth_w, wh = g.wth_h;
        double pad = 12.0;
        double right = wx + ww - pad;
        double bottom = wy + wh - pad;

        rounded_rect(cr, wx, wy, ww, wh, 14);
        cairo_set_source_rgba(cr, th->primary.r, th->primary.g, th->primary.b, 0.14);
        cairo_fill(cr);

        double d = wh - 2 * pad;
        if (d > 54) d = 54;
        if (d < 32) d = 32;
        double cx = wx + pad + d / 2, cy = wy + wh / 2;
        cairo_arc(cr, cx, cy, d / 2, 0, 2 * G_PI);
        cairo_set_source_rgba(cr, th->primary.r, th->primary.g, th->primary.b, 0.22);
        cairo_fill(cr);
        set_layout_font(cc->l_title, family, d * 0.46, PANGO_WEIGHT_NORMAL);
        cairo_set_source_rgba(cr, th->foreground.r, th->foreground.g, th->foreground.b, 1.0);
        double iw = 0, ih = 0;
        text_size(cc->l_title, cc->w_icon, &iw, &ih);
        draw_text(cr, cc->l_title, cc->w_icon, cx - iw / 2, cy - ih / 2);

        double tx = wx + pad + d + 14;
        double tw2 = 0, thh = 0, ch = 0, mh = 0, lw2 = 0, lh = 0, ew = 0, eh = 0;
        char moonline[64] = {0};

        set_layout_font(cc->l_title, family, fsize + 9, PANGO_WEIGHT_SEMIBOLD);
        text_size(cc->l_title, cc->w_temp, &tw2, &thh);
        set_layout_font(cc->l_small, family, fsize, PANGO_WEIGHT_NORMAL);
        text_size(cc->l_small, cc->w_cond, NULL, &ch);
        set_layout_font(cc->l_body, family, fsize, PANGO_WEIGHT_MEDIUM);
        lw2 = text_w(cc->l_body, cc->w_loc);
        text_size(cc->l_body, cc->w_loc, NULL, &lh);
        if (cc->w_moon[0]) {
            snprintf(moonline, sizeof(moonline), "%s %s", cc_moon_icon(cc->w_moon_phase),
                     cc->w_moon);
            set_layout_font(cc->l_small, family, fsize - 1, PANGO_WEIGHT_NORMAL);
            text_size(cc->l_small, moonline, NULL, &mh);
        }
        if (cc->w_extra[0]) {
            set_layout_font(cc->l_small, family, fsize - 1, PANGO_WEIGHT_NORMAL);
            ew = text_w(cc->l_small, cc->w_extra);
            text_size(cc->l_small, cc->w_extra, NULL, &eh);
        }

        /* Row 1: temp (left) + location (right, only if it fits). */
        double y1 = wy + pad - 2;
        set_layout_font(cc->l_title, family, fsize + 9, PANGO_WEIGHT_SEMIBOLD);
        cairo_set_source_rgba(cr, th->foreground.r, th->foreground.g, th->foreground.b, 1.0);
        draw_text(cr, cc->l_title, cc->w_temp, tx, y1);
        bool loc_fits = (tx + tw2 + 10 + lw2) <= right;
        if (loc_fits) {
            set_layout_font(cc->l_body, family, fsize, PANGO_WEIGHT_MEDIUM);
            cairo_set_source_rgba(cr, th->foreground.r, th->foreground.g, th->foreground.b, 0.9);
            draw_text(cr, cc->l_body, cc->w_loc, right - lw2, y1 + (thh - lh) / 2);
        }

        /* Row 2: condition (left) + extra (right, only if it fits). */
        double y2 = y1 + thh + 2;
        set_layout_font(cc->l_small, family, fsize, PANGO_WEIGHT_NORMAL);
        cairo_set_source_rgba(cr, th->on_surface_variant.r, th->on_surface_variant.g,
                              th->on_surface_variant.b, 0.85);
        draw_text(cr, cc->l_small, cc->w_cond, tx, y2);
        bool extra_fits = (tx + text_w(cc->l_small, cc->w_cond) + 10 + ew) <= right;
        if (cc->w_extra[0] && extra_fits && (y2 + eh) <= bottom) {
            set_layout_font(cc->l_small, family, fsize - 1, PANGO_WEIGHT_NORMAL);
            cairo_set_source_rgba(cr, th->on_surface_variant.r, th->on_surface_variant.g,
                                  th->on_surface_variant.b, 0.75);
            draw_text(cr, cc->l_small, cc->w_extra, right - ew, y2 + (ch - eh) / 2);
        }

        /* Row 3: moon line (bottom-left), only if it clears row 2. */
        if (cc->w_moon[0] && (y2 + ch + 4 + mh) <= bottom) {
            set_layout_font(cc->l_small, family, fsize - 1, PANGO_WEIGHT_NORMAL);
            cairo_set_source_rgba(cr, th->on_surface_variant.r, th->on_surface_variant.g,
                                  th->on_surface_variant.b, 0.85);
            draw_text(cr, cc->l_small, moonline, tx, bottom - mh);
        } else if (cc->w_extra[0] && !extra_fits && (y2 + ch + 4 + eh) <= bottom) {
            /* extra didn't fit on row 2: put it on the bottom line instead. */
            set_layout_font(cc->l_small, family, fsize - 1, PANGO_WEIGHT_NORMAL);
            cairo_set_source_rgba(cr, th->on_surface_variant.r, th->on_surface_variant.g,
                                  th->on_surface_variant.b, 0.75);
            draw_text(cr, cc->l_small, cc->w_extra, right - ew, bottom - eh);
        }

        /* If location didn't fit on row 1 and row 3 is free, put it bottom-left. */
        if (!loc_fits && !cc->w_moon[0] &&
            (y2 + ch + 4 + lh) <= bottom) {
            set_layout_font(cc->l_body, family, fsize, PANGO_WEIGHT_MEDIUM);
            cairo_set_source_rgba(cr, th->foreground.r, th->foreground.g, th->foreground.b, 0.9);
            draw_text(cr, cc->l_body, cc->w_loc, tx, bottom - lh);
        }
    } else {
        double wx = g.wth_x, wy = g.wth_y, ww = g.wth_w, wh = g.wth_h;
        cc_card(cr, th, wx, wy, ww, wh, 14, false);
        double d = wh - 24.0;
        if (d > 54.0) d = 54.0;
        if (d < 32.0) d = 32.0;
        double cx = wx + 12.0 + d / 2.0, cy = wy + wh / 2.0;
        cairo_arc(cr, cx, cy, d / 2.0, 0, 2 * G_PI);
        cairo_set_source_rgba(cr, th->primary.r, th->primary.g, th->primary.b, 0.18);
        cairo_fill(cr);
        struct color_rgba ic = th->on_surface_variant;
        cc_icon(cr, CI_WEATHER, cx, cy, d * 0.42, &ic);
        double tx = wx + 12.0 + d + 14.0;
        cairo_set_source_rgba(cr, th->foreground.r, th->foreground.g, th->foreground.b, 0.90);
        draw_text(cr, cc->l_body, "Clima", tx, wy + wh / 2.0 - 16.0);
        cairo_set_source_rgba(cr, th->on_surface_variant.r, th->on_surface_variant.g,
                              th->on_surface_variant.b, 0.80);
        draw_text(cr, cc->l_small, "Sin datos", tx, wy + wh / 2.0 + 2.0);
    }
}

/* ---- notifications tab -------------------------------------------------- */

#define CC_NF_ROW_H 64.0
#define CC_NF_CLEAR_W 84.0
#define CC_NF_CLEAR_H 28.0

static void cc_draw_notifications(cairo_t *cr, struct control_center *cc,
                                  const struct theme_config *th, int w)
{
    const struct notification_store *s = cc->nstore;
    double top = cc_content_top();
    double cw = w - 2 * CC_PAD;

    int count = s ? s->count : 0;
    char hdr[64];
    if (count == 1) snprintf(hdr, sizeof(hdr), "1 notificación");
    else snprintf(hdr, sizeof(hdr), "%d notificaciones", count);
    cairo_set_source_rgba(cr, th->on_surface_variant.r, th->on_surface_variant.g,
                          th->on_surface_variant.b, 0.9);
    draw_text(cr, cc->l_small, hdr, CC_PAD, top + 6);

    /* clear button */
    double cbx = w - CC_PAD - CC_NF_CLEAR_W;
    bool chov = (cc->hover == CC_HOVER_NF_CLEAR);
    rounded_rect(cr, cbx, top, CC_NF_CLEAR_W, CC_NF_CLEAR_H, 8);
    cairo_set_source_rgba(cr, th->surface_variant.r, th->surface_variant.g,
                          th->surface_variant.b, chov ? 1.0 : 0.85);
    cairo_fill(cr);
    cairo_set_source_rgba(cr, th->foreground.r, th->foreground.g, th->foreground.b, 0.9);
    double clw = text_w(cc->l_small, "Limpiar");
    draw_text(cr, cc->l_small, "Limpiar", cbx + (CC_NF_CLEAR_W - clw) / 2, top + 4);

    if (count == 0) {
        cairo_set_source_rgba(cr, th->on_surface_variant.r, th->on_surface_variant.g,
                              th->on_surface_variant.b, 0.6);
        draw_text(cr, cc->l_body, "Sin notificaciones", CC_PAD, top + 52);
        return;
    }

    pango_layout_set_width(cc->l_body, (int)((cw - 24) * PANGO_SCALE));
    pango_layout_set_ellipsize(cc->l_body, PANGO_ELLIPSIZE_END);
    pango_layout_set_width(cc->l_small, (int)((cw - 24) * PANGO_SCALE));
    pango_layout_set_ellipsize(cc->l_small, PANGO_ELLIPSIZE_END);

    double y = top + CC_NF_CLEAR_H + 10;
    double row_h = CC_NF_ROW_H;
    for (int i = count - 1; i >= 0; i--) {
        if (y + row_h > cc_height(cc) - CC_PAD) break;
        const struct notification *n = &s->items[i];
        rounded_rect(cr, CC_PAD, y, cw, row_h - 8, 12);
        cairo_set_source_rgba(cr, th->surface_variant.r, th->surface_variant.g,
                              th->surface_variant.b, n->read ? 0.55 : 0.85);
        cairo_fill(cr);
        if (!n->read) {
            rounded_rect(cr, CC_PAD + 8, y + 12, 4, 16, 2);
            cairo_set_source_rgba(cr, th->primary.r, th->primary.g, th->primary.b, 1.0);
            cairo_fill(cr);
        }
        char when[16];
        struct tm tmv;
        localtime_r(&n->timestamp, &tmv);
        if (strftime(when, sizeof(when), "%H:%M", &tmv) == 0) when[0] = '\0';
        cairo_set_source_rgba(cr, th->primary.r, th->primary.g, th->primary.b, 0.95);
        draw_text(cr, cc->l_small, n->app_name[0] ? n->app_name : "Sistema", CC_PAD + 20, y + 6);
        cairo_set_source_rgba(cr, th->on_surface_variant.r, th->on_surface_variant.g,
                              th->on_surface_variant.b, 0.7);
        double ww = text_w(cc->l_small, when);
        draw_text(cr, cc->l_small, when, CC_PAD + cw - 14 - ww, y + 6);

        cairo_set_source_rgba(cr, th->foreground.r, th->foreground.g, th->foreground.b, 0.95);
        draw_text(cr, cc->l_body, n->summary[0] ? n->summary : "(sin título)", CC_PAD + 20, y + 24);
        if (n->body[0]) {
            cairo_set_source_rgba(cr, th->on_surface_variant.r, th->on_surface_variant.g,
                                  th->on_surface_variant.b, 0.8);
            draw_text(cr, cc->l_small, n->body, CC_PAD + 20, y + 42);
        }
        y += row_h;
    }

    pango_layout_set_width(cc->l_body, -1);
    pango_layout_set_ellipsize(cc->l_body, PANGO_ELLIPSIZE_NONE);
    pango_layout_set_width(cc->l_small, -1);
    pango_layout_set_ellipsize(cc->l_small, PANGO_ELLIPSIZE_NONE);
}

/* ---- shortcuts tab ------------------------------------------------------ */

static void cc_draw_shortcuts(cairo_t *cr, struct control_center *cc,
                              const struct theme_config *th, int w)
{
    double top = cc_content_top();
    double cw = w - 2 * CC_PAD;
    double tw = (cw - CC_TILE_GAP) / 2.0;
    double th_tile = 74.0;
    cairo_set_source_rgba(cr, th->on_surface_variant.r, th->on_surface_variant.g,
                          th->on_surface_variant.b, 0.9);
    draw_text(cr, cc->l_small, "Atajos rapidos", CC_PAD, top + 6);
    double y0 = top + 20;
    for (int i = 0; i < CC_SC_N; i++) {
        int col = i % 2, row = i / 2;
        double x = CC_PAD + col * (tw + CC_TILE_GAP);
        double y = y0 + row * (th_tile + CC_TILE_GAP);
        bool hov = (cc->hover == CC_HOVER_SC_BASE + i);
        rounded_rect(cr, x, y, tw, th_tile, 12);
        cairo_set_source_rgba(cr, th->surface_variant.r, th->surface_variant.g,
                              th->surface_variant.b, hov ? 1.0 : 0.9);
        cairo_fill(cr);
        double d = 40.0;
        double cx = x + d / 2 + 12, cy = y + th_tile / 2;
        cairo_arc(cr, cx, cy, d / 2, 0, 2 * G_PI);
        cairo_set_source_rgba(cr, th->primary.r, th->primary.g, th->primary.b, hov ? 1.0 : 0.85);
        cairo_fill(cr);
        set_layout_font(cc->l_body, (cc->cfg && cc->cfg->font.family[0]) ? cc->cfg->font.family : "sans-serif",
                        cc->cfg && cc->cfg->font.size > 0 ? cc->cfg->font.size + 4 : 15,
                        PANGO_WEIGHT_SEMIBOLD);
        cairo_set_source_rgba(cr, th->on_primary.r, th->on_primary.g, th->on_primary.b, 0.95);
        double gw = text_w(cc->l_body, cc_shortcuts[i].glyph);
        draw_text(cr, cc->l_body, cc_shortcuts[i].glyph, cx - gw / 2, cy - 10);
        set_layout_font(cc->l_body, (cc->cfg && cc->cfg->font.family[0]) ? cc->cfg->font.family : "sans-serif",
                        cc->cfg && cc->cfg->font.size > 0 ? cc->cfg->font.size : 11,
                        PANGO_WEIGHT_MEDIUM);
        cairo_set_source_rgba(cr, th->foreground.r, th->foreground.g, th->foreground.b, 0.95);
        draw_text(cr, cc->l_body, cc_shortcuts[i].label, x + d + 24, y + th_tile / 2 - 10);
    }
}

/* ---- screen tab --------------------------------------------------------- */

static void cc_draw_screen(cairo_t *cr, struct control_center *cc,
                           const struct theme_config *th, int w)
{
    double top = cc_content_top();
    double cw = w - 2 * CC_PAD;

    /* master switch for the screen lock */
    bool lhov = (cc->hover == CC_HOVER_LOCK);
    rounded_rect(cr, CC_PAD, top, cw, CC_LOCK_H, 12);
    cairo_set_source_rgba(cr, th->surface_variant.r, th->surface_variant.g,
                          th->surface_variant.b, lhov ? 1.0 : 0.9);
    cairo_fill(cr);
    cairo_set_source_rgba(cr, th->foreground.r, th->foreground.g, th->foreground.b, 0.95);
    draw_text(cr, cc->l_body, "Bloqueo de pantalla", CC_PAD + 12, top + 8);
    cairo_set_source_rgba(cr, th->on_surface_variant.r, th->on_surface_variant.g,
                          th->on_surface_variant.b, 0.7);
    draw_text(cr, cc->l_small, cc->lock_enabled ? "On" : "Off", CC_PAD + 12, top + 30);
    {
        double sw = 30, sh = 16;
        double sx = CC_PAD + cw - 12 - sw;
        double sy = top + CC_LOCK_H / 2 - sh / 2;
        struct color_rgba on_col = th->primary;
        struct color_rgba off_col = th->foreground;
        if (cc->lock_enabled) {
            rounded_rect(cr, sx, sy, sw, sh, sh / 2);
            cairo_set_source_rgba(cr, on_col.r, on_col.g, on_col.b, 0.9);
            cairo_fill(cr);
        } else {
            rounded_rect(cr, sx, sy, sw, sh, sh / 2);
            cairo_set_source_rgba(cr, off_col.r, off_col.g, off_col.b, 0.22);
            cairo_fill(cr);
        }
        double knobx = cc->lock_enabled ? sx + sw - sh / 2 : sx + sh / 2;
        cairo_arc(cr, knobx, sy + sh / 2, sh / 2 - 2, 0, 2 * G_PI);
        if (cc->lock_enabled)
            cairo_set_source_rgba(cr, th->on_primary.r, th->on_primary.g, th->on_primary.b, 1.0);
        else
            cairo_set_source_rgba(cr, off_col.r, off_col.g, off_col.b, 1.0);
        cairo_fill(cr);
    }
    top += CC_LOCK_H + CC_GAP;

    long secs = (long)(time(NULL) - cc->start_time);
    if (secs < 0) secs = 0;
    char upt[32];
    if (secs >= 3600) snprintf(upt, sizeof(upt), "%ld h %02ld m", secs / 3600, (secs % 3600) / 60);
    else snprintf(upt, sizeof(upt), "%ld m %02ld s", secs / 60, secs % 60);

    int nwin = cc->niri ? niri_ipc_window_count(cc->niri) : 0;
    char hdr[80];
    snprintf(hdr, sizeof(hdr), "Sesión %s", upt);
    cairo_set_source_rgba(cr, th->foreground.r, th->foreground.g, th->foreground.b, 0.95);
    draw_text(cr, cc->l_body, hdr, CC_PAD, top + 6);
    char sub[64];
    snprintf(sub, sizeof(sub), "%d ventana%s", nwin, nwin == 1 ? "" : "s");
    cairo_set_source_rgba(cr, th->on_surface_variant.r, th->on_surface_variant.g,
                          th->on_surface_variant.b, 0.8);
    double sw = text_w(cc->l_small, sub);
    draw_text(cr, cc->l_small, sub, w - CC_PAD - sw, top + 8);

    rounded_rect(cr, CC_PAD, top + 28, cw, 10, 5);
    cairo_set_source_rgba(cr, th->surface_variant.r, th->surface_variant.g,
                          th->surface_variant.b, 0.8);
    cairo_fill(cr);
    double frac = (secs % 3600) / 3600.0;
    if (frac < 0.02) frac = 0.02;
    rounded_rect(cr, CC_PAD, top + 28, cw * frac, 10, 5);
    cairo_set_source_rgba(cr, th->primary.r, th->primary.g, th->primary.b, 1.0);
    cairo_fill(cr);

    double y = top + 52;
    pango_layout_set_width(cc->l_body, (int)((cw - 24) * PANGO_SCALE));
    pango_layout_set_ellipsize(cc->l_body, PANGO_ELLIPSIZE_END);
    if (!cc->niri || nwin == 0) {
        cairo_set_source_rgba(cr, th->on_surface_variant.r, th->on_surface_variant.g,
                              th->on_surface_variant.b, 0.6);
        draw_text(cr, cc->l_body, cc->niri ? "Sin ventanas abiertas" : "Compositor no disponible",
                  CC_PAD, y + 4);
        pango_layout_set_width(cc->l_body, -1);
        pango_layout_set_ellipsize(cc->l_body, PANGO_ELLIPSIZE_NONE);
        return;
    }
    double row_h = 46.0;
    for (int i = 0; i < nwin; i++) {
        if (y + row_h > cc_height(cc) - CC_PAD) break;
        const struct niri_window *win = niri_ipc_window(cc->niri, i);
        if (!win) continue;
        bool hov = (cc->hover == CC_HOVER_WIN_BASE + i);
        rounded_rect(cr, CC_PAD, y, cw, row_h - 8, 10);
        if (win->focused)
            cairo_set_source_rgba(cr, th->primary.r, th->primary.g, th->primary.b, 0.28);
        else
            cairo_set_source_rgba(cr, th->surface_variant.r, th->surface_variant.g,
                                  th->surface_variant.b, hov ? 1.0 : 0.8);
        cairo_fill(cr);
        cairo_set_source_rgba(cr, th->foreground.r, th->foreground.g, th->foreground.b, 0.95);
        draw_text(cr, cc->l_body, win->app_id[0] ? win->app_id : "(app)", CC_PAD + 14, y + 4);
        cairo_set_source_rgba(cr, th->on_surface_variant.r, th->on_surface_variant.g,
                              th->on_surface_variant.b, 0.8);
        draw_text(cr, cc->l_small, win->title[0] ? win->title : "", CC_PAD + 14, y + 22);
        y += row_h;
    }
    pango_layout_set_width(cc->l_body, -1);
    pango_layout_set_ellipsize(cc->l_body, PANGO_ELLIPSIZE_NONE);
}

/* ---- settings tab ------------------------------------------------------- */

static double cc_set_total_h(void)
{
    double total = 0;
    for (int i = 0; i < CC_SET_N; i++)
        total += (cc_set_rows[i].kind == CC_SET_ROW_HEADER) ? CC_SET_HDR_H : CC_SET_ROW_H;
    return total;
}

static double cc_set_view_h(const struct control_center *cc)
{
    double vh = cc_height(cc) - CC_PAD - cc_content_top();
    return vh > 0 ? vh : 0;
}

static double cc_set_max_scroll(const struct control_center *cc)
{
    double max = cc_set_total_h() - cc_set_view_h(cc);
    return max > 0 ? max : 0;
}

static void cc_set_layout(const struct control_center *cc, struct cc_set_geom *g)
{
    double y = cc_content_top() - (cc ? cc->set_scroll : 0.0);
    for (int i = 0; i < CC_SET_N; i++) {
        g->h[i] = (cc_set_rows[i].kind == CC_SET_ROW_HEADER) ? CC_SET_HDR_H : CC_SET_ROW_H;
        g->y[i] = y;
        y += g->h[i];
    }
}

static void cc_settings_refresh(struct control_center *cc)
{
    if (!cc || !cc->cfg) return;
    cc->set_bar_height = cc->cfg->bar.height;
    cc->set_bar_padding = cc->cfg->bar.padding;
    cc->set_bar_spacing = cc->cfg->bar.spacing;
    cc->set_bar_design = cc->cfg->bar.design;
    cc->set_bar_position = cc->cfg->bar.position;
    cc->set_bar_scale = cc->cfg->bar.scale;
    cc->set_bar_glass = cc->cfg->bar.glass;
    cc->set_bar_margin = cc->cfg->bar.margin;
    cc->set_bar_radius = cc->cfg->bar.radius;
    cc->set_bar_autohide = cc->cfg->bar.autohide;
    cc->set_bar_visible = cc->cfg->bar.visible;
    cc->set_font_size = cc->cfg->font.size > 0 ? cc->cfg->font.size : 11;
    cc->set_lock_timeout = cc->cfg->idle.lock_timeout;
    cc->set_screen_off = cc->cfg->idle.screen_off_timeout;
    cc->set_idle_enabled = cc->cfg->idle.enabled;
    cc->set_wp_interval = cc->cfg->wallpaper.interval;
    cc->set_wp_transition = cc->cfg->wallpaper.transition;
    cc->set_wp_fill = (int)cc->cfg->wallpaper.fill;
    cc->set_wp_random = cc->cfg->wallpaper.randomize;
    cc->set_wp_enabled = cc->cfg->wallpaper.enabled;
    cc->set_dock_enabled = cc->cfg->dock.enabled;
    cc->set_dock_autohide = cc->cfg->dock.autohide;
    cc->set_widgets_enabled = cc->cfg->widgets.enabled;
    cc->set_widgets_clock = cc->cfg->widgets.clock;
    cc->set_widgets_sysmon = cc->cfg->widgets.sysmon;
    cc->dark = cc->cfg->theme.dark;
    cc->night = cc->cfg->theme.night;
    cc->set_dynamic = cc->cfg->theme.dynamic;
    cc->lock_enabled = cc->cfg->lock.enabled;
    double max = cc_set_max_scroll(cc);
    if (cc->set_scroll > max) cc->set_scroll = max;
    if (cc->set_scroll < 0) cc->set_scroll = 0;
}

static bool cc_set_on(const struct control_center *cc, int id)
{
    switch (id) {
        case SET_DARK: return cc->dark;
        case SET_NIGHT: return cc->night;
        case SET_DYNAMIC: return cc->set_dynamic;
        case SET_BAR_VISIBLE: return cc->set_bar_visible;
        case SET_BAR_AUTOHIDE: return cc->set_bar_autohide;
        case SET_WP_ENABLED: return cc->set_wp_enabled;
        case SET_WP_RANDOM: return cc->set_wp_random;
        case SET_DOCK_ENABLED: return cc->set_dock_enabled;
        case SET_DOCK_AUTOHIDE: return cc->set_dock_autohide;
        case SET_WIDGETS_ENABLED: return cc->set_widgets_enabled;
        case SET_WIDGETS_CLOCK: return cc->set_widgets_clock;
        case SET_WIDGETS_SYSMON: return cc->set_widgets_sysmon;
        case SET_IDLE_ENABLED: return cc->set_idle_enabled;
        case SET_LOCK: return cc->lock_enabled;
        default: return false;
    }
}

/* "1 h 05 min" style label for a timeout in seconds. */
static void cc_fmt_timeout(int secs, char *buf, size_t n)
{
    if (secs <= 0) { snprintf(buf, n, "Nunca"); return; }
    if (secs >= 3600) {
        int h = secs / 3600, m = (secs % 3600) / 60;
        if (m) snprintf(buf, n, "%d h %02d", h, m);
        else snprintf(buf, n, "%d h", h);
    } else if (secs % 60 == 0) {
        snprintf(buf, n, "%d min", secs / 60);
    } else {
        snprintf(buf, n, "%d s", secs);
    }
}

static void cc_set_value_text(const struct control_center *cc, int id, char *buf, size_t n)
{
    switch (id) {
        case SET_BAR_HEIGHT: snprintf(buf, n, "%d px", cc->set_bar_height); break;
        case SET_BAR_PADDING: snprintf(buf, n, "%d px", cc->set_bar_padding); break;
        case SET_BAR_SPACING: snprintf(buf, n, "%d px", cc->set_bar_spacing); break;
        case SET_BAR_DESIGN: snprintf(buf, n, "%s", bar_design_to_str(cc->set_bar_design)); break;
        case SET_BAR_POSITION:
            snprintf(buf, n, "%s", cc->set_bar_position == BAR_POS_BOTTOM ? "Abajo" : "Arriba");
            break;
        case SET_BAR_SCALE: snprintf(buf, n, "%d %%", cc->set_bar_scale); break;
        case SET_BAR_GLASS: snprintf(buf, n, "%d %%", cc->set_bar_glass); break;
        case SET_BAR_MARGIN: snprintf(buf, n, "%d px", cc->set_bar_margin); break;
        case SET_BAR_RADIUS: snprintf(buf, n, "%d px", cc->set_bar_radius); break;
        case SET_FONT_SIZE: snprintf(buf, n, "%d pt", cc->set_font_size); break;
        case SET_WP_FILL: {
            static const char *names[] = {
                "Recortar", "Ajustar", "Estirar", "Centrar", "Mosaico", "Panorama"
            };
            int i = cc->set_wp_fill;
            if (i < 0 || i >= WP_FILL_MAX) i = 0;
            snprintf(buf, n, "%s", names[i]);
            break;
        }
        case SET_WP_TRANSITION:
            if (cc->set_wp_transition <= 0) snprintf(buf, n, "Off");
            else snprintf(buf, n, "%.1f s", cc->set_wp_transition / 1000.0);
            break;
        case SET_WP_INTERVAL:
            if (cc->set_wp_interval <= 0) snprintf(buf, n, "Off");
            else snprintf(buf, n, "%d min", cc->set_wp_interval);
            break;
        case SET_LOCK_TIMEOUT: cc_fmt_timeout(cc->set_lock_timeout, buf, n); break;
        case SET_SCREEN_OFF: cc_fmt_timeout(cc->set_screen_off, buf, n); break;
        default: buf[0] = '\0'; break;
    }
}

static void cc_set_step_geom(int w, double *minus_x, double *plus_x)
{
    double right = w - CC_PAD - 14.0;
    *plus_x = right - CC_SET_STEP_BW;
    *minus_x = *plus_x - CC_SET_VAL_W - 8.0 - CC_SET_STEP_BW;
}

static void cc_set_toggle(struct control_center *cc, int id)
{
    switch (id) {
        case SET_DARK:
            cc->dark = !cc->dark;
            config_write_theme_dark(cc->dark);
            break;
        case SET_NIGHT:
            cc->night = !cc->night;
            config_write_theme_night(cc->night);
            break;
        case SET_DYNAMIC:
            cc->set_dynamic = !cc->set_dynamic;
            config_write_theme_dynamic(cc->set_dynamic);
            break;
        case SET_BAR_VISIBLE:
            cc->set_bar_visible = !cc->set_bar_visible;
            config_write_bar_visible(cc->set_bar_visible);
            break;
        case SET_BAR_AUTOHIDE:
            cc->set_bar_autohide = !cc->set_bar_autohide;
            config_write_bar_autohide(cc->set_bar_autohide);
            break;
        case SET_WP_ENABLED:
            cc->set_wp_enabled = !cc->set_wp_enabled;
            config_write_wallpaper_enabled(cc->set_wp_enabled);
            break;
        case SET_WP_RANDOM:
            cc->set_wp_random = !cc->set_wp_random;
            config_write_wallpaper_randomize(cc->set_wp_random);
            break;
        case SET_DOCK_ENABLED:
            cc->set_dock_enabled = !cc->set_dock_enabled;
            config_write_dock_enabled(cc->set_dock_enabled);
            break;
        case SET_DOCK_AUTOHIDE:
            cc->set_dock_autohide = !cc->set_dock_autohide;
            config_write_dock_autohide(cc->set_dock_autohide);
            break;
        case SET_WIDGETS_ENABLED:
            cc->set_widgets_enabled = !cc->set_widgets_enabled;
            config_write_widgets_enabled(cc->set_widgets_enabled);
            break;
        case SET_WIDGETS_CLOCK:
            cc->set_widgets_clock = !cc->set_widgets_clock;
            config_write_widgets_clock(cc->set_widgets_clock);
            break;
        case SET_WIDGETS_SYSMON:
            cc->set_widgets_sysmon = !cc->set_widgets_sysmon;
            config_write_widgets_sysmon(cc->set_widgets_sysmon);
            break;
        case SET_IDLE_ENABLED:
            cc->set_idle_enabled = !cc->set_idle_enabled;
            config_write_idle_enabled(cc->set_idle_enabled);
            break;
        case SET_LOCK:
            cc->lock_enabled = !cc->lock_enabled;
            config_write_lock_enabled(cc->lock_enabled);
            break;
        case SET_OPEN_CONFIG:
            cc_exec("xdg-open \"${XDG_CONFIG_HOME:-$HOME/.config}/emancipation-shell/config.toml\" "
                    "2>/dev/null || xdg-open \"${XDG_CONFIG_HOME:-$HOME/.config}/emancipation-shell\" "
                    "2>/dev/null || true");
            break;
        default: break;
    }
}

static void cc_set_adjust(struct control_center *cc, int id, int dir)
{
    dir = dir < 0 ? -1 : 1;
    switch (id) {
        case SET_BAR_HEIGHT:
            cc->set_bar_height += dir * 2;
            if (cc->set_bar_height < 16) cc->set_bar_height = 16;
            if (cc->set_bar_height > 128) cc->set_bar_height = 128;
            config_write_bar_height(cc->set_bar_height);
            break;
        case SET_BAR_PADDING:
            cc->set_bar_padding += dir * 2;
            if (cc->set_bar_padding < 0) cc->set_bar_padding = 0;
            if (cc->set_bar_padding > 64) cc->set_bar_padding = 64;
            config_write_bar_padding(cc->set_bar_padding);
            break;
        case SET_BAR_SPACING:
            cc->set_bar_spacing += dir * 2;
            if (cc->set_bar_spacing < 0) cc->set_bar_spacing = 0;
            if (cc->set_bar_spacing > 64) cc->set_bar_spacing = 64;
            config_write_bar_spacing(cc->set_bar_spacing);
            break;
        case SET_BAR_DESIGN: {
            int d = cc->set_bar_design + dir;
            if (d < 0) d = BAR_DESIGN_MAX - 1;
            if (d >= BAR_DESIGN_MAX) d = 0;
            cc->set_bar_design = d;
            config_write_bar_design(bar_design_to_str(d));
            break;
        }
        case SET_BAR_POSITION:
            cc->set_bar_position = cc->set_bar_position == BAR_POS_TOP ? BAR_POS_BOTTOM : BAR_POS_TOP;
            config_write_bar_position(bar_position_to_str(cc->set_bar_position));
            break;
        case SET_BAR_SCALE:
            cc->set_bar_scale += dir * 5;
            if (cc->set_bar_scale < 80) cc->set_bar_scale = 80;
            if (cc->set_bar_scale > 160) cc->set_bar_scale = 160;
            config_write_bar_scale(cc->set_bar_scale);
            break;
        case SET_BAR_GLASS:
            cc->set_bar_glass += dir * 5;
            if (cc->set_bar_glass < 30) cc->set_bar_glass = 30;
            if (cc->set_bar_glass > 100) cc->set_bar_glass = 100;
            config_write_bar_glass(cc->set_bar_glass);
            break;
        case SET_BAR_MARGIN:
            cc->set_bar_margin += dir * 2;
            if (cc->set_bar_margin < 0) cc->set_bar_margin = 0;
            if (cc->set_bar_margin > 48) cc->set_bar_margin = 48;
            config_write_bar_margin(cc->set_bar_margin);
            break;
        case SET_BAR_RADIUS:
            cc->set_bar_radius += dir * 2;
            if (cc->set_bar_radius < 0) cc->set_bar_radius = 0;
            if (cc->set_bar_radius > 48) cc->set_bar_radius = 48;
            config_write_bar_radius(cc->set_bar_radius);
            break;
        case SET_WP_FILL: {
            int m = cc->set_wp_fill + dir;
            if (m < 0) m = WP_FILL_MAX - 1;
            if (m >= WP_FILL_MAX) m = 0;
            cc->set_wp_fill = m;
            config_write_wallpaper_fill(wp_fill_to_str((enum wp_fill_mode)m));
            break;
        }
        case SET_WP_TRANSITION:
            cc->set_wp_transition += dir * 100;
            if (cc->set_wp_transition < 0) cc->set_wp_transition = 0;
            if (cc->set_wp_transition > 2000) cc->set_wp_transition = 2000;
            config_write_wallpaper_transition(cc->set_wp_transition);
            break;
        case SET_FONT_SIZE:
            cc->set_font_size += dir;
            if (cc->set_font_size < 7) cc->set_font_size = 7;
            if (cc->set_font_size > 24) cc->set_font_size = 24;
            config_write_font_size((double)cc->set_font_size);
            break;
        case SET_WP_INTERVAL:
            if (dir > 0) cc->set_wp_interval = cc->set_wp_interval <= 0 ? 5 : cc->set_wp_interval + 5;
            else cc->set_wp_interval = cc->set_wp_interval <= 5 ? 0 : cc->set_wp_interval - 5;
            if (cc->set_wp_interval > 240) cc->set_wp_interval = 240;
            config_write_wallpaper_interval(cc->set_wp_interval);
            break;
        case SET_LOCK_TIMEOUT:
            if (dir > 0) cc->set_lock_timeout = cc->set_lock_timeout <= 0 ? 60 : cc->set_lock_timeout + 60;
            else cc->set_lock_timeout = cc->set_lock_timeout <= 60 ? 0 : cc->set_lock_timeout - 60;
            if (cc->set_lock_timeout > 3600) cc->set_lock_timeout = 3600;
            config_write_idle_lock_timeout(cc->set_lock_timeout);
            break;
        case SET_SCREEN_OFF:
            if (dir > 0) cc->set_screen_off = cc->set_screen_off <= 0 ? 60 : cc->set_screen_off + 60;
            else cc->set_screen_off = cc->set_screen_off <= 60 ? 0 : cc->set_screen_off - 60;
            if (cc->set_screen_off > 7200) cc->set_screen_off = 7200;
            config_write_idle_screen_off_timeout(cc->set_screen_off);
            break;
        default: break;
    }
}

static void cc_draw_switch(cairo_t *cr, const struct theme_config *th, double x, double y, bool on)
{
    double sw = 38.0, sh = 20.0;
    if (on) {
        rounded_rect(cr, x, y, sw, sh, sh / 2);
        cairo_set_source_rgba(cr, th->primary.r, th->primary.g, th->primary.b, 0.95);
        cairo_fill(cr);
        cairo_arc(cr, x + sw - sh / 2, y + sh / 2, sh / 2 - 3, 0, 2 * G_PI);
        cairo_set_source_rgba(cr, th->on_primary.r, th->on_primary.g, th->on_primary.b, 1.0);
        cairo_fill(cr);
    } else {
        rounded_rect(cr, x, y, sw, sh, sh / 2);
        cairo_set_source_rgba(cr, th->foreground.r, th->foreground.g, th->foreground.b, 0.22);
        cairo_fill(cr);
        cairo_arc(cr, x + sh / 2, y + sh / 2, sh / 2 - 3, 0, 2 * G_PI);
        cairo_set_source_rgba(cr, th->foreground.r, th->foreground.g, th->foreground.b, 0.9);
        cairo_fill(cr);
    }
}

static void cc_draw_step_btn(cairo_t *cr, const struct theme_config *th, PangoLayout *l,
                             double x, double y, double size, const char *glyph, bool hov)
{
    rounded_rect(cr, x, y, size, size, 8);
    cairo_set_source_rgba(cr, th->foreground.r, th->foreground.g, th->foreground.b,
                          hov ? 0.26 : 0.16);
    cairo_fill(cr);
    cairo_set_source_rgba(cr, th->foreground.r, th->foreground.g, th->foreground.b, 0.95);
    draw_text(cr, l, glyph, x + (size - text_w(l, glyph)) / 2.0,
              y + (size - 16.0) / 2.0);
}

static void cc_draw_settings(cairo_t *cr, struct control_center *cc,
                             const struct theme_config *th, int w)
{
    struct cc_set_geom g;
    double max_scroll = cc_set_max_scroll(cc);
    if (cc->set_scroll > max_scroll) cc->set_scroll = max_scroll;
    if (cc->set_scroll < 0) cc->set_scroll = 0;
    cc_set_layout(cc, &g);
    double cw = w - 2 * CC_PAD;
    double top = cc_content_top();
    char val[48];
    double content_w = cw - (max_scroll > 0 ? 10.0 : 0.0);

    PangoLayout *l_glyph = pango_cairo_create_layout(cr);
    set_layout_font(l_glyph, "sans-serif", 13, PANGO_WEIGHT_SEMIBOLD);

    cairo_save(cr);
    cairo_rectangle(cr, 0, top, w, cc_height(cc) - top);
    cairo_clip(cr);

    for (int i = 0; i < CC_SET_N; i++) {
        const struct cc_set_row *row = &cc_set_rows[i];
        double ry = g.y[i];
        if (ry + g.h[i] < top || ry > cc_height(cc)) continue;

        if (row->kind == CC_SET_ROW_HEADER) {
            cairo_set_source_rgba(cr, th->primary.r, th->primary.g, th->primary.b, 0.95);
            draw_text(cr, cc->l_small, row->label, CC_PAD + 2, ry + 8);
            continue;
        }

        bool hov = (cc->hover == CC_HOVER_SET_BASE + i);
        rounded_rect(cr, CC_PAD, ry + 2, content_w, g.h[i] - 4, 10);
        cairo_set_source_rgba(cr, th->surface_variant.r, th->surface_variant.g,
                              th->surface_variant.b, hov ? 1.0 : 0.78);
        cairo_fill(cr);

        cairo_set_source_rgba(cr, th->foreground.r, th->foreground.g, th->foreground.b, 0.95);
        draw_text(cr, cc->l_body, row->label, CC_PAD + 14, ry + 12);

        if (row->kind == CC_SET_ROW_TOGGLE) {
            cc_draw_switch(cr, th, w - CC_PAD - 14 - 38, ry + (g.h[i] - 20) / 2,
                           cc_set_on(cc, row->id));
        } else if (row->kind == CC_SET_ROW_STEP) {
            double minus_x, plus_x;
            cc_set_step_geom(w, &minus_x, &plus_x);
            double by = ry + (g.h[i] - CC_SET_STEP_BW) / 2;
            cc_draw_step_btn(cr, th, l_glyph, minus_x, by, CC_SET_STEP_BW, "-", hov);
            cc_draw_step_btn(cr, th, l_glyph, plus_x, by, CC_SET_STEP_BW, "+", hov);

            cc_set_value_text(cc, row->id, val, sizeof(val));
            double vw = text_w(cc->l_body, val);
            double vx = minus_x + CC_SET_STEP_BW + 8 + (CC_SET_VAL_W - vw) / 2;
            cairo_set_source_rgba(cr, th->on_surface_variant.r, th->on_surface_variant.g,
                                  th->on_surface_variant.b, 0.95);
            draw_text(cr, cc->l_body, val, vx, ry + 12);
        } else if (row->kind == CC_SET_ROW_ACTION) {
            cairo_set_source_rgba(cr, th->on_surface_variant.r, th->on_surface_variant.g,
                                  th->on_surface_variant.b, 0.9);
            draw_text(cr, cc->l_body, ">", w - CC_PAD - 14 - text_w(cc->l_body, ">"), ry + 12);
        }
    }

    g_object_unref(l_glyph);
    cairo_restore(cr);

    /* scrollbar for the settings list */
    double total = cc_set_total_h();
    double view = cc_set_view_h(cc);
    double maxs = cc_set_max_scroll(cc);
    if (maxs > 0 && view > 0) {
        double track = view - 8;
        double thumb = track * view / total;
        if (thumb < 28) thumb = 28;
        double ty = top + 4 + (track - thumb) * (cc->set_scroll / maxs);
        /* track */
        rounded_rect(cr, w - 8, top + 4, 4, track, 2);
        cairo_set_source_rgba(cr, th->foreground.r, th->foreground.g, th->foreground.b, 0.10);
        cairo_fill(cr);
        /* thumb */
        rounded_rect(cr, w - 8, ty, 4, thumb, 2);
        cairo_set_source_rgba(cr, th->primary.r, th->primary.g, th->primary.b, 0.85);
        cairo_fill(cr);
    }
}

/* ---- panel callbacks ---------------------------------------------------- */

static void cc_draw(struct panel *p, cairo_t *cr, int w, int h)
{
    (void)h;
    struct control_center *cc = p->userdata;
    struct config def;
    config_defaults(&def);
    const struct theme_config *th = cc->cfg ? &cc->cfg->theme : &def.theme;

    cairo_save(cr);
    cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
    cairo_set_source_rgba(cr, th->panel_background.r, th->panel_background.g,
                          th->panel_background.b, 1.0);
    cairo_paint(cr);
    cairo_restore(cr);

    if (!cc->l_title) {
        cc->l_title = pango_cairo_create_layout(cr);
        cc->l_body = pango_cairo_create_layout(cr);
        cc->l_small = pango_cairo_create_layout(cr);
        cc->l_bold = pango_cairo_create_layout(cr);
    }
    const char *family = (cc->cfg && cc->cfg->font.family[0]) ? cc->cfg->font.family : "sans-serif";
    double fsize = (cc->cfg && cc->cfg->font.size > 0) ? cc->cfg->font.size : 11.0;
    set_layout_font(cc->l_title, family, fsize + 4, PANGO_WEIGHT_MEDIUM);
    set_layout_font(cc->l_body, family, fsize, PANGO_WEIGHT_MEDIUM);
    set_layout_font(cc->l_small, family, fsize - 1, PANGO_WEIGHT_NORMAL);
    set_layout_font(cc->l_bold, family, fsize, PANGO_WEIGHT_BOLD);

    /* header: title on the left, gear button + today's date on the right */
    cairo_set_source_rgba(cr, th->foreground.r, th->foreground.g, th->foreground.b, 1.0);
    draw_text(cr, cc->l_title, "Control Center", CC_PAD, CC_PAD);
    char datebuf[64];
    time_t now = time(NULL);
    struct tm tmv;
    localtime_r(&now, &tmv);
    if (strftime(datebuf, sizeof(datebuf), "%a %d %b", &tmv) == 0) datebuf[0] = '\0';
    double dw = text_w(cc->l_small, datebuf);
    /* gear button */
    double gear_w = 24.0, gear_h = 24.0;
    double gx = w - CC_PAD - gear_w;
    double gy = CC_PAD;
    bool set_active = (cc->tab == TAB_SETTINGS);
    bool gear_hov = (cc->hover == CC_HOVER_GEAR);
    rounded_rect(cr, gx, gy, gear_w, gear_h, 6);
    if (set_active)
        cairo_set_source_rgba(cr, th->primary.r, th->primary.g, th->primary.b, 0.95);
    else
        cairo_set_source_rgba(cr, th->surface_variant.r, th->surface_variant.g,
                              th->surface_variant.b, gear_hov ? 1.0 : 0.8);
    cairo_fill(cr);
    cairo_set_source_rgba(cr, set_active ? th->on_primary.r : th->on_surface_variant.r,
                          set_active ? th->on_primary.g : th->on_surface_variant.g,
                          set_active ? th->on_primary.b : th->on_surface_variant.b, 0.95);
    draw_text(cr, cc->l_body, "⚙", gx + 6, gy + 2);
    cairo_set_source_rgba(cr, th->on_surface_variant.r, th->on_surface_variant.g,
                          th->on_surface_variant.b, 0.85);
    draw_text(cr, cc->l_small, datebuf, gx - 8 - dw, CC_PAD + 8);

    cc_draw_tabbar(cr, cc, th, w);

    switch (cc->tab) {
        case TAB_NOTIF: cc_draw_notifications(cr, cc, th, w); break;
        case TAB_SHORTCUTS: cc_draw_shortcuts(cr, cc, th, w); break;
        case TAB_SCREEN: cc_draw_screen(cr, cc, th, w); break;
        case TAB_SETTINGS: cc_draw_settings(cr, cc, th, w); break;
        case TAB_HOME:
        default: cc_draw_home(cr, cc, th, family, fsize, w); break;
    }
}

static void cc_power_action(struct control_center *cc, int idx)
{
    switch (idx) {
        case PWR_LOCK:
            if (cc->lock) lock_screen_lock(cc->lock);
            panel_hide(&cc->panel);
            break;
        case PWR_SUSPEND:
            if (cc->sa) session_actions_suspend(cc->sa);
            panel_hide(&cc->panel);
            break;
        case PWR_LOGOUT:
            if (cc->sa) session_actions_logout(cc->sa);
            break;
        case PWR_REBOOT:
            if (cc->sa) session_actions_reboot(cc->sa);
            break;
        case PWR_OFF:
            if (cc->sa) session_actions_poweroff(cc->sa);
            break;
        default: break;
    }
}

static void cc_run_shortcut(struct control_center *cc, int i)
{
    if (i < 0 || i >= CC_SC_N) return;
    const char *cmd = cc_shortcuts[i].cmd;
    if (cmd[0] == '@') {
        const char *id = cmd + 1;
        if (strcmp(id, "lock") == 0) {
            if (cc->lock) lock_screen_lock(cc->lock);
            panel_hide(&cc->panel);
        } else if (cc->shortcut_fn) {
            cc->shortcut_fn(cc->shortcut_ud, id);
        }
    } else {
        cc_exec(cmd);
    }
}

static bool cc_click(struct panel *p, double x, double y)
{
    struct control_center *cc = p->userdata;
    int w = p->logical_w;

    /* header gear */
    {
        double gear_w = 24.0, gear_h = 24.0;
        double gx = w - CC_PAD - gear_w;
        double gy = CC_PAD;
        if (x >= gx && x < gx + gear_w && y >= gy && y < gy + gear_h) {
            cc->tab = TAB_SETTINGS;
            cc_settings_refresh(cc);
            panel_mark_dirty(p);
            return true;
        }
    }

    /* tab bar */
    {
        double tx[TAB_MAX], tw;
        cc_tab_geom(w, tx, &tw);
        double ty = CC_PAD + CC_TITLE_H + CC_GAP;
        if (y >= ty && y < ty + CC_TAB_H) {
            for (int i = 0; i < TAB_MAX; i++) {
                if (x >= tx[i] && x < tx[i] + tw) {
                    cc->tab = i;
                    if (i == TAB_SETTINGS) cc_settings_refresh(cc);
                    panel_mark_dirty(p);
                    return true;
                }
            }
        }
    }

    if (cc->tab == TAB_NOTIF) {
        double top = cc_content_top();
        if (y >= top && y < top + CC_NF_CLEAR_H &&
            x >= w - CC_PAD - CC_NF_CLEAR_W && x < w - CC_PAD) {
            struct notification_store *s = (struct notification_store *)cc->nstore;
            notify_store_clear(s);
            cc->last_ncount = 0;
            panel_mark_dirty(p);
            return true;
        }
        if (cc->nstore) {
            double cw = w - 2 * CC_PAD;
            double yy = top + CC_NF_CLEAR_H + 10;
            for (int i = cc->nstore->count - 1; i >= 0; i--) {
                if (yy + CC_NF_ROW_H > CC_H - CC_PAD) break;
                if (x >= CC_PAD && x < CC_PAD + cw && y >= yy && y < yy + CC_NF_ROW_H - 8) {
                    notify_store_mark_read((struct notification_store *)cc->nstore, i);
                    panel_mark_dirty(p);
                    return true;
                }
                yy += CC_NF_ROW_H;
            }
        }
        return true;
    }

    if (cc->tab == TAB_SHORTCUTS) {
        double top = cc_content_top();
        double cw = w - 2 * CC_PAD;
        double tw = (cw - CC_TILE_GAP) / 2.0;
        double th_tile = 74.0;
        double y0 = top + 20;
        for (int i = 0; i < CC_SC_N; i++) {
            int col = i % 2, row = i / 2;
            double bx = CC_PAD + col * (tw + CC_TILE_GAP);
            double by = y0 + row * (th_tile + CC_TILE_GAP);
            if (x >= bx && x < bx + tw && y >= by && y < by + th_tile) {
                cc_run_shortcut(cc, i);
                return true;
            }
        }
        return true;
    }

    if (cc->tab == TAB_SETTINGS) {
        if (y < cc_content_top() || y > cc_height(cc)) return true;
        struct cc_set_geom g;
        cc_set_layout(cc, &g);
        for (int i = 0; i < CC_SET_N; i++) {
            const struct cc_set_row *row = &cc_set_rows[i];
            if (row->kind == CC_SET_ROW_HEADER) continue;
            double ry = g.y[i];
            if (y < ry || y >= ry + g.h[i]) continue;
            if (row->kind == CC_SET_ROW_TOGGLE || row->kind == CC_SET_ROW_ACTION) {
                cc_set_toggle(cc, row->id);
                panel_mark_dirty(p);
                return true;
            }
            if (row->kind == CC_SET_ROW_STEP) {
                double minus_x, plus_x;
                cc_set_step_geom(w, &minus_x, &plus_x);
                if (x >= minus_x && x < minus_x + CC_SET_STEP_BW) {
                    cc_set_adjust(cc, row->id, -1);
                    panel_mark_dirty(p);
                    return true;
                }
                if (x >= plus_x && x < plus_x + CC_SET_STEP_BW) {
                    cc_set_adjust(cc, row->id, +1);
                    panel_mark_dirty(p);
                    return true;
                }
            }
        }
        return true;
    }

    if (cc->tab == TAB_SCREEN) {
        {
            double top = cc_content_top();
            if (y >= top && y < top + CC_LOCK_H && x >= CC_PAD && x < w - CC_PAD) {
                cc->lock_enabled = !cc->lock_enabled;
                config_write_lock_enabled(cc->lock_enabled);
                panel_mark_dirty(p);
                return true;
            }
        }
        if (cc->niri) {
            double top = cc_content_top() + CC_LOCK_H + CC_GAP;
            double yy = top + 52;
            int nwin = niri_ipc_window_count(cc->niri);
            for (int i = 0; i < nwin; i++) {
                if (yy + 46 > cc_height(cc) - CC_PAD) break;
                if (x >= CC_PAD && x < w - CC_PAD && y >= yy && y < yy + 46 - 8) {
                    const struct niri_window *win = niri_ipc_window(cc->niri, i);
                    if (win) niri_ipc_focus(cc->niri, win->id);
                    panel_mark_dirty(p);
                    return true;
                }
                yy += 46;
            }
        }
        return true;
    }

    /* home tab */
    struct cc_geom g;
    cc_layout(w, cc_content_top(), cc_height(cc), &g);

    /* theme / keep-awake band */
    if (x >= g.band_x && x < g.band_x + g.band_w &&
        y >= g.band_y && y < g.band_y + g.band_h) {
        if (x < g.band_x + g.band_w / 2.0)
            cc_apply_toggle(cc, CC_DARK);
        else
            cc_apply_toggle(cc, CC_KEEP_AWAKE);
        panel_mark_dirty(p);
        return true;
    }

    /* sound / microphone cards */
    if (x >= g.vol_x && x < g.vol_x + g.vol_w &&
        y >= g.vol_y && y < g.vol_y + g.vol_h) {
        if (x >= g.vol_mute_x && x < g.vol_mute_x + g.vol_mute_w &&
            y >= g.vol_mute_y && y < g.vol_mute_y + g.vol_mute_h) {
            cc_apply_toggle(cc, CC_MUTE);
        } else if (y >= g.vol_bar_y && y < g.vol_bar_y + g.vol_bar_h) {
            double f = (x - g.vol_bar_x) / g.vol_bar_w;
            if (f < 0) f = 0;
            if (f > 1) f = 1;
            cc_set_volume(cc, (int)(f * 100.0 + 0.5));
        }
        panel_mark_dirty(p);
        return true;
    }
    if (x >= g.mic_x && x < g.mic_x + g.mic_w &&
        y >= g.mic_y && y < g.mic_y + g.mic_h) {
        if (x >= g.mic_mute_x && x < g.mic_mute_x + g.mic_mute_w &&
            y >= g.mic_mute_y && y < g.mic_mute_y + g.mic_mute_h) {
            cc_apply_toggle(cc, CC_MIC_MUTE);
        } else if (y >= g.mic_bar_y && y < g.mic_bar_y + g.mic_bar_h) {
            double f = (x - g.mic_bar_x) / g.mic_bar_w;
            if (f < 0) f = 0;
            if (f > 1) f = 1;
            cc_set_mic_volume(cc, (int)(f * 100.0 + 0.5));
        }
        panel_mark_dirty(p);
        return true;
    }

    /* brightness card */
    if (x >= g.bri_bar_x && x < g.bri_bar_x + g.bri_bar_w &&
        y >= g.bri_bar_y && y < g.bri_bar_y + g.bri_bar_h) {
        double f = (x - g.bri_bar_x) / g.bri_bar_w;
        if (f < 0) f = 0;
        if (f > 1) f = 1;
        int pct = (int)(f * 100.0 + 0.5);
        if (pct < 1) pct = 1;
        cc_set_brightness(cc, pct);
        panel_mark_dirty(p);
        return true;
    }

    /* connections card */
    if (x >= g.conn_x && x < g.conn_x + g.conn_w &&
        y >= g.conn_y && y < g.conn_y + g.conn_h) {
        if (x >= g.wifi_sw_x && x < g.wifi_sw_x + g.wifi_sw_w &&
            y >= g.wifi_sw_y && y < g.wifi_sw_y + g.wifi_sw_h) {
            cc_apply_toggle(cc, CC_WIFI);
        } else if (x >= g.bt_sw_x && x < g.bt_sw_x + g.bt_sw_w &&
                   y >= g.bt_sw_y && y < g.bt_sw_y + g.bt_sw_h) {
            cc_apply_toggle(cc, CC_BT);
        } else {
            int seg = (int)((x - g.conn_x) / g.conn_seg_w);
            if (seg == 1 && cc->shortcut_fn) {
                panel_hide(&cc->panel);
                cc->shortcut_fn(cc->shortcut_ud, "network");
            } else if (seg == 2 && cc->shortcut_fn) {
                panel_hide(&cc->panel);
                cc->shortcut_fn(cc->shortcut_ud, "bluetooth");
            }
        }
        panel_mark_dirty(p);
        return true;
    }

    /* action tiles */
    for (int i = 0; i < CC_TILE_N; i++) {
        if (x >= g.tile_x[i] && x < g.tile_x[i] + g.tile_w &&
            y >= g.tile_y && y < g.tile_y + g.tile_h) {
            switch (i) {
                case 0: {
                    struct wallpaper *wp = wallpaper_instance_get();
                    if (wp) wallpaper_next(wp);
                    break;
                }
                case 1: cc_cycle_wallpaper_dir(cc); break;
                case 2: cc_apply_toggle(cc, CC_BAR_WEA); break;
                case 3: cc_apply_toggle(cc, CC_POWER); break;
                default: break;
            }
            panel_mark_dirty(p);
            return true;
        }
    }

    /* session tiles */
    for (int i = 0; i < CC_PWR_N; i++) {
        if (x >= g.pwr_x[i] && x < g.pwr_x[i] + g.pwr_w &&
            y >= g.pwr_y && y < g.pwr_y + g.pwr_h) {
            cc_power_action(cc, i);
            return true;
        }
    }
    return true;
}

static void cc_motion(struct panel *p, double x, double y)
{
    struct control_center *cc = p->userdata;
    int w = p->logical_w;
    int h = CC_HOVER_NONE;

    /* header gear first */
    {
        double gear_w = 24.0, gear_h = 24.0;
        double gx = w - CC_PAD - gear_w;
        double gy = CC_PAD;
        if (x >= gx && x < gx + gear_w && y >= gy && y < gy + gear_h) {
            h = CC_HOVER_GEAR;
            goto done;
        }
    }

    /* tab bar first */
    {
        double tx[TAB_MAX], tw;
        cc_tab_geom(w, tx, &tw);
        double ty = CC_PAD + CC_TITLE_H + CC_GAP;
        if (y >= ty && y < ty + CC_TAB_H) {
            for (int i = 0; i < TAB_MAX; i++) {
                if (x >= tx[i] && x < tx[i] + tw) { h = CC_HOVER_TAB_BASE + i; break; }
            }
            goto done;
        }
    }

    if (cc->tab == TAB_NOTIF) {
        double top = cc_content_top();
        if (y >= top && y < top + CC_NF_CLEAR_H && x >= w - CC_PAD - CC_NF_CLEAR_W)
            h = CC_HOVER_NF_CLEAR;
        goto done;
    }
    if (cc->tab == TAB_SHORTCUTS) {
        double top = cc_content_top();
        double cw = w - 2 * CC_PAD;
        double tw = (cw - CC_TILE_GAP) / 2.0;
        double th_tile = 74.0, y0 = top + 20;
        for (int i = 0; i < CC_SC_N; i++) {
            int col = i % 2, row = i / 2;
            double bx = CC_PAD + col * (tw + CC_TILE_GAP);
            double by = y0 + row * (th_tile + CC_TILE_GAP);
            if (x >= bx && x < bx + tw && y >= by && y < by + th_tile) {
                h = CC_HOVER_SC_BASE + i; break;
            }
        }
        goto done;
    }
    if (cc->tab == TAB_SETTINGS) {
        if (y < cc_content_top() || y > cc_height(cc)) goto done;
        struct cc_set_geom g;
        cc_set_layout(cc, &g);
        for (int i = 0; i < CC_SET_N; i++) {
            if (cc_set_rows[i].kind == CC_SET_ROW_HEADER) continue;
            if (y >= g.y[i] && y < g.y[i] + g.h[i]) {
                h = CC_HOVER_SET_BASE + i;
                break;
            }
        }
        goto done;
    }
    if (cc->tab == TAB_SCREEN) {
        {
            double top = cc_content_top();
            if (y >= top && y < top + CC_LOCK_H && x >= CC_PAD && x < w - CC_PAD) {
                h = CC_HOVER_LOCK;
                goto done;
            }
        }
        if (cc->niri) {
            double top = cc_content_top() + CC_LOCK_H + CC_GAP;
            double yy = top + 52;
            int nwin = niri_ipc_window_count(cc->niri);
            for (int i = 0; i < nwin; i++) {
                if (yy + 46 > cc_height(cc) - CC_PAD) break;
                if (x >= CC_PAD && x < w - CC_PAD && y >= yy && y < yy + 46 - 8) {
                    h = CC_HOVER_WIN_BASE + i; break;
                }
                yy += 46;
            }
        }
        goto done;
    }

    /* home tab */
    {
        struct cc_geom g;
        cc_layout(w, cc_content_top(), cc_height(cc), &g);
        if (x >= g.band_x && x < g.band_x + g.band_w &&
            y >= g.band_y && y < g.band_y + g.band_h) {
            h = (x < g.band_x + g.band_w / 2.0)
                    ? CC_HOVER_BAND_DARK
                    : CC_HOVER_BAND_AWAKE;
            goto done;
        }
        if (x >= g.vol_x && x < g.vol_x + g.vol_w &&
            y >= g.vol_y && y < g.vol_y + g.vol_h) {
            if (x >= g.vol_mute_x && x < g.vol_mute_x + g.vol_mute_w &&
                y >= g.vol_mute_y && y < g.vol_mute_y + g.vol_mute_h)
                h = CC_HOVER_VOL_MUTE;
            else if (y >= g.vol_bar_y && y < g.vol_bar_y + g.vol_bar_h)
                h = CC_HOVER_VOLUME;
            goto done;
        }
        if (x >= g.mic_x && x < g.mic_x + g.mic_w &&
            y >= g.mic_y && y < g.mic_y + g.mic_h) {
            if (x >= g.mic_mute_x && x < g.mic_mute_x + g.mic_mute_w &&
                y >= g.mic_mute_y && y < g.mic_mute_y + g.mic_mute_h)
                h = CC_HOVER_MIC_MUTE;
            else if (y >= g.mic_bar_y && y < g.mic_bar_y + g.mic_bar_h)
                h = CC_HOVER_MIC;
            goto done;
        }
        if (x >= g.bri_bar_x && x < g.bri_bar_x + g.bri_bar_w &&
            y >= g.bri_bar_y && y < g.bri_bar_y + g.bri_bar_h) {
            h = CC_HOVER_BRIGHTNESS;
            goto done;
        }
        if (x >= g.conn_x && x < g.conn_x + g.conn_w &&
            y >= g.conn_y && y < g.conn_y + g.conn_h) {
            if (x >= g.wifi_sw_x && x < g.wifi_sw_x + g.wifi_sw_w &&
                y >= g.wifi_sw_y && y < g.wifi_sw_y + g.wifi_sw_h)
                h = CC_HOVER_WIFI_SW;
            else if (x >= g.bt_sw_x && x < g.bt_sw_x + g.bt_sw_w &&
                     y >= g.bt_sw_y && y < g.bt_sw_y + g.bt_sw_h)
                h = CC_HOVER_BT_SW;
            else {
                int seg = (int)((x - g.conn_x) / g.conn_seg_w);
                if (seg < 0) seg = 0;
                if (seg > 2) seg = 2;
                h = CC_HOVER_CONN_BASE + seg;
            }
            goto done;
        }
        for (int i = 0; i < CC_TILE_N; i++) {
            if (x >= g.tile_x[i] && x < g.tile_x[i] + g.tile_w &&
                y >= g.tile_y && y < g.tile_y + g.tile_h) {
                h = CC_HOVER_TILE_BASE + i;
                goto done;
            }
        }
        for (int i = 0; i < CC_PWR_N; i++) {
            if (x >= g.pwr_x[i] && x < g.pwr_x[i] + g.pwr_w &&
                y >= g.pwr_y && y < g.pwr_y + g.pwr_h) {
                h = CC_HOVER_POWER_BASE + i;
                goto done;
            }
        }
    }
done:
    if (h != cc->hover) {
        cc->hover = h;
        panel_mark_dirty(p);
    }
}

static bool cc_key(struct panel *p, uint32_t keysym, uint32_t mods)
{
    (void)mods;
    struct control_center *cc = p->userdata;
    if (keysym == XKB_KEY_Escape) {
        panel_hide(p);
        return true;
    }
    if (cc && cc->tab == TAB_SETTINGS) {
        double max = cc_set_max_scroll(cc);
        double step = CC_SET_ROW_H;
        if (keysym == XKB_KEY_Down || keysym == XKB_KEY_j) { cc->set_scroll += step; }
        else if (keysym == XKB_KEY_Up || keysym == XKB_KEY_k) { cc->set_scroll -= step; }
        else if (keysym == XKB_KEY_Page_Down) { cc->set_scroll += cc_set_view_h(cc) - step; }
        else if (keysym == XKB_KEY_Page_Up) { cc->set_scroll -= cc_set_view_h(cc) - step; }
        else if (keysym == XKB_KEY_End) { cc->set_scroll = max; }
        else if (keysym == XKB_KEY_Home) { cc->set_scroll = 0; }
        else return false;
        if (cc->set_scroll < 0) cc->set_scroll = 0;
        if (cc->set_scroll > max) cc->set_scroll = max;
        panel_mark_dirty(p);
        return true;
    }
    return false;
}

static void cc_scroll(struct panel *p, double x, double y, int dir)
{
    (void)x;
    struct control_center *cc = p->userdata;
    if (!cc || cc->tab != TAB_SETTINGS) return;
    if (y < cc_content_top()) return;
    cc->set_scroll += dir * 40.0;
    double max = cc_set_max_scroll(cc);
    if (cc->set_scroll > max) cc->set_scroll = max;
    if (cc->set_scroll < 0) cc->set_scroll = 0;
    panel_mark_dirty(p);
}

struct control_center *control_center_create(struct wayland_ctx *ctx, const struct config **cfg,
                                             struct output *out)
{
    struct control_center *cc = calloc(1, sizeof(*cc));
    if (!cc) return NULL;
    panel_init(&cc->panel, ctx);
    cc->cfg = cfg ? *cfg : NULL;
    cc->fallback_out = out;
    cc->volume = 50;
    cc->mic_volume = 50;
    cc->brightness = 50;
    sysinfo_init(&cc->sys);
    sysinfo_update(&cc->sys);
    cc->hover = CC_HOVER_NONE;
    cc->tab = TAB_HOME;
    cc->start_time = time(NULL);
    panel_set_callbacks(&cc->panel, cc_draw, cc_key, cc_click, cc_motion, cc);
    cc->panel.scroll = cc_scroll;
    if (cc->cfg) {
        cc->bar_weather = cc->cfg->bar.show_weather;
        snprintf(cc->wp_dir, sizeof(cc->wp_dir), "%s", cc->cfg->wallpaper.dir);
        cc->dark = cc->cfg->theme.dark;
        cc->night = cc->cfg->theme.night;
        cc->lock_enabled = cc->cfg->lock.enabled;
    }
    cc_settings_refresh(cc);
    log_info("control center created");
    return cc;
}

void control_center_set_actions(struct control_center *cc, struct session_actions *sa,
                                struct lock_screen *lock)
{
    if (!cc) return;
    cc->sa = sa;
    cc->lock = lock;
}

void control_center_set_notifications(struct control_center *cc, struct notification_store *store)
{
    if (cc) cc->nstore = store;
}

void control_center_set_tab(struct control_center *cc, int tab)
{
    if (!cc) return;
    if (tab < 0 || tab >= TAB_MAX) return;
    cc->tab = tab;
    if (tab == TAB_SETTINGS) cc_settings_refresh(cc);
    if (panel_is_visible(&cc->panel)) panel_mark_dirty(&cc->panel);
}

void control_center_set_niri(struct control_center *cc, struct niri_ipc *niri)
{
    if (cc) cc->niri = niri;
}

void control_center_set_idle(struct control_center *cc, struct idle_manager *idle)
{
    if (cc) cc->idle = idle;
}

static void cc_sync_config_mirrors(struct control_center *cc)
{
    if (!cc || !cc->cfg) return;
    cc->bar_weather = cc->cfg->bar.show_weather;
    snprintf(cc->wp_dir, sizeof(cc->wp_dir), "%s", cc->cfg->wallpaper.dir);
    cc->dark = cc->cfg->theme.dark;
    cc->night = cc->cfg->theme.night;
    cc->lock_enabled = cc->cfg->lock.enabled;
    cc_settings_refresh(cc);
}

void control_center_config_changed(struct control_center *cc)
{
    if (!cc) return;
    cc_sync_config_mirrors(cc);
    if (panel_is_visible(&cc->panel)) panel_mark_dirty(&cc->panel);
}

void control_center_set_shortcut_handler(struct control_center *cc,
                                         void (*fn)(void *userdata, const char *id),
                                         void *userdata)
{
    if (!cc) return;
    cc->shortcut_fn = fn;
    cc->shortcut_ud = userdata;
}

void control_center_destroy(struct control_center *cc)
{
    if (!cc) return;
    if (cc->l_title) g_object_unref(cc->l_title);
    if (cc->l_body) g_object_unref(cc->l_body);
    if (cc->l_small) g_object_unref(cc->l_small);
    if (cc->l_bold) g_object_unref(cc->l_bold);
    panel_fini(&cc->panel);
    free(cc);
}

struct panel *control_center_surface(struct control_center *cc)
{
    return cc ? &cc->panel : NULL;
}

static void cc_prepare_show(struct control_center *cc)
{
    cc_query_state(cc);
    cc_weather_load(cc);
    time_t nowt = time(NULL);
    if (nowt - cc->w_fetched > CC_WEATHER_TTL) {
        cc->w_fetched = nowt;
        cc_weather_refresh();
    }
    if (cc->cfg) {
        cc->bar_weather = cc->cfg->bar.show_weather;
        snprintf(cc->wp_dir, sizeof(cc->wp_dir), "%s", cc->cfg->wallpaper.dir);
        cc->dark = cc->cfg->theme.dark;
        cc->night = cc->cfg->theme.night;
        cc->lock_enabled = cc->cfg->lock.enabled;
        cc_settings_refresh(cc);
    }
    cc->last_ncount = cc->nstore ? cc->nstore->count : 0;
    cc->hover = CC_HOVER_NONE;
}

void control_center_open_tab(struct control_center *cc, struct output *out, int tab)
{
    if (!cc) return;
    if (tab < 0 || tab >= TAB_MAX) tab = TAB_HOME;
    if (panel_is_visible(&cc->panel)) {
        cc->tab = tab;
        if (tab == TAB_SETTINGS) cc_settings_refresh(cc);
        panel_mark_dirty(&cc->panel);
        return;
    }
    cc_prepare_show(cc);
    cc->tab = tab;
    if (tab == TAB_SETTINGS) cc_settings_refresh(cc);
    if (!out) out = cc->panel.out ? cc->panel.out : cc->fallback_out;
    int h = CC_H;
    if (out && out->h > 0 && h > out->h - 24) h = out->h - 24;
    if (!panel_show_at(&cc->panel, out, CC_W, h, PANEL_ANCHOR_TOP_RIGHT))
        log_warn("control center: show failed");
}

void control_center_toggle_proxy(void *userdata)
{
    struct control_center *cc = userdata;
    if (!cc) return;
    if (panel_is_visible(&cc->panel)) {
        panel_hide(&cc->panel);
        return;
    }
    control_center_open_tab(cc, cc->panel.out ? cc->panel.out : cc->fallback_out, TAB_HOME);
}

void control_center_open_settings_proxy(void *userdata)
{
    struct control_center *cc = userdata;
    if (!cc) return;
    control_center_open_tab(cc, cc->panel.out ? cc->panel.out : cc->fallback_out, TAB_SETTINGS);
}

void control_center_tick(struct control_center *cc)
{
    if (!cc) return;
    struct stat st;
    if (stat(CC_WEATHER_CACHE, &st) == 0 && st.st_mtime != cc->w_mtime) {
        cc_weather_load(cc);
        if (panel_is_visible(&cc->panel)) panel_mark_dirty(&cc->panel);
    }
    time_t nowt = time(NULL);
    if (cc->w_fetched == 0 || nowt - cc->w_fetched > CC_WEATHER_TTL) {
        cc->w_fetched = nowt;
        cc_weather_refresh();
    }
    int nc = cc->nstore ? cc->nstore->count : 0;
    if (nc != cc->last_ncount) {
        cc->last_ncount = nc;
        if (panel_is_visible(&cc->panel) && cc->tab == TAB_NOTIF)
            panel_mark_dirty(&cc->panel);
    }
    bool schg = sysinfo_update(&cc->sys);
    if (schg && panel_is_visible(&cc->panel) && cc->tab == TAB_HOME)
        panel_mark_dirty(&cc->panel);
}
