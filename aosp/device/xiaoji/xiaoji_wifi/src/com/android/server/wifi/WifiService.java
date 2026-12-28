/*
 * Copyright (C) 2026 XiaoJI
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *      http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

package com.android.server.wifi;

import android.content.Context;
import android.util.Log;

import com.xiaoji.wifi.XiaojiWifiService;

import com.android.server.SystemService;

/**
 * xiaoji's shadow of the Wi-Fi APEX's WifiService (docs/network.md, N3a, N3b). SystemServer loads this class
 * from SYSTEMSERVERCLASSPATH before the APEX's own copy. It publishes xiaoji's "wifi" binder service (offline view).
 */
public final class WifiService extends SystemService {
    private static final String TAG = "XiaojiWifi";
    private XiaojiWifiService mImpl;

    public WifiService(Context context) {
        super(context);
    }

    @Override
    public void onStart() {
        Log.i(TAG, "WifiService shadow loaded");
        mImpl = new XiaojiWifiService(getContext());
        publishBinderService(Context.WIFI_SERVICE, mImpl);
        Log.i(TAG, "published \"wifi\" (XiaojiWifiService)");
    }

    @Override
    public void onBootPhase(int phase) {
        if (mImpl != null) {
            mImpl.onBootPhase(phase);
        }
        if (phase == PHASE_BOOT_COMPLETED) {
            Log.i(TAG, "WifiService boot completed");
        }
    }
}
