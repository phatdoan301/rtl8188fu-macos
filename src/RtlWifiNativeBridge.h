// Interface between RtlWifiDriver.kext (owns the USB adapter) and the experimental RtlWifiNative.kext.
// The two kexts share only this file: neither links against the other.
#ifndef RTL_WIFI_NATIVE_BRIDGE_H
#define RTL_WIFI_NATIVE_BRIDGE_H

#include <stdint.h>
#include <string.h>

#define RTL_NATIVE_BRIDGE_VERSION 1
#define RTL_NATIVE_MAX_BSS        32
#define RTL_NATIVE_MAX_IES        1024
#define RTL_NATIVE_ALL_CHANNELS   0x3ffeu      // bit n = channel n, 1 to 13

#define RTL_NATIVE_DWELL_MS       160          // time spent on a channel: beacons come every 102 ms

// callPlatformFunction names understood by RtlWifiNativeNub
#define RTL_NATIVE_FN_MAC  "RtlWifiNative.Mac"     // param1: uint8_t[6]
#define RTL_NATIVE_FN_SCAN "RtlWifiNative.Scan"    // param1: RtlNativeBssList *, param2: channel mask. Blocks.
// The number goes up with every change of RtlNativeJoin, so that kexts of different builds refuse each other
#define RTL_NATIVE_FN_JOIN "RtlWifiNative.Join2"   // param1: RtlNativeJoin *. Blocks until joined or failed.
#define RTL_NATIVE_FN_LEAVE "RtlWifiNative.Leave"
#define RTL_NATIVE_FN_LINKED "RtlWifiNative.Linked"   // success while the network joined last is still up. param1: RtlNativeLink * or null
// param1: RtlNativeData::Wake, param2: its first argument, param3: RtlNativeData ** (out). The number goes up with the struct.
#define RTL_NATIVE_FN_ATTACH "RtlWifiNative.Attach1"
#define RTL_NATIVE_FN_DETACH "RtlWifiNative.Detach"   // afterwards the driver does not call Wake any more
#define RTL_NATIVE_FN_WORKLOOP "RtlWifiNative.WorkLoop"   // param1 IOWorkLoop *, or null: what the nub's getWorkLoop() returns

struct RtlNativeBss {
    uint8_t  bssid[6];
    uint8_t  channel;
    int8_t   rssiDbm;
    uint16_t beaconInterval;
    uint16_t capability;
    uint16_t ieLen;
    uint8_t  ies[RTL_NATIVE_MAX_IES];
};

struct RtlNativeBssList {
    uint32_t version;
    uint32_t count;
    RtlNativeBss bss[RTL_NATIVE_MAX_BSS];
};

enum RtlNativeJoinStage { kRtlJoinNoAnswer, kRtlJoinRefused, kRtlJoinNoKeys, kRtlJoinDone };

struct RtlNativeLink {
    int32_t  rssiDbm;
    uint32_t mbps;                // 0 = not known yet
    int32_t  mcs;                 // -1 = not an 802.11n rate
};

struct RtlNativeJoin {
    uint8_t  ssid[32];
    uint8_t  ssidLen;
    uint8_t  bssid[6];
    uint8_t  channel;
    uint8_t  encrypted;           // WPA2-PSK with this key, or an open network
    uint8_t  pmk[32];
    uint8_t  mac[6];              // our address on this network
    uint32_t stage;               // out: how far it got, RtlNativeJoinStage
    RtlNativeBss bss;             // out: the network joined
};

// Adds one received beacon or probe response. A network heard again keeps its strongest signal and its most
// complete element list: a probe response carries the name that a hidden network leaves out of its beacons.
static inline void rtlNativeRecord(RtlNativeBssList *l, const uint8_t *bssid, uint8_t channel, int32_t rssiDbm,
                                   uint16_t interval, uint16_t capability, const uint8_t *ies, uint32_t len) {
    uint32_t keep = 0;                                    // whole elements only
    while (keep + 2 <= len && keep + 2 + ies[keep + 1] <= len && keep + 2 + ies[keep + 1] <= RTL_NATIVE_MAX_IES)
        keep += 2u + ies[keep + 1];
    if (!keep || channel < 1 || channel > 13) return;
    if (rssiDbm < -110) rssiDbm = -110;
    if (rssiDbm > -1) rssiDbm = -1;

    uint32_t i = 0;
    while (i < l->count && memcmp(l->bss[i].bssid, bssid, 6) != 0) i++;
    if (i == RTL_NATIVE_MAX_BSS) return;
    RtlNativeBss *b = &l->bss[i];
    const bool added = i == l->count;
    if (added) {
        l->count++;
        memcpy(b->bssid, bssid, 6);
        b->ieLen = 0;
    }
    if (added || rssiDbm > b->rssiDbm) {
        b->rssiDbm = static_cast<int8_t>(rssiDbm);
        b->channel = channel;
    }
    b->beaconInterval = interval;
    b->capability = capability;
    if (keep >= b->ieLen) {
        memcpy(b->ies, ies, keep);
        b->ieLen = static_cast<uint16_t>(keep);
    }
}

#endif
