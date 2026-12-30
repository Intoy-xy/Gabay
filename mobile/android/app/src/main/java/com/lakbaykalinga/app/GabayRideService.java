package com.lakbaykalinga.app;

import android.app.Notification;
import android.app.NotificationChannel;
import android.app.NotificationManager;
import android.app.PendingIntent;
import android.app.Service;
import android.bluetooth.BluetoothAdapter;
import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;
import android.content.pm.ServiceInfo;
import android.media.AudioAttributes;
import android.os.Binder;
import android.os.Build;
import android.os.Handler;
import android.os.IBinder;
import android.os.Looper;
import android.os.SystemClock;
import android.os.VibrationEffect;
import android.os.VibrationAttributes;
import android.os.Vibrator;
import androidx.core.app.NotificationCompat;
import androidx.core.app.ServiceCompat;
import androidx.core.content.ContextCompat;
import org.json.JSONException;
import org.json.JSONObject;

/** Bound while the app is open. Only a verified passenger ride promotes it to a foreground service. */
public final class GabayRideService extends Service implements GabayGatt.Listener {
    private static final String CHANNEL = "gabay-ride";
    private static final int NOTICE = 17;
    private final Handler handler = new Handler(Looper.getMainLooper());
    private final RideMonitor ride = new RideMonitor();
    private final LocalBinder binder = new LocalBinder();
    private GabayGatt link;
    private GabayGatt.Listener listener;
    private boolean visible;
    private String destination;
    private String lastText;
    private long nextUpdate;
    private Vibrator vibrator;
    private NotificationManager notifications;

    final class LocalBinder extends Binder {
        GabayRideService service() { return GabayRideService.this; }
    }

    private final BroadcastReceiver adapterState = new BroadcastReceiver() {
        @Override public void onReceive(Context context, Intent intent) {
            int next = intent.getIntExtra(BluetoothAdapter.EXTRA_STATE, -1);
            if (next == BluetoothAdapter.STATE_ON) link.start();
            if (next == BluetoothAdapter.STATE_TURNING_OFF || next == BluetoothAdapter.STATE_OFF) link.bluetoothOff();
        }
    };

    @Override public void onCreate() {
        super.onCreate();
        link = new GabayGatt(this, this);
        vibrator = getSystemService(Vibrator.class);
        notifications = getSystemService(NotificationManager.class);
        if (Build.VERSION.SDK_INT >= 26) {
            NotificationChannel channel = new NotificationChannel(CHANNEL, "Gabay ride distance",
                NotificationManager.IMPORTANCE_LOW);
            channel.setDescription("Updates for your selected stop while Gabay is in the background.");
            channel.enableVibration(false);
            notifications.createNotificationChannel(channel);
        }
        ContextCompat.registerReceiver(this, adapterState, new IntentFilter(BluetoothAdapter.ACTION_STATE_CHANGED),
            ContextCompat.RECEIVER_EXPORTED);
    }

    @Override public IBinder onBind(Intent intent) { return binder; }

    void attach(GabayGatt.Listener bridge, boolean inForeground) {
        listener = bridge;
        visible = inForeground;
        link.start();
    }

    void detach(GabayGatt.Listener bridge) {
        if (listener == bridge) {
            listener = null;
            visible = false;
        }
    }

    void setVisible(boolean value) { visible = value; }
    void send(String message) { link.send(message); }

    @Override public void onConnection(String status) {
        if (!status.equals("connected")) ride.disconnect();
        if (listener != null) listener.onConnection(status);
        if (ride.active()) refresh();
    }

    @Override public void onPacket(String message) {
        if (ride.active()) {
            try {
                JSONObject packet = new JSONObject(message);
                String type = packet.optString("type");
                if (type.equals("completed") && ride.completedBy(packet.optString("session_id"))) {
                    stopRide();
                } else if (type.equals("range")) {
                    ride.update(packet.optInt("b1", -1), packet.optInt("b2", -1),
                        packet.optBoolean("a1"), packet.optBoolean("a2"),
                        "device".equals(packet.optString("source")), SystemClock.elapsedRealtime());
                    refresh();
                }
            } catch (JSONException ignored) {
                // Corrupt messages cannot refresh a reading or trigger an arrival.
            }
        }
        if (listener != null) listener.onPacket(message);
    }

    @Override public int onStartCommand(Intent intent, int flags, int startId) {
        if (intent == null || !intent.hasExtra("beacon")) {
            stopRide();
            return START_NOT_STICKY;
        }
        ride.select(intent.getStringExtra("beacon"), intent.getStringExtra("sessionId"));
        destination = intent.getStringExtra("name");
        lastText = description(SystemClock.elapsedRealtime());
        nextUpdate = 0;
        try {
            ServiceCompat.startForeground(this, NOTICE, notification(lastText),
                Build.VERSION.SDK_INT >= 29 ? ServiceInfo.FOREGROUND_SERVICE_TYPE_CONNECTED_DEVICE : 0);
        } catch (RuntimeException unavailable) {
            stopRide();
            return START_NOT_STICKY;
        }
        link.start();
        refresh();
        return START_NOT_STICKY;
    }

    void stopRide() {
        ride.select("", "");
        handler.removeCallbacks(tick);
        stopForeground(STOP_FOREGROUND_REMOVE);
        stopSelf();
    }

    private Notification notification(String text) {
        Intent show = new Intent(this, MainActivity.class).addFlags(Intent.FLAG_ACTIVITY_SINGLE_TOP);
        PendingIntent tap = PendingIntent.getActivity(this, 0, show, PendingIntent.FLAG_IMMUTABLE);
        return new NotificationCompat.Builder(this, CHANNEL)
            .setSmallIcon(R.drawable.ic_ride)
            .setContentTitle(destination)
            .setContentText(text)
            .setContentIntent(tap)
            .setVisibility(NotificationCompat.VISIBILITY_PUBLIC)
            .setCategory(NotificationCompat.CATEGORY_PROGRESS)
            .setOngoing(true).setOnlyAlertOnce(true).setSilent(true)
            .setShowWhen(false).setForegroundServiceBehavior(NotificationCompat.FOREGROUND_SERVICE_IMMEDIATE)
            .build();
    }

    private String description(long now) {
        if (!link.status().equals("connected")) return "Reconnecting to Gabay…";
        int cm = ride.distance(now);
        if (cm < 1) return "Waiting for a live beacon reading";
        return cm + " cm" + (ride.arrived(now) ? " · You’ve arrived" : "");
    }

    private final Runnable tick = this::refresh;

    // Android requires a notification usage for vibrations while the screen is locked.
    @SuppressWarnings("deprecation")
    private void pulse() {
        if (Build.VERSION.SDK_INT >= 33) {
            vibrator.vibrate(VibrationEffect.createOneShot(500, VibrationEffect.DEFAULT_AMPLITUDE),
                VibrationAttributes.createForUsage(VibrationAttributes.USAGE_NOTIFICATION));
            return;
        }
        AudioAttributes attributes = new AudioAttributes.Builder().setUsage(AudioAttributes.USAGE_NOTIFICATION).build();
        if (Build.VERSION.SDK_INT >= 26) {
            vibrator.vibrate(VibrationEffect.createOneShot(500, VibrationEffect.DEFAULT_AMPLITUDE), attributes);
        } else {
            vibrator.vibrate(500, attributes);
        }
    }

    private void refresh() {
        handler.removeCallbacks(tick);
        long now = SystemClock.elapsedRealtime();
        if (ride.shouldPulse(now, !visible) && vibrator != null) pulse();
        String text = description(now);
        if (!text.equals(lastText) && (now >= nextUpdate || ride.distance(now) < 1 || ride.arrived(now))) {
            lastText = text;
            nextUpdate = now + 500;
            notifications.notify(NOTICE, notification(text));
        }
        // Continue checking freshness even during a silent link or suspended WebView.
        handler.postDelayed(tick, 200);
    }

    @Override public void onDestroy() {
        handler.removeCallbacks(tick);
        unregisterReceiver(adapterState);
        link.close();
        super.onDestroy();
    }
}
