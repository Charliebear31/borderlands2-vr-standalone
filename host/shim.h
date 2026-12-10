/* Helpers shared by the import shim files. 64-bit version of fgm/host/shim.h. */
#pragma once
#include "host.h"
#include <string.h>
#include <pthread.h>

/* ---- strings: guest wide strings are UTF-16 (wchar_t is 4 bytes on Android) ---- */
typedef uint16_t gwchar;
size_t gw_len(const gwchar *s);
void gw_to_utf8(const gwchar *s, char *out, size_t cap);
void utf8_to_gw(const char *s, gwchar *out, size_t cap);       /* cap in characters, always terminated */
gwchar *gw_dup_utf8(const char *s);                             /* malloc'd */

/* ---- printf family with arguments read from guest memory ----
 * va = address of the first variadic argument; on x64 every argument takes an 8-byte slot
 * (MSVC va_list is a plain pointer into those slots). Returns the full length. */
int g_vformat(char *out, size_t cap, const char *fmt, uint64_t va);
int g_vformat_w(gwchar *out, size_t cap, const gwchar *fmt, uint64_t va);

/* ---- paths: a Windows path from the game -> a host path ----
 * The game believes it is installed at C:\BL2VR (GetModuleFileName says
 * C:\BL2VR\Binaries\Win64\Borderlands2VR.exe); that maps to g_game_dir. Its per-user folder
 * (Documents\My Games\Borderlands 2 VR: ini files, logs, saves) maps to the port's own user
 * folder (PC: %LOCALAPPDATA%\bl2vr-port, never the game folder). */
void host_path(const char *guest_path, char *out, size_t cap);
void host_path_w(const gwchar *guest_path, char *out, size_t cap);
const char *host_user_dir(void);              /* the port's per-user folder (created) */
int host_mkdirs(const char *hp);              /* creates the folder and its parents */
int host_game_file_absent(const char *hp);    /* 1 = surely not in the (unchanging) game folder */

/* ---- handles (HANDLE values the game sees) ---- */
enum { H_FREE, H_FILE, H_EVENT, H_MUTEX, H_SEM, H_THREAD, H_FIND, H_MAPPING, H_HEAP, H_PROCESS, H_MISC };
typedef struct Handle {
    int type;
    void *p;                 /* FILE*, or the object */
    uint64_t a, b;
} Handle;
uint64_t handle_new(int type, void *p);
Handle *handle_get(uint64_t h, int type);    /* 0 if not that type (type 0 = any) */
void handle_free(uint64_t h);

/* ---- time (one place, so a fixed clock can be swapped in for recorded test runs) ---- */
uint64_t host_time_ns(void);                 /* monotonic, starts near 1 s */
uint64_t host_wall_ms(void);                 /* since 1970 */

extern __thread uint32_t g_last_error;
