package com.lakbaykalinga.app;

import java.io.ByteArrayOutputStream;
import java.nio.charset.StandardCharsets;
import java.util.function.Consumer;

/** BLE can split a UTF-8 character or deliver several complete lines in one notification. */
final class BleLines {
    private final ByteArrayOutputStream buffer = new ByteArrayOutputStream();
    private boolean discard;

    void receive(byte[] data, Consumer<String> listener) {
        for (byte value : data) {
            if (value == '\n') {
                if (!discard && buffer.size() > 0) {
                    listener.accept(new String(buffer.toByteArray(), StandardCharsets.UTF_8));
                }
                reset();
            } else if (buffer.size() >= 1024) {
                discard = true;
            } else if (value != '\r') {
                buffer.write(value);
            }
        }
    }

    void reset() {
        buffer.reset();
        discard = false;
    }
}
