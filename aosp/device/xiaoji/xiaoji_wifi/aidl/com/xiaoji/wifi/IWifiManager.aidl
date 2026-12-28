// Copy of packages/modules/Wifi/framework/java/android/net/wifi/IWifiManager.aidl (android13-release).
// Transaction codes are declaration order, so the method list and oneway flags are unchanged.
// Changes (see xiaoji_wifi/gen_wifi_stub.py): package com.xiaoji.wifi; @Descriptor keeps the framework's
// name; callbacks never called by xiaoji become IBinder (same wire form); IActionListener and
// IOnWifiActivityEnergyInfoListener are local copies; ParceledListSlice is XjListSlice; WifiConfiguration and
// WifiInfo are XjWifiConfiguration and XjWifiInfo (wrappers: their CREATOR is {@hide}, same wire form); the
// @UnsupportedAppUsage annotations are removed.
/**
 * Copyright (c) 2008, The Android Open Source Project
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

package com.xiaoji.wifi;

import com.xiaoji.wifi.IActionListener;
import com.xiaoji.wifi.IOnWifiActivityEnergyInfoListener;
import com.xiaoji.wifi.XjListSlice;
import com.xiaoji.wifi.XjWifiConfiguration;
import com.xiaoji.wifi.XjWifiInfo;

import android.net.wifi.hotspot2.OsuProvider;
import android.net.wifi.hotspot2.PasspointConfiguration;

import android.net.DhcpInfo;
import android.net.DhcpOption;
import android.net.Network;
import android.net.wifi.CoexUnsafeChannel;
import android.net.wifi.ScanResult;
import android.net.wifi.SoftApConfiguration;
import android.net.wifi.WifiAvailableChannel;
import android.net.wifi.WifiManager;
import android.net.wifi.WifiNetworkSuggestion;
import android.net.wifi.WifiSsid;

import android.os.Bundle;
import android.os.WorkSource;


/**
 * Interface that allows controlling and querying Wi-Fi connectivity.
 *
 * {@hide}
 */
@Descriptor(value="android.net.wifi.IWifiManager")
interface IWifiManager
{
    long getSupportedFeatures();

    oneway void getWifiActivityEnergyInfoAsync(in IOnWifiActivityEnergyInfoListener listener);

    void setScreenOnScanSchedule(in int[] scanScheduleSeconds, in int[] scanType);

    void setOneShotScreenOnConnectivityScanDelayMillis(int delayMs);

    XjListSlice getConfiguredNetworks(String packageName, String featureId, boolean callerNetworksOnly);

    XjListSlice getPrivilegedConfiguredNetworks(String packageName, String featureId, in Bundle extras);

    XjWifiConfiguration getPrivilegedConnectedNetwork(String packageName, String featureId, in Bundle extras);

    Map getAllMatchingFqdnsForScanResults(in List<ScanResult> scanResult);

    void setSsidsAllowlist(String packageName, in List<WifiSsid> ssids);

    List getSsidsAllowlist(String packageName);

    Map getMatchingOsuProviders(in List<ScanResult> scanResult);

    Map getMatchingPasspointConfigsForOsuProviders(in List<OsuProvider> osuProviders);

    int addOrUpdateNetwork(in XjWifiConfiguration config, String packageName, in Bundle extras);

    WifiManager.AddNetworkResult addOrUpdateNetworkPrivileged(in XjWifiConfiguration config, String packageName);

    boolean addOrUpdatePasspointConfiguration(in PasspointConfiguration config, String packageName);

    boolean removePasspointConfiguration(in String fqdn, String packageName);

    List<PasspointConfiguration> getPasspointConfigurations(in String packageName);

    List<XjWifiConfiguration> getWifiConfigsForPasspointProfiles(in List<String> fqdnList);

    void queryPasspointIcon(long bssid, String fileName);

    int matchProviderWithCurrentNetwork(String fqdn);

    boolean removeNetwork(int netId, String packageName);

    boolean removeNonCallerConfiguredNetworks(String packageName);

    boolean enableNetwork(int netId, boolean disableOthers, String packageName);

    boolean disableNetwork(int netId, String packageName);

    void allowAutojoinGlobal(boolean choice);

    void queryAutojoinGlobal(in IBinder listener);

    void allowAutojoin(int netId, boolean choice);

    void allowAutojoinPasspoint(String fqdn, boolean enableAutoJoin);

    void setMacRandomizationSettingPasspointEnabled(String fqdn, boolean enable);

    void setPasspointMeteredOverride(String fqdn, int meteredOverride);

    boolean startScan(String packageName, String featureId);

    List<ScanResult> getScanResults(String callingPackage, String callingFeatureId);

    boolean disconnect(String packageName);

    boolean reconnect(String packageName);

    boolean reassociate(String packageName);

    XjWifiInfo getConnectionInfo(String callingPackage, String callingFeatureId);

    boolean setWifiEnabled(String packageName, boolean enable);

    int getWifiEnabledState();

    void registerDriverCountryCodeChangedListener(
            in IBinder listener, String packageName,
            String featureId);

    void unregisterDriverCountryCodeChangedListener(
            in IBinder listener);

    String getCountryCode(in String packageName, in String featureId);

    void setOverrideCountryCode(String country);

    void clearOverrideCountryCode();

    void setDefaultCountryCode(String country);

    boolean is24GHzBandSupported();

    boolean is5GHzBandSupported();

    boolean is6GHzBandSupported();

    boolean is60GHzBandSupported();

    boolean isWifiStandardSupported(int standard);

    DhcpInfo getDhcpInfo(String packageName);

    void setScanAlwaysAvailable(boolean isAvailable, String packageName);

    boolean isScanAlwaysAvailable();

    boolean acquireWifiLock(IBinder lock, int lockType, String tag, in WorkSource ws);

    void updateWifiLockWorkSource(IBinder lock, in WorkSource ws);

    boolean releaseWifiLock(IBinder lock);

    void initializeMulticastFiltering();

    boolean isMulticastEnabled();

    void acquireMulticastLock(IBinder binder, String tag);

    void releaseMulticastLock(String tag);

    void updateInterfaceIpState(String ifaceName, int mode);

    boolean isDefaultCoexAlgorithmEnabled();

    void setCoexUnsafeChannels(in List<CoexUnsafeChannel> unsafeChannels, int mandatoryRestrictions);

    void registerCoexCallback(in IBinder callback);

    void unregisterCoexCallback(in IBinder callback);

    boolean startSoftAp(in XjWifiConfiguration wifiConfig, String packageName);

    boolean startTetheredHotspot(in SoftApConfiguration softApConfig, String packageName);

    boolean stopSoftAp();

    int startLocalOnlyHotspot(in IBinder callback, String packageName,
                              String featureId, in SoftApConfiguration customConfig, in Bundle extras);

    void stopLocalOnlyHotspot();

    void registerLocalOnlyHotspotSoftApCallback(in IBinder callback, in Bundle extras);

    void unregisterLocalOnlyHotspotSoftApCallback(in IBinder callback, in Bundle extras);

    void startWatchLocalOnlyHotspot(in IBinder callback);

    void stopWatchLocalOnlyHotspot();

    int getWifiApEnabledState();

    XjWifiConfiguration getWifiApConfiguration();

    SoftApConfiguration getSoftApConfiguration();

    boolean setWifiApConfiguration(in XjWifiConfiguration wifiConfig, String packageName);

    boolean setSoftApConfiguration(in SoftApConfiguration softApConfig, String packageName);

    void notifyUserOfApBandConversion(String packageName);

    void enableTdls(String remoteIPAddress, boolean enable);

    void enableTdlsWithMacAddress(String remoteMacAddress, boolean enable);

    String getCurrentNetworkWpsNfcConfigurationToken();

    void enableVerboseLogging(int verbose);

    int getVerboseLoggingLevel();

    void disableEphemeralNetwork(String SSID, String packageName);

    void factoryReset(String packageName);

    Network getCurrentNetwork();

    byte[] retrieveBackupData();

    void restoreBackupData(in byte[] data);

    byte[] retrieveSoftApBackupData();

    SoftApConfiguration restoreSoftApBackupData(in byte[] data);

    void restoreSupplicantBackupData(in byte[] supplicantData, in byte[] ipConfigData);

    void startSubscriptionProvisioning(in OsuProvider provider, in IBinder callback);

    void registerSoftApCallback(in IBinder callback);

    void unregisterSoftApCallback(in IBinder callback);

    void addWifiVerboseLoggingStatusChangedListener(in IBinder listener);

    void removeWifiVerboseLoggingStatusChangedListener(in IBinder listener);

    void addOnWifiUsabilityStatsListener(in IBinder listener);

    void removeOnWifiUsabilityStatsListener(in IBinder listener);

    void registerTrafficStateCallback(in IBinder callback);

    void unregisterTrafficStateCallback(in IBinder callback);

    void registerNetworkRequestMatchCallback(in IBinder callback);

    void unregisterNetworkRequestMatchCallback(in IBinder callback);

    int addNetworkSuggestions(in List<WifiNetworkSuggestion> networkSuggestions, in String packageName,
        in String featureId);

    int removeNetworkSuggestions(in List<WifiNetworkSuggestion> networkSuggestions, in String packageName, int action);

    List<WifiNetworkSuggestion> getNetworkSuggestions(in String packageName);

    String[] getFactoryMacAddresses();

    void setDeviceMobilityState(int state);

    void startDppAsConfiguratorInitiator(in IBinder binder, in String packageName,
        in String enrolleeUri, int selectedNetworkId, int netRole, in IBinder callback);

    void startDppAsEnrolleeInitiator(in IBinder binder, in String configuratorUri,
        in IBinder callback);

    void startDppAsEnrolleeResponder(in IBinder binder, in String deviceInfo, int curve,
        in IBinder callback);

    void stopDppSession();

    void updateWifiUsabilityScore(int seqNum, int score, int predictionHorizonSec);

    oneway void connect(in XjWifiConfiguration config, int netId, in IActionListener listener, in String packageName);

    oneway void save(in XjWifiConfiguration config, in IActionListener listener, in String packageName);

    oneway void forget(int netId, in IActionListener listener);

    void registerScanResultsCallback(in IBinder callback);

    void unregisterScanResultsCallback(in IBinder callback);

    void registerSuggestionConnectionStatusListener(in IBinder listener, String packageName, String featureId);

    void unregisterSuggestionConnectionStatusListener(in IBinder listener, String packageName);

    int calculateSignalLevel(int rssi);

    List<XjWifiConfiguration> getWifiConfigForMatchedNetworkSuggestionsSharedWithUser(in List<ScanResult> scanResults);

    boolean setWifiConnectedNetworkScorer(in IBinder binder, in IBinder scorer);

    void clearWifiConnectedNetworkScorer();

    void setExternalPnoScanRequest(in IBinder binder, in IBinder callback, in List<WifiSsid> ssids, in int[] frequencies, String packageName, String featureId);

    void clearExternalPnoScanRequest();

    void getLastCallerInfoForApi(int api, in IBinder listener);

    /**
     * Return the Map of {@link WifiNetworkSuggestion} and the list of <ScanResult>
     */
    Map getMatchingScanResults(in List<WifiNetworkSuggestion> networkSuggestions, in List<ScanResult> scanResults, String callingPackage, String callingFeatureId);

    void setScanThrottleEnabled(boolean enable);

    boolean isScanThrottleEnabled();

    Map getAllMatchingPasspointProfilesForScanResults(in List<ScanResult> scanResult);

    void setAutoWakeupEnabled(boolean enable);

    boolean isAutoWakeupEnabled();

    void startRestrictingAutoJoinToSubscriptionId(int subId);

    void stopRestrictingAutoJoinToSubscriptionId();

    void setCarrierNetworkOffloadEnabled(int subscriptionId, boolean merged, boolean enabled);

    boolean isCarrierNetworkOffloadEnabled(int subscriptionId, boolean merged);

    void registerSubsystemRestartCallback(in IBinder callback);

    void unregisterSubsystemRestartCallback(in IBinder callback);

    void restartWifiSubsystem();

    void addSuggestionUserApprovalStatusListener(in IBinder listener, String packageName);

    void removeSuggestionUserApprovalStatusListener(in IBinder listener, String packageName);

    void setEmergencyScanRequestInProgress(boolean inProgress);

    void removeAppState(int targetAppUid, String targetApppackageName);

    boolean setWifiScoringEnabled(boolean enabled);

    void flushPasspointAnqpCache(String packageName);

    List<WifiAvailableChannel> getUsableChannels(int band, int mode, int filter);

    boolean isWifiPasspointEnabled();

    void setWifiPasspointEnabled(boolean enabled);

    int getStaConcurrencyForMultiInternetMode();

    boolean setStaConcurrencyForMultiInternetMode(int mode);

    void notifyMinimumRequiredWifiSecurityLevelChanged(int level);

    void notifyWifiSsidPolicyChanged(int policyType, in List<WifiSsid> ssids);

    String[] getOemPrivilegedWifiAdminPackages();

    void replyToP2pInvitationReceivedDialog(int dialogId, boolean accepted, String optionalPin);

    void replyToSimpleDialog(int dialogId, int reply);

    void addCustomDhcpOptions(in WifiSsid ssid, in byte[] oui, in List<DhcpOption> options);

    void removeCustomDhcpOptions(in WifiSsid ssid, in byte[] oui);

    void reportCreateInterfaceImpact(String packageName, int interfaceType, boolean requireNewInterface, in IBinder callback);
}
