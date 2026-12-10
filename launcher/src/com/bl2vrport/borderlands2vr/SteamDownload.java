package com.bl2vrport.borderlands2vr;

import android.content.Context;
import android.graphics.Bitmap;
import android.graphics.Color;
import android.os.PowerManager;
import android.os.StatFs;

import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.nio.charset.StandardCharsets;
import java.util.List;
import java.util.concurrent.TimeUnit;

import in.dragonbra.javasteam.depotdownloader.DepotDownloader;
import in.dragonbra.javasteam.depotdownloader.IDownloadListener;
import in.dragonbra.javasteam.depotdownloader.data.AppItem;
import in.dragonbra.javasteam.depotdownloader.data.DownloadItem;
import in.dragonbra.javasteam.enums.EResult;
import in.dragonbra.javasteam.steam.authentication.AuthPollResult;
import in.dragonbra.javasteam.steam.authentication.AuthSessionDetails;
import in.dragonbra.javasteam.steam.authentication.QrAuthSession;
import in.dragonbra.javasteam.steam.authentication.SteamAuthentication;
import in.dragonbra.javasteam.steam.handlers.steamapps.License;
import in.dragonbra.javasteam.steam.handlers.steamapps.callback.LicenseListCallback;
import in.dragonbra.javasteam.steam.handlers.steamuser.LogOnDetails;
import in.dragonbra.javasteam.steam.handlers.steamuser.SteamUser;
import in.dragonbra.javasteam.steam.handlers.steamuser.callback.LoggedOffCallback;
import in.dragonbra.javasteam.steam.handlers.steamuser.callback.LoggedOnCallback;
import in.dragonbra.javasteam.steam.steamclient.SteamClient;
import in.dragonbra.javasteam.steam.steamclient.callbackmgr.CallbackManager;
import in.dragonbra.javasteam.steam.steamclient.callbacks.ConnectedCallback;
import in.dragonbra.javasteam.steam.steamclient.callbacks.DisconnectedCallback;
import in.dragonbra.javasteam.steam.steamclient.configuration.SteamConfiguration;
import io.nayuki.qrcodegen.QrCode;
import okhttp3.OkHttpClient;

/**
 * "Download from Steam": signs in to the player's own Steam account with a QR code (scanned and
 * approved in the Steam phone app, so no password is typed here) and downloads Borderlands 2 VR
 * (app 991260, Windows 64-bit, English) from Steam into GAME_DIR, with JavaSteam's depot
 * downloader. The account must own the game. The sign-in is kept as a Steam refresh token in the
 * app's private storage (files/steam-login.txt), so it needs no new scan; "Sign out" deletes it.
 * One download at a time; it lives here (not in the activity) so it survives the window closing.
 */
public final class SteamDownload implements IDownloadListener {
    public static final int APP_ID = 991260;
    public static final long NEEDED_BYTES = 11_600_000_000L;     // 10.8 GB of game + some room

    public enum State { IDLE, CONNECTING, SHOW_QR, APPROVE, NEED_CODE, LOGGING_IN, CHECKING, DOWNLOADING, DONE, FAILED }

    // password sign-in: kept only in memory until Steam has it, never written anywhere
    volatile String pendingUser, pendingPass;
    volatile java.util.concurrent.CompletableFuture<Boolean> approveChoice;
    volatile java.util.concurrent.CompletableFuture<String> codeAnswer;
    public volatile String codePrompt = "";

    /** the player's answers while signing in with a password (UI thread) */
    public void useCode() { java.util.concurrent.CompletableFuture<Boolean> f = approveChoice; if (f != null) f.complete(false); }
    public void submitCode(String code) { java.util.concurrent.CompletableFuture<String> f = codeAnswer; if (f != null) f.complete(code.trim().toUpperCase(java.util.Locale.ROOT)); }

    /** Steam Guard for password sign-in: phone approval by default, codes when asked */
    final in.dragonbra.javasteam.steam.authentication.IAuthenticator guard = new in.dragonbra.javasteam.steam.authentication.IAuthenticator() {
        // answered at once: JavaSteam only starts polling for the phone's approval after this returns true
        @Override public java.util.concurrent.CompletableFuture<Boolean> acceptDeviceConfirmation() {
            set(State.APPROVE, "Steam sent a sign-in request to the Steam app on your phone. Open the Steam app and tap Approve. "
                    + "This screen moves on by itself a few seconds after you approve.");
            return java.util.concurrent.CompletableFuture.completedFuture(true);
        }
        @Override public java.util.concurrent.CompletableFuture<String> getDeviceCode(boolean wrongBefore) {
            return askCode((wrongBefore ? "That code was wrong. " : "") + "Type the Steam Guard code shown in the Steam app on your phone (Steam Guard tab).");
        }
        @Override public java.util.concurrent.CompletableFuture<String> getEmailCode(String email, boolean wrongBefore) {
            return askCode((wrongBefore ? "That code was wrong. " : "") + "Steam emailed a code to " + email + ". Type it here.");
        }
    };
    java.util.concurrent.CompletableFuture<String> askCode(String prompt) {
        codeAnswer = new java.util.concurrent.CompletableFuture<>();
        codePrompt = prompt;
        set(State.NEED_CODE, prompt);
        return codeAnswer;
    }

    /** sign in with a QR code (or the saved sign-in), then download */
    public synchronized void startQr(Context c, String gameDir) {
        if (busy()) return;
        pendingUser = null; pendingPass = null;
        start(c, gameDir);
    }

    /** sign in with a Steam account name and password, then download */
    public synchronized void startWithPassword(Context c, String gameDir, String name, String password) {
        if (busy()) return;
        pendingUser = name.trim(); pendingPass = password;
        start(c, gameDir);
    }

    public interface Listener { void changed(); }

    static SteamDownload current;
    public static synchronized SteamDownload get() { if (current == null) current = new SteamDownload(); return current; }

    // what the launcher shows (read on the UI thread, written from the worker)
    public volatile State state = State.IDLE;
    public volatile String status = "";
    public volatile Bitmap qr;
    public volatile float percent;           // 0..1, overall
    public volatile String account;
    volatile Listener listener;

    Context app;
    File loginFile;
    String installDir;
    PowerManager.WakeLock wake;
    android.net.wifi.WifiManager.WifiLock wifi;
    SteamClient client;
    CallbackManager manager;
    SteamUser user;
    volatile boolean running;
    volatile DepotDownloader downloader;
    final java.util.Map<Integer, Float> depots = new java.util.concurrent.ConcurrentHashMap<>();

    public void setListener(Listener l) { listener = l; }
    void changed() { Listener l = listener; if (l != null) l.changed(); }
    void set(State s, String msg) { state = s; status = msg; android.util.Log.i("bl2vr-steam", s + ": " + msg); stepLog(s + ": " + msg); changed(); }

    /* each step also goes to <files>/steam-log.txt (the last ~64 KB), so a player with no PC can
     * send what happened; never the password or the sign-in token, only the status lines */
    synchronized void stepLog(String line) {
        try {
            File dir = app == null ? null : app.getExternalFilesDir(null);
            if (dir == null) return;
            File f = new File(dir, "steam-log.txt");
            if (f.length() > 64 * 1024) { File o = new File(dir, "steam-log.old.txt"); o.delete(); f.renameTo(o); }
            try (FileOutputStream o = new FileOutputStream(f, true)) {
                o.write((new java.text.SimpleDateFormat("yyyy-MM-dd HH:mm:ss", java.util.Locale.ROOT).format(new java.util.Date())
                        + "  " + line.replace('\n', ' ') + "\n").getBytes(StandardCharsets.UTF_8));
            }
        } catch (Throwable ignored) { }
    }

    public boolean busy() { return state != State.IDLE && state != State.DONE && state != State.FAILED; }

    public static boolean signedIn(Context c) { return new File(c.getFilesDir(), "steam-login.txt").isFile(); }
    public static void signOut(Context c) { new File(c.getFilesDir(), "steam-login.txt").delete(); }

    public static long freeBytes(String dir) {
        try { return new StatFs(dir).getAvailableBytes(); } catch (Exception e) { return -1; }
    }

    /** start (or restart after a failure); does nothing while one is running */
    public synchronized void start(Context c, String gameDir) {
        if (busy()) return;
        app = c.getApplicationContext();
        loginFile = new File(app.getFilesDir(), "steam-login.txt");
        installDir = gameDir;
        qr = null; percent = 0; depots.clear(); depotBytes.clear(); depotRaw.clear(); detail = ""; manifests = 0; checked = 0;
        checkedBytes = 0; onDiskBytes = 0; checkT = 0; checkSpeed = 0;
        new Thread(() -> onDiskBytes = folderBytes(new File(gameDir)), "steam-size").start(); speed = 0; speedT = 0;
        PowerManager pm = (PowerManager) app.getSystemService(Context.POWER_SERVICE);
        wake = pm.newWakeLock(PowerManager.PARTIAL_WAKE_LOCK, "bl2vr:steam-download");
        android.net.wifi.WifiManager wm = (android.net.wifi.WifiManager) app.getSystemService(Context.WIFI_SERVICE);
        wifi = wm == null ? null : wm.createWifiLock(android.net.wifi.WifiManager.WIFI_MODE_FULL_HIGH_PERF, "bl2vr:steam-download");
        set(State.CONNECTING, "Connecting to Steam...");
        DownloadService.start(app);      // keeps going with the headset off (foreground service); after busy() is true
        Thread t = new Thread(this::run, "steam-download");
        t.setDaemon(true);
        t.start();
    }

    public void cancel() {
        running = false;
        pendingUser = null; pendingPass = null;
        if (approveChoice != null) approveChoice.cancel(true);
        if (codeAnswer != null) codeAnswer.cancel(true);
        DepotDownloader d = downloader;
        if (d != null) try { d.close(); } catch (Exception e) { }
        SteamClient cl = client;
        if (cl != null) try { cl.disconnect(); } catch (Exception e) { }
        set(State.FAILED, "Stopped. Start again to continue where it left off.");
    }

    // ---------- worker ----------
    void run() {
        try {
            wake.acquire(6 * 60 * 60 * 1000L);
            if (wifi != null) wifi.acquire();
        } catch (Exception e) { }
        try {
            OkHttpClient http = new OkHttpClient.Builder()
                    .connectTimeout(15, TimeUnit.SECONDS).readTimeout(60, TimeUnit.SECONDS).writeTimeout(30, TimeUnit.SECONDS).build();
            SteamConfiguration config = SteamConfiguration.create(b -> b.withHttpClient(http));
            client = new SteamClient(config);
            manager = new CallbackManager(client);
            user = client.getHandler(SteamUser.class);
            manager.subscribe(ConnectedCallback.class, cb -> new Thread(this::onConnected, "steam-login").start());
            manager.subscribe(DisconnectedCallback.class, cb -> {
                if (running && state != State.DONE && state != State.FAILED) set(State.FAILED, "Lost the connection to Steam. Start again to continue.");
                running = false;
            });
            manager.subscribe(LoggedOnCallback.class, this::onLoggedOn);
            manager.subscribe(LoggedOffCallback.class, cb -> {
                if (running && state != State.DONE && state != State.FAILED) set(State.FAILED, "Signed out by Steam: " + cb.getResult());
                running = false;
            });
            manager.subscribe(LicenseListCallback.class, this::onLicenses);
            running = true;
            client.connect();
            while (running) manager.runWaitCallbacks(1000L);
        } catch (Throwable e) {
            set(State.FAILED, "Steam error: " + e);
        } finally {
            try { if (client != null) client.disconnect(); } catch (Exception e) { }
            try { if (wake != null && wake.isHeld()) wake.release(); } catch (Exception e) { }
            try { if (wifi != null && wifi.isHeld()) wifi.release(); } catch (Exception e) { }
            DownloadService.stop(app);
        }
    }

    void onConnected() {
        try {
            String[] saved = readLogin();
            String name, token;
            if (saved != null) {
                name = saved[0]; token = saved[1];
                pendingUser = null; pendingPass = null;
            } else if (pendingUser != null && pendingPass != null) {
                AuthSessionDetails d = new AuthSessionDetails();
                d.username = pendingUser;
                d.password = pendingPass;
                d.deviceFriendlyName = "Borderlands 2 VR Standalone (Quest)";
                d.persistentSession = true;
                d.authenticator = guard;
                pendingPass = null;                        // Steam has it now (RSA-encrypted by JavaSteam)
                set(State.LOGGING_IN, "Checking your Steam name and password...");
                in.dragonbra.javasteam.steam.authentication.CredentialsAuthSession s =
                        new SteamAuthentication(client).beginAuthSessionViaCredentials(d).get();
                d.password = null;
                AuthPollResult r = s.pollingWaitForResult().get();
                name = r.getAccountName(); token = r.getRefreshToken();
                pendingUser = null;
                writeLogin(name, token);
            } else {
                AuthSessionDetails d = new AuthSessionDetails();
                d.deviceFriendlyName = "Borderlands 2 VR Standalone (Quest)";
                d.persistentSession = true;
                QrAuthSession s = new SteamAuthentication(client).beginAuthSessionViaQR(d).get();
                s.setChallengeUrlChanged(q -> showQr(q.getChallengeUrl()));
                showQr(s.getChallengeUrl());
                AuthPollResult r = s.pollingWaitForResult().get();
                name = r.getAccountName(); token = r.getRefreshToken();
                writeLogin(name, token);
            }
            account = name;
            qr = null;
            set(State.LOGGING_IN, "Signing in as " + name + "...");
            LogOnDetails l = new LogOnDetails();
            l.setUsername(name);
            l.setAccessToken(token);
            l.setShouldRememberPassword(true);
            l.setLoginID(991260);        // not 0: lets the PC's Steam stay signed in at the same time
            user.logOn(l);
        } catch (Throwable e) {
            pendingUser = null; pendingPass = null;
            Throwable c = e.getCause() != null ? e.getCause() : e;
            String m = String.valueOf(c.getMessage());
            if (m.contains("InvalidPassword")) m = "wrong account name or password.";
            else if (m.contains("RateLimit")) m = "too many tries. Wait a while and try again.";
            set(State.FAILED, "Steam sign-in did not finish: " + m);
            running = false;
        }
    }

    void showQr(String url) {
        qr = qrBitmap(url);
        set(State.SHOW_QR, "Open the Steam app on your phone, tap the shield (Steam Guard), choose \"Scan a QR code\" and scan this. Then approve the sign-in.");
    }

    void onLoggedOn(LoggedOnCallback cb) {
        if (cb.getResult() != EResult.OK) {
            if (cb.getResult() == EResult.InvalidPassword || cb.getResult() == EResult.AccessDenied
                    || cb.getResult() == EResult.Expired || cb.getResult() == EResult.Revoked) {
                if (loginFile != null) loginFile.delete();     // the saved sign-in no longer works: scan again
                set(State.FAILED, "Steam wants you to sign in again (" + cb.getResult() + "). Start again for a new QR code.");
            } else {
                set(State.FAILED, "Steam refused the sign-in: " + cb.getResult());
            }
            running = false;
            return;
        }
        set(State.CHECKING, "Signed in as " + account + ". Checking that this account owns Borderlands 2 VR...");
    }

    void onLicenses(LicenseListCallback cb) {
        if (cb.getResult() != EResult.OK) { set(State.FAILED, "Steam did not send the account's games: " + cb.getResult()); running = false; return; }
        List<License> licenses = cb.getLicenseList();
        new Thread(() -> download(licenses), "steam-depots").start();
    }

    void download(List<License> licenses) {
        long free = freeBytes(new File(installDir).getParent());
        boolean have = new File(installDir, ".DepotDownloader").isDirectory() || new File(installDir, "Binaries/Win64/Borderlands2VR.exe").isFile();
        if (free >= 0 && free < NEEDED_BYTES && !have) {
            set(State.FAILED, String.format(java.util.Locale.ROOT, "Not enough space: Borderlands 2 VR needs about 11 GB, the headset has %.1f GB free.", free / 1e9));
            running = false;
            return;
        }
        new File(installDir).mkdirs();
        set(State.DOWNLOADING, "Starting the download...");
        // diagnostics: where the download's threads are, every 20 s, in logcat (tag bl2vr-steam)
        Thread watch = new Thread(() -> {
            try {
                while (running && state == State.DOWNLOADING) {
                    Thread.sleep(20000);
                    for (java.util.Map.Entry<Thread, StackTraceElement[]> e : Thread.getAllStackTraces().entrySet()) {
                        StackTraceElement[] st = e.getValue();
                        StringBuilder b = new StringBuilder();
                        boolean ours = false;
                        for (int i = 0; i < Math.min(st.length, 14); i++) {
                            String s = st[i].toString();
                            if (s.contains("javasteam") || s.contains("okio") || s.contains("okhttp")) ours = true;
                            b.append("\n    at ").append(s);
                        }
                        if (ours) android.util.Log.i("bl2vr-steam", "thread " + e.getKey().getName() + " " + e.getKey().getState() + b);
                    }
                }
            } catch (InterruptedException ignored) { }
        }, "steam-watch");
        watch.setDaemon(true);
        watch.start();
        try (DepotDownloader d = new DepotDownloader(client, licenses, false, false, 16, 8, 4, false)) {
            downloader = d;
            d.addListener(this);
            // JavaSteam 1.8.0 AppItem(appId, installToGameNameDirectory, installDirectory, branch, branchPassword,
            //   downloadAllPlatforms, os, downloadAllArchs, osArch, downloadAllLanguages, language)
            d.add(new AppItem(APP_ID, false, installDir, "public", null,
                    false, "windows", false, "64", false, "english"));
            d.finishAdding();
            d.awaitCompletion();
            d.removeListener(this);
        } catch (Throwable e) {
            if (state != State.FAILED) set(State.FAILED, "Download stopped: " + (e.getMessage() != null ? e.getMessage() : e.toString()));
        } finally {
            downloader = null;
        }
        if (state == State.DOWNLOADING) {
            boolean ok = new File(installDir, "Binaries/Win64/Borderlands2VR.exe").isFile();
            percent = ok ? 1f : percent;
            set(ok ? State.DONE : State.FAILED, ok ? "Borderlands 2 VR is downloaded." : "The download ended without the game's exe. Start again to finish it.");
        }
        running = false;
        try { user.logOff(); } catch (Exception e) { }
    }

    // ---------- depot downloader progress ----------
    @Override public void onDownloadFailed(DownloadItem item, Throwable error) {
        set(State.FAILED, "Download failed: " + (error.getMessage() != null ? error.getMessage() : error.toString()));
    }
    /** Steam's steps before any bytes move: file lists, then checking the files already on the headset */
    /* the progress callbacks run on the downloader's own threads: an exception thrown here would close
     * the whole launcher, so each one is caught and only logged */
    @Override public void onStatusUpdate(String message) {
        try { statusUpdate(message); } catch (Throwable e) { android.util.Log.w("bl2vr-steam", "status update: " + e); }
    }
    void statusUpdate(String message) {
        if (state != State.DOWNLOADING || message == null) return;
        String m = message;
        if (m.startsWith("Downloading manifest for depot")) { manifests++; m = "Getting Steam's file list (part " + manifests + ")..."; }
        else if (m.startsWith("Validating: ")) {
            checked++;
            String f = m.substring(12).replace('\\', '/');
            checkedBytes += new File(installDir, f).length();
            m = "Checking the files already on the headset against Steam\n" + f;
            checkProgress();
        }
        else if (m.startsWith("Allocating file: ")) { m = "Preparing files...\n" + m.substring(17); }
        status = m;
        long now = System.currentTimeMillis();
        if (now - lastStatusLog > 5000) { lastStatusLog = now; android.util.Log.i("bl2vr-steam", "status: " + m.replace('\n', ' ')); }
        if (app != null && now - lastNote > 1000) { lastNote = now; DownloadService.update(app, m.split("\n")[0], percent); }
        changed();
    }
    int manifests, checked;
    long lastStatusLog;
    volatile long onDiskBytes, checkedBytes;   // game files already on the headset, and how much of them Steam has checked
    long checkT, checkB; double checkSpeed;

    /** percent and speed while checking existing files (Steam reports nothing for files that turn out fine) */
    void checkProgress() {
        if (onDiskBytes <= 0) return;
        if (!depotBytes.isEmpty()) { update(null); return; }        // downloading too: update() shows both
        percent = Math.min(0.999f, checkedBytes / (float) onDiskBytes);
        long now = System.currentTimeMillis();
        if (checkT == 0) { checkT = now; checkB = checkedBytes; }
        else if (now - checkT >= 1000) {
            double s = (checkedBytes - checkB) * 1000.0 / (now - checkT);
            checkSpeed = checkSpeed == 0 ? s : checkSpeed * 0.7 + s * 0.3;
            checkT = now; checkB = checkedBytes;
        }
        detail = String.format(java.util.Locale.ROOT, "%.1f%% checked   %.1f MB/s   %.2f of %.2f GB", percent * 100,
                checkSpeed / 1e6, checkedBytes / 1e9, onDiskBytes / 1e9);
    }
    static long folderBytes(File d) {
        long n = 0;
        File[] l = d.listFiles();
        if (l != null) for (File f : l) {
            if (f.getName().equals(".DepotDownloader")) continue;
            n += f.isDirectory() ? folderBytes(f) : f.length();
        }
        return n;
    }
    /** line next to the bar; before the first byte arrives it says what Steam is doing instead */
    public String detailText() {
        return detail.isEmpty() ? "Getting ready... the percentage and speed show here once data starts coming in" : detail;
    }
    @Override public void onFileCompleted(int depotId, String fileName, float depotPercent) {
        depots.put(depotId, depotPercent);
        safeUpdate(fileName);
    }
    @Override public void onChunkCompleted(int depotId, float depotPercent, long compressed, long uncompressed) {
        depots.put(depotId, depotPercent);
        depotBytes.put(depotId, compressed);          // running total for this depot
        depotRaw.put(depotId, uncompressed);
        safeUpdate(null);
    }
    @Override public void onDepotCompleted(int depotId, long compressed, long uncompressed) {
        depots.put(depotId, 1f);
        safeUpdate(null);
    }
    void safeUpdate(String file) {
        try { update(file); } catch (Throwable e) { android.util.Log.w("bl2vr-steam", "progress update: " + e); }
    }

    static final int GAME_DEPOT = 991261;            // the game itself; 228983/228990 are small Windows redistributables
    final java.util.Map<Integer, Long> depotBytes = new java.util.concurrent.ConcurrentHashMap<>();
    final java.util.Map<Integer, Long> depotRaw = new java.util.concurrent.ConcurrentHashMap<>();
    static final long GAME_BYTES = 11_623_510_364L;   // whole install (game + DLC), measured on Steam for Windows
    public volatile String detail = "";               // next to the bar: percent, speed, amount downloaded
    long lastUi, lastNote, speedT;
    long speedBytes;
    double speed;                                     // bytes per second, smoothed

    void update(String file) {
        // Steam's parts (depots) differ hugely in size, so per-part percents mislead. Repair: share of the files
        // on the headset checked so far. New download: bytes written against the size of the whole game.
        long got = 0; for (long v : depotBytes.values()) got += v;
        long raw = 0; for (long v : depotRaw.values()) raw += v;
        percent = onDiskBytes > GAME_BYTES / 2 ? Math.min(0.999f, checkedBytes / (float) onDiskBytes)
                                               : Math.min(0.999f, raw / (float) GAME_BYTES);
        long now = System.currentTimeMillis();
        if (speedT == 0) { speedT = now; speedBytes = got; }
        else if (now - speedT >= 1000) {
            double s = (got - speedBytes) * 1000.0 / (now - speedT);
            speed = speed == 0 ? s : speed * 0.7 + s * 0.3;
            speedT = now; speedBytes = got;
        }
        if (now - lastUi < 250 && file == null) return;
        if (now / 10000 != lastUi / 10000) android.util.Log.i("bl2vr-steam", String.format(java.util.Locale.ROOT, "progress %.1f%% %.1f MB/s %.2f GB depots %s", percent * 100, speed / 1e6, got / 1e9, depots));
        lastUi = now;
        detail = String.format(java.util.Locale.ROOT, "%.1f%%%s   %s   %.2f GB downloaded", percent * 100,
                onDiskBytes > GAME_BYTES / 2 ? " checked" : "",
                speed >= 1e6 ? String.format(java.util.Locale.ROOT, "%.1f MB/s", speed / 1e6) : String.format(java.util.Locale.ROOT, "%.0f KB/s", speed / 1e3), got / 1e9);
        status = got == 0 ? "Checking the game files against Steam..." + (file != null ? "\n" + shortName(file) : "")
                          : "Downloading from Steam" + (file != null ? "\n" + shortName(file) : "");
        if (app != null && now - lastNote > 1000) { lastNote = now; DownloadService.update(app, detail, percent); }
        changed();
    }
    String shortName(String f) {
        return installDir != null && f.startsWith(installDir) ? f.substring(installDir.length() + 1) : f;
    }

    // ---------- helpers ----------
    String[] readLogin() {
        try (FileInputStream in = new FileInputStream(loginFile)) {
            byte[] b = new byte[(int) loginFile.length()];
            int n = in.read(b);
            String[] p = new String(b, 0, Math.max(n, 0), StandardCharsets.UTF_8).trim().split("\n");
            return p.length == 2 && !p[0].isEmpty() && !p[1].isEmpty() ? p : null;
        } catch (Exception e) { return null; }
    }
    void writeLogin(String name, String token) {
        try (FileOutputStream o = new FileOutputStream(loginFile)) { o.write((name + "\n" + token).getBytes(StandardCharsets.UTF_8)); }
        catch (Exception e) { }
    }

    static Bitmap qrBitmap(String text) {
        QrCode q = QrCode.encodeText(text, QrCode.Ecc.MEDIUM);
        int n = q.size, border = 4, scale = 10, s = (n + border * 2) * scale;
        int[] px = new int[s * s];
        for (int y = 0; y < s; y++)
            for (int x = 0; x < s; x++) {
                int mx = x / scale - border, my = y / scale - border;
                px[y * s + x] = q.getModule(mx, my) ? Color.BLACK : Color.WHITE;
            }
        return Bitmap.createBitmap(px, s, s, Bitmap.Config.ARGB_8888);
    }
}
