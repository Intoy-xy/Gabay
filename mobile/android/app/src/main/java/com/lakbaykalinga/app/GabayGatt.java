package com.lakbaykalinga.app;

import android.annotation.SuppressLint;
import android.bluetooth.BluetoothAdapter;
import android.bluetooth.BluetoothDevice;
import android.bluetooth.BluetoothGatt;
import android.bluetooth.BluetoothGattCallback;
import android.bluetooth.BluetoothGattCharacteristic;
import android.bluetooth.BluetoothGattDescriptor;
import android.bluetooth.BluetoothManager;
import android.bluetooth.BluetoothProfile;
import android.bluetooth.le.BluetoothLeScanner;
import android.bluetooth.le.ScanCallback;
import android.bluetooth.le.ScanFilter;
import android.bluetooth.le.ScanResult;
import android.bluetooth.le.ScanSettings;
import android.content.Context;
import android.os.Build;
import android.os.Handler;
import android.os.Looper;
import android.os.ParcelUuid;

import java.nio.charset.StandardCharsets;
import java.util.ArrayDeque;
import java.util.Arrays;
import java.util.Collections;
import java.util.UUID;

/** All connection and write state is confined to the main looper. */
@SuppressLint("MissingPermission") // The bridge requests runtime permission before starting.
final class GabayGatt {
    interface Listener {
        void onConnection(String status);
        void onPacket(String message);
    }

    private static final UUID SERVICE = UUID.fromString("6e400001-b5a3-f393-e0a9-e50e24dcca9e");
    private static final UUID RX = UUID.fromString("6e400002-b5a3-f393-e0a9-e50e24dcca9e");
    private static final UUID TX = UUID.fromString("6e400003-b5a3-f393-e0a9-e50e24dcca9e");
    private static final UUID CCCD = UUID.fromString("00002902-0000-1000-8000-00805f9b34fb");
    private static final int CHUNK = 20;
    private final Handler handler = new Handler(Looper.getMainLooper());
    private final Context context;
    private final Listener listener;
    private final BluetoothAdapter adapter;
    private final BleLines lines = new BleLines();
    private final ArrayDeque<byte[]> writes = new ArrayDeque<>();
    private BluetoothLeScanner scanner;
    private ScanCallback scan;
    private BluetoothGatt gatt;
    private BluetoothGattCharacteristic rx;
    private String status = "disconnected";
    private boolean stopped = true;
    private final Runnable timeout = () -> reset("disconnected", true);

    GabayGatt(Context context, Listener listener) {
        this.context = context;
        this.listener = listener;
        BluetoothManager manager = context.getSystemService(BluetoothManager.class);
        adapter = manager == null ? null : manager.getAdapter();
    }

    String status() { return status; }

    private void report(String next) {
        status = next;
        listener.onConnection(next);
    }

    void start() {
        stopped = false;
        handler.removeCallbacks(retry);
        if (scan != null || gatt != null) {
            report(status);
            return;
        }
        try {
            if (adapter == null) { report("unsupported"); return; }
            if (!adapter.isEnabled()) { report("bluetooth_off"); return; }
            scanner = adapter.getBluetoothLeScanner();
            if (scanner == null) { reset("disconnected", true); return; }
            report("scanning");
            scan = new ScanCallback() {
                @Override public void onScanResult(int type, ScanResult result) {
                    if (this == scan) connect(result.getDevice());
                }
                @Override public void onScanFailed(int error) {
                    if (this == scan) reset("disconnected", true);
                }
            };
            ScanFilter filter = new ScanFilter.Builder().setServiceUuid(new ParcelUuid(SERVICE)).build();
            ScanSettings settings = new ScanSettings.Builder().setScanMode(ScanSettings.SCAN_MODE_LOW_LATENCY).build();
            scanner.startScan(Collections.singletonList(filter), settings, scan);
            handler.postDelayed(timeout, 12000);
        } catch (SecurityException denied) {
            reset("denied", false);
        } catch (IllegalStateException unavailable) {
            reset("disconnected", true);
        }
    }

    private final Runnable retry = this::start;

    private void stopScanning() {
        handler.removeCallbacks(timeout);
        ScanCallback previous = scan;
        scan = null;
        if (previous != null) {
            try { scanner.stopScan(previous); }
            catch (SecurityException | IllegalStateException ignored) { /* Bluetooth was disabled. */ }
        }
    }

    private void connect(BluetoothDevice device) {
        stopScanning();
        report("connecting");
        try {
            gatt = device.connectGatt(context, false, callback, BluetoothDevice.TRANSPORT_LE);
            if (gatt == null) { reset("disconnected", true); return; }
            handler.postDelayed(timeout, 12000);
        } catch (SecurityException denied) {
            reset("denied", false);
        } catch (IllegalStateException unavailable) {
            reset("disconnected", true);
        }
    }

    void bluetoothOff() { reset("bluetooth_off", false); }

    void close() {
        stopped = true;
        reset("disconnected", false);
    }

    private void reset(String next, boolean reconnect) {
        handler.removeCallbacks(retry);
        stopScanning();
        BluetoothGatt previous = gatt;
        gatt = null;
        rx = null;
        writes.clear();
        lines.reset();
        if (previous != null) {
            try { previous.close(); }
            catch (SecurityException ignored) { /* Permission revoked. */ }
        }
        if (stopped) return;
        report(next);
        // Stay below Android's BLE scan start rate limit after repeated disconnects.
        if (reconnect) handler.postDelayed(retry, 6500);
    }

    private void dispatch(BluetoothGatt client, Runnable action) {
        handler.post(() -> {
            if (client != gatt || stopped) return;
            try { action.run(); }
            catch (SecurityException denied) { reset("denied", false); }
            catch (IllegalStateException unavailable) { reset("disconnected", true); }
        });
    }

    private final BluetoothGattCallback callback = new BluetoothGattCallback() {
        @Override public void onConnectionStateChange(BluetoothGatt client, int result, int state) {
            dispatch(client, () -> {
                if (result != BluetoothGatt.GATT_SUCCESS || state != BluetoothProfile.STATE_CONNECTED ||
                    !client.discoverServices()) reset("disconnected", true);
            });
        }

        @Override public void onServicesDiscovered(BluetoothGatt client, int result) {
            dispatch(client, () -> {
                var service = client.getService(SERVICE);
                rx = service == null ? null : service.getCharacteristic(RX);
                var tx = service == null ? null : service.getCharacteristic(TX);
                var descriptor = tx == null ? null : tx.getDescriptor(CCCD);
                if (result != BluetoothGatt.GATT_SUCCESS || rx == null || descriptor == null ||
                    !client.setCharacteristicNotification(tx, true) || !subscribe(client, descriptor)) {
                    reset("disconnected", true);
                }
            });
        }

        @Override public void onDescriptorWrite(BluetoothGatt client, BluetoothGattDescriptor descriptor, int result) {
            dispatch(client, () -> {
                if (!CCCD.equals(descriptor.getUuid()) || result != BluetoothGatt.GATT_SUCCESS) {
                    reset("disconnected", true);
                    return;
                }
                handler.removeCallbacks(timeout);
                report("connected");
            });
        }

        @Override public void onCharacteristicChanged(BluetoothGatt client, BluetoothGattCharacteristic characteristic,
                                                       byte[] data) {
            if (TX.equals(characteristic.getUuid())) {
                dispatch(client, () -> lines.receive(data, listener::onPacket));
            }
        }

        @Override @SuppressWarnings("deprecation")
        public void onCharacteristicChanged(BluetoothGatt client, BluetoothGattCharacteristic characteristic) {
            byte[] data = characteristic.getValue();
            if (data != null) onCharacteristicChanged(client, characteristic, data.clone());
        }

        @Override public void onCharacteristicWrite(BluetoothGatt client, BluetoothGattCharacteristic characteristic, int result) {
            dispatch(client, () -> {
                if (!RX.equals(characteristic.getUuid()) || writes.isEmpty()) return;
                handler.removeCallbacks(timeout);
                if (result != BluetoothGatt.GATT_SUCCESS) { reset("disconnected", true); return; }
                writes.removeFirst();
                if (!writes.isEmpty()) writeNext();
            });
        }
    };

    @SuppressWarnings("deprecation")
    private boolean subscribe(BluetoothGatt client, BluetoothGattDescriptor descriptor) {
        byte[] enable = BluetoothGattDescriptor.ENABLE_NOTIFICATION_VALUE;
        if (Build.VERSION.SDK_INT >= 33) return client.writeDescriptor(descriptor, enable) == 0;
        return descriptor.setValue(enable) && client.writeDescriptor(descriptor);
    }

    void send(String message) {
        if (!"connected".equals(status)) throw new IllegalStateException("Gabay Bluetooth is disconnected.");
        byte[] bytes = (message + "\n").getBytes(StandardCharsets.UTF_8);
        if (message.isEmpty() || message.contains("\n") || message.contains("\r") || bytes.length > 1025) {
            throw new IllegalArgumentException("Expected one Gabay request up to 1024 bytes.");
        }
        if (writes.size() > 128) throw new IllegalStateException("Bluetooth is busy. Please retry.");
        boolean idle = writes.isEmpty();
        for (int i = 0; i < bytes.length; i += CHUNK) {
            writes.addLast(Arrays.copyOfRange(bytes, i, Math.min(i + CHUNK, bytes.length)));
        }
        if (idle && !writeNext()) throw new IllegalStateException("Could not send the Bluetooth request.");
    }

    @SuppressWarnings("deprecation")
    private boolean writeNext() {
        byte[] data = writes.getFirst();
        try {
            boolean accepted;
            if (Build.VERSION.SDK_INT >= 33) {
                accepted = gatt.writeCharacteristic(rx, data, BluetoothGattCharacteristic.WRITE_TYPE_DEFAULT) == 0;
            } else {
                rx.setWriteType(BluetoothGattCharacteristic.WRITE_TYPE_DEFAULT);
                accepted = rx.setValue(data) && gatt.writeCharacteristic(rx);
            }
            if (accepted) {
                handler.postDelayed(timeout, 5000);
                return true;
            }
        } catch (SecurityException denied) {
            reset("denied", false);
            return false;
        } catch (IllegalStateException unavailable) {
            // A mid-frame failure requires a new link so the peripheral discards that line.
        }
        reset("disconnected", true);
        return false;
    }
}
