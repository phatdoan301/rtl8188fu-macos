#pragma once
#include <stddef.h>
#include <stdint.h>

namespace rtl8188f {

// ---------- Aggregated upload (A-MPDU): Block Ack session we start for TID 0 ----------

// While a session is being negotiated all data waits in the driver, because the AP counts from the
// sequence number in the request. If the AP refuses or stays silent, data goes on without aggregation.
class TxBaSession {
public:
    static constexpr uint32_t kResponseMs   = 100;
    static constexpr uint16_t kMinBuffer    = 20;    // the chip puts up to 20 frames in one aggregate (0x04ca)
    static constexpr uint32_t kRetryTicks   = 5;     // watchdog ticks of 2 s
    static constexpr uint32_t kSlowTicks    = 30;    // after kFastTries failures in a row
    static constexpr uint32_t kFastTries    = 3;
    enum class Result : uint8_t { kIgnored, kStarted, kRefused };

    void reset(bool supported) { fState = supported ? kIdle : kOff; fWait = fFailures = 0; }
    bool wantsStart() const { return fState == kIdle && fWait == 0; }
    bool waiting() const { return fState == kWaiting; }
    bool active() const { return fState == kActive; }
    uint8_t state() const { return fState; }

    uint8_t begin() { fState = kWaiting; return ++fToken; }

    // kRefused with status 0 means that the AP did open a session we cannot use: it has to be ended
    Result onResponse(uint8_t token, uint8_t tid, uint16_t status, bool immediate, uint16_t bufSize) {
        if (fState != kWaiting || token != fToken || tid != 0) return Result::kIgnored;
        if (status != 0 || !immediate || bufSize < kMinBuffer) { stop(); return Result::kRefused; }
        fState = kActive;
        fFailures = 0;
        return Result::kStarted;
    }

    // Timeout, failed request or end of the session: try again later
    void stop() {
        if (fState == kOff) return;
        fState = kIdle;
        if (fFailures < kFastTries) fFailures++;
        fWait = fFailures < kFastTries ? kRetryTicks : kSlowTicks;
    }

    void tick() { if (fState == kIdle && fWait > 0) fWait--; }

private:
    enum : uint8_t { kOff, kIdle, kWaiting, kActive };
    uint8_t  fState = kOff, fToken = 0;
    uint32_t fWait = 0, fFailures = 0;
};

// ---------- Signal strength and carrier frequency offset ----------

struct PhyStatus {
    bool    hasRssi;
    int32_t rssiDbm;
    bool    hasCfo;       // OFDM and HT frames only
    int8_t  cfoTail;
};

// PHY status in front of a received frame (struct rtl8723au_phy_stats, rtl8188f_cck_rssi)
static inline PhyStatus parsePhyStatus(const uint8_t *d, uint32_t len, uint32_t rxRate) {
    PhyStatus s{};
    if (!d || len < 16) return s;
    if (rxRate >= 4) {
        s.hasRssi = s.hasCfo = true;
        s.rssiDbm = static_cast<int32_t>(d[4] >> 1) - 110;
        s.cfoTail = static_cast<int8_t>(d[9]);
        return s;
    }
    const int32_t vga = d[5] & 0x1f;
    s.hasRssi = true;
    switch (d[5] >> 5) {
    case 7:  s.rssiDbm = vga <= 27 ? -100 + 2 * (27 - vga) : -100; break;
    case 5:  s.rssiDbm = -74 + 2 * (21 - vga); break;
    case 3:  s.rssiDbm = -60 + 2 * (20 - vga); break;
    case 1:  s.rssiDbm = -44 + 2 * (19 - vga); break;
    default: s.hasRssi = false; break;
    }
    return s;
}

// Average over the frames of our AP
class SignalAverage {
public:
    void reset() { fSamples = false; fScaled = 0; }
    void add(int32_t dbm) {
        if (!fSamples) { fScaled = dbm * 16; fSamples = true; }
        else           { fScaled += (dbm * 16 - fScaled) / 8; }
    }
    bool    valid() const { return fSamples; }
    int32_t dbm() const { return fScaled / 16; }
    // Signal above -100 dBm, the form the firmware expects (rtl8xxxu_signal_to_snr)
    uint8_t aboveFloor() const {
        const int32_t v = dbm() + 100;
        return static_cast<uint8_t>(v < 0 ? 0 : (v > 100 ? 100 : v));
    }
private:
    bool    fSamples = false;
    int32_t fScaled = 0;
};

// A rate as the chip numbers them: 0-11 are 1 to 54 Mbps, 12-19 are MCS 0-7
struct LinkRate {
    uint8_t index = 0xff;                                        // unknown
    bool    shortGi = false;

    int32_t mcs() const { return index >= 12 && index < 20 ? index - 12 : -1; }
    uint32_t mbps() const {                                      // 20 MHz, one stream, rounded down
        static const uint8_t kLegacy[12] = {1, 2, 5, 11, 6, 9, 12, 18, 24, 36, 48, 54};
        static const uint8_t kLong[8]  = {6, 13, 19, 26, 39, 52, 58, 65};
        static const uint8_t kShort[8] = {7, 14, 21, 28, 43, 57, 65, 72};
        if (index < 12) return kLegacy[index];
        return mcs() < 0 ? 0 : (shortGi ? kShort : kLong)[mcs()];
    }
};

// The firmware's message about the rate it now sends at (rtl8723bu_c2h, C2H_8723B_RA_REPORT). False: another message.
static inline bool parseRateReport(const uint8_t *p, uint32_t len, LinkRate &out) {
    if (len < 3 || p[0] != 0x0c || (p[2] & 0x7f) > 19) return false;
    out.index = p[2] & 0x7f;
    out.shortGi = (p[2] & 0x80) != 0;
    return true;
}

// Keeps our crystal on the frequency of the AP (rtl8xxxu_track_cfo). One step per call at most.
class CfoTracker {
public:
    void begin(uint8_t defaultCap) {
        fCap = defaultCap & 0x3f; fAtc = true; fAdjust = true; fFresh = false; fKhz = 0;
    }
    void add(int8_t tail) { fTail = tail; fFresh = true; }

    // Returns true if capacitor() and atc() should be written to the chip
    bool update() {
        if (!fFresh) return false;
        fFresh = false;
        fKhz = static_cast<int32_t>((fTail * 3125) / 10) >> 7;
        const int32_t mag = fKhz < 0 ? -fKhz : fKhz;
        if (fAdjust) { if (mag < kLow)  fAdjust = false; }
        else         { if (mag > kHigh) fAdjust = true; }
        if (!fAdjust) return false;
        if (fKhz > kLow && fCap < 0x3f)    fCap++;
        else if (fKhz < -kLow && fCap > 0) fCap--;
        fAtc = mag >= kAtc;
        return true;
    }
    uint8_t capacitor() const { return fCap; }
    bool    atc() const { return fAtc; }
    int32_t khz() const { return fKhz; }

private:
    static constexpr int32_t kHigh = 20, kLow = 10, kAtc = 80;   // kHz
    uint8_t fCap = 0;
    bool    fAtc = true, fAdjust = true, fFresh = false;
    int8_t  fTail = 0;
    int32_t fKhz = 0;
};

} // namespace rtl8188f
