package com.bl2vrport.borderlands2vr;

import android.app.Notification;
import android.app.NotificationChannel;
import android.app.NotificationManager;
import android.app.PendingIntent;
import android.app.Service;
import android.content.Context;
import android.content.Intent;
import android.os.IBinder;

/**
 * Keeps "Download from Steam" running while the headset is off or the launcher is closed: a
 * foreground service (the system does not pause or close the app while it runs) with a notification
 * that shows the progress. SteamDownload starts it with the download and stops it at the end.
 */
public class DownloadService extends Service {
    static final String CHANNEL = "steam-download";
    static final int ID = 991260;

    static void start(Context c) {
        try { c.startForegroundService(new Intent(c, DownloadService.class)); } catch (Exception e) { }
    }
    static void stop(Context c) {
        try { c.stopService(new Intent(c, DownloadService.class)); } catch (Exception e) { }
    }
    /* new text in the notification (any thread) */
    static void update(Context c, String text, float percent) {
        NotificationManager nm = (NotificationManager) c.getSystemService(Context.NOTIFICATION_SERVICE);
        if (nm != null) try { nm.notify(ID, build(c, text, percent)); } catch (Exception e) { }
    }

    static Notification build(Context c, String text, float percent) {
        NotificationManager nm = (NotificationManager) c.getSystemService(Context.NOTIFICATION_SERVICE);
        if (nm != null && nm.getNotificationChannel(CHANNEL) == null)
            nm.createNotificationChannel(new NotificationChannel(CHANNEL, "Steam download", NotificationManager.IMPORTANCE_LOW));
        PendingIntent open = PendingIntent.getActivity(c, 0, new Intent(c, LauncherActivity.class)
                .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK), PendingIntent.FLAG_IMMUTABLE);
        return new Notification.Builder(c, CHANNEL)
                .setSmallIcon(android.R.drawable.stat_sys_download)
                .setContentTitle("Borderlands 2 VR: downloading from Steam")
                .setContentText(text)
                .setProgress(1000, (int) (percent * 1000), percent <= 0)
                .setOngoing(true)
                .setOnlyAlertOnce(true)
                .setContentIntent(open)
                .build();
    }

    @Override public int onStartCommand(Intent i, int flags, int startId) {
        startForeground(ID, build(this, "Starting...", 0));
        return START_NOT_STICKY;
    }
    @Override public IBinder onBind(Intent i) { return null; }
}
