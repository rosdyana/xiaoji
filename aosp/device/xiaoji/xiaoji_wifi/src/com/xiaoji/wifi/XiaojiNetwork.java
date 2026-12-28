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

import android.content.Context;
import android.net.LinkAddress;
import android.net.LinkProperties;
import android.net.IpPrefix;
import android.net.Network;
import android.net.NetworkAgent;
import android.net.NetworkAgentConfig;
import android.net.NetworkCapabilities;
import android.net.NetworkScore;
import android.net.RouteInfo;
import android.net.wifi.WifiInfo;
import android.os.HandlerThread;
import android.util.Log;

import java.net.InetAddress;

/**
 * The "XiaoJi" network (docs/network.md, N3c): one NetworkAgent while the Wi-Fi service reports it connected. The
 * agent's callbacks run on a HandlerThread that is otherwise idle in epoll: no timers, no polling. Each connect makes
 * a new agent; disconnect unregisters it.
 */
final class XiaojiNetwork {
    private static final String TAG = "XiaojiWifi";
    private static final String IFACE = "wlan0";
    private static final String ADDRESS = "10.0.2.15";
    private static final String GATEWAY = "10.0.2.2";
    private static final String DNS = "10.0.2.3";
    private static final int RSSI = -50;
    private static final int LINK_KBPS = 50000;
    private static final int LEGACY_SCORE = 60;
    private static final int MTU = 1500;

    private final Context mContext;
    private HandlerThread mThread;
    private NetworkAgent mAgent;
    private Network mNetwork;

    XiaojiNetwork(Context context) {
        mContext = context;
    }

    /** Registers the agent and marks it connected. Returns the agent's Network. */
    synchronized Network connect(WifiInfo info) {
        if (mAgent != null) {
            return mNetwork;
        }
        if (mThread == null) {
            mThread = new HandlerThread("XiaojiNetwork");
            mThread.start();
        }
        NetworkCapabilities nc = new NetworkCapabilities.Builder()
                .addTransportType(NetworkCapabilities.TRANSPORT_WIFI)
                .addCapability(NetworkCapabilities.NET_CAPABILITY_INTERNET)
                .addCapability(NetworkCapabilities.NET_CAPABILITY_NOT_METERED)
                .addCapability(NetworkCapabilities.NET_CAPABILITY_NOT_ROAMING)
                .addCapability(NetworkCapabilities.NET_CAPABILITY_NOT_CONGESTED)
                .addCapability(NetworkCapabilities.NET_CAPABILITY_NOT_SUSPENDED)
                .addCapability(NetworkCapabilities.NET_CAPABILITY_NOT_VCN_MANAGED)
                .addCapability(NetworkCapabilities.NET_CAPABILITY_NOT_RESTRICTED)
                .addCapability(NetworkCapabilities.NET_CAPABILITY_TRUSTED)
                .addCapability(NetworkCapabilities.NET_CAPABILITY_NOT_VPN)
                .setSignalStrength(RSSI)
                .setLinkUpstreamBandwidthKbps(LINK_KBPS)
                .setLinkDownstreamBandwidthKbps(LINK_KBPS)
                .setTransportInfo(info)
                .build();
        NetworkScore score = new NetworkScore.Builder()
                .setLegacyInt(LEGACY_SCORE)
                .setTransportPrimary(true)
                .build();
        NetworkAgentConfig config = new NetworkAgentConfig.Builder()
                .setLegacyType(android.net.ConnectivityManager.TYPE_WIFI)
                .setLegacyTypeName("WIFI")
                .setLegacyExtraInfo("\"XiaoJi\"")
                .build();
        NetworkAgent agent = new NetworkAgent(mContext, mThread.getLooper(), TAG, nc, linkProperties(), score,
                config, null) {
        };
        mAgent = agent;
        mNetwork = agent.register();
        agent.markConnected();
        Log.i(TAG, "network agent registered: " + mNetwork);
        return mNetwork;
    }

    synchronized void disconnect() {
        if (mAgent == null) {
            return;
        }
        mAgent.unregister();
        Log.i(TAG, "network agent unregistered");
        mAgent = null;
        mNetwork = null;
    }

    synchronized Network network() {
        return mNetwork;
    }

    private static LinkProperties linkProperties() {
        LinkProperties lp = new LinkProperties();
        lp.setInterfaceName(IFACE);
        try {
            InetAddress address = InetAddress.getByName(ADDRESS);
            InetAddress gateway = InetAddress.getByName(GATEWAY);
            InetAddress dns = InetAddress.getByName(DNS);
            lp.addLinkAddress(new LinkAddress(address, 24));
            lp.addRoute(new RouteInfo(new IpPrefix("10.0.2.0/24"), null, IFACE, RouteInfo.RTN_UNICAST));
            lp.addRoute(new RouteInfo(new IpPrefix("0.0.0.0/0"), gateway, IFACE, RouteInfo.RTN_UNICAST));
            lp.addDnsServer(dns);
        } catch (java.net.UnknownHostException e) {
            // A literal address never needs a lookup; this cannot happen.
            throw new IllegalStateException(e);
        }
        lp.setMtu(MTU);
        return lp;
    }
}
