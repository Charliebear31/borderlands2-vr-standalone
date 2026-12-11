package com.bl2vrport.borderlands2vr;

import android.app.Activity;
import android.content.Intent;
import android.graphics.Bitmap;
import android.graphics.BitmapFactory;
import android.graphics.Color;
import android.graphics.Typeface;
import android.graphics.drawable.GradientDrawable;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.os.Environment;
import android.provider.Settings;
import android.view.Gravity;
import android.view.View;
import android.view.ViewGroup;
import android.widget.Button;
import android.widget.FrameLayout;
import android.widget.ImageView;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.SeekBar;
import android.widget.Switch;
import android.widget.TextView;

import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.InputStream;
import java.nio.charset.StandardCharsets;
import java.util.LinkedHashMap;
import java.util.Map;

/**
 * The window the app opens with (a flat panel in Quest Home): checks that the game files are
 * where the game looks for them, holds the VR settings and the game improvements, and starts the
 * game (android.app.NativeActivity, immersive). Settings go to files/launcher.txt, which the game
 * reads when it starts (host/android_main.c): KEY=VALUE environment lines and
 * "ini [Section] Key=Value" lines for WillowEngine.ini.
 */
public class LauncherActivity extends Activity {
    static final String GAME_DIR = "/sdcard/Borderlands2VR";
    static final int YELLOW = 0xFFFFC82C, CYAN = 0xFF2FE0F0, PANEL = 0xD0101418, TEXT = 0xFFF2F2F2, DIM = 0xFFB0B4B8;

    // settings, in the order they are written
    final Map<String, String> s = new LinkedHashMap<>();
    LinearLayout page;
    Button[] tabs;
    int tab;

    /* A crash anywhere in the launcher process (UI or a download thread) is written to
     * <files>/launcher-crash.txt before the app closes, and the Play page says so next time, so a
     * player's "the window just disappears" report can carry the reason (user 2026-12-10). */
    static boolean crashHook;
    void hookCrashes() {
        if (crashHook) return;
        crashHook = true;
        final File out = new File(getExternalFilesDir(null), "launcher-crash.txt");
        final Thread.UncaughtExceptionHandler prev = Thread.getDefaultUncaughtExceptionHandler();
        Thread.setDefaultUncaughtExceptionHandler((t, e) -> {
            try (java.io.PrintWriter w = new java.io.PrintWriter(new FileOutputStream(out))) {
                w.println("Borderlands 2 VR Standalone launcher " + versionName() + " closed: "
                        + new java.util.Date() + ", " + Build.MODEL + ", Android " + Build.VERSION.RELEASE + ", thread " + t.getName());
                e.printStackTrace(w);
            } catch (Throwable ignored) { }
            if (prev != null) prev.uncaughtException(t, e);
        });
    }
    String versionName() {
        try { return getPackageManager().getPackageInfo(getPackageName(), 0).versionName; } catch (Exception e) { return "?"; }
    }

    @Override protected void onCreate(Bundle b) {
        super.onCreate(b);
        hookCrashes();
        defaults(s, false);
        load();
        /* 0.4: installs still on the 0.3 Quest 3 preset (100%, no upscaler, 90 Hz) get the defaults */
        if (!"1".equals(s.get("BL2VR_Q3_04"))) {
            if ("1.00".equals(s.get("BL2VR_RES_SCALE")) && "0".equals(s.get("BL2VR_UPSCALE")) && "90".equals(s.get("BL2VR_REFRESH")))
                defaults(s, false);
            s.put("BL2VR_Q3_04", "1");
            save();
        }
        /* no Game Improvements tab (user 2026-12-10): every finished improvement always on, the
         * unfinished ones always off, HUD at 100% */
        for (String k : READY_IMPROVEMENTS) s.put(k, "1");
        for (String k : LOCKED_IMPROVEMENTS) s.put(k, "0");
        s.put("BL2VR_HUD_SCALE", "1.00");
        s.put("BL2VR_IMPROVEMENTS_04", "1");
        save();
        FrameLayout root = new FrameLayout(this);
        root.setBackgroundColor(Color.BLACK);
        // background: the launcher's own design until the game is found, then the game's own key art
        // (GAME_DIR/WillowGame/Splash/PC/Splash.bmp, from the player's copy; the APK carries no game art)
        own = new OwnBackground(this);
        root.addView(own, new FrameLayout.LayoutParams(-1, -1));
        art = new ImageView(this);
        art.setScaleType(ImageView.ScaleType.MATRIX);
        art.addOnLayoutChangeListener((v, l, t, r, bo, ol, ot, or, ob) -> placeArt());
        root.addView(art, new FrameLayout.LayoutParams(-1, -1));

        // credit, very small, bottom left
        TextView credit = new TextView(this);
        credit.setText("Port by CharlieBear31");
        credit.setTextSize(9);
        credit.setTextColor(0xB0FFFFFF);
        credit.setShadowLayer(3, 0, 1, Color.BLACK);
        FrameLayout.LayoutParams cp = new FrameLayout.LayoutParams(-2, -2, Gravity.BOTTOM | Gravity.START);
        cp.setMargins(dp(8), 0, 0, dp(6));
        root.addView(credit, cp);

        // the panel sits on the right, over the art (the logo is on the left of the picture)
        LinearLayout side = new LinearLayout(this);
        side.setOrientation(LinearLayout.VERTICAL);
        side.setPadding(dp(20), dp(16), dp(20), dp(16));
        side.setBackground(round(PANEL, 18));
        FrameLayout.LayoutParams sp = new FrameLayout.LayoutParams(dp(520), -1, Gravity.END);
        sp.setMargins(dp(16), dp(16), dp(16), dp(16));
        root.addView(side, sp);

        LinearLayout bar = new LinearLayout(this);
        String[] names = { "Play", "VR Settings" };
        tabs = new Button[names.length];
        for (int i = 0; i < names.length; i++) {
            final int k = i;
            tabs[i] = flatButton(names[i]);
            tabs[i].setOnClickListener(v -> show(k));
            bar.addView(tabs[i], new LinearLayout.LayoutParams(0, dp(44), names[i].length() > 12 ? 1.6f : 1f));
        }
        side.addView(bar);
        ScrollView sc = new ScrollView(this);
        page = new LinearLayout(this);
        page.setOrientation(LinearLayout.VERTICAL);
        page.setPadding(0, dp(12), 0, 0);
        sc.addView(page);
        side.addView(sc, new LinearLayout.LayoutParams(-1, 0, 1f));
        setContentView(root);
        show(0);
    }

    @Override protected void onResume() {
        super.onResume();
        resumed = true;
        SteamDownload.get().setListener(this::steamChanged);
        makeGameFolder(); setArt(); if (page != null) show(tab); startMusic();
    }
    @Override protected void onDestroy() { SteamDownload.get().setListener(null); super.onDestroy(); }

    // ---------- background ----------
    static final String SPLASH = GAME_DIR + "/WillowGame/Splash/PC/Splash.bmp";
    OwnBackground own;
    ImageView art;
    boolean artShown;

    static boolean gameFound() {
        boolean access = Build.VERSION.SDK_INT < 30 || Environment.isExternalStorageManager();
        return access && new File(GAME_DIR + "/Binaries/Win64/Borderlands2VR.exe").isFile()
                      && new File(GAME_DIR + "/WillowGame/CookedPCConsole").isDirectory()
                      && !SteamDownload.get().busy();
    }

    /* checked on every resume: the player may have just copied the game over */
    void setArt() {
        boolean want = gameFound() && new File(SPLASH).isFile();
        if (want == artShown) return;
        Bitmap b = null;
        if (want) { try { b = BitmapFactory.decodeFile(SPLASH); } catch (Throwable e) { b = null; } }
        artShown = b != null;
        art.setImageBitmap(b);
        placeArt();
    }

    /* fills the window's height (like CENTER_CROP), moved left so the splash's logo (bottom middle
     * of Splash.bmp) is centred in the free area left of the settings panel. No gap on the left; a
     * strip on the right may be left, under the panel, where the launcher's own background shows */
    void placeArt() {
        if (art.getDrawable() == null || art.getWidth() == 0) return;
        float W = art.getWidth(), H = art.getHeight();
        float iw = art.getDrawable().getIntrinsicWidth(), ih = art.getDrawable().getIntrinsicHeight();
        float k = Math.max(W / iw, H / ih);
        float free = Math.max(W - dp(552), W * 0.4f);              // left of the panel (520 dp + margins)
        float x = Math.min(0, free / 2 - iw * k * 0.505f);         // logo centre is at 50.5% of the picture
        float y = (H - ih * k) / 2;
        android.graphics.Matrix m = new android.graphics.Matrix();
        m.setScale(k, k);
        m.postTranslate(x, y);
        art.setImageMatrix(m);
    }

    /* the launcher's own background (no game art): an orange-red glow with comic halftone dots,
     * the app's "VR" badge and the title in plain type */
    static class OwnBackground extends View {
        final android.graphics.Paint p = new android.graphics.Paint(android.graphics.Paint.ANTI_ALIAS_FLAG);
        Bitmap badge;
        OwnBackground(android.content.Context c) {
            super(c);
            int id = c.getResources().getIdentifier("badge", "drawable", c.getPackageName());
            if (id != 0) badge = BitmapFactory.decodeResource(c.getResources(), id);
        }
        @Override protected void onDraw(android.graphics.Canvas cv) {
            float W = getWidth(), H = getHeight(), d = getResources().getDisplayMetrics().density;
            float free = Math.max(W - 552 * d, W * 0.4f), cx = free / 2, cy = H * 0.42f;
            p.setShader(new android.graphics.RadialGradient(cx, cy, Math.max(W, H) * 0.75f,
                    new int[] { 0xFFFF6A1A, 0xFFC42204, 0xFF3A0500, 0xFF120100 }, new float[] { 0f, 0.35f, 0.7f, 1f },
                    android.graphics.Shader.TileMode.CLAMP));
            cv.drawRect(0, 0, W, H, p);
            p.setShader(null);
            // halftone: dots grow toward the lower left
            p.setColor(0x38000000);
            float step = 22 * d;
            for (float y = 0; y < H + step; y += step)
                for (float x = 0; x < W + step; x += step) {
                    float t = ((H - y) / H + x / W) * 0.5f;
                    float r = (1f - t) * 7 * d;
                    if (r > 0.8f * d) cv.drawCircle(x + ((int) (y / step) % 2) * step / 2, y, r, p);
                }
            // badge
            float bs = Math.min(free * 0.62f, H * 0.5f);
            if (badge != null) {
                p.setFilterBitmap(true);
                cv.drawBitmap(badge, null, new android.graphics.RectF(cx - bs / 2, cy - bs / 2 - 30 * d, cx + bs / 2, cy + bs / 2 - 30 * d), p);
            }
            // title
            p.setTypeface(Typeface.create(Typeface.DEFAULT, Typeface.BOLD));
            p.setTextAlign(android.graphics.Paint.Align.CENTER);
            p.setShadowLayer(6 * d, 0, 2 * d, 0xC0000000);
            float ty = cy + bs / 2 - 30 * d + 44 * d;
            p.setTextSize(30 * d); p.setColor(YELLOW);
            cv.drawText("BORDERLANDS 2 VR", cx, ty, p);
            p.setTextSize(22 * d); p.setColor(CYAN);
            cv.drawText("STANDALONE", cx, ty + 30 * d, p);
            p.setShadowLayer(0, 0, 0, 0);
        }
    }

    /* GAME_DIR is made as soon as the app may write there (after file access is allowed), with a
     * note saying what goes in it, so players see where to copy the game even without it */
    void makeGameFolder() {
        boolean access = Build.VERSION.SDK_INT < 30 || Environment.isExternalStorageManager();
        if (!access) return;
        File d = new File(GAME_DIR);
        if (!d.isDirectory() && !d.mkdirs()) return;
        File note = new File(d, "PUT YOUR GAME FILES HERE.txt");
        if (note.exists()) return;
        String t = "Borderlands 2 VR Standalone\r\n\r\n"
                 + "Copy your own Borderlands 2 VR game folder (from Steam: steamapps\\common\\Borderlands 2 VR)\r\n"
                 + "into this folder, so that these exist:\r\n\r\n"
                 + "  " + GAME_DIR + "/Binaries/Win64/Borderlands2VR.exe\r\n"
                 + "  " + GAME_DIR + "/WillowGame/CookedPCConsole\r\n"
                 + "  " + GAME_DIR + "/Engine\r\n"
                 + "  " + GAME_DIR + "/DLC (if you have it)\r\n\r\n"
                 + "Then open the app again: the launcher shows \"Borderlands 2 VR found\".\r\n";
        try (FileOutputStream o = new FileOutputStream(note)) { o.write(t.getBytes(StandardCharsets.UTF_8)); }
        catch (Exception e) { }
    }
    boolean resumed;
    @Override protected void onPause() { resumed = false; stopMusic(); super.onPause(); }

    // ---------- music: the game's menu music, when the game is found ----------
    // GAME_DIR/launcher-music.ogg is made from the player's own game files: on the PC
    // (tools\make-launcher-music.ps1) or, when it is missing, here (MusicMaker, once, in the
    // background), so it is there only with the game.
    android.media.MediaPlayer music;
    boolean musicMaking;
    static boolean musicFailed;   // one try per launcher run
    void startMusic() {
        if (music != null || musicMaking) return;
        boolean access = Build.VERSION.SDK_INT < 30 || Environment.isExternalStorageManager();
        File f = new File(GAME_DIR + "/launcher-music.ogg");
        if (!access || !new File(GAME_DIR + "/Binaries/Win64/Borderlands2VR.exe").isFile()) return;
        if (!f.isFile()) {
            if (musicFailed || !new File(GAME_DIR + "/WillowGame/CookedPCConsole/Audio_Streaming.pck").isFile()) return;
            musicMaking = true;
            final String tmp = getCacheDir().getPath();
            new Thread(() -> {
                int r = MusicMaker.makeMenuTheme(GAME_DIR, tmp);
                runOnUiThread(() -> {
                    musicMaking = false;
                    if (r != 0) musicFailed = true;
                    else if (resumed && !isFinishing()) startMusic();
                });
            }, "music-maker").start();
            return;
        }
        try {
            music = new android.media.MediaPlayer();
            music.setDataSource(f.getPath());
            music.setLooping(true);
            music.setVolume(0.7f, 0.7f);
            music.prepare();
            music.start();
        } catch (Exception e) { stopMusic(); }
    }
    void stopMusic() {
        if (music == null) return;
        try { music.stop(); } catch (Exception e) { }
        music.release();
        music = null;
    }

    // ---------- pages ----------
    void show(int k) {
        tab = k;
        for (int i = 0; i < tabs.length; i++) {
            tabs[i].setTextColor(i == k ? Color.BLACK : TEXT);
            tabs[i].setBackground(round(i == k ? YELLOW : 0x30FFFFFF, 10));
        }
        page.removeAllViews();
        if (k == 0) playPage(); else vrPage();
    }

    void playPage() {
        boolean access = Build.VERSION.SDK_INT < 30 || Environment.isExternalStorageManager();
        File exe = new File(GAME_DIR + "/Binaries/Win64/Borderlands2VR.exe");
        File cooked = new File(GAME_DIR + "/WillowGame/CookedPCConsole");
        boolean found = access && exe.isFile() && cooked.isDirectory() && !SteamDownload.get().busy();   // not half-downloaded

        File crash = new File(getExternalFilesDir(null), "launcher-crash.txt");
        if (crash.isFile()) {
            page.addView(heading("The launcher closed last time"));
            page.addView(note("Sorry! The reason was saved in Android/data/" + getPackageName() + "/files/launcher-crash.txt. "
                    + "Please send that file (and steam-log.txt next to it, if you were downloading) with your report so it can be fixed."));
            Button ok = bigButton("OK, hide this", 0xFF3A4048, TEXT);
            ok.setOnClickListener(v -> {
                File old = new File(crash.getPath() + ".old");
                if (old.isFile()) old.delete();
                crash.renameTo(old);              // kept as .old for the report
                show(0);
            });
            page.addView(ok, lp(-1, 44, 8));
        }
        page.addView(heading("Game files"));
        page.addView(check(access, access ? "File access allowed" : "File access not allowed yet"));
        if (!access) {
            Button a = bigButton("Allow file access", 0xFF3A4048, TEXT);
            a.setOnClickListener(v -> {
                try { startActivity(new Intent(Settings.ACTION_MANAGE_APP_ALL_FILES_ACCESS_PERMISSION, Uri.parse("package:" + getPackageName()))); }
                catch (Exception e) { startActivity(new Intent(Settings.ACTION_MANAGE_ALL_FILES_ACCESS_PERMISSION)); }
            });
            page.addView(a, lp(-1, 52, 8));
        }
        page.addView(check(found, found ? "Borderlands 2 VR found" : "Borderlands 2 VR not found"));
        page.addView(note(found ? "In " + GAME_DIR
                : "Copy your own Borderlands 2 VR folder from your PC (Steam: steamapps\\common\\Borderlands 2 VR) to "
                  + GAME_DIR + " on the headset, so that " + GAME_DIR + "/Binaries/Win64/Borderlands2VR.exe exists."
                  + " Or download it from your Steam account below."));
        if (access) steamSection(found);
        page.addView(heading("Headset"));
        page.addView(note(headsetName() + "  -  render scale " + s.get("BL2VR_RES_SCALE") + ", " + s.get("BL2VR_REFRESH") + " Hz"));

        Button go = bigButton("LAUNCH GAME", found ? YELLOW : 0xFF505458, found ? Color.BLACK : DIM);
        go.setTextSize(26);
        go.setEnabled(found);
        go.setOnClickListener(v -> launch());
        page.addView(go, lp(-1, 84, 20));
    }

    // ---------- download from Steam (SteamDownload.java) ----------
    SteamDownload.State shownState;
    TextView steamStatus, steamDetail;
    android.widget.ProgressBar steamBar;

    /* found: the game is already here; the same download then checks every file against Steam and
     * fetches only missing or damaged parts ("Check and repair") */
    void steamSection(boolean found) {
        SteamDownload sd = SteamDownload.get();
        shownState = sd.state;
        page.addView(heading(found ? "Steam" : "Download from Steam"));
        if (found && sd.state == SteamDownload.State.IDLE) {
            page.addView(note("Checks every game file against your Steam copy and downloads only what is missing or damaged. Reading all 10.8 GB takes a while."));
        } else if (sd.state == SteamDownload.State.IDLE) {
            page.addView(note("Download Borderlands 2 VR straight to the headset from your own Steam account, which must own the game. "
                    + "About 10.8 GB over Wi-Fi; keep the headset on and charging until it finishes."));
            long free = SteamDownload.freeBytes("/sdcard");
            if (free >= 0) page.addView(note(String.format(java.util.Locale.ROOT, "Free space on the headset: %.1f GB (needs about 11 GB).", free / 1e9)));
        }
        if (sd.qr != null && sd.state == SteamDownload.State.SHOW_QR) {
            ImageView q = new ImageView(this);
            q.setImageBitmap(sd.qr);
            q.setScaleType(ImageView.ScaleType.FIT_CENTER);
            LinearLayout.LayoutParams p = new LinearLayout.LayoutParams(dp(240), dp(240));
            p.gravity = Gravity.CENTER_HORIZONTAL;
            p.setMargins(0, dp(8), 0, dp(4));
            page.addView(q, p);
        }
        if (sd.state != SteamDownload.State.IDLE) {
            steamStatus = note(sd.status);
            steamStatus.setTextColor(sd.state == SteamDownload.State.FAILED ? 0xFFFF8A7A : TEXT);
            page.addView(steamStatus);
        }
        if (sd.state == SteamDownload.State.DOWNLOADING || sd.state == SteamDownload.State.DONE) {
            steamBar = new android.widget.ProgressBar(this, null, android.R.attr.progressBarStyleHorizontal);
            steamBar.setMax(1000);
            steamBar.setProgressTintList(android.content.res.ColorStateList.valueOf(CYAN));
            steamBar.setIndeterminateTintList(android.content.res.ColorStateList.valueOf(CYAN));
            steamBar.setIndeterminate(sd.state == SteamDownload.State.DOWNLOADING && sd.percent <= 0);
            steamBar.setProgress((int) (sd.percent * 1000));
            page.addView(steamBar, lp(-1, 18, 4));
            steamDetail = note(sd.state == SteamDownload.State.DONE ? "100%" : sd.detailText());
            steamDetail.setTextColor(CYAN);
            steamDetail.setTypeface(Typeface.DEFAULT_BOLD);
            page.addView(steamDetail);
            if (sd.busy()) page.addView(note("You can take the headset off: the download keeps going while it sleeps."));
        }
        if (sd.state == SteamDownload.State.NEED_CODE) {
            android.widget.EditText code = field("Code", false);
            code.setInputType(android.text.InputType.TYPE_CLASS_TEXT | android.text.InputType.TYPE_TEXT_FLAG_CAP_CHARACTERS | android.text.InputType.TYPE_TEXT_FLAG_NO_SUGGESTIONS);
            page.addView(code, lp(-1, 52, 6));
            Button send = bigButton("Send code", CYAN, Color.BLACK);
            send.setOnClickListener(v -> { if (code.getText().length() > 0) sd.submitCode(code.getText().toString()); });
            page.addView(send, lp(-1, 48, 8));
        }
        if (sd.busy()) {
            Button stop = bigButton("Stop", 0xFF3A4048, TEXT);
            stop.setOnClickListener(v -> { sd.cancel(); show(0); });
            page.addView(stop, lp(-1, 48, 10));
            return;
        }
        boolean again = sd.state == SteamDownload.State.FAILED;
        if (SteamDownload.signedIn(this)) {
            String what = found ? "Check and repair from Steam" : "Download from Steam";
            Button go = bigButton(again ? "Try again" : what, found && !again ? 0xFF3A4048 : CYAN, found && !again ? TEXT : Color.BLACK);
            go.setOnClickListener(v -> { sd.startQr(this, GAME_DIR); show(0); });
            page.addView(go, lp(-1, 52, 10));
            Button out = bigButton("Sign out of Steam", 0xFF3A4048, TEXT);
            out.setOnClickListener(v -> { SteamDownload.signOut(this); show(0); });
            page.addView(out, lp(-1, 44, 8));
            return;
        }
        // not signed in: Steam name + password (then phone approval / code), or a QR code
        page.addView(note("Sign in with your Steam account name and password. Steam then asks you to approve on your phone "
                + "or for a Steam Guard code. The password goes only to Steam and is never saved; only Steam's sign-in token is kept on this headset."));
        android.widget.EditText name = field("Steam account name", false);
        android.widget.EditText pass = field("Password", true);
        page.addView(name, lp(-1, 52, 6));
        page.addView(pass, lp(-1, 52, 6));
        Button go = bigButton(found ? "Sign in and check files" : "Sign in and download", CYAN, Color.BLACK);
        go.setOnClickListener(v -> {
            String n = name.getText().toString().trim(), p = pass.getText().toString();
            if (n.isEmpty() || p.isEmpty()) return;
            pass.setText("");
            sd.startWithPassword(this, GAME_DIR, n, p);
            show(0);
        });
        page.addView(go, lp(-1, 52, 10));
        Button qrb = bigButton("Sign in with a QR code instead", 0xFF3A4048, TEXT);
        qrb.setOnClickListener(v -> { sd.startQr(this, GAME_DIR); show(0); });
        page.addView(qrb, lp(-1, 44, 8));
    }

    android.widget.EditText field(String hint, boolean password) {
        android.widget.EditText e = new android.widget.EditText(this);
        e.setHint(hint);
        e.setSingleLine(true);
        e.setTextColor(TEXT);
        e.setHintTextColor(DIM);
        e.setTextSize(17);
        e.setPadding(dp(12), 0, dp(12), 0);
        e.setBackground(round(0x30FFFFFF, 8));
        e.setInputType(password ? android.text.InputType.TYPE_CLASS_TEXT | android.text.InputType.TYPE_TEXT_VARIATION_PASSWORD
                                : android.text.InputType.TYPE_CLASS_TEXT | android.text.InputType.TYPE_TEXT_FLAG_NO_SUGGESTIONS);
        e.setImportantForAutofill(password ? View.IMPORTANT_FOR_AUTOFILL_NO : View.IMPORTANT_FOR_AUTOFILL_AUTO);
        return e;
    }

    /* called from the download thread: rebuild the page when the state changes, else update in place */
    void steamChanged() {
        runOnUiThread(() -> {
            if (isFinishing() || tab != 0) return;
            SteamDownload sd = SteamDownload.get();
            if (sd.state != shownState) {
                if (sd.state == SteamDownload.State.DONE) setArt();
                show(0);
                return;
            }
            if (steamStatus != null) steamStatus.setText(sd.status);
            if (steamBar != null) {
                steamBar.setIndeterminate(sd.percent <= 0);
                steamBar.setProgress((int) (sd.percent * 1000));
            }
            if (steamDetail != null) steamDetail.setText(sd.detailText());
        });
    }

    void vrPage() {
        page.addView(heading("Default settings"));
        Button reset = bigButton("Reset to default settings", CYAN, Color.BLACK);
        reset.setOnClickListener(v -> { defaults(s, true); save(); show(1); });
        page.addView(reset, lp(-1, 52, 0));
        page.addView(note("Puts every setting here back to the defaults the port is tested with. This headset: " + headsetName() + "."));

        page.addView(heading("Picture"));
        slider("Render scale", "BL2VR_RES_SCALE", 50, 130, 5, "%", 100);
        choice("Refresh rate", "BL2VR_REFRESH", new String[] { "72", "80", "90", "120" }, " Hz");
        toggle("Dynamic shadows", "ini [SystemSettings] DynamicShadows", "Costs a lot on Quest 2.", "True", "False");
        toggle("Character shadows", "ini [SystemSettings] LightEnvironmentShadows", null, "True", "False");
        toggle("Ambient occlusion", "ini [SystemSettings] AmbientOcclusion", "Expensive on every headset.", "True", "False");
        toggle("High detail", "ini [SystemSettings] DetailMode", "Extra small objects and effects.", "2", "0");
        choice("Texture detail (BL2 VR's own VR setting is Low)", "ini [SystemSettings] TextureQuality",
               new String[] { "2", "1", "0" }, new String[] { "Low", "Normal", "High" }, "");
        choice("Texture filtering", "ini [SystemSettings] MaxAnisotropy", new String[] { "2", "4", "8", "16" }, "x");
        choice("Texture sharpening (makes up for a render scale under 100%)", "BL2VR_LOD_BIAS",
               new String[] { "0", "auto" }, new String[] { "Off", "On" }, "");
        choice("Headset speed (0 battery saver - 3 boost)", "BL2VR_PERF", new String[] { "0", "1", "2", "3" }, "");
        choice("Sharpening (0 off, 1 normal, 2 quality)", "BL2VR_SHARPEN", new String[] { "0", "1", "2" }, "");
        choice("Upscaler: picture size on the headset (0 off; use with a lower render scale)", "BL2VR_UPSCALE", new String[] { "0", "0.90", "1.0", "1.2" }, "x");
        choice("Draw distance (objects far away)", "ini [SystemSettings] MaxDrawDistanceScale", new String[] { "0.60", "0.75", "0.90", "1.0" }, "x");
        choice("Black outline width (game: 2.0)", "BL2VR_OUTLINE", new String[] { "1.0", "1.4", "1.7", "2.0" }, "");
        toggle("Smooth edges (FXAA)", "ini [SystemSettings] FXAA", "Smooths jagged outlines and edges. Costs some GPU time.", "True", "False");
        page.addView(note("Settings take effect the next time the game starts."));
    }

    void improvementsPage() {
        page.addView(heading("Game Improvements"));
        page.addView(note("Changes to how Borderlands 2 VR plays. Switched on, they apply the next time the game starts."));
        String[][] items = {
            // key, title, description, ready ("1") or still being made ("0")
            { "BL2VR_SPRINT", "Sprinting", "Push the left stick forward and click it to sprint (the game's own sprint, which BL2 VR left without a button).", "1" },
            { "BL2VR_HUD_TIGHT", "Tighter HUD", "Makes the HUD (map, ammo, missions) smaller so it sits closer to the middle of your view. Takes effect when you first move.", "1" },
            { "BL2VR_EXACT_AIM", "Bullets go where you aim", "No random bullet spread: shots go where the gun points (recoil stays). Takes effect when you first move.", "1" },
            { "BL2VR_SKIP_MOVIES", "Skip videos with A", "Press A on the right controller to skip a video (intro, story videos). Loading screens still play.", "1" },
            { "BL2VR_HAND_LOOT", "Pick up loot by hand", "Hold your hand near an item and press grip to pick it up.", "0" },
            { "BL2VR_TWO_HAND", "Two-handed guns", "Put your left hand in front of the gun and squeeze left grip: the gun then aims along the line between your hands, steadier for long guns. Let go of grip to hold it one-handed again.", "1" },
            { "BL2VR_REAL_SCOPES", "Real sniper scopes", "A zoomed picture inside the scope instead of a flat 2D overlay.", "0" },
            { "BL2VR_MANUAL_RELOAD", "Manual reloading", "No automatic reloading, and reload by taking a magazine from your hip and bringing it to the gun.", "0" },
            { "BL2VR_MULTIPLAYER", "Multiplayer", "Play Borderlands 2 VR together with friends.", "0" },   // locked: user 2026-12-10
        };
        for (String[] it : items) {
            boolean ready = it[3].equals("1");
            if (!ready) { s.put(it[0], "0"); save(); }   // never left on from an earlier build
            toggle(it[1] + (ready ? "" : "  (coming soon)"), it[0], it[2], "1", "0");
            if (!ready) { View last = page.getChildAt(page.getChildCount() - 1); last.setAlpha(0.45f); disable(last); }
            if (it[0].equals("BL2VR_MANUAL_RELOAD")) {      // locked with it (coming soon)
                s.put("BL2VR_HIP_MAG", "0"); save();
                toggle("Magazine on the hip  (coming soon)", "BL2VR_HIP_MAG", "Reach your left hand to your hip, squeeze grip to take a magazine, and bring it to your gun to reload.", "1", "0");
                View last = page.getChildAt(page.getChildCount() - 1); last.setAlpha(0.45f); disable(last);
            }
            if (it[0].equals("BL2VR_HUD_TIGHT")) slider("HUD size (with Tighter HUD on)", "BL2VR_HUD_SCALE", 50, 100, 5, "%", 100);
        }
    }

    // ---------- settings ----------
    /* every finished Game Improvement: on by default (user 2026-12-10), and switched on once in 0.4
     * for installs that kept older "off" values (onCreate, BL2VR_IMPROVEMENTS_04) */
    static final String[] READY_IMPROVEMENTS = { "BL2VR_SPRINT", "BL2VR_HUD_TIGHT", "BL2VR_EXACT_AIM", "BL2VR_TWO_HAND", "BL2VR_SKIP_MOVIES" };
    static final String[] LOCKED_IMPROVEMENTS = { "BL2VR_HAND_LOOT", "BL2VR_MANUAL_RELOAD", "BL2VR_REAL_SCOPES", "BL2VR_HIP_MAG", "BL2VR_MULTIPLAYER" };
    /* One set of defaults for every headset (user 2026-12-10: no Quest 2 / Quest 3 buttons, one reset
     * to "the same default settings that are mine"): the settings the port is played and tested with
     * on CharlieBear31's Quest 2. The 0.3 Quest 3 preset (100%, no upscaler, 90 Hz, all shadows) was
     * reported laggy, low-res and with the eyes swapped on a Quest 3, and these were fine there.
     * reset = also the Game Improvements (the Reset button); otherwise those keep what is saved. */
    static void defaults(Map<String, String> s, boolean reset) {
        s.put("BL2VR_RES_SCALE", "0.75");
        s.put("BL2VR_UPSCALE", "1.0");   // render 75%, upscaled to full size (about free, A/B 2026-12-09)
        s.put("BL2VR_REFRESH", "72");
        s.put("BL2VR_PERF", "3");
        s.put("BL2VR_SHARPEN", "1");
        s.put("BL2VR_FFR", "0");   // foveation: slower on Quest 2 and black patches (NOTES.md), no launcher choice
        s.put("BL2VR_OUTLINE", "1.4");
        s.put("ini [SystemSettings] MaxDrawDistanceScale", "0.75");
        s.put("ini [SystemSettings] FXAA", "False");
        s.put("ini [SystemSettings] SkeletalMeshLODBias", "1");
        s.put("ini [SystemSettings] ParticleLODBias", "1");
        s.put("ini [SystemSettings] DynamicShadows", "False");
        s.put("ini [SystemSettings] LightEnvironmentShadows", "False");
        s.put("ini [SystemSettings] AmbientOcclusion", "False");
        s.put("ini [SystemSettings] bAllowWholeSceneDominantShadows", "False");
        s.put("ini [SystemSettings] DetailMode", "0");
        s.put("ini [SystemSettings] MaxAnisotropy", "2");
        /* 0.4: BL2 VR's [SystemSettingsPCVR] has TextureQuality=2, the low-end PC bucket's (0 = high,
         * WillowCompat.ini buckets); Normal is sharper and the texture pool (160 MB) caps the memory */
        s.put("ini [SystemSettings] TextureQuality", "1");
        s.put("BL2VR_LOD_BIAS", "auto");   // mip bias log2(render scale) with the upscaler (dxvk d3d11_sampler.cpp)
        // every finished improvement on (sprint, tighter HUD at 100%, exact aim, two-handed guns, movie skip)
        for (String k : READY_IMPROVEMENTS)
            if (reset || !s.containsKey(k)) s.put(k, "1");
        for (String k : LOCKED_IMPROVEMENTS)
            if (reset || !s.containsKey(k)) s.put(k, "0");
        if (reset || !s.containsKey("BL2VR_HUD_SCALE")) s.put("BL2VR_HUD_SCALE", "1.00");
    }

    File file() { return new File(getExternalFilesDir(null), "launcher.txt"); }

    void load() {
        try (FileInputStream in = new FileInputStream(file())) {
            byte[] d = new byte[(int) file().length()];
            int n = in.read(d);
            for (String l : new String(d, 0, Math.max(n, 0), StandardCharsets.UTF_8).split("\n")) {
                l = l.trim();
                int eq = l.indexOf('=');
                if (l.startsWith("#") || eq < 0) continue;
                s.put(l.substring(0, eq), l.substring(eq + 1));
            }
        } catch (Exception e) { }
    }

    void save() {
        StringBuilder b = new StringBuilder("# written by the launcher\n");
        for (Map.Entry<String, String> e : s.entrySet()) b.append(e.getKey()).append('=').append(e.getValue()).append('\n');
        try (FileOutputStream o = new FileOutputStream(file())) { o.write(b.toString().getBytes(StandardCharsets.UTF_8)); }
        catch (Exception e) { }
    }

    void launch() {
        save();
        // Meta hybrid app: a new task on the main display (display 0), started from the base
        // context; from the panel's own context the game opens inside the panel as a black window
        Intent i = new Intent(Intent.ACTION_MAIN);
        i.setClassName(getPackageName(), "android.app.NativeActivity");
        i.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK | Intent.FLAG_ACTIVITY_CLEAR_TASK);
        android.app.ActivityOptions o = android.app.ActivityOptions.makeBasic();
        o.setLaunchDisplayId(android.view.Display.DEFAULT_DISPLAY);
        getBaseContext().startActivity(i, o.toBundle());
        finishAndRemoveTask();
    }

    static boolean isQuest3() {
        String d = Build.DEVICE == null ? "" : Build.DEVICE.toLowerCase();
        return d.contains("eureka") || d.contains("panther");
    }

    static String headsetName() {
        String d = Build.DEVICE == null ? "" : Build.DEVICE.toLowerCase();
        if (d.contains("hollywood")) return "Quest 2";
        if (d.contains("eureka")) return "Quest 3";
        if (d.contains("panther")) return "Quest 3S";
        if (d.contains("seacliff")) return "Quest Pro";
        return Build.MODEL;
    }

    // ---------- widgets ----------
    int dp(float v) { return (int) (v * getResources().getDisplayMetrics().density + 0.5f); }

    LinearLayout.LayoutParams lp(int w, int hdp, int top) {
        LinearLayout.LayoutParams p = new LinearLayout.LayoutParams(w, dp(hdp));
        p.setMargins(0, dp(top), 0, 0);
        return p;
    }

    static GradientDrawable round(int color, float r) {
        GradientDrawable g = new GradientDrawable();
        g.setColor(color);
        g.setCornerRadius(r * 2.5f);
        return g;
    }

    Button flatButton(String t) {
        Button b = new Button(this);
        b.setText(t);
        b.setAllCaps(false);
        b.setTextSize(15);
        b.setTypeface(Typeface.DEFAULT_BOLD);
        b.setStateListAnimator(null);
        return b;
    }

    Button bigButton(String t, int bg, int fg) {
        Button b = flatButton(t);
        b.setTextColor(fg);
        b.setBackground(round(bg, 12));
        return b;
    }

    TextView heading(String t) {
        TextView v = new TextView(this);
        v.setText(t);
        v.setTextColor(YELLOW);
        v.setTextSize(20);
        v.setTypeface(Typeface.DEFAULT_BOLD);
        v.setPadding(0, dp(14), 0, dp(4));
        return v;
    }

    TextView note(String t) {
        TextView v = new TextView(this);
        v.setText(t);
        v.setTextColor(DIM);
        v.setTextSize(14);
        v.setPadding(0, dp(2), 0, dp(6));
        return v;
    }

    TextView check(boolean ok, String t) {
        TextView v = new TextView(this);
        v.setText((ok ? "✔  " : "✖  ") + t);
        v.setTextColor(ok ? 0xFF5BE37D : 0xFFFF6B5B);
        v.setTextSize(18);
        v.setTypeface(Typeface.DEFAULT_BOLD);
        v.setPadding(0, dp(6), 0, dp(2));
        return v;
    }

    void disable(View v) {
        v.setEnabled(false);
        if (v instanceof ViewGroup) for (int i = 0; i < ((ViewGroup) v).getChildCount(); i++) disable(((ViewGroup) v).getChildAt(i));
    }

    void toggle(String title, String key, String desc, String on, String off) {
        LinearLayout box = new LinearLayout(this);
        box.setOrientation(LinearLayout.VERTICAL);
        box.setPadding(dp(12), dp(8), dp(12), dp(8));
        box.setBackground(round(0x22FFFFFF, 8));
        Switch sw = new Switch(this);
        sw.setText(title);
        sw.setTextColor(TEXT);
        sw.setTextSize(17);
        sw.setChecked(on.equals(s.get(key)));
        sw.setOnCheckedChangeListener((v, c) -> { s.put(key, c ? on : off); save(); });
        box.addView(sw);
        if (desc != null) box.addView(note(desc));
        LinearLayout.LayoutParams p = new LinearLayout.LayoutParams(-1, -2);
        p.setMargins(0, dp(6), 0, 0);
        page.addView(box, p);
    }

    void choice(String title, String key, String[] values, String unit) { choice(title, key, values, values, unit); }
    void choice(String title, String key, String[] values, String[] labels, String unit) {
        page.addView(note(title));
        LinearLayout row = new LinearLayout(this);
        for (int i = 0; i < values.length; i++) {
            final String val = values[i];
            Button b = flatButton(labels[i] + unit);
            boolean sel = val.equals(s.get(key));
            b.setTextColor(sel ? Color.BLACK : TEXT);
            b.setBackground(round(sel ? CYAN : 0x30FFFFFF, 8));
            b.setOnClickListener(v -> { s.put(key, val); save(); show(tab); });
            LinearLayout.LayoutParams p = new LinearLayout.LayoutParams(0, dp(44), 1f);
            p.setMargins(0, 0, dp(6), 0);
            row.addView(b, p);
        }
        page.addView(row);
    }

    void slider(String title, String key, int min, int max, int step, String unit, int scale) {
        TextView label = note("");
        page.addView(label);
        SeekBar bar = new SeekBar(this);
        bar.setMax((max - min) / step);
        float cur = 1f;
        try { cur = Float.parseFloat(s.get(key)); } catch (Exception e) { }
        bar.setProgress(Math.round((cur * scale - min) / step));
        label.setText(title + ": " + Math.round(cur * scale) + unit);
        bar.setOnSeekBarChangeListener(new SeekBar.OnSeekBarChangeListener() {
            public void onProgressChanged(SeekBar sb, int p, boolean user) {
                int v = min + p * step;
                label.setText(title + ": " + v + unit);
                s.put(key, String.format(java.util.Locale.ROOT, "%.2f", v / (float) scale));
            }
            public void onStartTrackingTouch(SeekBar sb) { }
            public void onStopTrackingTouch(SeekBar sb) { save(); }
        });
        page.addView(bar, lp(-1, 40, 0));
    }
}
