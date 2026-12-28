// Copy of packages/modules/Wifi/framework/java/android/net/wifi/IActionListener.aidl (android13-release).
package com.xiaoji.wifi;

/** @hide */
@Descriptor(value="android.net.wifi.IActionListener")
oneway interface IActionListener
{
    void onSuccess();
    void onFailure(int reason);
}
