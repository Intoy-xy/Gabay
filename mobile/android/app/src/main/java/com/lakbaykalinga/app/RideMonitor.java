package com.lakbaykalinga.app;

/** Native timing uses elapsedRealtime so clock changes and sleep cannot keep a reading fresh. */
final class RideMonitor {
    private String beacon = "";
    private String sessionId = "";
    private long sampleAt;
    private int cm = -1;
    private boolean confirmed;
    private long nextPulseAt;

    boolean active() { return !beacon.isEmpty(); }

    void select(String stop, String session) {
        if (beacon.equals(stop) && sessionId.equals(session)) return;
        beacon = stop;
        sessionId = session;
        nextPulseAt = 0;
        disconnect();
    }

    boolean completedBy(String session) {
        return active() && !sessionId.isEmpty() && sessionId.equals(session);
    }

    void disconnect() {
        cm = -1;
        confirmed = false;
    }

    void update(int cm1, int cm2, boolean arrived1, boolean arrived2, boolean device, long now) {
        if (!active() || !device) {
            disconnect();
            return;
        }
        boolean first = beacon.equals("BEACON01");
        sampleAt = now;
        cm = first ? cm1 : cm2;
        confirmed = first ? arrived1 : arrived2;
    }

    int distance(long now) {
        return cm >= 1 && now - sampleAt <= 1500 ? cm : -1;
    }

    boolean arrived(long now) {
        int distance = distance(now);
        return confirmed && distance >= 1 && distance <= 10;
    }

    boolean shouldPulse(long now, boolean background) {
        if (!background || !arrived(now) || now < nextPulseAt) return false;
        nextPulseAt = now + 1000;
        return true;
    }
}
