package com.lakbaykalinga.app;

import static org.junit.Assert.*;

import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.List;
import org.junit.Test;

public class RideMonitorTest {
    @Test public void splitUtf8AndMultipleFramesKeepTheirBoundaries() {
        List<String> lines = new ArrayList<>();
        BleLines reader = new BleLines();
        byte[] payload = "{\"name\":\"Fuente Osmeña\"}\n{\"data\":2}\n".getBytes(StandardCharsets.UTF_8);
        for (byte value : payload) reader.receive(new byte[]{value}, lines::add);
        reader.receive("a\nb\n".getBytes(StandardCharsets.UTF_8), lines::add);
        assertEquals(Arrays.asList("{\"name\":\"Fuente Osmeña\"}", "{\"data\":2}", "a", "b"), lines);
    }

    @Test public void corruptedFrameAndReconnectNeverLeakPartialMessages() {
        List<String> lines = new ArrayList<>();
        BleLines reader = new BleLines();
        reader.receive(new byte[2048], lines::add);
        reader.receive("cut\nvalid\npartial".getBytes(StandardCharsets.UTF_8), lines::add);
        reader.reset();
        reader.receive("fresh\n".getBytes(StandardCharsets.UTF_8), lines::add);
        assertEquals(Arrays.asList("valid", "fresh"), lines);
    }

    @Test public void onlyConfirmedFreshSelectedBeaconProducesPulses() {
        RideMonitor ride = new RideMonitor();
        ride.select("BEACON02", "ride-A");
        ride.update(5, 11, true, true, true, 5000);
        assertEquals(11, ride.distance(5000));
        assertFalse(ride.arrived(5000));
        ride.update(5, 8, true, false, true, 5010);
        assertFalse(ride.arrived(5010));
        ride.update(5, 7, true, true, false, 5020);
        assertEquals(-1, ride.distance(5020));
        ride.update(20, 10, false, true, true, 5100);
        assertTrue(ride.shouldPulse(5100, true));
        assertFalse(ride.shouldPulse(6099, true));
        assertTrue(ride.shouldPulse(6100, true));
        assertFalse(ride.shouldPulse(7100, true));
        assertEquals(-1, ride.distance(7100));
        ride.update(25, 1, false, true, true, 7200);
        assertFalse(ride.shouldPulse(7200, false));
        assertTrue(ride.shouldPulse(7200, true));
        ride.select("BEACON02", "ride-A");
        assertFalse(ride.shouldPulse(7300, true));
        ride.select("BEACON01", "ride-A");
        assertEquals(-1, ride.distance(7300));
        ride.update(0, 8, true, true, true, 7400);
        assertFalse(ride.arrived(7400));
        ride.update(6, 8, true, true, true, 7500);
        assertTrue(ride.shouldPulse(7500, true));
        ride.disconnect();
        assertFalse(ride.arrived(7501));
        assertFalse(ride.completedBy("ride-B"));
        assertTrue(ride.completedBy("ride-A"));
        ride.select("", "");
        assertFalse(ride.active());
        ride.update(8, 7, true, true, true, 9000);
        assertFalse(ride.shouldPulse(9000, true));
    }
}
