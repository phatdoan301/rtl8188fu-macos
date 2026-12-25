#pragma once
#include <stddef.h>
#include <stdint.h>

namespace rtl8188f {

enum class TxClass : uint8_t { kUrgent, kTcpAck, kBulk };

struct TxClassify {
    TxClass  cls;
    uint32_t flow;      // identifies the TCP connection of a kTcpAck packet
};

// Sorts packets that should not wait behind bulk data.
// kUrgent: ARP, ICMP, neighbour discovery, DHCP, DNS, small UDP packets (games, calls), TCP connection
//          requests, and anything marked with a high DSCP class.
// kTcpAck: TCP acknowledgements without data. A download causes a flood of them, so they are kept apart.
// kBulk:   everything else. A packet may overtake others of its own flow, so everything where that hurts
//          stays here: QUIC (packet numbers), TCP data, FIN and RST, and IP fragments.
static inline TxClassify classifyTx(const uint8_t *h, size_t n) {
    const TxClassify bulk{TxClass::kBulk, 0}, urgent{TxClass::kUrgent, 0};
    if (!h || n < 14) return bulk;
    const uint16_t type = static_cast<uint16_t>((h[12] << 8) | h[13]);
    if (type == 0x0806) return urgent;
    uint8_t  proto, dscp;
    size_t   l4, addr, addrLen;
    uint32_t l4Len;
    if (type == 0x0800) {
        if (n < 34 || (h[14] >> 4) != 4) return bulk;
        const uint32_t ihl   = (h[14] & 0x0fu) * 4u;
        const uint32_t total = static_cast<uint32_t>((h[16] << 8) | h[17]);
        if (ihl < 20 || total < ihl || (h[20] & 0x3fu) || h[21]) return bulk;
        dscp = static_cast<uint8_t>(h[15] >> 2);
        proto = h[23]; l4 = 14 + ihl; l4Len = total - ihl; addr = 26; addrLen = 8;
    } else if (type == 0x86dd) {
        if (n < 54) return bulk;
        dscp = static_cast<uint8_t>(((h[14] & 0x0fu) << 2) | (h[15] >> 6));
        proto = h[20]; l4 = 54; l4Len = static_cast<uint32_t>((h[18] << 8) | h[19]); addr = 22; addrLen = 32;
    } else {
        return bulk;
    }
    if (dscp >= 32) return urgent;                               // CS4 and above, including EF
    if (proto == 1 || proto == 58) return urgent;                // ICMP, ICMPv6
    if (proto == 17 && n >= l4 + 4) {
        const uint16_t sport = static_cast<uint16_t>((h[l4] << 8) | h[l4 + 1]);
        const uint16_t dport = static_cast<uint16_t>((h[l4 + 2] << 8) | h[l4 + 3]);
        return (l4Len <= 264 && sport != 443 && dport != 443) ? urgent : bulk;   // up to 256 bytes of data
    }
    if (proto == 6 && n >= l4 + 14) {
        const uint32_t hdr   = (h[l4 + 12] >> 4) * 4u;
        const uint8_t  flags = h[l4 + 13];
        if (hdr < 20 || l4Len != hdr || (flags & 0x05u)) return bulk;            // data, FIN or RST
        if (flags & 0x02u) return urgent;                                        // SYN: never dropped for an ACK
        if (!(flags & 0x10u)) return bulk;
        uint32_t flow = 2166136261u;                             // FNV-1a over addresses and ports
        for (size_t i = 0; i < addrLen; ++i) flow = (flow ^ h[addr + i]) * 16777619u;
        for (size_t i = 0; i < 4; ++i)       flow = (flow ^ h[l4 + i]) * 16777619u;
        return TxClassify{TxClass::kTcpAck, flow};
    }
    return bulk;
}

// Three bounded FIFOs in front of the USB ring: urgent, TCP acknowledgements, bulk, served in this order.
// After kMaxRun packets in a row from a higher class a waiting lower class gets one turn, so none can starve.
template <typename T, uint32_t kUrgentSize, uint32_t kAckSize, uint32_t kBulkSize>
class TxQueue {
public:
    static constexpr uint32_t kMaxRun = 8;
    enum class Push : uint8_t { kQueued, kReplaced, kFull };

    // kReplaced: the item was queued and `evicted` has to be freed. Only acknowledgements are evicted: the
    // oldest one that is followed by a newer one of the same connection, which covers it.
    Push push(const T &item, const TxClassify &c, T &evicted) {
        if (c.cls == TxClass::kUrgent) return fUrgent.push(Entry{item, 0}) ? Push::kQueued : Push::kFull;
        if (c.cls == TxClass::kBulk)   return fBulk.push(Entry{item, 0})   ? Push::kQueued : Push::kFull;
        const Entry e{item, c.flow};
        if (fAck.push(e)) return Push::kQueued;
        uint32_t victim = 0;
        for (uint32_t i = 0; i < fAck.count; ++i) {
            bool newer = fAck.at(i).flow == c.flow;
            for (uint32_t j = i + 1; j < fAck.count && !newer; ++j) newer = fAck.at(j).flow == fAck.at(i).flow;
            if (newer) { victim = i; break; }
        }
        evicted = fAck.at(victim).item;
        fAck.removeAt(victim);
        fAck.push(e);
        return Push::kReplaced;
    }

    // Takes the next packet. With urgentOnly the other classes stay queued.
    bool pop(T &out, bool urgentOnly) {
        Entry e{};
        const bool lower = !urgentOnly;
        if (lower && fRun >= kMaxRun && fBulk.pop(e))                          fRun = 0;
        else if (lower && fUrgentRun >= kMaxRun && fAck.pop(e))                { fUrgentRun = 0; bump(fRun); }
        else if (fUrgent.pop(e))                                               { bump(fUrgentRun); bump(fRun); }
        else if (lower && fAck.pop(e))                                         { fUrgentRun = 0; bump(fRun); }
        else if (lower && fBulk.pop(e))                                        fRun = 0;
        else return false;
        out = e.item;
        return true;
    }

    uint32_t size() const { return fUrgent.count + fAck.count + fBulk.count; }

private:
    struct Entry { T item; uint32_t flow; };
    template <uint32_t N>
    struct Fifo {
        Entry    items[N];
        uint32_t head = 0, count = 0;
        Entry &at(uint32_t i) { return items[(head + i) % N]; }
        bool push(const Entry &v) {
            if (count == N) return false;
            at(count++) = v;
            return true;
        }
        bool pop(Entry &v) {
            if (count == 0) return false;
            v = items[head];
            head = (head + 1) % N;
            count--;
            return true;
        }
        void removeAt(uint32_t i) {                              // keeps the order of the others
            for (; i > 0; --i) at(i) = at(i - 1);
            head = (head + 1) % N;
            count--;
        }
    };
    static void bump(uint32_t &run) { if (run < kMaxRun) run++; }

    Fifo<kUrgentSize> fUrgent;
    Fifo<kAckSize>    fAck;
    Fifo<kBulkSize>   fBulk;
    uint32_t          fRun = 0;          // packets since the last bulk turn
    uint32_t          fUrgentRun = 0;    // urgent packets since the last acknowledgement
};

} // namespace rtl8188f
