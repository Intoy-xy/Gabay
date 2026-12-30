package com.lakbaykalinga.app;

import android.os.Bundle;
import com.getcapacitor.BridgeActivity;

public class MainActivity extends BridgeActivity {
    @Override public void onCreate(Bundle savedInstanceState) {
        registerPlugin(GabayBLEPlugin.class);
        super.onCreate(savedInstanceState);
    }
}
