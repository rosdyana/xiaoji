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

package com.xiaoji.wifi;

import android.net.wifi.WifiConfiguration;

import android.os.Parcel;
import android.os.Parcelable;

/**
 * WifiConfiguration as IWifiManager sees it. The framework's WifiConfiguration.CREATOR is {@hide}, so the generated stub cannot name
 * it; this wrapper reads and writes through the real object and the real CREATOR (found by reflection), so the
 * bytes on the wire are the framework's: Parcel.writeTypedObject and readTypedObject carry no class name.
 */
public final class XjWifiConfiguration implements Parcelable {
    private final WifiConfiguration mValue;

    public XjWifiConfiguration(WifiConfiguration value) {
        mValue = value;
    }

    public WifiConfiguration get() {
        return mValue;
    }

    @Override
    public int describeContents() {
        return mValue.describeContents();
    }

    @Override
    public void writeToParcel(Parcel dest, int flags) {
        mValue.writeToParcel(dest, flags);
    }

    public static final Creator<XjWifiConfiguration> CREATOR = new Creator<XjWifiConfiguration>() {
        @Override
        public XjWifiConfiguration createFromParcel(Parcel in) {
            return new XjWifiConfiguration((WifiConfiguration) Real.CREATOR.createFromParcel(in));
        }

        @Override
        public XjWifiConfiguration[] newArray(int size) {
            return new XjWifiConfiguration[size];
        }
    };

    /** The framework's CREATOR; a missing field throws, so a read never returns without consuming the parcel. */
    private static final class Real {
        static final Parcelable.Creator<?> CREATOR = find();

        private static Parcelable.Creator<?> find() {
            try {
                return (Parcelable.Creator<?>) WifiConfiguration.class.getField("CREATOR").get(null);
            } catch (ReflectiveOperationException e) {
                throw new IllegalStateException("WifiConfiguration.CREATOR is not reachable", e);
            }
        }
    }
}
