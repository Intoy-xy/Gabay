package com.lakbaykalinga.app;

import android.Manifest;
import android.app.Activity;
import android.bluetooth.BluetoothAdapter;
import android.bluetooth.BluetoothManager;
import android.content.ComponentName;
import android.content.Context;
import android.content.Intent;
import android.content.ServiceConnection;
import android.os.Build;
import android.os.Handler;
import android.os.IBinder;
import android.os.Looper;
import androidx.activity.result.ActivityResult;
import androidx.core.app.NotificationManagerCompat;
import androidx.core.content.ContextCompat;
import com.getcapacitor.JSObject;
import com.getcapacitor.PermissionState;
import com.getcapacitor.Plugin;
import com.getcapacitor.PluginCall;
import com.getcapacitor.PluginMethod;
import com.getcapacitor.annotation.ActivityCallback;
import com.getcapacitor.annotation.CapacitorPlugin;
import com.getcapacitor.annotation.Permission;
import com.getcapacitor.annotation.PermissionCallback;

@CapacitorPlugin(name = "GabayBLE", permissions = {
    @Permission(alias = "nearby", strings = { Manifest.permission.BLUETOOTH_SCAN, Manifest.permission.BLUETOOTH_CONNECT }),
    @Permission(alias = "legacy", strings = { Manifest.permission.ACCESS_FINE_LOCATION }),
    @Permission(alias = "notifications", strings = { Manifest.permission.POST_NOTIFICATIONS })
})
public final class GabayBLEPlugin extends Plugin implements GabayGatt.Listener {
    private final Handler main = new Handler(Looper.getMainLooper());
    private GabayRideService rideService;
    private boolean bound;
    private boolean visible = true;
    private boolean requestedAlerts;
    private boolean requestedPower;

    private final ServiceConnection binding = new ServiceConnection() {
        @Override public void onServiceConnected(ComponentName name, IBinder binder) {
            if (!bound) return;
            rideService = ((GabayRideService.LocalBinder) binder).service();
            rideService.attach(GabayBLEPlugin.this, visible);
        }

        @Override public void onServiceDisconnected(ComponentName name) {
            rideService = null;
            onConnection("disconnected");
        }
    };

    private String permission() { return Build.VERSION.SDK_INT >= 31 ? "nearby" : "legacy"; }

    @PluginMethod public void start(PluginCall call) {
        main.post(() -> {
            if (getPermissionState(permission()) != PermissionState.GRANTED) {
                requestPermissionForAlias(permission(), call, "afterNearby");
                return;
            }
            afterNearby(call);
        });
    }

    @PermissionCallback private void afterNearby(PluginCall call) {
        if (getPermissionState(permission()) != PermissionState.GRANTED) {
            onConnection("denied");
            call.resolve();
            return;
        }
        BluetoothManager manager = getContext().getSystemService(BluetoothManager.class);
        BluetoothAdapter adapter = manager == null ? null : manager.getAdapter();
        if (adapter == null) {
            onConnection("unsupported");
            call.resolve();
            return;
        }
        try {
            if (!adapter.isEnabled() && !requestedPower && visible) {
                requestedPower = true;
                startActivityForResult(call, new Intent(BluetoothAdapter.ACTION_REQUEST_ENABLE), "afterEnable");
                return;
            }
        } catch (SecurityException denied) {
            onConnection("denied");
            call.resolve();
            return;
        }
        connect(call);
    }

    @ActivityCallback private void afterEnable(PluginCall call, ActivityResult result) {
        if (call != null) connect(call);
    }

    private void connect(PluginCall call) {
        if (rideService != null) {
            rideService.attach(this, visible);
        } else if (!bound) {
            Context context = getContext().getApplicationContext();
            bound = context.bindService(new Intent(context, GabayRideService.class), binding, Context.BIND_AUTO_CREATE);
            if (!bound) { call.reject("Could not start Gabay Bluetooth."); return; }
        }
        call.resolve();
    }

    @PluginMethod public void send(PluginCall call) {
        String message = call.getString("message", "");
        main.post(() -> {
            if (rideService == null) { call.reject("Bluetooth is disconnected."); return; }
            try {
                rideService.send(message);
                call.resolve();
            } catch (IllegalArgumentException | IllegalStateException failure) {
                call.reject(failure.getMessage());
            }
        });
    }

    @PluginMethod public void trackRide(PluginCall call) {
        main.post(() -> {
            String beacon = call.getString("beacon", "");
            if (beacon.isEmpty()) {
                if (rideService != null) rideService.stopRide();
                call.resolve();
                return;
            }
            if (!beacon.equals("BEACON01") && !beacon.equals("BEACON02")) {
                call.reject("Unknown stop.");
                return;
            }
            if (rideService == null) { call.reject("Bluetooth is disconnected."); return; }
            Intent intent = new Intent(getContext(), GabayRideService.class)
                .putExtra("beacon", beacon)
                .putExtra("sessionId", call.getString("sessionId", ""))
                .putExtra("name", call.getString("name", "Gabay · Route 17B"));
            try {
                ContextCompat.startForegroundService(getContext(), intent);
            } catch (RuntimeException unavailable) {
                call.reject("Open Gabay to start lock-screen stop tracking.", unavailable);
                return;
            }
            if (Build.VERSION.SDK_INT >= 33 && !requestedAlerts && visible &&
                getPermissionState("notifications") != PermissionState.GRANTED) {
                requestedAlerts = true;
                requestPermissionForAlias("notifications", call, "afterAlerts");
                return;
            }
            afterAlerts(call);
        });
    }

    @PermissionCallback private void afterAlerts(PluginCall call) {
        JSObject result = new JSObject();
        result.put("notificationsEnabled", NotificationManagerCompat.from(getContext()).areNotificationsEnabled());
        call.resolve(result);
    }

    @Override public void onConnection(String status) {
        JSObject data = new JSObject();
        data.put("status", status);
        notifyListeners("connection", data, true);
    }

    @Override public void onPacket(String message) {
        JSObject data = new JSObject();
        data.put("message", message);
        notifyListeners("packet", data);
    }

    @Override protected void handleOnPause() {
        visible = false;
        if (rideService != null) rideService.setVisible(false);
    }

    @Override protected void handleOnResume() {
        visible = true;
        if (rideService != null) rideService.setVisible(true);
    }

    @Override protected void handleOnDestroy() {
        main.removeCallbacksAndMessages(null);
        if (rideService != null) rideService.detach(this);
        if (bound) getContext().getApplicationContext().unbindService(binding);
        bound = false;
        rideService = null;
    }
}
