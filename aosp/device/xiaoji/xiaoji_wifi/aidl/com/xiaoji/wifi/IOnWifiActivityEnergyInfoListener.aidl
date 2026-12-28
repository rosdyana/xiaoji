// Copy of packages/modules/Wifi/framework/java/android/net/wifi/IOnWifiActivityEnergyInfoListener.aidl (android13-release).
package com.xiaoji.wifi;

import android.os.connectivity.WifiActivityEnergyInfo;

/** @hide */
@Descriptor(value="android.net.wifi.IOnWifiActivityEnergyInfoListener")
oneway interface IOnWifiActivityEnergyInfoListener
{
    void onWifiActivityEnergyInfo(in WifiActivityEnergyInfo info);
}
