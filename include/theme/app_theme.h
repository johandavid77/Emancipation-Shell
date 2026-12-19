#ifndef EMANCIPATION_APP_THEME_H
#define EMANCIPATION_APP_THEME_H

#include <stdbool.h>

#include "config/config.h"

/* Update `~/.config/gtk-{3,4}.0/settings.ini` so GTK apps (Firefox, Thunar,
 * etc.) follow the shell's dark/light mode. When the GNOME interface schema
 * exists, also update gsettings color-scheme like Kanso Shell does. */
void app_theme_sync(const struct config *cfg);

/* Merge gtk-application-prefer-dark-theme into an arbitrary settings.ini,
 * keeping the rest of the file intact. Exposed for testing. */
bool app_theme_write_gtk_settings(const char *path, bool dark);

#endif /* EMANCIPATION_APP_THEME_H */
