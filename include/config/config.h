#ifndef EMANCIPATION_CONFIG_H
#define EMANCIPATION_CONFIG_H

#include <stdbool.h>

#define BAR_MAX_MODULES 20
#define BAR_MODULE_NAME 96
#define DOCK_MAX_PINNED 16
#define DOCK_PINNED_NAME 128

struct color_rgba {
    float r;
    float g;
    float b;
    float a;
};

enum bar_section { BAR_START = 0, BAR_CENTER, BAR_END, BAR_SECTIONS };

/* Layout presets shared with Kanso Shell. "isla" groups the system
 * indicators in one capsule, "noctalia" floats the whole bar and
 * "clasico" is the edge-to-edge variant. */
enum bar_design { BAR_DESIGN_CLASSIC = 0, BAR_DESIGN_NOCTALIA, BAR_DESIGN_ISLAND, BAR_DESIGN_MAX };
enum bar_position { BAR_POS_TOP = 0, BAR_POS_BOTTOM, BAR_POS_MAX };

struct bar_config {
    int height;
    bool visible;
    bool show_weather; /* show the weather widget in the bar */
    int padding;  /* horizontal padding at both ends */
    int spacing;  /* gap between widgets */
    char clock_format[64];
    char date_format[64];
    char modules[BAR_SECTIONS][BAR_MAX_MODULES][BAR_MODULE_NAME];
    int n_modules[BAR_SECTIONS];

    /* Kanso Shell compatible appearance/layout knobs. */
    int design;          /* enum bar_design */
    int position;        /* enum bar_position */
    int scale;           /* 80..160, percentage for text and spacing */
    bool autohide;       /* collapse to a thin reveal strip */
    int glass;           /* background opacity, 30..100 */
    int margin;          /* gap from the screen edge, logical px */
    int radius;          /* corner radius, logical px */
    bool show_background;
    bool verbose;        /* show the date next to the clock */
};

/* Palette roles follow Noctalia's material-like naming. */
struct theme_config {
    struct color_rgba background;      /* surface */
    struct color_rgba panel_background; /* overlay panels: niri-like neutral */
    struct color_rgba foreground;      /* on_surface */
    struct color_rgba primary;
    struct color_rgba on_primary;
    struct color_rgba secondary;
    struct color_rgba on_secondary;
    struct color_rgba error;
    struct color_rgba on_error;
    struct color_rgba surface_variant;
    struct color_rgba on_surface_variant;
    bool dark;   /* true = dark palette, false = light palette */
    bool night;  /* night-light: warm-shift the resolved palette */
    bool dynamic; /* derive the palette from the current wallpaper image */
};

struct font_config {
    char family[256];
    int size;
};

enum wp_fill_mode {
    WP_FILL_CROP,
    WP_FILL_FIT,
    WP_FILL_STRETCH,
    WP_FILL_CENTER,
    WP_FILL_REPEAT,
    WP_FILL_SPAN,
    WP_FILL_MAX
};

struct wallpaper_config {
    char path[512];
    char dir[512];
    enum wp_fill_mode fill;
    bool enabled;
    int interval; /* minutes, 0 = disabled */
    bool randomize;
    int transition; /* crossfade duration in ms, 0 = instant */
};

struct idle_config {
    bool enabled;
    int lock_timeout;       /* seconds of inactivity before locking, 0 = never */
    int screen_off_timeout; /* seconds before turning monitors off, 0 = never */
};

/* Master switch for the screen lock. When disabled, locking is refused from
 * every path (idle timer, manual lock, shortcuts, control center). */
struct lock_config {
    bool enabled;
};

struct dock_config {
    bool enabled;
    bool autohide;
    int height;     /* total dock bar height (icon + padding) */
    int icon_size;  /* icon edge, logical px */
    char pinned[DOCK_MAX_PINNED][DOCK_PINNED_NAME]; /* desktop entry ids */
    int n_pinned;
};

struct widgets_config {
    bool enabled;
    bool clock;     /* big clock on the desktop */
    bool sysmon;    /* CPU/RAM monitor on the desktop */
    int position;   /* 0 = top-left, 1 = top-right */
    int width;      /* widget card width */
};

struct config {
    struct bar_config bar;
    struct theme_config theme;
    struct font_config font;
    struct wallpaper_config wallpaper;
    struct idle_config idle;
    struct lock_config lock;
    struct dock_config dock;
    struct widgets_config widgets;
};

void config_defaults(struct config *cfg);
bool config_equal(const struct config *a, const struct config *b);
/* Persist bar.show_weather to the config file (atomic replace, hot-reloaded). */
bool config_write_bar_show_weather(bool on);
/* Persist wallpaper.dir to the config file (atomic replace, hot-reloaded). */
bool config_write_wallpaper_dir(const char *dir);
/* Persist wallpaper.path to the config file (atomic replace, hot-reloaded). */
bool config_write_wallpaper_path(const char *path);
/* Persist the wallpaper master switch (atomic replace, hot-reloaded). */
bool config_write_wallpaper_enabled(bool on);
bool config_write_wallpaper_fill(const char *fill);
bool config_write_wallpaper_interval(int minutes);
bool config_write_wallpaper_randomize(bool on);
/* Persist the screen-lock master switch (atomic replace, hot-reloaded). */
bool config_write_lock_enabled(bool on);
bool config_write_idle_lock_timeout(int seconds);
bool config_write_idle_screen_off_timeout(int seconds);
bool config_write_idle_enabled(bool on);
/* Persist dock / desktop widgets visibility. */
bool config_write_dock_enabled(bool on);
bool config_write_dock_autohide(bool on);
bool config_write_dock_height(int height);
bool config_write_dock_icon_size(int px);
/* Persist the dock pinned-app list (rewrites the single-line TOML array). */
bool config_write_dock_pinned(const char *const *ids, int n);
bool config_write_widgets_enabled(bool on);
bool config_write_widgets_clock(bool on);
bool config_write_widgets_sysmon(bool on);
bool config_write_wallpaper_transition(int ms);
/* Persist the theme dark/night/dynamic variant (atomic replace, hot-reloaded). */
bool config_write_theme_dark(bool on);
bool config_write_theme_night(bool on);
bool config_write_theme_dynamic(bool on);
/* Persist bar geometry/visibility and font (atomic replace, hot-reloaded). */
bool config_write_bar_height(int height);
bool config_write_bar_visible(bool on);
bool config_write_bar_padding(int padding);
bool config_write_bar_spacing(int spacing);
/* Kanso-style layout/appearance knobs. */
bool config_write_bar_design(const char *design);
bool config_write_bar_position(const char *position);
bool config_write_bar_scale(int percent);
bool config_write_bar_autohide(bool on);
bool config_write_bar_glass(int percent);
bool config_write_bar_margin(int margin);
bool config_write_bar_radius(int radius);
bool config_write_bar_show_background(bool on);
bool config_write_bar_verbose(bool on);
/* Rebuild the module list for a design (Clasico/Noctalia/Isla). */
void bar_apply_design_defaults(struct config *cfg, int design);
const char *bar_design_to_str(int design);
int bar_design_from_str(const char *s);
const char *bar_position_to_str(int position);
int bar_position_from_str(const char *s);
bool config_write_font_family(const char *family);
bool config_write_font_size(double size);
/* Overwrite the palette roles with the builtin dark or light palette. */
void theme_apply_palette(struct theme_config *th, bool dark);
/* Warm-shift an already resolved palette (night light). */
void theme_apply_night(struct theme_config *th);
/* "#rrggbb" or "#rrggbbaa" */
bool color_from_hex(const char *hex, struct color_rgba *out);
const char *wp_fill_to_str(enum wp_fill_mode m);
enum wp_fill_mode wp_fill_from_str(const char *s);

#endif /* EMANCIPATION_CONFIG_H */
