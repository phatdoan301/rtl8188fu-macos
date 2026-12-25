#include <cassert>
#include <cstdio>
#include <cstring>
#include <vector>
#include "../src/RtlWifiShared.h"
#include "../src/RtlWifiDataPlane.hpp"
#include "../src/RtlWifiStability.hpp"
#include "../src/RtlWifiCrypto.h"
#include "../src/RtlWifiIqk.hpp"
#include "../src/RtlWifiTxQueue.hpp"
#include "../src/RtlWifiLink.hpp"
#include <cstdlib>
#include <map>

// Simulated chip for the IQ calibration: plain registers plus programmable measurement results
struct FakeRadio {
    std::map<uint16_t, uint32_t> bb;
    std::map<uint8_t, uint32_t> rf;
    int shots = 0, failShots = 0, failAt = -1, accesses = 0, writes = 0;
    uint32_t errs = 0;
    bool rxFails = false;
    bool ok() { if (accesses++ == failAt) { errs++; return false; } return true; }
    uint32_t read32(uint16_t r) {
        if (!ok()) return 0;
        const bool bad = shots <= failShots;
        switch (r) {
        case 0x0e94: return 0x01050000u;
        case 0x0e9c: return 0x03f60000u;
        case 0x0ea4: return 0x01020000u;
        case 0x0eac: return 0x00030000u | (bad ? 1u << 28 : 0) | (rxFails ? 1u << 27 : 0);
        }
        return bb[r];
    }
    uint8_t read8(uint16_t r) { return ok() ? static_cast<uint8_t>(bb[static_cast<uint16_t>(r & ~3)] >> (8 * (r & 3))) : 0; }
    void write32(uint16_t r, uint32_t v) { writes++; if (!ok()) return; bb[r] = v; if (r == 0x0e48 && v == 0xf8000000u) shots++; }
    void write8(uint16_t r, uint8_t v) {
        writes++; if (!ok()) return;
        uint32_t &w = bb[static_cast<uint16_t>(r & ~3)]; const int s = 8 * (r & 3);
        w = (w & ~(0xffu << s)) | (static_cast<uint32_t>(v) << s);
    }
    uint32_t readRf(uint8_t r) { return ok() ? rf[r] : 0; }
    void writeRf(uint8_t r, uint32_t v) { writes++; if (ok()) rf[r] = v & 0xfffff; }
    void sleepMs(uint32_t) {}
    uint32_t errors() { return errs; }
    FakeRadio() {
        bb[0x0820] = 0x01000100; bb[0x0c04] = 0x03a05611; bb[0x0c08] = 0xe4; bb[0x0874] = 0x25004000;
        bb[0x0948] = 0x99000000; bb[0x0c14] = 0x40000100; bb[0x0c4c] = 0x007f037f; bb[0x0c50] = 0x69553420;
        bb[0x0c80] = 0x390000e4; bb[0x0520] = 0x00000f0f; bb[0x0550] = 0x1010; bb[0x0040] = 0x8; bb[0x0800] = 0x83045700;
        rf[0xb0] = 0xff9f0; rf[0xdf] = 0x180;
    }
};

static bool sameOperatingState(FakeRadio &a, FakeRadio &b) {
    for (uint16_t r : {0x085c, 0x0e6c, 0x0e70, 0x0eec, 0x0520, 0x0550, 0x0040, 0x0c04, 0x0c08, 0x0874, 0x0b68, 0x0b6c,
                       0x0870, 0x0860, 0x0864, 0x0800, 0x0948, 0x0c50})
        if (a.bb[r] != b.bb[r]) { std::printf("register %04x: %08x != %08x\n", r, a.bb[r], b.bb[r]); return false; }
    return a.rf[0xb0] == b.rf[0xb0];
}

int main() {
    // 1. ABI v3 packed struct sizes
    assert(sizeof(RtlWifiStatus) == 88);
    assert(sizeof(RtlWifiDiagnostics) == 48);
    assert(sizeof(RtlWifiScanEntry) == 48);
    assert(sizeof(RtlWifiConnectReq) == 112);

    // 2. Control-Plane Fast Lane (ARP/DHCP/DNS) + WMM DSCP routing
    uint8_t arp[42]{}; arp[12] = 0x08; arp[13] = 0x06;
    auto cArp = rtl8188f::classifyEthHeader(arp, sizeof(arp));
    assert(cArp.highPriorityPipe && cArp.isControlFastLane && cArp.tid == 6);

    uint8_t dns[42]{};
    dns[12] = 0x08; dns[13] = 0x00; dns[14] = 0x45; dns[23] = 17; // UDP
    dns[36] = 0x00; dns[37] = 53; // dport 53
    auto cDns = rtl8188f::classifyEthHeader(dns, sizeof(dns));
    assert(cDns.highPriorityPipe && cDns.isControlFastLane);

    // 3. USB 512-byte ZLP boundary guard
    uint8_t zbuf[600]{};
    assert(rtl8188f::safeUsbBulkOutLen(512, zbuf, sizeof(zbuf)) == 520);
    assert(rtl8188f::safeUsbBulkOutLen(516, zbuf, sizeof(zbuf)) == 516);

    // 4. Zero-copy QoS header builder (WPA2 CCMP vs Open Wi-Fi)
    uint8_t bssid[6] = {1,2,3,4,5,6}, sta[6] = {7,8,9,10,11,12}, out[64]{};
    assert(rtl8188f::writeQosDataHeader(out, arp, bssid, sta, true, 99, 6) == 42);
    assert(out[0] == 0x88 && out[1] == 0x41 && out[24] == 6 && out[29] == 0x20);
    assert(rtl8188f::writeQosDataHeader(out, arp, bssid, sta, false, 99, 0) == 34);
    assert(out[0] == 0x88 && out[1] == 0x01);

    // 5. A-MSDU splitter + Ring-0 Fuzz tests (truncated, zero-len, oversized)
    uint8_t amsdu[128]{};
    amsdu[12] = 0; amsdu[13] = 12; // msduLen = 12 (8 LLC + 4 payload)
    amsdu[14] = 0xAA; amsdu[15] = 0xAA; amsdu[16] = 0x03; amsdu[20] = 0x08; amsdu[21] = 0x00;
    rtl8188f::AmsduSubframe subs[4];
    assert(rtl8188f::splitAmsdu(amsdu, 28, subs, 4) == 1 && subs[0].payloadLen == 4 && subs[0].etherType == 0x0800);
    // Fuzz malformed/truncated buffers: must never crash or overrun!
    uint8_t junk[64]; memset(junk, 0xFF, sizeof(junk));
    assert(rtl8188f::splitAmsdu(junk, sizeof(junk), subs, 4) == 0);
    assert(rtl8188f::splitAmsdu(amsdu, 5, subs, 4) == 0);

    // 6. 64-slot RX A-MPDU Reordering Window (in-order, out-of-order, duplicate, gap flush)
    rtl8188f::RtlRxReorderWindow<int> rw;
    rw.reset(0);
    std::vector<int> delivered;
    auto emit = [&](int v) { delivered.push_back(v); };
    assert(rw.insert(10, 10, emit));  // init -> delivers 10
    assert(rw.insert(12, 12, emit));  // buffered (gap at 11)
    assert(!rw.insert(12, 12, emit)); // duplicate rejected
    assert(delivered.size() == 1);
    assert(rw.insert(11, 11, emit));  // fills gap -> delivers 11 AND 12 in order!
    assert(delivered.size() == 3 && delivered[1] == 11 && delivered[2] == 12);
    assert(rw.insert(14, 14, emit));  // gap at 13
    rw.flushAll(emit);                // timeout flush -> delivers 14
    assert(delivered.size() == 4 && delivered[3] == 14 && rw.flushCount() == 1);

    // 7. PMK Cache + Mesh Roam Trigger + PHY RSSI + HT40 Op IE
    rtl8188f::RtlPmkCache cache;
    cache.clear();
    uint8_t ph[20]{1}, pmkIn[32]{7}, pmkOut[32]{};
    cache.store("MeshNet", 7, ph, pmkIn);
    assert(cache.lookup("MeshNet", 7, ph, pmkOut) && rtlcrypto::ct_equal(pmkIn, pmkOut, 32) && cache.hits() == 1);
    assert(rtl8188f::shouldRoamToSibling(-82, -68));
    assert(!rtl8188f::shouldRoamToSibling(-65, -50));

    uint8_t drvInfo[32]{}; drvInfo[4] = 110; drvInfo[9] = 0xF6;
    auto ps = rtl8188f::parsePhyStatus(drvInfo, 32, 12);
    assert(ps.hasRssi && ps.rssiDbm == -55 && ps.hasCfo && ps.cfoTail == -10);
    drvInfo[5] = (5 << 5) | 11;                                             // CCK: LNA 5, VGA 11
    ps = rtl8188f::parsePhyStatus(drvInfo, 32, 3);
    assert(ps.hasRssi && ps.rssiDbm == -54 && !ps.hasCfo);
    drvInfo[5] = 2 << 5;
    assert(!rtl8188f::parsePhyStatus(drvInfo, 32, 3).hasRssi && !rtl8188f::parsePhyStatus(drvInfo, 8, 12).hasRssi);

    uint8_t htOpIe[] = { 61, 22, 6, 0x05, 0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0 }; // HT40+
    assert(rtl8188f::parseHtOpSecondaryOffset(htOpIe, sizeof(htOpIe)) == +1);

    // 8. Hardened RtlWifiCrypto.h KATs
    uint8_t pmk[32];
    rtlcrypto::pbkdf2_pmk("password", reinterpret_cast<const uint8_t *>("IEEE"), 4, pmk);
    static const uint8_t kExpectedPmk[32] = {
        0xf4,0x2c,0x6f,0xc5,0x2d,0xf0,0xeb,0xef,0x9e,0xbb,0x4b,0x90,0xb3,0x8a,0x5f,0x90,
        0x2e,0x83,0xfe,0x1b,0x13,0x5a,0x70,0xe2,0x3a,0xed,0x76,0x2e,0x97,0x10,0xa1,0x2e
    };
    assert(rtlcrypto::ct_equal(pmk, kExpectedPmk, 32));
    rtlcrypto::secure_zero(pmk, sizeof(pmk));
    assert(pmk[0] == 0 && pmk[31] == 0);

    // 9. Verify RTL8188FU 1x1 20MHz HT Cap IE (MCS 0..7 only, no 40MHz, no 2x2 MIMO!)
    assert(sizeof(rtl8188f::kRtl8188fHtCapIe) == 28);
    assert(rtl8188f::kRtl8188fHtCapIe[0] == 45 && rtl8188f::kRtl8188fHtCapIe[1] == 26);
    assert((rtl8188f::kRtl8188fHtCapIe[2] & 0x02) == 0); // 40MHz bit MUST be 0
    assert(rtl8188f::kRtl8188fHtCapIe[5] == 0xFF && rtl8188f::kRtl8188fHtCapIe[6] == 0x00);

    // 10. TX descriptor: firmware picks the rate for normal data, fixed 6M only when asked
    rtl8188f::TxDescParams tp{};
    tp.frameLen = 100; tp.isQosData = true;
    uint8_t desc[40];
    rtl8188f::buildTxDesc40(desc, tp);
    assert((rtl8188f::getLe32(desc + 12) & rtl8188f::kTxDw3UseRate) == 0);
    assert(rtl8188f::getLe32(desc + 16) == 0x1F00u);
    tp.useDriverRate = true; tp.driverRate = 0x04;
    rtl8188f::buildTxDesc40(desc, tp);
    assert((rtl8188f::getLe32(desc + 12) & rtl8188f::kTxDw3UseRate) != 0);
    assert((rtl8188f::getLe32(desc + 16) & 0x7Fu) == 0x04);

    // 11. Rate-control masks follow what the AP advertises
    uint8_t nIes[10 + 6 + 28] = {1, 8, 0x82, 0x84, 0x8B, 0x96, 0x0C, 0x12, 0x18, 0x24,
                                 50, 4, 0x30, 0x48, 0x60, 0x6C, 45, 26, 0x2C, 0x00, 0x1B, 0xFF};
    auto raN = rtl8188f::buildRaConfig(nIes, sizeof(nIes));
    assert(raN.raid == 3 && raN.mask == 0x000FF005u && raN.shortGi);
    auto raG = rtl8188f::buildRaConfig(nIes, 16);          // same AP without the HT element
    assert(raG.raid == 6 && raG.mask == 0xFF5u && !raG.shortGi);
    auto raB = rtl8188f::buildRaConfig(nIes, 0);
    assert(raB.raid == 6 && raB.mask == 0xFF5u);
    const uint8_t bIes[] = {1, 4, 0x82, 0x84, 0x8B, 0x96};
    auto raBOnly = rtl8188f::buildRaConfig(bIes, sizeof(bIes));
    assert(raBOnly.raid == 8 && raBOnly.mask == 0xFu);
    const uint8_t cut[] = {1, 8, 0x82};                    // truncated element must be ignored
    assert(rtl8188f::buildRaConfig(cut, sizeof(cut)).mask == 0xFF5u);
    auto h2c = rtl8188f::buildH2cRaMask(0, false, raN);
    assert(h2c.cmd == 0x00830040u && h2c.ext == 0x000FF005u && h2c.hasExt);
    assert(!rtl8188f::buildH2cMediaStatus(true, 0).hasExt);

    // 11b. The signal decides how low the rate may go, with 5 dB between going up and coming back
    {
        using rtl8188f::SignalLevel;
        const auto next = rtl8188f::nextSignalLevel;
        assert(next(SignalLevel::kWeak, 25) == SignalLevel::kWeak && next(SignalLevel::kWeak, 26) == SignalLevel::kMedium);
        assert(next(SignalLevel::kMedium, 21) == SignalLevel::kMedium && next(SignalLevel::kMedium, 20) == SignalLevel::kWeak);
        assert(next(SignalLevel::kMedium, 55) == SignalLevel::kMedium && next(SignalLevel::kMedium, 56) == SignalLevel::kStrong);
        assert(next(SignalLevel::kStrong, 51) == SignalLevel::kStrong && next(SignalLevel::kStrong, 50) == SignalLevel::kMedium);
        assert(next(SignalLevel::kWeak, 64) == SignalLevel::kStrong && next(SignalLevel::kStrong, 5) == SignalLevel::kWeak);
        assert(rtl8188f::limitRates(raN, SignalLevel::kStrong).mask == 0xF0000u && rtl8188f::limitRates(raN, SignalLevel::kMedium).mask == 0xFF000u);
        assert(rtl8188f::limitRates(raN, SignalLevel::kWeak).mask == raN.mask && rtl8188f::limitRates(raN, SignalLevel::kStrong).raid == 3);
        assert(rtl8188f::limitRates(raG, SignalLevel::kStrong).mask == 0xF00u && rtl8188f::limitRates(raG, SignalLevel::kMedium).mask == 0xFF0u);
        assert(rtl8188f::limitRates(raBOnly, SignalLevel::kStrong).mask == 0xFu);
        const rtl8188f::RaConfig low{3, 0x0000F005u, false};                            // offers MCS 0-3 only
        assert(rtl8188f::limitRates(low, SignalLevel::kStrong).mask == low.mask);       // never left without a rate
    }

    // 12. Reconnect backoff: never gives up, spaced 2, 4, 8, 15, 15 ticks
    rtl8188f::RtlReconnectBackoff bo;
    const int waits[] = {2, 4, 8, 15, 15};
    for (int w : waits) {
        for (int i = 1; i < w; ++i) assert(!bo.tick());
        assert(bo.tick());
        bo.onFailure();
    }
    bo.reset();
    assert(!bo.tick() && bo.tick());

    // 13. ADDBA request parsing and response
    uint8_t req[33]{};
    req[0] = 0xD0; req[24] = 3; req[25] = 0; req[26] = 7;
    rtl8188f::putLe16(req + 27, 0x0002u | (5u << 2) | (256u << 6)); // immediate, TID 5, 256 buffers
    rtl8188f::putLe16(req + 29, 100);
    rtl8188f::putLe16(req + 31, 0x123u << 4);
    auto ba = rtl8188f::parseBaAction(req, sizeof(req));
    assert(ba.kind == rtl8188f::BaAction::kAddbaRequest && ba.token == 7 && ba.tid == 5);
    assert(ba.immediate && ba.bufSize == 256 && ba.timeout == 100 && ba.startSeq == 0x123);
    assert(rtl8188f::parseBaAction(req, 32).kind == rtl8188f::BaAction::kNone);   // truncated
    uint8_t rsp[33];
    assert(rtl8188f::buildAddbaResponse(rsp, sizeof(rsp), bssid, sta, ba, true) == 33);
    assert(rsp[0] == 0xD0 && rsp[24] == 3 && rsp[25] == 1 && rsp[26] == 7);
    assert(memcmp(rsp + 4, bssid, 6) == 0 && memcmp(rsp + 10, sta, 6) == 0);
    assert(rtl8188f::getLe16(rsp + 27) == 0 && rtl8188f::getLe16(rsp + 29) == (0x0002u | (5u << 2) | (64u << 6)));
    assert(rtl8188f::getLe16(rsp + 31) == 100);
    rtl8188f::buildAddbaResponse(rsp, sizeof(rsp), bssid, sta, ba, false);
    assert(rtl8188f::getLe16(rsp + 27) == 37);
    uint8_t delba[30]{};
    delba[0] = 0xD0; delba[24] = 3; delba[25] = 2;
    rtl8188f::putLe16(delba + 26, static_cast<uint16_t>(0x0800u | (5u << 12)));
    auto db = rtl8188f::parseBaAction(delba, sizeof(delba));
    assert(db.kind == rtl8188f::BaAction::kDelba && db.tid == 5);

    // 14. Reorder window driven the way the driver uses it
    using Win = rtl8188f::RtlRxReorderWindow<int>;
    std::vector<int> outv;
    auto put = [&](int v) { outv.push_back(v); };
    Win w; w.begin(100);
    assert(w.insert(98, 98, put));                         // before the session: passed through
    assert(w.insert(101, 101, put) && outv.size() == 1);   // 100 is missing: held
    assert(!w.insert(98, 98, put));                        // session has started: old frames are dropped
    assert(w.insert(100, 100, put));
    assert((outv == std::vector<int>{98, 100, 101}));
    w.insert(104, 104, put); w.insert(105, 105, put); w.insert(107, 107, put);
    w.skipGap(put);                                        // 102 and 103 never come
    assert((outv == std::vector<int>{98, 100, 101, 104, 105}) && w.storedCount() == 1 && w.headSeq() == 106);
    outv.clear();
    w.insert(1000, 1000, put);                             // jump far beyond one window
    assert((outv == std::vector<int>{107}) && w.headSeq() == 1000 - 63);
    w.skipGap(put);
    assert(outv.back() == 1000 && w.headSeq() == 1001 && w.storedCount() == 0);
    outv.clear();                                          // sender restarts numbering: recover, never go deaf
    for (int i = 0; i < 40; ++i) w.insert(static_cast<uint16_t>(5 + i), 5 + i, put);
    assert(outv.size() == 9 && outv.front() == 36 && outv.back() == 44);
    outv.clear(); w.begin(4094);                           // wrap-around at 4096
    for (int s : {4095, 1, 4094, 0}) w.insert(static_cast<uint16_t>(s), s, put);
    assert((outv == std::vector<int>{4094, 4095, 0, 1}));

    // Random shuffles inside the window with duplicates: every frame exactly once, in order
    uint32_t rng = 1;
    auto rnd = [&rng](uint32_t m) { rng = rng * 1103515245u + 12345u; return (rng >> 16) % m; };
    for (int round = 0; round < 200; ++round) {
        const int kN = 300, start = static_cast<int>(rnd(4096));
        std::vector<int> order;
        for (int i = 0; i < kN; ++i) order.push_back(i);
        for (int b = 0; b + 32 <= kN; b += 32)
            for (int i = 31; i > 0; --i) { int j = static_cast<int>(rnd(static_cast<uint32_t>(i + 1))); int t = order[b + i]; order[b + i] = order[b + j]; order[b + j] = t; }
        outv.clear(); w.begin(static_cast<uint16_t>(start));
        for (int i : order) {
            w.insert(static_cast<uint16_t>((start + i) & 0xFFF), i, put);
            if (rnd(5) == 0) assert(!w.insert(static_cast<uint16_t>((start + i) & 0xFFF), i, put));
        }
        assert(static_cast<int>(outv.size()) == kN && w.storedCount() == 0);
        for (int i = 0; i < kN; ++i) assert(outv[static_cast<size_t>(i)] == i);
    }

    // 15. Duplicate filter outside Block Ack sessions
    rtl8188f::RxDupFilter df; df.reset();
    assert(!df.isDuplicate(0, true, 0x10));                // first sighting, even with the retry bit
    assert(df.isDuplicate(0, true, 0x10));
    assert(!df.isDuplicate(1, true, 0x10));                // other TID
    assert(!df.isDuplicate(0, false, 0x10));               // no retry bit
    assert(!df.isDuplicate(0, true, 0x20));

    // 16. IQ calibration: result applied, operating registers restored
    {
        FakeRadio ref, c;
        auto r = rtl8188f::IqCalibrator<FakeRadio>(c).run();
        assert(r.applied && r.rxApplied && r.candidate == 0 && r.rounds == 2 && r.ioErrors == 0);
        assert(r.txX == 0x105 && r.txY == 0x3f6 && r.rxX == 0x102 && r.rxY == 0x003);
        assert(sameOperatingState(c, ref));
        assert(c.bb[0x0c14] == (0x40000000u | (3u << 10) | 0x102u));
        assert((c.bb[0x0c80] & 0x3ffu) == ((0x105u * 0xe4u) >> 8) && (c.bb[0x0c80] >> 22) == 0xe4u);
        assert((c.bb[0x0e28] & 0xffffff00u) == 0);
        // The radio never answers: default correction kept
        FakeRadio dead; dead.failShots = 1000;
        r = rtl8188f::IqCalibrator<FakeRadio>(dead).run();
        assert(!r.applied && sameOperatingState(dead, ref) && dead.bb[0x0c80] == ref.bb[0x0c80] && dead.bb[0x0c14] == ref.bb[0x0c14]);
        // Receive half fails: only the transmit half is applied
        FakeRadio half; half.rxFails = true;
        r = rtl8188f::IqCalibrator<FakeRadio>(half).run();
        assert(r.applied && !r.rxApplied && half.bb[0x0c14] == ref.bb[0x0c14] && sameOperatingState(half, ref));
        // One failing USB access at any position: chip restored and default correction kept, or fully applied
        for (int at = 0; at < c.accesses; ++at) {
            FakeRadio f; f.failAt = at;
            r = rtl8188f::IqCalibrator<FakeRadio>(f).run();
            assert(f.errs == 1 && !r.restoreFailed);
            if (r.rounds == 0) assert(f.writes == 0);
            if (r.ioErrors) assert(!r.applied && f.bb[0x0c80] == ref.bb[0x0c80] && f.bb[0x0c14] == ref.bb[0x0c14]);
            if (r.ioErrors && !sameOperatingState(f, ref)) { std::printf("not restored, failure at %d\n", at); assert(false); }
        }
    }

    // 17. ACK rates: basic rates of the AP plus 1/6/12/24M, never 36M and above unless the AP demands it
    {
        const uint8_t bgn[] = {1, 8, 0x82, 0x84, 0x8b, 0x96, 0x12, 0x24, 0x48, 0x6c, 50, 4, 0x0c, 0x18, 0x30, 0x60};
        auto rr = rtl8188f::buildResponseRates(bgn, sizeof(bgn));
        assert(rr.mask == 0x15f && rr.rtsRateSel == 4);
        const uint8_t gOnly[] = {1, 8, 0x8c, 0x12, 0x98, 0x24, 0xb0, 0x48, 0x60, 0x6c};
        rr = rtl8188f::buildResponseRates(gOnly, sizeof(gOnly));
        assert(rr.mask == 0x151 && rr.rtsRateSel == 9);
        const uint8_t none[] = {1, 2, 0x0c, 0x18};
        rr = rtl8188f::buildResponseRates(none, sizeof(none));
        assert(rr.mask == 0x151 && rr.rtsRateSel == 5);
        assert(rtl8188f::buildResponseRates(nullptr, 0).mask == 0x151);
        assert(rtl8188f::buildResponseRates(bgn, 5).mask == 0x151);        // truncated element
    }

    // 18. Which packets may pass bulk data
    {
        auto ip4 = [](uint8_t proto, uint16_t l4, uint8_t tos = 0) {
            std::vector<uint8_t> f(14 + 20 + l4);
            f[12] = 0x08; f[14] = 0x45; f[15] = tos;
            f[16] = static_cast<uint8_t>((20 + l4) >> 8); f[17] = static_cast<uint8_t>(20 + l4); f[23] = proto;
            if (proto == 6) f[46] = 0x50;
            return f;
        };
        using C = rtl8188f::TxClass;
        auto classify = [](const std::vector<uint8_t> &f) { return rtl8188f::classifyTx(f.data(), f.size() < 96 ? f.size() : 96); };
        auto urgent = [&](const std::vector<uint8_t> &f) { return classify(f).cls == C::kUrgent; };
        auto isAck  = [&](const std::vector<uint8_t> &f) { return classify(f).cls == C::kTcpAck; };
        auto isBulk = [&](const std::vector<uint8_t> &f) { return classify(f).cls == C::kBulk; };
        std::vector<uint8_t> a(42); a[12] = 0x08; a[13] = 0x06;
        assert(urgent(a));
        assert(urgent(ip4(1, 64)) && urgent(ip4(17, 100)) && !urgent(ip4(17, 1200)) && urgent(ip4(17, 1200, 0xb8)));
        auto quic = ip4(17, 60); quic[36] = 443 >> 8; quic[37] = 443 & 0xff;
        assert(!urgent(quic));
        auto ack = ip4(6, 20); ack[47] = 0x10;
        assert(isAck(ack));
        auto other = ack; other[37] = 9;                                    // another port: another connection
        assert(classify(ack).flow == classify(ack).flow && classify(ack).flow != classify(other).flow);
        auto later = ack; later[45] = 77;                                   // newer ACK number: same connection
        assert(classify(ack).flow == classify(later).flow);
        ack[47] = 0x11; assert(isBulk(ack));                                // FIN must not pass data
        ack[47] = 0x14; assert(isBulk(ack));                                // nor RST
        ack[47] = 0x02; assert(urgent(ack));                                // SYN
        ack[47] = 0x12; assert(urgent(ack));
        assert(!urgent(ip4(6, 21)) && !urgent(ip4(6, 1400)));               // TCP data
        auto frag = ip4(17, 100); frag[20] = 0x20;
        assert(!urgent(frag));
        std::vector<uint8_t> v6(14 + 40 + 20); v6[12] = 0x86; v6[13] = 0xdd; v6[14] = 0x60; v6[19] = 20; v6[20] = 6;
        v6[66] = 0x50; v6[67] = 0x10;
        assert(isAck(v6));
        v6[20] = 58; assert(urgent(v6));
        for (size_t n = 0; n < v6.size(); ++n) (void)rtl8188f::classifyTx(std::vector<uint8_t>(v6.begin(), v6.begin() + static_cast<long>(n)).data(), n);
    }

    // 19. Transmit queue: urgent, then acknowledgements, then bulk; bounded; nothing starves
    {
        using C = rtl8188f::TxClass;
        using Q = rtl8188f::TxQueue<int, 16, 4, 4>;
        const rtl8188f::TxClassify U{C::kUrgent, 0}, B{C::kBulk, 0};
        auto A = [](uint32_t flow) { return rtl8188f::TxClassify{C::kTcpAck, flow}; };
        auto drain = [](Q &q) { std::vector<int> o; int v; while (q.pop(v, false)) o.push_back(v); return o; };
        int v = 0, ev = -1;
        Q q;
        for (int i = 0; i < 4; ++i) assert(q.push(100 + i, B, ev) == Q::Push::kQueued);
        assert(q.push(104, B, ev) == Q::Push::kFull);
        q.push(50, A(1), ev); q.push(1, U, ev); q.push(2, U, ev);
        assert(q.pop(v, true) && v == 1 && q.pop(v, true) && v == 2 && !q.pop(v, true) && q.size() == 5);
        assert((drain(q) == std::vector<int>{50, 100, 101, 102, 103}));

        // Full acknowledgement queue: only an ACK with a newer one of the same connection is given up
        q.push(10, A(1), ev); q.push(20, A(2), ev); q.push(21, A(2), ev); q.push(30, A(3), ev);
        assert(q.push(22, A(2), ev) == Q::Push::kReplaced && ev == 20);
        assert(q.push(11, A(1), ev) == Q::Push::kReplaced && ev == 10);
        assert((drain(q) == std::vector<int>{21, 30, 22, 11}));
        for (int f = 1; f <= 4; ++f) q.push(f, A(static_cast<uint32_t>(f)), ev);
        assert(q.push(5, A(5), ev) == Q::Push::kReplaced && ev == 1);       // all different: the oldest
        assert((drain(q) == std::vector<int>{2, 3, 4, 5}));

        // Nobody starves
        Q n;
        for (int i = 0; i < 16; ++i) n.push(i, U, ev);
        n.push(50, A(1), ev); n.push(51, A(1), ev); n.push(100, B, ev);
        auto o = drain(n);
        assert(o.size() == 19 && o[8] == 100);
        assert(o[9] == 50);

        // Download flood: twice as many ACKs as the link can send, plus a ping now and then
        rtl8188f::TxQueue<int, 64, 64, 64> f;
        using FQ = decltype(f);
        int sent = 0, lost = 0, worst = 0, lastAck = 0;
        for (int t = 0; t < 10000; ++t) {
            for (int k = 0; k < 2; ++k) assert(f.push(1000000 + 2 * t + k, A(7), ev) != FQ::Push::kFull);
            if (t % 200 == 0) { if (f.push(t, U, ev) == FQ::Push::kFull) ++lost; else ++sent; }
            if (f.pop(v, false)) {
                if (v < 1000000) { if (t - v > worst) worst = t - v; --sent; }
                else { assert(v > lastAck); lastAck = v; }                  // ACKs stay in order
            }
        }
        assert(lost == 0 && sent == 0 && worst <= 1);
        assert(1000000 + 2 * 9999 + 1 - lastAck <= 2 * 64);                 // and are recent
    }

    // 20. Aggregated upload: frames, descriptor, negotiation
    {
        const uint8_t ap[6] = {1, 2, 3, 4, 5, 6}, me[6] = {7, 8, 9, 10, 11, 12};
        uint8_t f[33];
        assert(rtl8188f::buildAddbaRequest(f, sizeof(f), ap, me, 9, 0, 0xABC) == 33);
        auto a = rtl8188f::parseBaAction(f, 33);
        assert(a.kind == rtl8188f::BaAction::kAddbaRequest && a.token == 9 && a.tid == 0 && a.immediate);
        assert(a.bufSize == 64 && a.startSeq == 0xABC && a.timeout == 0);
        uint8_t r[33];
        rtl8188f::buildAddbaResponse(r, sizeof(r), ap, me, a, true);
        a = rtl8188f::parseBaAction(r, 33);
        assert(a.kind == rtl8188f::BaAction::kAddbaResponse && a.token == 9 && a.status == 0 && a.bufSize == 64 && a.immediate);
        assert(rtl8188f::parseBaAction(r, 32).kind == rtl8188f::BaAction::kNone);
        assert(rtl8188f::buildDelba(f, sizeof(f), ap, me, 3, 39) == 30);
        a = rtl8188f::parseBaAction(f, 30);
        assert(a.kind == rtl8188f::BaAction::kDelba && a.tid == 3 && f[28] == 39);
        f[27] &= 0xF7;                                                      // not from the originator
        assert(rtl8188f::parseBaAction(f, 30).kind == rtl8188f::BaAction::kDelbaTx);

        rtl8188f::TxDescParams p{};
        uint8_t d[40];
        p.frameLen = 1500; p.isQosData = p.allowAmpdu = p.swSeq = true; p.seq = 0xABC; p.ampduDensity = 4;
        rtl8188f::buildTxDesc40(d, p);
        assert(rtl8188f::getLe32(d + 8) == ((1u << 12) | (4u << 20)) && rtl8188f::getLe32(d + 12) == 0x3000u);
        assert(rtl8188f::getLe32(d + 16) == 0x08001F00u && rtl8188f::getLe32(d + 32) == 0 && rtl8188f::getLe32(d + 36) == (0xABCu << 12));
        p.allowAmpdu = false;
        rtl8188f::buildTxDesc40(d, p);
        assert(rtl8188f::getLe32(d + 8) == (1u << 16) && rtl8188f::getLe32(d + 12) == 0 && rtl8188f::getLe32(d + 36) == (0xABCu << 12));

        uint8_t ht[28] = {45, 26, 0x2d, 0x1a, 0x13};
        auto l = rtl8188f::parseAmpduLimits(ht, sizeof(ht));
        assert(l.ht && l.density == 4 && l.lenLimit == 0xb972a841u);
        ht[4] = 0;                                                          // 8 KB at most
        assert(rtl8188f::parseAmpduLimits(ht, sizeof(ht)).lenLimit == 0x44424441u);
        assert(!rtl8188f::parseAmpduLimits(ht, 27).ht);

        using S = rtl8188f::TxBaSession;
        S s;
        assert(!s.wantsStart());
        s.reset(true);
        assert(s.wantsStart());
        uint8_t t = s.begin();
        assert(s.waiting() && !s.wantsStart());
        assert(s.onResponse(static_cast<uint8_t>(t + 1), 0, 0, true, 64) == S::Result::kIgnored && s.waiting());
        assert(s.onResponse(t, 0, 0, true, 64) == S::Result::kStarted && s.active());
        assert(s.onResponse(t, 0, 0, true, 64) == S::Result::kIgnored && s.active());
        s.stop();
        assert(!s.active() && !s.wantsStart());
        for (int i = 0; i < 5; ++i) s.tick();
        assert(s.wantsStart());
        t = s.begin();
        assert(s.onResponse(t, 0, 37, true, 64) == S::Result::kRefused && !s.waiting() && !s.wantsStart());
        for (int i = 0; i < 5; ++i) s.tick();
        t = s.begin();
        assert(s.onResponse(t, 0, 0, true, 8) == S::Result::kRefused);       // buffer too small; third failure
        for (int i = 0; i < 29; ++i) s.tick();
        assert(!s.wantsStart());
        s.tick();
        assert(s.wantsStart());
        t = s.begin(); s.stop();                                            // timeout, then a late answer
        assert(s.onResponse(t, 0, 0, true, 64) == S::Result::kIgnored);
        s.reset(false); s.stop(); s.tick();
        assert(!s.wantsStart());
    }

    // 21. Signal average, firmware report and frequency tracking
    {
        rtl8188f::LinkRate rate;
        assert(rate.mbps() == 0 && rate.mcs() == -1);
        const uint8_t mcs7[] = {0x0c, 1, 0x80 | 19, 0}, ofdm54[] = {0x0c, 2, 11, 0}, other[] = {0x09, 3, 12, 0}, bad[] = {0x0c, 4, 20, 0};
        assert(rtl8188f::parseRateReport(mcs7, 4, rate) && rate.mbps() == 72 && rate.mcs() == 7);
        assert(!rtl8188f::parseRateReport(other, 4, rate) && !rtl8188f::parseRateReport(bad, 4, rate) &&
               !rtl8188f::parseRateReport(ofdm54, 2, rate) && rate.mbps() == 72);
        assert(rtl8188f::parseRateReport(ofdm54, 4, rate) && rate.mbps() == 54 && rate.mcs() == -1);
        rtl8188f::SignalAverage avg;
        assert(!avg.valid());
        avg.add(-60);
        assert(avg.valid() && avg.dbm() == -60 && avg.aboveFloor() == 40);
        for (int i = 0; i < 100; ++i) avg.add(-40);
        assert(avg.dbm() >= -41 && avg.dbm() <= -40);
        auto h = rtl8188f::buildH2cRssi(0, 40);
        assert(h.cmd == 0x28000042u && h.ext == 0 && h.hasExt);

        // Same decisions as rtl8xxxu_track_cfo, kept here as the reference
        rtl8188f::CfoTracker c;
        std::srand(1);
        for (int run = 0; run < 2000; ++run) {
            int cap = std::rand() % 64; bool adjust = true, atc = true;
            c.begin(static_cast<uint8_t>(cap));
            assert(!c.update());                                            // no frame yet
            const int span = 1 + std::rand() % 128;
            for (int k = 0; k < 40; ++k) {
                const int tail = std::rand() % (2 * span) - span;
                const int avgKhz = ((tail * 3125) / 10) >> 7;
                if (adjust) { if (std::abs(avgKhz) < 10) adjust = false; }
                else if (std::abs(avgKhz) > 20) adjust = true;
                if (adjust) {
                    if (avgKhz > 10) cap++; else if (avgKhz < -10) cap--;
                    cap = cap < 0 ? 0 : (cap > 63 ? 63 : cap);
                    atc = std::abs(avgKhz) >= 80;
                }
                c.add(static_cast<int8_t>(tail));
                assert(c.update() == adjust && c.capacitor() == cap && c.atc() == atc && !c.update());
            }
        }
    }

    std::printf("ALL V29 CLEAN + 1x1 HT CAP + RING-0 FUZZ HOSTTESTS PASSED!\n");
    return 0;
}
