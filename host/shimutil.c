/* Shim helpers: UTF-16, printf formatting from guest arguments, paths, handles, time.
 * 64-bit version of fgm/host/util.c. */
#include "shim.h"
#include <stdarg.h>
#include <time.h>
#include <ctype.h>
#include <strings.h>
#include <sys/stat.h>
#ifndef _WIN32
#include <dirent.h>
#endif
#ifdef _WIN32
#include <windows.h>
#include <direct.h>
#else
#include <unistd.h>
#endif

__thread uint32_t g_last_error;

size_t gw_len(const gwchar *s) { size_t n = 0; while (s[n]) n++; return n; }

void gw_to_utf8(const gwchar *s, char *out, size_t cap) {
    size_t o = 0;
    while (*s && o + 4 < cap) {
        uint32_t cp = *s++;
        if (cp >= 0xD800 && cp < 0xDC00 && *s >= 0xDC00 && *s < 0xE000) cp = 0x10000 + ((cp - 0xD800) << 10) + (*s++ - 0xDC00);
        if (cp < 0x80) out[o++] = (char)cp;
        else if (cp < 0x800) { out[o++] = (char)(0xC0 | cp >> 6); out[o++] = (char)(0x80 | (cp & 63)); }
        else if (cp < 0x10000) { out[o++] = (char)(0xE0 | cp >> 12); out[o++] = (char)(0x80 | (cp >> 6 & 63)); out[o++] = (char)(0x80 | (cp & 63)); }
        else { out[o++] = (char)(0xF0 | cp >> 18); out[o++] = (char)(0x80 | (cp >> 12 & 63)); out[o++] = (char)(0x80 | (cp >> 6 & 63)); out[o++] = (char)(0x80 | (cp & 63)); }
    }
    if (cap) out[o] = 0;
}

void utf8_to_gw(const char *s, gwchar *out, size_t cap) {
    size_t o = 0;
    const unsigned char *p = (const unsigned char *)s;
    while (*p && o + 2 < cap) {
        uint32_t cp;
        if (*p < 0x80) cp = *p++;
        else if ((*p & 0xE0) == 0xC0 && p[1]) { cp = (*p & 31) << 6 | (p[1] & 63); p += 2; }
        else if ((*p & 0xF0) == 0xE0 && p[1] && p[2]) { cp = (*p & 15) << 12 | (p[1] & 63) << 6 | (p[2] & 63); p += 3; }
        else if ((*p & 0xF8) == 0xF0 && p[1] && p[2] && p[3]) { cp = (*p & 7) << 18 | (p[1] & 63) << 12 | (p[2] & 63) << 6 | (p[3] & 63); p += 4; }
        else cp = *p++;                       /* not UTF-8: take the byte as Latin-1 */
        if (cp >= 0x10000) { cp -= 0x10000; out[o++] = (gwchar)(0xD800 + (cp >> 10)); out[o++] = (gwchar)(0xDC00 + (cp & 0x3ff)); }
        else out[o++] = (gwchar)cp;
    }
    if (cap) out[o] = 0;
}

gwchar *gw_dup_utf8(const char *s) {
    size_t n = strlen(s) + 2;
    gwchar *w = malloc(n * sizeof(gwchar));
    utf8_to_gw(s, w, n);
    return w;
}

/* ---- formatting ----
 * One engine for the narrow and wide printf families. Each conversion is rendered with the
 * host's snprintf using a rebuilt narrow format; %s / %S take guest strings. Every argument is
 * one 8-byte slot (x64). */
typedef struct { char *o; size_t cap, n; } Out;
static void put(Out *w, const char *s, size_t len) {
    for (size_t i = 0; i < len; i++) { if (w->n + 1 < w->cap) w->o[w->n] = s[i]; w->n++; }
}

static int vformat_core(Out *w, const uint32_t *fmt, int wide_default, uint64_t va) {
    while (*fmt) {
        if (*fmt != '%') {
            char u[8]; gwchar one[2] = { (gwchar)*fmt, 0 };
            if (*fmt < 0x80) { u[0] = (char)*fmt; put(w, u, 1); } else { gw_to_utf8(one, u, sizeof u); put(w, u, strlen(u)); }
            fmt++; continue;
        }
        fmt++;
        if (*fmt == '%') { put(w, "%", 1); fmt++; continue; }
        char spec[40]; int si = 0; spec[si++] = '%';
        while (*fmt && strchr("-+ #0", (int)*fmt) && si < 8) spec[si++] = (char)*fmt++;
        if (*fmt == '*') { si += snprintf(spec + si, 12, "%d", (int)M4(va)); va += 8; fmt++; }
        else while (*fmt >= '0' && *fmt <= '9' && si < 16) spec[si++] = (char)*fmt++;
        if (*fmt == '.') {
            spec[si++] = '.'; fmt++;
            if (*fmt == '*') { si += snprintf(spec + si, 12, "%d", (int)M4(va)); va += 8; fmt++; }
            else while (*fmt >= '0' && *fmt <= '9' && si < 24) spec[si++] = (char)*fmt++;
        }
        int big = 0, lmod = 0, hmod = 0;      /* big: 64-bit integer (%I64, %ll, %z, %I) */
        for (;;) {
            if (*fmt == 'l') { lmod++; fmt++; }
            else if (*fmt == 'h') { hmod++; fmt++; }
            else if (*fmt == 'I' && fmt[1] == '6' && fmt[2] == '4') { big = 1; fmt += 3; }
            else if (*fmt == 'I' && fmt[1] == '3' && fmt[2] == '2') { fmt += 3; }
            else if (*fmt == 'I') { big = 1; fmt++; }                   /* %Iu: size_t */
            else if (*fmt == 'z' || *fmt == 't') { big = 1; fmt++; }
            else if (*fmt == 'L' || *fmt == 'w') { if (*fmt == 'w') lmod++; fmt++; }
            else break;
        }
        if (lmod >= 2) big = 1;
        char conv = (char)*fmt;
        if (!conv) break;
        fmt++;
        char buf[512];
        switch (conv) {
        case 'd': case 'i': case 'u': case 'x': case 'X': case 'o':
            if (big) {
                uint64_t v = M8(va); va += 8;
                spec[si++] = 'l'; spec[si++] = 'l'; spec[si++] = conv; spec[si] = 0;
                snprintf(buf, sizeof buf, spec, (unsigned long long)v);
            } else {
                uint32_t v = M4(va); va += 8;
                if (hmod == 1) v = (conv == 'd' || conv == 'i') ? (uint32_t)(int16_t)v : (uint16_t)v;
                if (hmod >= 2) v = (conv == 'd' || conv == 'i') ? (uint32_t)(int8_t)v : (uint8_t)v;
                spec[si++] = conv; spec[si] = 0;
                snprintf(buf, sizeof buf, spec, v);
            }
            put(w, buf, strlen(buf)); break;
        case 'p': { uint64_t v = M8(va); va += 8; snprintf(buf, sizeof buf, "%016llX", (unsigned long long)v); put(w, buf, strlen(buf)); break; }
        case 'e': case 'E': case 'f': case 'g': case 'G': case 'a': case 'A': {
            double v = F8(M8(va)); va += 8;
            spec[si++] = conv; spec[si] = 0;
            snprintf(buf, sizeof buf, spec, v);
            put(w, buf, strlen(buf)); break;
        }
        case 'c': case 'C': {
            uint32_t v = M4(va); va += 8;
            int isw = (conv == 'C') ? !wide_default : wide_default;
            if (lmod) isw = 1;
            if (hmod) isw = 0;
            gwchar one[2] = { (gwchar)(isw ? v & 0xffff : v & 0xff), 0 };
            gw_to_utf8(one, buf, sizeof buf); put(w, buf, strlen(buf)); break;
        }
        case 's': case 'S': case 'Z': {
            uint64_t p = M8(va); va += 8;
            int isw = (conv == 'S') ? !wide_default : wide_default;
            if (lmod) isw = 1;
            if (hmod) isw = 0;
            char *str; char *tmp = 0;
            if (!p) str = "(null)";
            else if (isw) { size_t n = gw_len(GP(p)); tmp = malloc(n * 4 + 4); gw_to_utf8(GP(p), tmp, n * 4 + 4); str = tmp; }
            else str = GP(p);
            spec[si++] = 's'; spec[si] = 0;
            int need = snprintf(0, 0, spec, str);
            char *bigs = malloc((size_t)need + 1);
            snprintf(bigs, (size_t)need + 1, spec, str);
            put(w, bigs, (size_t)need);
            free(bigs); free(tmp); break;
        }
        case 'n': va += 8; break;
        default: put(w, "?", 1); break;
        }
    }
    if (w->cap) w->o[w->n < w->cap ? w->n : w->cap - 1] = 0;
    return (int)w->n;
}

int g_vformat(char *out, size_t cap, const char *fmt, uint64_t va) {
    size_t n = strlen(fmt);
    uint32_t *f = malloc((n + 1) * 4);
    for (size_t i = 0; i <= n; i++) f[i] = (unsigned char)fmt[i];
    Out w = { out, cap, 0 };
    int r = vformat_core(&w, f, 0, va);
    free(f);
    return r;
}

int g_vformat_w(gwchar *out, size_t cap, const gwchar *fmt, uint64_t va) {
    size_t n = gw_len(fmt);
    uint32_t *f = malloc((n + 1) * 4);
    for (size_t i = 0; i <= n; i++) f[i] = fmt[i];
    Out probe = { 0, 0, 0 };
    size_t bcap = (size_t)vformat_core(&probe, f, 1, va) + 1;
    char *tmp = malloc(bcap);
    Out w = { tmp, bcap, 0 };
    vformat_core(&w, f, 1, va);
    free(f);
    gwchar *wide = malloc((strlen(tmp) + 2) * sizeof(gwchar));
    utf8_to_gw(tmp, wide, strlen(tmp) + 2);
    size_t len = gw_len(wide);
    if (cap) {
        size_t cp = len < cap - 1 ? len : cap - 1;
        memcpy(out, wide, cp * sizeof(gwchar)); out[cp] = 0;
    }
    free(wide); free(tmp);
    return (int)len;
}

/* ---- paths ---- */
/* Fast "this file is not there" for the game folder. The game probes thousands of names that do
 * not exist (package lookups, DLC overrides); each failed open costs ~0.6 ms on the Quest's
 * shared storage, enough to push the DLC step after title-screen past the game's ~30 s limit
 * ("Connection Failed"). The game folder never changes while the game runs (every write goes to
 * the user folder, host_write_path), so each folder is listed once and kept. 1 = surely absent. */
typedef struct { char *dir; char **names; int n; int missing; } DirList;
#define NDIRS 8192
static DirList dirs_[NDIRS];
static pthread_mutex_t dirs_mx = PTHREAD_MUTEX_INITIALIZER;
static int cmp_name(const void *a, const void *b) { return strcasecmp(*(char *const *)a, *(char *const *)b); }   /* shared storage ignores case */
int host_game_file_absent(const char *hp) {
#ifdef _WIN32
    (void)hp; return 0;                               /* Windows names ignore case: no cache there */
#else
    size_t gl = strlen(g_game_dir);
    if (!gl || strncmp(hp, g_game_dir, gl) || (hp[gl] != '/' && hp[gl] != '\\')) return 0;
    const char *sl = strrchr(hp, '/'); const char *bs = strrchr(hp, '\\');
    if (bs > sl) sl = bs;
    if (!sl || !sl[1]) return 0;
    size_t dl = (size_t)(sl - hp);
    uint32_t h = 2166136261u; for (size_t i = 0; i < dl; i++) h = (h ^ (uint8_t)tolower((unsigned char)hp[i])) * 16777619u;
    pthread_mutex_lock(&dirs_mx);
    DirList *d = 0;
    for (uint32_t k = 0; k < NDIRS; k++) {
        DirList *e = &dirs_[(h + k) % NDIRS];
        if (!e->dir) {                                    /* list it now */
            e->dir = malloc(dl + 1); memcpy(e->dir, hp, dl); e->dir[dl] = 0;
            DIR *dd = opendir(e->dir);
            if (!dd) e->missing = 1;
            else {
                int cap = 64; e->names = malloc(sizeof(char *) * (size_t)cap);
                struct dirent *de;
                while ((de = readdir(dd))) {
                    if (e->n == cap) { cap *= 2; e->names = realloc(e->names, sizeof(char *) * (size_t)cap); }
                    e->names[e->n++] = strdup(de->d_name);
                }
                closedir(dd);
                qsort(e->names, (size_t)e->n, sizeof(char *), cmp_name);
            }
            d = e; break;
        }
        if (strlen(e->dir) == dl && !strncasecmp(e->dir, hp, dl)) { d = e; break; }
    }
    int absent = 0;
    if (d) {
        if (d->missing) absent = 1;
        else { const char *nm = sl + 1; absent = !bsearch(&nm, d->names, (size_t)d->n, sizeof(char *), cmp_name); }
    }
    pthread_mutex_unlock(&dirs_mx);
    return absent;
#endif
}
int host_mkdirs(const char *hp) {
    char p[1100]; snprintf(p, sizeof p, "%s", hp);
    for (char *q = p + 1; *q; q++) {
        if (*q != '/' && *q != '\\') continue;
        char k = *q; *q = 0;
#ifdef _WIN32
        if (!(q - p == 2 && p[1] == ':')) _mkdir(p);
#else
        mkdir(p, 0775);
#endif
        *q = k;
    }
#ifdef _WIN32
    return _mkdir(p) == 0;
#else
    return mkdir(p, 0775) == 0;
#endif
}

const char *host_user_dir(void) {
    static char dir[1024]; static int done;
    if (!done) {
        done = 1;
        const char *e = getenv("BL2VR_USER_DIR");
        if (e) snprintf(dir, sizeof dir, "%s", e);
#ifdef _WIN32
        else { const char *la = getenv("LOCALAPPDATA"); snprintf(dir, sizeof dir, "%s/bl2vr-port", la ? la : "."); }
#else
        else snprintf(dir, sizeof dir, "%s-User", g_game_dir);   /* never inside the game folder */
#endif
        for (char *q = dir; *q; q++) if (*q == '\\') *q = '/';
        host_mkdirs(dir);
        host_log("user folder (ini files, logs, saves): %s", dir);
    }
    return dir;
}

static const char *ci_strstr(const char *h, const char *n) {
    size_t nl = strlen(n);
    for (; *h; h++) if (!strncasecmp(h, n, nl)) return h;
    return 0;
}

#define GAME_ROOT "C:/BL2VR"
static void overlay(char *out, size_t cap);
static void host_path_raw(const char *g, char *out, size_t cap);
void host_path(const char *g, char *out, size_t cap) { host_path_raw(g, out, cap); overlay(out, cap); }
static void host_path_raw(const char *g, char *out, size_t cap) {
    char tmp[1024];
    size_t n = 0;
    for (; g[n] && n < sizeof tmp - 1; n++) tmp[n] = g[n] == '\\' ? '/' : g[n];
    tmp[n] = 0;
    const char *p = tmp;
    if (!strncmp(p, "//?/", 4)) p += 4;
    /* the per-user folder: ...Documents/My Games/Borderlands 2 VR/... and the profile path the
     * port reports (C:/Users/Player) */
    /* the Oculus runtime DLL (shims_ovr.c): an empty stand-in file in the user folder, so the
     * exe's SearchPathW / CreateFileW find it; its functions are host shims */
    { const char *b = strrchr(p, '/'); b = b ? b + 1 : p;
      if (!strcasecmp(b, "LibOVRRT64_1.dll") && ovr_runtime_on()) {
          snprintf(out, cap, "%s/LibOVRRT64_1.dll", host_user_dir());
          FILE *f = fopen(out, "ab"); if (f) fclose(f);
          return;
      } }
    const char *mg = ci_strstr(p, "/My Games/");
    if (mg) { snprintf(out, cap, "%s/%s", host_user_dir(), mg + 10); return; }
    if (!strncasecmp(p, "C:/Users/Player", 15) && (p[15] == '/' || !p[15])) { snprintf(out, cap, "%s/Profile%s", host_user_dir(), p + 15); return; }
    if (!strncasecmp(p, GAME_ROOT, 8) && (p[8] == '/' || !p[8])) { snprintf(out, cap, "%s%s", g_game_dir, p + 8); return; }
    int has_drive = isalpha((unsigned char)p[0]) && p[1] == ':';
#ifdef _WIN32
    if (has_drive || (p[0] == '/' && p[1] == '/')) { snprintf(out, cap, "%s", p); return; }
#else
    if (has_drive) p += 2;
#endif
    /* relative: to the current directory, which the game keeps at Binaries/Win64 */
    while (p[0] == '.' && p[1] == '/') p += 2;
    snprintf(out, cap, "%s/Binaries/Win64/%s", g_game_dir, p);
}

/* files the game wrote into its own folder live in <user>/Game/... (host_write_path): reads see
 * those first */
static void overlay(char *out, size_t cap) {
    const char *rel = host_game_rel(out);
    if (!rel) return;
    char o[1100]; snprintf(o, sizeof o, "%s/Game%s", host_user_dir(), rel);
    struct stat st;
    if (stat(o, &st) == 0) snprintf(out, cap, "%s", o);
}

void host_path_w(const gwchar *g, char *out, size_t cap) {
    char u[1024]; gw_to_utf8(g, u, sizeof u); host_path(u, out, cap);
}

/* ---- handles ---- */
#define MAXH 16384
static Handle handles[MAXH];
static pthread_mutex_t hmx = PTHREAD_MUTEX_INITIALIZER;

uint64_t handle_new(int type, void *p) {
    pthread_mutex_lock(&hmx);
    for (int i = 1; i < MAXH; i++)
        if (handles[i].type == H_FREE) {
            handles[i].type = type; handles[i].p = p; handles[i].a = handles[i].b = 0;
            pthread_mutex_unlock(&hmx);
            return 0x1000u + (uint64_t)i * 4;
        }
    pthread_mutex_unlock(&hmx);
    host_fatal("out of handles");
    return 0;
}

Handle *handle_get(uint64_t h, int type) {
    if (h < 0x1000u || (h & 3)) return 0;
    uint64_t i = (h - 0x1000u) / 4;
    if (i >= MAXH || handles[i].type == H_FREE) return 0;
    if (type && handles[i].type != type) return 0;
    return &handles[i];
}

void handle_free(uint64_t h) {
    Handle *x = handle_get(h, 0);
    if (x) { x->type = H_FREE; x->p = 0; }
}

static struct timespec t0;
uint64_t host_time_ns(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    if (!t0.tv_sec && !t0.tv_nsec) t0 = t;
    return (uint64_t)(t.tv_sec - t0.tv_sec) * 1000000000ull + (uint64_t)t.tv_nsec - (uint64_t)t0.tv_nsec + 1000000000ull;
}
uint64_t host_wall_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_REALTIME, &t);
    return (uint64_t)t.tv_sec * 1000ull + (uint64_t)t.tv_nsec / 1000000ull;
}
