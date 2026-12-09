#ifndef EMANCIPATION_UTIL_PROC_H
#define EMANCIPATION_UTIL_PROC_H

#include <stdbool.h>
#include <stddef.h>

/* Run `cmd` through /bin/sh and capture its stdout into `out` (NUL
 * terminated, at most out_sz-1 bytes). The child is killed after timeout_ms so
 * a stuck helper can never freeze the shell's event loop. Returns true only
 * when the command finished before the timeout and exited with status 0. */
bool proc_capture(const char *cmd, char *out, size_t out_sz, int timeout_ms);

#endif /* EMANCIPATION_UTIL_PROC_H */
