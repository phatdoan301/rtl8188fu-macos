#include <cassert>
#include <cstdio>
#include <cstring>
#include <vector>
#include "../src/RtlWifiShared.h"
#include "../src/RtlWifiDataPlane.hpp"
#include "../src/RtlWifiStability.hpp"
#include "../src/RtlWifiCrypto.h"
#include "../src/RtlWifiIqk.hpp"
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

    uint8_t drvInfo[32]{}; drvInfo[0] = 55;
    int32_t rssi = rtl8188f::extractPhyRssiDbm(drvInfo, 32, 12);
    assert(rssi == -55);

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

    std::printf("ALL V29 CLEAN + 1x1 HT CAP + RING-0 FUZZ HOSTTESTS PASSED!\n");
    return 0;
}
