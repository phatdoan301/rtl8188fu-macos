#ifndef RTL_WIFI_DATA_PLANE_HPP
#define RTL_WIFI_DATA_PLANE_HPP

#include <stdint.h>
#include <stddef.h>
#include <string.h>

namespace rtl8188f {

// RTL8188FU / RTL8723B-gen Registers (Linux rtl8xxxu_regs.h)
static constexpr uint16_t kRegTrxdmaCtrl     = 0x010C;
static constexpr uint16_t kRegHmetfr         = 0x01CF;
static constexpr uint16_t kRegHmebox0        = 0x01D0;
static constexpr uint16_t kRegHmeboxExt0     = 0x01F0;
static constexpr uint16_t kRegRxdmaAggPgTh   = 0x0280;
static constexpr uint16_t kRegRxdmaModeCtrl  = 0x0290;
static constexpr uint16_t kRegRcr            = 0x0608;
static constexpr uint16_t kRegBssid          = 0x0618;
static constexpr uint16_t kRegOfdm0XaAgc1    = 0x0C50;

static constexpr uint32_t kRcrCbssidData     = (1u << 6);
static constexpr uint32_t kRcrCbssidBcn      = (1u << 7);

static constexpr uint8_t  kH2cMediaStatusRpt = 0x01;
static constexpr uint8_t  kH2cKeepAlive      = 0x03;
static constexpr uint8_t  kH2cMacidCfg       = 0x40;
static constexpr uint8_t  kH2cRssiSetting    = 0x42;

// Async USB Ring Sizing
static constexpr uint32_t kTxBeRingSize      = 32;
static constexpr uint32_t kTxHiRingSize      = 16;
// Packets waiting in the driver. Together with the USB ring and the chip's buffer this is about 70 ms of
// upload at 20 Mbps: enough to keep the link busy without a long delay for everything else.
static constexpr uint32_t kTxUrgentQueue     = 64;
static constexpr uint32_t kTxAckQueue        = 64;
static constexpr uint32_t kTxBulkQueue       = 64;
static constexpr uint32_t kTxBulkInflight    = 16;   // the rest of the BE ring is kept for urgent packets
static constexpr uint32_t kTxBufSize         = 2048;
static constexpr uint32_t kRxRingSize        = 16;
static constexpr uint32_t kRxBufSize         = 16384;

// TX Descriptor 40-byte layout constants (rtl8xxxu_txdesc40)
static constexpr uint32_t kTxDescSize        = 40;
static constexpr uint32_t kTxDw1SecCcmp      = 0x00C00000u;
static constexpr uint32_t kTxDw2AggEnable    = (1u << 12);
static constexpr uint32_t kTxDw2AggBreak     = (1u << 16);
static constexpr uint32_t kTxDw2DensityShift = 20;
static constexpr uint32_t kTxDw3UseRate      = (1u << 8);
static constexpr uint32_t kTxDw3HwRts        = (1u << 12) | (1u << 13);   // RTS_CTS_ENABLE | HW_RTS_ENABLE
static constexpr uint32_t kTxDw4Rts24M       = (0x08u << 24);
static constexpr uint32_t kTxDw4RetryLimitEn = (1u << 17);
static constexpr uint32_t kTxDw4DataRateFbAll = (0x1Fu << 8); // TXDESC40_DATA_RATE_FB
static constexpr uint32_t kTxDw8HwSeqEnable  = (1u << 15);

static constexpr uint8_t  kQselBe            = 0x00;
static constexpr uint8_t  kQselBk            = 0x01;
static constexpr uint8_t  kQselVi            = 0x04;
static constexpr uint8_t  kQselVo            = 0x06;
static constexpr uint8_t  kQselMgmt          = 0x12;

// Standard WMM Information Element (7 bytes payload) & 802.11n HT Capabilities IE (26 bytes)

// Real RTL8188FU 1x1 20 MHz HT Capabilities IE (26-byte payload, Tag 45)
// HT Cap Info = 0x002C (20MHz only, Short GI 20MHz, RX STBC 1-stream; NO 40MHz!)
// A-MPDU Params = 0x1B (64 KB max, 4 us spacing)
// Supported MCS Set: MCS 0..7 ONLY (0xFF in byte 0, 0x00 in bytes 1..15)
static constexpr uint8_t kRtl8188fHtCapIe[28] = {
    45, 26,
    0x2C, 0x00,             // HT Capabilities Info (1x1 20MHz + SGI20)
    0x1B,                   // A-MPDU Parameters
    0xFF, 0x00, 0x00, 0x00, // Rx MCS Bitmask (MCS 0-7 ONLY, 1 spatial stream!)
    0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00,
    0x00, 0x00,             // HT Extended Capabilities
    0x00, 0x00, 0x00, 0x00, // Transmit Beamforming Capabilities
    0x00                    // ASEL Capabilities
};

static constexpr uint8_t kWmmInfoIe[9] = {
    0xDD, 0x07, 0x00, 0x50, 0xF2, 0x02, 0x00, 0x01, 0x00
};

static inline void putLe16(uint8_t *p, uint16_t v) {
    p[0] = static_cast<uint8_t>(v & 0xFFu);
    p[1] = static_cast<uint8_t>((v >> 8) & 0xFFu);
}

static inline void putLe32(uint8_t *p, uint32_t v) {
    p[0] = static_cast<uint8_t>(v & 0xFFu);
    p[1] = static_cast<uint8_t>((v >> 8) & 0xFFu);
    p[2] = static_cast<uint8_t>((v >> 16) & 0xFFu);
    p[3] = static_cast<uint8_t>((v >> 24) & 0xFFu);
}

static inline uint16_t getLe16(const uint8_t *p) {
    return static_cast<uint16_t>(p[0] | (static_cast<uint16_t>(p[1]) << 8));
}

static inline uint32_t getLe32(const uint8_t *p) {
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

// Control-Plane Fast Lane + WMM QoS Classifier
// Inspects up to first 42 bytes of Ethernet II frame (zero full-packet copy!).
struct TxClassResult {
    uint8_t tid;
    bool    highPriorityPipe; // true => EP 0x02 (fPipeOut2)
    bool    isControlFastLane; // ARP / DHCP / DNS => AGG_BREAK for instant delivery
};

static inline TxClassResult classifyEthHeader(const uint8_t *hdr, size_t hdrLen) {
    TxClassResult r{0, false, false};
    if (!hdr || hdrLen < 14) return r;
    const uint16_t ethType = static_cast<uint16_t>((hdr[12] << 8) | hdr[13]);

    // ARP (0x0806): always high-priority fast lane
    if (ethType == 0x0806) {
        r.tid = 6; r.highPriorityPipe = true; r.isControlFastLane = true;
        return r;
    }
    if (ethType == 0x0800 && hdrLen >= 24) {
        const uint8_t ihl = static_cast<uint8_t>((hdr[14] & 0x0Fu) * 4u);
        const uint8_t proto = hdr[23];
        // UDP DHCP (67/68) or DNS (53) -> fast lane
        if (proto == 17 && ihl >= 20 && hdrLen >= static_cast<size_t>(14 + ihl + 4)) {
            uint16_t sport = static_cast<uint16_t>((hdr[14 + ihl] << 8) | hdr[14 + ihl + 1]);
            uint16_t dport = static_cast<uint16_t>((hdr[14 + ihl + 2] << 8) | hdr[14 + ihl + 3]);
            if (sport == 67 || sport == 68 || dport == 67 || dport == 68 || sport == 53 || dport == 53) {
                r.tid = 6; r.highPriorityPipe = true; r.isControlFastLane = true;
                return r;
            }
        }
        const uint8_t dscp = static_cast<uint8_t>(hdr[15] >> 2);
        const uint8_t cs = static_cast<uint8_t>(dscp >> 3);
        if (cs >= 6 || dscp == 46) { r.tid = 6; r.highPriorityPipe = true; }
        else if (cs == 4 || cs == 5) { r.tid = 4; r.highPriorityPipe = true; }
        else if (cs == 1) { r.tid = 1; }
    } else if (ethType == 0x86DD && hdrLen >= 16) {
        uint8_t tc = static_cast<uint8_t>(((hdr[14] & 0x0Fu) << 4) | (hdr[15] >> 4));
        uint8_t cs = static_cast<uint8_t>(tc >> 5);
        if (cs >= 6) { r.tid = 6; r.highPriorityPipe = true; }
        else if (cs == 4 || cs == 5) { r.tid = 4; r.highPriorityPipe = true; }
    }
    return r;
}

static inline uint8_t tidToQsel(uint8_t tid) {
    if (tid >= 6) return kQselVo;
    if (tid >= 4) return kQselVi;
    if (tid == 1 || tid == 2) return kQselBk;
    return kQselBe;
}

static inline uint16_t computeTxDescChecksum(const uint8_t *desc) {
    uint16_t sum = 0;
    for (int i = 0; i < 16; ++i) {
        if (i == 14) continue;
        sum ^= getLe16(desc + i * 2);
    }
    return sum;
}

// Guards USB 2.0 512-byte wMaxPacketSize boundary to prevent Realtek TX DMA stall
static inline uint32_t safeUsbBulkOutLen(uint32_t totalLen, uint8_t *buf, size_t bufCap) {
    if ((totalLen & 511u) == 0 && totalLen + 8u <= bufCap) {
        memset(buf + totalLen, 0, 8);
        return totalLen + 8u;
    }
    return totalLen;
}

struct TxDescParams {
    uint16_t frameLen;
    uint32_t secType;       // kTxDw1SecCcmp or 0 (Open network)
    uint8_t  tid;
    bool     isMulticast;
    bool     isQosData;
    bool     allowAmpdu;
    uint8_t  ampduDensity;  // minimum MPDU spacing the AP asks for
    bool     swSeq;         // sequence number from the driver instead of the chip's own counter
    uint16_t seq;
    bool     useDriverRate;
    uint8_t  driverRate;
    uint8_t  macId;
};

static inline void buildTxDesc40(uint8_t *d, const TxDescParams &p) {
    memset(d, 0, kTxDescSize);
    putLe16(d + 0, p.frameLen);
    d[2] = static_cast<uint8_t>(kTxDescSize);
    d[3] = static_cast<uint8_t>(0x80u | 0x08u | 0x04u | (p.isMulticast ? 0x01u : 0x00u));

    const uint8_t qsel = p.isQosData ? tidToQsel(p.tid) : 0u;
    uint32_t dw1 = (static_cast<uint32_t>(p.macId) & 0x7Fu) |
                   (static_cast<uint32_t>(qsel) << 8) |
                   p.secType;
    putLe32(d + 4, dw1);

    uint32_t dw2 = 0;
    if (p.allowAmpdu && p.isQosData && !p.isMulticast) {
        dw2 |= kTxDw2AggEnable | (static_cast<uint32_t>(p.ampduDensity & 7u) << kTxDw2DensityShift);
    } else {
        dw2 |= kTxDw2AggBreak;
    }
    const bool aggregated = (dw2 & kTxDw2AggEnable) != 0;
    putLe32(d + 8, dw2);

    uint32_t dw3 = p.useDriverRate ? kTxDw3UseRate : 0u;
    uint32_t dw4 = p.useDriverRate
        ? (static_cast<uint32_t>(p.driverRate) | (12u << 18) | kTxDw4RetryLimitEn)
        : kTxDw4DataRateFbAll; // firmware picks the rate and may fall back through all of them
    if (aggregated) { dw3 |= kTxDw3HwRts; dw4 |= kTxDw4Rts24M; }  // protects the long burst
    putLe32(d + 12, dw3);
    putLe32(d + 16, dw4);
    if (p.swSeq) putLe32(d + 36, static_cast<uint32_t>(p.seq & 0x0FFFu) << 12);
    else         putLe32(d + 32, kTxDw8HwSeqEnable);
    putLe16(d + 28, computeTxDescChecksum(d));
}

// Zero-copy QoS 802.11 header writer (supports BOTH WPA2 CCMP and Open unencrypted!)
// Returns header length written (42 for CCMP, 34 for Open), so caller copies payload ONCE directly after it.
static inline uint16_t writeQosDataHeader(uint8_t *out,
                                          const uint8_t ethHdr14[14],
                                          const uint8_t apBssid[6],
                                          const uint8_t staMac[6],
                                          bool encrypted,
                                          uint64_t txPn,
                                          uint8_t tid) {
    const uint16_t hlen = encrypted ? 42u : 34u;
    memset(out, 0, hlen);
    out[0] = 0x88;                             // QoS Data
    out[1] = encrypted ? 0x41u : 0x01u;        // To-DS (+ Protected if WPA2)
    memcpy(out + 4,  apBssid,      6);
    memcpy(out + 10, staMac,       6);
    memcpy(out + 16, ethHdr14 + 0, 6);
    out[24] = static_cast<uint8_t>(tid & 0x0Fu);
    out[25] = 0x00;

    uint16_t off = 26;
    if (encrypted) {
        out[26] = static_cast<uint8_t>(txPn & 0xFFu);
        out[27] = static_cast<uint8_t>((txPn >> 8) & 0xFFu);
        out[28] = 0x00;
        out[29] = 0x20; // ExtIV | KeyID 0
        out[30] = static_cast<uint8_t>((txPn >> 16) & 0xFFu);
        out[31] = static_cast<uint8_t>((txPn >> 24) & 0xFFu);
        out[32] = static_cast<uint8_t>((txPn >> 32) & 0xFFu);
        out[33] = static_cast<uint8_t>((txPn >> 40) & 0xFFu);
        off = 34;
    }
    out[off + 0] = 0xAA; out[off + 1] = 0xAA; out[off + 2] = 0x03;
    out[off + 3] = 0x00; out[off + 4] = 0x00; out[off + 5] = 0x00;
    out[off + 6] = ethHdr14[12];
    out[off + 7] = ethHdr14[13];
    return hlen;
}

static inline uint16_t writeLegacyDataHeader(uint8_t *out,
                                             const uint8_t ethHdr14[14],
                                             const uint8_t apBssid[6],
                                             const uint8_t staMac[6],
                                             bool encrypted,
                                             uint64_t txPn) {
    const uint16_t hlen = encrypted ? 40u : 32u;
    memset(out, 0, hlen);
    out[0] = 0x08;                             // Non-QoS Data (for APs without WMM)
    out[1] = encrypted ? 0x41u : 0x01u;        // To-DS (+ Protected if WPA2)
    memcpy(out + 4,  apBssid,      6);
    memcpy(out + 10, staMac,       6);
    memcpy(out + 16, ethHdr14 + 0, 6);

    uint16_t off = 24;
    if (encrypted) {
        out[24] = static_cast<uint8_t>(txPn & 0xFFu);
        out[25] = static_cast<uint8_t>((txPn >> 8) & 0xFFu);
        out[26] = 0x00;
        out[27] = 0x20; // ExtIV | KeyID 0
        out[28] = static_cast<uint8_t>((txPn >> 16) & 0xFFu);
        out[29] = static_cast<uint8_t>((txPn >> 24) & 0xFFu);
        out[30] = static_cast<uint8_t>((txPn >> 32) & 0xFFu);
        out[31] = static_cast<uint8_t>((txPn >> 40) & 0xFFu);
        off = 32;
    }
    out[off + 0] = 0xAA; out[off + 1] = 0xAA; out[off + 2] = 0x03;
    out[off + 3] = 0x00; out[off + 4] = 0x00; out[off + 5] = 0x00;
    out[off + 6] = ethHdr14[12];
    out[off + 7] = ethHdr14[13];
    return hlen;
}

// Ring-0 safe A-MSDU subframe splitter (handles Wi-Fi 5/6/7 routers sending A-MSDU bursts)
struct AmsduSubframe {
    const uint8_t *da;
    const uint8_t *sa;
    uint16_t       etherType;
    const uint8_t *payload;
    uint16_t       payloadLen;
};

static inline uint32_t splitAmsdu(const uint8_t *data, size_t len, AmsduSubframe *out, uint32_t maxOut) {
    uint32_t count = 0;
    size_t pos = 0;
    while (pos + 14 + 8 <= len && count < maxOut) {
        uint16_t msduLen = static_cast<uint16_t>((data[pos + 12] << 8) | data[pos + 13]);
        if (msduLen < 8 || msduLen > 1508 || pos + 14 + msduLen > len) break;
        const uint8_t *llc = data + pos + 14;
        if (llc[0] == 0xAA && llc[1] == 0xAA && llc[2] == 0x03) {
            out[count].da         = data + pos;
            out[count].sa         = data + pos + 6;
            out[count].etherType  = static_cast<uint16_t>((llc[6] << 8) | llc[7]);
            out[count].payload    = llc + 8;
            out[count].payloadLen = static_cast<uint16_t>(msduLen - 8);
            count++;
        }
        size_t adv = 14u + msduLen;
        adv = (adv + 3u) & ~static_cast<size_t>(3u); // 4-byte A-MSDU padding
        if (adv == 0 || pos + adv > len) break;
        pos += adv;
    }
    return count;
}

// Parses HT Operation IE (Tag 61) for secondary channel offset: +1 (HT40+), -1 (HT40-), 0 (HT20)
static inline int8_t parseHtOpSecondaryOffset(const uint8_t *ies, uint16_t ieLen) {
    uint16_t p = 0;
    while (p + 2 <= ieLen) {
        uint8_t tag = ies[p], len = ies[p + 1];
        if (p + 2 + len > ieLen) break;
        if (tag == 61 && len >= 2) {
            uint8_t info1 = ies[p + 3]; // byte 0=primary ch, byte 1=HT info subset 1
            uint8_t sec = info1 & 0x03u;
            bool staChWidth40 = (info1 & 0x04u) != 0;
            if (staChWidth40 && sec == 1) return +1;
            if (staChWidth40 && sec == 3) return -1;
            return 0;
        }
        p = static_cast<uint16_t>(p + 2 + len);
    }
    return 0;
}

// ext holds message bytes 4..7 and is only written to the mailbox when hasExt is set
struct H2cCommand { uint32_t cmd; uint32_t ext; bool hasExt; };

// Block Ack action frames received from the AP (category 3)
struct BaAction {
    // kDelba ends the session for frames from the AP, kDelbaTx the one for our frames
    enum Kind : uint8_t { kNone, kAddbaRequest, kAddbaResponse, kDelba, kDelbaTx } kind;
    uint8_t  token;
    uint8_t  tid;
    bool     immediate;
    uint16_t bufSize;
    uint16_t timeout;
    uint16_t startSeq;
    uint16_t status;        // kAddbaResponse
};

static inline BaAction parseBaAction(const uint8_t *f, uint32_t n) {
    BaAction a{};
    if (!f || n < 26 || f[0] != 0xD0 || (f[1] & 0x40) || f[24] != 3) return a;
    if (f[25] == 0 && n >= 33) {
        const uint16_t param = getLe16(f + 27);
        a.kind      = BaAction::kAddbaRequest;
        a.token     = f[26];
        a.immediate = (param & 0x0002u) != 0;
        a.tid       = static_cast<uint8_t>((param >> 2) & 0x0Fu);
        a.bufSize   = static_cast<uint16_t>(param >> 6);
        a.timeout   = getLe16(f + 29);
        a.startSeq  = static_cast<uint16_t>(getLe16(f + 31) >> 4);
    } else if (f[25] == 1 && n >= 33) {
        const uint16_t param = getLe16(f + 29);
        a.kind      = BaAction::kAddbaResponse;
        a.token     = f[26];
        a.status    = getLe16(f + 27);
        a.immediate = (param & 0x0002u) != 0;
        a.tid       = static_cast<uint8_t>((param >> 2) & 0x0Fu);
        a.bufSize   = static_cast<uint16_t>(param >> 6);
        a.timeout   = getLe16(f + 31);
    } else if (f[25] == 2 && n >= 30) {
        const uint16_t param = getLe16(f + 26);
        a.kind = (param & 0x0800u) ? BaAction::kDelba : BaAction::kDelbaTx;   // initiator bit: sent by the originator
        a.tid  = static_cast<uint8_t>(param >> 12);
    }
    return a;
}

// Answers an ADDBA request: immediate Block Ack, at most 64 buffers, no A-MSDU inside A-MPDU (as Linux does)
static inline uint16_t buildAddbaResponse(uint8_t *out, size_t outCap, const uint8_t apBssid[6],
                                          const uint8_t staMac[6], const BaAction &req, bool accept) {
    if (!out || outCap < 33) return 0;
    memset(out, 0, 33);
    out[0] = 0xD0;
    memcpy(out + 4,  apBssid, 6);
    memcpy(out + 10, staMac,  6);
    memcpy(out + 16, apBssid, 6);
    out[24] = 3; out[25] = 1; out[26] = req.token;
    putLe16(out + 27, accept ? 0 : 37);  // 37 = request declined
    const uint16_t buf = (req.bufSize == 0 || req.bufSize > 64) ? 64 : req.bufSize;
    putLe16(out + 29, static_cast<uint16_t>(0x0002u | ((req.tid & 0x0Fu) << 2) | (buf << 6)));
    putLe16(out + 31, req.timeout);
    return 33;
}

static inline void writeBaActionHeader(uint8_t *out, const uint8_t apBssid[6], const uint8_t staMac[6], uint8_t action) {
    out[0] = 0xD0;
    memcpy(out + 4,  apBssid, 6);
    memcpy(out + 10, staMac,  6);
    memcpy(out + 16, apBssid, 6);
    out[24] = 3; out[25] = action;
}

// Asks the AP for an immediate Block Ack session with 64 buffers for our frames of this TID
static inline uint16_t buildAddbaRequest(uint8_t *out, size_t outCap, const uint8_t apBssid[6],
                                         const uint8_t staMac[6], uint8_t token, uint8_t tid, uint16_t startSeq) {
    if (!out || outCap < 33) return 0;
    memset(out, 0, 33);
    writeBaActionHeader(out, apBssid, staMac, 0);
    out[26] = token;
    putLe16(out + 27, static_cast<uint16_t>(0x0002u | ((tid & 0x0Fu) << 2) | (64u << 6)));
    putLe16(out + 31, static_cast<uint16_t>((startSeq & 0x0FFFu) << 4));
    return 33;
}

// Ends the session for our own frames
static inline uint16_t buildDelba(uint8_t *out, size_t outCap, const uint8_t apBssid[6],
                                  const uint8_t staMac[6], uint8_t tid, uint16_t reason) {
    if (!out || outCap < 30) return 0;
    memset(out, 0, 30);
    writeBaActionHeader(out, apBssid, staMac, 2);
    putLe16(out + 26, static_cast<uint16_t>(0x0800u | ((tid & 0x0Fu) << 12)));
    putLe16(out + 28, reason);
    return 30;
}

// What the AP can take in one aggregate, from its HT Capabilities
struct AmpduLimits { bool ht; uint8_t density; uint32_t lenLimit; };

static inline AmpduLimits parseAmpduLimits(const uint8_t *ies, uint16_t ieLen) {
    AmpduLimits l{};
    for (uint32_t p = 0; ies && p + 2u <= ieLen; p += 2u + ies[p + 1]) {
        if (p + 2u + ies[p + 1] > ieLen) break;
        if (ies[p] != 45 || ies[p + 1] != 26) continue;
        const uint8_t params = ies[p + 4];
        l.ht      = true;
        l.density = static_cast<uint8_t>((params >> 2) & 7u);
        // rtl8xxxu_set_ampdu_factor: one nibble per rate group
        uint32_t cap = 1u << ((params & 3u) + 2u);
        if (cap > 15) cap = 15;
        static const uint8_t kDefault[4] = {0x41, 0xa8, 0x72, 0xb9};
        for (uint32_t i = 0; i < 4; ++i) {
            uint32_t hi = kDefault[i] >> 4, lo = kDefault[i] & 15u;
            if (hi > cap) hi = cap;
            if (lo > cap) lo = cap;
            l.lenLimit |= ((hi << 4) | lo) << (8 * i);
        }
        break;
    }
    return l;
}

// Drops retransmissions of a frame that already arrived (its ACK was lost); same rule as mac80211
class RxDupFilter {
public:
    void reset() { for (uint32_t i = 0; i < 17; ++i) fLast[i] = 0xFFFFFFFFu; }
    // tid 0..15 for QoS data, 16 for non-QoS data
    bool isDuplicate(uint8_t tid, bool retry, uint16_t seqCtrl) {
        if (tid > 16) return false;
        if (retry && fLast[tid] == seqCtrl) return true;
        fLast[tid] = seqCtrl;
        return false;
    }
private:
    uint32_t fLast[17];
};

// Firmware rate-control setup for one AP: rate table id, allowed-rate bitmap
// (bits 0-3 CCK, 4-11 OFDM, 12-19 MCS0-7) and short GI.
struct RaConfig { uint8_t raid; uint32_t mask; bool shortGi; };

// Only allows rates the AP advertises, so a legacy AP is never sent HT frames.
static inline RaConfig buildRaConfig(const uint8_t *ies, uint16_t ieLen) {
    static const uint8_t kRates[12] = {2, 4, 11, 22, 12, 18, 24, 36, 48, 72, 96, 108}; // 500 kb/s units
    uint32_t legacy = 0, mcs = 0;
    bool sgi = false;
    uint32_t p = 0;
    while (ies && p + 2u <= ieLen) {
        const uint8_t tag = ies[p], len = ies[p + 1];
        if (p + 2u + len > ieLen) break;
        const uint8_t *d = ies + p + 2;
        if (tag == 1 || tag == 50) {
            for (uint8_t i = 0; i < len; ++i)
                for (uint8_t r = 0; r < 12; ++r)
                    if ((d[i] & 0x7Fu) == kRates[r]) legacy |= (1u << r);
        } else if (tag == 45 && len == 26) {
            sgi = (d[0] & 0x20u) != 0;
            mcs = d[3];
        }
        p += 2u + len;
    }
    // Table ids and masks as in Linux rtl8xxxu (RATEID_IDX_*, rtl8xxxu_refresh_rate_mask)
    if (mcs) return RaConfig{3, (legacy | (mcs << 12)) & 0x000FF005u, sgi};
    if (legacy & 0xFF0u) {
        return (legacy & 0xFu) ? RaConfig{6, legacy & 0xFF5u, false}
                               : RaConfig{7, legacy & 0xFF0u, false};
    }
    if (legacy) return RaConfig{8, legacy, false};
    return RaConfig{6, 0xFF5u, false}; // no rate elements seen: plain 802.11b/g
}

// How low the firmware may take the rate, by the signal in dB above -100 dBm (rtl8xxxu_refresh_rate_mask). With every rate
// allowed, a few lost frames took it down to 1 or 6 Mbps next to the AP, and it could stay there.
enum class SignalLevel : uint8_t { kWeak, kMedium, kStrong };

static inline SignalLevel nextSignalLevel(SignalLevel now, uint8_t aboveFloor) {
    const uint8_t strong = now == SignalLevel::kStrong ? 50 : 55, medium = now == SignalLevel::kWeak ? 25 : 20;  // hysteresis
    if (aboveFloor > strong) return SignalLevel::kStrong;
    return aboveFloor > medium ? SignalLevel::kMedium : SignalLevel::kWeak;
}

static inline RaConfig limitRates(RaConfig ra, SignalLevel level) {
    uint32_t keep = 0xFFFFFFFFu;
    if (level != SignalLevel::kWeak) {
        const bool strong = level == SignalLevel::kStrong;
        if (ra.raid == 3)                      keep = strong ? 0x000F0000u : 0x000FF000u;   // MCS 4-7, MCS 0-7
        else if (ra.raid == 6 || ra.raid == 7) keep = strong ? 0x00000F00u : 0x00000FF0u;   // 24-54, 6-54 Mbps
    }
    if (ra.mask & keep) ra.mask &= keep;                         // an AP without any of these keeps what it has
    return ra;
}

// Rates at which the chip may answer with ACK and Block Ack (rtl8xxxu_set_basic_rates): the AP's basic
// rates plus 1, 6, 12 and 24 Mbps. Faster answers would not be reliable, and the AP then repeats the data.
struct ResponseRates { uint32_t mask; uint8_t rtsRateSel; };

static inline ResponseRates buildResponseRates(const uint8_t *ies, uint16_t ieLen) {
    static const uint8_t kRates[12] = {2, 4, 11, 22, 12, 18, 24, 36, 48, 72, 96, 108}; // 500 kb/s units
    uint32_t basic = 0, supported = 0, p = 0;
    while (ies && p + 2u <= ieLen) {
        const uint8_t tag = ies[p], len = ies[p + 1];
        if (p + 2u + len > ieLen) break;
        if (tag == 1 || tag == 50) {
            for (uint8_t i = 0; i < len; ++i) {
                const uint8_t v = ies[p + 2 + i];
                for (uint8_t r = 0; r < 12; ++r) {
                    if ((v & 0x7Fu) != kRates[r]) continue;
                    supported |= 1u << r;
                    if (v & 0x80u) basic |= 1u << r;
                }
            }
        }
        p += 2u + len;
    }
    if (!basic) basic = supported ? (supported & (~supported + 1u)) : 1u;  // none marked: the lowest one
    ResponseRates out{(0xFFFF1u & 0x15Fu) | basic, 0};
    for (uint32_t b = basic; b; b >>= 1) out.rtsRateSel++;
    return out;
}

static inline H2cCommand buildH2cMediaStatus(bool connected, uint8_t macId = 0) {
    H2cCommand h{};
    h.cmd = static_cast<uint32_t>(kH2cMediaStatusRpt) |
            (static_cast<uint32_t>(connected ? 1u : 0u) << 8) |
            (static_cast<uint32_t>(macId) << 16);
    return h;
}

static inline H2cCommand buildH2cRaMask(uint8_t macId, bool ht40, const RaConfig &ra) {
    H2cCommand h{};
    h.cmd = static_cast<uint32_t>(kH2cMacidCfg) |
            (static_cast<uint32_t>(macId & 0x7Fu) << 8) |
            (static_cast<uint32_t>((ra.raid & 0x1Fu) | (ra.shortGi ? 0x80u : 0x00u)) << 16) |
            (static_cast<uint32_t>(ht40 ? 1u : 0u) << 24);
    h.ext = ra.mask;
    h.hasExt = true;
    return h;
}

// Signal of the AP for the firmware's rate control (rtl8xxxu_gen2_report_rssi)
static inline H2cCommand buildH2cRssi(uint8_t macId, uint8_t rssi) {
    H2cCommand h{};
    h.cmd = static_cast<uint32_t>(kH2cRssiSetting) | (static_cast<uint32_t>(macId) << 8) |
            (static_cast<uint32_t>(rssi) << 24);
    h.hasExt = true;
    return h;
}

static inline H2cCommand buildH2cKeepAlive(bool enable, uint8_t intervalSec = 10) {
    H2cCommand h{};
    h.cmd = static_cast<uint32_t>(kH2cKeepAlive) |
            (static_cast<uint32_t>(enable ? 1u : 0u) << 8) |
            (static_cast<uint32_t>(intervalSec) << 16);
    return h;
}

} // namespace rtl8188f

#endif /* RTL_WIFI_DATA_PLANE_HPP */
