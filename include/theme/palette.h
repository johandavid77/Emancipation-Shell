#ifndef EMANCIPATION_PALETTE_H
#define EMANCIPATION_PALETTE_H

#include <stdbool.h>

#include "config/config.h"

/* Derive the shell palette (background, surfaces and accents) from the colors
 * of `path`, similar to Noctalia / DankMaterialShell dynamic theming. Returns
 * false when the image cannot be read (the caller keeps the current palette). */
bool palette_apply_wallpaper(struct theme_config *th, const char *path, bool dark, bool night);

#endif /* EMANCIPATION_PALETTE_H */
