// Host tests for the experimental native Wi-Fi kext: clang++ -std=c++14 -Wall -Wextra -Werror tests/nativetest.cpp
#include <cassert>
#include <cstdio>
#include <memory>
#include <vector>
#include "../native/include/WclFormat.hpp"

static std::vector<uint8_t> elements(const char *ssid, size_t extra) {
    std::vector<uint8_t> v{0, static_cast<uint8_t>(strlen(ssid))};
    v.insert(v.end(), ssid, ssid + strlen(ssid));
    while (extra) {
        const uint8_t n = static_cast<uint8_t>(extra > 255 ? 255 : extra);
        v.push_back(221); v.push_back(n); v.insert(v.end(), n, 0x5a);
        extra -= n;
    }
    return v;
}

int main() {
    {
        uint8_t real[6] = {0xa0, 1, 2, 3, 4, 5}, local[6] = {0xa2, 1, 2, 3, 4, 5}, a[6], b[6];
        memcpy(a, real, 6);
        memcpy(b, local, 6);
        wcl::makeSeparateMac(a);
        wcl::makeSeparateMac(b);
        assert(memcmp(a, real, 6) && memcmp(b, local, 6));
        assert((a[0] & 3) == 2 && (b[0] & 3) == 2);              // local, unicast
    }

    std::unique_ptr<RtlNativeBssList> l(new RtlNativeBssList());
    const uint8_t a[6] = {2, 0, 0, 0, 0, 1}, b[6] = {2, 0, 0, 0, 0, 2};
    uint8_t out[wcl::kMaxScanResult];

    auto hidden = elements("", 10), full = elements("home", 20);
    rtlNativeRecord(l.get(), a, 6, -70, 100, 0x411, hidden.data(), hidden.size());
    rtlNativeRecord(l.get(), a, 6, -60, 100, 0x411, full.data(), full.size());      // probe response names it
    rtlNativeRecord(l.get(), a, 6, -80, 100, 0x411, hidden.data(), hidden.size());  // later beacon must not undo that
    assert(l->count == 1 && l->bss[0].rssiDbm == -60 && l->bss[0].ieLen == full.size());

    uint32_t n = wcl::encodeScanResult(l->bss[0], out);
    assert(n == 0x40 + full.size());
    assert(out[0] == full.size() && out[4] == 6 && out[5] == 0x10);                 // length, chanspec 0x1006
    assert(memcmp(out + 6, "home", 4) == 0 && out[0x26] == 4 && out[0x27] == 6);
    assert(memcmp(out + 0x29, a, 6) == 0);
    int32_t rssi; memcpy(&rssi, out + 0x30, 4); assert(rssi == -60);
    int16_t snr; memcpy(&snr, out + 0x36, 2); assert(snr == 35);
    uint32_t flags; memcpy(&flags, out + 0x3c, 4); assert(flags == 0x7002);
    assert(memcmp(out + 0x40, full.data(), full.size()) == 0);

    RtlNativeBss multi = l->bss[0];                                                 // WCL panics on some of these
    const uint8_t ies[] = {0, 1, 'm', 71, 3, 1, 2, 3, 48, 2, 9, 9, 71, 0, 5, 4, 1};  // the last one is truncated
    memcpy(multi.ies, ies, sizeof(ies)); multi.ieLen = sizeof(ies);
    const uint8_t kept[] = {0, 1, 'm', 48, 2, 9, 9};
    assert(wcl::encodeScanResult(multi, out) == 0x40 + sizeof(kept) && out[0] == sizeof(kept));
    assert(memcmp(out + 0x40, kept, sizeof(kept)) == 0);
    multi.ies[0] = 71; multi.ies[1] = 1; multi.ieLen = 3;
    assert(wcl::encodeScanResult(multi, out) == 0);

    auto cut = elements("cut", 40); cut.resize(cut.size() - 1);                     // last element truncated
    rtlNativeRecord(l.get(), b, 11, -50, 100, 1, cut.data(), cut.size());
    assert(l->count == 2 && l->bss[1].ieLen == 5);
    auto big = elements("big", 3000);                                               // more than fits
    rtlNativeRecord(l.get(), b, 11, -50, 100, 1, big.data(), big.size());
    assert(l->bss[1].ieLen <= RTL_NATIVE_MAX_IES && wcl::encodeScanResult(l->bss[1], out) <= sizeof(out));
    rtlNativeRecord(l.get(), a, 14, -50, 100, 1, full.data(), full.size());
    rtlNativeRecord(l.get(), a, 6, -50, 100, 1, full.data(), 0);
    assert(l->bss[0].rssiDbm == -60);
    std::vector<uint8_t> longName(2 + 40, 'x'); longName[0] = 0; longName[1] = 40;  // invalid SSID length
    const uint8_t c[6] = {2, 0, 0, 0, 0, 3};
    rtlNativeRecord(l.get(), c, 1, -50, 100, 1, longName.data(), longName.size());
    assert(wcl::encodeScanResult(l->bss[2], out) && out[0x26] == 0);
    for (int i = 0; i < 60; i++) {                                                  // table full
        const uint8_t x[6] = {4, 0, 0, 0, 0, static_cast<uint8_t>(i)};
        rtlNativeRecord(l.get(), x, 1, -50, 100, 1, full.data(), full.size());
    }
    assert(l->count == RTL_NATIVE_MAX_BSS);

    std::unique_ptr<wcl::SupportedChannels> s(new wcl::SupportedChannels());
    memset(s.get(), 0xee, sizeof(*s));
    wcl::fillSupportedChannels(s.get());
    assert(s->count == 13 && s->list[0].number == 1 && s->list[0].flags == 0x8a && s->list[12].flags == 0x0a);
    assert(s->selector[0] == 0xee && s->list[13].number == 0);
    std::unique_ptr<wcl::ChannelsInfo> ci(new wcl::ChannelsInfo());
    wcl::fillChannelsInfo(ci.get(), "VN");
    assert(ci->count == 13 && ci->chanspec[5] == 0x1006 && ci->number[12] == 13 && !ci->passive[10] && ci->passive[11]);

    std::vector<uint8_t> req(0x58 + 12 * 400);
    assert(wcl::scanChannelMask(req.data()) == RTL_NATIVE_ALL_CHANNELS);
    req[0x54] = 3;
    req[0x5c] = 1; req[0x5c + 12] = 11; req[0x5c + 24] = 36;
    assert(wcl::scanChannelMask(req.data()) == ((1u << 1) | (1u << 11)));
    req[0x5c] = 36; req[0x5c + 12] = 40;
    assert(wcl::scanChannelMask(req.data()) == 0);
    memset(&req[0x54], 0xff, 4);
    assert(wcl::scanChannelMask(req.data()) == 0);
    puts("native format tests passed");
}
