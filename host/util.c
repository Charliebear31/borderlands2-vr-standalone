/* Logging, fatal stops, and the game-folder write guard. */
#include "host.h"
#include <stdarg.h>
#include <string.h>
#include <strings.h>

void host_fatal(const char *fmt, ...) {
    va_list ap; va_start(ap, fmt);
    fprintf(stderr, "FATAL: "); vfprintf(stderr, fmt, ap); fprintf(stderr, "\n");
    va_end(ap); fflush(stderr);
    exit(1);
}

void host_log(const char *fmt, ...) {
    va_list ap; va_start(ap, fmt);
    vfprintf(stderr, fmt, ap); fprintf(stderr, "\n");
    va_end(ap); fflush(stderr);
}

/* the part of hp below the game folder ("/Temp/x"), or 0 when hp is not in it */
const char *host_game_rel(const char *hp) {
    size_t n = strlen(g_game_dir);
    if (!n || strlen(hp) < n) return 0;
    for (size_t i = 0; i < n; i++) {
        char a = hp[i] == '\\' ? '/' : hp[i], b = g_game_dir[i] == '\\' ? '/' : g_game_dir[i];
        if (a != b && !(a >= 'A' && a <= 'Z' && a + 32 == b) && !(b >= 'A' && b <= 'Z' && b + 32 == a)) return 0;
    }
    return hp[n] == '/' || hp[n] == '\\' || !hp[n] ? hp + n : 0;
}

const char *host_user_dir(void);
int host_mkdirs(const char *hp);
/* The game writes into its own folder (Temp, logs, shader caches, ini copies). Those writes go
 * to the port's user folder under Game/ with the same relative path (host_path reads them back
 * from there first), so the copied game files are never changed. Every file write/create/
 * delete/rename shim calls this with its host path buffer. */
void host_write_path(char *hp, size_t cap) {
    const char *rel = host_game_rel(hp);
    if (rel) {
        char r[1100]; snprintf(r, sizeof r, "%s", rel);
        snprintf(hp, cap, "%s/Game%s", host_user_dir(), r);
        char dir[1100]; snprintf(dir, sizeof dir, "%s", hp);
        char *s = strrchr(dir, '/'); if (s) { *s = 0; host_mkdirs(dir); }
    }
    host_check_write(hp);
}

/* PC test build: the user's game folder is read-only for the port (fgm once overwrote a save
 * there). Final guard after host_write_path. */
void host_check_write(const char *hp) {
#ifdef _WIN32
    size_t n = strlen(g_game_dir);
    char a[1100], b[1100];
    snprintf(a, sizeof a, "%s", hp); snprintf(b, sizeof b, "%s", g_game_dir);
    for (char *p = a; *p; p++) if (*p == '\\') *p = '/';
    for (char *p = b; *p; p++) if (*p == '\\') *p = '/';
    if (n && !strncasecmp(a, b, n) && (a[n] == '/' || !a[n]))
        host_fatal("refusing to write into the game folder: %s", hp);
#else
    (void)hp;
#endif
}
