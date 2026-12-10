/* steam_api64.dll (Steamworks SDK ~1.25: SteamUser016, SteamFriends013, SteamUtils005,
 * STEAMAPPS005, STEAMREMOTESTORAGE008, STEAMUSERSTATS011): an offline stand-in, since the Quest
 * has no Steam. The game refuses to start when SteamAPI_Init fails ("Steam must be running").
 * Each interface getter returns a host object: [vtable] -> stub per slot. Slots with no
 * implementation stop the run with "<interface>!slot N", so only methods the game really
 * calls get written. Member calls: this in RCX, then RDX, R8, R9, stack; a returned CSteamID
 * (a class) goes through a hidden pointer in RDX, returned in RAX. */
#include "shim.h"

#define NSLOT 80
#define APPID 991260u                           /* Borderlands 2 VR */
#define STEAMID 0x0110000100000001ull           /* individual account, public universe */

typedef struct { const char *name; Shim fn[NSLOT]; uint64_t obj; } Iface;

static uint64_t iface_obj(Iface *f) {
    if (!f->obj) {
        uint64_t *vt = calloc(NSLOT, 8);
        for (int i = 0; i < NSLOT; i++) {
            char n[64]; snprintf(n, sizeof n, "slot %d", i);
            vt[i] = stub_new(f->name, strdup(n), f->fn[i]);
        }
        uint64_t *o = calloc(4, 8); o[0] = GA(vt);
        f->obj = GA(o);
    }
    return f->obj;
}

static void ret_steamid(Cpu *c, uint64_t id) { M8(RDX) = id; RET(RDX); }

/* ---- ISteamUser016 ---- */
static void u_GetHSteamUser(Cpu *c) { RET(1); }
static void u_BLoggedOn(Cpu *c) { RET(1); }        /* saying 0 did not stop "Connection Failed" */
static void u_GetSteamID(Cpu *c) { ret_steamid(c, STEAMID); }
static void u_GetUserDataFolder(Cpu *c) { RET(0); }
static void u_StartStopVoice(Cpu *c) { RET_VOID(); }
static void u_GetAvailableVoice(Cpu *c) { if (ARG(1)) M4(ARG(1)) = 0; if (ARG(2)) M4(ARG(2)) = 0; RET(2); }   /* k_EVoiceResultNotRecording */
static void u_UserHasLicenseForApp(Cpu *c) { RET(0); }                       /* k_EUserHasLicenseResultHasLicense */
static void u_BIsBehindNAT(Cpu *c) { RET(0); }
static Iface user = { "ISteamUser016", { [0] = u_GetHSteamUser, [1] = u_BLoggedOn, [2] = u_GetSteamID,
    [6] = u_GetUserDataFolder, [7] = u_StartStopVoice, [8] = u_StartStopVoice, [9] = u_GetAvailableVoice,
    [17] = u_UserHasLicenseForApp, [18] = u_BIsBehindNAT } };

/* ---- ISteamUtils005 ---- */
static void t_zero(Cpu *c) { RET(0); }
static void t_void(Cpu *c) { RET_VOID(); }
static void t_GetConnectedUniverse(Cpu *c) { RET(1); }
static void t_GetServerRealTime(Cpu *c) { RET((uint32_t)(host_wall_ms() / 1000)); }
static void t_GetIPCountry(Cpu *c) { static const char us[] = "US"; RET(GA(us)); }
static void t_GetCurrentBatteryPower(Cpu *c) { RET(255); }
static void t_GetAppID(Cpu *c) { RET(APPID); }
/* IsAPICallCompleted(call, bool *failed): no call ever completes */
static void t_IsAPICallCompleted(Cpu *c) { if (ARG(2)) M1(ARG(2)) = 1; RET(0); }
static Iface utils = { "ISteamUtils005", { [0] = t_zero, [1] = t_zero, [2] = t_GetConnectedUniverse,
    [3] = t_GetServerRealTime, [4] = t_GetIPCountry, [8] = t_GetCurrentBatteryPower, [9] = t_GetAppID,
    [10] = t_void, [11] = t_IsAPICallCompleted, [14] = t_void, [16] = t_void, [17] = t_zero, [18] = t_zero } };

/* ---- ISteamApps005: the DLC on disk (the user's own install) counts as owned ---- */
static void a_one(Cpu *c) { RET(1); }
static void a_lang(Cpu *c) { static const char en[] = "english"; RET(GA(en)); }
static Iface apps = { "ISteamApps005", { [0] = a_one, [1] = t_zero, [2] = t_zero, [3] = t_zero,
    [4] = a_lang, [5] = a_lang, [6] = a_one, [7] = a_one, [8] = t_zero, [9] = t_zero, [10] = t_zero } };

/* ---- ISteamFriends013 ---- */
static void f_GetPersonaName(Cpu *c) { static const char n[] = "Player"; RET(GA(n)); }
static void f_GetPersonaState(Cpu *c) { RET(1); }                           /* online */
/* no friends, no clans; overlays do nothing; rich presence accepted. Slots (SDK ~1.23): 11 GetClanCount,
 * 17 GetFriendCountFromSource, 20 SetInGameVoiceSpeaking, 21-26 ActivateGameOverlay*, SetPlayedWith,
 * 27-29 Get*FriendAvatar, 30 RequestUserInformation, 35 GetUserRestrictions, 36 SetRichPresence,
 * 37 ClearRichPresence, 38 GetFriendRichPresence, 39 GetFriendRichPresenceKeyCount, 43 GetCoplayFriendCount */
static void f_one(Cpu *c) { RET(1); }
static void f_empty(Cpu *c) { static const char e[] = ""; RET(GA(e)); }
static Iface friends = { "ISteamFriends013", { [0] = f_GetPersonaName, [1] = t_void, [2] = f_GetPersonaState,
    [3] = t_zero, [11] = t_zero, [17] = t_zero, [20] = t_void, [21] = t_void, [22] = t_void, [23] = t_void,
    [24] = t_void, [25] = t_void, [26] = t_void, [27] = t_zero, [28] = t_zero, [29] = t_zero, [30] = t_zero,
    [35] = t_zero, [36] = f_one, [37] = t_void, [38] = f_empty, [39] = t_zero, [43] = t_zero } };

/* ---- not written yet: every slot stops with its number ---- */
/* ---- ISteamRemoteStorage008: Steam Cloud off and empty, so saves stay in the local profile ----
 * 0 FileWrite 1 FileRead 2 FileForget 3 FileDelete 4 FileShare 5 SetSyncPlatforms 6-9 write
 * streams 10 FileExists 11 FilePersisted 12 GetFileSize 13 GetFileTimestamp 14 GetSyncPlatforms
 * 15 GetFileCount 16 GetFileNameAndSize 17 GetQuota 18 IsCloudEnabledForAccount
 * 19 IsCloudEnabledForApp 20 SetCloudEnabledForApp */
static void rs_false(Cpu *c) { RET(0); }
static void rs_GetFileNameAndSize(Cpu *c) { if (ARG(2)) M4(ARG(2)) = 0; RET(0); }
static void rs_GetQuota(Cpu *c) {
    if (ARG(1)) M4(ARG(1)) = 100u << 20;
    if (ARG(2)) M4(ARG(2)) = 100u << 20;
    RET(1);
}
static void rs_SetCloudEnabledForApp(Cpu *c) { RET_VOID(); }
static Iface storage = { "ISteamRemoteStorage008", { [0] = rs_false, [1] = rs_false, [2] = rs_false, [3] = rs_false,
    [10] = rs_false, [11] = rs_false, [12] = rs_false, [13] = rs_false, [15] = rs_false,
    [16] = rs_GetFileNameAndSize, [17] = rs_GetQuota, [18] = rs_false, [19] = rs_false,
    [20] = rs_SetCloudEnabledForApp } };
/* ---- callbacks: the game registers CCallbackBase objects { vtable, uint8 flags, int id at +12 };
 * events queued by the stand-in are delivered from SteamAPI_RunCallbacks on the game's thread.
 * Slot 0 is called as Run(param, bIOFailure, hCall): MSVC puts the overloads in reverse order,
 * and if slot 0 is the one-argument Run the extra arguments are ignored. */
#define NCB 256
static struct { uint64_t obj; int id; } cbs[NCB];
static int ncbs;
static struct { int id; uint8_t data[64]; } events[64];
static int nevents;
static pthread_mutex_t cb_mx = PTHREAD_MUTEX_INITIALIZER;
static void post_event(int id, const void *data, size_t n) {
    pthread_mutex_lock(&cb_mx);
    if (nevents < 64) { events[nevents].id = id; memcpy(events[nevents].data, data, n < 64 ? n : 64); nevents++; }
    pthread_mutex_unlock(&cb_mx);
}

/* ---- ISteamUserStats011: stats and achievements live in memory (all zero / locked at start)
 * 0 RequestCurrentStats 1-2 GetStat 3-4 SetStat 5 UpdateAvgRateStat 6 GetAchievement
 * 7 SetAchievement 8 ClearAchievement 9 GetAchievementAndUnlockTime 10 StoreStats
 * 11 GetAchievementIcon 12 GetAchievementDisplayAttribute 13 IndicateAchievementProgress
 * 14 RequestUserStats 15-16 GetUserStat 17 GetUserAchievement 18 GetUserAchievementAndUnlockTime
 * 19 ResetAllStats 31 GetNumberOfCurrentPlayers */
#define NSTAT 512
static struct { char name[64]; uint32_t v; } stat_tab[NSTAT];
static int nstat;
static uint32_t *stat_slot(const char *n) {
    for (int i = 0; i < nstat; i++) if (!strcmp(stat_tab[i].name, n)) return &stat_tab[i].v;
    if (nstat == NSTAT) return 0;
    snprintf(stat_tab[nstat].name, 64, "%s", n);
    return &stat_tab[nstat++].v;
}
static void us_RequestCurrentStats(Cpu *c) {
    struct { uint64_t game; int32_t result, pad; uint64_t user; } e = { APPID, 1, 0, STEAMID };   /* UserStatsReceived_t */
    post_event(1101, &e, sizeof e);
    RET(1);
}
/* stats are 32-bit (int32 or float bits): Get/Set of either overload move the same 4 bytes */
static void us_GetStat(Cpu *c) { uint32_t *s = stat_slot((const char *)GP(ARG(1))); if (ARG(2)) M4(ARG(2)) = s ? *s : 0; RET(1); }
static void us_SetStat(Cpu *c) { uint32_t *s = stat_slot((const char *)GP(ARG(1))); if (s) *s = (uint32_t)ARG(2); RET(1); }
static void us_SetStatF(Cpu *c) { uint32_t *s = stat_slot((const char *)GP(ARG(1))); if (s) *s = R4(0x1200 + 0x40 * 2); RET(1); }
static void us_GetAchievement(Cpu *c) {
    char n[80]; snprintf(n, sizeof n, "ach:%s", (const char *)GP(ARG(1)));
    uint32_t *s = stat_slot(n); if (ARG(2)) M1(ARG(2)) = s && *s; RET(1);
}
static void us_SetAchievement(Cpu *c) {
    char n[80]; snprintf(n, sizeof n, "ach:%s", (const char *)GP(ARG(1)));
    uint32_t *s = stat_slot(n); if (s) *s = 1; RET(1);
}
static void us_ClearAchievement(Cpu *c) {
    char n[80]; snprintf(n, sizeof n, "ach:%s", (const char *)GP(ARG(1)));
    uint32_t *s = stat_slot(n); if (s) *s = 0; RET(1);
}
static void us_GetAchievementAndUnlockTime(Cpu *c) {
    char n[80]; snprintf(n, sizeof n, "ach:%s", (const char *)GP(ARG(1)));
    uint32_t *s = stat_slot(n); if (ARG(2)) M1(ARG(2)) = s && *s; if (ARG(3)) M4(ARG(3)) = 0; RET(1);
}
static void us_StoreStats(Cpu *c) {
    struct { uint64_t game; int32_t result, pad; } e = { APPID, 1, 0 };                              /* UserStatsStored_t */
    post_event(1102, &e, sizeof e);
    RET(1);
}
static void us_GetAchievementDisplayAttribute(Cpu *c) { static const char e[] = ""; RET(GA(e)); }
static void us_UserStat(Cpu *c) { if (ARG(3)) M4(ARG(3)) = 0; RET(0); }   /* other users: unknown */
static void us_UserAch(Cpu *c) { if (ARG(3)) M1(ARG(3)) = 0; RET(0); }
static Iface stats = { "ISteamUserStats011", { [0] = us_RequestCurrentStats, [1] = us_GetStat, [2] = us_GetStat,
    [3] = us_SetStatF, [4] = us_SetStat, [5] = a_one, [6] = us_GetAchievement, [7] = us_SetAchievement,
    [8] = us_ClearAchievement, [9] = us_GetAchievementAndUnlockTime, [10] = us_StoreStats, [11] = t_zero,
    [12] = us_GetAchievementDisplayAttribute, [13] = a_one, [14] = t_zero, [15] = us_UserStat, [16] = us_UserStat,
    [17] = us_UserAch, [18] = us_UserAch, [19] = a_one, [31] = t_zero } };
/* ISteamScreenshots001: 0 WriteScreenshot 1 AddScreenshotToLibrary 2 TriggerScreenshot
 * 3 HookScreenshots 4 SetLocation 5 TagUser (handles 0 = invalid, the game shoots nothing) */
static Iface screenshots = { "ISteamScreenshots001", { [0] = t_zero, [1] = t_zero, [2] = t_void, [3] = t_void,
    [4] = t_zero, [5] = t_zero } };
/* ISteamNetworking005 (offline, no peers): 0 SendP2PPacket 1 IsP2PPacketAvailable 2 ReadP2PPacket
 * 3 AcceptP2PSessionWithUser 4 CloseP2PSessionWithUser 5 CloseP2PChannelWithUser
 * 6 GetP2PSessionState 7 AllowP2PPacketRelay */
static void n_avail(Cpu *c) { if (ARG(1)) M4(ARG(1)) = 0; RET(0); }
static Iface networking = { "ISteamNetworking005", { [0] = t_zero, [1] = n_avail, [2] = t_zero, [3] = t_zero,
    [4] = a_one, [5] = a_one, [6] = t_zero, [7] = a_one } };
static Iface matchmaking = { "ISteamMatchmaking009" };

#define SS(name) static void shim_STEAM_API64_##name(Cpu *c)
#define ES(name) { "STEAM_API64", #name, shim_STEAM_API64_##name }
SS(SteamAPI_Init) { host_log("SteamAPI_Init: offline stand-in, app %u", APPID); RET(1); }
SS(SteamAPI_Shutdown) { RET_VOID(); }
SS(SteamAPI_RunCallbacks) {
    for (;;) {
        pthread_mutex_lock(&cb_mx);
        if (!nevents) { pthread_mutex_unlock(&cb_mx); break; }
        int id = events[0].id; uint8_t data[64]; memcpy(data, events[0].data, 64);
        memmove(&events[0], &events[1], sizeof events[0] * (size_t)--nevents);
        uint64_t targets[NCB]; int nt = 0;
        for (int i = 0; i < ncbs; i++) if (cbs[i].id == id) targets[nt++] = cbs[i].obj;
        pthread_mutex_unlock(&cb_mx);
        uint64_t *param = malloc(64); memcpy(param, data, 64);
        for (int i = 0; i < nt; i++) guest_call(c, M8(M8(targets[i])), 4, targets[i], GA(param), (uint64_t)0, (uint64_t)0);
        free(param);
    }
    RET_VOID();
}
SS(SteamAPI_RegisterCallback) {                      /* (CCallbackBase *, int id) */
    { static int n; if (n++ < 60) host_log("steam: callback %d registered (obj %llx)", (int)ARG(1), (unsigned long long)ARG(0)); }
    pthread_mutex_lock(&cb_mx);
    if (ncbs < NCB) { cbs[ncbs].obj = ARG(0); cbs[ncbs].id = (int)ARG(1); ncbs++; }
    M1(ARG(0) + 8) |= 1;                              /* k_ECallbackFlagsRegistered */
    M4(ARG(0) + 12) = (uint32_t)ARG(1);
    pthread_mutex_unlock(&cb_mx);
    /* real Steam reports SteamServersConnected_t (101) once logged on; online code waits for it */
    if ((int)ARG(1) == 101) { uint8_t z[4] = { 0 }; post_event(101, z, sizeof z); }
    RET_VOID();
}
SS(SteamAPI_UnregisterCallback) {
    pthread_mutex_lock(&cb_mx);
    for (int i = 0; i < ncbs; i++) if (cbs[i].obj == ARG(0)) { cbs[i] = cbs[--ncbs]; i--; }
    M1(ARG(0) + 8) &= (uint8_t)~1;
    pthread_mutex_unlock(&cb_mx);
    RET_VOID();
}
SS(SteamAPI_RegisterCallResult) { { static int n; if (n++ < 20) host_log("steam: call result %llx registered", (unsigned long long)ARG(1)); } RET_VOID(); }
SS(SteamAPI_UnregisterCallResult) { RET_VOID(); }
SS(SteamAPI_SetMiniDumpComment) { RET_VOID(); }
SS(SteamAPI_WriteMiniDump) { RET_VOID(); }
SS(SteamGameServer_Shutdown) { RET_VOID(); }
SS(SteamGameServer) { RET(0); }                      /* not a server */
SS(SteamUser) { RET(iface_obj(&user)); }
SS(SteamUtils) { RET(iface_obj(&utils)); }
SS(SteamApps) { RET(iface_obj(&apps)); }
SS(SteamFriends) { RET(iface_obj(&friends)); }
SS(SteamRemoteStorage) { RET(iface_obj(&storage)); }
SS(SteamUserStats) { RET(iface_obj(&stats)); }
SS(SteamScreenshots) { RET(iface_obj(&screenshots)); }
SS(SteamNetworking) { RET(iface_obj(&networking)); }
SS(SteamMatchmaking) { RET(iface_obj(&matchmaking)); }

const ShimEnt shims_steam[] = {
    ES(SteamAPI_Init), ES(SteamAPI_Shutdown), ES(SteamAPI_RunCallbacks), ES(SteamAPI_RegisterCallback),
    ES(SteamAPI_UnregisterCallback), ES(SteamAPI_RegisterCallResult), ES(SteamAPI_UnregisterCallResult),
    ES(SteamAPI_SetMiniDumpComment), ES(SteamAPI_WriteMiniDump), ES(SteamGameServer_Shutdown), ES(SteamGameServer),
    ES(SteamUser), ES(SteamUtils), ES(SteamApps), ES(SteamFriends), ES(SteamRemoteStorage), ES(SteamUserStats),
    ES(SteamScreenshots), ES(SteamNetworking), ES(SteamMatchmaking),
    { 0, 0, 0 }
};
