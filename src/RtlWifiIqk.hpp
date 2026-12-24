#pragma once
#include <stdint.h>

// IQ calibration of the RTL8188F radio (rtl8188fu_phy_iq_calibrate in Linux rtl8xxxu).
// Only the register sequence lives here, so the host tests can run it against a simulated chip.
//
// Io provides: uint8_t read8(uint16_t); uint32_t read32(uint16_t); void write8(uint16_t, uint8_t);
//              void write32(uint16_t, uint32_t); uint32_t readRf(uint8_t); void writeRf(uint8_t, uint32_t);
//              void sleepMs(uint32_t); uint32_t errors();   // failed register accesses so far
namespace rtl8188f {

struct IqkResult {
    bool     applied;      // correction written to the chip
    bool     rxApplied;    // false: only the transmit half succeeded
    bool     restoreFailed;
    int8_t   candidate;    // measurement used (3 = merged), -1 = none
    uint8_t  rounds;
    uint32_t ioErrors;
    uint16_t txX, txY, rxX, rxY;
};

template <typename Io>
class IqCalibrator {
public:
    explicit IqCalibrator(Io &io) : fIo(io) {}

    IqkResult run() {
        IqkResult r{};
        r.candidate = -1;
        const uint32_t err0 = fIo.errors();
        for (int a = 0; a < 4; ++a) for (int b = 0; b < 4; ++b) fRes[a][b] = 0;

        // Everything the calibration changes. If any of it cannot be read, leave the chip alone.
        for (int i = 0; i < 16; ++i) fAdda[i] = fIo.read32(addaReg(i));
        for (int i = 0; i < 3; ++i)  fMac8[i] = fIo.read8(mac8Reg(i));
        fMux = fIo.read32(0x0040);
        for (int i = 0; i < 9; ++i)  fBb[i] = fIo.read32(bbReg(i));
        fPi     = (fIo.read32(0x0820) & (1u << 8)) != 0;
        fGain   = fIo.read32(0x0c50) & 0xffu;
        fPathBb = fIo.read32(0x0948);
        fPathRf = fIo.readRf(0xb0);
        if (fIo.errors() != err0) { r.ioErrors = fIo.errors() - err0; return r; }

        int cand = -1;
        for (int t = 0; t < 3; ++t) {
            measure(t);
            r.rounds = static_cast<uint8_t>(t + 1);
            if (t > 0) restore();
            if (t == 1 && similar(0, 1)) { cand = 0; break; }
            if (t == 2) {
                if (similar(0, 2)) cand = 0;
                else if (similar(1, 2)) cand = 1;
                else if (fRes[3][0] | fRes[3][1] | fRes[3][2] | fRes[3][3]) cand = 3;
            }
        }

        const uint32_t errCal = fIo.errors();
        r.ioErrors = errCal - err0;
        if (r.ioErrors) {                           // a restoring write may be among the failures: repeat it
            restore();
            r.restoreFailed = fIo.errors() != errCal;
        } else if (cand >= 0 && fRes[cand][0]) {
            applyMatrix(cand);
            r.applied   = true;
            r.rxApplied = fRes[cand][2] != 0;
        }
        fIo.write32(0x0948, fPathBb);
        fIo.writeRf(0xb0, fPathRf);
        r.candidate = static_cast<int8_t>(cand);
        if (cand >= 0) {
            r.txX = fRes[cand][0]; r.txY = fRes[cand][1];
            r.rxX = fRes[cand][2]; r.rxY = fRes[cand][3];
        }
        return r;
    }

private:
    static uint16_t addaReg(int i) {
        static const uint16_t k[16] = {0x085c, 0x0e6c, 0x0e70, 0x0e74, 0x0e78, 0x0e7c, 0x0e80, 0x0e84,
                                       0x0e88, 0x0e8c, 0x0ed0, 0x0ed4, 0x0ed8, 0x0edc, 0x0ee0, 0x0eec};
        return k[i];
    }
    static uint16_t mac8Reg(int i) {                // TXPAUSE, BEACON_CTRL, BEACON_CTRL_1
        static const uint16_t k[3] = {0x0522, 0x0550, 0x0551};
        return k[i];
    }
    static uint16_t bbReg(int i) {
        static const uint16_t k[9] = {0x0c04, 0x0c08, 0x0874, 0x0b68, 0x0b6c, 0x0870, 0x0860, 0x0864, 0x0800};
        return k[i];
    }

    void setBits32(uint16_t reg, uint32_t clear, uint32_t set) {
        const uint32_t e = fIo.errors();
        const uint32_t v = fIo.read32(reg);
        if (fIo.errors() == e) fIo.write32(reg, (v & ~clear) | set);   // never write back a failed read
    }
    void iqkMode(bool on) { setBits32(0x0e28, 0xffffff00u, on ? 0x80800000u : 0); }

    void radioSetup(uint32_t rck, uint32_t txpaG2, uint32_t padTxg) {
        const uint32_t e = fIo.errors();
        const uint32_t lut = fIo.readRf(0xef);
        if (fIo.errors() == e) fIo.writeRf(0xef, lut | 0x80000u);
        fIo.writeRf(0x30, rck);
        fIo.writeRf(0x31, 0x0000f);
        fIo.writeRf(0x32, txpaG2);
        fIo.writeRf(0xdf, 0x980);
        fIo.writeRf(0x56, padTxg);
    }

    void oneShot(uint32_t txTone, uint32_t rxTone, uint32_t txPi, uint32_t rxPi, uint32_t rsp) {
        fIo.write32(0x0e30, txTone);
        fIo.write32(0x0e34, rxTone);
        fIo.write32(0x0e38, txPi);
        fIo.write32(0x0e3c, rxPi);
        fIo.write32(0x0e4c, rsp);
        fIo.write32(0x0e48, 0xf9000000u);
        fIo.write32(0x0e48, 0xf8000000u);
        fIo.sleepMs(25);
        iqkMode(false);
        fIo.writeRf(0xdf, 0x180);
    }

    // True if the transmit measurement is usable
    bool txResult(uint32_t &e94, uint32_t &e9c) {
        const uint32_t eac = fIo.read32(0x0eac);
        e94 = fIo.read32(0x0e94);
        e9c = fIo.read32(0x0e9c);
        return !(eac & (1u << 28)) && (e94 & 0x03ff0000u) != 0x01420000u && (e9c & 0x03ff0000u) != 0x00420000u;
    }

    bool txPathA(int t) {
        iqkMode(false);
        radioSetup(0x20000, 0x07ff7, 0x5102a);
        iqkMode(true);
        oneShot(0x18008c1cu, 0x38008c1cu, 0x821403ffu, 0x28160000u, 0x00462911u);
        fLok = fIo.readRf(0x08);
        uint32_t e94, e9c;
        if (!txResult(e94, e9c)) return false;
        iqkMode(false);
        fRes[t][0] = static_cast<uint16_t>((e94 >> 16) & 0x3ffu);
        fRes[t][1] = static_cast<uint16_t>((e9c >> 16) & 0x3ffu);
        return true;
    }

    bool rxPathA(int t) {
        iqkMode(false);
        radioSetup(0x30000, 0xf1173, 0x5102a);
        iqkMode(true);
        fIo.write32(0x0e40, 0x01007c00u);
        fIo.write32(0x0e44, 0x01004800u);
        oneShot(0x10008c1cu, 0x30008c1cu, 0x82160fffu, 0x28160000u, 0x00462911u);
        uint32_t e94, e9c;
        if (!txResult(e94, e9c)) return false;
        fIo.write32(0x0e40, 0x80007c00u | (e94 & 0x3ff0000u) | ((e9c & 0x3ff0000u) >> 16));

        iqkMode(false);
        radioSetup(0x30000, 0xf7ff2, 0x51000);
        iqkMode(true);
        fIo.write32(0x0e44, 0x01004800u);
        oneShot(0x30008c1cu, 0x10008c1cu, 0x82160000u, 0x281613ffu, 0x0046a911u);
        fIo.writeRf(0x08, fLok);                    // reload the LO leakage result
        const uint32_t eac = fIo.read32(0x0eac);
        const uint32_t ea4 = fIo.read32(0x0ea4);
        if ((eac & (1u << 27)) || (ea4 & 0x03ff0000u) == 0x01320000u || (eac & 0x03ff0000u) == 0x00360000u) return false;
        fRes[t][2] = static_cast<uint16_t>((ea4 >> 16) & 0x3ffu);
        fRes[t][3] = static_cast<uint16_t>((eac >> 16) & 0x3ffu);
        return true;
    }

    void measure(int t) {
        for (int i = 0; i < 16; ++i) fIo.write32(addaReg(i), 0x03c00014u);
        fIo.write32(0x0c04, 0x03a05600u);
        fIo.write32(0x0c08, 0x000800e4u);
        fIo.write32(0x0874, 0x25204000u);
        setBits32(0x0520, 0, 0x00ff0000u);          // pause all transmit queues
        iqkMode(true);
        fIo.write32(0x0e40, 0x01007c00u);
        fIo.write32(0x0e44, 0x01004800u);
        for (int i = 0; i < 2 && !txPathA(t); ++i) {}
        for (int i = 0; i < 2 && !rxPathA(t); ++i) {}
        iqkMode(false);
    }

    void restore() {
        if (!fPi) {
            fIo.write32(0x0820, 0x01000000u);
            fIo.write32(0x0828, 0x01000000u);
        }
        for (int i = 0; i < 16; ++i) fIo.write32(addaReg(i), fAdda[i]);
        for (int i = 0; i < 3; ++i)  fIo.write8(mac8Reg(i), fMac8[i]);
        fIo.write32(0x0040, fMux);
        for (int i = 0; i < 9; ++i)  fIo.write32(bbReg(i), fBb[i]);
        fIo.write32(0x0948, fPathBb);
        fIo.writeRf(0xb0, fPathRf);
        setBits32(0x0c50, 0xffu, 0x50);             // rewrite the initial gain so that it takes effect
        setBits32(0x0c50, 0xffu, fGain);
        fIo.write32(0x0e30, 0x01008c00u);
        fIo.write32(0x0e34, 0x01008c00u);
    }

    static int32_t signed10(uint16_t v) { return (v & 0x200u) ? static_cast<int32_t>(v) - 1024 : static_cast<int32_t>(v); }

    // rtl8xxxu_gen2_simularity_compare for one path: true if both measurements agree within 5.
    // Otherwise the usable halves are collected in fRes[3].
    bool similar(int c1, int c2) {
        uint32_t differs = 0;
        int partial = -1;
        for (int i = 0; i < 4; ++i) {
            const int32_t a = (i & 1) ? signed10(fRes[c1][i]) : fRes[c1][i];
            const int32_t b = (i & 1) ? signed10(fRes[c2][i]) : fRes[c2][i];
            const int32_t d = a > b ? a - b : b - a;
            if (d <= 5) continue;
            if (i == 2 && !differs) {
                if (fRes[c1][2] + fRes[c1][3] == 0)      partial = c2;
                else if (fRes[c2][2] + fRes[c2][3] == 0) partial = c1;
                else                                     differs |= 1u << i;
            } else {
                differs |= 1u << i;
            }
        }
        if (differs == 0) {
            if (partial < 0) return true;
            fRes[3][0] = fRes[partial][0];
            fRes[3][1] = fRes[partial][1];
            return false;
        }
        if (!(differs & 0x03u)) { fRes[3][0] = fRes[c1][0]; fRes[3][1] = fRes[c1][1]; }
        if (!(differs & 0x0cu)) { fRes[3][2] = fRes[c1][2]; fRes[3][3] = fRes[c1][3]; }
        return false;
    }

    // rtl8xxxu_fill_iqk_matrix_a. Linux does not mask the first field; a negative X would spill into others.
    void applyMatrix(int c) {
        const uint32_t old = fIo.read32(0x0c80) >> 22;
        const uint32_t x = static_cast<uint32_t>(signed10(fRes[c][0])) * old;
        setBits32(0x0c80, 0x3ffu, (x >> 8) & 0x3ffu);
        setBits32(0x0c4c, 1u << 31, ((x >> 7) & 1u) << 31);

        const uint32_t y = static_cast<uint32_t>(signed10(fRes[c][1])) * old;
        const uint32_t yc = y >> 8;
        setBits32(0x0c94, 0xf0000000u, ((yc & 0x3c0u) >> 6) << 28);
        setBits32(0x0c80, 0x003f0000u, (yc & 0x3fu) << 16);
        setBits32(0x0c4c, 1u << 29, ((y >> 7) & 1u) << 29);

        if (fRes[c][2] == 0) return;                // receive half failed: keep the default
        setBits32(0x0c14, 0x3ffu, fRes[c][2]);
        setBits32(0x0c14, 0xfc00u, (fRes[c][3] & 0x3fu) << 10);
        setBits32(0x0ca0, 0xf0000000u, static_cast<uint32_t>((fRes[c][3] >> 6) & 0xfu) << 28);
    }

    Io      &fIo;
    uint16_t fRes[4][4] = {};
    uint32_t fAdda[16] = {}, fBb[9] = {};
    uint8_t  fMac8[3] = {};
    uint32_t fMux = 0, fGain = 0, fPathBb = 0, fPathRf = 0, fLok = 0;
    bool     fPi = false;
};

} // namespace rtl8188f
