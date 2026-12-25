// Messages exchanged with Apple's Wi-Fi control layer (WCL) in macOS 15, traced from AppleBCMWLANCore.
// No kernel dependency, so tests/nativetest.cpp can check it.
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include "../../src/RtlWifiNativeBridge.h"

namespace wcl {

enum : uint32_t {
    kMsgPowerChanged = 0x01,
    kMsgScanResult   = 0xc9,      // BeaconMetaData followed by the information elements
    kMsgScanDone     = 0xed,      // uint32_t, 0 = success
    kMsgSupplicant   = 0x4c,      // SupplicantEvent
    kMsgAssocDone    = 0xd3,      // AssocEvent
    kMsgFirstBeacon  = 0xd4,      // FirstBeaconEvent
    kMsgConnectDone  = 0xd5,      // ConnectEvent
    kMsgJoinAborted  = 0xd6,
    kMsgLinkStatus   = 0xd8,      // LinkEvent
};

enum : uint32_t { kChannel20MHz = 0x02, kChannel2GHz = 0x08, kChannelActive = 0x80 };

static inline uint16_t chanspec20(uint8_t channel) { return static_cast<uint16_t>(0x1000 | channel); }

struct BeaconMetaData {
    uint32_t ieLen;               // 0x00
    uint16_t chanspec;            // 0x04
    uint8_t  ssid[32];            // 0x06
    uint8_t  ssidLen;             // 0x26
    uint8_t  channel;             // 0x27
    uint8_t  pad28;               // 0x28
    uint8_t  bssid[6];            // 0x29
    uint8_t  pad2f;               // 0x2f
    int32_t  rssi;                // 0x30
    int16_t  noise;               // 0x34
    int16_t  snr;                 // 0x36
    uint16_t beaconInterval;      // 0x38
    uint16_t capability;          // 0x3a
    uint32_t flags;               // 0x3c
};
static_assert(sizeof(BeaconMetaData) == 0x40 && offsetof(BeaconMetaData, bssid) == 0x29 &&
              offsetof(BeaconMetaData, rssi) == 0x30 && offsetof(BeaconMetaData, flags) == 0x3c, "BeaconMetaData");
enum : uint32_t { kBeaconValid = 0x2, kBeaconNoiseSnrValid = 0x3000, kBeaconRssiOnChannel = 0x4000 };
enum { kMaxScanResult = sizeof(BeaconMetaData) + RTL_NATIVE_MAX_IES };
static_assert(kMaxScanResult <= 0x840, "WCL rejects longer results");

struct Channel { uint32_t version, number, flags; };       // apple80211_channel

struct SupportedChannels {                                 // apple80211_sup_channel_data
    uint32_t version, count;
    Channel  list[400];
    uint8_t  selector[16];                                 // 0x12c8, set by the caller: band and country filters
};
static_assert(offsetof(SupportedChannels, selector) == 0x12c8, "apple80211_sup_channel_data");

struct ChannelsInfo {                                      // apple80211_channels_info
    uint8_t  reserved0[8];
    char     country[4];                                   // 0x008
    uint16_t count;                                        // 0x00c
    uint16_t chanspec[400];                                // 0x00e
    uint8_t  number[400];                                  // 0x32e
    uint8_t  restricted[400];                              // 0x4be
    uint8_t  radar[400];                                   // 0x64e
    uint8_t  passive[400];                                 // 0x7de
    uint8_t  other[0x2720 - 0x96e];                        // wider and 6 GHz channels, all unused here
};
static_assert(sizeof(ChannelsInfo) == 0x2720 && offsetof(ChannelsInfo, passive) == 0x7de, "apple80211_channels_info");

// 2.4 GHz only. Channels 12 and 13 are listened to but not probed: their use depends on the country.
static inline bool passiveOnly(uint8_t channel) { return channel > 11; }

static inline void fillSupportedChannels(void *out) {
    uint8_t *p = static_cast<uint8_t *>(out);              // leave the caller's selector as it is
    SupportedChannels *s = reinterpret_cast<SupportedChannels *>(p);
    memset(p, 0, offsetof(SupportedChannels, selector));
    s->version = 1;
    s->count = 13;
    for (uint8_t i = 0; i < 13; i++) {
        const uint8_t ch = static_cast<uint8_t>(i + 1);
        s->list[i] = { 1, ch, kChannel20MHz | kChannel2GHz | (passiveOnly(ch) ? 0u : kChannelActive) };
    }
}

// apple80211_channel_data, 16 bytes
static inline void fillCurrentChannel(void *out, uint8_t channel) {
    const Channel c = { 1, channel, kChannel20MHz | kChannel2GHz | kChannelActive };
    const uint32_t version = 1;
    memcpy(out, &version, 4);
    memcpy(static_cast<uint8_t *>(out) + 4, &c, sizeof(c));
}

// apple80211_rssi_data, 0x34 bytes: per antenna from 0xc, combined at 0x1c
static inline void fillRssi(void *out, int32_t dbm) {
    uint32_t d[13] = { 1, 1 };
    d[3] = d[7] = static_cast<uint32_t>(dbm);
    memcpy(out, d, sizeof(d));
}

static inline void fillChannelsInfo(void *out, const char country[2]) {
    ChannelsInfo *c = static_cast<ChannelsInfo *>(out);
    memset(c, 0, sizeof(*c));
    c->country[0] = country[0];
    c->country[1] = country[1];
    c->count = 13;
    for (uint8_t i = 0; i < 13; i++) {
        const uint8_t ch = static_cast<uint8_t>(i + 1);
        c->chanspec[i] = chanspec20(ch);
        c->number[i] = ch;
        c->passive[i] = passiveOnly(ch);
    }
}

// Channels asked for in apple80211ScanRequest: count at 0x54, 12-byte entries from 0x58.
// No list means every channel; a list without a 2.4 GHz channel gives 0.
static inline uint32_t scanChannelMask(const void *request) {
    const uint8_t *r = static_cast<const uint8_t *>(request);
    uint32_t count;
    memcpy(&count, r + 0x54, 4);
    if (count == 0) return RTL_NATIVE_ALL_CHANNELS;
    if (count > 400) return 0;
    uint32_t mask = 0;
    for (uint32_t i = 0; i < count; i++) {
        Channel c;
        memcpy(&c, r + 0x58 + 12 * i, sizeof(c));
        if (c.number >= 1 && c.number <= 13) mask |= 1u << c.number;
    }
    return mask;
}

// WCL expands a Multiple BSSID element (71) into one beacon per network, in a 2 KB buffer, and panics if one does not
// fit. This chip cannot join those extra networks, so the element is left out. Drops a truncated tail as well.
static inline uint32_t copyElements(uint8_t *to, const uint8_t *from, uint32_t len) {
    uint32_t n = 0;
    for (uint32_t i = 0; i + 2 <= len && i + 2 + from[i + 1] <= len; i += 2u + from[i + 1]) {
        if (from[i] == 71) continue;
        memcpy(to + n, from + i, 2u + from[i + 1]);
        n += 2u + from[i + 1];
    }
    return n;
}

// Returns the message length, 0 if the entry cannot be reported.
static inline uint32_t encodeScanResult(const RtlNativeBss &b, uint8_t (&out)[kMaxScanResult]) {
    if (b.ieLen == 0 || b.ieLen > RTL_NATIVE_MAX_IES || b.channel < 1 || b.channel > 13) return 0;
    BeaconMetaData m;
    memset(&m, 0, sizeof(m));
    m.ieLen = copyElements(out + sizeof(m), b.ies, b.ieLen);
    if (m.ieLen == 0) return 0;
    m.chanspec = chanspec20(b.channel);
    m.channel = b.channel;
    for (uint32_t i = 0; i + 2 <= b.ieLen && i + 2 + b.ies[i + 1] <= b.ieLen; i += 2u + b.ies[i + 1]) {
        if (b.ies[i] != 0) continue;
        if (b.ies[i + 1] <= sizeof(m.ssid)) {
            m.ssidLen = b.ies[i + 1];
            memcpy(m.ssid, b.ies + i + 2, m.ssidLen);
        }
        break;
    }
    memcpy(m.bssid, b.bssid, 6);
    m.rssi = b.rssiDbm;
    m.noise = -95;                                         // the chip reports no noise floor
    m.snr = static_cast<int16_t>(b.rssiDbm + 95 > 0 ? b.rssiDbm + 95 : 0);
    m.beaconInterval = b.beaconInterval;
    m.capability = b.capability;
    m.flags = kBeaconValid | kBeaconNoiseSnrValid | kBeaconRssiOnChannel;
    memcpy(out, &m, sizeof(m));
    return static_cast<uint32_t>(sizeof(m)) + m.ieLen;
}

// ---- joining. WCL checks the length of each of these messages.

struct AssocEvent {
    uint16_t status, extended;
    uint8_t  authenticated;       // authStatus is valid
    uint8_t  bssid[6];
    uint8_t  pad0b;
    int32_t  authStatus, authReason, assocStatus, assocReason;
};
struct FirstBeaconEvent { uint16_t status, extended; uint8_t bssid[6]; uint8_t pad0a[2]; int32_t beaconStatus, reason; };
struct ConnectEvent {
    uint16_t status, extended;
    struct { uint8_t bssid[6]; uint8_t pad06[2]; int32_t status, reason; } tried[10];
};
struct LinkEvent { uint8_t bssid[6]; uint8_t up, debouncing; uint32_t reason; };
struct SupplicantEvent { uint32_t status, reason, code, transitionDisabled; uint8_t rest[0x18]; };
static_assert(sizeof(AssocEvent) == 0x1c && offsetof(AssocEvent, authStatus) == 0xc, "apple80211_assoc_event");
static_assert(sizeof(FirstBeaconEvent) == 0x14 && offsetof(FirstBeaconEvent, beaconStatus) == 0xc, "first_beacon_event");
static_assert(sizeof(ConnectEvent) == 0xa4 && offsetof(ConnectEvent, tried[0].status) == 0xc, "connection_complete_event");
static_assert(sizeof(LinkEvent) == 0xc && sizeof(SupplicantEvent) == 0x28, "link and supplicant events");

enum : uint32_t { kLinkUpReason = 0xff, kLinkLost = 9 };         // 9: what Apple's driver reports when it ends a link itself
enum : uint16_t { kStatusFailed = 1, kStatusHandshakeTimeout = 15 };
// The values Apple's driver sends when the keys are in place, and when message 3 never came: usually a wrong password
static inline SupplicantEvent keysDone()   { return { 0xe0820406, 0xe0822c00, 0xffff, 0, {} }; }
static inline SupplicantEvent keysFailed() { return { 0xe0820409, 0xe0822c0f, 0x3f6, 0, {} }; }

struct ExtendedBssInfo {                                   // apple80211_extended_bss_info
    uint32_t version;
    uint16_t rateCount, pad06;
    struct { uint32_t version, mbps, basic; } rates[15];   // 0x008
    uint32_t mcsVersion;                                   // 0x0bc
    uint8_t  mcs[12];                                      // 0x0c0, one bit per MCS
    uint8_t  other[0x1e0 - 0xcc];                          // 802.11ac, ax and be, and the elements sent: unused here
};
static_assert(sizeof(ExtendedBssInfo) == 0x1e0 && offsetof(ExtendedBssInfo, mcsVersion) == 0xbc, "extended_bss_info");

// WCL leaves the network again if it does not get this right after the link comes up
static inline void fillExtendedInfo(void *out, const RtlNativeBss &b) {
    ExtendedBssInfo e;
    memset(&e, 0, sizeof(e));
    for (uint32_t i = 0; i + 2 <= b.ieLen && i + 2 + b.ies[i + 1] <= b.ieLen; i += 2u + b.ies[i + 1]) {
        const uint8_t tag = b.ies[i], len = b.ies[i + 1];
        if (tag == 45) e.mcs[0] = 0xff;                    // 802.11n: the chip has one antenna, MCS 0 to 7
        if (tag != 1 && tag != 50) continue;
        for (uint32_t k = 0; k < len && e.rateCount < 15; k++) {
            const uint8_t r = b.ies[i + 2 + k];
            e.rates[e.rateCount].mbps = (r & 0x7fu) >> 1;
            e.rates[e.rateCount++].basic = r >> 7;
        }
    }
    memcpy(out, &e, sizeof(e));
}

// apple80211AssocCandidates: WCL offers one access point per request. Accepts open networks and WPA2-PSK, which is what
// RtlWifiDriver can join; false for anything else.
static inline bool parseJoin(const void *request, RtlNativeJoin *j) {
    const uint8_t *r = static_cast<const uint8_t *>(request);
    uint32_t auth, owe, ssidLen, keyLen, keyType, count;
    uint16_t chanspec;
    memcpy(&auth, r + 0x14, 4);
    memcpy(&owe, r + 0x18, 4);                                   // encrypted without a password
    memcpy(&ssidLen, r + 0x1c, 4);
    memcpy(&keyLen, r + 0x44, 4);                                // apple80211_key at 0x40
    memcpy(&keyType, r + 0x48, 4);
    memcpy(&count, r + 0x214, 4);
    memcpy(&chanspec, r + 0x228, 2);
    memset(j, 0, sizeof(*j));
    if (count == 0 || ssidLen == 0 || ssidLen > sizeof(j->ssid)) return false;
    j->channel = static_cast<uint8_t>(chanspec);
    if ((chanspec & 0xc000) || j->channel < 1 || j->channel > 13) return false;       // 2.4 GHz only
    if (auth == 0x8) {                                           // WPA2-PSK
        if (keyType != 6 || keyLen != sizeof(j->pmk)) return false;                   // 6 = PMK
        j->encrypted = 1;
        memcpy(j->pmk, r + 0x50, sizeof(j->pmk));
    } else if (auth != 0 || owe != 0 || keyLen != 0) {
        return false;
    }
    j->ssidLen = static_cast<uint8_t>(ssidLen);
    memcpy(j->ssid, r + 0x20, ssidLen);
    memcpy(j->bssid, r + 0x21c, 6);
    return true;
}

// macOS names interfaces by MAC address. RtlWifiDriver's Ethernet interface already has the adapter's own one, so with the
// same address this card is given the taken name (en0) again and again and never appears. The chip uses
// the changed address too while this card is on a network, see RtlNativeJoin::mac.
static inline void makeSeparateMac(uint8_t *mac) {
    if (mac[0] & 2) mac[5] ^= 0x80;                              // already a local address: differ elsewhere
    else mac[0] |= 2;                                            // locally administered
}

}  // namespace wcl
