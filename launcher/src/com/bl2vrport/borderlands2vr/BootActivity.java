package com.bl2vrport.borderlands2vr;

import android.app.Activity;
import android.content.Intent;
import android.graphics.Color;
import android.graphics.Typeface;
import android.graphics.drawable.GradientDrawable;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.os.Environment;
import android.os.Handler;
import android.os.Looper;
import android.provider.Settings;
import android.view.Gravity;
import android.view.View;
import android.widget.Button;
import android.widget.ImageView;
import android.widget.LinearLayout;
import android.widget.TextView;

import java.io.File;
import java.io.FileOutputStream;
import java.nio.charset.StandardCharsets;
import java.util.LinkedHashMap;
import java.util.Map;

/**
 * What the app opens with (user 2026-12-19: no launcher, no Steam download): the logo, then the
 * game. It only stops to ask for file access, or to say that the player's own copy of the game is
 * missing and where it goes. The settings the port is tested with are written to
 * files/launcher.txt on every start (host/android_main.c reads it: KEY=VALUE environment lines
 * and "ini [Section] Key=Value" lines for WillowEngine.ini); files/env.txt, read after it, can
 * change any of them.
 */
public class BootActivity extends Activity {
    static final String GAME_DIR = "/sdcard/Borderlands2VR";
    static final int YELLOW = 0xFFFFC82C, TEXT = 0xFFF2F2F2, DIM = 0xFFB0B4B8;

    TextView status, detail;
    Button allow;
    final Handler main = new Handler(Looper.getMainLooper());
    final Runnable start = this::launch;

    @Override protected void onCreate(Bundle b) {
        super.onCreate(b);
        LinearLayout col = new LinearLayout(this);
        col.setOrientation(LinearLayout.VERTICAL);
        col.setGravity(Gravity.CENTER);
        col.setBackgroundColor(Color.BLACK);
        col.setPadding(dp(48), dp(24), dp(48), dp(24));

        int badge = getResources().getIdentifier("badge", "drawable", getPackageName());
        if (badge != 0) {
            ImageView logo = new ImageView(this);
            logo.setImageResource(badge);
            logo.setAdjustViewBounds(true);
            col.addView(logo, new LinearLayout.LayoutParams(dp(220), dp(220)));
        }
        TextView title = new TextView(this);
        title.setText("Borderlands 2 VR Standalone");
        title.setTextColor(YELLOW);
        title.setTextSize(30);
        title.setTypeface(Typeface.DEFAULT_BOLD);
        title.setGravity(Gravity.CENTER);
        col.addView(title, lp(-2, 16));

        status = new TextView(this);
        status.setTextColor(TEXT);
        status.setTextSize(22);
        status.setGravity(Gravity.CENTER);
        col.addView(status, lp(-2, 20));

        detail = new TextView(this);
        detail.setTextColor(DIM);
        detail.setTextSize(16);
        detail.setGravity(Gravity.CENTER);
        col.addView(detail, lp(-2, 10));

        allow = new Button(this);
        allow.setText("Allow file access");
        allow.setAllCaps(false);
        allow.setTextSize(20);
        allow.setTextColor(Color.BLACK);
        GradientDrawable g = new GradientDrawable();
        g.setColor(YELLOW);
        g.setCornerRadius(dp(10));
        allow.setBackground(g);
        allow.setOnClickListener(v -> {
            try { startActivity(new Intent(Settings.ACTION_MANAGE_APP_ALL_FILES_ACCESS_PERMISSION, Uri.parse("package:" + getPackageName()))); }
            catch (Exception e) { startActivity(new Intent(Settings.ACTION_MANAGE_ALL_FILES_ACCESS_PERMISSION)); }
        });
        LinearLayout.LayoutParams ap = new LinearLayout.LayoutParams(dp(320), dp(60));
        ap.topMargin = dp(20);
        col.addView(allow, ap);

        TextView by = new TextView(this);
        by.setText("Port by CharlieBear31");
        by.setTextColor(DIM);
        by.setTextSize(13);
        by.setGravity(Gravity.CENTER);
        col.addView(by, lp(-2, 28));
        setContentView(col);
    }

    /* checked on every resume: the player may have just allowed file access or copied the game over */
    @Override protected void onResume() {
        super.onResume();
        boolean access = Build.VERSION.SDK_INT < 30 || Environment.isExternalStorageManager();
        allow.setVisibility(access ? View.GONE : View.VISIBLE);
        if (!access) {
            status.setText("The game needs file access");
            detail.setText("It reads your own Borderlands 2 VR files from " + GAME_DIR + " on the headset.");
            return;
        }
        makeGameFolder();
        if (!gameFound()) {
            status.setText("You need your own copy of Borderlands 2 VR");
            detail.setText("This app has no game files. Buy Borderlands 2 VR on Steam (PC), then copy its folder\n"
                    + "(steamapps\\common\\Borderlands 2 VR: Binaries, Engine, Gearbox, WillowGame, DLC)\n"
                    + "from your PC to " + GAME_DIR + " on the headset, so that\n"
                    + GAME_DIR + "/Binaries/Win64/Borderlands2VR.exe exists.\n\nThen open the app again.");
            return;
        }
        status.setText("Starting...");
        detail.setText("");
        main.removeCallbacks(start);
        main.postDelayed(start, 1200);          // the logo, for a moment
    }

    @Override protected void onPause() { main.removeCallbacks(start); super.onPause(); }

    static boolean gameFound() {
        return new File(GAME_DIR + "/Binaries/Win64/Borderlands2VR.exe").isFile()
            && new File(GAME_DIR + "/WillowGame/CookedPCConsole").isDirectory()
            && new File(GAME_DIR + "/Engine").isDirectory()
            && new File(GAME_DIR + "/Gearbox/Config/GearboxEngine.ini").isFile();   // missing: the game dies at start
    }

    /* GAME_DIR is made as soon as the app may write there, with a note saying what goes in it */
    void makeGameFolder() {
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
                 + "  " + GAME_DIR + "/Gearbox\r\n"
                 + "  " + GAME_DIR + "/DLC (if you have it)\r\n\r\n"
                 + "Then open the app again: the game starts.\r\n";
        try (FileOutputStream o = new FileOutputStream(note)) { o.write(t.getBytes(StandardCharsets.UTF_8)); }
        catch (Exception e) { }
    }

    /* The settings the port is played and tested with (CharlieBear31's Quest 2), for every headset.
     * Written fresh on every start: there is no settings screen, files/env.txt is the way to change one. */
    static Map<String, String> settings() {
        Map<String, String> s = new LinkedHashMap<>();
        s.put("BL2VR_RES_SCALE", "0.75");
        s.put("BL2VR_UPSCALE", "1.0");   // render 75%, upscaled to full size (about free, A/B 2026-12-09)
        s.put("BL2VR_REFRESH", "72");
        s.put("BL2VR_PERF", "3");
        s.put("BL2VR_SHARPEN", "1");
        s.put("BL2VR_FFR", "0");         // foveation: slower on Quest 2 and black patches (NOTES.md)
        s.put("BL2VR_OUTLINE", "1.4");
        s.put("BL2VR_LOD_BIAS", "auto"); // half of log2(render scale) with the upscaler (dxvk d3d11_sampler.cpp)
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
        s.put("ini [SystemSettings] TextureQuality", "1");   // BL2 VR's own VR setting is 2 (low); 0 = high
        // improvements: sprint, tighter HUD at 100%, exact aim, two-handed guns, movie skip
        for (String k : new String[] { "BL2VR_SPRINT", "BL2VR_HUD_TIGHT", "BL2VR_EXACT_AIM", "BL2VR_TWO_HAND", "BL2VR_SKIP_MOVIES" }) s.put(k, "1");
        s.put("BL2VR_HUD_SCALE", "1.00");
        // Quest 3 / 3S: a much faster GPU (and one level more of it through the manifest's
        // trade_cpu_for_gpu_amount), so a bigger picture and the game's better textures.
        String d = Build.DEVICE == null ? "" : Build.DEVICE.toLowerCase();
        if (d.contains("eureka") || d.contains("panther")) {
            s.put("BL2VR_RES_SCALE", "0.9");
            s.put("BL2VR_OUTLINE", "1.7");
            s.put("ini [SystemSettings] TextureQuality", "0");
            s.put("ini [SystemSettings] MaxAnisotropy", "8");
            s.put("ini [SystemSettings] MaxDrawDistanceScale", "1.0");
            s.put("ini [TextureStreaming] PoolSize", "320");
        }
        return s;
    }

    void launch() {
        StringBuilder b = new StringBuilder("# written by the app on every start; change settings in env.txt\n");
        for (Map.Entry<String, String> e : settings().entrySet()) b.append(e.getKey()).append('=').append(e.getValue()).append('\n');
        try (FileOutputStream o = new FileOutputStream(new File(getExternalFilesDir(null), "launcher.txt"))) {
            o.write(b.toString().getBytes(StandardCharsets.UTF_8));
        } catch (Exception e) { }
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

    int dp(float v) { return (int) (v * getResources().getDisplayMetrics().density + 0.5f); }
    LinearLayout.LayoutParams lp(int w, int top) {
        LinearLayout.LayoutParams p = new LinearLayout.LayoutParams(w, -2);
        p.topMargin = dp(top);
        return p;
    }
}
