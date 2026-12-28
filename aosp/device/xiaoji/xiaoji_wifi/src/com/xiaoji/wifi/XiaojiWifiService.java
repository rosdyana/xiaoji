package com.xiaoji.wifi;

import android.content.ContentResolver;
import android.content.Context;
import android.content.Intent;
import android.content.pm.PackageManager;
import android.database.ContentObserver;
import android.net.DhcpInfo;
import android.net.Network;
import android.net.wifi.ScanResult;
import android.net.wifi.SoftApConfiguration;
import android.net.wifi.SupplicantState;
import android.net.wifi.WifiConfiguration;
import android.net.wifi.WifiInfo;
import android.net.wifi.WifiManager;
import android.os.Binder;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.os.Parcelable;
import android.os.RemoteException;
import android.os.SystemClock;
import android.os.SystemProperties;
import android.os.UserHandle;
import android.os.connectivity.WifiActivityEnergyInfo;
import android.provider.DeviceConfig;
import android.provider.Settings;
import android.util.Log;

import com.android.server.SystemService;

import java.io.FileDescriptor;
import java.io.PrintWriter;
import java.lang.reflect.Method;
import java.net.InetAddress;
import java.net.UnknownHostException;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.Collections;
import java.util.List;

/**
 * xiaoji's Wi-Fi service (docs/network.md, N3b and N3c). Wi-Fi is on or off. The "XiaoJi" network is connected while
 * Wi-Fi is on, the engine's network is up (xiaoji.net.up, set by xiaoji_netd's property thread through the sysprops
 * transaction) and airplane mode is off. Connected means one NetworkAgent (XiaojiNetwork). Nothing here runs on a
 * timer: the property and the airplane setting are observed, and every answer is computed on the caller's thread.
 */
public final class XiaojiWifiService extends XiaojiWifiStubBase {
    private static final String TAG = "XiaojiWifi";
    private static final String PERMISSION_NETWORK_SETTINGS = "android.permission.NETWORK_SETTINGS";
    private static final String PERMISSION_CHANGE_WIFI_STATE = "android.permission.CHANGE_WIFI_STATE";
    private static final String PERMISSION_DUMP = "android.permission.DUMP";
    /** The engine's switch, published by the engine (props_set) and read through xiaoji_netd's property thread. */
    private static final String PROP_NET_UP = "xiaoji.net.up";
    /** Settings.Global.CAPTIVE_PORTAL_MODE: 0 is NetworkMonitor's "validation disabled" (no probe, no Google). */
    private static final String CAPTIVE_PORTAL_MODE = "captive_portal_mode";
    private static final int CAPTIVE_PORTAL_MODE_IGNORE = 0;
    /** DataStallUtils: DNS only, so NetworkMonitor runs no TCP poll at idle. */
    private static final String DEVICE_CONFIG_NAMESPACE = "connectivity";
    private static final String DATA_STALL_KEY = "data_stall_evaluation_type";
    private static final String DATA_STALL_DNS_ONLY = "1";
    /** IActionListener.onFailure reason for WifiManager's ERROR. */
    private static final int REASON_ERROR = 0;
    /** WifiManager.WIFI_AP_STATE_DISABLED. */
    private static final int WIFI_AP_STATE_DISABLED = 11;
    /** WifiManager's five signal levels over -100..-55 dBm (WifiManager.calculateSignalLevel). */
    private static final int RSSI_MIN = -100;
    private static final int RSSI_MAX = -55;
    private static final int SIGNAL_LEVELS = 5;
    /** The factory MAC of the device, as the Settings About page shows it. */
    private static final String FACTORY_MAC = "02:58:69:61:6f:4a";
    /** The connected network (docs/network.md, N3c). */
    private static final String SSID = "XiaoJi";
    private static final String BSSID = "02:58:69:61:6f:4b";
    private static final int CONNECTED_RSSI = -50;
    private static final int LINK_SPEED_MBPS = 300;
    private static final int FREQUENCY_MHZ = 5180;
    private static final String SCAN_CAPABILITIES = "[ESS]";
    private static final String IP_ADDRESS = "10.0.2.15";
    private static final String IP_GATEWAY = "10.0.2.2";
    private static final String IP_DNS = "10.0.2.3";
    private static final String IP_NETMASK = "255.255.255.0";
    private static final String WIFI_SSID_QUOTED = "\"" + SSID + "\"";

    private final Context mContext;
    private final Handler mHandler = new Handler(Looper.getMainLooper());
    /** Written under this lock; read without it. */
    private volatile boolean mWifiEnabled = true;
    /** Set at PHASE_BOOT_COMPLETED: nothing connects before ConnectivityService and the settings are up. */
    private volatile boolean mBootCompleted;
    /** The connected state the service has announced; written under this lock, read without it. */
    private volatile boolean mConnected;
    private volatile XiaojiNetwork mNetwork;
    private volatile boolean mReflectionWarned;

    public XiaojiWifiService(Context context) {
        mContext = context;
    }

    /** Called from WifiService (the shadow) for every boot phase. */
    public void onBootPhase(int phase) {
        if (phase == SystemService.PHASE_SYSTEM_SERVICES_READY) {
            mWifiEnabled = Settings.Global.getInt(mContext.getContentResolver(), Settings.Global.WIFI_ON, 1) != 0;
            // Registered before the first read of the property, so a change in between is not lost.
            addSystemPropertiesCallback(() -> mHandler.post(this::refresh));
            mContext.getContentResolver().registerContentObserver(
                    Settings.Global.getUriFor(Settings.Global.AIRPLANE_MODE_ON), false,
                    new ContentObserver(mHandler) {
                        @Override
                        public void onChange(boolean selfChange) {
                            refresh();
                        }
                    });
        } else if (phase == SystemService.PHASE_BOOT_COMPLETED) {
            long ident = Binder.clearCallingIdentity();
            try {
                mBootCompleted = true;
                sendWifiStateChanged(stateOf(mWifiEnabled), WifiManager.WIFI_STATE_DISABLED);
                refresh();
            } finally {
                Binder.restoreCallingIdentity(ident);
            }
        }
    }

    @Override
    public int getWifiEnabledState() {
        return stateOf(mWifiEnabled);
    }

    @Override
    public synchronized boolean setWifiEnabled(String packageName, boolean enable) {
        enforceChangeWifiState("setWifiEnabled");
        if (mWifiEnabled == enable) {
            return true;
        }
        final int previous = stateOf(mWifiEnabled);
        mWifiEnabled = enable;
        long ident = Binder.clearCallingIdentity();
        try {
            Settings.Global.putInt(mContext.getContentResolver(), Settings.Global.WIFI_ON, enable ? 1 : 0);
            sendWifiStateChanged(stateOf(enable), previous);
            refresh();
        } finally {
            Binder.restoreCallingIdentity(ident);
        }
        return true;
    }

    @Override
    public XjWifiInfo getConnectionInfo(String callingPackage, String callingFeatureId) {
        if (!mConnected) {
            WifiInfo info = new WifiInfo.Builder().setNetworkId(-1).build();
            setHidden(info, "setSupplicantState", new Class<?>[] {SupplicantState.class},
                    new Object[] {SupplicantState.DISCONNECTED});
            setHidden(info, "setIsPrimary", new Class<?>[] {boolean.class}, new Object[] {true});
            return new XjWifiInfo(info);
        }
        return new XjWifiInfo(connectedInfo());
    }

    @Override
    public Network getCurrentNetwork() {
        XiaojiNetwork net = mNetwork;
        return mConnected && net != null ? net.network() : null;
    }

    @Override
    public int calculateSignalLevel(int rssi) {
        if (rssi <= RSSI_MIN) {
            return 0;
        }
        if (rssi >= RSSI_MAX) {
            return SIGNAL_LEVELS - 1;
        }
        float inputRange = RSSI_MAX - RSSI_MIN;
        float outputRange = SIGNAL_LEVELS - 1;
        return (int) ((float) (rssi - RSSI_MIN) * outputRange / inputRange);
    }

    @Override
    public XjListSlice getConfiguredNetworks(String packageName, String featureId, boolean callerNetworksOnly) {
        return configuredSlice();
    }

    @Override
    public XjListSlice getPrivilegedConfiguredNetworks(String packageName, String featureId, Bundle extras) {
        return configuredSlice();
    }

    @Override
    public List<ScanResult> getScanResults(String callingPackage, String callingFeatureId) {
        List<ScanResult> results = new ArrayList<>();
        if (mConnected) {
            ScanResult result = new ScanResult();
            result.SSID = SSID;
            result.BSSID = BSSID;
            result.level = CONNECTED_RSSI;
            result.frequency = FREQUENCY_MHZ;
            result.capabilities = SCAN_CAPABILITIES;
            result.timestamp = SystemClock.elapsedRealtime() * 1000L;  // microseconds, as ScanResult
            results.add(result);
        }
        return results;
    }

    @Override
    public void getWifiActivityEnergyInfoAsync(IOnWifiActivityEnergyInfoListener listener) {
        if (listener == null) {
            return;
        }
        try {
            listener.onWifiActivityEnergyInfo((WifiActivityEnergyInfo) null);
        } catch (RemoteException e) {
            Log.w(TAG, "energy info listener is gone", e);
        }
    }

    @Override
    public SoftApConfiguration getSoftApConfiguration() {
        return new SoftApConfiguration.Builder().setSsid(SSID).build();
    }

    @Override
    public boolean setSoftApConfiguration(SoftApConfiguration softApConfig, String packageName) {
        return true;
    }

    @Override
    public int getWifiApEnabledState() {
        return WIFI_AP_STATE_DISABLED;
    }

    @Override
    public String[] getFactoryMacAddresses() {
        return new String[] {FACTORY_MAC};
    }

    @Override
    public DhcpInfo getDhcpInfo(String packageName) {
        DhcpInfo info = new DhcpInfo();
        if (mConnected) {
            info.ipAddress = ipv4(IP_ADDRESS);
            info.gateway = ipv4(IP_GATEWAY);
            info.netmask = ipv4(IP_NETMASK);
            info.dns1 = ipv4(IP_DNS);
            info.dns2 = 0;
            info.serverAddress = ipv4(IP_GATEWAY);
        }
        return info;
    }

    @Override
    public void connect(XjWifiConfiguration config, int netId, IActionListener listener, String packageName) {
        if (isXiaoJi(config == null ? null : config.get()) || (config == null && netId == 0)) {
            answerSuccess(listener);
        } else {
            answerFailure(listener);
        }
    }

    @Override
    public void save(XjWifiConfiguration config, IActionListener listener, String packageName) {
        if (isXiaoJi(config == null ? null : config.get())) {
            answerSuccess(listener);
        } else {
            answerFailure(listener);
        }
    }

    @Override
    public void forget(int netId, IActionListener listener) {
        answerFailure(listener);
    }

    @Override
    public boolean is24GHzBandSupported() {
        return true;
    }

    @Override
    public boolean is5GHzBandSupported() {
        return true;
    }

    /** dumpsys wifi */
    @Override
    protected void dump(FileDescriptor fd, PrintWriter pw, String[] args) {
        if (mContext.checkCallingOrSelfPermission(PERMISSION_DUMP) != PackageManager.PERMISSION_GRANTED) {
            pw.println("Permission Denial: can't dump wifi from pid=" + Binder.getCallingPid());
            return;
        }
        pw.println("XiaojiWifiService (N3c)");
        pw.println("  wifi enabled: " + mWifiEnabled);
        pw.println("  state: " + stateOf(mWifiEnabled));
        pw.println("  engine network up (" + PROP_NET_UP + "): " + SystemProperties.getBoolean(PROP_NET_UP, false));
        pw.println("  airplane mode: " + airplaneMode());
        pw.println("  connected: " + mConnected);
        pw.println("  network: " + (mConnected ? getCurrentNetwork() : null));
        pw.println("  configured networks: " + (mConnected ? 1 : 0));
        pw.println("  scan results: " + (mConnected ? 1 : 0));
    }

    /**
     * Brings the connected state in line with Wi-Fi on, the engine's switch and airplane mode. Called on the property
     * callback, the airplane observer, the Wi-Fi switch and boot completion; a no-op when nothing changed.
     */
    private synchronized void refresh() {
        if (!mBootCompleted) {
            return;
        }
        boolean want = mWifiEnabled && SystemProperties.getBoolean(PROP_NET_UP, false) && !airplaneMode();
        if (want == mConnected) {
            return;
        }
        long ident = Binder.clearCallingIdentity();
        try {
            if (want) {
                ensureValidationSettings();
                if (mNetwork == null) {
                    mNetwork = new XiaojiNetwork(mContext);
                }
                mNetwork.connect(connectedInfo());
            } else if (mNetwork != null) {
                mNetwork.disconnect();
            }
            mConnected = want;
            Log.i(TAG, "XiaoJi " + (want ? "connected" : "disconnected"));
            sendNetworkStateChanged();
            sendBroadcastToAll(WifiManager.SCAN_RESULTS_AVAILABLE_ACTION, WifiManager.EXTRA_RESULTS_UPDATED, true);
            sendBroadcastToAll(WifiManager.CONFIGURED_NETWORKS_CHANGED_ACTION, null, false);
        } catch (RuntimeException e) {
            Log.e(TAG, "cannot " + (want ? "connect" : "disconnect") + " XiaoJi", e);
        } finally {
            Binder.restoreCallingIdentity(ident);
        }
    }

    /**
     * NetworkMonitor's validation is off (captive_portal_mode 0: no probe of any URL) and data stall detection is DNS
     * only, so an idle connected network sends nothing to Google. Written only when it differs.
     */
    private void ensureValidationSettings() {
        ContentResolver cr = mContext.getContentResolver();
        if (Settings.Global.getInt(cr, CAPTIVE_PORTAL_MODE, -1) != CAPTIVE_PORTAL_MODE_IGNORE) {
            Settings.Global.putInt(cr, CAPTIVE_PORTAL_MODE, CAPTIVE_PORTAL_MODE_IGNORE);
            Log.i(TAG, "set " + CAPTIVE_PORTAL_MODE + "=" + CAPTIVE_PORTAL_MODE_IGNORE);
        }
        if (!DATA_STALL_DNS_ONLY.equals(DeviceConfig.getProperty(DEVICE_CONFIG_NAMESPACE, DATA_STALL_KEY))) {
            boolean ok = DeviceConfig.setProperty(DEVICE_CONFIG_NAMESPACE, DATA_STALL_KEY, DATA_STALL_DNS_ONLY,
                    false);
            Log.i(TAG, "set " + DATA_STALL_KEY + "=" + DATA_STALL_DNS_ONLY + " (" + ok + ")");
        }
    }

    private boolean airplaneMode() {
        return Settings.Global.getInt(mContext.getContentResolver(), Settings.Global.AIRPLANE_MODE_ON, 0) != 0;
    }

    /** WifiInfo of the XiaoJi connection. The hidden setters are reached by reflection (setHidden). */
    private WifiInfo connectedInfo() {
        WifiInfo info = new WifiInfo.Builder()
                .setSsid(SSID.getBytes(StandardCharsets.UTF_8))
                .setBssid(BSSID)
                .setRssi(CONNECTED_RSSI)
                .setNetworkId(0)
                .setCurrentSecurityType(WifiInfo.SECURITY_TYPE_OPEN)
                .build();
        setHidden(info, "setLinkSpeed", new Class<?>[] {int.class}, new Object[] {LINK_SPEED_MBPS});
        setHidden(info, "setFrequency", new Class<?>[] {int.class}, new Object[] {FREQUENCY_MHZ});
        setHidden(info, "setMacAddress", new Class<?>[] {String.class}, new Object[] {FACTORY_MAC});
        setHidden(info, "setSupplicantState", new Class<?>[] {SupplicantState.class},
                new Object[] {SupplicantState.COMPLETED});
        setHidden(info, "setIsPrimary", new Class<?>[] {boolean.class}, new Object[] {true});
        try {
            setHidden(info, "setInetAddress", new Class<?>[] {InetAddress.class},
                    new Object[] {InetAddress.getByAddress(new byte[] {10, 0, 2, 15})});
        } catch (UnknownHostException e) {
            Log.w(TAG, "no address for the XiaoJi IP", e);
        }
        return info;
    }

    private XjListSlice configuredSlice() {
        if (!mConnected) {
            return emptySlice();
        }
        WifiConfiguration config = new WifiConfiguration();
        config.SSID = WIFI_SSID_QUOTED;
        config.networkId = 0;
        config.status = WifiConfiguration.Status.CURRENT;
        List<Parcelable> list = new ArrayList<>();
        list.add(new XjWifiConfiguration(config));
        return new XjListSlice(list);
    }

    private static boolean isXiaoJi(WifiConfiguration config) {
        return config != null && WIFI_SSID_QUOTED.equals(config.SSID);
    }

    private static int stateOf(boolean enabled) {
        return enabled ? WifiManager.WIFI_STATE_ENABLED : WifiManager.WIFI_STATE_DISABLED;
    }

    /** An IPv4 address in DhcpInfo's order: the first octet in the low byte. */
    private static int ipv4(String dotted) {
        String[] parts = dotted.split("\\.");
        return Integer.parseInt(parts[0]) | (Integer.parseInt(parts[1]) << 8)
                | (Integer.parseInt(parts[2]) << 16) | (Integer.parseInt(parts[3]) << 24);
    }

    private static XjListSlice emptySlice() {
        return new XjListSlice(Collections.<Parcelable>emptyList());
    }

    private void answerSuccess(IActionListener listener) {
        if (listener == null) {
            return;
        }
        try {
            listener.onSuccess();
        } catch (RemoteException e) {
            Log.w(TAG, "action listener is gone", e);
        }
    }

    private void answerFailure(IActionListener listener) {
        if (listener == null) {
            return;
        }
        try {
            listener.onFailure(REASON_ERROR);
        } catch (RemoteException e) {
            Log.w(TAG, "action listener is gone", e);
        }
    }

    private void enforceChangeWifiState(String method) {
        if (mContext.checkCallingOrSelfPermission(PERMISSION_NETWORK_SETTINGS)
                == PackageManager.PERMISSION_GRANTED) {
            return;
        }
        mContext.enforceCallingOrSelfPermission(PERMISSION_CHANGE_WIFI_STATE, method);
    }

    /** Sticky, to every user, as WifiServiceImpl sends it. The caller must have cleared its identity. */
    private void sendWifiStateChanged(int state, int previousState) {
        Intent intent = new Intent(WifiManager.WIFI_STATE_CHANGED_ACTION);
        intent.addFlags(Intent.FLAG_RECEIVER_REGISTERED_ONLY_BEFORE_BOOT);  // as ConcreteClientModeManager
        intent.putExtra(WifiManager.EXTRA_WIFI_STATE, state);
        intent.putExtra(WifiManager.EXTRA_PREVIOUS_WIFI_STATE, previousState);
        mContext.sendStickyBroadcastAsUser(intent, UserHandle.ALL);
    }

    /**
     * Sticky NETWORK_STATE_CHANGED with no NetworkInfo extra: the Wi-Fi trackers read the connection from WifiInfo
     * (getConnectionInfo), which is the state that changed. Sent on changes only.
     */
    private void sendNetworkStateChanged() {
        Intent intent = new Intent(WifiManager.NETWORK_STATE_CHANGED_ACTION);
        intent.addFlags(Intent.FLAG_RECEIVER_REGISTERED_ONLY_BEFORE_BOOT);
        mContext.sendStickyBroadcastAsUser(intent, UserHandle.ALL);
    }

    private void sendBroadcastToAll(String action, String extra, boolean value) {
        Intent intent = new Intent(action);
        if (extra != null) {
            intent.putExtra(extra, value);
        }
        mContext.sendBroadcastAsUser(intent, UserHandle.ALL);
    }

    /**
     * SystemProperties.addChangeCallback is @hide (not in the system API), so it is reached by reflection. A missing
     * method is logged once; the service then still reads the property at boot and on the other triggers.
     */
    private void addSystemPropertiesCallback(Runnable callback) {
        try {
            Method m = SystemProperties.class.getMethod("addChangeCallback", Runnable.class);
            m.invoke(null, callback);
        } catch (ReflectiveOperationException e) {
            Log.w(TAG, "SystemProperties.addChangeCallback unavailable; xiaoji.net.up is read at boot only", e);
        }
    }

    /** Calls a hidden setter; a missing method is logged once and the default stays. */
    private void setHidden(Object target, String name, Class<?>[] types, Object[] args) {
        try {
            Method m = target.getClass().getMethod(name, types);
            m.invoke(target, args);
        } catch (ReflectiveOperationException e) {
            if (!mReflectionWarned) {
                mReflectionWarned = true;
                Log.w(TAG, "WifiInfo." + name + " unavailable; reporting the default", e);
            }
        }
    }
}
